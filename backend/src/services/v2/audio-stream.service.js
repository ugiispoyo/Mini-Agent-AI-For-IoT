import "dotenv/config";

import WebSocket from "ws";

import { setTimeout as sleep } from "node:timers/promises";

import { getDevice } from "./websocket.service.js";

import {
  createAudioFlow,
  waitForAudioCredit,
  releaseAudioFlow,
} from "./audio-flow.service.js";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const ENABLED = process.env.AUDIO_STREAM_V2_ENABLED === "true";

const DEBUG = process.env.AUDIO_STREAM_V2_DEBUG === "true";

const TIMEOUT_MS = Number(process.env.AUDIO_STREAM_V2_TIMEOUT_MS || 120000);

const MAX_AUDIO_BYTES = Number(
  process.env.AUDIO_STREAM_V2_MAX_BYTES || 2000000,
);

const TTS_ENGINE_URL = process.env.TTS_ENGINE_URL || "http://127.0.0.1:5008";

const MAX_BUFFERED_BYTES = Number(process.env.WS_MAX_BUFFERED_BYTES || 65536);

const SAMPLE_RATE = 16000;

const CHANNELS = 1;

const BITS_PER_SAMPLE = 16;

const BYTES_PER_SECOND = 32000;

// ==========================================
// 3. HELPER
// ==========================================

function elapsed(startedAt) {
  return Number((performance.now() - startedAt).toFixed(2));
}

function debug(...args) {
  if (DEBUG) {
    console.log("[AUDIO STREAM]", ...args);
  }
}

function createError(message, statusCode = 500) {
  const error = new Error(message);

  error.statusCode = statusCode;

  return error;
}

// ==========================================
// 4. VALIDATE DEVICE CONNECTION
// ==========================================

function validateConnection(device) {
  const current = getDevice(device.deviceId);

  if (
    !current ||
    current.connectionId !== device.connectionId ||
    device.socket.readyState !== WebSocket.OPEN
  ) {
    throw createError("Device connection unavailable", 503);
  }
}

// ==========================================
// 5. SEND WEBSOCKET MESSAGE
// ==========================================

async function sendMessage({ device, data, binary = false, signal }) {
  signal.throwIfAborted();

  validateConnection(device);

  const startedAt = performance.now();

  const size = Buffer.byteLength(data);

  // Protect Node.js WebSocket send buffer.

  while (device.socket.bufferedAmount + size > MAX_BUFFERED_BYTES) {
    signal.throwIfAborted();

    validateConnection(device);

    if (performance.now() - startedAt > 5000) {
      throw createError("WebSocket backpressure timeout", 504);
    }

    await sleep(5, undefined, { signal });
  }

  await new Promise((resolve, reject) => {
    const onAbort = () => {
      reject(signal.reason || new Error("Audio stream aborted"));
    };

    signal.addEventListener("abort", onAbort, { once: true });

    try {
      device.socket.send(
        data,

        {
          binary,
          compress: false,
        },

        (error) => {
          signal.removeEventListener("abort", onAbort);

          if (error) {
            reject(error);
          } else {
            resolve();
          }
        },
      );
    } catch (error) {
      signal.removeEventListener("abort", onAbort);

      reject(error);
    }
  });
}

// ==========================================
// 6. SEND JSON EVENT
// ==========================================

async function sendEvent(device, flow, event, signal) {
  await sendMessage({
    device,

    signal,

    data: JSON.stringify({
      ...event,

      streamId: flow.streamId,

      timestamp: Date.now(),
    }),
  });
}

// ==========================================
// 7. VALIDATE PYTHON AUDIO FORMAT
// ==========================================

function validateAudioFormat(response) {
  const sampleRate = Number(response.headers.get("x-sample-rate"));

  const channels = Number(response.headers.get("x-channels"));

  const bitsPerSample = Number(response.headers.get("x-bits-per-sample"));

  const format = response.headers.get("x-audio-format");

  if (
    sampleRate !== SAMPLE_RATE ||
    channels !== CHANNELS ||
    bitsPerSample !== BITS_PER_SAMPLE ||
    format !== "pcm_s16le"
  ) {
    throw createError("Invalid TTS streaming audio format", 502);
  }

  if (!response.body) {
    throw createError("Empty TTS response body", 502);
  }
}

// ==========================================
// 8. STREAM AUDIO TO DEVICE
// ==========================================

export async function streamAudioToDevice({
  deviceId,
  recordingId = null,
  text,
}) {
  if (!ENABLED) {
    throw createError("Audio streaming disabled", 503);
  }

  if (typeof text !== "string" || !text.trim() || text.length > 500) {
    throw createError("Invalid TTS text", 400);
  }

  const device = getDevice(deviceId);

  if (!device) {
    throw createError("Device is not connected", 404);
  }

  validateConnection(device);

  if (!device.supportsPCMStream || !device.audioProfile) {
    throw createError("Device audio profile not negotiated", 409);
  }

  const audioProfile = device.audioProfile;

  const CHUNK_BYTES = audioProfile.chunkBytes;

  const BUFFER_BYTES = audioProfile.bufferBytes;

  const PREFILL_BYTES = audioProfile.prefillBytes;

  const flow = createAudioFlow({
    deviceId,

    connectionId: device.connectionId,

    audioProfile,
  });

  const startedAt = performance.now();

  const timeoutSignal = AbortSignal.timeout(TIMEOUT_MS);

  const signal = AbortSignal.any([timeoutSignal, flow.controller.signal]);

  let response = null;

  let firstPCMTimeMs = null;

  let firstPacketTimeMs = null;

  let headersTimeMs = null;

  let totalBytes = 0;

  let totalPackets = 0;

  let creditWaitTimeMs = 0;

  let remainder = Buffer.alloc(0);

  let audioStarted = false;

  let audioEndTimeMs = null;

  try {
    debug("Starting:", flow.streamId);

    // ======================================
    // 9. REQUEST PYTHON TTS
    // ======================================

    response = await fetch(
      `${TTS_ENGINE_URL}/api/tts/stream`,

      {
        method: "POST",

        headers: {
          "Content-Type": "application/json",
        },

        body: JSON.stringify({
          text,
        }),

        signal,
      },
    );

    headersTimeMs = elapsed(startedAt);

    if (!response.ok) {
      throw createError(`TTS HTTP ${response.status}`, 502);
    }

    validateAudioFormat(response);

    // ======================================
    // 10. NOTIFY CLIENT
    // ======================================

    await sendEvent(
      device,
      flow,
      {
        type: "audio.start",

        recordingId,

        format: "pcm_s16le",

        sampleRate: SAMPLE_RATE,

        channels: CHANNELS,

        bitsPerSample: BITS_PER_SAMPLE,

        chunkBytes: CHUNK_BYTES,

        bufferBytes: BUFFER_BYTES,

        prefillBytes: PREFILL_BYTES,
      },
      signal,
    );

    audioStarted = true;

    // ======================================
    // 11. SEND PCM PACKET
    // ======================================

    async function sendPacket(packet) {
      signal.throwIfAborted();

      if (
        packet.length <= 0 ||
        packet.length % 2 !== 0 ||
        packet.length > CHUNK_BYTES
      ) {
        throw createError("Invalid PCM packet");
      }

      if (totalBytes + packet.length > MAX_AUDIO_BYTES) {
        throw createError("Audio exceeds maximum size");
      }

      creditWaitTimeMs += await waitForAudioCredit(flow, packet.length);

      await sendMessage({
        device,

        data: packet,

        binary: true,

        signal,
      });

      if (firstPacketTimeMs === null) {
        firstPacketTimeMs = elapsed(startedAt);

        debug("First packet sent:", firstPacketTimeMs, "ms");
      }

      totalBytes += packet.length;

      totalPackets++;
    }

    // ======================================
    // 12. READ PYTHON STREAM
    // ======================================

    for await (const rawChunk of response.body) {
      signal.throwIfAborted();

      const incoming = Buffer.from(rawChunk);

      if (!incoming.length) {
        continue;
      }

      if (firstPCMTimeMs === null) {
        firstPCMTimeMs = elapsed(startedAt);

        debug("First PCM:", firstPCMTimeMs, "ms");
      }

      // HTTP chunks may have arbitrary sizes.
      // Reframe them into 640-byte packets.

      const combined = Buffer.concat([remainder, incoming]);

      let offset = 0;

      while (combined.length - offset >= CHUNK_BYTES) {
        const packet = combined.subarray(
          offset,

          offset + CHUNK_BYTES,
        );

        await sendPacket(packet);

        offset += CHUNK_BYTES;
      }

      remainder = Buffer.from(combined.subarray(offset));
    }

    // ======================================
    // 13. SEND FINAL PCM REMAINDER
    // ======================================

    if (remainder.length > 0) {
      if (remainder.length % 2 !== 0) {
        throw createError("Incomplete PCM sample");
      }

      await sendPacket(remainder);
    }

    if (totalBytes === 0) {
      throw createError("TTS produced no audio");
    }

    // ======================================
    // 14. END OF AUDIO TRANSMISSION
    // ======================================

    const audioDurationMs = Number(
      ((totalBytes / BYTES_PER_SECOND) * 1000).toFixed(2),
    );

    flow.endSent = true;

    await sendEvent(
      device,
      flow,
      {
        type: "audio.end",

        recordingId,

        totalBytes,

        totalPackets,

        audioDurationMs,
      },
      signal,
    );

    audioEndTimeMs = elapsed(startedAt);

    // ======================================
    // 15. WAIT FOR PLAYBACK COMPLETION
    // ======================================

    while (!flow.completed) {
      signal.throwIfAborted();

      validateConnection(device);

      await sleep(
        5,

        undefined,

        { signal },
      );
    }

    // ======================================
    // 16. PERFORMANCE
    // ======================================

    const metrics = {
      headersTimeMs,

      firstPCMTimeMs,

      firstPacketTimeMs,

      audioEndTimeMs,

      totalTimeMs: elapsed(startedAt),

      creditWaitTimeMs: Number(creditWaitTimeMs.toFixed(2)),
    };

    const playback = flow.playbackMetrics;

    const result = {
      success: true,

      protocolVersion: 2,

      streamId: flow.streamId,

      deviceId,

      recordingId,

      audioProfile,

      totalBytes,

      totalPackets,

      audioDurationMs,

      metrics,

      playback,

      quality: {
        byteMismatch: playback?.playedBytes !== totalBytes,

        underrunFree: playback?.underruns === 0,

        overflowFree: playback?.overflows === 0,
      },
    };

    if (DEBUG) {
      console.log("\n===== AUDIO STREAM PERFORMANCE =====");

      console.log(result);

      console.log("====================================\n");
    }

    return result;
  } catch (error) {
    debug("Stream failed:", error.message);

    if (audioStarted && device.socket.readyState === WebSocket.OPEN) {
      try {
        device.socket.send(
          JSON.stringify({
            type: "audio.error",

            streamId: flow.streamId,

            message: error.message,
          }),
        );
      } catch {
        // Connection may already be closed.
      }
    }

    throw error;
  } finally {
    flow.controller.abort();

    releaseAudioFlow(flow);
  }
}
