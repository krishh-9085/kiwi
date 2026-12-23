#include "core/Timing.h"
#include "power/PowerManager.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

void serviceUi() {
  static uint32_t lastServiceAt = 0;
  static uint32_t lastWdtAt = 0;

  // pumpUI() drives WebServer/touch/tone state on loopTask only; calling it
  // from background FreeRTOS tasks is neither needed nor thread-safe, and
  // must not refresh loopTask's progress timestamp.
  if (loopTaskHandle == nullptr || xTaskGetCurrentTaskHandle() != loopTaskHandle)
    return;

  // Hissa 4: apply pending 240MHz CPU request inside turns instead of waiting for loop end
  powerApplyPendingCpuFreq();

  uint32_t now = millis();
  lastProgressAt = now;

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
  Deadline dl(ms);
  while (!dl.expired()) {
    serviceUi();
    if (cond != nullptr && cond()) {
      return true;
    }
    uint32_t rem = dl.remaining();
    if (rem == 0)
      break;
    vTaskDelay(pdMS_TO_TICKS(rem <= 5 ? 1 : 5));
  }
  return false;
}
