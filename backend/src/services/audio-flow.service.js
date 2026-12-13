import "dotenv/config";

import { randomUUID } from "node:crypto";

import { setTimeout as sleep } from "node:timers/promises";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const BUFFER_BYTES = Number(process.env.AUDIO_STREAM_BUFFER_BYTES || 8192);

const CREDIT_TIMEOUT_MS = Number(
  process.env.AUDIO_STREAM_CREDIT_TIMEOUT_MS || 10000,
);

// ==========================================
// 2. ACTIVE STREAMS
// ==========================================

const streams = new Map();

// ==========================================
// 3. CREATE ERROR
// ==========================================

function createError(message, statusCode = 500) {
  const error = new Error(message);

  error.statusCode = statusCode;

  return error;
}

// ==========================================
// 4. CREATE AUDIO FLOW
// ==========================================

export function createAudioFlow({ deviceId, connectionId }) {
  if (streams.has(deviceId)) {
    throw createError("Device already has an active audio stream", 409);
  }

  const flow = {
    streamId: randomUUID(),

    deviceId,

    connectionId,

    credit: 0,

    sentBytes: 0,

    returnedBytes: 0,

    initialized: false,

    closed: false,

    completed: false,

    endSent: false,

    controller: new AbortController(),

    createdAt: Date.now(),
  };

  streams.set(deviceId, flow);

  return flow;
}

// ==========================================
// 5. GET AUDIO FLOW
// ==========================================

export function getAudioFlow(deviceId) {
  return streams.get(deviceId) || null;
}

// ==========================================
// 6. ADD AUDIO CREDIT
// ==========================================

export function addAudioCredit({ deviceId, connectionId, streamId, bytes }) {
  const flow = getAudioFlow(deviceId);

  if (
    !flow ||
    flow.closed ||
    flow.streamId !== streamId ||
    flow.connectionId !== connectionId
  ) {
    return false;
  }

  if (!Number.isSafeInteger(bytes) || bytes <= 0 || bytes % 2 !== 0) {
    return false;
  }

  // Initial credit represents client capacity.

  if (!flow.initialized) {
    if (bytes !== BUFFER_BYTES) {
      return false;
    }

    flow.initialized = true;

    flow.credit = bytes;

    return true;
  }

  // Subsequent credits must represent
  // previously transmitted audio.

  const outstandingBytes = flow.sentBytes - flow.returnedBytes;

  if (bytes > outstandingBytes || flow.credit + bytes > BUFFER_BYTES) {
    return false;
  }

  flow.credit += bytes;

  flow.returnedBytes += bytes;

  return true;
}

// ==========================================
// 7. WAIT FOR AVAILABLE CREDIT
// ==========================================

export async function waitForAudioCredit(flow, requiredBytes) {
  const startedAt = performance.now();

  while (flow.credit < requiredBytes) {
    flow.controller.signal.throwIfAborted();

    if (flow.closed) {
      throw createError("Audio stream closed");
    }

    const elapsed = performance.now() - startedAt;

    if (elapsed >= CREDIT_TIMEOUT_MS) {
      throw createError("Audio credit timeout", 504);
    }

    await sleep(5, undefined, {
      signal: flow.controller.signal,
    });
  }

  flow.controller.signal.throwIfAborted();

  // Reserve buffer capacity before sending.

  flow.credit -= requiredBytes;

  flow.sentBytes += requiredBytes;

  return performance.now() - startedAt;
}

// ==========================================
// 8. PLAYBACK CONFIRMATION
// ==========================================

export function completeAudioFlow({
  deviceId,
  connectionId,
  streamId,
  playedBytes,
}) {
  const flow = getAudioFlow(deviceId);

  if (
    !flow ||
    flow.closed ||
    !flow.endSent ||
    flow.streamId !== streamId ||
    flow.connectionId !== connectionId
  ) {
    return false;
  }

  if (playedBytes !== flow.sentBytes || flow.returnedBytes !== flow.sentBytes) {
    return false;
  }

  flow.completed = true;

  return true;
}

// ==========================================
// 9. CANCEL STREAM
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
// 10. RELEASE STREAM
// ==========================================

export function releaseAudioFlow(flow) {
  flow.closed = true;

  if (streams.get(flow.deviceId) === flow) {
    streams.delete(flow.deviceId);
  }
}
