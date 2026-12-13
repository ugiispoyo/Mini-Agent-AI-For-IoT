import "dotenv/config";
import WebSocket from "ws";

const DEVICE_ID = "mini-ai-esp32-v2-debug";

const ws = new WebSocket("ws://127.0.0.1:5005/ws/v2/device", "arduino", {
  headers: {
    "x-device-id": DEVICE_ID,
    "x-device-token": process.env.DEVICE_TOKEN,
  },
});

ws.on("open", () => {
  console.log("[WS V2] Connected");
});

ws.on("message", (data, isBinary) => {
  if (isBinary) {
    console.log("[BINARY]", data.length);
    return;
  }

  const message = JSON.parse(data.toString());

  console.log("[RECEIVED]", JSON.stringify(message, null, 2));

  if (message.type === "device.connected") {
    ws.send(
      JSON.stringify({
        type: "device.info",
        hardware: "esp32",
        firmwareVersion: "debug-2.0.0",
        protocolVersion: 2,
        freeHeap: 200000,

        capabilities: {
          websocketAudio: true,
          httpAudio: false,
          udpRecording: false,
          audioBufferBytes: 32768,
          audioPrefillBytes: 6400,
          sampleRate: 16000,
          channels: 1,
          bitsPerSample: 16,
        },
      }),
    );
  }
});

ws.on("unexpected-response", (request, response) => {
  console.error("[HTTP ERROR]", response.statusCode, response.statusMessage);

  response.on("data", (chunk) => {
    console.error(chunk.toString());
  });
});

ws.on("error", (error) => {
  console.error("[WS ERROR]", error.message);
});

ws.on("close", (code, reason) => {
  console.log("[WS CLOSED]", code, reason.toString());
});
