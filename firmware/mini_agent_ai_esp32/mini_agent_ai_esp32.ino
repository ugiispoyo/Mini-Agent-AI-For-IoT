// ============================================================
// 1. LIBRARIES AND PLATFORM DEPENDENCIES
// ============================================================
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <HTTPClient.h>
#include <atomic>
#include <WebSocketsClient.h>
#include <ArduinoJson.h>
#include <ESP_I2S.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "ruma_display.h"

// ============================================================
// 2. FIRMWARE, WIFI AND DEVICE CONFIGURATION
// ============================================================
#define FIRMWARE_VERSION "esp32-2.0.3"
#define WIFI_SSID "yaya2"
#define WIFI_PASSWORD "@2026U91N14Y4y4!"

#define DEVICE_TOKEN "testdtdsd"

#define DEVICE_ID "mini-ai-esp32-v2-001"
#define WS_HOST "192.168.1.17"
#define WS_PORT 5005
#define WS_PATH "/ws/v2/device"
// ============================================================
// 3. AUDIO PROFILE AND SHARED RUNTIME STATE
// ============================================================
constexpr size_t CAPACITY = 32768, PREFILL = 3200, CHUNK = 640;
// PCM is mono signed 16-bit at 16 kHz; 640 bytes represent 20 ms of audio.
constexpr uint32_t RATE = 16000;
WebSocketsClient ws;
I2SClass speaker(I2S_NUM_0);
RumaDisplay face;
// Protect ring-buffer indexes and stream metadata shared by the playback task and loop.
SemaphoreHandle_t mutexAudio;
uint8_t ring[CAPACITY];
// Read index, write index and current occupied bytes in the circular buffer.
size_t rd = 0, wr = 0, used = 0;
char headers[256];
// Connection, authentication, negotiated profile and reconnect request flags.
bool connected = false, authenticated = false, profileReady = false, reconnect = false;
uint32_t handshakeAt = 0, errorUntil = 0;
// ============================================================
// 4. AUDIO STREAM STATE
// ============================================================
struct RumaAudioStreamState {
  // Lifecycle flags shared across the network and playback tasks.
  bool active = false, busy = false, started = false, ended = false, failed = false, completed = false;
  char id[64] = {};
  // Received/played byte totals, packet count, expected length and pending credit.
  uint32_t received = 0, played = 0, packets = 0, expected = 0, credit = 0;
  // Track peak buffer occupancy and playback starvation/overflow events.
  uint32_t peak = 0, underruns = 0, overflows = 0;
  // Local monotonic timestamps used to calculate stream latency and duration.
  uint32_t startAt = 0, firstAt = 0, playAt = 0, endAt = 0, lastAt = 0;
};
RumaAudioStreamState audio;
// ============================================================
// 5. MUTEX AND STREAM STATE HELPERS
// ============================================================
// Function: lock
// Purpose: Acquire the audio mutex before accessing shared playback state.
// Notes: Blocks until the mutex is available; pair with unlock().
void lock() {
  xSemaphoreTake(mutexAudio, portMAX_DELAY);
}
// Function: unlock
// Purpose: Release the audio mutex so other tasks can access shared state.
// Notes: Call only after acquiring the mutex.
void unlock() {
  xSemaphoreGive(mutexAudio);
}
// Function: resetLocked
// Purpose: Reset stream metadata and ring-buffer positions.
// Notes: Caller must already hold the audio mutex; does not clear the backing array.
void resetLocked() {
  audio = RumaAudioStreamState{};
  rd = wr = used = 0;
}
// Function: fail
// Purpose: Mark the active audio stream as failed under the mutex.
// Notes: Playback and network processing handle the subsequent cleanup.
void fail() {
  lock();
  if (audio.active) audio.failed = true;
  unlock();
}
// Function: showError
// Purpose: Display the error face for 1200 ms and reset animation amplitude.
// Notes: The normal face selection resumes after the error deadline.
void showError() {
  errorUntil = millis() + 1200;
  face.amplitude(0);
  face.set(RumaFace::ERROR_STATE);
}
// ============================================================
// 6. WEBSOCKET CONTROL AND FLOW CREDIT
// ============================================================
// Function: sendDoc
// Purpose: Serialize and send a JSON control message over WebSocket.
// Notes: Returns false if disconnected, too large for the local buffer, or sending fails.
bool sendDoc(JsonDocument& d) {
  if (!connected) return false;
  char b[1024];
  if (measureJson(d) >= sizeof(b)) return false;
  size_t n = serializeJson(d, b, sizeof(b));
  return ws.sendTXT(b, n);
}
// Function: credit
// Purpose: Advertise available or returned PCM buffer bytes to the server.
// Notes: id identifies the stream; n is the byte credit, not a sample count.
bool credit(const char* id, uint32_t n) {
  JsonDocument d;
  d["type"] = "audio.credit";
  d["streamId"] = id;
  d["bytes"] = n;
  return sendDoc(d);
}
// ============================================================
// 7. CIRCULAR PCM BUFFER
// ============================================================
// Function: ringWrite
// Purpose: Append n PCM bytes to the circular playback buffer.
// Notes: Caller holds the mutex and must verify sufficient free capacity first.
void ringWrite(const uint8_t* p, size_t n) {
  size_t a = min(n, CAPACITY - wr);
  memcpy(ring + wr, p, a);
  memcpy(ring, p + a, n - a);
  wr = (wr + n) % CAPACITY;
  used += n;
}
// Function: ringRead
// Purpose: Remove up to CHUNK bytes from the circular playback buffer.
// Notes: Caller holds the mutex; returns the number of bytes copied into p.
size_t ringRead(uint8_t* p) {
  size_t n = min(used, CHUNK);
  size_t a = min(n, CAPACITY - rd);
  memcpy(p, ring + rd, a);
  memcpy(p + a, ring, n - a);
  rd = (rd + n) % CAPACITY;
  used -= n;
  return n;
}
// ============================================================
// 8. SPEAKER I2S OUTPUT
// ============================================================
// Function: idleSpeakerPins
// Purpose: Drive amplifier I2S pins GPIO27, GPIO14 and GPIO32 low.
// Notes: Used when the speaker peripheral is inactive.
void idleSpeakerPins() {
  for (int pin : { 27, 14, 32 }) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
  }
}
// Function: stopSpeaker
// Purpose: Stop the speaker I2S peripheral and restore idle pin levels.
// Notes: Called by the playback task during cleanup.
void stopSpeaker() {
  speaker.end();
  idleSpeakerPins();
}
// Function: beginSpeaker
// Purpose: Configure I2S0 for 16 kHz, 16-bit stereo output.
// Notes: Returns the result of initializing the speaker peripheral.
bool beginSpeaker() {
  speaker.setPins(27, 14, 32);
  return speaker.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
}
// Function: writePCM
// Purpose: Convert little-endian mono PCM into duplicated stereo samples.
// Notes: Updates the face amplitude and returns whether all stereo bytes were written.
bool writePCM(const uint8_t* p, size_t n) {
  int16_t stereo[CHUNK];
  uint32_t sum = 0;
  for (size_t i = 0; i < n / 2; i++) {
    int16_t v = (int16_t)((uint16_t)p[2 * i] | ((uint16_t)p[2 * i + 1] << 8));
    stereo[2 * i] = stereo[2 * i + 1] = v;
    sum += abs((int)v);
  }
  face.amplitude(n ? sum / (n / 2) : 0);
  return speaker.write((uint8_t*)stereo, n * 2) == n * 2;
}
// Function: drain
// Purpose: Write twelve silent stereo blocks before closing I2S.
// Notes: Provides about 120 ms of silence; returns false on a short write.
bool drain() {
  int16_t silence[320] = {};
  face.amplitude(0);
  for (int i = 0; i < 12; i++)
    if (speaker.write((uint8_t*)silence, sizeof(silence)) != sizeof(silence)) return false;
  return true;
}
// ============================================================
// 9. DEDICATED PLAYBACK TASK
// ============================================================
// Function: playbackTask
// Purpose: Run the dedicated FreeRTOS speaker playback loop.
// Notes: Handles prefill, underruns, I2S output, returned credits and stream completion.
void playbackTask(void*) {
  uint8_t pcm[CHUNK];
  bool opened = false, rebuffer = false;
  for (;;) {
    lock();
    // Stop I2S on failure before allowing the network loop to reset the stream.
    if (audio.failed) {
      unlock();
      if (opened) {
        stopSpeaker();
        opened = false;
      }
      rebuffer = false;
      face.amplitude(0);
      lock();
      audio.busy = false;
      unlock();
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    // Wait for an active stream that has not already completed.
    if (!audio.active || audio.completed) {
      unlock();
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    // Wait for the configured prefill, or allow a shorter completed stream to start.
    if (!audio.started) {
      if (used < PREFILL && !(audio.ended && used)) {
        unlock();
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      audio.busy = true;
      unlock();
      if (!beginSpeaker()) {
        stopSpeaker();
        fail();
        continue;
      }
      opened = true;
      lock();
      if (audio.failed) {
        unlock();
        continue;
      }
      audio.started = true;
      audio.playAt = millis();
      unlock();
      face.set(RumaFace::SPEAKING);
      continue;
    }
    // When all received PCM has been consumed, validate totals and drain I2S.
    if (audio.ended && used == 0) {
      bool valid = audio.played == audio.expected && audio.received == audio.expected;
      unlock();
      bool ok = drain();
      stopSpeaker();
      opened = false;
      rebuffer = false;
      lock();
      if (!ok || !valid || audio.failed) audio.failed = true;
      else {
        audio.completed = true;
        audio.endAt = millis();
      }
      audio.busy = false;
      unlock();
      continue;
    }
    // After an underrun, wait for the prefill threshold again unless input has ended.
    if (rebuffer && used < PREFILL && !audio.ended) {
      unlock();
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    rebuffer = false;
    // Count a starvation event when a full chunk is unavailable mid-stream.
    if (used < CHUNK && !audio.ended) {
      audio.underruns++;
      rebuffer = true;
      unlock();
      face.amplitude(0);
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    // Copy a chunk under the mutex, then release it before the blocking I2S write.
    size_t n = ringRead(pcm);
    unlock();
    if (!n) {
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    if (!writePCM(pcm, n)) {
      fail();
      continue;
    }
    // Return credit only after the PCM write succeeds.
    lock();
    if (!audio.failed) {
      audio.played += n;
      audio.credit += n;
    }
    unlock();
    taskYIELD();
  }
}
// ============================================================
// 10. DEVICE CAPABILITIES AND STREAM NEGOTIATION
// ============================================================
// Function: sendInfo
// Purpose: Advertise firmware identity and supported audio capabilities.
// Notes: Requests reconnect if the device.info control message cannot be sent.
void sendInfo() {
  JsonDocument d;
  d["type"] = "device.info";
  d["hardware"] = "esp32";
  d["firmwareVersion"] = FIRMWARE_VERSION;
  d["protocolVersion"] = 2;
  d["freeHeap"] = ESP.getFreeHeap();
  JsonObject c = d["capabilities"].to<JsonObject>();
  c["websocketAudio"] = true;
  c["httpAudio"] = false;
  c["udpRecording"] = true;
  c["audioBufferBytes"] = CAPACITY;
  c["audioPrefillBytes"] = PREFILL;
  c["sampleRate"] = RATE;
  c["channels"] = 1;
  c["bitsPerSample"] = 16;
  if (!sendDoc(d)) reconnect = true;
}
// Function: validFormat
// Purpose: Check that a negotiated audio profile matches local PCM constants.
// Notes: Returns true only when format, sample rate, channels, bit depth and sizes match.
bool validFormat(JsonVariantConst d) {
  return strcmp(d["format"] | "", "pcm_s16le") == 0 && (d["sampleRate"] | 0) == RATE && (d["channels"] | 0) == 1 && (d["bitsPerSample"] | 0) == 16 && (d["bufferBytes"] | 0) == CAPACITY && (d["prefillBytes"] | 0) == PREFILL && (d["chunkBytes"] | 0) == CHUNK;
}
// Function: handleStart
// Purpose: Validate audio.start and initialize a new playback stream.
// Notes: Rejects invalid or overlapping streams and sends initial buffer credit.
void handleStart(JsonDocument& d) {
  const char* id = d["streamId"] | "";
  // Require a negotiated profile, a usable stream ID and matching format.
  if (!authenticated || !profileReady || !strlen(id) || strlen(id) >= 64 || !validFormat(d.as<JsonVariantConst>())) {
    reconnect = true;
    return;
  }
  lock();
  if (audio.active || audio.busy) {
    unlock();
    reconnect = true;
    return;
  }
  resetLocked();
  strcpy(audio.id, id);
  audio.active = true;
  audio.startAt = audio.lastAt = millis();
  unlock();
  face.amplitude(0);
  face.set(RumaFace::THINKING);
  if (!credit(id, CAPACITY)) fail();
}
// ============================================================
// 11. INCOMING PCM AND STREAM FINALIZATION
// ============================================================
// Function: handleBinary
// Purpose: Validate incoming PCM and append it to the playback ring buffer.
// Notes: Tracks packet count, byte count, first arrival, peak occupancy and overflow.
void handleBinary(uint8_t* p, size_t n) {
  lock();
  if (!audio.active || audio.failed || audio.ended || !n || n > CHUNK || n % 2) {
    if (audio.active) audio.failed = true;
    unlock();
    reconnect = true;
    return;
  }
  // Reject writes that would exceed the available ring-buffer capacity.
  if (n > CAPACITY - used) {
    audio.overflows++;
    audio.failed = true;
    unlock();
    return;
  }
  ringWrite(p, n);
  if (!audio.packets) audio.firstAt = millis();
  audio.packets++;
  audio.received += n;
  audio.lastAt = millis();
  audio.peak = max(audio.peak, (uint32_t)used);
  unlock();
}
// Function: handleEnd
// Purpose: Validate audio.end against the active stream and received totals.
// Notes: Marks input complete; the playback task still has to drain the audio.
void handleEnd(JsonDocument& d) {
  lock();
  if (!audio.active || audio.failed || strcmp(d["streamId"] | "", audio.id) || (d["totalBytes"] | 0U) != audio.received || (d["totalPackets"] | 0U) != audio.packets || !audio.received) {
    if (audio.active) audio.failed = true;
    unlock();
    reconnect = true;
    return;
  }
  audio.expected = audio.received;
  audio.ended = true;
  unlock();
}
// ============================================================
// 12. WEBSOCKET MESSAGE DISPATCH
// ============================================================
// Function: handleText
// Purpose: Parse and dispatch WebSocket JSON control messages.
// Notes: Handles authentication acknowledgement, profile negotiation and audio events.
void handleText(uint8_t* p, size_t n) {
  JsonDocument d;
  if (deserializeJson(d, p, n)) {
    reconnect = true;
    return;
  }
  const char* type = d["type"] | "";
  if (!strcmp(type, "device.connected")) {
    authenticated = true;
    profileReady = false;
    sendInfo();
  } else if (!strcmp(type, "device.config")) {
    if (!authenticated || !(d["success"] | false) || (d["protocolVersion"] | 0) != 2 || !validFormat(d["audio"].as<JsonVariantConst>())) {
      Serial.println("[WS] Profile rejected");
      showError();
      reconnect = true;
      return;
    }
    profileReady = true;
    Serial.println("[WS] V2 streaming ready");
  } else if (!strcmp(type, "audio.start")) handleStart(d);
  else if (!strcmp(type, "audio.end")) handleEnd(d);
  else if (!strcmp(type, "audio.error")) {
    lock();
    if (audio.active && !strcmp(d["streamId"] | "", audio.id)) audio.failed = true;
    unlock();
  }
}
// Function: onEvent
// Purpose: Dispatch WebSocket connection, text, binary and error events.
// Notes: Updates connection flags and marks active playback failed on disconnect.
void onEvent(WStype_t t, uint8_t* p, size_t n) {
  switch (t) {
    case WStype_CONNECTED:
      connected = true;
      authenticated = profileReady = false;
      handshakeAt = millis();
      Serial.println("[WS] Connected");
      break;
    case WStype_DISCONNECTED:
      connected = authenticated = profileReady = false;
      fail();
      Serial.println("[WS] Disconnected");
      break;
    case WStype_TEXT: handleText(p, n); break;
    case WStype_BIN: handleBinary(p, n); break;
    case WStype_ERROR: Serial.println("[WS] Error"); break;
    default: break;
  }
}
// ============================================================
// 13. PLAYBACK CONTROL AND METRICS REPORTING
// ============================================================
// Function: processAudio
// Purpose: Process shared playback state from the network loop.
// Notes: Returns accumulated credits, handles inactivity/failure and reports playback metrics.
void processAudio() {
  lock();
  if (!audio.active) {
    unlock();
    return;
  }
  // Fail streams that stop receiving data for more than 15 seconds before audio.end.
  if (!audio.ended && millis() - audio.lastAt > 15000) audio.failed = true;
  // Take a consistent snapshot and transfer accumulated credit to this loop iteration.
  RumaAudioStreamState s = audio;
  audio.credit = 0;
  unlock();
  if (s.failed) {
    // Wait until the playback task releases its busy flag before clearing failed state.
    if (s.busy) return;
    lock();
    resetLocked();
    unlock();
    Serial.println("[AUDIO] Failed");
    showError();
    reconnect = true;
    return;
  }
  if (s.credit && !credit(s.id, s.credit)) {
    fail();
    return;
  }
  // Report completed playback and measured device-side timing and buffer metrics.
  if (s.completed) {
    JsonDocument d;
    d["type"] = "playback.completed";
    d["streamId"] = s.id;
    d["playedBytes"] = s.played;
    d["underruns"] = s.underruns;
    d["overflows"] = s.overflows;
    d["firstPCMTimeMs"] = s.firstAt - s.startAt;
    d["playbackStartTimeMs"] = s.playAt - s.startAt;
    d["maximumBufferedBytes"] = s.peak;
    d["minimumFreeHeap"] = ESP.getMinFreeHeap();
    d["actualPlaybackDurationMs"] = s.endAt - s.playAt;
    if (!sendDoc(d)) {
      fail();
      return;
    }
    lock();
    resetLocked();
    unlock();
    face.amplitude(0);
    Serial.printf("[AUDIO] Done: %u bytes, start=%u ms, underruns=%u, overflows=%u\n", s.played, s.playAt - s.startAt, s.underruns, s.overflows);
  }
}
// ============================================================
// 14. CONVERSATION STATE AND OLED PREVIEW
// ============================================================
std::atomic<int> conversation{ 0 };  // 0 idle, 1 recording, 2 thinking
// Shared atomic gate: capture is permitted only when the main loop enables it.
std::atomic<bool> micAllowed{ false };
// Transfer conversation failures from the microphone task to the main loop.
std::atomic<bool> conversationError{ false };
// Function: updateIdleFace
// Purpose: Select the automatic OLED face from connection and conversation state.
// Notes: Leaves active playback in control of its own face; honors the error deadline.
void updateIdleFace() {
  lock();
  bool active = audio.active;
  unlock();
  if (active) return;
  if ((int32_t)(errorUntil - millis()) > 0) {
    face.set(RumaFace::ERROR_STATE);
    return;
  }
  face.set(!profileReady ? RumaFace::CONNECTING : conversation.load() == 1 ? RumaFace::LISTENING
                                                : conversation.load() == 2 ? RumaFace::THINKING
                                                                           : RumaFace::READY);
}
// Optional local visual test: serial commands 1..6; 0 returns to automatic mode.
int preview = 0;
// Function: previewFace
// Purpose: Handle serial commands 0 through 6 for manual face previews.
// Notes: Live recording or playback cancels previews; 0 selects automatic mode.
void previewFace() {
  if (Serial.available()) {
    int c = Serial.read();
    if (c >= '0' && c <= '6') preview = c - '0';
  }
  lock();
  bool active = audio.active;
  unlock();
  if (active) {
    preview = 0;
    return;
  }
  if (conversation.load() != 0) {
    preview = 0;
    updateIdleFace();
    return;
  }
  if (preview) {
    face.set(static_cast<RumaFace>(preview - 1));
    face.amplitude(preview == 3 || preview == 5 ? (uint32_t)(1000 + 4500 * abs(sinf(millis() / 110.0f))) : 0);
  } else updateIdleFace();
}
// ============================================================
// 15. MICROPHONE AND UDP RECORDING STATE
// ============================================================
// Dedicated microphone task; HTTP calls never block the WebSocket loop.
I2SClass microphone(I2S_NUM_1);
WiFiUDP udp;
constexpr uint16_t UDP_PORT = 5006;
constexpr size_t MIC_FRAMES = 256;
constexpr uint32_t MAX_FRAMES = RATE * 15;
// Keep up to 4096 recent samples (256 ms at 16 kHz) before speech detection.
int16_t preRoll[4096];
size_t prePos = 0, preCount = 0;
// UDP layout: 12-byte header followed by two 16-bit candidate words per frame.
uint8_t packet[12 + MIC_FRAMES * 4];
uint32_t session = 0, seq = 0, frames = 0;
// ============================================================
// 16. UDP SERIALIZATION AND HTTP HELPERS
// ============================================================
// Function: le32
// Purpose: Encode a 32-bit unsigned integer in little-endian byte order.
// Notes: Writes four bytes to p for the UDP header.
void le32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}
// Function: le16
// Purpose: Encode a 16-bit unsigned integer in little-endian byte order.
// Notes: Writes two bytes to p for UDP header fields or PCM samples.
void le16(uint8_t* p, uint16_t v) {
  p[0] = v;
  p[1] = v >> 8;
}
// Function: httpHeaders
// Purpose: Attach device identification and shared token to an HTTP request.
// Notes: Uses the existing firmware configuration without modifying the credentials.
void httpHeaders(HTTPClient& h) {
  h.addHeader("x-device-id", DEVICE_ID);
  h.addHeader("x-device-token", DEVICE_TOKEN);
}
// ============================================================
// 17. CONVERSATION RECORDING TRANSPORT
// ============================================================
// Function: startRecording
// Purpose: Open a UDP recording session through the V2 conversation start route.
// Notes: Resets counters, validates HTTP 200 and parses a nonzero decimal session ID.
bool startRecording() {
  // Reset counters before requesting a new session.
  session = seq = frames = 0;
  HTTPClient h;
  h.setConnectTimeout(3000);
  h.setTimeout(5000);
  String url = String("http://") + WS_HOST + ":" + WS_PORT + "/api/v2/conversation/start";
  Serial.printf("[REC] POST %s\n", url.c_str());
  if (!h.begin(url)) {
    Serial.println("[REC] HTTP begin failed");
    return false;
  }
  httpHeaders(h);
  int code = h.POST("");
  String body = code > 0 ? h.getString() : HTTPClient::errorToString(code);
  h.end();
  body.trim();
  Serial.printf("[REC] HTTP %d body=%s\n", code, body.c_str());
  if (code != 200) return false;
  // Accept a plain decimal session ID rather than a JSON response.
  char* end = nullptr;
  const char* value = body.c_str();
  if (!*value || *value < '0' || *value > '9') return false;
  unsigned long parsed = strtoul(value, &end, 10);
  if (!parsed || !end || *end != '\0') {
    Serial.println("[REC] Invalid session ID; expected decimal text");
    return false;
  }
  session = (uint32_t)parsed;
  Serial.printf("[REC] Session %lu opened\n", (unsigned long)session);
  return true;
}
// Function: sendMic
// Purpose: Pack microphone PCM into the legacy-compatible UDP frame layout.
// Notes: Writes samples to candidate A and zero to B; returns the local send result.
bool sendMic(const int16_t* pcm, size_t n) {
  // Serialize session ID, zero-based sequence, frame count and reserved field.
  le32(packet, session);
  le32(packet + 4, seq);
  le16(packet + 8, n);
  le16(packet + 10, 0);
  // Preserve the existing two-candidate UDP format using microphone PCM in A only.
  for (size_t i = 0; i < n; i++) {
    le16(packet + 12 + i * 4, (uint16_t)pcm[i]);
    le16(packet + 14 + i * 4, 0);
  }
  if (!udp.beginPacket(WS_HOST, UDP_PORT)) return false;
  size_t written = udp.write(packet, 12 + n * 4);
  bool ok = udp.endPacket() == 1 && written == 12 + n * 4;
  // Advance attempted-packet totals after beginPacket succeeds, even if the send fails.
  seq++;
  frames += n;
  return ok;
}
// Function: finishRecording
// Purpose: Finalize the recording through the V2 conversation finish route.
// Notes: Sends session totals and capture duration; returns true on HTTP 200.
bool finishRecording() {
  HTTPClient h;
  h.setConnectTimeout(3000);
  // Allow up to 65 seconds for the conversation finish HTTP operation.
  h.setTimeout(65000);
  if (!h.begin(String("http://") + WS_HOST + ":" + WS_PORT + "/api/v2/conversation/finish")) return false;
  httpHeaders(h);
  h.addHeader("x-session-id", String(session));
  h.addHeader("x-total-packets", String(seq));
  h.addHeader("x-total-frames", String(frames));
  // Derive audio duration from transmitted frame count and sample rate.
  h.addHeader("x-duration-ms", String((frames * 1000UL) / RATE));
  int code = h.POST("");
  Serial.printf("[CONVERSATION] HTTP %d\n", code);
  Serial.println(h.getString());
  h.end();
  return code == 200;
}
// ============================================================
// 18. DEDICATED MICROPHONE TASK AND VAD
// ============================================================
// Function: micTask
// Purpose: Run microphone capture, calibration, RMS VAD and UDP recording.
// Notes: Runs HTTP conversation calls in this task rather than blocking the WebSocket loop.
void micTask(void*) {
  // Network stack and negotiated WebSocket must exist before UDP initialization.
  while (!micAllowed.load()) vTaskDelay(pdMS_TO_TICKS(50));
  Serial.println("[BOOT] Initializing microphone I2S1");
  // I2S1 input: BCLK GPIO26, WS GPIO25, no DOUT, DIN GPIO34.
  microphone.setPins(26, 25, -1, 34);
  if (!microphone.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO)) {
    Serial.println("[MIC] I2S RX failed");
    vTaskDelete(nullptr);
    return;
  }
  microphone.setTimeout(100);
  Serial.println("[BOOT] Initializing UDP socket");
  while (!micAllowed.load()) vTaskDelay(pdMS_TO_TICKS(50));
  if (!udp.begin(0)) {
    Serial.println("[MIC] UDP socket init failed");
    microphone.end();
    vTaskDelete(nullptr);
    return;
  }
  Serial.println("[MIC] I2S RX ready (GPIO26/25/34, left slot)");
  // Read stereo 32-bit slots and convert the selected left slot to mono int16 PCM.
  int32_t raw[MIC_FRAMES * 2];
  int16_t pcm[MIC_FRAMES];
  float noise = 100;
  uint32_t calibrated = 0, quiet = 0, votes = 0, cooldown = 0;
  bool recording = false;
  int32_t previous = 0, filtered = 0;
  for (;;) {
    size_t bytes = microphone.readBytes((char*)raw, sizeof(raw));
    size_t n = bytes / 8;
    if (!n) {
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    // Apply the existing high-pass filter, clamp samples and accumulate RMS energy.
    uint64_t energy = 0;
    for (size_t i = 0; i < n; i++) {
      int32_t x = raw[i * 2] >> 14;
      filtered = x - previous + (filtered * 240) / 256;
      previous = x;
      int32_t v = constrain(filtered, -32768, 32767);
      pcm[i] = (int16_t)v;
      energy += (int64_t)v * v;
    }
    float rms = sqrtf((float)energy / n);
    // Rate-limit microphone diagnostics to one log every two seconds.
    static uint32_t lastMicLog = 0;
    if (micAllowed.load() && millis() - lastMicLog >= 2000) {
      lastMicLog = millis();
      Serial.printf("[MIC] RMS=%.1f noise=%.1f threshold=%.1f\n", rms, noise, max(180.0f, noise * 3.0f));
    }
    // Suppress capture during unavailable networking, playback or cooldown.
    if (!micAllowed.load() || (int32_t)(cooldown - millis()) > 0) {
      if (recording) Serial.println("[MIC] Recording interrupted");
      recording = false;
      conversation.store(0);
      preCount = prePos = votes = 0;
      continue;
    }
    // Estimate ambient noise using the first two seconds of eligible samples.
    if (calibrated < RATE * 2) {
      noise = noise * .95f + rms * .05f;
      calibrated += n;
      if (calibrated >= RATE * 2) Serial.printf("[MIC] Calibrated noise %.1f\n", noise);
      continue;
    }
    // Detect voice when RMS exceeds both the fixed floor and adaptive noise threshold.
    float threshold = max(180.0f, noise * 3.0f);
    bool voice = rms > threshold;
    if (!recording) {
      // Maintain recent PCM in a circular pre-roll buffer while idle.
      for (size_t i = 0; i < n; i++) {
        preRoll[prePos] = pcm[i];
        prePos = (prePos + 1) % 4096;
        preCount = min(preCount + 1, (size_t)4096);
      }
      // Adapt noise only on non-voice windows; require consecutive voice votes.
      if (!voice) noise = noise * .995f + rms * .005f;
      votes = voice ? votes + 1 : 0;
      static uint32_t lastCandidate = 0;
      if (voice && votes == 1 && millis() - lastCandidate >= 500) {
        lastCandidate = millis();
        Serial.printf("[VAD] Candidate RMS=%.1f threshold=%.1f\n", rms, threshold);
      }
      // Start recording only after four consecutive voice windows.
      if (votes < 4) continue;
      Serial.printf("[VAD] Trigger RMS=%.1f threshold=%.1f votes=%lu\n", rms, threshold, (unsigned long)votes);
      conversation.store(1);
      // On session-start failure, notify the main loop and apply a two-second cooldown.
      if (!startRecording()) {
        Serial.println("[REC] Start failed; see HTTP status above");
        conversation.store(0);
        conversationError.store(true);
        prePos = preCount = votes = 0;
        cooldown = millis() + 2000;
        continue;
      }
      recording = true;
      quiet = 0;
      // Send buffered samples from oldest to newest before live recording continues.
      size_t pos = (prePos + 4096 - preCount) % 4096;
      while (preCount) {
        size_t k = min(preCount, MIC_FRAMES);
        for (size_t i = 0; i < k; i++) {
          pcm[i] = preRoll[pos];
          pos = (pos + 1) % 4096;
        }
        if (!sendMic(pcm, k)) Serial.println("[UDP] Pre-roll packet send failed");
        preCount -= k;
      }
      Serial.println("[MIC] Recording");
      continue;
    }
    // Drive listening animation amplitude and transmit live PCM packets.
    face.amplitude((uint16_t)min(rms, 10000.0f));
    if (!sendMic(pcm, n)) {
      static uint32_t lastUdpError = 0;
      if (millis() - lastUdpError >= 500) {
        lastUdpError = millis();
        Serial.println("[UDP] Packet send failed");
      }
    }
    // Count consecutive quiet samples; reset the counter on voice activity.
    quiet = voice ? 0 : quiet + n;
    // Finish after at least one second of capture and 600 ms of quiet, or at 15 seconds.
    if ((frames >= RATE && quiet >= RATE * 6 / 10) || frames >= MAX_FRAMES) {
      recording = false;
      conversation.store(2);
      face.amplitude(0);
      Serial.printf("[REC] Finish session=%lu packets=%lu frames=%lu\n", (unsigned long)session, (unsigned long)seq, (unsigned long)frames);
      // Wait for the backend conversation result in the microphone task.
      bool ok = finishRecording();
      if (!ok) {
        Serial.println("[CONVERSATION] Failed; verify backend route and logs");
        conversationError.store(true);
      }
      // Return to idle and apply the existing 700 ms post-conversation cooldown.
      conversation.store(0);
      prePos = preCount = votes = 0;
      cooldown = millis() + 250;
    }
  }
}
// ============================================================
// 19. DEVICE INITIALIZATION
// ============================================================
// Function: setup
// Purpose: Initialize serial, shared synchronization, display, audio tasks and networking.
// Notes: Runs once at boot; microphone initialization waits for negotiated connectivity.
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.printf("\nRuma %s\n", FIRMWARE_VERSION);
  // Create the mutex before any task can access shared audio state.
  mutexAudio = xSemaphoreCreateMutex();
  if (!mutexAudio) {
    Serial.println("Mutex failed");
    for (;;) delay(1000);
  }
  idleSpeakerPins();
  // Initialize OLED; missing display does not prevent audio operation.
  Serial.println("[BOOT] Initializing OLED");
  if (!face.begin()) Serial.println("[OLED] Not available; audio continues");
  else Serial.println("[OLED] Ready");
  // Start playback on core 0 with priority 2 and an 8192-byte stack argument.
  if (xTaskCreatePinnedToCore(playbackTask, "AudioPlayback", 8192, nullptr, 2, nullptr, 0) != pdPASS) {
    Serial.println("Audio task failed");
    face.set(RumaFace::ERROR_STATE);
    for (;;) delay(1000);
  }
  Serial.println("[BOOT] Initializing WiFi");
  // Use station mode with automatic reconnect and disabled Wi-Fi sleep.
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  // Build persistent authentication headers for the WebSocket handshake.
  int n = snprintf(headers, sizeof(headers), "x-device-id: %s\r\nx-device-token: %s", DEVICE_ID, DEVICE_TOKEN);
  if (n < 0 || n >= sizeof(headers)) {
    Serial.println("Invalid headers");
    for (;;) delay(1000);
  }
  // Configure the V2 WebSocket client and event callback.
  ws.begin(WS_HOST, WS_PORT, WS_PATH, "arduino");
  ws.setExtraHeaders(headers);
  ws.onEvent(onEvent);
  ws.setReconnectInterval(2000);
  ws.disableHeartbeat();
  Serial.println("[SYSTEM] Ready; waiting for WiFi");
  // Start microphone task on core 1 with priority 1 and a 12288-byte stack argument.
  if (xTaskCreatePinnedToCore(micTask, "Microphone", 12288, nullptr, 1, nullptr, 1) != pdPASS) Serial.println("[MIC] Task failed");
}
// ============================================================
// 20. MAIN NETWORK AND CONTROL LOOP
// ============================================================
// Function: loop
// Purpose: Maintain Wi-Fi, WebSocket, playback control and the automatic OLED state.
// Notes: Runs repeatedly, gates microphone capture and prints periodic heap diagnostics.
void loop() {
  static bool wifiWasUp = false;
  static uint32_t lastRetry = 0, lastLog = 0;
  // Maintain Wi-Fi connection and process WebSocket traffic while connected.
  bool up = WiFi.status() == WL_CONNECTED;
  if (up) {
    if (!wifiWasUp) {
      Serial.print("[WIFI] IP: ");
      Serial.println(WiFi.localIP());
    }
    ws.loop();
    // Request reconnect if profile negotiation does not finish within ten seconds.
    if (connected && !profileReady && millis() - handshakeAt > 10000) reconnect = true;
  } else {
    if (wifiWasUp) {
      fail();
      ws.disconnect();
    }
    if (millis() - lastRetry > 10000) {
      lastRetry = millis();
      WiFi.reconnect();
    }
  }
  wifiWasUp = up;
  // Process audio credits and completion messages without blocking for inference.
  processAudio();
  lock();
  bool audioActive = audio.active;
  unlock();
  // Enable microphone only while Wi-Fi and profile are ready and playback is inactive.
  micAllowed.store(up && profileReady && !audioActive);
  if (reconnect) {
    reconnect = false;
    ws.disconnect();
  }
  // Handle deferred microphone-task errors and update the display.
  if (conversationError.exchange(false)) showError();
  previewFace();
  // Log idle heap and maximum allocatable block every five seconds.
  if (millis() - lastLog > 5000) {
    lastLog = millis();
    lock();
    bool active = audio.active;
    unlock();
    if (!active) Serial.printf("[SYSTEM] heap=%u max=%u WS=%s\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap(), profileReady ? "READY" : "WAITING");
  }
  delay(1);
}
