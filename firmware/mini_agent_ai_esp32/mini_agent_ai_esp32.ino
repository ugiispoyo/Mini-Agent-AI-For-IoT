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

#define FIRMWARE_VERSION "esp32-2.0.3"
#define WIFI_SSID "yaya2"
#define WIFI_PASSWORD "@2026U91N14Y4y4!"

#define DEVICE_TOKEN "testdtdsd"

#define DEVICE_ID "mini-ai-esp32-v2-001"
#define WS_HOST "192.168.1.17"
#define WS_PORT 5005
#define WS_PATH "/ws/v2/device"
constexpr size_t CAPACITY = 32768, PREFILL = 6400, CHUNK = 640;
constexpr uint32_t RATE = 16000;
WebSocketsClient ws;
I2SClass speaker(I2S_NUM_0);
RumaDisplay face;
SemaphoreHandle_t mutexAudio;
uint8_t ring[CAPACITY];
size_t rd = 0, wr = 0, used = 0;
char headers[256];
bool connected = false, authenticated = false, profileReady = false, reconnect = false;
uint32_t handshakeAt = 0, errorUntil = 0;
struct RumaAudioStreamState {
  bool active = false, busy = false, started = false, ended = false, failed = false, completed = false;
  char id[64] = {};
  uint32_t received = 0, played = 0, packets = 0, expected = 0, credit = 0;
  uint32_t peak = 0, underruns = 0, overflows = 0;
  uint32_t startAt = 0, firstAt = 0, playAt = 0, endAt = 0, lastAt = 0;
};
RumaAudioStreamState audio;
void lock() {
  xSemaphoreTake(mutexAudio, portMAX_DELAY);
}
void unlock() {
  xSemaphoreGive(mutexAudio);
}
void resetLocked() {
  audio = RumaAudioStreamState{};
  rd = wr = used = 0;
}
void fail() {
  lock();
  if (audio.active) audio.failed = true;
  unlock();
}
void showError() {
  errorUntil = millis() + 1200;
  face.amplitude(0);
  face.set(RumaFace::ERROR_STATE);
}
bool sendDoc(JsonDocument& d) {
  if (!connected) return false;
  char b[1024];
  if (measureJson(d) >= sizeof(b)) return false;
  size_t n = serializeJson(d, b, sizeof(b));
  return ws.sendTXT(b, n);
}
bool credit(const char* id, uint32_t n) {
  JsonDocument d;
  d["type"] = "audio.credit";
  d["streamId"] = id;
  d["bytes"] = n;
  return sendDoc(d);
}
void ringWrite(const uint8_t* p, size_t n) {
  size_t a = min(n, CAPACITY - wr);
  memcpy(ring + wr, p, a);
  memcpy(ring, p + a, n - a);
  wr = (wr + n) % CAPACITY;
  used += n;
}
size_t ringRead(uint8_t* p) {
  size_t n = min(used, CHUNK);
  size_t a = min(n, CAPACITY - rd);
  memcpy(p, ring + rd, a);
  memcpy(p + a, ring, n - a);
  rd = (rd + n) % CAPACITY;
  used -= n;
  return n;
}
void idleSpeakerPins() {
  for (int pin : { 27, 14, 32 }) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, LOW);
  }
}
void stopSpeaker() {
  speaker.end();
  idleSpeakerPins();
}
bool beginSpeaker() {
  speaker.setPins(27, 14, 32);
  return speaker.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
}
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
bool drain() {
  int16_t silence[320] = {};
  face.amplitude(0);
  for (int i = 0; i < 12; i++)
    if (speaker.write((uint8_t*)silence, sizeof(silence)) != sizeof(silence)) return false;
  return true;
}
void playbackTask(void*) {
  uint8_t pcm[CHUNK];
  bool opened = false, rebuffer = false;
  for (;;) {
    lock();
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
    if (!audio.active || audio.completed) {
      unlock();
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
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
    if (rebuffer && used < PREFILL && !audio.ended) {
      unlock();
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    rebuffer = false;
    if (used < CHUNK && !audio.ended) {
      audio.underruns++;
      rebuffer = true;
      unlock();
      face.amplitude(0);
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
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
    lock();
    if (!audio.failed) {
      audio.played += n;
      audio.credit += n;
    }
    unlock();
    taskYIELD();
  }
}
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
bool validFormat(JsonVariantConst d) {
  return strcmp(d["format"] | "", "pcm_s16le") == 0 && (d["sampleRate"] | 0) == RATE && (d["channels"] | 0) == 1 && (d["bitsPerSample"] | 0) == 16 && (d["bufferBytes"] | 0) == CAPACITY && (d["prefillBytes"] | 0) == PREFILL && (d["chunkBytes"] | 0) == CHUNK;
}
void handleStart(JsonDocument& d) {
  const char* id = d["streamId"] | "";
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
void handleBinary(uint8_t* p, size_t n) {
  lock();
  if (!audio.active || audio.failed || audio.ended || !n || n > CHUNK || n % 2) {
    if (audio.active) audio.failed = true;
    unlock();
    reconnect = true;
    return;
  }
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
void processAudio() {
  lock();
  if (!audio.active) {
    unlock();
    return;
  }
  if (!audio.ended && millis() - audio.lastAt > 15000) audio.failed = true;
  RumaAudioStreamState s = audio;
  audio.credit = 0;
  unlock();
  if (s.failed) {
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
std::atomic<int> conversation{ 0 };  // 0 idle, 1 recording, 2 thinking
std::atomic<bool> micAllowed{ false };
std::atomic<bool> conversationError{ false };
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
// Dedicated microphone task; HTTP calls never block the WebSocket loop.
I2SClass microphone(I2S_NUM_1);
WiFiUDP udp;
constexpr uint16_t UDP_PORT = 5006;
constexpr size_t MIC_FRAMES = 256;
constexpr uint32_t MAX_FRAMES = RATE * 15;
int16_t preRoll[4096];
size_t prePos = 0, preCount = 0;
uint8_t packet[12 + MIC_FRAMES * 4];
uint32_t session = 0, seq = 0, frames = 0;
void le32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; i++) p[i] = v >> (8 * i);
}
void le16(uint8_t* p, uint16_t v) {
  p[0] = v;
  p[1] = v >> 8;
}
void httpHeaders(HTTPClient& h) {
  h.addHeader("x-device-id", DEVICE_ID);
  h.addHeader("x-device-token", DEVICE_TOKEN);
}
bool startRecording() {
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
bool sendMic(const int16_t* pcm, size_t n) {
  le32(packet, session);
  le32(packet + 4, seq);
  le16(packet + 8, n);
  le16(packet + 10, 0);
  for (size_t i = 0; i < n; i++) {
    le16(packet + 12 + i * 4, (uint16_t)pcm[i]);
    le16(packet + 14 + i * 4, 0);
  }
  if (!udp.beginPacket(WS_HOST, UDP_PORT)) return false;
  size_t written = udp.write(packet, 12 + n * 4);
  bool ok = udp.endPacket() == 1 && written == 12 + n * 4;
  seq++;
  frames += n;
  return ok;
}
bool finishRecording() {
  HTTPClient h;
  h.setConnectTimeout(3000);
  h.setTimeout(65000);
  if (!h.begin(String("http://") + WS_HOST + ":" + WS_PORT + "/api/v2/conversation/finish")) return false;
  httpHeaders(h);
  h.addHeader("x-session-id", String(session));
  h.addHeader("x-total-packets", String(seq));
  h.addHeader("x-total-frames", String(frames));
  h.addHeader("x-duration-ms", String((frames * 1000UL) / RATE));
  int code = h.POST("");
  Serial.printf("[CONVERSATION] HTTP %d\n", code);
  Serial.println(h.getString());
  h.end();
  return code == 200;
}
void micTask(void*) {
  // Network stack and negotiated WebSocket must exist before UDP initialization.
  while (!micAllowed.load()) vTaskDelay(pdMS_TO_TICKS(50));
  Serial.println("[BOOT] Initializing microphone I2S1");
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
    static uint32_t lastMicLog = 0;
    if (micAllowed.load() && millis() - lastMicLog >= 2000) {
      lastMicLog = millis();
      Serial.printf("[MIC] RMS=%.1f noise=%.1f threshold=%.1f\n", rms, noise, max(180.0f, noise * 3.0f));
    }
    if (!micAllowed.load() || (int32_t)(cooldown - millis()) > 0) {
      if (recording) Serial.println("[MIC] Recording interrupted");
      recording = false;
      conversation.store(0);
      preCount = prePos = votes = 0;
      continue;
    }
    if (calibrated < RATE * 2) {
      noise = noise * .95f + rms * .05f;
      calibrated += n;
      if (calibrated >= RATE * 2) Serial.printf("[MIC] Calibrated noise %.1f\n", noise);
      continue;
    }
    float threshold = max(180.0f, noise * 3.0f);
    bool voice = rms > threshold;
    if (!recording) {
      for (size_t i = 0; i < n; i++) {
        preRoll[prePos] = pcm[i];
        prePos = (prePos + 1) % 4096;
        preCount = min(preCount + 1, (size_t)4096);
      }
      if (!voice) noise = noise * .995f + rms * .005f;
      votes = voice ? votes + 1 : 0;
      static uint32_t lastCandidate = 0;
      if (voice && votes == 1 && millis() - lastCandidate >= 500) {
        lastCandidate = millis();
        Serial.printf("[VAD] Candidate RMS=%.1f threshold=%.1f\n", rms, threshold);
      }
      if (votes < 4) continue;
      Serial.printf("[VAD] Trigger RMS=%.1f threshold=%.1f votes=%lu\n", rms, threshold, (unsigned long)votes);
      conversation.store(1);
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
    face.amplitude((uint16_t)min(rms, 10000.0f));
    if (!sendMic(pcm, n)) {
      static uint32_t lastUdpError = 0;
      if (millis() - lastUdpError >= 500) {
        lastUdpError = millis();
        Serial.println("[UDP] Packet send failed");
      }
    }
    quiet = voice ? 0 : quiet + n;
    if ((frames >= RATE && quiet >= RATE * 8 / 10) || frames >= MAX_FRAMES) {
      recording = false;
      conversation.store(2);
      face.amplitude(0);
      Serial.printf("[REC] Finish session=%lu packets=%lu frames=%lu\n", (unsigned long)session, (unsigned long)seq, (unsigned long)frames);
      bool ok = finishRecording();
      if (!ok) {
        Serial.println("[CONVERSATION] Failed; verify backend route and logs");
        conversationError.store(true);
      }
      conversation.store(0);
      prePos = preCount = votes = 0;
      cooldown = millis() + 700;
    }
  }
}
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.printf("\nRuma %s\n", FIRMWARE_VERSION);
  mutexAudio = xSemaphoreCreateMutex();
  if (!mutexAudio) {
    Serial.println("Mutex failed");
    for (;;) delay(1000);
  }
  idleSpeakerPins();
  Serial.println("[BOOT] Initializing OLED");
  if (!face.begin()) Serial.println("[OLED] Not available; audio continues");
  else Serial.println("[OLED] Ready");
  if (xTaskCreatePinnedToCore(playbackTask, "AudioPlayback", 8192, nullptr, 2, nullptr, 0) != pdPASS) {
    Serial.println("Audio task failed");
    face.set(RumaFace::ERROR_STATE);
    for (;;) delay(1000);
  }
  Serial.println("[BOOT] Initializing WiFi");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int n = snprintf(headers, sizeof(headers), "x-device-id: %s\r\nx-device-token: %s", DEVICE_ID, DEVICE_TOKEN);
  if (n < 0 || n >= sizeof(headers)) {
    Serial.println("Invalid headers");
    for (;;) delay(1000);
  }
  ws.begin(WS_HOST, WS_PORT, WS_PATH, "arduino");
  ws.setExtraHeaders(headers);
  ws.onEvent(onEvent);
  ws.setReconnectInterval(2000);
  ws.disableHeartbeat();
  Serial.println("[SYSTEM] Ready; waiting for WiFi");
  if (xTaskCreatePinnedToCore(micTask, "Microphone", 12288, nullptr, 1, nullptr, 1) != pdPASS) Serial.println("[MIC] Task failed");
}
void loop() {
  static bool wifiWasUp = false;
  static uint32_t lastRetry = 0, lastLog = 0;
  bool up = WiFi.status() == WL_CONNECTED;
  if (up) {
    if (!wifiWasUp) {
      Serial.print("[WIFI] IP: ");
      Serial.println(WiFi.localIP());
    }
    ws.loop();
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
  processAudio();
  lock();
  bool audioActive = audio.active;
  unlock();
  micAllowed.store(up && profileReady && !audioActive);
  if (reconnect) {
    reconnect = false;
    ws.disconnect();
  }
  if (conversationError.exchange(false)) showError();
  previewFace();
  if (millis() - lastLog > 5000) {
    lastLog = millis();
    lock();
    bool active = audio.active;
    unlock();
    if (!active) Serial.printf("[SYSTEM] heap=%u max=%u WS=%s\n", ESP.getFreeHeap(), ESP.getMaxAllocHeap(), profileReady ? "READY" : "WAITING");
  }
  delay(1);
}
