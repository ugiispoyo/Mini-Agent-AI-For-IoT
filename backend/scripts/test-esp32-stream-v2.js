import "dotenv/config";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const DEVICE_ID = "mini-ai-esp32-v2-001";

const API_URL = "http://127.0.0.1:5005/api/v2/audio/stream/test";

const text = process.argv.slice(2).join(" ") || "Halo, saya Ruma.";

// ==========================================
// 2. START BENCHMARK
// ==========================================

const startedAt = performance.now();

console.log("\n===== ESP32 V2 STREAM TEST =====");

console.log("Device ID:", DEVICE_ID);
console.log("Endpoint:", API_URL);
console.log("Text:", text);

try {
  const response = await fetch(API_URL, {
    method: "POST",

    headers: {
      "Content-Type": "application/json",
      "x-device-id": DEVICE_ID,
      "x-device-token": process.env.DEVICE_TOKEN,
    },

    body: JSON.stringify({
      text,
    }),

    signal: AbortSignal.timeout(130000),
  });

  const result = await response.json();

  console.log("HTTP Status:", response.status);

  console.log(JSON.stringify(result, null, 2));

  console.log(
    "Total request time:",
    (performance.now() - startedAt).toFixed(2),
    "ms",
  );

  if (result.success) {
    console.log("\n===== PLAYBACK PERFORMANCE =====");

    console.log("First PCM:", result.metrics?.firstPCMTimeMs, "ms");

    console.log("First packet:", result.metrics?.firstPacketTimeMs, "ms");

    console.log("Playback start:", result.playback?.playbackStartTimeMs, "ms");

    console.log("Buffer capacity:", result.audioProfile?.bufferBytes, "bytes");

    console.log("Underruns:", result.playback?.underruns);

    console.log("Overflows:", result.playback?.overflows);

    console.log(
      "Minimum free heap:",
      result.playback?.minimumFreeHeap,
      "bytes",
    );
  }

  const passed =
    response.ok &&
    result.success === true &&
    result.quality?.byteMismatch === false &&
    result.quality?.underrunFree === true &&
    result.quality?.overflowFree === true;

  console.log("Benchmark result:", passed ? "PASS" : "FAIL");

  console.log("============================");

  if (!passed) {
    process.exitCode = 1;
  }
} catch (error) {
  console.error("[ERROR]", error.message);

  process.exitCode = 1;
}
