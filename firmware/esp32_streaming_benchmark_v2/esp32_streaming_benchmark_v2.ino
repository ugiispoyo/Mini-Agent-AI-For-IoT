#include <Arduino.h>
#include <WiFi.h>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <ESP_I2S.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

// ==========================================
// 1. CONFIGURATION
// ==========================================

#define FIRMWARE_VERSION "esp32-stream-benchmark-2.0.0"

#define WIFI_SSID "yaya2"
#define WIFI_PASSWORD "@2026U91N14Y4y4!"

#define DEVICE_ID "mini-ai-esp32-v2-001"
#define DEVICE_TOKEN "testdtdsd"

#define WS_HOST "192.168.1.17"
#define WS_PORT 5005
#define WS_PATH "/ws/v2/device"

#define SAMPLE_RATE 16000

#define SPEAKER_BCLK 27
#define SPEAKER_WS 14
#define SPEAKER_DIN 32

#define AUDIO_BUFFER_BYTES 32768
#define AUDIO_PREFILL_BYTES 6400
#define AUDIO_CHUNK_BYTES 640

#define AUDIO_TIMEOUT_MS 15000
#define WS_RECONNECT_MS 2000

// ==========================================
// 2. GLOBAL OBJECTS
// ==========================================

WebSocketsClient webSocket;
I2SClass speaker;

SemaphoreHandle_t audioMutex;

TaskHandle_t playbackTaskHandle = nullptr;

char wsHeaders[256];

bool wsConnected = false;
bool wsAuthenticated = false;
bool reconnectRequired = false;

bool wsProfileReady = false;

// ==========================================
// 3. AUDIO RING BUFFER
// ==========================================

uint8_t audioBuffer[AUDIO_BUFFER_BYTES];

size_t readPosition = 0;
size_t writePosition = 0;
size_t bufferedBytes = 0;

// ==========================================
// 4. STREAM STATE
// ==========================================

struct AudioState {

  bool active;
  bool started;
  bool ended;
  bool completed;
  bool failed;
  bool workerBusy;

  char streamId[64];

  uint32_t receivedBytes;
  uint32_t playedBytes;
  uint32_t expectedBytes;
  uint32_t pendingCredit;

  uint32_t receivedPackets;
  uint32_t expectedPackets;

  uint32_t maximumBufferedBytes;
  uint32_t underruns;
  uint32_t overflows;

  uint32_t startedAt;
  uint32_t firstPCMAt;
  uint32_t playbackStartedAt;
  uint32_t playbackFinishedAt;
  uint32_t lastAudioAt;

  uint32_t firstPCMTimeMs;
  uint32_t playbackStartTimeMs;
};

AudioState audio = {};

// ==========================================
// 5. MUTEX HELPERS
// ==========================================

void lockAudio() {

  xSemaphoreTake(
    audioMutex,
    portMAX_DELAY);
}

void unlockAudio() {

  xSemaphoreGive(audioMutex);
}

// ==========================================
// 6. SEND WEBSOCKET JSON
// ==========================================

// Only call from Arduino loop task.

bool sendJSON(JsonDocument& doc) {

  if (!wsConnected) {
    return false;
  }

  char buffer[1024];

  size_t required = measureJson(doc);

  if (required >= sizeof(buffer)) {
    return false;
  }

  size_t length = serializeJson(
    doc,
    buffer,
    sizeof(buffer));

  return webSocket.sendTXT(
    buffer,
    length);
}

// ==========================================
// 7. SEND AUDIO CREDIT
// ==========================================

bool sendAudioCredit(
  const char* streamId,
  uint32_t bytes) {

  if (bytes == 0) {
    return true;
  }

  JsonDocument doc;

  doc["type"] = "audio.credit";
  doc["streamId"] = streamId;
  doc["bytes"] = bytes;

  return sendJSON(doc);
}

// ==========================================
// 8. MARK STREAM FAILURE
// ==========================================

void failAudio() {

  lockAudio();

  audio.failed = true;

  unlockAudio();
}

// ==========================================
// 9. RESET AUDIO STATE
// ==========================================

// Must be called with audioMutex locked.
// Do not reset while playback worker is busy.

void resetAudioState() {

  memset(
    &audio,
    0,
    sizeof(audio));

  readPosition = 0;
  writePosition = 0;
  bufferedBytes = 0;
}

// ==========================================
// 10. RING BUFFER WRITE
// ==========================================

// Caller must hold audioMutex.

bool writeRingBuffer(
  const uint8_t* data,
  size_t length) {

  if (
    length > AUDIO_BUFFER_BYTES - bufferedBytes) {
    return false;
  }

  size_t firstPart = min(
    length,
    AUDIO_BUFFER_BYTES - writePosition);

  memcpy(
    audioBuffer + writePosition,
    data,
    firstPart);

  size_t remaining =
    length - firstPart;

  if (remaining > 0) {

    memcpy(
      audioBuffer,
      data + firstPart,
      remaining);
  }

  writePosition =
    (writePosition + length) % AUDIO_BUFFER_BYTES;

  bufferedBytes += length;

  return true;
}

// ==========================================
// 11. RING BUFFER READ
// ==========================================

// Caller must hold audioMutex.

size_t readRingBuffer(
  uint8_t* output,
  size_t length) {

  length = min(
    length,
    bufferedBytes);

  // Preserve complete 16-bit PCM samples.

  length -= length % 2;

  if (length == 0) {
    return 0;
  }

  size_t firstPart = min(
    length,
    AUDIO_BUFFER_BYTES - readPosition);

  memcpy(
    output,
    audioBuffer + readPosition,
    firstPart);

  size_t remaining =
    length - firstPart;

  if (remaining > 0) {

    memcpy(
      output + firstPart,
      audioBuffer,
      remaining);
  }

  readPosition =
    (readPosition + length) % AUDIO_BUFFER_BYTES;

  bufferedBytes -= length;

  return length;
}

// ==========================================
// 12. INITIALIZE SPEAKER
// ==========================================

bool initSpeaker() {

  speaker.setPins(
    SPEAKER_BCLK,
    SPEAKER_WS,
    SPEAKER_DIN);

  bool success = speaker.begin(
    I2S_MODE_STD,
    SAMPLE_RATE,
    I2S_DATA_BIT_WIDTH_16BIT,
    I2S_SLOT_MODE_STEREO);

  if (!success) {

    Serial.println(
      "[I2S] Initialization failed");

    return false;
  }

  Serial.println(
    "[I2S] Speaker initialized");

  return true;
}

// ==========================================
// 13. WRITE PCM TO I2S
// ==========================================

bool writePCMToSpeaker(
  const uint8_t* pcm,
  size_t length) {

  // 640 mono bytes become
  // 1280 stereo bytes.

  int16_t stereoBuffer[AUDIO_CHUNK_BYTES];

  size_t samples = length / 2;

  for (
    size_t i = 0;
    i < samples;
    i++) {

    uint16_t raw =
      (uint16_t)pcm[i * 2] | ((uint16_t)pcm[i * 2 + 1] << 8);

    int16_t sample =
      (int16_t)raw;

    stereoBuffer[i * 2] =
      sample;

    stereoBuffer[i * 2 + 1] =
      sample;
  }

  size_t expectedBytes =
    samples * 2 * sizeof(int16_t);

  size_t writtenBytes =
    speaker.write(
      (uint8_t*)stereoBuffer,
      expectedBytes);

  return writtenBytes == expectedBytes;
}

// ==========================================
// 14. DRAIN I2S
// ==========================================

bool drainSpeaker() {

  // Write trailing silence to allow
  // previously queued PCM to leave DMA.

  int16_t silence[320] = {};

  for (int i = 0; i < 12; i++) {

    size_t written = speaker.write(
      (uint8_t*)silence,
      sizeof(silence));

    if (written != sizeof(silence)) {
      return false;
    }
  }

  return true;
}

// ==========================================
// 15. PLAYBACK TASK
// ==========================================

void playbackTask(void* parameter) {

  uint8_t pcm[AUDIO_CHUNK_BYTES];

  bool speakerReady = false;
  bool rebuffering = false;

  while (true) {

    lockAudio();

    if (audio.failed) {

      bool mustStop = speakerReady;

      unlockAudio();

      if (mustStop) {

        speaker.end();
        speakerReady = false;
      }

      rebuffering = false;

      lockAudio();

      audio.workerBusy = false;

      unlockAudio();

      vTaskDelay(pdMS_TO_TICKS(5));

      continue;
    }

    if (
      !audio.active || audio.completed) {

      unlockAudio();

      vTaskDelay(pdMS_TO_TICKS(2));

      continue;
    }

    // Wait for the initial pre-buffer.

    if (!audio.started) {

      bool ready =
        bufferedBytes >= AUDIO_PREFILL_BYTES || (audio.ended && bufferedBytes > 0);

      if (!ready) {

        unlockAudio();

        vTaskDelay(pdMS_TO_TICKS(2));

        continue;
      }

      audio.workerBusy = true;

      unlockAudio();

      if (!initSpeaker()) {

        failAudio();

        continue;
      }

      speakerReady = true;

      lockAudio();

      if (audio.failed) {

        unlockAudio();

        continue;
      }

      audio.started = true;

      audio.playbackStartedAt =
        millis();

      audio.playbackStartTimeMs =
        audio.playbackStartedAt - audio.startedAt;

      uint32_t startLatency =
        audio.playbackStartTimeMs;

      size_t initialBuffer =
        bufferedBytes;

      unlockAudio();

      Serial.printf(
        "[PLAYBACK] Started: %u ms\n",
        startLatency);

      Serial.printf(
        "[PLAYBACK] Initial buffer: %u bytes\n",
        (unsigned int)initialBuffer);

      continue;
    }

    // All PCM has been submitted.

    if (
      audio.ended && bufferedBytes == 0) {

      bool correct =
        audio.playedBytes == audio.expectedBytes && audio.receivedBytes == audio.expectedBytes;

      unlockAudio();

      bool drained = drainSpeaker();

      speaker.end();

      speakerReady = false;
      rebuffering = false;

      lockAudio();

      if (
        audio.failed || !correct || !drained) {

        audio.failed = true;

      } else {

        audio.playbackFinishedAt =
          millis();

        audio.completed = true;
      }

      audio.workerBusy = false;

      unlockAudio();

      continue;
    }

    // Recover from a depleted buffer.

    if (rebuffering) {

      bool ready =
        bufferedBytes >= AUDIO_PREFILL_BYTES || audio.ended;

      if (!ready) {

        unlockAudio();

        vTaskDelay(pdMS_TO_TICKS(2));

        continue;
      }

      rebuffering = false;
    }

    // Wait for enough audio.

    if (
      bufferedBytes < AUDIO_CHUNK_BYTES && !audio.ended) {

      audio.underruns++;

      rebuffering = true;

      unlockAudio();

      vTaskDelay(pdMS_TO_TICKS(2));

      continue;
    }

    size_t bytes = readRingBuffer(
      pcm,
      sizeof(pcm));

    unlockAudio();

    if (bytes == 0) {

      vTaskDelay(pdMS_TO_TICKS(2));

      continue;
    }

    // Blocking I2S write runs in
    // a separate FreeRTOS task.

    bool written =
      writePCMToSpeaker(
        pcm,
        bytes);

    if (!written) {

      failAudio();

      continue;
    }

    lockAudio();

    if (!audio.failed) {

      audio.playedBytes += bytes;

      // Credit is returned after data
      // has been accepted by I2S.

      audio.pendingCredit += bytes;
    }

    unlockAudio();

    taskYIELD();
  }
}

// ==========================================
// 16. HANDLE AUDIO START
// ==========================================

void handleAudioStart(
  JsonDocument& doc) {

  const char* streamId =
    doc["streamId"] | "";

  const char* format =
    doc["format"] | "";

  uint32_t sampleRate =
    doc["sampleRate"] | 0;

  uint32_t channels =
    doc["channels"] | 0;

  uint32_t bits =
    doc["bitsPerSample"] | 0;

  uint32_t bufferBytes =
    doc["bufferBytes"] | 0;

  uint32_t prefillBytes =
    doc["prefillBytes"] | 0;

  uint32_t chunkBytes =
    doc["chunkBytes"] | 0;

  bool valid =
    wsAuthenticated && wsProfileReady && strlen(streamId) > 0 && strlen(streamId) < 64 && strcmp(format, "pcm_s16le") == 0 && sampleRate == SAMPLE_RATE && channels == 1 && bits == 16 && bufferBytes == AUDIO_BUFFER_BYTES && prefillBytes == AUDIO_PREFILL_BYTES && chunkBytes == AUDIO_CHUNK_BYTES;

  if (!valid) {

    Serial.println(
      "[AUDIO] Unsupported configuration");

    reconnectRequired = true;

    return;
  }

  lockAudio();

  if (
    audio.active || audio.workerBusy) {

    unlockAudio();

    reconnectRequired = true;

    return;
  }

  resetAudioState();

  snprintf(
    audio.streamId,
    sizeof(audio.streamId),
    "%s",
    streamId);

  audio.active = true;

  audio.startedAt = millis();

  audio.lastAudioAt = millis();

  unlockAudio();

  Serial.println();
  Serial.println(
    "===== AUDIO STREAM START =====");

  Serial.printf(
    "Stream ID: %s\n",
    streamId);

  Serial.printf(
    "Buffer: %u bytes\n",
    AUDIO_BUFFER_BYTES);

  Serial.printf(
    "Free heap: %u bytes\n",
    ESP.getFreeHeap());

  // Give the server initial
  // ring buffer capacity.

  if (
    !sendAudioCredit(
      streamId,
      AUDIO_BUFFER_BYTES)) {

    failAudio();
  }
}

// ==========================================
// 17. HANDLE BINARY AUDIO
// ==========================================

void handleBinaryAudio(
  uint8_t* payload,
  size_t length) {

  lockAudio();

  if (
    !audio.active || audio.failed || audio.ended || length == 0 || length > AUDIO_CHUNK_BYTES || length % 2 != 0) {

    audio.failed = true;

    unlockAudio();

    return;
  }

  if (
    !writeRingBuffer(
      payload,
      length)) {

    audio.overflows++;

    audio.failed = true;

    unlockAudio();

    return;
  }

  bool firstPacket =
    audio.receivedPackets == 0;

  if (firstPacket) {

    audio.firstPCMAt = millis();

    audio.firstPCMTimeMs =
      audio.firstPCMAt - audio.startedAt;
  }

  audio.receivedBytes += length;

  audio.receivedPackets++;

  audio.lastAudioAt = millis();

  audio.maximumBufferedBytes =
    max(
      audio.maximumBufferedBytes,
      (uint32_t)bufferedBytes);

  uint32_t firstPCMTime =
    audio.firstPCMTimeMs;

  unlockAudio();

  if (firstPacket) {

    Serial.printf(
      "[AUDIO] First PCM: %u ms\n",
      firstPCMTime);
  }
}

// ==========================================
// 18. HANDLE AUDIO END
// ==========================================

void handleAudioEnd(
  JsonDocument& doc) {

  const char* streamId =
    doc["streamId"] | "";

  uint32_t totalBytes =
    doc["totalBytes"] | 0;

  uint32_t totalPackets =
    doc["totalPackets"] | 0;

  lockAudio();

  bool valid =
    audio.active && !audio.failed && strcmp(streamId, audio.streamId) == 0 && totalBytes > 0 && totalBytes == audio.receivedBytes && totalPackets == audio.receivedPackets;

  if (!valid) {

    audio.failed = true;

    unlockAudio();

    return;
  }

  audio.expectedBytes =
    totalBytes;

  audio.expectedPackets =
    totalPackets;

  audio.ended = true;

  unlockAudio();

  Serial.printf(
    "[AUDIO] End received: %u bytes\n",
    totalBytes);
}

// ==========================================
// 19. SEND DEVICE INFORMATION
// ==========================================

void sendDeviceInfo() {

  JsonDocument doc;

  doc["type"] = "device.info";

  doc["hardware"] = "esp32";

  doc["firmwareVersion"] =
    FIRMWARE_VERSION;

  doc["protocolVersion"] = 2;

  doc["chipModel"] =
    ESP.getChipModel();

  doc["cpuCores"] =
    ESP.getChipCores();

  doc["cpuFrequency"] =
    ESP.getCpuFreqMHz();

  doc["freeHeap"] =
    ESP.getFreeHeap();

  doc["maxFreeBlock"] =
    ESP.getMaxAllocHeap();

  doc["psramBytes"] =
    ESP.getPsramSize();

  doc["wifiRSSI"] =
    WiFi.RSSI();

  JsonObject capabilities =
    doc["capabilities"].to<JsonObject>();

  capabilities["websocketAudio"] =
    true;

  capabilities["httpAudio"] =
    false;

  // Microphone is not enabled
  // in this benchmark firmware yet.

  capabilities["udpRecording"] =
    false;

  capabilities["audioBufferBytes"] =
    AUDIO_BUFFER_BYTES;

  capabilities["audioPrefillBytes"] =
    AUDIO_PREFILL_BYTES;

  capabilities["sampleRate"] =
    SAMPLE_RATE;

  capabilities["channels"] = 1;

  capabilities["bitsPerSample"] = 16;

  if (!sendJSON(doc)) {

    Serial.println(
      "[WS V2] Failed to send capabilities");

    reconnectRequired = true;

  } else {

    Serial.println(
      "[WS V2] Hardware capabilities sent");
  }
}

void handleDeviceConfig(
  JsonDocument& doc) {

  if (!wsAuthenticated) {
    reconnectRequired = true;
    return;
  }

  bool success =
    doc["success"] | false;

  if (!success) {

    Serial.printf(
      "[WS V2] Negotiation rejected: %s\n",
      doc["message"] | "Unknown error");

    wsProfileReady = false;

    reconnectRequired = true;

    return;
  }

  JsonObject config =
    doc["audio"].as<JsonObject>();

  uint32_t bufferBytes =
    config["bufferBytes"] | 0;

  uint32_t prefillBytes =
    config["prefillBytes"] | 0;

  uint32_t sampleRate =
    config["sampleRate"] | 0;

  uint32_t channels =
    config["channels"] | 0;

  uint32_t bitsPerSample =
    config["bitsPerSample"] | 0;

  uint32_t chunkBytes =
    config["chunkBytes"] | 0;

  uint32_t protocolVersion =
    doc["protocolVersion"] | 0;

  const char* format =
    config["format"] | "";

  bool valid =
    protocolVersion == 2 && strcmp(format, "pcm_s16le") == 0 && bufferBytes == AUDIO_BUFFER_BYTES && prefillBytes == AUDIO_PREFILL_BYTES && sampleRate == SAMPLE_RATE && channels == 1 && bitsPerSample == 16 && chunkBytes == AUDIO_CHUNK_BYTES;

  if (!valid) {

    Serial.println(
      "[WS V2] Invalid negotiated profile");

    wsProfileReady = false;

    reconnectRequired = true;

    return;
  }

  wsProfileReady = true;

  Serial.println();

  Serial.println(
    "===== NEGOTIATED AUDIO PROFILE =====");

  Serial.printf(
    "Protocol: %u\n",
    protocolVersion);

  Serial.printf(
    "Buffer: %u bytes\n",
    bufferBytes);

  Serial.printf(
    "Prefill: %u bytes\n",
    prefillBytes);

  Serial.printf(
    "Chunk: %u bytes\n",
    chunkBytes);

  Serial.printf(
    "Sample rate: %u Hz\n",
    sampleRate);

  Serial.printf(
    "Buffer duration: %.2f ms\n",
    bufferBytes / 32.0);

  Serial.printf(
    "Prefill duration: %.2f ms\n",
    prefillBytes / 32.0);

  Serial.printf(
    "Free heap: %u bytes\n",
    ESP.getFreeHeap());

  Serial.println(
    "====================================");

  Serial.println(
    "[SYSTEM] V2 streaming ready");
}

// ==========================================
// 20. HANDLE JSON MESSAGE
// ==========================================

void handleJSONMessage(
  uint8_t* payload,
  size_t length) {

  JsonDocument doc;

  DeserializationError error =
    deserializeJson(
      doc,
      payload,
      length);

  if (error) {

    Serial.println(
      "[WS] Invalid JSON");

    return;
  }

  const char* type =
    doc["type"] | "";

  if (
    strcmp(
      type,
      "device.connected")
    == 0) {

    wsProfileReady = false;
    wsAuthenticated = true;

    Serial.println(
      "[WS] Authentication successful");

    sendDeviceInfo();

  } else if (
    strcmp(type, "device.config") == 0) {

    handleDeviceConfig(doc);

  } else if (
    strcmp(type, "audio.start") == 0) {

    handleAudioStart(doc);

  } else if (
    strcmp(
      type,
      "audio.start")
    == 0) {

    handleAudioStart(doc);

  } else if (
    strcmp(
      type,
      "audio.end")
    == 0) {

    handleAudioEnd(doc);

  } else if (
    strcmp(
      type,
      "audio.error")
    == 0) {

    lockAudio();

    bool matching =
      audio.active && strcmp(doc["streamId"] | "", audio.streamId) == 0;

    if (matching) {
      audio.failed = true;
    }

    unlockAudio();

    Serial.printf(
      "[AUDIO] Server error: %s\n",
      doc["message"] | "");
  }
}

// ==========================================
// 21. WEBSOCKET CALLBACK
// ==========================================

void onWebSocketEvent(
  WStype_t type,
  uint8_t* payload,
  size_t length) {

  switch (type) {

    case WStype_CONNECTED:

      wsConnected = true;
      wsProfileReady = false;

      wsAuthenticated = false;

      Serial.println(
        "[WS] Connected");

      break;

    case WStype_DISCONNECTED:

      wsConnected = false;
      wsProfileReady = false;

      wsAuthenticated = false;

      lockAudio();

      if (audio.active) {
        audio.failed = true;
      }

      unlockAudio();

      Serial.println(
        "[WS] Disconnected");

      break;

    case WStype_TEXT:

      handleJSONMessage(
        payload,
        length);

      break;

    case WStype_BIN:

      handleBinaryAudio(
        payload,
        length);

      break;

    case WStype_ERROR:

      Serial.println(
        "[WS] Connection error");

      break;

    default:

      break;
  }
}

// ==========================================
// 22. PRINT PLAYBACK REPORT
// ==========================================

void printPlaybackReport(
  const AudioState& result) {

  Serial.println();
  Serial.println(
    "===== STREAM PERFORMANCE =====");

  Serial.printf(
    "First PCM: %u ms\n",
    result.firstPCMTimeMs);

  Serial.printf(
    "Playback start: %u ms\n",
    result.playbackStartTimeMs);

  Serial.printf(
    "Received bytes: %u\n",
    result.receivedBytes);

  Serial.printf(
    "Played bytes: %u\n",
    result.playedBytes);

  Serial.printf(
    "Expected bytes: %u\n",
    result.expectedBytes);

  Serial.printf(
    "Packets: %u\n",
    result.receivedPackets);

  Serial.printf(
    "Max buffered: %u bytes\n",
    result.maximumBufferedBytes);

  Serial.printf(
    "Underruns: %u\n",
    result.underruns);

  Serial.printf(
    "Overflows: %u\n",
    result.overflows);

  Serial.printf(
    "Expected duration: %.2f ms\n",
    result.expectedBytes / 32.0);

  Serial.printf(
    "Actual playback duration: %u ms\n",
    result.playbackFinishedAt - result.playbackStartedAt);

  Serial.printf(
    "Total stream duration: %u ms\n",
    result.playbackFinishedAt - result.startedAt);

  Serial.printf(
    "Free heap: %u bytes\n",
    ESP.getFreeHeap());

  Serial.printf(
    "Minimum free heap: %u bytes\n",
    ESP.getMinFreeHeap());

  Serial.printf(
    "WiFi RSSI: %d dBm\n",
    WiFi.RSSI());

  Serial.println(
    "Flash write time: 0 ms");

  Serial.println(
    "LittleFS: NOT USED");

  bool success =
    result.receivedBytes == result.playedBytes && result.playedBytes == result.expectedBytes && result.overflows == 0 && result.underruns == 0;

  Serial.printf(
    "Result: %s\n",
    success
      ? "SUCCESS"
      : "NEEDS OPTIMIZATION");

  Serial.println(
    "==============================");
}

// ==========================================
// 23. PROCESS AUDIO EVENTS
// ==========================================

// This function runs in Arduino loop.
// WebSocket is never accessed directly
// from the playback task.

void processAudioEvents() {

  AudioState snapshot;

  lockAudio();

  if (!audio.active) {

    unlockAudio();

    return;
  }

  if (
    !audio.ended && millis() - audio.lastAudioAt > AUDIO_TIMEOUT_MS) {

    audio.failed = true;
  }

  snapshot = audio;

  audio.pendingCredit = 0;

  unlockAudio();

  // Failed stream cleanup.

  if (snapshot.failed) {

    if (snapshot.workerBusy) {
      return;
    }

    Serial.println(
      "[AUDIO] Stream failed");

    lockAudio();

    resetAudioState();

    unlockAudio();

    // Cancel server stream by
    // closing its connection.

    reconnectRequired = true;

    return;
  }

  // Send accumulated credits.

  if (snapshot.pendingCredit > 0) {

    bool sent = sendAudioCredit(
      snapshot.streamId,
      snapshot.pendingCredit);

    if (!sent) {

      failAudio();

      return;
    }
  }

  // Send playback confirmation only
  // after returning the last credit.

  if (snapshot.completed) {

    JsonDocument doc;

    doc["type"] =
      "playback.completed";

    doc["streamId"] =
      snapshot.streamId;

    doc["playedBytes"] =
      snapshot.playedBytes;

    doc["underruns"] =
      snapshot.underruns;

    doc["overflows"] =
      snapshot.overflows;

    doc["firstPCMTimeMs"] =
      snapshot.firstPCMTimeMs;

    doc["playbackStartTimeMs"] =
      snapshot.playbackStartTimeMs;

    doc["maximumBufferedBytes"] =
      snapshot.maximumBufferedBytes;

    doc["minimumFreeHeap"] =
      ESP.getMinFreeHeap();

    doc["actualPlaybackDurationMs"] =
      snapshot.playbackFinishedAt - snapshot.playbackStartedAt;

    if (!sendJSON(doc)) {

      failAudio();

      return;
    }

    printPlaybackReport(snapshot);

    lockAudio();

    resetAudioState();

    unlockAudio();

    Serial.println(
      "[SYSTEM] Ready for next stream");
  }
}

// ==========================================
// 24. WIFI CONNECTION
// ==========================================

bool connectWiFi() {

  WiFi.mode(WIFI_STA);

  WiFi.setSleep(false);

  WiFi.setAutoReconnect(true);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD);

  Serial.print("[WIFI] Connecting");

  uint32_t startedAt = millis();

  while (
    WiFi.status() != WL_CONNECTED) {

    if (
      millis() - startedAt > 30000) {

      Serial.println(
        "\n[WIFI] Connection timeout");

      return false;
    }

    delay(500);

    Serial.print(".");
  }

  Serial.println();

  Serial.print("[WIFI] IP: ");

  Serial.println(WiFi.localIP());

  Serial.printf(
    "[WIFI] RSSI: %d dBm\n",
    WiFi.RSSI());

  return true;
}

// ==========================================
// 25. INITIALIZE WEBSOCKET
// ==========================================

void initWebSocket() {

  int length = snprintf(
    wsHeaders,
    sizeof(wsHeaders),

    "x-device-id: %s\r\n"
    "x-device-token: %s",

    DEVICE_ID,
    DEVICE_TOKEN);

  if (
    length < 0 || length >= sizeof(wsHeaders)) {

    Serial.println(
      "[WS] Invalid headers");

    return;
  }

  webSocket.begin(
    WS_HOST,
    WS_PORT,
    WS_PATH,
    "arduino");

  webSocket.setExtraHeaders(
    wsHeaders);

  webSocket.onEvent(
    onWebSocketEvent);

  webSocket.setReconnectInterval(
    WS_RECONNECT_MS);

  webSocket.enableHeartbeat(
    10000,
    3000,
    2);
}

// ==========================================
// 26. SYSTEM MONITOR
// ==========================================

void monitorSystem() {

  static uint32_t lastMonitor = 0;

  if (
    millis() - lastMonitor < 5000) {
    return;
  }

  lastMonitor = millis();

  lockAudio();

  bool active = audio.active;

  unlockAudio();

  // Avoid unnecessary serial logging
  // while audio is streaming.

  if (active) {
    return;
  }

  Serial.printf(
    "[SYSTEM] Heap: %u | "
    "Max block: %u | "
    "WiFi: %d dBm | WS: %s\n",

    ESP.getFreeHeap(),

    ESP.getMaxAllocHeap(),

    WiFi.RSSI(),

    wsAuthenticated
      ? "CONNECTED"
      : "DISCONNECTED");
}

// ==========================================
// 27. SETUP
// ==========================================

void setup() {

  Serial.begin(115200);

  delay(1500);

  Serial.println();

  Serial.println(
    "===== RUMA ESP32 STREAM BENCHMARK =====");

  Serial.printf(
    "Firmware: %s\n",
    FIRMWARE_VERSION);

  Serial.printf(
    "Chip: %s\n",
    ESP.getChipModel());

  Serial.printf(
    "CPU cores: %d\n",
    ESP.getChipCores());

  Serial.printf(
    "Initial heap: %u bytes\n",
    ESP.getFreeHeap());

  audioMutex =
    xSemaphoreCreateMutex();

  if (audioMutex == nullptr) {

    Serial.println(
      "[ERROR] Mutex creation failed");

    while (true) {
      delay(1000);
    }
  }

  if (!connectWiFi()) {

    while (true) {
      delay(1000);
    }
  }

  BaseType_t created =
    xTaskCreatePinnedToCore(

      playbackTask,

      "AudioPlayback",

      8192,

      nullptr,

      2,

      &playbackTaskHandle,

      0);

  if (created != pdPASS) {

    Serial.println(
      "[ERROR] Playback task failed");

    while (true) {
      delay(1000);
    }
  }

  initWebSocket();

  Serial.println(
    "[SYSTEM] Benchmark ready");
}

// ==========================================
// 28. MAIN LOOP
// ==========================================

void loop() {

  if (
    WiFi.status() != WL_CONNECTED) {

    failAudio();

    webSocket.disconnect();

    WiFi.reconnect();

    delay(1000);

    return;
  }

  webSocket.loop();

  processAudioEvents();

  if (reconnectRequired) {

    reconnectRequired = false;

    webSocket.disconnect();
  }

  monitorSystem();

  delay(1);
}