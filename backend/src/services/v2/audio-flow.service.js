import "dotenv/config";

import { randomUUID } from "node:crypto";

import { setTimeout as sleep } from "node:timers/promises";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const CREDIT_TIMEOUT_MS = Number(
  process.env.AUDIO_STREAM_V2_CREDIT_TIMEOUT_MS || 10000,
);

const streams = new Map();

// ==========================================
// 2. ERROR HELPER
// ==========================================

function createError(message, statusCode = 500) {
  const error = new Error(message);
  error.statusCode = statusCode;
  return error;
}

// ==========================================
// 3. CREATE FLOW
// ==========================================

export function createAudioFlow({ deviceId, connectionId, audioProfile }) {
  if (streams.has(deviceId)) {
    throw createError("Device already has an active audio stream", 409);
  }

  if (!audioProfile) {
    throw createError("Audio profile not negotiated", 409);
  }

  const flow = {
    streamId: randomUUID(),

    deviceId,
    connectionId,

    audioProfile,

    bufferBytes: audioProfile.bufferBytes,
    prefillBytes: audioProfile.prefillBytes,

    credit: 0,

    sentBytes: 0,
    returnedBytes: 0,

    initialized: false,
    closed: false,
    completed: false,
    endSent: false,

    playbackMetrics: null,

    controller: new AbortController(),

    createdAt: Date.now(),
  };

  streams.set(deviceId, flow);

  return flow;
}

// ==========================================
// 4. GET FLOW
// ==========================================

export function getAudioFlow(deviceId) {
  return streams.get(deviceId) || null;
}

// ==========================================
// 5. MATCH FLOW
// ==========================================

function matchesFlow(flow, connectionId, streamId) {
  return (
    flow &&
    !flow.closed &&
    !flow.completed &&
    flow.connectionId === connectionId &&
    flow.streamId === streamId
  );
}

// ==========================================
// 6. ADD AUDIO CREDIT
// ==========================================

export function addAudioCredit({ deviceId, connectionId, streamId, bytes }) {
  const flow = getAudioFlow(deviceId);

  if (!matchesFlow(flow, connectionId, streamId)) {
    return false;
  }

  if (!Number.isSafeInteger(bytes) || bytes <= 0 || bytes % 2 !== 0) {
    return false;
  }

  // Initial credit is specific
  // to the negotiated device capacity.

  if (!flow.initialized) {
    if (bytes !== flow.bufferBytes) {
      return false;
    }

    flow.initialized = true;
    flow.credit = bytes;

    return true;
  }

  const outstandingBytes = flow.sentBytes - flow.returnedBytes;

  if (bytes > outstandingBytes || flow.credit + bytes > flow.bufferBytes) {
    return false;
  }

  flow.credit += bytes;
  flow.returnedBytes += bytes;

  return true;
}

// ==========================================
// 7. WAIT FOR CREDIT
// ==========================================

export async function waitForAudioCredit(flow, requiredBytes) {
  const startedAt = performance.now();

  if (
    !Number.isSafeInteger(requiredBytes) ||
    requiredBytes <= 0 ||
    requiredBytes % 2 !== 0 ||
    requiredBytes > flow.bufferBytes
  ) {
    throw createError("Invalid credit request");
  }

  while (flow.credit < requiredBytes) {
    flow.controller.signal.throwIfAborted();

    if (flow.closed) {
      throw createError("Audio stream closed");
    }

    if (performance.now() - startedAt >= CREDIT_TIMEOUT_MS) {
      throw createError("Audio credit timeout", 504);
    }

    await sleep(5, undefined, { signal: flow.controller.signal });
  }

  flow.controller.signal.throwIfAborted();

  if (flow.closed) {
    throw createError("Audio stream closed");
  }

  flow.credit -= requiredBytes;
  flow.sentBytes += requiredBytes;

  return performance.now() - startedAt;
}

// ==========================================
// 8. NORMALIZE PLAYBACK METRICS
// ==========================================

function validMetric(value) {
  return Number.isSafeInteger(value) && value >= 0 ? value : null;
}

// ==========================================
// 9. PLAYBACK COMPLETION
// ==========================================

export function completeAudioFlow({
  deviceId,
  connectionId,
  streamId,
  playedBytes,
  underruns,
  overflows,
  firstPCMTimeMs,
  playbackStartTimeMs,
  maximumBufferedBytes,
  minimumFreeHeap,
  actualPlaybackDurationMs,
}) {
  const flow = getAudioFlow(deviceId);

  if (!matchesFlow(flow, connectionId, streamId) || !flow.endSent) {
    return false;
  }

  if (playedBytes !== flow.sentBytes || flow.returnedBytes !== flow.sentBytes) {
    return false;
  }

  flow.playbackMetrics = {
    playedBytes,

    underruns: validMetric(underruns),
    overflows: validMetric(overflows),

    firstPCMTimeMs: validMetric(firstPCMTimeMs),

    playbackStartTimeMs: validMetric(playbackStartTimeMs),

    maximumBufferedBytes: validMetric(maximumBufferedBytes),

    minimumFreeHeap: validMetric(minimumFreeHeap),

    actualPlaybackDurationMs: validMetric(actualPlaybackDurationMs),
  };

  flow.completed = true;

  return true;
}

// ==========================================
// 10. CANCEL FLOW
// ==========================================

export function cancelAudioFlow(deviceId, connectionId) {
  const flow = getAudioFlow(deviceId);

  if (!flow || flow.connectionId !== connectionId) {
    return false;
  }

  flow.closed = true;

  flow.controller.abort(new Error("Device disconnected"));

  return true;
}

// ==========================================
// 11. RELEASE FLOW
// ==========================================

export function releaseAudioFlow(flow) {
  flow.closed = true;

  if (streams.get(flow.deviceId) === flow) {
    streams.delete(flow.deviceId);
  }
}
