#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

enum class RumaFace : uint8_t { CONNECTING,
                                READY,
                                LISTENING,
                                THINKING,
                                SPEAKING,
                                ERROR_STATE };

class RumaDisplay {
  Adafruit_SSD1306 oled{ 128, 64, &Wire, -1, 100000, 100000 };
  std::atomic<RumaFace> face{ RumaFace::CONNECTING };
  std::atomic<uint32_t> level{ 0 };
  TaskHandle_t task = nullptr;
  uint32_t frame = 0, smooth = 0;
  RumaFace previous = RumaFace::CONNECTING;
  static constexpr uint16_t W = SSD1306_WHITE, B = SSD1306_BLACK;
  void line(int x, int y, int x2, int y2, int thickness = 2) {
    for (int i = 0; i < thickness; i++) oled.drawLine(x, y + i, x2, y2 + i, W);
  }
  void eyes(int h, int shift = 0) {
    for (int x : { 25, 76 }) oled.fillRoundRect(x + shift, 26 - h / 2, 27, h, min(9, h / 2), W);
  }
  void smile() {
    line(49, 47, 56, 53);
    line(56, 53, 64, 55);
    line(64, 55, 72, 53);
    line(72, 53, 79, 47);
  }
  void render() {
    auto s = face.load(std::memory_order_relaxed);
    if (s != previous) {
      frame = 0;
      smooth = 0;
      previous = s;
    }
    smooth = (smooth + 3 * level.load(std::memory_order_relaxed)) / 4;
    oled.clearDisplay();
    switch (s) {
      case RumaFace::CONNECTING:
        {
          for (int x : { 38, 90 }) {
            for (int i = 0; i < 12; i++)
              if ((i + 12 - frame % 12) % 12 < 9) {
                float a = i * PI / 6;
                oled.fillCircle(x + 12 * cosf(a), 25 + 12 * sinf(a), 1, W);
              }
          }
          for (int i = 0; i < 3; i++) oled.fillCircle(52 + 12 * i, 50, (frame / 2) % 3 == i ? 3 : 1, W);
          break;
        }
      case RumaFace::READY:
        eyes(frame % 45 >= 43 ? 3 : 30, (frame / 15) % 3 == 1 ? 2 : 0);
        smile();
        break;
      case RumaFace::LISTENING:
        {
          eyes(34);
          oled.drawCircle(64, 52, 4, W);
          int n = 1 + min(3, (int)(smooth / 1800));
          for (int i = 0; i < n; i++) {
            int x = 17 - i * 4;
            line(x, 19 - i * 2, x, 33 + i * 2, 1);
            line(128 - x, 19 - i * 2, 128 - x, 33 + i * 2, 1);
          }
          break;
        }
      case RumaFace::THINKING:
        {

          // Smooth horizontal eye movement
          int offset = roundf(sinf(frame * 0.15f) * 2);

          // Left eye - slightly squinted
          oled.fillRoundRect(
            23 + offset, 26,
            28, 15, 6, W);

          // Right eye - fully open
          oled.fillRoundRect(
            73 + offset, 17,
            28, 28, 8, W);

          // Left eyebrow
          oled.fillRoundRect(
            25 + offset, 17,
            24, 2, 1, W);

          // Right eyebrow
          oled.fillRoundRect(
            75 + offset, 9,
            24, 2, 1, W);

          // Normal mouth
          oled.fillRoundRect(
            56, 52,
            16, 3, 1, W);

          // Small animated question mark
          int qx = 110;
          int qy = 7 + roundf(sinf(frame * 0.25f) * 2);

          line(qx, qy + 3, qx, qy + 1);
          line(qx, qy + 1, qx + 2, qy);
          line(qx + 2, qy, qx + 6, qy);
          line(qx + 6, qy, qx + 8, qy + 2);
          line(qx + 8, qy + 2, qx + 8, qy + 5);
          line(qx + 8, qy + 5, qx + 4, qy + 8);
          line(qx + 4, qy + 8, qx + 4, qy + 10);

          // Question mark dot
          oled.fillCircle(
            qx + 4, qy + 14, 1, W);

          break;
        }
      case RumaFace::SPEAKING:
        {
          eyes(frame % 48 >= 46 ? 3 : 28);
          int h = 3 + min(15, (int)(smooth * 15 / 6500));
          oled.fillRoundRect(47, 51 - h / 2, 34, h, min(7, h / 2), W);
          if (h > 9) oled.fillRoundRect(53, 49 - h / 4, 22, 3, 1, B);
          break;
        }
      case RumaFace::ERROR_STATE:
        for (int x : { 38, 90 }) {
          line(x - 11, 15, x + 11, 39, 3);
          line(x + 11, 15, x - 11, 39, 3);
        }
        line(51, 55, 57, 48);
        line(57, 48, 71, 48);
        line(71, 48, 77, 55);
        break;
    }
    oled.display();
    ++frame;
  }
  static void run(void* p) {
    auto* self = static_cast<RumaDisplay*>(p);
    for (;;) {
      self->render();
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
public:
  bool begin() {
    if (task) return true;
    if (!Wire.begin(21, 22, 100000)) return false;
    Wire.setTimeOut(20);
    uint8_t address = 0;
    for (int attempt = 0; attempt < 3 && !address; attempt++) {
      for (uint8_t a : { 0x3C, 0x3D }) {
        Wire.beginTransmission(a);
        if (Wire.endTransmission() == 0) {
          address = a;
          break;
        }
      }
      if (!address) delay(50);
    }
    if (address) Serial.printf("[OLED] I2C address 0x%02X\n", address);
    if (!address || !oled.begin(SSD1306_SWITCHCAPVCC, address, false, false)) return false;
    oled.clearDisplay();
    oled.display();
    if (xTaskCreatePinnedToCore(run, "RumaOLED", 4096, this, 1, &task, 1) != pdPASS) {
      task = nullptr;
      return false;
    }
    return true;
  }
  void set(RumaFace s) {
    face.store(s, std::memory_order_relaxed);
  }
  void amplitude(uint32_t a) {
    level.store(a, std::memory_order_relaxed);
  }
};
