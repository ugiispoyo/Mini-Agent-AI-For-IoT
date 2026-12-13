import "dotenv/config";

import { timingSafeEqual } from "node:crypto";
import { readFile } from "node:fs/promises";
import { resolve } from "node:path";

import { startUDPSession, finishUDPSession } from "../services/udp.service.js";

import { generateAIResponse } from "../services/gpt.service.js";

import { streamAudioToDevice } from "../services/v2/audio-stream.service.js";

const busy = new Set();

const SPEECH_ENGINE_URL =
  process.env.SPEECH_ENGINE_URL || "http://127.0.0.1:5008";

export default async function conversationV2(app) {
  // ==========================================
  // DEVICE AUTHENTICATION
  // ==========================================

  app.addHook("preHandler", async (request, reply) => {
    const token = Buffer.from(String(request.headers["x-device-token"] || ""));

    const expected = Buffer.from(process.env.DEVICE_TOKEN || "");

    if (
      !expected.length ||
      token.length !== expected.length ||
      !timingSafeEqual(token, expected)
    ) {
      return reply.code(401).send({
        success: false,
        message: "Invalid device token",
      });
    }

    const deviceId = request.headers["x-device-id"];

    if (typeof deviceId !== "string" || !/^[\w-]{1,64}$/.test(deviceId)) {
      return reply.code(400).send({
        success: false,
        message: "Invalid device ID",
      });
    }
  });

  // ==========================================
  // START RECORDING
  // ==========================================

  app.post("/start", async (request, reply) => {
    const deviceId = request.headers["x-device-id"];

    if (busy.has(deviceId)) {
      return reply.code(409).send({
        success: false,
        message: "Conversation already processing",
      });
    }

    try {
      const session = await startUDPSession(deviceId, request.ip);

      const sessionId = Number(session?.sessionId ?? session);

      if (
        !Number.isInteger(sessionId) ||
        sessionId <= 0 ||
        sessionId > 4294967295
      ) {
        throw new Error("Invalid UDP session ID");
      }

      request.log.info(
        {
          deviceId,
          sessionId,
          ip: request.ip,
        },
        "[CONVERSATION V2] Recording started",
      );

      return reply.type("text/plain").send(String(sessionId));
    } catch (error) {
      request.log.error(error);

      return reply.code(500).send({
        success: false,
        message: error.message,
      });
    }
  });

  // ==========================================
  // FINISH RECORDING
  // ==========================================

  app.post("/finish", async (request, reply) => {
    const deviceId = request.headers["x-device-id"];

    if (busy.has(deviceId)) {
      return reply.code(409).send({
        success: false,
        message: "Conversation already processing",
      });
    }

    busy.add(deviceId);

    const startedAt = performance.now();

    try {
      // ========================================
      // 1. FINALIZE UDP RECORDING
      // ========================================

      const recording = await finishUDPSession({
        deviceId,
        sessionId: Number(request.headers["x-session-id"]),
        totalPackets: Number(request.headers["x-total-packets"]),
        totalFrames: Number(request.headers["x-total-frames"]),
        durationMs: Number(request.headers["x-duration-ms"]),
      });

      const recordingId = recording.id;

      if (
        typeof recordingId !== "string" ||
        !/^[0-9a-f-]{36}$/i.test(recordingId)
      ) {
        throw new Error("Invalid recording ID");
      }

      request.log.info(
        { deviceId, recordingId },
        "[CONVERSATION V2] Recording finalized",
      );

      // ========================================
      // 2. LOAD RECORDED WAV
      // ========================================

      const wavPath = resolve("recordings", recordingId, "recording.wav");

      const wav = await readFile(wavPath);

      // ========================================
      // 3. SPEECH TO TEXT
      // ========================================

      const sttStartedAt = performance.now();

      const form = new FormData();

      form.append(
        "file",
        new Blob([wav], {
          type: "audio/wav",
        }),
        "recording.wav",
      );

      const speechResponse = await fetch(
        `${SPEECH_ENGINE_URL}/api/speech/process`,
        {
          method: "POST",
          body: form,
          signal: AbortSignal.timeout(20000),
        },
      );

      if (!speechResponse.ok) {
        throw new Error(`Speech engine HTTP ${speechResponse.status}`);
      }

      const speech = await speechResponse.json();

      if (!speech.success) {
        throw new Error("Speech processing failed");
      }

      const question = speech.text?.trim();

      if (!speech.accepted || !question) {
        request.log.info(
          { deviceId, recordingId },
          "[CONVERSATION V2] Speech ignored",
        );

        return {
          success: true,
          ignored: true,
          recordingId,
        };
      }

      const sttProcessingMs = performance.now() - sttStartedAt;

      request.log.info(
        {
          deviceId,
          question,
          sttProcessingMs,
        },
        "[CONVERSATION V2] Transcription completed",
      );

      // ========================================
      // 4. GENERATE AI ANSWER
      // ========================================

      const aiStartedAt = performance.now();

      const ai = await generateAIResponse({
        deviceId,
        question,
      });

      if (!ai.success || !ai.answer?.trim()) {
        throw new Error("AI response failed");
      }

      const answer = ai.answer.trim();

      const aiProcessingMs = performance.now() - aiStartedAt;

      request.log.info(
        {
          deviceId,
          question,
          answer,
          aiProcessingMs,
        },
        "[CONVERSATION V2] AI response ready",
      );

      // ========================================
      // 5. REALTIME TTS VIA WEBSOCKET V2
      // ========================================

      const streamingStartedAt = performance.now();

      const streaming = await streamAudioToDevice({
        deviceId,
        recordingId,
        text: answer,
      });

      if (!streaming?.success) {
        throw new Error("Audio streaming failed");
      }

      const streamingMs = performance.now() - streamingStartedAt;

      // ========================================
      // 6. CONVERSATION COMPLETED
      // ========================================

      const result = {
        success: true,
        deviceId,
        recordingId,
        question,
        answer,
        protocolVersion: 2,

        timings: {
          sttProcessingMs,
          aiProcessingMs,
          streamingMs,
          totalProcessingMs: performance.now() - startedAt,
        },

        playback: streaming.playback,
        quality: streaming.quality,
      };

      request.log.info(result, "[CONVERSATION V2] Completed");

      return result;
    } catch (error) {
      request.log.error({ err: error, deviceId }, "[CONVERSATION V2] Failed");

      return reply.code(500).send({
        success: false,
        message: error.message,
      });
    } finally {
      busy.delete(deviceId);
    }
  });
}
