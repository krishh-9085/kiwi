#pragma once
#include <Arduino.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

void pumpUI();

extern std::atomic<uint32_t> lastProgressAt;
extern TaskHandle_t loopTaskHandle;
extern bool loopTaskWDTEnabled;

void serviceUi();
bool waitMs(uint32_t ms, bool (*cond)() = nullptr);

/**
 * Wrap-safe millisecond deadline helper using unsigned subtraction.
 */
struct Deadline {
  uint32_t startMs = 0;
  uint32_t durationMs = 0;

  Deadline() = default;
  explicit Deadline(uint32_t ms, uint32_t now = millis())
      : startMs(now), durationMs(ms) {}

  void reset(uint32_t ms, uint32_t now = millis()) {
    startMs = now;
    durationMs = ms;
  }

  bool expired(uint32_t now = millis()) const {
    return (uint32_t)(now - startMs) >= durationMs;
  }

  uint32_t elapsed(uint32_t now = millis()) const {
    return (uint32_t)(now - startMs);
  }

  uint32_t remaining(uint32_t now = millis()) const {
    uint32_t e = elapsed(now);
    return (e >= durationMs) ? 0 : (durationMs - e);
  }
};
