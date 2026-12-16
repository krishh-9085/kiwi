#include "hardware/wakeword/WakeWordEngine.h"
#include "hardware/wakeword/WakeWordPreRollInternal.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/FaceEngine.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/wakeword/models/alexa_model_z.h"
#include "hardware/wakeword/models/hey_kiwi_model_z.h"
#include "hardware/wakeword/models/kiwi_model_z.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"

extern "C" {
#include <miniz.h>
}

#include <Preferences.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>
#include <new>

#include <frontend.h>
#include <frontend_util.h>

#include <tensorflow/lite/core/c/common.h>
#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/schema/schema_generated.h>


// ============================================================
// PRE-WAKE AUDIO RING-BUFFER IN PSRAM
// ============================================================
static const size_t PRE_WAKE_RING_SAMPLES = 48000; // 3.0s @ 16kHz (96KB)
static int16_t *s_preWakeRingBuf = nullptr;
static size_t s_preWakeCap = 0;
static size_t s_preWakeHead = 0;
static size_t s_preWakeTotalCount = 0;
static std::atomic<SemaphoreHandle_t> s_preWakeMutex{nullptr};
static portMUX_TYPE s_preWakeInitMux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> s_preWakeBridgeActive{false};
std::atomic<bool> s_bridgeInRead{false};
std::atomic<bool> s_sttMicYield{false};
std::atomic<bool> s_wwInRxRead{false};
std::atomic<uint32_t> s_bridgeStartAt{0};
static std::atomic<bool> s_wakeWordDetectedTrigger{false};

bool ensurePreWakeMutex() {
  if (s_preWakeMutex.load(std::memory_order_acquire))
    return true;
  SemaphoreHandle_t created = xSemaphoreCreateMutex();
  portENTER_CRITICAL(&s_preWakeInitMux);
  if (!s_preWakeMutex.load(std::memory_order_relaxed)) {
    s_preWakeMutex.store(created, std::memory_order_release);
    created = nullptr;
  }
  portEXIT_CRITICAL(&s_preWakeInitMux);
  if (created)
    vSemaphoreDelete(created);
  return s_preWakeMutex.load(std::memory_order_acquire) != nullptr;
}

bool preWakeLock(uint32_t waitMs) {
  if (!ensurePreWakeMutex())
    return false;
  return xSemaphoreTake(s_preWakeMutex.load(std::memory_order_acquire),
                        pdMS_TO_TICKS(waitMs)) == pdTRUE;
}

void preWakeUnlock() {
  SemaphoreHandle_t m = s_preWakeMutex.load(std::memory_order_acquire);
  if (m)
    xSemaphoreGive(m);
}

void preWakePushLocked(const int16_t *samples, size_t count) {
  if (!s_preWakeRingBuf || s_preWakeCap == 0 || !samples || count == 0)
    return;
  size_t cap = s_preWakeCap;
  if (count >= cap) {
    samples += (count - cap);
    memcpy(s_preWakeRingBuf, samples, cap * sizeof(int16_t));
    s_preWakeHead = 0;
    s_preWakeTotalCount = cap;
    return;
  }
  size_t first = cap - s_preWakeHead;
  if (first > count)
    first = count;
  memcpy(&s_preWakeRingBuf[s_preWakeHead], samples, first * sizeof(int16_t));
  size_t second = count - first;
  if (second > 0) {
    memcpy(&s_preWakeRingBuf[0], samples + first, second * sizeof(int16_t));
  }
  s_preWakeHead = (s_preWakeHead + count) % cap;
  s_preWakeTotalCount += count;
  if (s_preWakeTotalCount > cap) {
    s_preWakeTotalCount = cap;
  }
}

bool preWakeBufferInit() {
  if (!ensurePreWakeMutex())
    return false;
  if (s_preWakeRingBuf && s_preWakeCap > 0)
    return true;
  if (psramFound()) {
    s_preWakeRingBuf =
        (int16_t *)heap_caps_malloc(PRE_WAKE_RING_SAMPLES * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_preWakeRingBuf) {
      s_preWakeCap = PRE_WAKE_RING_SAMPLES;
      memset(s_preWakeRingBuf, 0, s_preWakeCap * sizeof(int16_t));
      Serial.printf(
          "[PRE-WAKE] 3.0s (96KB) Audio Ring-Buffer allocated in PSRAM!\n");
      return true;
    }
  }
  // Fallback to internal heap if no PSRAM (0.5s = 8000 samples = 16KB)
  s_preWakeRingBuf = (int16_t *)malloc(8000 * sizeof(int16_t));
  if (s_preWakeRingBuf) {
    s_preWakeCap = 8000;
    memset(s_preWakeRingBuf, 0, s_preWakeCap * sizeof(int16_t));
    Serial.printf("[PRE-WAKE] 0.5s (16KB) fallback buffer allocated in SRAM\n");
    return true;
  }
  s_preWakeCap = 0;
  return false;
}

void preWakePush(const int16_t *samples, size_t count) {
  if (!s_preWakeRingBuf || s_preWakeCap == 0 || !samples || count == 0)
    return;
  if (!preWakeLock(100))
    return;
  preWakePushLocked(samples, count);
  preWakeUnlock();
}

bool preWakeIsBridgeActive() { return s_preWakeBridgeActive.load(); }

void preWakeStopBridge() {
  if (preWakeLock(50)) {
    s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
    preWakeUnlock();
  } else {
    s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
  }
}

bool preWakeWaitBridgeStop(uint32_t maxWaitMs) {
  preWakeStopBridge();
  uint32_t t0 = millis();
  while (s_bridgeInRead.load(std::memory_order_seq_cst) &&
         (millis() - t0 < maxWaitMs)) {
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  return !s_bridgeInRead.load(std::memory_order_seq_cst);
}

bool preWakeHasData() {
  if (!preWakeLock(50))
    return false;
  bool has = s_wakeWordDetectedTrigger.load() && (s_preWakeTotalCount > 0);
  preWakeUnlock();
  return has;
}

void preWakeReset() {
  if (!preWakeLock(100)) {
    s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
    s_wakeWordDetectedTrigger.store(false, std::memory_order_seq_cst);
    return;
  }
  s_preWakeHead = 0;
  s_preWakeTotalCount = 0;
  s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
  s_wakeWordDetectedTrigger.store(false, std::memory_order_seq_cst);
  preWakeUnlock();
}

size_t preWakeDrain(int16_t *dest, size_t maxSamples) {
  if (!s_preWakeRingBuf || s_preWakeCap == 0 || !dest || maxSamples == 0)
    return 0;
  if (!preWakeLock(150))
    return 0;
  size_t cap = s_preWakeCap;
  size_t count = s_preWakeTotalCount;
  if (count > maxSamples)
    count = maxSamples;
  if (count > 0) {
    size_t start = (s_preWakeHead + cap - count) % cap;
    size_t first = cap - start;
    if (first > count)
      first = count;
    memcpy(dest, &s_preWakeRingBuf[start], first * sizeof(int16_t));
    size_t second = count - first;
    if (second > 0) {
      memcpy(dest + first, &s_preWakeRingBuf[0], second * sizeof(int16_t));
    }
  }
  s_preWakeHead = 0;
  s_preWakeTotalCount = 0;
  s_wakeWordDetectedTrigger.store(false, std::memory_order_seq_cst);
  s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
  preWakeUnlock();
  return count;
}

void preWakeArmBridgeOnWake() {
  if (preWakeLock(50)) {
    s_preWakeHead = 0;
    s_preWakeTotalCount = 0;
    s_wakeWordDetectedTrigger.store(true, std::memory_order_seq_cst);
    s_preWakeBridgeActive.store(true, std::memory_order_seq_cst);
    s_bridgeStartAt.store(millis());
    preWakeUnlock();
  }
}

void preWakeCleanup() {
  if (s_preWakeRingBuf) {
    free(s_preWakeRingBuf);
    s_preWakeRingBuf = nullptr;
    s_preWakeCap = 0;
  }
  SemaphoreHandle_t pwm = s_preWakeMutex.exchange(nullptr);
  if (pwm) {
    vSemaphoreDelete(pwm);
  }
}

