#include "face/FaceEngine.h"
#include "commands/ReminderService.h"
#include "config/AppConfig.h"
#include "face/BootWakeAnim.h"
#include "face/FaceDisplay.h"
#include "face/FaceIdle.h"
#include "face/SleepyWakeAnim.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include "hardware/TouchController.h"
#include "web/WebPortal.h"

static inline uint32_t activeFaceStepMs() {
  return (getDisplayI2cClockHz() >= 800000UL) ? FACE_FRAME_MS_ACTIVE : 33UL;
}

void updateFaceFrameRate() {
  uint32_t now = millis();
  bool active = false;

  // Touch activity in the last 5 s
  if ((uint32_t)(now - lastUserInteractionAt) < 5000) {
    active = true;
  }
  // Speaking or tones
  else if (kiwiIsOutputting() || isTonePlaying()) {
    active = true;
  }
  // Tickle active
  else if ((uint32_t)(now - lastTickleTriggeredAt) < TICKLE_COOLDOWN_MS) {
    active = true;
  }
  // Boot wake animation active
  else if (!bootCompleted || !bootWakeDone()) {
    active = true;
  }
  // Emotion changed in the last 2 s
  else if ((uint32_t)(now - lastEmotionChangeAt) < 2000) {
    active = true;
  }
  // Sound-reactive enabled and above noise gate
  else if (soundReactiveEnabled && soundLevelGet() > SOUND_REACT_ACTIVE_LEVEL) {
    active = true;
  }
  // Sleepy or wake animation active
  else if (sleepyWakeIsActive() || sleepyFallAsleepIsActive()) {
    active = true;
  }

  const uint32_t activeMs = activeFaceStepMs();
  const uint32_t idleMs = activeMs * 2UL;

  // Run lip-sync & expressions smoothly at full rate during active speech/output
  if (currentEmotion == EMOTION_SPEAKING ||
      (kiwiIsOutputting() && !isTonePlaying()) || active) {
    gFaceFrameMs = activeMs;
  } else {
    gFaceFrameMs = idleMs;
  }

#if BOOT_TIMING_LOG
  static uint32_t lastFpsLogAt = 0;
  static uint32_t frameCount = 0;
  frameCount++;
  if ((uint32_t)(now - lastFpsLogAt) >= 5000) {
    Serial.printf("[FACE] Frame rate: %lu ms target, %lu frames in 5s\n",
                  (unsigned long)gFaceFrameMs.load(), (unsigned long)frameCount);
    frameCount = 0;
    lastFpsLogAt = now;
  }
#endif
}

#include "hardware/RgbLed.h"
#include "power/PowerManager.h"

void tickFace() {
  if (!oledOK || otaInProgress)
    return;
  if (!displayLock(0))
    return;

  flushPendingDisplayControlsLocked();
  if (!displayPowerState.load()) {
    displayUnlock();
    return;
  }

  updateFaceFrameRate();
  if (!bootWakeDone() && bootWakeTick()) {
    displayUnlock();
    return;
  }
  uint32_t now = millis();
  if (bootInfoUntil) {
    if ((int32_t)(now - bootInfoUntil) < 0) {
      displayUnlock();
      return;
    }
    bootInfoUntil = 0;
    markDisplayDirty();
  }
  if (statusOverlayUntil) {
    if ((int32_t)(now - statusOverlayUntil) < 0) {
      displayUnlock();
      return;
    }
    statusOverlayUntil = 0;
    markDisplayDirty();
  }
  static uint8_t s_prevScreenMode = 0; // 0=Face, 1=Clock, 2=Weather, 3=Reminder
  uint8_t curScreenMode =
      showReminderScreen ? 3 : (showClockScreen ? 1 : (showWeatherScreen ? 2 : 0));
  if (!bannerActive && !sleepyWakeIsActive() && !sleepyFallAsleepIsActive() &&
      curScreenMode != s_prevScreenMode) {
    s_prevScreenMode = curScreenMode;
    if (!reducedMotionEnabled.load()) {
      beginScreenTransition();
    }
  }

  const bool transActive = isScreenTransitionActive();
  static uint32_t s_lastScreenDrawAt = 0;
  if (bannerActive) {
    if ((uint32_t)(now - s_lastScreenDrawAt) < 33) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawBannerScreen();
    displayUnlock();
    return;
  }
  if (showReminderScreen) {
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 60) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawReminderScreen();
    displayUnlock();
    return;
  }
  if (showClockScreen) {
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 200) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawClockScreen();
    displayUnlock();
    return;
  }
  if (showWeatherScreen) {
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 100) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawWeatherScreen();
    displayUnlock();
    return;
  }

  const uint32_t stepMs = activeFaceStepMs();
  const uint32_t targetMs = gFaceFrameMs.load();
  if (!transActive && uiTaskRunning.load()) {
    // uiDisplayTask already wakes at exact stepMs via vTaskDelayUntil;
    // when idle (targetMs >= 2 * stepMs), draw every 2nd tick without jitter drops.
    static bool s_idleSkipTick = false;
    if (targetMs > stepMs) {
      s_idleSkipTick = !s_idleSkipTick;
      if (s_idleSkipTick) {
        displayUnlock();
        return;
      }
    } else {
      s_idleSkipTick = false;
    }
  } else if ((uint32_t)(now - lastFaceDrawAt) < targetMs) {
    displayUnlock();
    return;
  }
  lastFaceDrawAt = now;

  if (sleepyWakeIsActive()) {
    sleepyWakeDraw(display, now);
    displayUnlock();
    return;
  }
  if (sleepyFallAsleepIsActive()) {
    sleepyFallAsleepDraw(display, now);
    displayUnlock();
    return;
  }
  if (uiTaskRunning.load()) {
    updateIdleVariety();
  }
  float sndLevel = soundLevelGet();
  eyesUpdateAnim(now);
  drawFace(sndLevel);
  displayUnlock();
}

static TaskHandle_t s_uiTaskHandle = NULL;

static void uiDisplayTask(void *params) {
  const uint32_t stepMs = activeFaceStepMs();
  Serial.println("[UI_TASK] Dedicated Display & NeoPixel worker running on Core " +
                 String(xPortGetCoreID()) + " (" + String(1000UL / stepMs) +
                 " Hz max)");
  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(stepMs);

  for (;;) {
    if (bootCompleted && !powerIsHardwareSleeping()) {
      rgbLedUpdate();
      tickFace();
    }
    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

void startUiDisplayTask() {
  if (s_uiTaskHandle != NULL)
    return;
  BaseType_t res = xTaskCreatePinnedToCore(
      uiDisplayTask,
      "ui_disp_task",
      5120, // 5KB stack
      NULL,
      1,    // Priority 1
      &s_uiTaskHandle,
      0     // Core 0 (offloads display I2C completely from Core 1!)
  );
  if (res == pdPASS) {
    uiTaskRunning = true;
    Serial.println("[UI_TASK] Offloaded Display & LED to Core 0!");
  } else {
    Serial.println("[UI_TASK] Failed to create UI task, fallback to loop()");
  }
}