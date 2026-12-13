import dgram from "node:dgram";
import fs from "node:fs/promises";
import path from "node:path";
import { randomBytes, randomUUID } from "node:crypto";

const SAMPLE_RATE = 16000;

const FRAMES_PER_PACKET = 256;

const HEADER_SIZE = 12;

const MAX_PACKETS = 1500;

const MAX_SESSIONS = 5;

const SESSION_TTL = 120000;

const sessions = new Map();

const UDP_FINALIZE_TIMEOUT_MS = Number(
  process.env.UDP_FINALIZE_TIMEOUT_MS || 300,
);

const UDP_FINALIZE_CHECK_INTERVAL_MS = Number(
  process.env.UDP_FINALIZE_CHECK_INTERVAL_MS || 5,
);

const UDP_FINALIZE_DEBUG = process.env.UDP_FINALIZE_DEBUG === "true";

let socket;

function hasAllExpectedPackets(packets, expectedPackets) {
  if (packets.size < expectedPackets) {
    return false;
  }

  for (let sequence = 0; sequence < expectedPackets; sequence++) {
    if (!packets.has(sequence)) {
      return false;
    }
  }

  return true;
}

async function waitForUDPPackets({ session, expectedPackets }) {
  const startedAt = performance.now();

  const initialPackets = session.packets.size;

  let checks = 0;

  let completed = false;

  while (true) {
    checks++;

    completed = hasAllExpectedPackets(session.packets, expectedPackets);

    if (completed) {
      break;
    }

    const elapsed = performance.now() - startedAt;

    if (elapsed >= UDP_FINALIZE_TIMEOUT_MS) {
      break;
    }

    const remaining = UDP_FINALIZE_TIMEOUT_MS - elapsed;

    await new Promise((resolve) => {
      setTimeout(resolve, Math.min(UDP_FINALIZE_CHECK_INTERVAL_MS, remaining));
    });
  }

  let receivedPackets = 0;

  for (let sequence = 0; sequence < expectedPackets; sequence++) {
    if (session.packets.has(sequence)) {
      receivedPackets++;
    }
  }

  const waitingTimeMs = Number((performance.now() - startedAt).toFixed(2));

  const result = {
    completed,
    expectedPackets,
    initialPackets,
    receivedPackets,
    missingPackets: expectedPackets - receivedPackets,
    waitingTimeMs,
    checks,
    strategy: completed ? "packets_complete" : "timeout",
  };

  if (UDP_FINALIZE_DEBUG) {
    console.log("\n===== UDP FINALIZE PERFORMANCE =====");

    console.log("[UDP] Expected packets:", result.expectedPackets);

    console.log("[UDP] Initial packets:", result.initialPackets);

    console.log("[UDP] Received packets:", result.receivedPackets);

    console.log("[UDP] Missing packets:", result.missingPackets);

    console.log("[UDP] Waiting time:", `${result.waitingTimeMs} ms`);

    console.log("[UDP] Checks:", result.checks);

    console.log("[UDP] Strategy:", result.strategy);

    console.log("====================================");
  }

  return result;
}

// ==========================================
// ERROR HELPER
// ==========================================

function createError(message, statusCode = 400) {
  return Object.assign(new Error(message), { statusCode });
}

// ==========================================
// START UDP RECEIVER
// ==========================================

export async function startUDPReceiver() {
  socket = dgram.createSocket("udp4");

  socket.on("message", handlePacket);

  await new Promise((resolve, reject) => {
    socket.once("error", reject);

    socket.bind(
      Number(process.env.UDP_PORT || 5006),
      process.env.UDP_HOST || "0.0.0.0",
      () => {
        socket.removeListener("error", reject);

        resolve();
      },
    );
  });

  socket.on("error", (error) => {
    console.error("[UDP] Error:", error);
  });

  socket.setRecvBufferSize(1024 * 1024);

  console.log("[UDP] Receiver ready:", socket.address());
}

// ==========================================
// START RECORDING SESSION
// ==========================================

export function startUDPSession(deviceId, address) {
  if (sessions.size >= MAX_SESSIONS) {
    throw createError("Too many active sessions", 429);
  }

  let sessionId;

  do {
    sessionId = randomBytes(4).readUInt32LE();
  } while (sessionId === 0 || sessions.has(sessionId));

  sessions.set(sessionId, {
    sessionId,
    deviceId,
    address,

    packets: new Map(),

    receivedBytes: 0,

    duplicates: 0,

    finishing: false,

    startedAt: Date.now(),
    updatedAt: Date.now(),
  });

  console.log("[UDP] Session started:", sessionId);

  return sessionId;
}

// ==========================================
// RECEIVE UDP PACKET
// ==========================================

function handlePacket(message, remote) {
  if (message.length < HEADER_SIZE) {
    return;
  }

  const sessionId = message.readUInt32LE(0);

  const sequence = message.readUInt32LE(4);

  const frames = message.readUInt16LE(8);

  const session = sessions.get(sessionId);

  if (!session) {
    return;
  }

  if (remote.address !== session.address) {
    return;
  }

  if (sequence >= MAX_PACKETS || frames === 0 || frames > FRAMES_PER_PACKET) {
    return;
  }

  // Two int16 candidates per frame:
  // candidate A + candidate B
  const expectedLength = HEADER_SIZE + frames * 4;

  if (message.length !== expectedLength) {
    return;
  }

  if (session.packets.has(sequence)) {
    session.duplicates++;
    return;
  }

  const audio = Buffer.from(message.subarray(HEADER_SIZE));

  session.packets.set(sequence, audio);

  session.receivedBytes += audio.length;

  session.updatedAt = Date.now();
}

// ==========================================
// CREATE MONO WAV
// ==========================================

function createWav(samples) {
  const dataSize = samples.length * 2;

  const buffer = Buffer.alloc(44 + dataSize);

  buffer.write("RIFF", 0);
  buffer.writeUInt32LE(36 + dataSize, 4);
  buffer.write("WAVE", 8);

  buffer.write("fmt ", 12);
  buffer.writeUInt32LE(16, 16);

  // PCM
  buffer.writeUInt16LE(1, 20);

  // Mono
  buffer.writeUInt16LE(1, 22);

  buffer.writeUInt32LE(SAMPLE_RATE, 24);

  buffer.writeUInt32LE(SAMPLE_RATE * 2, 28);

  buffer.writeUInt16LE(2, 32);
  buffer.writeUInt16LE(16, 34);

  buffer.write("data", 36);
  buffer.writeUInt32LE(dataSize, 40);

  for (let i = 0; i < samples.length; i++) {
    buffer.writeInt16LE(samples[i], 44 + i * 2);
  }

  return buffer;
}

// ==========================================
// AUDIO STATISTICS
// ==========================================

function analyze(samples) {
  let sum = 0;
  let squared = 0;
  let nonZero = 0;

  for (const sample of samples) {
    sum += sample;
    squared += sample * sample;

    if (sample !== 0) {
      nonZero++;
    }
  }

  const count = samples.length || 1;

  const mean = sum / count;

  const rms = Math.sqrt(Math.max(0, squared / count - mean * mean));

  return {
    rms,
    mean,
    nonZero,
    nonZeroPercent: (nonZero / count) * 100,
  };
}

// ==========================================
// NORMALIZE AUDIO
// ==========================================

function normalize(samples) {
  const stats = analyze(samples);

  let peak = 0;

  for (const sample of samples) {
    peak = Math.max(peak, Math.abs(sample - stats.mean));
  }

  if (peak === 0) {
    return samples;
  }

  const gain = Math.min(32, 28000 / peak);

  return Int16Array.from(samples, (sample) =>
    Math.max(-32768, Math.min(32767, Math.round((sample - stats.mean) * gain))),
  );
}

// ==========================================
// FINISH RECORDING
// ==========================================

export async function finishUDPSession({
  sessionId,
  deviceId,
  totalPackets,
  totalFrames,
  durationMs,
}) {
  const finalizeStartedAt = performance.now();

  // ==========================================
  // 1. SESSION VALIDATION
  // ==========================================

  const session = sessions.get(sessionId);

  if (!session) {
    throw createError("Session not found", 404);
  }

  if (session.deviceId !== deviceId) {
    throw createError("Invalid device", 403);
  }

  if (session.finishing) {
    throw createError("Already finishing", 409);
  }

  // ==========================================
  // 2. RECORDING METADATA VALIDATION
  // ==========================================

  if (
    !Number.isInteger(totalPackets) ||
    totalPackets <= 0 ||
    totalPackets > MAX_PACKETS ||
    !Number.isInteger(totalFrames) ||
    totalFrames <= 0 ||
    Math.ceil(totalFrames / FRAMES_PER_PACKET) !== totalPackets ||
    !Number.isFinite(durationMs) ||
    durationMs < 1 ||
    durationMs > 30000
  ) {
    throw createError("Invalid recording metadata");
  }

  session.finishing = true;

  try {
    // ==========================================
    // 3. DYNAMIC UDP WAITING
    // ==========================================

    // Do not wait if all packets have arrived.
    // Otherwise wait until complete or timeout.

    const finalizePerformance = await waitForUDPPackets({
      session,
      expectedPackets: totalPackets,
    });

    // ==========================================
    // 4. RECONSTRUCT AUDIO
    // ==========================================

    const reconstructStartedAt = performance.now();

    const channelA = new Int16Array(totalFrames);

    const channelB = new Int16Array(totalFrames);

    let missingPackets = 0;

    let missingFrames = 0;

    for (let sequence = 0; sequence < totalPackets; sequence++) {
      const packet = session.packets.get(sequence);

      const offset = sequence * FRAMES_PER_PACKET;

      const expectedFrames = Math.min(FRAMES_PER_PACKET, totalFrames - offset);

      // Fill missing packets with silence.

      if (!packet) {
        missingPackets++;

        missingFrames += expectedFrames;

        continue;
      }

      const frames = Math.min(Math.floor(packet.length / 4), expectedFrames);

      for (let i = 0; i < frames; i++) {
        channelA[offset + i] = packet.readInt16LE(i * 4);

        channelB[offset + i] = packet.readInt16LE(i * 4 + 2);
      }

      missingFrames += expectedFrames - frames;
    }

    if (missingFrames === totalFrames) {
      throw createError("No UDP audio received");
    }

    const reconstructTimeMs = Number(
      (performance.now() - reconstructStartedAt).toFixed(2),
    );

    // ==========================================
    // 5. ANALYZE AUDIO CHANNELS
    // ==========================================

    const analyzeStartedAt = performance.now();

    const statsA = analyze(channelA);

    const statsB = analyze(channelB);

    const selectedChannel = statsA.nonZero > statsB.nonZero ? "A" : "B";

    const selected = selectedChannel === "A" ? channelA : channelB;

    const analyzeTimeMs = Number(
      (performance.now() - analyzeStartedAt).toFixed(2),
    );

    // ==========================================
    // 6. CREATE RECORDING DIRECTORY
    // ==========================================

    const id = randomUUID();

    const directory = path.resolve("recordings", id);

    const directoryStartedAt = performance.now();

    await fs.mkdir(directory, {
      recursive: true,
    });

    const directoryTimeMs = Number(
      (performance.now() - directoryStartedAt).toFixed(2),
    );

    // ==========================================
    // 7. NORMALIZE AND GENERATE WAV
    // ==========================================

    const wavStartedAt = performance.now();

    const recordingWav = createWav(normalize(selected));

    const channelAWav = createWav(normalize(channelA));

    const channelBWav = createWav(normalize(channelB));

    const wavGenerationTimeMs = Number(
      (performance.now() - wavStartedAt).toFixed(2),
    );

    // ==========================================
    // 8. SAVE WAV FILES
    // ==========================================

    const fileWriteStartedAt = performance.now();

    await Promise.all([
      fs.writeFile(path.join(directory, "recording.wav"), recordingWav),

      fs.writeFile(path.join(directory, "channel-a.wav"), channelAWav),

      fs.writeFile(path.join(directory, "channel-b.wav"), channelBWav),
    ]);

    const fileWriteTimeMs = Number(
      (performance.now() - fileWriteStartedAt).toFixed(2),
    );

    // ==========================================
    // 9. CALCULATE AUDIO STATISTICS
    // ==========================================

    const captureRate = totalFrames / (durationMs / 1000);

    const audioDurationMs = (totalFrames / SAMPLE_RATE) * 1000;

    const receivedPackets = totalPackets - missingPackets;

    const packetLossPercent = (missingPackets / totalPackets) * 100;

    const frameLossPercent = (missingFrames / totalFrames) * 100;

    // ==========================================
    // 10. PERFORMANCE METADATA
    // ==========================================

    const totalFinalizeMs = Number(
      (performance.now() - finalizeStartedAt).toFixed(2),
    );

    const performanceMetrics = {
      udpFinalize: finalizePerformance,

      reconstructTimeMs,

      analyzeTimeMs,

      directoryTimeMs,

      wavGenerationTimeMs,

      fileWriteTimeMs,

      totalFinalizeMs,
    };

    // ==========================================
    // 11. RECORDING METADATA
    // ==========================================

    const metadata = {
      id,

      deviceId,

      transport: "UDP",

      sampleRate: SAMPLE_RATE,

      selectedChannel,

      durationMs,

      audioDurationMs,

      captureRate,

      totalFrames,

      expectedPackets: totalPackets,

      missingPackets,

      missingFrames,

      receivedPackets,

      packetLossPercent,

      frameLossPercent,

      receivedBytes: session.receivedBytes,

      duplicates: session.duplicates,

      channelA: statsA,

      channelB: statsB,

      performance: performanceMetrics,

      createdAt: new Date().toISOString(),
    };

    // ==========================================
    // 12. SAVE METADATA
    // ==========================================

    const metadataStartedAt = performance.now();

    await fs.writeFile(
      path.join(directory, "metadata.json"),
      JSON.stringify(metadata, null, 2),
    );

    const metadataWriteTimeMs = Number(
      (performance.now() - metadataStartedAt).toFixed(2),
    );

    const actualFinalizeTimeMs = Number(
      (performance.now() - finalizeStartedAt).toFixed(2),
    );

    // ==========================================
    // 13. PERFORMANCE LOGGING
    // ==========================================

    if (UDP_FINALIZE_DEBUG) {
      console.log("\n========== UDP RECORDING PERFORMANCE ==========");

      console.log("[UDP] Recording ID:", id);

      console.log("[UDP] Device ID:", deviceId);

      console.log("[UDP] Expected packets:", totalPackets);

      console.log("[UDP] Received packets:", receivedPackets);

      console.log("[UDP] Missing packets:", missingPackets);

      console.log("[UDP] Packet loss:", `${packetLossPercent.toFixed(2)}%`);

      console.log(
        "[UDP] Waiting time:",
        `${finalizePerformance.waitingTimeMs} ms`,
      );

      console.log("[UDP] Reconstruct time:", `${reconstructTimeMs} ms`);

      console.log("[UDP] Analyze time:", `${analyzeTimeMs} ms`);

      console.log("[UDP] Directory time:", `${directoryTimeMs} ms`);

      console.log("[UDP] WAV generation:", `${wavGenerationTimeMs} ms`);

      console.log("[UDP] File write:", `${fileWriteTimeMs} ms`);

      console.log("[UDP] Metadata write:", `${metadataWriteTimeMs} ms`);

      console.log("[UDP] Total finalize:", `${actualFinalizeTimeMs} ms`);

      console.log("[UDP] Strategy:", finalizePerformance.strategy);

      console.log("===============================================\n");
    }

    // ==========================================
    // 14. RECORDING COMPLETED
    // ==========================================

    console.log("[UDP] Recording completed:", metadata);

    return metadata;
  } finally {
    // Always clean up the session.

    sessions.delete(sessionId);
  }
}

// ==========================================
// ABORT SESSION
// ==========================================

export function abortUDPSession(sessionId, deviceId) {
  const session = sessions.get(sessionId);

  if (session && session.deviceId === deviceId) {
    sessions.delete(sessionId);
  }
}

// ==========================================
// CLEANUP
// ==========================================

setInterval(() => {
  const now = Date.now();

  for (const [id, session] of sessions) {
    if (!session.finishing && now - session.updatedAt > SESSION_TTL) {
      sessions.delete(id);
    }
  }
}, 30000).unref();
