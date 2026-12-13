import "dotenv/config";

import WebSocket from "ws";

// ==========================================
// CONFIG
// ==========================================

const URL = "ws://127.0.0.1:5005/ws/device";

const DEVICE_ID = "mini-ai-test-001";

const DEVICE_TOKEN = process.env.DEVICE_TOKEN;

// ==========================================
// CONNECTION
// ==========================================

const socket = new WebSocket(URL, {
  headers: {
    "x-device-id": DEVICE_ID,

    "x-device-token": DEVICE_TOKEN,
  },

  perMessageDeflate: false,
});

let pingTimer = null;

let receivedPongs = 0;

let pingStartedAt = null;

// ==========================================
// SEND PING
// ==========================================

function sendPing() {
  if (socket.readyState !== WebSocket.OPEN) {
    return;
  }

  pingStartedAt = performance.now();

  socket.send(
    JSON.stringify({
      type: "ping",

      timestamp: Date.now(),
    }),
  );
}

// ==========================================
// CONNECTED
// ==========================================

socket.on("open", () => {
  console.log("[TEST] WebSocket connected");

  socket.send(
    JSON.stringify({
      type: "device.info",

      firmwareVersion: "7.4-test",

      freeHeap: 28000,
    }),
  );

  sendPing();

  pingTimer = setInterval(sendPing, 2000);
});

// ==========================================
// MESSAGE
// ==========================================

socket.on("message", (data, isBinary) => {
  if (isBinary) {
    console.log("[TEST] Binary:", data.length, "bytes");

    return;
  }

  const message = JSON.parse(data.toString());

  if (message.type === "pong") {
    const latency = (performance.now() - pingStartedAt).toFixed(2);

    receivedPongs++;

    console.log("[TEST] Pong latency:", latency, "ms");

    if (receivedPongs >= 10) {
      console.log("[TEST] All ping tests completed");

      socket.close();
    }

    return;
  }

  console.log("[TEST] Event:", message);
});

// ==========================================
// DISCONNECTED
// ==========================================

socket.on("close", () => {
  if (pingTimer) {
    clearInterval(pingTimer);
  }

  console.log("[TEST] Disconnected");
});

// ==========================================
// ERROR
// ==========================================

socket.on("error", (error) => {
  console.error("[TEST] Error:", error.message);
});
