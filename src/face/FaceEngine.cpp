#include "face/FaceEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "core/KiwiLog.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/MoodState.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/BootWakeAnim.h"
#include "face/screens/SleepyWakeAnim.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/SoundLevel.h"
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
  // Thinking, listening, shiver, nervous, or active AI request processing
  else if (busyProcessing || currentEmotion == EMOTION_THINKING ||
           currentEmotion == EMOTION_LISTENING ||
           currentEmotion == EMOTION_SHIVER ||
           currentEmotion == EMOTION_NERVOUS) {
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
  // Offline games menu or Dino runner active
  else if (gamesIsActive()) {
    active = true;
  }
  // Active blink (keep 33ms rate so blink never aliases at idle 66ms)
  else if (eyeBlinking) {
    active = true;
  }

  const uint32_t activeMs = activeFaceStepMs();
  const uint32_t idleMs = activeMs * 2UL;

  // Run lip-sync & expressions smoothly at full rate during active
  // speech/output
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
    KLOG_DEBUG("[FACE] Frame rate: %lu ms target, %lu frames in 5s\n",
               (unsigned long)gFaceFrameMs.load(), (unsigned long)frameCount);
    frameCount = 0;
    lastFpsLogAt = now;
  }
#endif
}

#include "ai/stt/AiSttService.h"
#include "behavior/state/CircadianEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "power/PowerManager.h"

static std::atomic<bool> s_degradedNextTick{false};

void tickFace() {
  uint32_t now = millis();
  static uint32_t s_lastWakeFirstFrameDet = 0;
  static uint32_t s_lastConnectTickStart = 0;
  static bool s_wasSttConnecting = false;
  bool connNow = sttConnecting.load(std::memory_order_relaxed);
  if (connNow) {
    if (!s_wasSttConnecting) {
      s_lastConnectTickStart = now;
    } else {
      uint32_t gap = (uint32_t)(now - s_lastConnectTickStart);
      s_lastConnectTickStart = now;
      if (gap > gPerfWakeConnectMaxGapMs.load(std::memory_order_relaxed)) {
        gPerfWakeConnectMaxGapMs.store(gap, std::memory_order_relaxed);
      }
    }
  } else {
    s_lastConnectTickStart = 0;
  }
  s_wasSttConnecting = connNow;

  // H33: tick sleepy animations ONCE per frame (no double-call)
  const bool wakingNow = sleepyWakeTick(now);
  const bool fallingNow = sleepyFallAsleepTick(now);
  if (!oledOK || otaInProgress)
    return;
  // H36: run updateIdleVariety() OUTSIDE displayLock() so heavy idle
  // logic/random/time never hold the bus lock
  const bool sleepBreathingOnly =
      isSleepLightActive() &&
      currentEmotion.load(std::memory_order_relaxed) == EMOTION_SLEEPING &&
      !showClockScreen && !showWeatherScreen && !showReminderScreen &&
      !bannerActive && !wakingNow && !fallingNow;
  if (sleepBreathingOnly) {
    static uint32_t s_lastSleepLightFrameAt = 0;
    if ((uint32_t)(now - s_lastSleepLightFrameAt) < 200UL)
      return;
    s_lastSleepLightFrameAt = now;
  }
  const bool degraded =
      s_degradedNextTick.exchange(false, std::memory_order_relaxed);
  if (uiTaskRunning.load() && !degraded && !wakingNow && !fallingNow &&
      !sleepBreathingOnly) {
    updateIdleVariety();
  }
  gamesDrainPendingEvents(now);
  if (!displayLock(8)) {
    gPerfDisplayLockFails.fetch_add(1, std::memory_order_relaxed);
    return;
  }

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

  flushPendingDisplayControlsLocked();
  if (!displayPowerState.load()) {
    bool wakeNeeded = isRobotTimerRinging() || isReminderRinging() ||
                      showReminderScreen || showClockScreen ||
                      showWeatherScreen || bannerActive;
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
  if (gamesIsActive()) {
    if (isReminderRinging() || isRobotTimerRinging()) {
      gamesSetPaused(true);
    } else {
      gamesSetPaused(false);
      gamesTick(now);
      if (gamesIsActive()) {
        gamesRender(display, now);
        presentDisplay(false);
        displayUnlock();
        return;
      }
    }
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
  static uint8_t s_prevScreenMode = 0; // 0=Face, 1=Clock, 2=Weather, 3=Reminder
  uint8_t curScreenMode =
      showReminderScreen ? 3
                         : (showClockScreen ? 1 : (showWeatherScreen ? 2 : 0));
  if (!bannerActive && !sleepyWakeIsActive() && !sleepyFallAsleepIsActive() &&
      curScreenMode != s_prevScreenMode) {
    // Carousel order: [Weather (-1)] <- [Face (0)] -> [Clock (+1)] -> [Reminder
    // (+2)]
    static constexpr int8_t kScreenPos[4] = {0, 1, -1, 2};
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
    if (!transActive && (uint32_t)(now - s_lastScreenDrawAt) < 250) {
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
    // when idle (targetMs >= 2 * stepMs), draw every 2nd tick without jitter
    // drops.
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

  if (wakingNow) {
    sleepyWakeDraw(display, now);
    displayUnlock();
    return;
  }
  if (fallingNow) {
    sleepyFallAsleepDraw(display, now);
    displayUnlock();
    return;
  }
  checkHoldFaceExpiry(now);
  if (!degraded) {
    float circA = 0.0f, wV = 0.0f, wA = 0.0f;
    moodGetEnvironmentBiases(circA, wV, wA);
    moodStep(now, lastUserInteractionAt.load(), circA, wV, wA);
  }
  eyesUpdateAnim(now);
  drawFace(0.0f);
  if (currentEmotion.load(std::memory_order_relaxed) == EMOTION_LISTENING) {
    uint32_t wDet = wakeLastDetectAt.load(std::memory_order_relaxed);
    if (wDet != 0 && wDet != s_lastWakeFirstFrameDet) {
      s_lastWakeFirstFrameDet = wDet;
      uint32_t ffMs = (uint32_t)(millis() - wDet);
      gPerfWakeFirstFrameMs = ffMs;
      KLOG_DEBUG("[WAKE] detect->first_frame=%lums\n", (unsigned long)ffMs);
    }
  }
  displayUnlock();
}

static TaskHandle_t s_uiTaskHandle = NULL;

static const char *faceEmotionLabel(Emotion e) {
  switch (e) {
  case EMOTION_IDLE:
    return "idle";
  case EMOTION_LISTENING:
    return "listening";
  case EMOTION_THINKING:
    return "thinking";
  case EMOTION_SPEAKING:
    return "speaking";
  case EMOTION_HAPPY:
    return "happy";
  case EMOTION_EXCITED:
    return "excited";
  case EMOTION_SAD:
    return "sad";
  case EMOTION_CONFUSED:
    return "confused";
  case EMOTION_ANGRY:
    return "angry";
  case EMOTION_SLEEPING:
    return "sleeping";
  case EMOTION_ERROR:
    return "error";
  case EMOTION_SURPRISED:
    return "surprised";
  case EMOTION_WINK:
    return "wink";
  case EMOTION_SMUG:
    return "smug";
  case EMOTION_CURIOUS:
    return "curious";
  case EMOTION_BORED:
    return "bored";
  case EMOTION_LAUGHING:
    return "laughing";
  case EMOTION_SCARED:
    return "scared";
  case EMOTION_SUSPICIOUS:
    return "suspicious";
  case EMOTION_PROUD:
    return "proud";
  case EMOTION_DIZZY:
    return "dizzy";
  case EMOTION_HEARTS:
    return "hearts";
  case EMOTION_EVIL:
    return "evil";
  case EMOTION_CRYING:
    return "crying";
  case EMOTION_DEAD:
    return "dead";
  case EMOTION_COOL:
    return "cool";
  case EMOTION_SINGING:
    return "singing";
  case EMOTION_PARTY:
    return "party";
  case EMOTION_NERVOUS:
    return "nervous";
  case EMOTION_CUTE:
    return "cute";
  case EMOTION_WHISPER:
    return "whisper";
  case EMOTION_CALM:
    return "calm";
  case EMOTION_TIRED:
    return "tired";
  case EMOTION_SHY:
    return "shy";
  case EMOTION_CARING:
    return "caring";
  case EMOTION_SHIVER:
    return "shiver";
  default:
    return "unknown";
  }
}

static void uiDisplayTask(void *params) {
  const uint32_t stepMs = activeFaceStepMs();
  KLOG_DEBUG("[UI_TASK] Dedicated Display & NeoPixel worker running on Core %d "
             "(%lu Hz max)\n",
             (int)xPortGetCoreID(), (unsigned long)(1000UL / stepMs));
  TickType_t xLastWakeTime = xTaskGetTickCount();
  const TickType_t xFrequency = pdMS_TO_TICKS(stepMs);
  uint32_t lastFrameDoneAt = millis();
  uint32_t lastLedUpdateAt = 0;
  uint32_t lastGapWarnAt = 0;

  for (;;) {
    if (bootCompleted && !powerIsHardwareSleeping()) {
      gPerfLastPushMs.store(0, std::memory_order_relaxed);
      uint32_t t0 = millis();
      tickFace();
      uint32_t t1 = millis();
      uint32_t faceDur = (uint32_t)(t1 - t0);
      uint32_t pushDur = gPerfLastPushMs.load(std::memory_order_relaxed);
      uint32_t renderDur = (faceDur > pushDur) ? (faceDur - pushDur) : 0;
      gPerfLastRenderMs.store(renderDur, std::memory_order_relaxed);

      if (renderDur > gPerfMaxRenderMs.load(std::memory_order_relaxed)) {
        gPerfMaxRenderMs.store(renderDur, std::memory_order_relaxed);
      }
      if (faceDur > gPerfMaxTickFaceMs.load(std::memory_order_relaxed)) {
        gPerfMaxTickFaceMs.store(faceDur, std::memory_order_relaxed);
      }
      if (sttConnecting.load(std::memory_order_relaxed) &&
          faceDur > gPerfWakeConnectMaxTickMs.load(std::memory_order_relaxed)) {
        gPerfWakeConnectMaxTickMs.store(faceDur, std::memory_order_relaxed);
      }

      uint32_t frameGap = (uint32_t)(t1 - lastFrameDoneAt);
      if (pushDur > 0 || faceDur > 2) {
        if (frameGap > gPerfMaxFrameGapMs.load(std::memory_order_relaxed)) {
          gPerfMaxFrameGapMs.store(frameGap, std::memory_order_relaxed);
        }
      }
      lastFrameDoneAt = t1;
      static bool s_uiStackLoggedOnce = false;
      if (!s_uiStackLoggedOnce) {
        s_uiStackLoggedOnce = true;
        Serial.printf(
            "[UI_TASK] stack high-water mark=%u bytes (free of 5120)\n",
            (unsigned)(uxTaskGetStackHighWaterMark(nullptr) *
                       sizeof(StackType_t)));
      }

      const bool overrun = (faceDur > 33UL);
      if (overrun) {
        s_degradedNextTick.store(true, std::memory_order_relaxed);
      } else if ((uint32_t)(t1 - lastLedUpdateAt) >= 40UL) {
        lastLedUpdateAt = t1;
        rgbLedUpdate();
      }

      if (frameGap > 100UL && (uint32_t)(t1 - lastGapWarnAt) >= 1000UL) {
        lastGapWarnAt = t1;
        kiwiLogPrint(
            LOG_LEVEL_WARN, "!", "FACE", "\x1b[33m",
            "Frame gap %lums render=%lums push=%lums lock_fails=%lu "
            "i2c_err=%lu cpu=%luMHz emotion=%s",
            (unsigned long)frameGap, (unsigned long)renderDur,
            (unsigned long)pushDur,
            (unsigned long)gPerfDisplayLockFails.load(
                std::memory_order_relaxed),
            (unsigned long)gPerfI2cErrTotal.load(std::memory_order_relaxed),
            (unsigned long)getCpuFrequencyMhz(),
            faceEmotionLabel(currentEmotion.load(std::memory_order_relaxed)));
      }
    }
    TickType_t nowTick = xTaskGetTickCount();
    if ((TickType_t)(nowTick - xLastWakeTime) > xFrequency) {
      xLastWakeTime = nowTick; // Do not catch up after frame overrun
    }
    vTaskDelayUntil(&xLastWakeTime, xFrequency);
  }
}

void startUiDisplayTask() {
  if (s_uiTaskHandle != NULL)
    return;
  BaseType_t res = xTaskCreatePinnedToCore(
      uiDisplayTask, "ui_disp_task",
      5120, // 5KB stack
      NULL,
      5, // Priority 5 (preempts Core 1 loopTask=1 during TLS/mux waits)
      &s_uiTaskHandle,
      1 // Core 1 (dedicated from Core 0 WiFi/lwIP/wakeword/STT prewarm!)
  );
  if (res == pdPASS) {
    uiTaskRunning = true;
    Serial.println("[UI_TASK] Offloaded Display & LED to Core 1 (priority 5)!");
  } else {
    Serial.println("[UI_TASK] Failed to create UI task, fallback to loop()");
  }
}