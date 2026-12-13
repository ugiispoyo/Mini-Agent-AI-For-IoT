# Ruma — Local Voice AI Agent

A local, voice-controlled desktop robot with an animated OLED face, automatic microphone recording, Indonesian speech recognition, local AI inference and spoken responses. The project separates embedded firmware, a Fastify orchestration server and a Python speech engine.

> **Updated: December 13, 2026 — NodeMCU V7.6.1 and ESP32 DevKit V1 firmware V2.0.3.** Preserve the legacy NodeMCU firmware and both ESP32 streaming benchmarks. ESP32 WebSocket V2 playback has passed hardware benchmarks; the integrated firmware has demonstrated OLED, microphone calibration, VAD and WebSocket connectivity. The last supplied conversation log failed at the missing HTTP conversation route (404). A route implementation was subsequently provided, but successful end-to-end conversation has not yet been documented. ESP32-S3 remains a future target.

| Target | Firmware | Response transport | Validation |
|---|---|---|---|
| NodeMCU ESP8266 | V7.6.1 | HTTP PCM download, RAM/LittleFS | Complete conversations observed |
| ESP32 DevKit V1 (classic ESP32, not S3) | V2.0.3 + optional latest face edit | WebSocket V2 streaming | Playback benchmark passed; integrated conversation pending verification |
| ESP32-S3 | Future | Planned streaming | Not validated |

## Contents

- [Architecture](#architecture)
- [Hardware requirements](#hardware-requirements)
- [NodeMCU wiring](#nodemcu-wiring)
- [ESP32 DevKit V1 wiring and power](#esp32-devkit-v1-wiring-and-power)
- [Repository layout](#repository-layout)
- [Installation](#installation)
- [Environment configuration](#environment-configuration)
- [Running the project](#running-the-project)
- [API and transport contracts](#api-and-transport-contracts)
- [Testing and benchmarks](#testing-and-benchmarks)
- [Troubleshooting](#troubleshooting)
- [Security and storage](#security-and-storage)

## Architecture

### Legacy NodeMCU conversation path

```mermaid
flowchart LR
    MIC[INMP441] --> MCU[NodeMCU ESP8266]
    MCU -->|UDP PCM candidates :5006| API[Fastify :5005]
    MCU -->|HTTP start / finish / status| API
    API -->|WAV multipart| STT[Silero VAD + MLX Whisper :5008]
    STT -->|Transcription| API
    API -->|Chat API| LLM[Ollama :11434]
    LLM -->|Answer| API
    API -->|Generate PCM| TTS[Piper + SciPy :5008]
    TTS --> API
    API -->|HTTP PCM download| FS[NodeMCU LittleFS or RAM]
    FS --> I2S[I2S + MAX98357A]
    I2S --> SPK[Speaker]
    MCU --> OLED[SSD1306 OLED]
    MCU <-->|WebSocket events and ping/pong| API
```

The microphone and speaker currently operate in half-duplex mode. The microphone stops while a response is processed and played; it resumes after playback and a cooldown. The robot detects speech automatically; no push-to-talk button is required.

### ESP32 streaming playback path

```mermaid
flowchart LR
    LLM[Ollama full answer] --> P[Piper phrase synthesis]
    P -->|HTTP PCM stream| F[Fastify audio-stream service]
    F -->|WebSocket binary frames| R[Device RAM ring buffer]
    R --> D[I2S DMA]
    D --> S[Speaker]
    R -->|Returned byte credit| F
```

The streaming pipeline has passed hardware playback tests on ESP32 DevKit V1 using both the original WebSocket protocol and V2. V2 negotiates a per-device audio profile rather than imposing the legacy global 8192-byte buffer. The NodeMCU continues to use HTTP playback. Streaming removes the need to download a complete audio file before speaking, not the need to transfer audio over the network.

### ESP32 integrated conversation path

```mermaid
flowchart LR
    M[INMP441 I2S1 RX] --> V[ESP32 local RMS VAD and pre-roll]
    V -->|HTTP start and finish| B[Fastify conversation V2]
    V -->|UDP PCM port 5006| B
    B --> S[Silero VAD and Whisper]
    S --> B
    B --> L[Ollama]
    L --> B
    B --> P[Piper PCM stream]
    P --> B
    B -->|WebSocket V2 binary PCM| R[32 KiB ring buffer]
    R -->|I2S0 TX| A[MAX98357A speaker]
    R -->|Byte credits| B
    V --> O[OLED face state]
    R --> O
```

The integrated sketch keeps the network loop, playback task, microphone task and OLED task separate. Recording is suppressed during playback; the current design is turn-based, not simultaneous full-duplex conversation or barge-in. The conversation finish HTTP request runs in the microphone task while the main loop continues servicing WebSocket audio. The server route must exist for the entire path to work.

| Component | Technology | Role |
|---|---|---|
| Firmware | Arduino C++, ESP8266 and ESP32 Arduino cores | VAD, OLED, UDP capture, legacy HTTP playback or ESP32 WebSocket V2 playback |
| Backend | Node.js, Fastify, ws | Sessions, audio reconstruction, job queue, AI orchestration |
| Speech recognition | Silero VAD, MLX Whisper | Speech filtering and Indonesian transcription |
| AI | Ollama, Qwen3 4B Instruct | Local text responses and short conversation memory |
| TTS | Piper, NumPy, SciPy | Indonesian voice, PCM generation and phrase streaming |
| Storage | Local filesystem, LittleFS | Diagnostic recordings, generated responses and legacy device playback |

## Hardware requirements

### Robot bill of materials

| Quantity | Component | Notes |
|---:|---|---|
| 1 | NodeMCU ESP8266 or ESP32 DevKit V1 | Choose one target; both use 3.3 V logic |
| 1 | INMP441 I2S digital microphone | 3.3 V supply only |
| 1 | MAX98357A I2S mono amplifier breakout | Verify breakout pin labels and voltage rating |
| 1 | SSD1306 I2C OLED, 128 × 64 | Typically address 0x3C, sometimes 0x3D |
| 1 | Speaker, typically 4–8 ohm | Match amplifier and speaker power ratings; 3 W rated speaker is a practical option |
| 1 | Regulated 5 V supply, approximately 2 A for amplifier alone or 3 A for shared ESP32 system | Size for actual load; 3 A is a recommended supply rating, not measured consumption |
| 1 | USB data cable | Programming and NodeMCU power |
| 1 | Breadboard and jumper wires | Short I2S wires recommended |

### Host computer

The reference machine is an Apple Silicon MacBook Air M4 with 24 GB RAM. This is a tested configuration, not a mandatory minimum. A practical starting point for the complete local stack is an Apple Silicon Mac with 16 GB unified memory and at least 10–20 GB free disk space; lower memory configurations may work but have not been benchmarked. The existing MLX Whisper implementation is Apple Silicon-oriented. Linux/Windows/Intel Mac users need a compatible STT implementation (for example, a separately integrated Whisper runtime), not just a different installation command.

Use a trusted 2.4 GHz Wi-Fi network, with the robot and host reachable on the same LAN. No Docker, cloud AI subscription, or public internet endpoint is required for normal local operation after packages and models have been downloaded.

## NodeMCU wiring

Disconnect power before rewiring. Use the **GPIO number and board label together**: `D3` is GPIO0, whereas `RX` is GPIO3. The ESP8266 I2S pin mapping is fixed for the current driver.

### INMP441 microphone (I2S RX)

| INMP441 | NodeMCU | GPIO | Direction |
|---|---|---:|---|
| VDD | 3V3 | — | Power |
| GND | GND | — | Ground |
| SCK / BCLK | D7 | 13 | MCU → microphone |
| WS / LRCLK | D5 | 14 | MCU → microphone |
| SD / DOUT | D6 | 12 | Microphone → MCU |
| L/R | GND | — | Channel selection |

The firmware captures two candidate sample words and selects a usable channel in the backend. The selected software channel label (A/B) does not necessarily correspond to the breakout's physical L/R label.

### MAX98357A amplifier (I2S TX)

| MAX98357A | Connection | GPIO | Direction |
|---|---|---:|---|
| VIN | Regulated external 5 V | — | Power |
| GND | Common ground with NodeMCU | — | Ground |
| DIN | RX | 3 | MCU → amplifier |
| BCLK | D8 | 15 | MCU → amplifier |
| LRC / LRCLK | D4 | 2 | MCU → amplifier |
| SD / EN | Breakout default, if enabled | — | Verify module documentation |
| GAIN | Breakout default | — | Verify module documentation |
| SPK+ | Speaker + | — | Differential output |
| SPK− | Speaker − | — | Differential output |

Do not connect either speaker terminal to GND. The amplifier uses a bridge-tied output. Do not feed 5 V into an ESP8266 GPIO, microphone VDD or OLED logic pin. GPIO2 must remain high and GPIO15 low at normal boot; attached modules must not override those levels. GPIO3 is also UART RX and may be connected to the onboard USB-UART transmitter. If programming fails or bus contention is suspected, disconnect amplifier DIN during programming; inspect the board schematic and provide suitable UART isolation before sustained I2S use. Avoid connecting separate 5 V power sources together unless the power arrangement explicitly supports it. Join grounds only when powering the NodeMCU by USB and amplifier separately.

### SSD1306 OLED (I2C)

| OLED | NodeMCU | GPIO |
|---|---|---:|
| VCC | 3V3 | — |
| GND | GND | — |
| SCL | D1 | 5 |
| SDA | D2 | 4 |

### Wiring diagram

```mermaid
flowchart LR
    subgraph MCU[NodeMCU ESP8266]
      P3[3V3]
      G[GND]
      D7[D7 GPIO13]
      D5[D5 GPIO14]
      D6[D6 GPIO12]
      D1[D1 GPIO5]
      D2[D2 GPIO4]
      RX[RX GPIO3]
      D8[D8 GPIO15]
      D4[D4 GPIO2]
    end
    subgraph MIC[INMP441]
      MV[VDD]
      MG[GND + L/R]
      MS[SCK]
      MW[WS]
      MD[SD]
    end
    subgraph OLED[SSD1306]
      OV[VCC]
      OG[GND]
      OC[SCL]
      OD[SDA]
    end
    subgraph AMP[MAX98357A]
      AV[VIN]
      AG[GND]
      AD[DIN]
      AB[BCLK]
      AL[LRC]
      AP[SPK+]
      AN[SPK-]
    end
    P3 --- MV
    P3 --- OV
    G --- MG
    G --- OG
    G --- AG
    D7 --> MS
    D5 --> MW
    MD --> D6
    D1 --- OC
    D2 --- OD
    RX --> AD
    D8 --> AB
    D4 --> AL
    PSU[External regulated 5V] --> AV
    PSU_G[Supply GND] --- G
    AP --- S1[Speaker +]
    AN --- S2[Speaker -]
```

The pin tables are authoritative for this build; the diagram is a logical wiring representation, not a physical breadboard layout. Check breakout labels before connecting power.

## ESP32 DevKit V1 wiring and power

### Reference board

Classic ESP32 DevKit V1, 30 pins, ESP32-D0WD-V3 revision 3.1, dual-core 240 MHz, 4 MB flash, no PSRAM, CP2102 USB-UART and Micro USB. The board is not an ESP32-S3. GPIO labels printed as `D21`, `D22`, etc. refer to the corresponding GPIO numbers on this board; do not reuse ESP8266 D-pin numbering.

### INMP441 microphone — I2S1 RX

| INMP441 | ESP32 pin | Direction |
|---|---|---|
| VDD | 3V3 | Power |
| GND | GND | Ground |
| SCK / BCLK | GPIO26 (D26) | ESP32 → microphone |
| WS / LRCLK | GPIO25 (D25) | ESP32 → microphone |
| SD / DOUT | GPIO34 (D34) | Microphone → ESP32 |
| L/R | GND | Left slot |

GPIO34 is input-only, suitable for microphone data. The sketch reads 32-bit stereo I2S frames, extracts the left slot, applies a high-pass filter and converts to signed 16-bit PCM. It sends PCM in candidate A and zero in candidate B to retain the existing UDP packet layout.

### MAX98357A amplifier — I2S0 TX

| MAX98357A | ESP32 / power connection |
|---|---|
| VIN | Regulated external 5 V |
| GND | Common ground |
| BCLK | GPIO27 (D27) |
| LRC / LRCLK | GPIO14 (D14) |
| DIN | GPIO32 (D32) |
| SD / EN, GAIN | Breakout default; verify module |
| SPK+ | Speaker + only |
| SPK− | Speaker − only |

Mono PCM is duplicated into stereo slots for the amplifier. Never connect SPK+ or SPK− to ground. The firmware drives speaker signal pins low when idle; this is not a hardware amplifier shutdown guarantee.

### SSD1306 OLED — I2C

| OLED | ESP32 pin |
|---|---|
| VCC | 3V3 |
| GND | GND |
| SDA | GPIO21 (D21) |
| SCL | GPIO22 (D22) |

V2.0.2 and V2.0.3 use 100 kHz I2C, scan 0x3C and 0x3D with up to three attempts, and use a 20 ms Wire timeout. A missing display does not intentionally stop audio operation. Avoid GPIO6–11 (flash), boot strapping pins and UART0 for new peripherals unless their constraints are understood.

### Power options

**USB development mode:** power ESP32 from the Mac through a data-capable Micro USB cable. Power the amplifier separately from regulated 5 V and join grounds only. Do not tie the separate supply's positive rail to ESP32 VIN while USB is connected.

**Standalone USB mode:** use a regulated 5 V USB charger (2 A is a practical starting point for the ESP32), with the amplifier on its suitable external supply and common ground.

**Standalone VIN mode (recommended for a single supply):** use regulated 5 V DC, approximately 3 A capacity for the complete robot. Disconnect USB first. Split 5 V and ground in parallel to the ESP32 VIN/GND and amplifier VIN/GND. On the reference board, VIN and GND are near the USB end; use the actual printed labels, not an assumed orientation. Verify the exact board accepts 5 V on VIN. OLED and microphone are powered from ESP32 3V3, not the 5 V rail.

```mermaid
flowchart LR
    P[Regulated 5V DC positive] --> EV[ESP32 VIN]
    P --> AV[MAX98357A VIN]
    G[Supply negative / common ground] --> EG[ESP32 GND]
    G --> AG[MAX98357A GND]
    G --> MG[INMP441 GND and L/R]
    G --> OG[OLED GND]
    E3[ESP32 3V3] --> MV[INMP441 VDD]
    E3 --> OV[OLED VCC]
    E26[GPIO26] --> MS[INMP441 SCK]
    E25[GPIO25] --> MW[INMP441 WS]
    MD[INMP441 SD] --> E34[GPIO34]
    E27[GPIO27] --> AB[MAX98357A BCLK]
    E14[GPIO14] --> AL[MAX98357A LRC]
    E32[GPIO32] --> AD[MAX98357A DIN]
    E21[GPIO21] --- OS[OLED SDA]
    E22[GPIO22] --- OC[OLED SCL]
    AP[MAX98357A SPK+] --- SP[Speaker +]
    AN[MAX98357A SPK-] --- SN[Speaker -]
```

Disconnect power before wiring. Do not connect 5 V to 3V3 or any GPIO; never apply mains voltage directly. Use short wires, adequate supply capacity and common ground. Disconnect external VIN power before connecting the programming USB cable. Firmware boots from flash without a computer USB connection, but Fastify, Python and Ollama must remain running on the reachable LAN host.

## Repository layout

```text
mini-agent-ai/
├── README.md
├── backend/
│   ├── package.json
│   ├── package-lock.json
│   ├── .env                    # private
│   ├── src/
│   │   ├── app.js
│   │   ├── routes/
│   │   │   ├── audio-udp.js
│   │   │   ├── agent.js
│   │   │   ├── websocket.js
│   │   │   ├── audio-stream.js
│   │   │   ├── conversation-v2.js
│   │   │   └── v2/
│   │   │       ├── websocket.js
│   │   │       └── audio-stream.js
│   │   ├── prompts/agent.prompt.js
│   │   └── services/
│   │       ├── udp.service.js
│   │       ├── speech.service.js
│   │       ├── agent.service.js
│   │       ├── gpt.service.js
│   │       ├── ollama.service.js
│   │       ├── memory.service.js
│   │       ├── tts.service.js
│   │       ├── websocket.service.js
│   │       ├── audio-flow.service.js
│   │       ├── audio-stream.service.js
│   │       └── v2/
│   │           ├── websocket.service.js
│   │           ├── audio-flow.service.js
│   │           ├── audio-profile.service.js
│   │           └── audio-stream.service.js
│   ├── scripts/
│   │   ├── test-websocket.js
│   │   ├── test-audio-stream.js
│   │   ├── test-esp32-stream.js
│   │   ├── test-esp32-stream-v2.js
│   │   ├── check-ws-devices.js
│   │   └── test-ws-v2-connection.js
│   ├── recordings/             # generated, private
│   └── stream-output/          # simulator output
├── speech-engine/
│   ├── .venv/
│   ├── .env                    # private
│   ├── requirements.txt
│   ├── main.py
│   ├── services/
│   │   ├── vad.py
│   │   ├── whisper.py
│   │   └── tts.py
│   ├── models/tts/
│   ├── test_tts.py
│   ├── benchmark_tts.py
│   ├── benchmark_stream.py
│   └── benchmark-output/
└── firmware/
    ├── mini_agent_ai_ESP8266_NodeMCU/
    │   └── mini_agent_ai_esp8266_nodemcu.ino
    ├── esp32_streaming_benchmark/
    │   └── esp32_streaming_benchmark.ino
    ├── esp32_streaming_benchmark_v2/
    │   └── esp32_streaming_benchmark_v2.ino
    └── mini_agent_ai_esp32/
        ├── mini_agent_ai_esp32.ino
        └── ruma_display.h
```

Earlier NodeMCU sketches may also exist at `firmware/mini_agent_ai_full/mini_agent_ai_full.ino` or `firmware/mini_agent_ai_wifi/mini_agent_ai_wifi.ino`. Preserve it if present. The tree reflects files discussed during development, not an exhaustive repository inventory; older HTTP routes or additional configuration modules may still exist.

## Installation

### 1. Host prerequisites (macOS / Apple Silicon)

Install [Homebrew](https://brew.sh/) if needed, then:

```bash
brew install node python@3.12 ffmpeg jq ollama
node --version
python3.12 --version
ffmpeg -version
ollama --version
```

Node.js 22 or 24 LTS is a reasonable baseline for native fetch, AbortSignal.any and ESM. Use the existing lockfile and installed versions when reproducing a working build. Python 3.12 is the recommended project interpreter; avoid accidentally creating the environment with the global Python 3.14 installation. FFmpeg is useful for diagnostics and legacy conversion; V7.2 Piper generation itself no longer needs a subprocess.

### 2. Fastify backend

From the repository root:

```bash
cd backend
npm ci                 # when package-lock.json exists and matches package.json
# Otherwise use npm install
npm list fastify @fastify/websocket ws dotenv
```

For an existing Fastify 5 project missing dependencies:

```bash
npm install fastify@5 dotenv @fastify/websocket@11 ws
```

Do not upgrade an existing working Fastify major version merely to follow this example. Match the WebSocket plugin to the installed Fastify major. If `gpt.service.js` statically imports the optional OpenAI SDK, install `openai` as well (`npm install openai`); local Ollama operation does not require an OpenAI key. Built-in Node modules such as `fs`, `path`, `dgram`, `crypto` and `timers/promises` require no npm package.

The backend uses ES modules (`"type": "module"` in package.json). If the project lacks run scripts, a minimal example is:

```json
{
  "type": "module",
  "scripts": {
    "dev": "node --watch src/app.js",
    "start": "node src/app.js"
  }
}
```

Merge these fields into the existing package.json; do not replace the file or remove its dependencies. Register `@fastify/websocket` before routes. Load environment variables before importing modules that read them at initialization.

### 3. Python speech engine

```bash
cd speech-engine
python3.12 -m venv .venv
source .venv/bin/activate
python -m pip install --upgrade pip
python -m pip install -r requirements.txt
```

If requirements.txt needs to be reconstructed, the known direct dependencies are:

```text
fastapi
uvicorn
python-dotenv
python-multipart
numpy
scipy
torch
torchaudio
onnxruntime
silero-vad
mlx-whisper
piper-tts
```

Install from this list only if the existing requirements file is missing or incomplete. Preserve the known working package versions, particularly Piper and its `PiperVoice.synthesize()` / `SynthesisConfig` API. Exact installed versions have not been inspected. Save a reproducible snapshot from the working environment:

```bash
python -m pip check
python -m pip freeze > requirements.lock.txt
python -c 'from piper import PiperVoice, SynthesisConfig; import mlx_whisper, scipy; print("Speech imports OK")'
```

### 4. Download Piper Indonesian voice

From `speech-engine/`:

```bash
mkdir -p models/tts
python -m piper.download_voices --help
python -m piper.download_voices id_ID-news_tts-medium --download-dir models/tts
```

If the installed downloader does not support this command, obtain both files from the [Piper voice repository](https://huggingface.co/rhasspy/piper-voices/tree/main/id/id_ID/news_tts/medium):

```bash
BASE=https://huggingface.co/rhasspy/piper-voices/resolve/main/id/id_ID/news_tts/medium
curl -fL "$BASE/id_ID-news_tts-medium.onnx" -o models/tts/id_ID-news_tts-medium.onnx
curl -fL "$BASE/id_ID-news_tts-medium.onnx.json" -o models/tts/id_ID-news_tts-medium.onnx.json
```

Keep the ONNX model and JSON configuration together. Check the model card and license before redistribution. MLX Whisper downloads its configured model on first use (internet and sufficient disk space required). Silero VAD may also initialize local model assets. Warm up all components before benchmarking.

### 5. Ollama model

In a separate terminal, start Ollama if it is not already running:

```bash
ollama serve
```

Then in another terminal:

```bash
ollama pull qwen3:4b-instruct
ollama list
curl -fsS http://127.0.0.1:11434/api/tags | jq
```

Preload the model and keep it resident:

```bash
curl -fsS http://127.0.0.1:11434/api/chat \
  -H 'Content-Type: application/json' \
  -d '{"model":"qwen3:4b-instruct","messages":[],"keep_alive":-1,"stream":false}'
ollama ps
```

Do not substitute a different model during transport benchmarks. The local provider does not require an OpenAI API key or ChatGPT subscription.

### 6. Arduino IDE / NodeMCU

Install [Arduino IDE](https://www.arduino.cc/en/software). In Preferences, add the following Additional Boards Manager URL:

```text
https://arduino.esp8266.com/stable/package_esp8266com_index.json
```

Install the `esp8266` platform by ESP8266 Community using Boards Manager. Core 3.1.2 is the reference API baseline; check the actual installed version before changing it.

Install these libraries through Library Manager:

| Library | Author / notes |
|---|---|
| ArduinoJson | Benoit Blanchon, v7 API (`JsonDocument`) |
| Adafruit GFX Library | Adafruit |
| Adafruit SSD1306 | Adafruit |
| Adafruit BusIO | Adafruit, dependency of display libraries |
| WebSockets | Markus Sattler (arduinoWebSockets, not ArduinoWebsockets by Gil Maimon) |

The ESP8266 core supplies `ESP8266WiFi.h`, `ESP8266HTTPClient.h`, `WiFiUdp.h`, `Wire.h`, `LittleFS.h`, `I2S.h` and `core_esp8266_i2s.h`. Do not install an unrelated I2S library over the core driver.

Select these board settings (menu names may vary by core version):

| Setting | Value |
|---|---|
| Board | NodeMCU 1.0 (ESP-12E Module) |
| CPU frequency | 160 MHz |
| Flash size | 4 MB, filesystem 2 MB |
| Upload speed | 115200 as a conservative starting point |
| Serial Monitor | 115200 baud |
| Port | Actual USB serial device |
| Wi-Fi sleep | Disabled in existing sketch |

If the serial port is missing, identify the board's USB-UART chip (CH340 or CP210x are common) and install the appropriate vendor driver only if macOS requires it. Use a data-capable cable.

### 7. Arduino IDE / ESP32 DevKit V1

Add the ESP32 board manager URL alongside the existing ESP8266 URL:

```text
https://espressif.github.io/arduino-esp32/package_esp32_index.json
```

Install `esp32` by Espressif Systems in Boards Manager. The reference core is **3.3.12**. Keep the existing working version. Install the same ArduinoJson 7, WebSockets by Markus Sattler, Adafruit GFX, SSD1306 and BusIO libraries listed above. The ESP32 core provides `WiFi.h`, `WiFiUdp.h`, `HTTPClient.h`, `ESP_I2S.h`, `Wire.h` and FreeRTOS. Do not install the ESP8266 I2S driver for this target.

| Arduino setting | ESP32 reference |
|---|---|
| Board | DOIT ESP32 DEVKIT V1 |
| CPU | 240 MHz |
| Flash | 4 MB |
| PSRAM | None |
| Upload speed | 115200 conservative starting point |
| Serial Monitor | 115200 baud |
| USB port | `/dev/cu.usbserial-0001` in the observed Mac setup; select actual port |
| Partition scheme | Existing compatible 4 MB scheme; no LittleFS required for ESP32 streaming |

Open `firmware/mini_agent_ai_esp32/mini_agent_ai_esp32.ino` with `ruma_display.h` alongside it. Verify and upload. If upload stalls at Connecting, hold BOOT until flashing starts, then release; use EN to reset after upload if necessary. Keep the original benchmark sketches intact.

### 8. Register WebSocket V2 and conversation routes

Keep all legacy registrations. Register `@fastify/websocket` once before WebSocket routes when either protocol is enabled. Preserve the existing V1 and V2 services, connection maps and heartbeat management. V2 routes expose `/ws/v2/device`, `/api/v2/ws/health` and `/api/v2/audio/stream/test`.

The integrated firmware additionally requires `backend/src/routes/conversation-v2.js` (provided separately during development). Import and register it in `src/app.js` before `app.ready()` / `app.listen()`:

```javascript
import conversationV2Routes from "./routes/conversation-v2.js";
// In the existing application registration sequence:
await app.register(conversationV2Routes, {
  prefix: "/api/v2/conversation",
});
```

The route reuses `startUDPSession`, `finishUDPSession`, `generateAIResponse` and V2 `streamAudioToDevice`. It loads the finalized WAV, calls the existing Python speech endpoint, invokes Ollama and streams the answer using the V2 service. It does not enqueue the legacy HTTP download pipeline. Confirm the installed service signatures and recording path match the route implementation. The actual local backend files have not been inspected for this revision; the route registration and end-to-end behavior still require verification. Do not register the conversation plugin twice.

## Environment configuration

These are consolidated development examples from the conversation. Compare them against the actual configuration loader and preserve any additional settings in the repository. Do not commit secrets. Names in the example that are not referenced by the current source will not change runtime behavior.

### `backend/.env`

```dotenv
# HTTP server (verify HOST/PORT names against app.js)
HOST=0.0.0.0
PORT=5005
DEVICE_TOKEN=replace-with-a-long-random-token

# UDP recording
UDP_HOST=0.0.0.0
UDP_PORT=5006
UDP_FINALIZE_TIMEOUT_MS=300
UDP_FINALIZE_CHECK_INTERVAL_MS=5
UDP_FINALIZE_DEBUG=true

# Speech recognition
SPEECH_ENABLED=true
SPEECH_ENGINE_URL=http://127.0.0.1:5008
SPEECH_ENGINE_TIMEOUT_MS=180000
SPEECH_MAX_PENDING_JOBS=5

# Local AI
AI_PROVIDER=ollama
OLLAMA_BASE_URL=http://127.0.0.1:11434
OLLAMA_MODEL=qwen3:4b-instruct
OLLAMA_TIMEOUT_MS=60000
OLLAMA_KEEP_ALIVE=-1
OLLAMA_TEMPERATURE=0.2
OLLAMA_MAX_TOKENS=80
OLLAMA_CONTEXT_SIZE=2048
AI_MAX_RESPONSE_LENGTH=200
AI_MEMORY_ENABLED=true
AI_MEMORY_MAX_MESSAGES=6
AI_MEMORY_TTL_MS=1800000

# TTS
TTS_ENABLED=true
TTS_ENGINE_URL=http://127.0.0.1:5008
TTS_TIMEOUT_MS=60000
TTS_SAMPLE_RATE=16000
TTS_CHANNELS=1
TTS_BITS_PER_SAMPLE=16
TTS_MAX_AUDIO_BYTES=2000000

# WebSocket (temporary long heartbeat for blocking legacy firmware)
WS_ENABLED=true
WS_DEBUG=true
WS_HEARTBEAT_INTERVAL_MS=60000
WS_MAX_PAYLOAD_BYTES=4096
WS_MAX_BUFFERED_BYTES=65536

# Experimental audio streaming pipeline
AUDIO_STREAM_ENABLED=true
AUDIO_STREAM_DEBUG=true
AUDIO_STREAM_CHUNK_BYTES=640
AUDIO_STREAM_BUFFER_BYTES=8192
AUDIO_STREAM_PREFILL_BYTES=6400
AUDIO_STREAM_TIMEOUT_MS=120000
AUDIO_STREAM_CREDIT_TIMEOUT_MS=10000
AUDIO_STREAM_MAX_BYTES=2000000

# ESP32 WebSocket V2 (additional, independent of V1)
WS_V2_ENABLED=true
AUDIO_STREAM_V2_ENABLED=true
AUDIO_STREAM_V2_DEBUG=true
AUDIO_STREAM_V2_MIN_BUFFER_BYTES=8192
AUDIO_STREAM_V2_MAX_BUFFER_BYTES=131072
AUDIO_STREAM_V2_CHUNK_BYTES=640
AUDIO_STREAM_V2_MIN_PREFILL_BYTES=3200
AUDIO_STREAM_V2_MAX_PREFILL_BYTES=32000
AUDIO_STREAM_V2_TIMEOUT_MS=120000
AUDIO_STREAM_V2_CREDIT_TIMEOUT_MS=10000
AUDIO_STREAM_V2_MAX_BYTES=2000000
```

Generate a private device token with `openssl rand -hex 32` and use the same value in firmware and backend. `OLLAMA_KEEP_ALIVE=-1` must be converted to a number when constructing the Ollama JSON request, not passed as the string `"-1"`. A negative numeric keep-alive keeps the model resident until explicitly unloaded or the server stops.

### `speech-engine/.env`

```dotenv
HOST=127.0.0.1
PORT=5008
SAMPLE_RATE=16000

# Silero VAD
VAD_THRESHOLD=0.65
VAD_MIN_SPEECH_MS=300
VAD_MIN_TOTAL_SPEECH_MS=400
VAD_MIN_SILENCE_MS=250
VAD_SPEECH_PAD_MS=150

# MLX Whisper
WHISPER_MODEL=mlx-community/whisper-base-mlx
WHISPER_LANGUAGE=id

# Piper
TTS_ENABLED=true
TTS_MODEL_PATH=models/tts/id_ID-news_tts-medium.onnx
TTS_SAMPLE_RATE=16000
TTS_VOLUME=1.0
TTS_LENGTH_SCALE=0.9
TTS_MAX_TEXT_LENGTH=500
TTS_PRELOAD=true
TTS_WARMUP=true
TTS_DEBUG=true
TTS_CHUNK_BYTES=640

# Streaming endpoint
TTS_STREAMING_ENABLED=true
TTS_STREAMING_DEBUG=true
TTS_PHRASE_SPLIT_ENABLED=true
TTS_PHRASE_MAX_CHARACTERS=40
TTS_PHRASE_SILENCE_MS=80
```

Piper preload and warmup must be called by the existing FastAPI startup/lifespan handler. Do not add a second incompatible startup mechanism. The server bind address is explicitly set in the run command below.

### NodeMCU firmware configuration

The current sketch uses inline configuration, not a separate config.h. Edit existing definitions rather than adding duplicates. Example values (adapt types and identifiers to the sketch):

```cpp
#define WIFI_SSID "YOUR_2_4_GHZ_WIFI"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define DEVICE_ID "mini-ai-001"
#define DEVICE_TOKEN "SAME_TOKEN_AS_BACKEND"
#define SERVER_URL "http://192.168.1.26:5005"
#define WS_HOST "192.168.1.26"
#define WS_PORT 5005
#define WS_PATH "/ws/device"
#define WS_RECONNECT_INTERVAL_MS 2000
#define WS_PING_INTERVAL_MS 10000
#define WS_PING_TIMEOUT_MS 5000
#define WS_FIRMWARE_VERSION "7.6.1"
#define WS_DEBUG true
```

The UDP destination is the same host IP on port 5006; local UDP port was 5007. Update the existing `IPAddress serverIP(...)` too. The IP above is an example from the development setup; use your actual host LAN address (`ipconfig getifaddr en0` on many Macs, or Network Settings). Never set the device destination to 127.0.0.1. Reserve a DHCP address for the host if possible.

Other firmware settings to preserve/check:

| Setting | Reference value |
|---|---|
| OLED | 128 × 64, I2C 0x3C / 0x3D |
| Sample rate | 16000 Hz |
| UDP frames per packet | 256 |
| Microphone input | 24-bit I2S mode, two 16-bit candidate words per logical frame |
| Speaker | 16-bit mono PCM duplicated to stereo I2S output |
| Speaker volume | 100% software gain |
| VAD RMS window | 512 frames |
| Start / stop sensitivity | 3.0 / 2.5 times estimated noise |
| Minimum RMS thresholds | 80 / 70 |
| Calibration | Approximately 5 s in quiet conditions |
| Silence timeout | 600–800 ms depending on applied patch |
| Maximum recording | 15 s in firmware; backend also validates bounds |
| Pre-roll | 2048 frames in the later baseline |
| AI polling interval | 100–200 ms depending on applied patch |
| Playback cooldown | Approximately 400–500 ms |
| LittleFS audio path | `/response.pcm` |
| RAM full-audio threshold | 32768 bytes, subject to free heap and contiguous block checks |

The exact final sketch was not available for inspection; values that changed during development are intentionally shown as reference ranges. Do not treat them as confirmed current compile-time constants.

### ESP32 firmware configuration

Edit the existing definitions in `mini_agent_ai_esp32.ino`. The latest user log used host `192.168.1.17`; replace it with the current Mac LAN address as needed. The generated sketch originally used `192.168.1.26`.

```cpp
#define FIRMWARE_VERSION "esp32-2.0.3"
#define WIFI_SSID "YOUR_2_4_GHZ_WIFI"
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#define DEVICE_TOKEN "SAME_TOKEN_AS_BACKEND"
#define DEVICE_ID "mini-ai-esp32-v2-001"
#define WS_HOST "192.168.1.17"
#define WS_PORT 5005
#define WS_PATH "/ws/v2/device"
constexpr size_t CAPACITY = 32768, PREFILL = 6400, CHUNK = 640;
constexpr uint32_t RATE = 16000;
```

`WS_HOST` also supplies the HTTP and UDP host; do not include `http://` in it. UDP destination port is 5006; the integrated sketch uses an ephemeral local port (`udp.begin(0)`). Use unique device IDs if multiple robots connect simultaneously. The benchmark and full firmware normally share the ESP32 test ID, so run only one at a time.

| Setting | V2.0.3 source value |
|---|---|
| Microphone | I2S1 RX, 32-bit stereo input, left slot |
| Speaker | I2S0 TX, 16-bit stereo output (duplicated mono) |
| Sample rate | 16000 Hz |
| Microphone block | 256 frames (16 ms when full) |
| Pre-roll | 4096 frames / 256 ms |
| Noise calibration | 32000 frames / about 2 s |
| VAD threshold | max(180, noise × 3.0) |
| Voice trigger | 4 consecutive above-threshold reads |
| Minimum / maximum recording | 1 s / 15 s (frame-based, includes pre-roll) |
| Silence timeout | 800 ms |
| Post-conversation cooldown | 700 ms |
| Start HTTP timeout | 5000 ms; connect timeout 3000 ms |
| Finish HTTP timeout | 65000 ms; connect timeout 3000 ms |
| Audio buffer / prefill / chunk | 32768 / 6400 / 640 bytes |
| Playback task | Core 0, priority 2, 8192-byte stack |
| Microphone task | Core 1, priority 1, 12288-byte stack |
| OLED task | Core 1, priority 1, 4096-byte stack |
| OLED refresh | 100 ms delay plus rendering/I2C time (approximately 10 FPS maximum) |
| Storage | RAM ring buffer; no full response download or LittleFS |

### OLED expressions

`ruma_display.h` owns the six full-screen expressions, independent of transport logic.

| Expression | Meaning |
|---|---|
| CONNECTING | Wi-Fi / WebSocket connection and profile negotiation |
| READY | Idle, rounded eyes, smile and occasional blink |
| LISTENING | Capturing speech; amplitude-driven side indicators |
| THINKING | Finalizing recording, STT, AI, TTS preparation or audio buffering |
| SPEAKING | Playback; mouth movement based on PCM amplitude |
| ERROR (`ERROR_STATE`) | Request or stream failure; automatic recovery where possible |

There is no separate visible RECORDING or GENERATING_AUDIO expression. The latest requested THINKING design is an optional replacement of only the THINKING case: left eye 28 × 15 px (slightly squinted), right eye 28 × 28 px, horizontal eyebrows, flat 16 × 3 px mouth, small animated question mark at upper right. It was supplied as a code snippet after the V2.0.3 archive, so the archived display header still has the earlier thinking face. Include `<math.h>` when using the sinusoidal animation. Physical display validation of the latest face is pending. Speaking animation follows amplitude rather than phoneme-level lip sync; I2S buffering can introduce a small timing offset.

Serial preview commands when idle: `0` automatic, `1` connecting, `2` ready, `3` listening, `4` thinking, `5` speaking, `6` error. Preview is cancelled by active conversation/playback. The firmware version string remains V2.0.3 unless explicitly changed.

## Running the project

Run each service in its own terminal. No container is needed.

| Service | Address / port | Exposure |
|---|---|---|
| Ollama | 127.0.0.1:11434 TCP | Host only |
| Python | 127.0.0.1:5008 TCP | Host only |
| Fastify HTTP + WebSocket | 0.0.0.0:5005 TCP | Trusted LAN |
| UDP receiver | 0.0.0.0:5006 UDP | Trusted LAN |
| NodeMCU local UDP | 5007 UDP | Device |
| ESP32 local UDP | Ephemeral UDP port | Device |

**Terminal 1 — Ollama:** `ollama serve` (skip if already running), then preload as described above.

**Terminal 2 — Speech engine:**

```bash
cd speech-engine
source .venv/bin/activate
python -m uvicorn main:app --host 127.0.0.1 --port 5008
```

**Terminal 3 — Backend:**

```bash
cd backend
npm run dev
```

Start from the backend directory so relative `recordings/` paths resolve consistently. Ensure the UDP receiver starts and the HTTP listener binds to the LAN. For normal operation use `npm start` if defined.

**Terminal 4 — Health checks:**

```bash
curl -fsS http://127.0.0.1:11434/api/tags | jq
curl -fsS http://127.0.0.1:5008/health | jq
curl -fsS http://127.0.0.1:5008/api/tts/health | jq
lsof -nP -iTCP:5005 -sTCP:LISTEN
lsof -nP -iUDP:5006
```

From `backend/`, check the authenticated WebSocket health endpoint without manually copying the token into shell history:

```bash
node --input-type=module -e '
import "dotenv/config";
const r = await fetch("http://127.0.0.1:5005/api/ws/health", {
  headers: {"x-device-token": process.env.DEVICE_TOKEN}
});
console.log(r.status, await r.json());'
```

**Arduino IDE:** Open the existing NodeMCU sketch, verify, upload, and open Serial Monitor at 115200. Allow microphone calibration in a quiet room. Verify Wi-Fi, OLED, LittleFS mount, WebSocket acknowledgement and idle RMS logs. Speak a short Indonesian sentence; expect recording, transcription, thinking, audio generation, playback and return to ready.

```text
IDLE → RECORDING → THINKING → GENERATING_AUDIO → SPEAKING → IDLE
```

The actual display state names may differ from backend status strings. If the speech filter rejects the input, the robot returns to ready without playing audio.

### ESP32 startup and conversation test

1. Start the same three host services above and check TCP 5005 / UDP 5006.
2. Verify both WebSocket protocol health endpoints from `backend/` using `node scripts/check-ws-devices.js` if available.
3. Verify the conversation route without creating a session (intentionally omit the token):

```bash
curl -i -X POST http://127.0.0.1:5005/api/v2/conversation/start
```

A 401 response from the conversation authentication hook is expected; 404 means the route is not registered at that path. Check `app.printRoutes()` and restart Fastify after registration. A 401 alone does not prove the downstream AI pipeline works.

4. Upload the ESP32 sketch and open Serial Monitor at 115200. Leave the room quiet for calibration. Expected startup markers include `[OLED] Ready`, `[WS] V2 streaming ready`, `[MIC] I2S RX ready`, `[MIC] Calibrated noise` and `WS=READY`.
5. Speak a short Indonesian question, e.g. `Halo Ruma, berapa lima ditambah tujuh?`. Expected sequence: VAD trigger, HTTP start 200 with a decimal session ID, recording, finish, streaming playback and HTTP conversation 200. Inspect backend logs and recording metadata. These are acceptance criteria, not a confirmed completed conversation log.
6. Once validated, disconnect the programming cable and use a standalone power option above. The host services must stay running.

```text
CONNECTING → READY → LISTENING → THINKING → SPEAKING → READY
```

Ignored speech returns to READY without playback. Errors show ERROR and should recover; interrupted UDP sessions may remain until the server TTL expires in the current implementation.

## API and transport contracts

### Fastify endpoints

Use `x-device-token` and `x-device-id` for device requests. Some health endpoints only require the token. The following contracts reflect the implemented versions discussed; inspect route files for the definitive schemas and any additional endpoints.

| Method | Path | Purpose |
|---|---|---|
| POST | `/api/audio/udp/start` | Create UDP recording session; returns decimal session ID |
| POST | `/api/audio/udp/finish` | Finalize recording, queue speech processing |
| POST | `/api/audio/udp/abort` | Abort recording session |
| GET | `/api/audio/udp/speech/health` | Speech engine connectivity |
| GET | `/api/audio/udp/speech/queue` | Queue counters |
| GET | `/api/agent/status` | Latest device state |
| GET | `/api/agent/response` | Latest response |
| GET | `/api/agent/response/:recordingId` | Specific recording response |
| GET | `/api/agent/audio/:recordingId` | Authenticated full PCM download |
| GET | `/api/agent/tts/health` | TTS health |
| GET | `/api/ws/health` | Connected WebSocket devices |
| WS | `/ws/device` | Authenticated persistent connection |
| POST | `/api/audio/stream/test` | V1 text-to-WebSocket PCM test; waits for playback confirmation |
| WS | `/ws/v2/device` | ESP32 authenticated V2 connection |
| GET | `/api/v2/ws/health` | V2 connected devices and negotiated profiles |
| POST | `/api/v2/audio/stream/test` | V2 text-to-PCM playback benchmark |
| POST | `/api/v2/conversation/start` | ESP32 recording session; decimal uint32 ID as plain text |
| POST | `/api/v2/conversation/finish` | ESP32 finalize, STT, AI and V2 streaming; JSON result |

The finish request includes `x-session-id`, `x-total-packets`, `x-total-frames`, `x-duration-ms`, and the device headers. The response includes `recording.id` and `speechProcessing.queued`. For the legacy `/api/audio/udp/finish` route, processing is asynchronous; device status polling retrieves the matching recording ID rather than playing a stale response. The separate V2 conversation finish route currently waits for STT, AI and streaming playback confirmation before returning JSON. It uses the same metadata headers, but does not return the legacy queue contract. A timeout can occur if the whole conversation exceeds the firmware 65-second HTTP timeout. A future asynchronous conversation job contract would remove this coupling; it is not implemented here.

### UDP packet format

All multi-byte values are little-endian. Sequence starts at zero.

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | Session ID (uint32) |
| 4 | 4 | Sequence number (uint32) |
| 8 | 2 | Frame count (uint16) |
| 10 | 2 | Reserved |
| 12 | 4 × frame count | Interleaved signed int16 candidates A and B |

Maximum packet payload: 256 frames × 4 bytes = 1024 bytes, plus 12-byte header. The backend checks session ownership/source IP and metadata, reorders packets, fills missing frames with silence, analyzes both channels and normalizes the selected audio. V7.1 checks completeness immediately and waits at most 300 ms for missing sequence numbers, instead of always waiting 300 ms. A firmware send-failure count of zero does not prove zero server packet loss; check metadata.

### Python endpoints

| Method | Path | Request / response |
|---|---|---|
| GET | `/health` | Engine health |
| POST | `/api/speech/process` | Multipart `file` WAV → VAD and transcription JSON |
| GET | `/api/tts/health` | Piper health/configuration |
| POST | `/api/tts/generate` | JSON `text`, `format` (`pcm` or `wav`) → complete binary audio |
| POST | `/api/tts/stream` | JSON `text` → streaming raw PCM |

The output PCM contract is signed 16-bit little-endian, mono, 16000 Hz, 32000 bytes/s (256 kbit/s before transport overhead). Check response headers `X-Sample-Rate`, `X-Channels`, `X-Bits-Per-Sample`; streaming also provides `X-Audio-Format: pcm_s16le`. Full generation supplies duration and processing metadata. HTTP chunks are not guaranteed to preserve Python yield boundaries.

### WebSocket V1 streaming protocol (legacy server, simulator and ESP32 benchmark)

Handshake headers: `x-device-id`, `x-device-token`. Compression disabled. One active stream per device; a replacement connection must not inherit old credits.

| Direction | Message | Purpose |
|---|---|---|
| Server → device | `device.connected` | Connection acknowledgement, protocol and audio format |
| Device → server | `device.info` | Firmware and heap information |
| Device → server | `ping` | Application latency probe with timestamp |
| Server → device | `pong` | Echoed client timestamp |
| Server → device | `audio.start` | Stream ID, recording ID, format, buffer and prefill sizes |
| Device → server | `audio.credit` | Initial buffer capacity or returned consumed bytes |
| Server → device | Binary PCM | Up to 640 bytes, sample aligned |
| Server → device | `audio.end` | Total bytes, packet count, duration |
| Device → server | `playback.completed` | Stream ID and played byte count |
| Server → device | `audio.error` | Abort notification |

```mermaid
sequenceDiagram
    participant B as Fastify
    participant E as Streaming device
    B->>E: audio.start (streamId, format, bufferBytes)
    E->>B: audio.credit (streamId, bytes=8192)
    B->>E: Binary PCM up to 640 bytes each
    Note over E: Start playback at 6400 bytes prefill
    E->>B: audio.credit (consumed bytes)
    B->>E: More PCM
    B->>E: audio.end (totalBytes)
    Note over E: Drain buffer and I2S DMA
    E->>B: playback.completed (playedBytes)
```

Buffer capacity 8192 bytes = 256 ms of PCM; prefill 6400 bytes = 200 ms of PCM; 640-byte frames = 20 ms. Prefill duration is audio duration, not necessarily wall-clock waiting time. Credits must be returned only when buffer space is actually released. `ws.bufferedAmount` is server-side backpressure, not proof of free memory on the robot. For short responses below the prefill threshold, begin playback after `audio.end`. Use a single active stream, enforce stream IDs and abort on disconnect. ESP32 V1 playback has been tested on hardware; the current NodeMCU will not grant audio credits. Use V2 for the integrated ESP32 firmware.

### WebSocket V2 audio negotiation and streaming

Connect to `/ws/v2/device` with the existing device headers and `arduino` subprotocol used by the sketch. The server sends `device.connected` with numeric `protocolVersion: 2`. The device sends `device.info` with `hardware: "esp32"`, firmware version, free heap and a capabilities object:

```json
{
  "type": "device.info",
  "hardware": "esp32",
  "protocolVersion": 2,
  "firmwareVersion": "esp32-2.0.3",
  "capabilities": {
    "websocketAudio": true,
    "httpAudio": false,
    "udpRecording": true,
    "audioBufferBytes": 32768,
    "audioPrefillBytes": 6400,
    "sampleRate": 16000,
    "channels": 1,
    "bitsPerSample": 16
  }
}
```

Server replies with `device.config` (`success: true`, `protocolVersion: 2`, `audio` negotiated profile). Device checks that profile before accepting `audio.start`. Buffer sizes are per device, bounded by server configuration and validated against sample/chunk alignment. For future devices, ensure prefill is reachable with the negotiated chunk size; do not increase the legacy V1 global buffer.

```mermaid
sequenceDiagram
    participant E as ESP32
    participant B as Fastify V2
    B->>E: device.connected (protocolVersion 2)
    E->>B: device.info (capabilities)
    B->>E: device.config (negotiated profile)
    B->>E: audio.start
    E->>B: audio.credit (32768 bytes)
    B->>E: Binary PCM (up to 640 bytes)
    Note over E: Begin playback at 6400 bytes or short stream end
    E->>B: audio.credit (released bytes)
    B->>E: Remaining PCM and audio.end
    E->>B: Remaining credit and playback.completed
```

V2 preserves the V1 event names and raw binary PCM contract. At 32000 bytes/s, 32768 bytes represent 1024 ms of audio, prefill is 200 ms and each full chunk is 20 ms. Credits are returned after I2S accepts PCM, not merely on network receipt. The completion message reports played bytes, underruns, overflows, first PCM time, playback start time, peak buffer occupancy, heap metric and playback duration. The integrated sketch reports current free heap in its completion metric rather than a continuously sampled minimum; compare heap measurements carefully. DMA drain uses a silence tail and is not a direct acoustic measurement. Connection replacement, stream-ID checks and cleanup must prevent stale credits. Never send an automatic full HTTP audio fallback after partial V2 playback.

## Testing and benchmarks

### Speech and TTS tests

Run with the appropriate Python virtual environment active. Stop the robot temporarily when playing test audio on the Mac to avoid microphone feedback.

```bash
cd speech-engine
source .venv/bin/activate
python test_tts.py
python benchmark_tts.py       # standalone; avoid running duplicate Piper instances
```

With the Python server running in a separate terminal:

```bash
.venv/bin/python benchmark_stream.py
curl -fsS --no-buffer http://127.0.0.1:5008/api/tts/stream \
  -H 'Content-Type: application/json' \
  -d '{"text":"Halo, saya Ruma. Apa kabar?"}' \
  | ffplay -hide_banner -loglevel warning -f s16le \
      -sample_rate 16000 -ch_layout mono -nodisp -autoexit -i pipe:0
```

The FFplay command uses the newer raw PCM demuxer options used in the development environment. On another FFmpeg build, inspect `ffplay -h demuxer=s16le` if options differ.

### WebSocket tests

From `backend/`, with Fastify active:

```bash
node scripts/test-websocket.js
node scripts/test-audio-stream.js
```

Run these sequentially, not simultaneously, because both example clients use `mini-ai-test-001`. Keep the audio simulator running in one terminal and trigger the test in another:

```bash
node --input-type=module -e '
import "dotenv/config";
const r = await fetch("http://127.0.0.1:5005/api/audio/stream/test", {
  method: "POST",
  headers: {
    "Content-Type": "application/json",
    "x-device-id": "mini-ai-test-001",
    "x-device-token": process.env.DEVICE_TOKEN
  },
  body: JSON.stringify({text: "14 kali 9 adalah 126. 126 dikurang 4 adalah 122."})
});
console.log(r.status, await r.json());'
```

Expected acceptance criteria: identical received/played bytes, maximum buffer occupancy at or below capacity, no underruns, no overflow, and playback confirmation. The simulator writes the received PCM to `stream-output/`; it simulates I2S consumption rather than actual hardware playback. Do not target the existing NodeMCU with this endpoint until streaming reception is implemented.

### ESP32 playback and conversation tests

Run from `backend/`, with Python and Fastify active and the correct ESP32 firmware connected:

```bash
node scripts/check-ws-devices.js
node scripts/test-esp32-stream-v2.js "Halo, saya Ruma. Apa yang bisa saya bantu?"
```

The V1 benchmark uses `node scripts/test-esp32-stream.js` and the V1 device ID/path. The V2 simulator `node scripts/test-ws-v2-connection.js` can isolate capability negotiation from hardware. Do not run multiple clients with the same device ID. For a direct V2 test:

```bash
node --input-type=module -e '
import "dotenv/config";
const r = await fetch("http://127.0.0.1:5005/api/v2/audio/stream/test", {
  method: "POST",
  headers: {"Content-Type":"application/json", "x-device-id":"mini-ai-esp32-v2-001", "x-device-token":process.env.DEVICE_TOKEN},
  body: JSON.stringify({text:"Halo, saya Ruma."})
});
console.log(r.status, await r.json());'
```

Confirm protocol version 2, exact played byte count, zero underruns/overflows and maximum buffered bytes within the profile capacity. Playback test success does not test microphone or conversation routes. For a full conversation, inspect `[VAD]`, `[REC]`, UDP metadata, STT, AI and playback completion in sequence. Avoid speaking during an independent playback benchmark.

### Inspect the latest completed recording

```bash
cd backend
LATEST=""
for DIR in $(ls -td recordings/*/); do
  if [ -f "${DIR}ai-response.json" ] && [ -f "${DIR}tts.json" ]; then
    LATEST="$DIR"
    break
  fi
done
if [ -n "$LATEST" ]; then
  echo "$LATEST"
  jq '.performance' "${LATEST}metadata.json"
  jq '{text,processingTimeMs,vad}' "${LATEST}transcription.json"
  jq '{model,question,answer,processingTimeMs,usage,metrics}' "${LATEST}ai-response.json"
  jq '{processingTimeMs,audioDurationMs,audioBytes}' "${LATEST}tts.json"
  jq '.timings' "${LATEST}agent-response.json"
else
  echo 'No completed recording found'
fi
```

The inspection script above targets legacy agent artifacts. The V2 conversation route currently reads the recorded WAV and streams its answer directly; it may not persist transcription, AI, TTS or agent-response JSON files. Inspect V2 backend logs and `metadata.json` instead, and do not assume a complete response WAV exists. An ignored legacy recording may only contain transcription metadata and no AI/TTS files. Play a completed response using `afplay "${LATEST}response.wav"` if the WAV exists.

### Recorded baseline results

These are observed development results, not hardware guarantees. The four successful NodeMCU conversations in the supplied December 13 log used legacy LittleFS playback.

| Measurement | Observed result |
|---|---|
| V7.1 complete UDP session | 152/152 packets, zero missing frames, 0.01 ms waiting, 15.89 ms backend finalize before metadata write |
| V7.3 first PCM, same two-sentence test | 120.78 and 367.04 ms |
| V7.3 complete stream generation | 323.55 and 631.17 ms |
| WebSocket application RTT | 9 ms minimum, 133.75 ms average, 1207 ms maximum (20 pongs) |
| WebSocket stability | 1 connection, 0 disconnects, 0 ping timeouts in that sample |
| Idle/ready heap | About 26 KB |
| Legacy download time (four tests) | 3.005–8.276 s, mean 5.480 s |
| Silence detected → playback start | 5.720, 10.716, 12.095, 6.282 s; mean 8.703 s |
| Playback | 4/4 successful, all expected PCM bytes played |
| Microphone capture | About 16021 frames/s, no reported local UDP send failures |

The old download speed includes flash writes, so it is not a pure Wi-Fi throughput benchmark. Application RTT includes time spent in blocking firmware work. The long maximum RTT makes underrun testing essential for streaming. The observed silence-to-playback metric excludes the preceding VAD silence timeout. Python first PCM is not the same as first audible sound at the speaker.

For the new device, separately log: last speech sample, silence detection, UDP finish, STT end, LLM end, first TTS PCM, first device packet, first I2S sample, playback end, ready state, minimum heap, minimum buffer occupancy, underruns and rebuffer events. Use monotonic clocks on each machine; do not subtract unsynchronized wall clocks across devices.

### ESP32 observed streaming benchmarks

These results precede the fully integrated V2.0.3 sketch and are not end-to-end microphone-to-answer latency measurements.

| V1 hardware test | PCM bytes | Audio duration | First server packet | Total streaming time |
|---|---:|---:|---:|---:|
| Short | 54574 | 1705.44 ms | 21.12 ms | 1886.41 ms |
| Medium | 152656 | 4770.50 ms | 52.26 ms | 4978.64 ms |
| Long | 509448 | 15920.25 ms | 21.36 ms | 16095.67 ms |

V2 hardware benchmark (`mini-ai-esp32-v2-001`, 32 KiB ring buffer):

| Measurement | Observed |
|---|---:|
| PCM bytes / packets | 399888 / 625 |
| Audio duration | 12496.50 ms |
| First server PCM / packet | 20.45 / 20.79 ms |
| First device PCM / playback start | 25 / 44 ms |
| Total streaming time | 12685.95 ms |
| Total time minus audio duration | 189.45 ms |
| Played bytes | 399888 |
| Underruns / overflows | 0 / 0 |
| Peak buffer occupancy | 32000 bytes |
| Reported minimum free heap (benchmark) | 167416 bytes |

The 44 ms device playback-start metric is measured relative to `audio.start`, not user speech or audible sound. Credit waiting is largely expected pacing at the playback rate. Do not compare these timings directly with the NodeMCU silence-to-playback metric.

### Integrated firmware validation status

| Version / test | Observed outcome |
|---|---|
| V1.1.0 | Compile failure: `struct Stream` conflicted with Arduino `Stream` |
| V1.1.1 | Renamed to `RumaAudioStreamState`; face displayed, microphone not yet integrated |
| V2.0.1 | Reboot loop with `xQueueSemaphoreTake` assertion |
| V2.0.2 | Startup ordering changed; microphone and WS READY logs observed |
| V2.0.3 | VAD triggers and HTTP requests observed; conversation start returned 404 |
| Conversation route registration | Fix supplied; successful complete conversation not yet evidenced |

Latest V2.0.3 log: calibrated noise 96.4, voice trigger RMS 5519.7 against threshold 295.9, HTTP 404 from host `192.168.1.17:5005`, reported free heap approximately 126752–127272 bytes and max allocatable block 86004 bytes. The microphone is capturing data and the VAD is triggering. The confirmed blocker in that log is the missing route, not microphone sensitivity. Re-run benchmarks after integration to measure any regression.

## Troubleshooting

| Symptom | Action |
|---|---|
| `Connection refused` on 5008 | Start Uvicorn in a separate terminal; check `lsof -nP -iTCP:5008 -sTCP:LISTEN`; inspect startup errors. |
| Wrong Python version | Activate `.venv`; check `which python`, `python --version`; invoke `.venv/bin/python` explicitly. |
| FFplay `ac: Option not found` | Use `-sample_rate 16000 -ch_layout mono` on the newer build. Broken pipe from curl may be secondary to FFplay exiting. |
| `processWebSocket was not declared` | Add `void processWebSocket(bool allowReconnect = true);` before first use, and remove the default argument from the later function definition. |
| WebSocket repeatedly disconnects | Check LAN IP, port, custom headers, device token, server authentication logs and heartbeat. V7.6.1 uses a 60-second server heartbeat while legacy operations block. Never log raw tokens. |
| OLED blank | Verify 3.3 V and I2C address. NodeMCU: SDA GPIO4, SCL GPIO5; ESP32: SDA GPIO21, SCL GPIO22. Check startup log and power. |
| ESP8266 boot/upload fails | Check GPIO2/GPIO15 straps, RX/GPIO3 conflicts, power, cable and serial port. Disconnect conflicting peripherals when diagnosing. |
| LittleFS mount fails | Verify flash partition selection. Back up needed data before intentionally formatting; do not format on every boot. |
| Microphone silent | Verify INMP441 wiring, L/R selection and I2S RX mode; inspect channel-a.wav and channel-b.wav. |
| Recording ignored | Inspect `transcription.json` (`accepted`, `reason`, `vad`) and replay original WAV. This may be normal silence rejection. |
| AI/TTS JSON missing | Select a completed recording rather than the latest directory; inspect agent status and queue. |
| Ollama keep_alive error | Convert numeric environment string `-1` to JSON number `-1`. |
| Ollama slow | Inspect `ollama ps`, model residency, inference metrics and host load. Do not change the model during transport testing. |
| OpenAI 429 | Local configuration should use `AI_PROVIDER=ollama`; an OpenAI API account is billed separately from ChatGPT. |
| Audio slow before playback | Check download duration, flash write time and audio length; legacy path downloads the complete file. |
| Audio distorted | Check supply, speaker impedance, wiring, peak amplitude and clipping; do not increase digital gain blindly. |
| Robot hears itself | Keep mic disabled until speaker/DMA playback completes; avoid host speaker tests near an enabled robot. |
| Incorrect words / unnatural response | Compare recording.wav, transcription.json and ai-response.json to isolate STT vs AI vs TTS. |
| Streaming credit timeout | Confirm the target is a streaming-capable client; NodeMCU V7.6.1 is not. Check initial credit, stream ID and consumed-byte credits. |
| ESP32 `redefinition of struct Stream` | Use `RumaAudioStreamState` in all declarations, reset and snapshot operations. |
| ESP32 reboot loop / repeated speaker beeps / blank OLED | Stop the repeated resets; inspect assertion and reset reason. V2.0.1 logged `xQueueSemaphoreTake` with null queue. V2.0.2 defers microphone/UDP startup until network and profile readiness; the exact original failing call was not decoded. Check stable supply if resets persist. |
| ESP32 `WS=READY` but voice gets no answer | Check `[VAD] Trigger` then `[REC] HTTP` rather than changing sensitivity blindly. |
| ESP32 conversation start HTTP 404 | Register `conversation-v2.js` at `/api/v2/conversation`, restart server, verify unauthenticated POST returns 401 rather than 404. |
| ESP32 conversation start HTTP 401 | Match backend token and firmware token; verify device headers. |
| ESP32 conversation finish 500 | Inspect UDP metadata, recording path, speech engine status, AI service and V2 stream error logs. |
| ESP32 conversation finish timeout | Current firmware waits up to 65 s for HTTP response; server route includes playback. Check actual STT/AI/TTS/playback latency before changing limits. Avoid duplicate responses after partial playback. |
| ESP32 profile negotiation fails | Verify numeric protocol version 2, exact format and buffer/prefill/chunk sizes, `device.config`, correct WS path and unique device ID. |
| ESP32 speaker noise while idle | Check for reset loops, common ground, stable 5 V and idle I2S pins. Disconnect power before wiring changes. |
| ESP32 standalone cannot connect | Check host LAN IP, Wi-Fi reachability and running host services. USB is not required for network operation. |

## Security and storage

This is a trusted-LAN prototype. HTTP/WS and UDP are not encrypted; a shared token does not provide per-device strong identity or protect against a compromised LAN. Do not expose ports through router forwarding or public tunnels. Keep Python and Ollama bound to loopback. For production, use per-device credentials, authenticated encrypted transport, replay protection, rate limits, network segmentation and explicit retention controls. UDP source-IP checks and random session IDs are not cryptographic authentication.

Recordings may contain private conversations. The backend stores per-recording artifacts, potentially including:

```text
recordings/<uuid>/
├── recording.wav
├── channel-a.wav
├── channel-b.wav
├── metadata.json
├── transcription.json
├── transcription.txt
├── ai-response.json
├── ai-response.txt
├── response.pcm
├── response.wav
├── tts.json
└── agent-response.json
```

Files depend on processing outcome and version. V2 direct streaming does not guarantee persistence of generated response audio or the legacy AI/TTS metadata. Current diagnostic logs may contain transcription and AI answers; restrict access and redact before sharing. The system has in-memory session/state/memory TTLs; those do **not** automatically remove recording files from disk. Define a retention policy and delete unwanted recordings safely. Do not upload private audio or credentials to source control.

Suggested root `.gitignore` additions (merge, do not overwrite):

```gitignore
**/.env
!**/.env.example
**/node_modules/
**/.venv/
**/__pycache__/
**/*.pyc
backend/recordings/
backend/stream-output/
speech-engine/benchmark-output/
speech-engine/models/
**/requirements.lock.local.txt
.DS_Store
```

The existing sketch contains inline Wi-Fi credentials; `.gitignore` does not hide secrets inside tracked `.ino` files. Before publishing, replace them with placeholders or introduce a separately ignored local secrets header. Rotate previously exposed tokens. Preserve package-lock.json and a reviewed Python dependency lockfile.
