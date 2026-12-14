#include "core/Timing.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

void serviceUi() {
  static uint32_t lastServiceAt = 0;
  static uint32_t lastWdtAt = 0;
  uint32_t now = millis();
  lastProgressAt = now;

  // pumpUI() drives WebServer/touch/tone state on loopTask only; calling it
  // from background FreeRTOS tasks is neither needed nor thread-safe.
  if (loopTaskHandle == nullptr || xTaskGetCurrentTaskHandle() != loopTaskHandle)
    return;

  if (loopTaskWDTEnabled && (now - lastWdtAt >= 200)) {
    lastWdtAt = now;
    feedLoopWDT();
  }
  if (now - lastServiceAt >= 4) {
    lastServiceAt = now;
    pumpUI();
  }
}

bool waitMs(uint32_t ms, bool (*cond)()) {
  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < ms) {
    serviceUi();
    if (cond != nullptr && cond()) {
      return true;
    }
    vTaskDelay(pdMS_TO_TICKS(ms <= 5 ? 1 : 5));
  }
  return false;
}
