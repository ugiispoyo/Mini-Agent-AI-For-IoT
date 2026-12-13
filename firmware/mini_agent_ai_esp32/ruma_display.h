#pragma once

// ============================================================
// 1. LIBRARIES AND PLATFORM DEPENDENCIES
// ============================================================

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>


// ============================================================
// 2. RUMA FACIAL EXPRESSION STATES
// ============================================================

// Defines all available facial expressions.
//
// CONNECTING  : Connecting to WiFi or WebSocket server.
// READY       : Waiting for user interaction.
// LISTENING   : Recording microphone input.
// THINKING    : Processing speech or generating AI response.
// SPEAKING    : Playing generated AI audio.
// ERROR_STATE : Displaying an error condition.

enum class RumaFace : uint8_t {
  CONNECTING,
  READY,
  LISTENING,
  THINKING,
  SPEAKING,
  ERROR_STATE
};


// ============================================================
// 3. RUMA DISPLAY CLASS
// ============================================================

// Manages OLED initialization, facial expressions, animations,
// audio-reactive visualization and background rendering.
//
// OLED rendering runs in a dedicated FreeRTOS task to minimize
// interference with microphone recording and audio playback.

class RumaDisplay {

  // ==========================================================
  // 3.1. OLED CONFIGURATION
  // ==========================================================

  // SSD1306 display configuration:
  // - Resolution: 128 x 64 pixels
  // - Communication: I2C
  // - Reset pin: Not connected (-1)
  // - I2C clock: 100 kHz

  Adafruit_SSD1306 oled{ 128, 64, &Wire, -1, 100000, 100000 };


  // ==========================================================
  // 3.2. SHARED DISPLAY STATE
  // ==========================================================

  // Atomic variables allow other FreeRTOS tasks to update
  // the facial expression and audio amplitude safely.

  // Current requested facial expression.
  std::atomic<RumaFace> face{ RumaFace::CONNECTING };

  // Current audio amplitude received from microphone or speaker.
  std::atomic<uint32_t> level{ 0 };

  // Handle of the dedicated OLED rendering task.
  TaskHandle_t task = nullptr;

  // Animation frame counter and weighted audio amplitude value.
  uint32_t frame = 0, smooth = 0;

  // Previously rendered expression, used to detect state changes.
  RumaFace previous = RumaFace::CONNECTING;

  // Monochrome display color definitions.
  static constexpr uint16_t W = SSD1306_WHITE, B = SSD1306_BLACK;


  // ==========================================================
  // 4. DRAWING HELPER FUNCTIONS
  // ==========================================================

  // Function: line
  // Purpose:
  // Draw a white line with configurable thickness.
  //
  // Parameters:
  // - x, y   : Starting coordinates.
  // - x2, y2 : Ending coordinates.
  // - thickness : Number of vertically offset lines.
  //
  // Used for eyebrows, mouth shapes, sound indicators,
  // question marks and error expressions.

  void line(int x, int y, int x2, int y2, int thickness = 2) {
    for (int i = 0; i < thickness; i++)
      oled.drawLine(x, y + i, x2, y2 + i, W);
  }


  // Function: eyes
  // Purpose:
  // Draw two rounded rectangular eyes with adjustable height
  // and horizontal position.
  //
  // Parameters:
  // - h     : Eye height in pixels.
  // - shift : Horizontal offset in pixels.
  //
  // Smaller heights simulate blinking or closed eyes.
  // Horizontal offsets simulate looking left or right.

  void eyes(int h, int shift = 0) {
    for (int x : { 25, 76 })
      oled.fillRoundRect(
        x + shift,
        26 - h / 2,
        27,
        h,
        min(9, h / 2),
        W
      );
  }


  // Function: smile
  // Purpose:
  // Draw the default friendly smiling mouth.
  //
  // The smile consists of four connected line segments
  // positioned below the eyes.

  void smile() {
    line(49, 47, 56, 53);
    line(56, 53, 64, 55);
    line(64, 55, 72, 53);
    line(72, 53, 79, 47);
  }


  // ==========================================================
  // 5. FACIAL EXPRESSION RENDERING
  // ==========================================================

  // Function: render
  // Purpose:
  // Render one animation frame based on the current
  // facial expression and audio amplitude.
  //
  // Responsibilities:
  // 1. Read the requested facial expression.
  // 2. Reset animation state when the expression changes.
  // 3. Update the weighted audio amplitude.
  // 4. Clear the OLED framebuffer.
  // 5. Draw the active facial expression.
  // 6. Transfer the framebuffer to the OLED.
  // 7. Increment the animation frame counter.
  //
  // This function is executed by the dedicated OLED task.

  void render() {

    // Read the requested expression from shared atomic state.
    auto s = face.load(std::memory_order_relaxed);

    // Reset animation progress when switching expressions.
    if (s != previous) {
      frame = 0;
      smooth = 0;
      previous = s;
    }

    // Calculate a weighted audio amplitude using the previous
    // value and the latest microphone or speaker amplitude.
    smooth = (smooth + 3 * level.load(std::memory_order_relaxed)) / 4;

    // Clear the framebuffer before drawing the next frame.
    oled.clearDisplay();

    // Render the currently selected facial expression.
    switch (s) {

      // ======================================================
      // 5.1. CONNECTING EXPRESSION
      // ======================================================

      // Displays two rotating circular loading indicators
      // and three animated loading dots.
      //
      // Used while establishing WiFi or WebSocket connectivity.

      case RumaFace::CONNECTING:
        {

          // Draw two rotating circular eye indicators.
          for (int x : { 38, 90 }) {

            // Each indicator has 12 possible dot positions.
            for (int i = 0; i < 12; i++)

              // Display nine dots and rotate the remaining gap.
              if ((i + 12 - frame % 12) % 12 < 9) {

                // Calculate the angular position of each dot.
                float a = i * PI / 6;

                // Convert the angle into circular coordinates.
                oled.fillCircle(
                  x + 12 * cosf(a),
                  25 + 12 * sinf(a),
                  1,
                  W
                );
              }
          }

          // Animate three loading dots by changing their radius.
          for (int i = 0; i < 3; i++)
            oled.fillCircle(
              52 + 12 * i,
              50,
              (frame / 2) % 3 == i ? 3 : 1,
              W
            );

          break;
        }


      // ======================================================
      // 5.2. READY EXPRESSION
      // ======================================================

      // Displays a friendly idle expression with:
      // - Rounded rectangular eyes.
      // - Periodic blinking.
      // - Small horizontal eye movement.
      // - A smiling mouth.
      //
      // Used when Ruma is waiting for user speech.

      case RumaFace::READY:

        // Animate blinking and horizontal eye movement.
        eyes(
          frame % 45 >= 43 ? 3 : 30,
          (frame / 15) % 3 == 1 ? 2 : 0
        );

        // Draw the default friendly smile.
        smile();

        break;


      // ======================================================
      // 5.3. LISTENING EXPRESSION
      // ======================================================

      // Displays an attentive facial expression while
      // microphone audio is being recorded.
      //
      // Sound indicators expand according to audio amplitude.

      case RumaFace::LISTENING:
        {

          // Draw enlarged eyes to indicate attention.
          eyes(34);

          // Draw a small circular mouth.
          oled.drawCircle(64, 52, 4, W);

          // Determine the number of sound indicators.
          // Higher audio amplitude produces more indicators.
          int n = 1 + min(3, (int)(smooth / 1800));

          // Draw symmetrical sound indicators beside the eyes.
          for (int i = 0; i < n; i++) {

            // Calculate the horizontal position of each indicator.
            int x = 17 - i * 4;

            // Draw the left sound indicator.
            line(
              x,
              19 - i * 2,
              x,
              33 + i * 2,
              1
            );

            // Draw the mirrored right sound indicator.
            line(
              128 - x,
              19 - i * 2,
              128 - x,
              33 + i * 2,
              1
            );
          }

          break;
        }


      // ======================================================
      // 5.4. THINKING EXPRESSION
      // ======================================================

      // Displays a curious or thoughtful facial expression.
      //
      // Visual characteristics:
      // - Left eye is slightly squinted.
      // - Right eye remains fully open.
      // - Both eyes move horizontally.
      // - Eyebrows remain horizontal.
      // - Mouth remains neutral.
      // - A small question mark floats beside the right eye.
      //
      // Used during speech recognition, AI inference,
      // TTS preparation and initial audio buffering.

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

          // Draw the upper curve and stem of the question mark
          // using connected line segments.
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


      // ======================================================
      // 5.5. SPEAKING EXPRESSION
      // ======================================================

      // Displays an audio-reactive speaking animation.
      //
      // Mouth height changes according to speaker amplitude,
      // producing a simple lip-sync effect.
      //
      // Eyes continue blinking periodically during playback.

      case RumaFace::SPEAKING:
        {

          // Draw the eyes with periodic blinking.
          eyes(frame % 48 >= 46 ? 3 : 28);

          // Calculate mouth height from the weighted amplitude.
          // Mouth height ranges from 3 to 18 pixels.
          int h = 3 + min(15, (int)(smooth * 15 / 6500));

          // Draw the mouth using the calculated height.
          oled.fillRoundRect(
            47,
            51 - h / 2,
            34,
            h,
            min(7, h / 2),
            W
          );

          // Add an inner mouth detail when sufficiently open.
          if (h > 9)
            oled.fillRoundRect(
              53,
              49 - h / 4,
              22,
              3,
              1,
              B
            );

          break;
        }


      // ======================================================
      // 5.6. ERROR EXPRESSION
      // ======================================================

      // Displays an error condition using:
      // - Two X-shaped eyes.
      // - A sad mouth.
      //
      // Used when connectivity, recording or playback fails.

      case RumaFace::ERROR_STATE:

        // Draw two X-shaped eyes.
        for (int x : { 38, 90 }) {

          // First diagonal stroke.
          line(x - 11, 15, x + 11, 39, 3);

          // Second diagonal stroke.
          line(x + 11, 15, x - 11, 39, 3);
        }

        // Draw a sad mouth using three line segments.
        line(51, 55, 57, 48);
        line(57, 48, 71, 48);
        line(71, 48, 77, 55);

        break;
    }


    // ========================================================
    // 5.7. FRAMEBUFFER UPDATE
    // ========================================================

    // Transfer the completed framebuffer to the physical OLED.
    oled.display();

    // Advance the animation frame counter.
    ++frame;
  }


  // ==========================================================
  // 6. DEDICATED FREERTOS DISPLAY TASK
  // ==========================================================

  // Function: run
  // Purpose:
  // Execute the OLED rendering loop in a dedicated FreeRTOS task.
  //
  // Parameters:
  // - p : Pointer to the current RumaDisplay instance.
  //
  // The task continuously renders expressions and waits
  // 100 milliseconds between frames.
  //
  // The nominal maximum refresh rate is approximately 10 FPS,
  // excluding framebuffer rendering and I2C transfer time.

  static void run(void* p) {

    // Recover the RumaDisplay instance from the task argument.
    auto* self = static_cast<RumaDisplay*>(p);

    // Continuously render facial expressions.
    for (;;) {

      // Render the current animation frame.
      self->render();

      // Yield CPU time to other FreeRTOS tasks.
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }


public:

  // ==========================================================
  // 7. OLED INITIALIZATION
  // ==========================================================

  // Function: begin
  // Purpose:
  // Initialize the I2C bus, detect the OLED address,
  // initialize the SSD1306 driver and start the rendering task.
  //
  // Hardware configuration:
  // - SDA : GPIO21
  // - SCL : GPIO22
  // - I2C frequency : 100 kHz
  // - Supported addresses : 0x3C and 0x3D
  //
  // Returns:
  // - true  : Display initialized or already running.
  // - false : I2C, OLED initialization or task creation failed.

  bool begin() {

    // Avoid creating a duplicate OLED rendering task.
    if (task) return true;

    // Initialize the I2C bus using ESP32 GPIO21 and GPIO22.
    if (!Wire.begin(21, 22, 100000)) return false;

    // Configure the I2C operation timeout in milliseconds.
    Wire.setTimeOut(20);

    // Store the detected OLED I2C address.
    uint8_t address = 0;


    // ========================================================
    // 7.1. OLED ADDRESS DETECTION
    // ========================================================

    // Retry OLED detection up to three times.
    for (int attempt = 0; attempt < 3 && !address; attempt++) {

      // Scan the two common SSD1306 I2C addresses.
      for (uint8_t a : { 0x3C, 0x3D }) {

        // Start an I2C transmission to the candidate address.
        Wire.beginTransmission(a);

        // A successful transmission indicates a responding device.
        if (Wire.endTransmission() == 0) {

          // Save the detected address.
          address = a;

          break;
        }
      }

      // Allow a short delay before retrying detection.
      if (!address) delay(50);
    }

    // Report the detected OLED address to the Serial Monitor.
    if (address)
      Serial.printf("[OLED] I2C address 0x%02X\n", address);


    // ========================================================
    // 7.2. SSD1306 DRIVER INITIALIZATION
    // ========================================================

    // Initialize the OLED using its internal charge pump.
    //
    // The final two false arguments disable hardware reset
    // and prevent the driver from reinitializing the I2C bus.

    if (!address ||
        !oled.begin(SSD1306_SWITCHCAPVCC, address, false, false))
      return false;

    // Clear the initial OLED framebuffer.
    oled.clearDisplay();

    // Apply the cleared framebuffer to the physical display.
    oled.display();


    // ========================================================
    // 7.3. CREATE OLED RENDERING TASK
    // ========================================================

    // Start the dedicated FreeRTOS rendering task.
    //
    // Task configuration:
    // - Function   : run
    // - Name       : RumaOLED
    // - Stack size : 4096 bytes
    // - Argument   : Current RumaDisplay instance
    // - Priority   : 1
    // - Core       : 1

    if (xTaskCreatePinnedToCore(
          run,
          "RumaOLED",
          4096,
          this,
          1,
          &task,
          1
        ) != pdPASS) {

      // Reset the task handle when task creation fails.
      task = nullptr;

      return false;
    }

    // OLED initialization completed successfully.
    return true;
  }


  // ==========================================================
  // 8. FACIAL EXPRESSION CONTROL
  // ==========================================================

  // Function: set
  // Purpose:
  // Update the requested facial expression.
  //
  // Parameters:
  // - s : Desired RumaFace state.
  //
  // Atomic storage allows the expression to be updated
  // from other FreeRTOS tasks without directly accessing
  // the OLED framebuffer.
  //
  // The new expression is rendered during the next frame.

  void set(RumaFace s) {
    face.store(s, std::memory_order_relaxed);
  }


  // ==========================================================
  // 9. AUDIO AMPLITUDE CONTROL
  // ==========================================================

  // Function: amplitude
  // Purpose:
  // Update the audio amplitude used by reactive animations.
  //
  // Parameters:
  // - a : Current microphone or speaker amplitude.
  //
  // Used by:
  // - LISTENING : Controls the number of sound indicators.
  // - SPEAKING  : Controls the mouth opening height.
  //
  // Passing zero resets the input amplitude value.
  // The weighted animation value is updated by render().

  void amplitude(uint32_t a) {
    level.store(a, std::memory_order_relaxed);
  }
};