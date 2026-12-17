#include "face/FaceEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/screens/BootWakeAnim.h"
#include "face/core/FaceDisplay.h"
#include "face/idle/FaceIdle.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/touch/TouchController.h"
#include "integrations/EmailService.h"
#include "web/server/WebPortal.h"

std::atomic<uint32_t> clockScreenUntil{0};
std::atomic<uint32_t> weatherScreenUntil{0};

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
  // Thinking, listening, or active AI request processing
  else if (busyProcessing || currentEmotion == EMOTION_THINKING ||
           currentEmotion == EMOTION_LISTENING) {
    active = true;
  }
  // Emotion changed in the last 2 s
  else if ((uint32_t)(now - lastEmotionChangeAt) < 2000) {
    active = true;
  }
  // Sleepy or wake animation active
  else if (sleepyWakeIsActive() || sleepyFallAsleepIsActive()) {
    active = true;
  }
  // Living-pet idle cameo mini-scene active
  else if (idleCameoStartAt.load() != 0) {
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

#include "hardware/peripherals/RgbLed.h"
#include "power/PowerManager.h"

void tickFace() {
  uint32_t now = millis();
  sleepyWakeTick(now);
  sleepyFallAsleepTick(now);
  if (!oledOK || otaInProgress)
    return;
  if (!displayLock(0))
    return;

  uint32_t cUntil = clockScreenUntil.load();
  if (cUntil != 0 && !showClockScreen) {
    clockScreenUntil.store(0);
  } else if (cUntil != 0 && (int32_t)(now - cUntil) >= 0) {
    clockScreenUntil.store(0);
    showClockScreen = false;
  }
  uint32_t wUntil = weatherScreenUntil.load();
  if (wUntil != 0 && !showWeatherScreen) {
    weatherScreenUntil.store(0);
  } else if (wUntil != 0 && (int32_t)(now - wUntil) >= 0) {
    weatherScreenUntil.store(0);
    showWeatherScreen = false;
  }
  uint32_t eUntil = emailScreenUntil.load();
  if (eUntil != 0 && !showEmailScreen) {
    emailScreenUntil.store(0);
  } else if (eUntil != 0 && (int32_t)(now - eUntil) >= 0) {
    emailScreenUntil.store(0);
    showEmailScreen = false;
  }

  flushPendingDisplayControlsLocked();
  if (!displayPowerState.load()) {
    bool wakeNeeded = isRobotTimerRinging() || isReminderRinging() ||
                      showReminderScreen || showEmailScreen ||
                      showClockScreen || showWeatherScreen || bannerActive;
    displayUnlock();
    if (wakeNeeded) {
      updateDisplayBrightnessMode();
    }
    return;
  }

  updateFaceFrameRate();
  if (!bootWakeDone() && bootWakeTick()) {
    displayUnlock();
    return;
  }
  now = millis();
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
  static uint8_t s_prevScreenMode = 0; // 0=Face, 1=Clock, 2=Weather, 3=Reminder, 4=Email
  uint8_t curScreenMode = showReminderScreen
                              ? 3
                              : (showEmailScreen
                                     ? 4
                                     : (showClockScreen
                                            ? 1
                                            : (showWeatherScreen ? 2 : 0)));
  if (!bannerActive && !sleepyWakeIsActive() && !sleepyFallAsleepIsActive() &&
      curScreenMode != s_prevScreenMode) {
    // Carousel order: [Weather (-1)] <- [Face (0)] -> [Clock (+1)] -> [Email (+2)] -> [Reminder (+3)]
    static constexpr int8_t kScreenPos[5] = {0, 1, -1, 3, 2};
    int8_t dir =
        (kScreenPos[curScreenMode] > kScreenPos[s_prevScreenMode]) ? 1 : -1;
    s_prevScreenMode = curScreenMode;
    if (!reducedMotionEnabled.load()) {
      beginScreenTransition(dir);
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
  if (showEmailScreen) {
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 60) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawEmailScreen();
    displayUnlock();
    return;
  }
  if (isRobotTimerRinging()) {
    if ((uint32_t)(now - s_lastScreenDrawAt) < 60) {
      displayUnlock();
      return;
    }
    s_lastScreenDrawAt = now;
    drawTimerRingingScreen();
    displayUnlock();
    return;
  }
  if (showClockScreen) {
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 500) {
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

  if (sleepyWakeTick(now)) {
    sleepyWakeDraw(display, now);
    displayUnlock();
    return;
  }
  if (sleepyFallAsleepTick(now)) {
    sleepyFallAsleepDraw(display, now);
    displayUnlock();
    return;
  }
  if (uiTaskRunning.load()) {
    updateIdleVariety();
  }
  checkHoldFaceExpiry(now);
  {
    float circA = 0.0f, wV = 0.0f, wA = 0.0f;
    moodGetEnvironmentBiases(circA, wV, wA);
    moodStep(now, lastUserInteractionAt.load(), circA, wV, wA);
  }
  eyesUpdateAnim(now);
  drawFace(0.0f);
  displayUnlock();
}

static TaskHandle_t s_uiTaskHandle = NULL;

static void uiDisplayTask(void *params) {
  const uint32_t stepMs = activeFaceStepMs();
  Serial.printf("[UI_TASK] Dedicated Display & NeoPixel worker running on Core %d (%lu Hz max)\n",
                (int)xPortGetCoreID(), (unsigned long)(1000UL / stepMs));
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
      2,    // Priority 2 (above background tts_fetch=1 so OLED never starves)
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