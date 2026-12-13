import "dotenv/config";

import WebSocket from "ws";

import fs from "node:fs";

import path from "node:path";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const DEVICE_ID = "mini-ai-test-001";

const DEVICE_TOKEN = process.env.DEVICE_TOKEN;

const WS_URL = "ws://127.0.0.1:5005/ws/device";

const BUFFER_SIZE = 8192;

const PREFILL_BYTES = 6400;

const PLAYBACK_BYTES = 640;

const PLAYBACK_INTERVAL_MS = 20;

// ==========================================
// 2. AUDIO STATE
// ==========================================

let streamId = null;

let bufferedBytes = 0;

let receivedBytes = 0;

let playedBytes = 0;

let maximumBufferedBytes = 0;

let underruns = 0;

let expectedBytes = null;

let started = false;

let ended = false;

let playbackTimer = null;

let audioStartedAt = null;

let playbackStartedAt = null;

let chunks = [];

// ==========================================
// 3. CONNECT WEBSOCKET
// ==========================================

const socket = new WebSocket(
  WS_URL,

  {
    headers: {
      "x-device-id": DEVICE_ID,

      "x-device-token": DEVICE_TOKEN,
    },

    perMessageDeflate: false,
  },
);

// ==========================================
// 4. SEND EVENT
// ==========================================

function send(event) {
  if (socket.readyState !== WebSocket.OPEN) {
    return;
  }

  socket.send(JSON.stringify(event));
}

// ==========================================
// 5. RETURN BUFFER CREDIT
// ==========================================

function sendCredit(bytes) {
  send({
    type: "audio.credit",

    streamId,

    bytes,
  });
}

// ==========================================
// 6. RESET STREAM
// ==========================================

function resetStream(message) {
  clearInterval(playbackTimer);

  streamId = message.streamId;

  bufferedBytes = 0;

  receivedBytes = 0;

  playedBytes = 0;

  maximumBufferedBytes = 0;

  underruns = 0;

  expectedBytes = null;

  started = false;

  ended = false;

  chunks = [];

  audioStartedAt = performance.now();

  playbackStartedAt = null;

  console.log("\n[CLIENT] Audio stream started");

  console.log("[CLIENT] Stream ID:", streamId);

  sendCredit(BUFFER_SIZE);

  playbackTimer = setInterval(
    playback,

    PLAYBACK_INTERVAL_MS,
  );
}

// ==========================================
// 7. FINISH PLAYBACK
// ==========================================

function finishPlayback() {
  clearInterval(playbackTimer);

  playbackTimer = null;

  if (receivedBytes !== expectedBytes || playedBytes !== expectedBytes) {
    console.error("[CLIENT] Audio length mismatch");

    socket.close(1011, "Audio length mismatch");

    return;
  }

  const outputDirectory = path.resolve("stream-output");

  fs.mkdirSync(
    outputDirectory,

    { recursive: true },
  );

  const outputFile = path.join(
    outputDirectory,

    `${streamId}.pcm`,
  );

  fs.writeFileSync(
    outputFile,

    Buffer.concat(chunks),
  );

  const playbackDurationMs = performance.now() - playbackStartedAt;

  console.log("\n===== CLIENT PLAYBACK REPORT =====");

  console.log("Received bytes:", receivedBytes);

  console.log("Played bytes:", playedBytes);

  console.log("Maximum buffered bytes:", maximumBufferedBytes);

  console.log("Underruns:", underruns);

  console.log("Playback duration:", playbackDurationMs.toFixed(2), "ms");

  console.log("Output:", outputFile);

  console.log("Result:", underruns === 0 ? "SUCCESS" : "UNDERRUN DETECTED");

  console.log("==================================\n");

  send({
    type: "playback.completed",

    streamId,

    playedBytes,

    underruns,
  });

  streamId = null;
}

// ==========================================
// 8. SIMULATE I2S PLAYBACK
// ==========================================

function playback() {
  if (!streamId) {
    return;
  }

  // Wait until initial buffer is ready.
  // Short responses can start after audio.end.

  if (!started) {
    if (bufferedBytes >= PREFILL_BYTES || (ended && bufferedBytes > 0)) {
      started = true;

      playbackStartedAt = performance.now();

      console.log(
        "[CLIENT] Playback started:",
        (playbackStartedAt - audioStartedAt).toFixed(2),
        "ms",
      );
    } else {
      return;
    }
  }

  if (ended && bufferedBytes === 0) {
    finishPlayback();

    return;
  }

  if (bufferedBytes < PLAYBACK_BYTES && !ended) {
    underruns++;

    return;
  }

  const consumedBytes = Math.min(
    PLAYBACK_BYTES,

    bufferedBytes,
  );

  bufferedBytes -= consumedBytes;

  playedBytes += consumedBytes;

  // Return credit only after consumption.

  sendCredit(consumedBytes);
}

// ==========================================
// 9. HANDLE BINARY AUDIO
// ==========================================

function receiveAudio(data) {
  if (!streamId) {
    return;
  }

  if (
    ended ||
    data.length > PLAYBACK_BYTES ||
    data.length % 2 !== 0 ||
    bufferedBytes + data.length > BUFFER_SIZE
  ) {
    console.error("[CLIENT] Invalid audio / overflow");

    socket.close(1011, "Invalid audio buffer");

    return;
  }

  if (receivedBytes === 0) {
    console.log(
      "[CLIENT] First PCM:",
      (performance.now() - audioStartedAt).toFixed(2),
      "ms",
    );
  }

  bufferedBytes += data.length;

  receivedBytes += data.length;

  maximumBufferedBytes = Math.max(
    maximumBufferedBytes,

    bufferedBytes,
  );

  chunks.push(Buffer.from(data));
}

// ==========================================
// 10. WEBSOCKET EVENTS
// ==========================================

socket.on("open", () => {
  console.log("[CLIENT] Connected");

  send({
    type: "device.info",

    firmwareVersion: "7.5-audio-simulator",

    freeHeap: 28000,
  });

  console.log("[CLIENT] Ready to receive audio");
});

socket.on(
  "message",

  (data, isBinary) => {
    if (isBinary) {
      receiveAudio(data);

      return;
    }

    const message = JSON.parse(data.toString());

    switch (message.type) {
      case "audio.start":
        if (streamId) {
          socket.close(1011, "Concurrent audio stream");

          return;
        }

        resetStream(message);

        break;

      case "audio.end":
        if (message.streamId !== streamId) {
          return;
        }

        expectedBytes = message.totalBytes;

        ended = true;

        console.log("[CLIENT] Audio end received");

        console.log("[CLIENT] Total bytes:", expectedBytes);

        break;

      case "audio.error":
        console.error("[CLIENT] Audio error:", message.message);

        clearInterval(playbackTimer);

        streamId = null;

        break;

      default:
        console.log("[CLIENT] Event:", message.type);

        break;
    }
  },
);

socket.on("close", () => {
  clearInterval(playbackTimer);

  console.log("[CLIENT] Disconnected");
});

socket.on("error", (error) => {
  console.error("[CLIENT] Error:", error.message);
});
