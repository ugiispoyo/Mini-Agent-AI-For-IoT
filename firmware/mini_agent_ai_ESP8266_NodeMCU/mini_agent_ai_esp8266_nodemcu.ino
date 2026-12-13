
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <WiFiUdp.h>
#include <ArduinoJson.h>

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

#include <I2S.h>
#include <core_esp8266_i2s.h>
#include <math.h>

#include <LittleFS.h>
#include <stdlib.h>
#include <memory>

#include <WebSocketsClient.h>

// ==========================================
// 1. WIFI CONFIGURATION
// ==========================================

#define WIFI_SSID "yaya2"
#define WIFI_PASSWORD "@2026U91N14Y4y4!"

// ==========================================
// 2. BACKEND CONFIGURATION
// ==========================================

#define SERVER_URL "http://192.168.1.17:5005"

#define AUDIO_API SERVER_URL "/api/audio/udp"
#define AGENT_API SERVER_URL "/api/agent"

#define DEVICE_ID "mini-ai-001"
#define DEVICE_TOKEN "testdtdsd"

IPAddress serverIP(192, 168, 1, 17);

#define UDP_PORT 5006
#define LOCAL_UDP_PORT 5007

#define HTTP_TIMEOUT_MS 10000

#define AI_TIMEOUT_MS 300000
#define AI_POLL_INTERVAL_MS 100

WiFiUDP udp;

// ==========================================
// WEBSOCKET CONFIGURATION V7.6
// ==========================================

#define WS_HOST "192.168.1.17"

#define WS_PORT 5005

#define WS_PATH "/ws/device"

#define WS_RECONNECT_INTERVAL_MS 2000

#define WS_PING_INTERVAL_MS 10000

#define WS_PING_TIMEOUT_MS 5000

#define WS_HEARTBEAT_INTERVAL_MS 10000

#define WS_HEARTBEAT_TIMEOUT_MS 3000

#define WS_HEARTBEAT_RETRIES 2

#define WS_FIRMWARE_VERSION "7.6.1"

#define WS_DEBUG true

// ==========================================
// 3. OLED CONFIGURATION
// ==========================================

#define OLED_SDA 4
#define OLED_SCL 5

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64

Adafruit_SSD1306 display(
  SCREEN_WIDTH,
  SCREEN_HEIGHT,
  &Wire,
  -1);

bool oledReady = false;

// ==========================================
// 4. AUDIO CONFIGURATION
// ==========================================

// INMP441:
// SCK -> D7
// WS  -> D5
// SD  -> D6

// MAX98357A:
// DIN  -> RX / GPIO3
// BCLK -> D8 / GPIO15
// LRC  -> D4 / GPIO2

#define SAMPLE_RATE 16000

#define MIC_BITS 24
#define SPEAKER_BITS 16

#define SPEAKER_VOLUME_PERCENT 100

#define PLAYBACK_BUFFER_SIZE 2048
#define PLAYBACK_TIMEOUT_MS 15000

#define MAX_AUDIO_BYTES 1500000

#define AUDIO_FILE_PATH "/response.pcm"

uint8_t playbackBuffer[PLAYBACK_BUFFER_SIZE];

bool filesystemReady = false;

#define DOWNLOAD_BUFFER_SIZE 8192

#define RAM_AUDIO_MAX_BYTES 32768
#define RAM_RESERVED_BYTES 12288

// ==========================================
// 5. VAD CONFIGURATION
// ==========================================

#define CALIBRATION_MS 5000

#define SILENCE_TIMEOUT_MS 600

#define MIN_RECORD_MS 1000
#define MAX_RECORD_MS 15000

#define COOLDOWN_MS 400

#define VAD_SENSITIVITY 3.0f
#define STOP_SENSITIVITY 2.5f

#define MIN_THRESHOLD 80.0f
#define MIN_STOP_THRESHOLD 70.0f

#define VAD_WINDOW_FRAMES 512

#define VAD_HISTORY_SIZE 6
#define MIN_SPEECH_WINDOWS 4

#define REQUIRED_SPEECH_WINDOWS 3

#define MIN_ZCR 0.015f
#define MAX_ZCR 0.30f

#define HIGH_PASS_ALPHA 240
#define NOISE_ADAPTATION 0.02f

// ==========================================
// 6. UDP CONFIGURATION
// ==========================================

#define FRAMES_PER_PACKET 256
#define HEADER_SIZE 12

uint8_t packetBuffer[HEADER_SIZE + FRAMES_PER_PACKET * 4];

uint16_t packetFrames = 0;

uint32_t sessionId = 0;
uint32_t sequence = 0;
uint32_t totalFrames = 0;
uint32_t failedPackets = 0;

String currentRecordingId = "";

// ==========================================
// WEBSOCKET GLOBAL VARIABLES
// ==========================================

WebSocketsClient webSocket;

bool wsConnected = false;

bool wsAuthenticated = false;

bool wsInitialized = false;

bool wsPingPending = false;

char wsHeaders[256];

unsigned long wsLastPingAt = 0;

unsigned long wsPingStartedAt = 0;

unsigned long wsConnectedAt = 0;

unsigned long wsLastLatency = 0;

unsigned long wsMinimumLatency = 0;

unsigned long wsMaximumLatency = 0;

unsigned long wsTotalLatency = 0;

uint32_t wsTotalPongs = 0;

uint32_t wsPingTimeouts = 0;

uint32_t wsConnectionCount = 0;

uint32_t wsDisconnectCount = 0;

// ==========================================
// 7. PRE-ROLL BUFFER
// ==========================================

#define PRE_ROLL_FRAMES 2048

struct AudioFrame {
  int16_t a;
  int16_t b;
};

AudioFrame preRollBuffer[PRE_ROLL_FRAMES];

uint16_t preRollIndex = 0;
uint16_t preRollCount = 0;

// ==========================================
// 8. I2S STATE
// ==========================================

enum AudioMode {
  AUDIO_OFF,
  AUDIO_MIC,
  AUDIO_SPEAKER
};

AudioMode audioMode = AUDIO_OFF;

bool firstWordPending = false;

int16_t firstWord = 0;

// ==========================================
// 9. VAD STATE
// ==========================================

float noiseFloor = 1;

float currentVolume = 0;

float volumeA = 0;
float volumeB = 0;

float currentZCR = 0;

float startThreshold =
  MIN_THRESHOLD;

float stopThreshold =
  MIN_STOP_THRESHOLD;

int32_t previousInputA = 0;
int32_t previousOutputA = 0;

int32_t previousInputB = 0;
int32_t previousOutputB = 0;

int8_t lastSignA = 0;
int8_t lastSignB = 0;

uint64_t squareA = 0;
uint64_t squareB = 0;

uint32_t crossingA = 0;
uint32_t crossingB = 0;

uint32_t windowFrames = 0;

bool speechHistory[VAD_HISTORY_SIZE] = { false };

uint8_t speechHistoryIndex = 0;
uint8_t speechVotes = 0;

bool speechDetected = false;

// ==========================================
// 10. AGENT STATE
// ==========================================

enum AgentState {
  CONNECTING,
  CALIBRATING,
  IDLE,
  RECORDING,
  THINKING,
  GENERATING_AUDIO,
  SPEAKING,
  ERROR_STATE
};

AgentState currentState = CONNECTING;

String errorMessage = "";

unsigned long cooldownUntil = 0;
unsigned long lastRender = 0;
unsigned long lastDebug = 0;

// ==========================================
// 11. FACE ANIMATION
// ==========================================

bool blinking = false;

unsigned long nextBlink = 0;
unsigned long blinkStarted = 0;

int eyeOffset = 0;

// ==========================================
// WEBSOCKET FUNCTION DECLARATIONS
// ==========================================

void processWebSocket(bool allowReconnect = true);

// ==========================================
// 12. OLED TEXT
// ==========================================

void drawText(
  const String& text,
  int y) {

  if (!oledReady) return;

  display.setTextSize(1);

  display.setTextColor(
    SSD1306_WHITE);

  int width =
    text.length() * 6;

  display.setCursor(
    max(0, (128 - width) / 2),
    y);

  display.print(text);
}

// ==========================================
// 13. DRAW EYES
// ==========================================

void drawEyes(
  int height,
  bool blink = false) {

  int y = 8;

  if (blink) {

    y += height / 2;

    height = 3;
  }

  display.fillRoundRect(
    23 + eyeOffset,
    y,
    25,
    height,
    min(6, height / 2),
    SSD1306_WHITE);

  display.fillRoundRect(
    80 + eyeOffset,
    y,
    25,
    height,
    min(6, height / 2),
    SSD1306_WHITE);
}

// ==========================================
// 14. DRAW SMILE
// ==========================================

void drawSmile() {

  for (int i = 0; i <= 22; i++) {

    float t =
      (float)i / 22.0f;

    int y =
      43 + 28 * t * (1 - t);

    display.fillCircle(
      53 + i,
      y,
      1,
      SSD1306_WHITE);
  }
}

// ==========================================
// 15. DRAW AUDIO VISUALIZER
// ==========================================

void drawVisualizer() {

  for (int i = 0; i < 9; i++) {

    int height =
      18 - abs(4 - i) * 3;

    display.fillRoundRect(
      39 + i * 6,
      43 - height / 2,
      4,
      height,
      1,
      SSD1306_WHITE);
  }
}

// ==========================================
// 16. RENDER OLED
// ==========================================

void renderFace() {

  if (!oledReady) return;

  display.clearDisplay();

  switch (currentState) {

    case CONNECTING:

      drawText("RUMI AI", 12);
      drawText("Connecting WiFi", 32);

      break;

    case CALIBRATING:

      drawText("CALIBRATING", 12);
      drawText("Please stay quiet", 32);
      drawText("5 seconds", 49);

      break;

    case IDLE:

      drawEyes(28, blinking);

      drawSmile();

      drawText("READY", 56);

      break;

    case RECORDING:

      drawEyes(28);

      drawVisualizer();

      drawText("LISTENING...", 56);

      break;

    case THINKING:

      drawEyes(24);

      display.fillCircle(
        53, 44, 2,
        SSD1306_WHITE);

      display.fillCircle(
        64, 44, 3,
        SSD1306_WHITE);

      display.fillCircle(
        75, 44, 2,
        SSD1306_WHITE);

      drawText("THINKING...", 56);

      break;

    case GENERATING_AUDIO:

      drawEyes(24);

      drawVisualizer();

      drawText(
        "GENERATING VOICE",
        56);

      break;

    case SPEAKING:

      drawEyes(25);

      display.fillRoundRect(
        48,
        40,
        32,
        12,
        5,
        SSD1306_WHITE);

      drawText("SPEAKING...", 56);

      break;

    case ERROR_STATE:

      drawText("ERROR", 12);

      drawText(errorMessage, 34);

      break;
  }

  display.display();
}

void setState(AgentState state) {

  currentState = state;

  renderFace();
}

void showError(
  const String& message) {

  errorMessage = message;

  Serial.print("[ERROR] ");

  Serial.println(message);

  setState(ERROR_STATE);
}

// ==========================================
// 17. WIFI
// ==========================================

bool connectWiFi() {

  setState(CONNECTING);

  WiFi.persistent(false);

  WiFi.mode(WIFI_STA);

  WiFi.setSleepMode(
    WIFI_NONE_SLEEP);

  WiFi.setAutoReconnect(true);

  WiFi.begin(
    WIFI_SSID,
    WIFI_PASSWORD);

  unsigned long started =
    millis();

  while (
    WiFi.status() != WL_CONNECTED && millis() - started < 20000) {

    delay(250);

    Serial.print(".");
  }

  Serial.println();

  if (
    WiFi.status() != WL_CONNECTED) {

    showError("WiFi failed");

    return false;
  }

  Serial.print("[WIFI] IP: ");

  Serial.println(
    WiFi.localIP());

  Serial.print("[WIFI] RSSI: ");

  Serial.println(
    WiFi.RSSI());

  udp.stop();

  if (!udp.begin(LOCAL_UDP_PORT)) {

    showError("UDP failed");

    return false;
  }

  return true;
}

// ==========================================
// 18. STOP I2S
// ==========================================

void stopAudio() {

  if (audioMode != AUDIO_OFF) {

    i2s_end();

    audioMode = AUDIO_OFF;

    firstWordPending = false;

    delay(20);
  }
}

// ==========================================
// 19. START MICROPHONE
// ==========================================

bool startMicrophone() {

  stopAudio();

  if (!i2s_set_bits(MIC_BITS)) {

    showError("MIC bits failed");

    return false;
  }

  if (!i2s_rxtx_begin(true, false)) {

    showError("MIC init failed");

    return false;
  }

  i2s_set_rate(SAMPLE_RATE);

  audioMode = AUDIO_MIC;

  firstWordPending = false;

  delay(100);

  Serial.println(
    "[I2S] RX microphone ready");

  return true;
}

// ==========================================
// 20. START SPEAKER
// ==========================================

bool startSpeaker() {

  stopAudio();

  if (!i2s_set_bits(SPEAKER_BITS)) {

    showError("TX bits failed");

    return false;
  }

  if (!i2s_rxtx_begin(false, true)) {

    showError("TX init failed");

    return false;
  }

  i2s_set_rate(SAMPLE_RATE);

  audioMode = AUDIO_SPEAKER;

  Serial.println(
    "[I2S] TX speaker ready");

  return true;
}

// ==========================================
// 21. READ MICROPHONE
// ==========================================

bool readHighWord(
  int16_t& sample) {

  int16_t low = 0;
  int16_t high = 0;

  if (!i2s_read_sample(
        &low,
        &high,
        false)) {

    return false;
  }

  sample = high;

  return true;
}

bool readFrame(
  int16_t& a,
  int16_t& b) {

  if (audioMode != AUDIO_MIC) {

    return false;
  }

  int16_t sample = 0;

  if (!readHighWord(sample)) {

    return false;
  }

  if (!firstWordPending) {

    firstWord = sample;

    firstWordPending = true;

    return false;
  }

  a = firstWord;
  b = sample;

  firstWordPending = false;

  return true;
}

void drainMicrophone() {

  unsigned long started =
    millis();

  while (
    millis() - started < 50) {

    int16_t a;
    int16_t b;

    readFrame(a, b);

    yield();
  }
}

// ==========================================
// 22. PRE-ROLL MANAGEMENT
// ==========================================

void clearPreRoll() {

  preRollIndex = 0;

  preRollCount = 0;
}

void pushPreRoll(
  int16_t a,
  int16_t b) {

  preRollBuffer[preRollIndex].a = a;

  preRollBuffer[preRollIndex].b = b;

  preRollIndex = (preRollIndex + 1) % PRE_ROLL_FRAMES;

  if (
    preRollCount < PRE_ROLL_FRAMES) {

    preRollCount++;
  }
}

// ==========================================
// 23. VAD FILTER
// ==========================================

int32_t highPassFilter(
  int32_t input,
  int32_t& previousInput,
  int32_t& previousOutput) {

  int32_t output = (HIGH_PASS_ALPHA * (previousOutput + input - previousInput)) / 256;

  previousInput = input;

  previousOutput = output;

  return output;
}

void resetVADWindow() {

  squareA = 0;
  squareB = 0;

  crossingA = 0;
  crossingB = 0;

  windowFrames = 0;
}

void resetSpeechHistory() {

  memset(
    speechHistory,
    0,
    sizeof(speechHistory));

  speechHistoryIndex = 0;

  speechVotes = 0;

  speechDetected = false;
}

void resetFilter() {

  previousInputA = 0;
  previousOutputA = 0;

  previousInputB = 0;
  previousOutputB = 0;

  lastSignA = 0;
  lastSignB = 0;

  resetVADWindow();
}

void updateThresholds() {

  startThreshold = max(
    MIN_THRESHOLD,
    noiseFloor * VAD_SENSITIVITY);

  stopThreshold = max(
    MIN_STOP_THRESHOLD,
    noiseFloor * STOP_SENSITIVITY);
}

// ==========================================
// 24. COLLECT VAD FRAME
// ==========================================

bool collectVADFrame(
  int16_t a,
  int16_t b) {

  int32_t filteredA =
    highPassFilter(
      a,
      previousInputA,
      previousOutputA);

  int32_t filteredB =
    highPassFilter(
      b,
      previousInputB,
      previousOutputB);

  squareA +=
    (int64_t)filteredA * filteredA;

  squareB +=
    (int64_t)filteredB * filteredB;

  int8_t signA =
    filteredA > 0 ? 1 : filteredA < 0 ? -1
                                      : 0;

  int8_t signB =
    filteredB > 0 ? 1 : filteredB < 0 ? -1
                                      : 0;

  if (
    signA != 0 && lastSignA != 0 && signA != lastSignA) {

    crossingA++;
  }

  if (
    signB != 0 && lastSignB != 0 && signB != lastSignB) {

    crossingB++;
  }

  if (signA != 0) {

    lastSignA = signA;
  }

  if (signB != 0) {

    lastSignB = signB;
  }

  windowFrames++;

  if (
    windowFrames < VAD_WINDOW_FRAMES) {

    return false;
  }

  volumeA = sqrt(
    (double)squareA / windowFrames);

  volumeB = sqrt(
    (double)squareB / windowFrames);

  if (volumeA >= volumeB) {

    currentVolume = volumeA;

    currentZCR =
      (float)crossingA / windowFrames;

  } else {

    currentVolume = volumeB;

    currentZCR =
      (float)crossingB / windowFrames;
  }

  resetVADWindow();

  return true;
}

// ==========================================
// 25. SPEECH DETECTION
// ==========================================

bool isSpeechCandidate(
  bool recording) {

  float threshold =
    recording
      ? stopThreshold
      : startThreshold;

  return currentVolume >= threshold && currentZCR >= MIN_ZCR && currentZCR <= MAX_ZCR;
}

void adaptNoiseFloor() {

  if (speechDetected) return;

  if (
    currentVolume <= max(10.0f, noiseFloor * 1.5f)) {

    noiseFloor =
      noiseFloor * (1.0f - NOISE_ADAPTATION)
      + currentVolume * NOISE_ADAPTATION;

    noiseFloor = max(
      1.0f,
      noiseFloor);

    updateThresholds();
  }
}

bool confirmSpeech(
  bool candidate) {

  if (
    speechHistory[speechHistoryIndex]) {

    speechVotes--;
  }

  speechHistory[speechHistoryIndex] = candidate;

  if (candidate) {

    speechVotes++;
  }

  speechHistoryIndex = (speechHistoryIndex + 1) % VAD_HISTORY_SIZE;

  return candidate && speechVotes >= MIN_SPEECH_WINDOWS;
}

// ==========================================
// 26. CALIBRATE MICROPHONE
// ==========================================

bool calibrateMicrophone() {

  setState(CALIBRATING);

  Serial.println(
    "[MIC] Calibrating noise...");

  clearPreRoll();

  resetFilter();

  resetSpeechHistory();

  drainMicrophone();

  double total = 0;

  uint32_t readings = 0;

  unsigned long started =
    millis();

  while (
    millis() - started < CALIBRATION_MS) {

    int16_t a;
    int16_t b;

    if (readFrame(a, b)) {

      if (collectVADFrame(a, b)) {

        total += currentVolume;

        readings++;
      }
    }

    yield();
  }

  if (readings == 0) {

    showError("No MIC data");

    return false;
  }

  noiseFloor = max(
    1.0f,
    (float)(total / readings));

  updateThresholds();

  resetFilter();

  resetSpeechHistory();

  Serial.print("[MIC] Noise: ");

  Serial.println(noiseFloor);

  Serial.print("[MIC] Start: ");

  Serial.println(startThreshold);

  Serial.print("[MIC] Stop: ");

  Serial.println(stopThreshold);

  return true;
}

// ==========================================
// 27. HTTP REQUEST HELPER
// ==========================================

bool beginRequest(
  HTTPClient& http,
  WiFiClient& client,
  const String& url) {

  if (
    WiFi.status() != WL_CONNECTED) {

    return false;
  }

  http.useHTTP10(true);

  http.setReuse(false);

  http.setTimeout(
    HTTP_TIMEOUT_MS);

  if (!http.begin(client, url)) {

    return false;
  }

  http.addHeader(
    "X-Device-Token",
    DEVICE_TOKEN);

  http.addHeader(
    "X-Device-Id",
    DEVICE_ID);

  return true;
}

void addSessionHeaders(
  HTTPClient& http) {

  http.addHeader(
    "Content-Type",
    "application/json");

  if (sessionId != 0) {

    http.addHeader(
      "X-Session-Id",
      String(sessionId));
  }
}

// ==========================================
// 28. START UDP SESSION
// ==========================================

bool startSession() {

  sessionId = 0;
  sequence = 0;

  packetFrames = 0;
  totalFrames = 0;

  failedPackets = 0;

  currentRecordingId = "";

  WiFiClient client;

  HTTPClient http;

  if (!beginRequest(
        http,
        client,
        String(AUDIO_API) + "/start")) {

    return false;
  }

  addSessionHeaders(http);

  int status = http.POST("{}");

  String response =
    status == 200
      ? http.getString()
      : "";

  http.end();

  if (status != 200) {

    Serial.print(
      "[SESSION] Start HTTP: ");

    Serial.println(status);

    return false;
  }

  sessionId = strtoul(
    response.c_str(),
    nullptr,
    10);

  Serial.print("[SESSION] ID: ");

  Serial.println(sessionId);

  return sessionId != 0;
}

// ==========================================
// 29. UDP LITTLE ENDIAN
// ==========================================

void writeU32(
  uint8_t* buffer,
  uint32_t value) {

  buffer[0] =
    value & 0xFF;

  buffer[1] =
    (value >> 8) & 0xFF;

  buffer[2] =
    (value >> 16) & 0xFF;

  buffer[3] =
    (value >> 24) & 0xFF;
}

void writeU16(
  uint8_t* buffer,
  uint16_t value) {

  buffer[0] =
    value & 0xFF;

  buffer[1] =
    (value >> 8) & 0xFF;
}

// ==========================================
// 30. SEND UDP PACKET
// ==========================================

void sendPacket() {

  if (packetFrames == 0) return;

  writeU32(
    packetBuffer,
    sessionId);

  writeU32(
    packetBuffer + 4,
    sequence);

  writeU16(
    packetBuffer + 8,
    packetFrames);

  writeU16(
    packetBuffer + 10,
    0);

  size_t packetSize =
    HEADER_SIZE + packetFrames * 4;

  bool sent = false;

  if (udp.beginPacket(
        serverIP,
        UDP_PORT)) {

    size_t written =
      udp.write(
        packetBuffer,
        packetSize);

    int result =
      udp.endPacket();

    sent =
      written == packetSize && result == 1;
  }

  if (!sent) {

    failedPackets++;
  }

  sequence++;

  packetFrames = 0;
}

void appendFrame(
  int16_t a,
  int16_t b) {

  size_t offset =
    HEADER_SIZE + packetFrames * 4;

  writeU16(
    packetBuffer + offset,
    (uint16_t)a);

  writeU16(
    packetBuffer + offset + 2,
    (uint16_t)b);

  packetFrames++;

  totalFrames++;

  if (
    packetFrames >= FRAMES_PER_PACKET) {

    sendPacket();
  }
}

uint16_t sendPreRoll() {

  uint16_t count =
    preRollCount;

  uint16_t start = (preRollIndex + PRE_ROLL_FRAMES - preRollCount) % PRE_ROLL_FRAMES;

  for (
    uint16_t i = 0;
    i < count;
    i++) {

    uint16_t index = (start + i) % PRE_ROLL_FRAMES;

    appendFrame(
      preRollBuffer[index].a,
      preRollBuffer[index].b);

    yield();
  }

  clearPreRoll();

  return count;
}

// ==========================================
// 31. ABORT SESSION
// ==========================================

void abortSession() {

  if (sessionId != 0) {

    WiFiClient client;

    HTTPClient http;

    if (beginRequest(
          http,
          client,
          String(AUDIO_API) + "/abort")) {

      addSessionHeaders(http);

      http.POST("{}");

      http.end();
    }
  }

  sessionId = 0;

  packetFrames = 0;

  clearPreRoll();
}

// ==========================================
// 32. FINISH UDP SESSION
// ==========================================

bool finishSession(
  unsigned long durationMs) {

  sendPacket();

  stopAudio();

  setState(THINKING);

  WiFiClient client;

  HTTPClient http;

  if (!beginRequest(
        http,
        client,
        String(AUDIO_API) + "/finish")) {

    return false;
  }

  addSessionHeaders(http);

  http.addHeader(
    "X-Total-Packets",
    String(sequence));

  http.addHeader(
    "X-Total-Frames",
    String(totalFrames));

  http.addHeader(
    "X-Duration-Ms",
    String(durationMs));

  int status = http.POST("{}");

  String response =
    http.getString();

  http.end();

  Serial.print(
    "[SESSION] Finish HTTP: ");

  Serial.println(status);

  if (status != 200) {

    Serial.println(response);

    return false;
  }

  sessionId = 0;

  JsonDocument doc;

  DeserializationError error =
    deserializeJson(
      doc,
      response);

  if (error) {

    Serial.println(
      error.c_str());

    return false;
  }

  const char* id =
    doc["recording"]["id"] | "";

  bool queued =
    doc["speechProcessing"]["queued"]
    | false;

  if (strlen(id) != 36) {

    Serial.println(
      "[SESSION] Missing recording ID");

    return false;
  }

  if (!queued) {

    Serial.println(
      "[AGENT] Processing not queued");

    return false;
  }

  currentRecordingId = id;

  Serial.print(
    "[SESSION] Recording ID: ");

  Serial.println(
    currentRecordingId);

  Serial.print(
    "[UDP] Frames: ");

  Serial.println(totalFrames);

  Serial.print(
    "[UDP] Send failures: ");

  Serial.println(failedPackets);

  return true;
}

// ==========================================
// 33. AUTOMATIC RECORDING
// ==========================================

bool recordConversation() {

  Serial.println(
    "[VAD] Human voice candidate");

  if (!startSession()) {

    showError("Session failed");

    return false;
  }

  setState(RECORDING);

  uint16_t preFrames =
    sendPreRoll();

  drainMicrophone();

  resetFilter();

  unsigned long started =
    millis();

  unsigned long lastVoiceAt =
    started;

  unsigned long lastSampleAt =
    started;

  uint8_t speechWindows = 0;

  Serial.println(
    "[MIC] Listening...");

  while (true) {

    int16_t a;
    int16_t b;

    if (readFrame(a, b)) {

      lastSampleAt = millis();

      appendFrame(a, b);

      if (collectVADFrame(a, b)) {

        if (isSpeechCandidate(true)) {

          if (
            speechWindows < REQUIRED_SPEECH_WINDOWS) {

            speechWindows++;
          }

        } else {

          speechWindows = 0;
        }

        if (
          speechWindows >= REQUIRED_SPEECH_WINDOWS) {

          lastVoiceAt = millis();
        }
      }
    }

    unsigned long now =
      millis();

    unsigned long duration =
      now - started;

    if (
      duration >= MIN_RECORD_MS && now - lastVoiceAt >= SILENCE_TIMEOUT_MS) {

      Serial.println(
        "[VAD] Silence detected");

      break;
    }

    if (
      duration >= MAX_RECORD_MS) {

      Serial.println(
        "[VAD] Max duration reached");

      break;
    }

    if (
      now - lastSampleAt > 1000) {

      abortSession();

      showError("No MIC data");

      return false;
    }

    if (
      WiFi.status() != WL_CONNECTED) {

      abortSession();

      showError("WiFi lost");

      return false;
    }

    yield();
  }

  unsigned long liveDuration =
    millis() - started;

  unsigned long durationMs =
    liveDuration + ((unsigned long)preFrames * 1000UL / SAMPLE_RATE);

  uint32_t liveFrames =
    totalFrames - preFrames;

  Serial.print(
    "[MIC] Live frames/sec: ");

  Serial.println(
    liveFrames * 1000.0f / max(1UL, liveDuration));

  if (liveFrames == 0) {

    abortSession();

    showError("Empty recording");

    return false;
  }

  if (!finishSession(durationMs)) {

    abortSession();

    showError("Finish failed");

    return false;
  }

  return true;
}

// ==========================================
// 34. WAIT FOR AI RESPONSE
// ==========================================

bool waitForAIResponse(
  String& audioURL) {

  audioURL = "";

  if (
    currentRecordingId.length() == 0) {

    return false;
  }

  setState(THINKING);

  unsigned long started =
    millis();

  String lastStatus = "";

  uint8_t consecutiveErrors = 0;

  Serial.println(
    "[AI] Waiting for response...");

  while (
    millis() - started < AI_TIMEOUT_MS) {

    processWebSocket();

    if (
      WiFi.status() != WL_CONNECTED) {

      return false;
    }

    {
      WiFiClient client;

      HTTPClient http;

      String endpoint =
        String(AGENT_API) + "/response/" + currentRecordingId;

      if (!beginRequest(
            http,
            client,
            endpoint)) {

        return false;
      }

      int status =
        http.GET();

      String response;

      if (status == 200) {

        response =
          http.getString();
      }

      http.end();

      if (status == 200) {

        JsonDocument doc;

        DeserializationError error =
          deserializeJson(
            doc,
            response);

        if (!error) {

          consecutiveErrors = 0;

          String agentStatus =
            doc["status"] | "";

          if (
            agentStatus != lastStatus) {

            Serial.print(
              "[AI] Status: ");

            Serial.println(
              agentStatus);

            lastStatus = agentStatus;

            if (
              agentStatus == "generating_audio") {

              setState(
                GENERATING_AUDIO);
            }
          }

          if (
            agentStatus == "completed") {

            const char* answer =
              doc["answer"] | "";

            Serial.print(
              "[AI] Answer: ");

            Serial.println(answer);

            if (
              doc["recordingId"].as<String>()
              != currentRecordingId) {

              return false;
            }

            String audioStatus =
              doc["audio"]["status"] | "";

            if (audioStatus != "ready") {

              Serial.println(
                "[AI] No audio available");

              return false;
            }

            int sampleRate =
              doc["audio"]["sampleRate"] | 0;

            int channels =
              doc["audio"]["channels"] | 0;

            int bits =
              doc["audio"]["bitsPerSample"] | 0;

            if (
              sampleRate != SAMPLE_RATE || channels != 1 || bits != SPEAKER_BITS) {

              Serial.println(
                "[AI] Invalid audio format");

              return false;
            }

            audioURL =
              doc["audio"]["audioURL"] | "";

            String expectedPath =
              String("/api/agent/audio/") + currentRecordingId;

            if (
              audioURL != expectedPath) {

              Serial.println(
                "[AI] Invalid audio URL");

              return false;
            }

            return true;
          }

          if (
            agentStatus == "ignored" || agentStatus == "disabled") {

            Serial.println(
              "[AI] Recording ignored");

            return false;
          }

          if (
            agentStatus == "error") {

            Serial.print(
              "[AI] Failed: ");

            Serial.println(
              doc["message"] | "Unknown error");

            return false;
          }

        } else {

          consecutiveErrors++;
        }

      } else {

        consecutiveErrors++;

        Serial.print(
          "[AI] Poll HTTP: ");

        Serial.println(status);
      }

      if (
        consecutiveErrors >= 5) {

        showError("AI API failed");

        return false;
      }
    }

    delay(
      AI_POLL_INTERVAL_MS);

    yield();
  }

  showError("AI timeout");

  return false;
}

// ==========================================
// 38. APPLY SPEAKER VOLUME
// ==========================================

uint32_t createStereoSample(
  int16_t sample) {

  int32_t amplified =
    (int32_t)sample * SPEAKER_VOLUME_PERCENT / 100;

  amplified = constrain(
    amplified,
    -32768,
    32767);

  int16_t output =
    (int16_t)amplified;

  return (
           (uint32_t)(uint16_t)output
           << 16)
         | (uint16_t)output;
}

// ==========================================
// 39. WRITE SPEAKER SAMPLE
// ==========================================

bool writeSpeakerSample(
  int16_t sample) {

  uint32_t stereo =
    createStereoSample(sample);

  unsigned long started =
    millis();

  while (
    !i2s_write_sample_nb(stereo)) {

    if (
      millis() - started > 1000) {

      return false;
    }

    yield();
  }

  return true;
}

int downloadBuffered(
  HTTPClient& http,
  File& file,
  size_t expectedBytes) {

  std::unique_ptr<uint8_t[]> downloadBuffer(
    new (std::nothrow) uint8_t[DOWNLOAD_BUFFER_SIZE]);

  if (!downloadBuffer) {
    Serial.println("[DOWNLOAD] RAM allocation failed");
    return -5;
  }

  WiFiClient* stream =
    http.getStreamPtr();

  if (!stream) {
    return -1;
  }

  size_t downloadedBytes = 0;
  size_t bufferedBytes = 0;
  size_t savedBytes = 0;

  unsigned long started = millis();

  unsigned long lastDataAt = millis();

  unsigned long flashWriteTime = 0;

  while (downloadedBytes < expectedBytes) {

    int available = stream->available();

    if (available > 0) {

      size_t remaining =
        expectedBytes - downloadedBytes;

      size_t freeBuffer =
        DOWNLOAD_BUFFER_SIZE - bufferedBytes;

      size_t amount = min(
        remaining,
        freeBuffer);

      amount = min(
        amount,
        (size_t)available);

      int received = stream->read(

        downloadBuffer.get() + bufferedBytes,

        amount);

      if (received > 0) {

        bufferedBytes += received;

        downloadedBytes += received;

        lastDataAt = millis();
      }
    }

    // Write only when buffer is full
    // or when all audio has arrived.

    if (
      bufferedBytes == DOWNLOAD_BUFFER_SIZE ||

      (downloadedBytes == expectedBytes && bufferedBytes > 0)) {

      unsigned long writeStarted =
        millis();

      size_t written = file.write(
        downloadBuffer.get(),
        bufferedBytes);

      flashWriteTime +=
        millis() - writeStarted;

      if (written != bufferedBytes) {

        Serial.println(
          "[DOWNLOAD] Flash write failed");

        return -2;
      }

      savedBytes += written;

      bufferedBytes = 0;

      lastDataAt = millis();
    }

    if (
      downloadedBytes < expectedBytes && !stream->connected() && stream->available() == 0) {

      Serial.println(
        "[DOWNLOAD] Connection lost");

      return -3;
    }

    if (
      millis() - lastDataAt > PLAYBACK_TIMEOUT_MS) {

      Serial.println(
        "[DOWNLOAD] Timeout");

      return -4;
    }

    yield();
  }

  unsigned long flushStarted =
    millis();

  file.flush();

  flashWriteTime +=
    millis() - flushStarted;

  unsigned long duration =
    millis() - started;

  float speed =

    savedBytes /

    (max(1UL, duration) / 1000.0f)

    / 1000.0f;

  Serial.println();

  Serial.println(
    "===== DOWNLOAD PERFORMANCE =====");

  Serial.print(
    "Downloaded bytes: ");

  Serial.println(downloadedBytes);

  Serial.print(
    "Saved bytes: ");

  Serial.println(savedBytes);

  Serial.print(
    "Total time: ");

  Serial.println(duration);

  Serial.print(
    "Flash write time: ");

  Serial.println(flashWriteTime);

  Serial.print(
    "Download speed: ");

  Serial.print(speed, 2);

  Serial.println(" KB/s");

  Serial.println(
    "================================");

  return (int)savedBytes;
}

bool downloadAudio(
  const String& audioURL) {

  if (!filesystemReady) {
    return false;
  }

  stopAudio();

  WiFiClient client;

  HTTPClient http;

  String fullURL =
    String(SERVER_URL) + audioURL;

  Serial.println();
  Serial.println("[DOWNLOAD] Starting...");

  if (!beginRequest(
        http,
        client,
        fullURL)) {

    return false;
  }

  const char* headerKeys[] = {
    "X-Sample-Rate",
    "X-Channels",
    "X-Bits-Per-Sample"
  };

  http.collectHeaders(
    headerKeys,
    3);

  http.setTimeout(
    PLAYBACK_TIMEOUT_MS);

  int status = http.GET();

  if (status != 200) {

    Serial.print("[DOWNLOAD] HTTP: ");
    Serial.println(status);

    http.end();

    return false;
  }

  int contentLength =
    http.getSize();

  if (
    contentLength <= 0 || contentLength > MAX_AUDIO_BYTES || contentLength % 2 != 0) {

    Serial.println(
      "[DOWNLOAD] Invalid file size");

    http.end();

    return false;
  }

  // Validate audio format.

  if (
    http.header(
          "X-Sample-Rate")
        .toInt()
      != SAMPLE_RATE
    ||

    http.header(
          "X-Channels")
        .toInt()
      != 1
    ||

    http.header(
          "X-Bits-Per-Sample")
        .toInt()
      != SPEAKER_BITS) {

    Serial.println(
      "[DOWNLOAD] Invalid PCM format");

    http.end();

    return false;
  }

  LittleFS.remove(
    AUDIO_FILE_PATH);

  FSInfo info;

  if (
    !LittleFS.info(info) || info.totalBytes - info.usedBytes < (size_t)contentLength + 16384) {

    Serial.println(
      "[DOWNLOAD] Insufficient filesystem space");

    http.end();

    return false;
  }

  File file = LittleFS.open(
    AUDIO_FILE_PATH,
    "w");

  if (!file) {

    Serial.println(
      "[DOWNLOAD] Cannot create file");

    http.end();

    return false;
  }

  unsigned long started =
    millis();

  // Download directly into flash,
  // without storing the complete file in RAM.

  int written = downloadBuffered(

    http,

    file,

    (size_t)contentLength);

  file.close();

  http.end();

  if (written != contentLength) {

    Serial.println(
      "[DOWNLOAD] Incomplete download");

    LittleFS.remove(
      AUDIO_FILE_PATH);

    return false;
  }

  File checkFile = LittleFS.open(
    AUDIO_FILE_PATH,
    "r");

  bool validFile =
    checkFile && checkFile.size() == (size_t)contentLength;

  checkFile.close();

  if (!validFile) {

    LittleFS.remove(
      AUDIO_FILE_PATH);

    return false;
  }

  Serial.println(
    "[DOWNLOAD] Completed");

  Serial.print(
    "[DOWNLOAD] Bytes: ");

  Serial.println(written);

  Serial.print(
    "[DOWNLOAD] Duration: ");

  Serial.println(
    millis() - started);

  return true;
}

bool playLocalAudio() {

  stopAudio();

  File file = LittleFS.open(
    AUDIO_FILE_PATH,
    "r");

  if (!file) {

    Serial.println(
      "[SPEAKER] File not found");

    return false;
  }

  size_t expectedBytes =
    file.size();

  if (
    expectedBytes == 0 || expectedBytes % 2 != 0) {

    file.close();

    return false;
  }

  setState(SPEAKING);

  if (!startSpeaker()) {

    file.close();

    return false;
  }

  Serial.println(
    "[SPEAKER] Local playback V6.2");

  Serial.print(
    "[SPEAKER] Volume: ");

  Serial.print(
    SPEAKER_VOLUME_PERCENT);

  Serial.println("%");

  unsigned long started =
    millis();

  size_t playedBytes = 0;

  uint32_t peakAmplitude = 0;

  bool success = true;

  while (
    playedBytes < expectedBytes) {

    size_t requested = min(
      (size_t)PLAYBACK_BUFFER_SIZE,
      expectedBytes - playedBytes);

    int bytesRead = file.read(
      playbackBuffer,
      requested);

    if (
      bytesRead <= 0 || bytesRead % 2 != 0) {

      success = false;

      break;
    }

    for (
      int i = 0;
      i < bytesRead;
      i += 2) {

      // PCM signed 16-bit little endian.

      uint16_t raw =
        (uint16_t)playbackBuffer[i]
        | ((uint16_t)
             playbackBuffer[i + 1]
           << 8);

      int16_t sample =
        (int16_t)raw;

      uint32_t amplitude =
        abs((int32_t)sample);

      if (
        amplitude > peakAmplitude) {

        peakAmplitude =
          amplitude;
      }

      if (!writeSpeakerSample(sample)) {

        success = false;

        break;
      }

      playedBytes += 2;
    }

    if (!success) {
      break;
    }

    yield();
  }

  // Flush pending DMA samples.

  if (success) {

    for (
      uint32_t i = 0;
      i < SAMPLE_RATE / 5;
      i++) {

      if (!writeSpeakerSample(0)) {

        success = false;

        break;
      }
    }

    delay(100);
  }

  stopAudio();

  file.close();

  unsigned long actualDuration =
    millis() - started;

  unsigned long expectedDuration =
    expectedBytes * 1000UL / (SAMPLE_RATE * 2UL);

  Serial.println();

  Serial.println(
    "===== PLAYBACK REPORT V6.2 =====");

  Serial.print("Expected bytes: ");
  Serial.println(expectedBytes);

  Serial.print("Played bytes: ");
  Serial.println(playedBytes);

  Serial.print("Expected duration: ");
  Serial.println(expectedDuration);

  Serial.print("Actual duration: ");
  Serial.println(actualDuration);

  Serial.print("Peak amplitude: ");
  Serial.println(peakAmplitude);

  Serial.print("Free heap: ");
  Serial.println(ESP.getFreeHeap());

  bool completed =
    success && playedBytes == expectedBytes;

  Serial.print("Result: ");

  Serial.println(
    completed ? "SUCCESS" : "FAILED");

  Serial.println(
    "================================");

  return completed;
}

bool playRAMAudio(
  const uint8_t* audio,
  size_t audioBytes) {

  if (
    !audio || audioBytes == 0 || audioBytes % 2 != 0) {
    return false;
  }

  stopAudio();

  setState(SPEAKING);

  if (!startSpeaker()) {
    return false;
  }

  Serial.println("[SPEAKER] RAM playback");

  unsigned long started = millis();

  bool success = true;

  size_t playedBytes = 0;

  for (size_t i = 0; i < audioBytes; i += 2) {

    uint16_t raw =
      (uint16_t)audio[i] | ((uint16_t)audio[i + 1] << 8);

    int16_t sample = (int16_t)raw;

    if (!writeSpeakerSample(sample)) {

      success = false;
      break;
    }

    playedBytes += 2;

    if (i % 256 == 0) {
      yield();
    }
  }

  if (success) {

    for (
      uint32_t i = 0;
      i < SAMPLE_RATE / 5;
      i++) {

      if (!writeSpeakerSample(0)) {
        success = false;
        break;
      }
    }

    delay(100);
  }

  stopAudio();

  Serial.println();
  Serial.println("===== RAM PLAYBACK =====");

  Serial.print("Expected bytes: ");
  Serial.println(audioBytes);

  Serial.print("Played bytes: ");
  Serial.println(playedBytes);

  Serial.print("Duration: ");
  Serial.println(millis() - started);

  Serial.print("Free heap: ");
  Serial.println(ESP.getFreeHeap());

  Serial.println("========================");

  return success && playedBytes == audioBytes;
}

// ==========================================
// 40. SMOOTH AUDIO PLAYBACK V6.1
// ==========================================

bool playAudioStream(
  const String& audioURL) {

  stopAudio();

  setState(GENERATING_AUDIO);

  WiFiClient client;
  HTTPClient http;

  String fullURL =
    String(SERVER_URL) + audioURL;

  if (!beginRequest(http, client, fullURL)) {
    return false;
  }

  const char* headerKeys[] = {
    "X-Sample-Rate",
    "X-Channels",
    "X-Bits-Per-Sample"
  };

  http.collectHeaders(headerKeys, 3);

  int status = http.GET();

  if (status != 200) {

    Serial.print("[AUDIO] HTTP: ");
    Serial.println(status);

    http.end();
    return false;
  }

  int contentLength = http.getSize();

  if (
    contentLength <= 0 || contentLength > MAX_AUDIO_BYTES || contentLength % 2 != 0) {
    http.end();
    return false;
  }

  if (
    http.header("X-Sample-Rate").toInt()
      != SAMPLE_RATE
    ||

    http.header("X-Channels").toInt()
      != 1
    ||

    http.header("X-Bits-Per-Sample").toInt()
      != SPEAKER_BITS) {
    http.end();
    return false;
  }

  size_t audioBytes = (size_t)contentLength;

  uint32_t freeHeap =
    ESP.getFreeHeap();

  uint32_t maxBlock =
    ESP.getMaxFreeBlockSize();

  Serial.println();
  Serial.println("===== AUDIO STRATEGY =====");

  Serial.print("Audio bytes: ");
  Serial.println(audioBytes);

  Serial.print("Free heap: ");
  Serial.println(freeHeap);

  Serial.print("Max free block: ");
  Serial.println(maxBlock);

  bool useRAM =

    audioBytes <= RAM_AUDIO_MAX_BYTES &&

    freeHeap >= audioBytes + RAM_RESERVED_BYTES &&

    maxBlock >= audioBytes;

  // ========================================
  // RAM PLAYBACK
  // ========================================

  if (useRAM) {

    uint8_t* ramAudio =
      (uint8_t*)malloc(audioBytes);

    if (ramAudio) {

      Serial.println("[AUDIO] Strategy: RAM");

      unsigned long started = millis();

      WiFiClient* stream =
        http.getStreamPtr();

      size_t received = 0;

      unsigned long lastDataAt = millis();

      bool downloadSuccess = stream != nullptr;

      while (
        downloadSuccess && received < audioBytes) {

        int available =
          stream->available();

        if (available > 0) {

          size_t amount = min(

            audioBytes - received,

            (size_t)available);

          int count = stream->read(

            ramAudio + received,

            amount);

          if (count > 0) {

            received += count;
            lastDataAt = millis();
          }
        }

        if (
          received < audioBytes && !stream->connected() && stream->available() == 0) {

          downloadSuccess = false;
          break;
        }

        if (
          millis() - lastDataAt > PLAYBACK_TIMEOUT_MS) {

          downloadSuccess = false;
          break;
        }

        yield();
      }

      http.end();

      client.stop();

      Serial.print("[RAM] Download time: ");
      Serial.println(millis() - started);

      if (
        downloadSuccess && received == audioBytes && ESP.getFreeHeap() >= RAM_RESERVED_BYTES) {

        bool played =
          playRAMAudio(
            ramAudio,
            audioBytes);

        free(ramAudio);

        return played;
      }

      free(ramAudio);

      Serial.println(
        "[AUDIO] RAM download failed");

    } else {

      Serial.println(
        "[AUDIO] RAM allocation failed");
    }
  }

  // ========================================
  // LITTLEFS FALLBACK
  // ========================================

  http.end();

  client.stop();

  Serial.println(
    "[AUDIO] Strategy: LittleFS");

  if (!downloadAudio(audioURL)) {

    Serial.println(
      "[AUDIO] Download failed");

    return false;
  }

  bool played =
    playLocalAudio();

  LittleFS.remove(AUDIO_FILE_PATH);

  return played;
}

// ==========================================
// 41. RETURN TO LISTENING MODE
// ==========================================

bool returnToReady() {

  stopAudio();

  // Allow remaining speaker sound
  // to decay before microphone RX.

  delay(300);

  if (
    WiFi.status() != WL_CONNECTED) {

    if (!connectWiFi()) {

      return false;
    }
  }

  if (!startMicrophone()) {

    return false;
  }

  drainMicrophone();

  resetFilter();

  resetSpeechHistory();

  clearPreRoll();

  cooldownUntil =
    millis() + COOLDOWN_MS;

  currentRecordingId = "";

  setState(IDLE);

  Serial.println();

  Serial.println(
    "[AGENT] READY AGAIN");

  Serial.print(
    "[RAM] Free heap: ");

  Serial.println(
    ESP.getFreeHeap());

  return true;
}

// ==========================================
// 42. COMPLETE CONVERSATION
// ==========================================

void processConversation() {

  resetSpeechHistory();

  bool recorded =
    recordConversation();

  if (!recorded) {

    Serial.println(
      "[AGENT] Recording failed");

    delay(1000);

    returnToReady();

    return;
  }

  String audioURL;

  bool audioReady =
    waitForAIResponse(
      audioURL);

  if (audioReady) {

    bool played =
      playAudioStream(
        audioURL);

    if (!played) {

      showError(
        "Playback failed");

      delay(1000);
    }

  } else {

    Serial.println(
      "[AGENT] No audio to play");
  }

  returnToReady();
}

// ==========================================
// 43. OLED IDLE ANIMATION
// ==========================================

void updateIdleAnimation() {

  unsigned long now =
    millis();

  if (
    !blinking && (int32_t)(now - nextBlink) >= 0) {

    blinking = true;

    blinkStarted = now;
  }

  if (
    blinking && now - blinkStarted >= 150) {

    blinking = false;

    nextBlink =
      now + random(2000, 5000);
  }

  unsigned long interval =
    blinking ? 150 : 500;

  if (
    now - lastRender >= interval) {

    lastRender = now;

    renderFace();
  }
}

// ==========================================
// 44. DEBUG
// ==========================================

void printDebug() {

  if (
    millis() - lastDebug < 2000) {

    return;
  }

  lastDebug = millis();

  Serial.print("RMS:");

  Serial.print(
    currentVolume);

  Serial.print(" Noise:");

  Serial.print(
    noiseFloor);

  Serial.print(" Start:");

  Serial.print(
    startThreshold);

  Serial.print(" Stop:");

  Serial.print(
    stopThreshold);

  Serial.print(" Speech:");

  Serial.print(
    speechDetected ? 1 : 0);

  Serial.print(" Heap:");

  Serial.println(
    ESP.getFreeHeap());
}

// ==========================================
// 45. INITIALIZE OLED
// ==========================================

void initOLED() {

  Wire.begin(
    OLED_SDA,
    OLED_SCL);

  uint8_t address = 0;

  Wire.beginTransmission(0x3C);

  if (
    Wire.endTransmission() == 0) {

    address = 0x3C;

  } else {

    Wire.beginTransmission(0x3D);

    if (
      Wire.endTransmission() == 0) {

      address = 0x3D;
    }
  }

  if (address != 0) {

    oledReady = display.begin(

      SSD1306_SWITCHCAPVCC,

      address,

      true,

      false);
  }

  Serial.print(
    "[OLED] ");

  Serial.println(

    oledReady

      ? "READY"

      : "NOT FOUND");
}

bool initFilesystem() {

  Serial.println("[FS] Mounting LittleFS...");

  LittleFSConfig config;

  // Jangan otomatis format penyimpanan
  // jika terjadi kegagalan mount.

  config.setAutoFormat(false);

  LittleFS.setConfig(config);

  if (!LittleFS.begin()) {

    Serial.println("[FS] Mount failed");

    return false;
  }

  FSInfo info;

  if (LittleFS.info(info)) {

    Serial.print("[FS] Total bytes: ");
    Serial.println(info.totalBytes);

    Serial.print("[FS] Used bytes: ");
    Serial.println(info.usedBytes);
  }

  LittleFS.remove(AUDIO_FILE_PATH);

  Serial.println("[FS] Ready");

  return true;
}

// ==========================================
// WEBSOCKET CLIENT V7.6
// ==========================================

// ==========================================
// 1. CHECK CONNECTION
// ==========================================

bool isWebSocketReady() {
  return wsInitialized && wsConnected && wsAuthenticated;
}

// ==========================================
// 2. SEND JSON MESSAGE
// ==========================================

bool sendWebSocketJSON(JsonDocument& doc) {

  if (!wsConnected) {
    return false;
  }

  char buffer[384];

  size_t required = measureJson(doc);

  if (required >= sizeof(buffer)) {

    Serial.println(
      "[WS] JSON payload too large");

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
// 3. SEND DEVICE INFORMATION
// ==========================================

void sendWebSocketDeviceInfo() {

  if (!isWebSocketReady()) {
    return;
  }

  JsonDocument doc;

  doc["type"] = "device.info";

  doc["firmwareVersion"] =
    WS_FIRMWARE_VERSION;

  doc["freeHeap"] =
    ESP.getFreeHeap();

  doc["maxFreeBlock"] =
    ESP.getMaxFreeBlockSize();

  doc["chipId"] =
    ESP.getChipId();

  doc["cpuFrequency"] =
    ESP.getCpuFreqMHz();

  doc["wifiRSSI"] =
    WiFi.RSSI();

  sendWebSocketJSON(doc);
}

// ==========================================
// 4. PRINT PERFORMANCE REPORT
// ==========================================

void printWebSocketPerformance() {

  if (wsTotalPongs == 0) {
    return;
  }

  float averageLatency =
    (float)wsTotalLatency / wsTotalPongs;

  Serial.println();

  Serial.println(
    "===== WEBSOCKET PERFORMANCE =====");

  Serial.print("[WS] Last latency: ");
  Serial.print(wsLastLatency);
  Serial.println(" ms");

  Serial.print("[WS] Minimum latency: ");
  Serial.print(wsMinimumLatency);
  Serial.println(" ms");

  Serial.print("[WS] Maximum latency: ");
  Serial.print(wsMaximumLatency);
  Serial.println(" ms");

  Serial.print("[WS] Average latency: ");
  Serial.print(averageLatency, 2);
  Serial.println(" ms");

  Serial.print("[WS] Total pongs: ");
  Serial.println(wsTotalPongs);

  Serial.print("[WS] Ping timeouts: ");
  Serial.println(wsPingTimeouts);

  Serial.print("[WS] Connections: ");
  Serial.println(wsConnectionCount);

  Serial.print("[WS] Disconnections: ");
  Serial.println(wsDisconnectCount);

  Serial.print("[WS] WiFi RSSI: ");
  Serial.print(WiFi.RSSI());
  Serial.println(" dBm");

  Serial.print("[WS] Free heap: ");
  Serial.println(ESP.getFreeHeap());

  Serial.print("[WS] Max free block: ");
  Serial.println(
    ESP.getMaxFreeBlockSize());

  Serial.println(
    "=================================");
}

// ==========================================
// 5. SEND APPLICATION PING
// ==========================================

void sendWebSocketPing() {

  if (!isWebSocketReady()) {
    return;
  }

  if (wsPingPending) {
    return;
  }

  unsigned long now = millis();

  JsonDocument doc;

  doc["type"] = "ping";

  doc["timestamp"] = now;

  wsPingStartedAt = now;

  wsLastPingAt = now;

  wsPingPending = true;

  bool sent = sendWebSocketJSON(doc);

  if (!sent) {

    wsPingPending = false;

    Serial.println(
      "[WS] Failed to send ping");
  }
}

// ==========================================
// 6. HANDLE PONG
// ==========================================

void handleWebSocketPong(
  JsonDocument& doc) {

  if (!wsPingPending) {
    return;
  }

  unsigned long clientTimestamp =
    doc["clientTimestamp"] | 0UL;

  if (
    clientTimestamp != wsPingStartedAt) {
    return;
  }

  unsigned long latency =
    millis() - wsPingStartedAt;

  wsPingPending = false;

  wsLastLatency = latency;

  wsTotalLatency += latency;

  wsTotalPongs++;

  if (
    wsTotalPongs == 1 || latency < wsMinimumLatency) {

    wsMinimumLatency = latency;
  }

  if (latency > wsMaximumLatency) {

    wsMaximumLatency = latency;
  }

  if (WS_DEBUG) {

    Serial.print("[WS] Pong latency: ");

    Serial.print(latency);

    Serial.println(" ms");
  }

  // Print complete statistics
  // after every 10 successful pings.

  if (wsTotalPongs % 10 == 0) {

    printWebSocketPerformance();
  }
}

// ==========================================
// 7. HANDLE JSON EVENTS
// ==========================================

void handleWebSocketMessage(
  uint8_t* payload,
  size_t length) {

  JsonDocument doc;

  DeserializationError error =
    deserializeJson(
      doc,
      payload,
      length);

  if (error) {

    Serial.print(
      "[WS] Invalid JSON: ");

    Serial.println(
      error.c_str());

    return;
  }

  const char* type =
    doc["type"] | "";

  // ========================================
  // CONNECTION ACK
  // ========================================

  if (
    strcmp(
      type,
      "device.connected")
    == 0) {

    wsAuthenticated = true;

    wsConnectedAt = millis();

    Serial.println();

    Serial.println(
      "[WS] Server authentication successful");

    Serial.print("[WS] Device ID: ");

    Serial.println(
      doc["deviceId"] | "");

    Serial.print("[WS] Protocol: ");

    Serial.println(
      doc["protocolVersion"] | "");

    Serial.print("[WS] Sample rate: ");

    Serial.println(
      doc["audio"]["sampleRate"] | 0);

    Serial.print("[WS] Free heap: ");

    Serial.println(
      ESP.getFreeHeap());

    sendWebSocketDeviceInfo();

    sendWebSocketPing();

    return;
  }

  // ========================================
  // APPLICATION PONG
  // ========================================

  if (
    strcmp(type, "pong") == 0) {

    handleWebSocketPong(doc);

    return;
  }

  // ========================================
  // AGENT STATUS
  // Reserved for V7.7+
  // ========================================

  if (
    strcmp(type, "agent.status") == 0) {

    const char* status =
      doc["status"] | "";

    Serial.print("[WS] Agent status: ");

    Serial.println(status);

    return;
  }

  // ========================================
  // AUDIO START
  // Reserved for V7.7
  // ========================================

  if (
    strcmp(type, "audio.start") == 0) {

    Serial.println(
      "[WS] Audio start received");

    Serial.println(
      "[WS] Playback is not enabled in V7.6");

    return;
  }

  // ========================================
  // AUDIO END
  // ========================================

  if (
    strcmp(type, "audio.end") == 0) {

    Serial.println(
      "[WS] Audio end received");

    return;
  }

  // ========================================
  // AUDIO ERROR
  // ========================================

  if (
    strcmp(type, "audio.error") == 0) {

    Serial.print("[WS] Audio error: ");

    Serial.println(
      doc["message"] | "");

    return;
  }

  // ========================================
  // OTHER EVENTS
  // ========================================

  if (WS_DEBUG) {

    Serial.print("[WS] Event: ");

    Serial.println(type);
  }
}

// ==========================================
// 8. HANDLE WEBSOCKET EVENTS
// ==========================================

void onWebSocketEvent(
  WStype_t type,
  uint8_t* payload,
  size_t length) {

  switch (type) {

      // ======================================
      // CONNECTED
      // ======================================

    case WStype_CONNECTED:

      wsConnected = true;

      wsAuthenticated = false;

      wsPingPending = false;

      wsConnectionCount++;

      wsConnectedAt = millis();

      Serial.println();

      Serial.println(
        "[WS] WebSocket connected");

      Serial.println(
        "[WS] Waiting for server ACK...");

      break;


      // ======================================
      // DISCONNECTED
      // ======================================

    case WStype_DISCONNECTED:

      if (wsConnected) {
        wsDisconnectCount++;

        Serial.println(
          "[WS] Active connection disconnected");

      } else {

        Serial.println(
          "[WS] Connection attempt failed");
      }

      wsConnected = false;
      wsAuthenticated = false;
      wsPingPending = false;

      Serial.print("[WS] WiFi status: ");
      Serial.println(WiFi.status());

      Serial.print("[WS] WiFi RSSI: ");
      Serial.println(WiFi.RSSI());

      Serial.print("[WS] Free heap: ");
      Serial.println(ESP.getFreeHeap());

      break;

      // ======================================
      // TEXT MESSAGE
      // ======================================

    case WStype_TEXT:

      handleWebSocketMessage(
        payload,
        length);

      break;


      // ======================================
      // BINARY MESSAGE
      // ======================================

    case WStype_BIN:

      // Audio playback will be implemented
      // in V7.7.

      Serial.print(
        "[WS] Binary received: ");

      Serial.print(length);

      Serial.println(" bytes");

      break;


      // ======================================
      // PROTOCOL PING
      // ======================================

    case WStype_PING:

      // Library automatically handles pong.

      break;


      // ======================================
      // PROTOCOL PONG
      // ======================================

    case WStype_PONG:

      break;


      // ======================================
      // ERROR
      // ======================================

    case WStype_ERROR:

      Serial.println(
        "[WS] Connection error");

      break;


    default:

      break;
  }
}

// ==========================================
// 9. INITIALIZE WEBSOCKET
// ==========================================

void initWebSocket() {

  if (wsInitialized) {
    return;
  }

  Serial.println();
  Serial.println(
    "===== WEBSOCKET INIT V7.6.1 =====");

  Serial.print("[WS] Host: ");
  Serial.println(WS_HOST);

  Serial.print("[WS] Port: ");
  Serial.println(WS_PORT);

  Serial.print("[WS] Path: ");
  Serial.println(WS_PATH);

  // Persistent authentication headers.
  // Do not append an extra newline
  // after the final header.

  int headerLength = snprintf(
    wsHeaders,
    sizeof(wsHeaders),
    "x-device-id: %s\r\n"
    "x-device-token: %s",
    DEVICE_ID,
    DEVICE_TOKEN);

  if (
    headerLength < 0 || headerLength >= (int)sizeof(wsHeaders)) {
    Serial.println(
      "[WS] Invalid authentication headers");

    return;
  }

  // Initialize connection.

  webSocket.begin(
    WS_HOST,
    WS_PORT,
    WS_PATH,
    "arduino");

  // Set authentication after begin().

  webSocket.setExtraHeaders(
    wsHeaders);

  webSocket.onEvent(
    onWebSocketEvent);

  webSocket.setReconnectInterval(
    WS_RECONNECT_INTERVAL_MS);

  // Temporarily rely on server heartbeat.
  // Existing audio operations are blocking.

  webSocket.disableHeartbeat();

  wsConnected = false;
  wsAuthenticated = false;
  wsPingPending = false;
  wsInitialized = true;

  Serial.println(
    "[WS] Initialization completed");

  Serial.println(
    "================================");
}

// ==========================================
// 10. PROCESS WEBSOCKET
// ==========================================

void processWebSocket(
  bool allowReconnect) {
  if (!wsInitialized) {
    return;
  }

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  // During microphone recording or I2S
  // playback, avoid starting new connections.

  if (!allowReconnect && !wsConnected) {
    return;
  }

  webSocket.loop();

  unsigned long now = millis();

  if (
    wsConnected && !wsAuthenticated && now - wsConnectedAt > 5000) {

    Serial.println(
      "[WS] Server ACK timeout");

    webSocket.disconnect();

    return;
  }

  if (!isWebSocketReady()) {
    return;
  }

  // Application ping timeout.

  if (
    wsPingPending && now - wsPingStartedAt > WS_PING_TIMEOUT_MS) {

    wsPingPending = false;

    wsPingTimeouts++;

    Serial.println(
      "[WS] Application ping timeout");
  }

  // Application-level latency monitoring.

  if (
    !wsPingPending && now - wsLastPingAt >= WS_PING_INTERVAL_MS) {

    sendWebSocketPing();
  }
}

// ==========================================
// 46. SETUP
// ==========================================

void setup() {
  Serial.begin(115200);

  delay(500);

  randomSeed(micros());

  Serial.println();

  Serial.println(
    "==============================");

  Serial.println(
    "RUMI AI AGENT V6.1");

  Serial.println(
    "SMOOTH PLAYBACK + FULL VOLUME");

  Serial.println(
    "==============================");

  Serial.print(
    "Playback buffer: ");

  Serial.println(
    PLAYBACK_BUFFER_SIZE);

  Serial.print(
    "Playback prefill: ");

  Serial.print(
    "Speaker volume: ");

  Serial.print(
    SPEAKER_VOLUME_PERCENT);

  Serial.println("%");

  initOLED();

  filesystemReady = initFilesystem();

  if (!filesystemReady) {

    showError("LittleFS failed");

    while (true) {
      delay(1000);
    }
  }

  while (!connectWiFi()) {

    delay(2000);
  }

  while (!startMicrophone()) {

    delay(2000);
  }

  while (!calibrateMicrophone()) {

    stopAudio();

    delay(1000);

    while (!startMicrophone()) {

      delay(1000);
    }
  }

  nextBlink =
    millis() + 2000;

  cooldownUntil =
    millis() + COOLDOWN_MS;

  setState(IDLE);

  Serial.println();

  Serial.println(
    "[AGENT] AUTOMATIC MODE ENABLED");

  Serial.println(
    "[AGENT] No button required");

  Serial.print(
    "[RAM] Free heap: ");

  Serial.println(
    ESP.getFreeHeap());

  initWebSocket();
}

// ==========================================
// 47. MAIN LOOP
// ==========================================

void loop() {
  // ========================================
  // RECOVER WIFI
  // ========================================

  if (
    WiFi.status() != WL_CONNECTED) {

    stopAudio();

    if (!returnToReady()) {

      delay(1000);

      return;
    }
  }

  processWebSocket();

  // ========================================
  // RECOVER MICROPHONE
  // ========================================

  if (
    audioMode != AUDIO_MIC || currentState != IDLE) {

    if (!returnToReady()) {

      delay(1000);

      return;
    }
  }

  // ========================================
  // AUTOMATIC VOICE DETECTION
  // ========================================

  int16_t a;
  int16_t b;

  if (readFrame(a, b)) {

    pushPreRoll(a, b);

    if (collectVADFrame(a, b)) {

      speechDetected =
        isSpeechCandidate(false);

      adaptNoiseFloor();

      bool cooldownFinished =
        (int32_t)(millis() - cooldownUntil) >= 0;

      if (cooldownFinished) {

        bool confirmed =
          confirmSpeech(
            speechDetected);

        if (confirmed) {

          processConversation();

          return;
        }

      } else {

        resetSpeechHistory();
      }
    }
  }

  // ========================================
  // OLED ANIMATION
  // ========================================

  if (
    speechVotes == 0 && !speechDetected) {

    updateIdleAnimation();
  }

  printDebug();

  yield();
}