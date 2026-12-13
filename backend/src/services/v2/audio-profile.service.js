import "dotenv/config";

// ==========================================
// 1. CONFIGURATION
// ==========================================

const MIN_BUFFER_BYTES = Number(
  process.env.AUDIO_STREAM_V2_MIN_BUFFER_BYTES || 8192,
);

const MAX_BUFFER_BYTES = Number(
  process.env.AUDIO_STREAM_V2_MAX_BUFFER_BYTES || 131072,
);

const MIN_PREFILL_BYTES = Number(
  process.env.AUDIO_STREAM_V2_MIN_PREFILL_BYTES || 3200,
);

const MAX_PREFILL_BYTES = Number(
  process.env.AUDIO_STREAM_V2_MAX_PREFILL_BYTES || 32000,
);

const CHUNK_BYTES = Number(process.env.AUDIO_STREAM_V2_CHUNK_BYTES || 640);

const SAMPLE_RATE = 16000;
const CHANNELS = 1;
const BITS_PER_SAMPLE = 16;

const BYTES_PER_SECOND = 32000;

// ==========================================
// 2. ERROR HELPER
// ==========================================

function profileError(message) {
  const error = new Error(message);
  error.statusCode = 400;
  return error;
}

// ==========================================
// 3. VALIDATE INTEGER
// ==========================================

function isValidBytes(value, min, max) {
  return (
    Number.isSafeInteger(value) &&
    value >= min &&
    value <= max &&
    value % 2 === 0
  );
}

if (
  !isValidBytes(CHUNK_BYTES, 2, MIN_BUFFER_BYTES) ||
  MIN_BUFFER_BYTES > MAX_BUFFER_BYTES ||
  MIN_PREFILL_BYTES > MAX_PREFILL_BYTES
) {
  throw new Error("Invalid V2 audio configuration");
}

// ==========================================
// 4. NEGOTIATE AUDIO PROFILE
// ==========================================

export function negotiateAudioProfile(message) {
  const capabilities = message.capabilities;

  if (message.protocolVersion !== 2) {
    throw profileError("Unsupported protocol version");
  }

  if (!capabilities) {
    throw profileError("Missing hardware capabilities");
  }

  if (capabilities.websocketAudio !== true) {
    throw profileError("WebSocket audio not supported");
  }

  const bufferBytes = capabilities.audioBufferBytes;

  const prefillBytes = capabilities.audioPrefillBytes;

  const sampleRate = capabilities.sampleRate;

  const channels = capabilities.channels;

  const bitsPerSample = capabilities.bitsPerSample;

  if (!isValidBytes(bufferBytes, MIN_BUFFER_BYTES, MAX_BUFFER_BYTES)) {
    throw profileError("Invalid audio buffer capacity");
  }

  if (
    !isValidBytes(prefillBytes, MIN_PREFILL_BYTES, MAX_PREFILL_BYTES) ||
    prefillBytes > bufferBytes
  ) {
    throw profileError("Invalid audio prefill capacity");
  }

  if (
    sampleRate !== SAMPLE_RATE ||
    channels !== CHANNELS ||
    bitsPerSample !== BITS_PER_SAMPLE
  ) {
    throw profileError("Unsupported audio format");
  }

  return Object.freeze({
    protocolVersion: 2,

    hardware:
      typeof message.hardware === "string"
        ? message.hardware.slice(0, 64)
        : "unknown",

    format: "pcm_s16le",

    sampleRate,
    channels,
    bitsPerSample,

    bufferBytes,
    prefillBytes,

    chunkBytes: CHUNK_BYTES,

    bufferDurationMs: Number(
      ((bufferBytes / BYTES_PER_SECOND) * 1000).toFixed(2),
    ),

    prefillDurationMs: Number(
      ((prefillBytes / BYTES_PER_SECOND) * 1000).toFixed(2),
    ),
  });
}
