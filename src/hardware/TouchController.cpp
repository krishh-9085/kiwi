#include "hardware/TouchController.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "behavior/HungerEngine.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "face/BootWakeAnim.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/FaceExpressions.h"
#include "face/FaceIdle.h"
#include "face/SleepyWakeAnim.h"
#include "behavior/CircadianEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/WakeWordEngine.h"
#include "power/PowerManager.h"
#include "ai/AiService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/WebPortal.h"
#include <WiFi.h>
#include <esp_sleep.h>

TouchSensor touchL = {PIN_TOUCH_LEFT, false, false, 0, 0,
                      false,          false, false, 0, 0};
TouchSensor touchR = {PIN_TOUCH_RIGHT, false, false, 0, 0,
                      false,           false, false, 0, 0};
TouchSensor touchT = {PIN_TOUCH_TOP, false, false, 0, 0,
                      false,         false, false, 0, 0};

void triggerPetReaction();

// ---------- Tickle / Gudgudi Tracking ----------
static uint32_t lastCheekTouchAt = 0;
static uint8_t cheekTapCount = 0;
uint32_t lastTickleTriggeredAt = 0;
static uint32_t s_tickleSuppressUntil = 0;
static volatile bool s_inTickleSpeech = false;
static bool s_pendingTickle = false;
static bool s_inUpdateTouch = false;
static portMUX_TYPE s_touchMux = portMUX_INITIALIZER_UNLOCKED;

static inline void setTouchHandledFlags(TouchSensor &ts, bool holdVal,
                                        bool sleepVal) {
  portENTER_CRITICAL(&s_touchMux);
  ts.holdHandled = holdVal;
  ts.sleepHandled = sleepVal;
  portEXIT_CRITICAL(&s_touchMux);
}

bool isTickleActive() {
  return s_inTickleSpeech;
}

float getTopTouchHoldProgress() {
  portENTER_CRITICAL(&s_touchMux);
  bool tState = touchT.state;
  uint32_t tStarted = touchT.startedAt;
  bool tHold = touchT.holdHandled;
  bool tSleep = touchT.sleepHandled;
  portEXIT_CRITICAL(&s_touchMux);

  if (!tState || busyProcessing || inCircadianSleep || manualSleep ||
      sleepyFallAsleepIsActive() || sleepyWakeIsActive()) {
    return 0.0f;
  }
  uint32_t held = millis() - tStarted;
  if (tSleep)
    return 0.0f;
  if ((isKiwiHungry() || isKiwiAngry()) && !tHold && held < 1200) {
    if (held < 250)
      return 0.0f;
    return (float)(held - 250) / (float)(1200 - 250);
  }
  if (held < 350)
    return 0.0f;
  // Continuous single progress fill: 0 -> 35% up to 1.5s (Listen cue), then
  // seamlessly continues 35% -> 100% until SLEEP_HOLD_MS (4s) without resetting.
  if (held < TOUCH_HOLD_TOP_MS) {
    if (tHold)
      return 0.0f;
    return 0.35f * (float)(held - 350) / (float)(TOUCH_HOLD_TOP_MS - 350);
  }
  if (held < SLEEP_HOLD_MS) {
    return 0.35f + 0.65f * (float)(held - TOUCH_HOLD_TOP_MS) /
                       (float)(SLEEP_HOLD_MS - TOUCH_HOLD_TOP_MS);
  }
  return 0.0f;
}

void triggerTickleMode() {
  if (busyProcessing || s_inTickleSpeech)
    return;
  busyProcessing = true;
  s_inTickleSpeech = true;
  cancelRequest = false;
  startRecording = false;
  lastTickleTriggeredAt = millis();
  lastUserInteractionAt = millis();
  cheekTapCount = 0;
  Serial.println("[TICKLE] Cheek tickle detected! Triggering Gudgudi mode!");
  setEmotion(EMOTION_LAUGHING);
  soundPetGiggle();

  static const char *const tickleReplies[] = {
      "Arey arey pet me gudgudi ho rahi hai, chhodo mujhe!",
      "Haha bas karo bhai, pet pe bohot ticklish hoon main!",
      "Hehe haha! Pet me itni tez gudgudi mat karo!"};
  int idx = random(0, 3);
  speakText(tickleReplies[idx]);
  bool wasCancelled = cancelRequest;
  bool bargeInListen = startRecording;
  cancelRequest = false;
  if (wasCancelled && bargeInListen) {
    toneStop();
    setEmotion(EMOTION_LISTENING);
    robotStateDesc = "Listening...";
  } else {
    setEmotion(EMOTION_IDLE);
  }
  returnIdleAt = 0;
  resyncTouch();
  s_inTickleSpeech = false;
  busyProcessing = false;
}

void initTouch() {
  pinMode(PIN_TOUCH_LEFT, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH_RIGHT, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH_TOP, INPUT_PULLDOWN);
  if (digitalRead(PIN_TOUCH_TOP) == LOW) {
#if defined(ESP_GPIO_WAKEUP_GPIO_HIGH)
    esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_TOUCH_TOP,
                                      ESP_GPIO_WAKEUP_GPIO_HIGH);
#else
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_TOUCH_TOP, 1);
#endif
  } else {
    Serial.println("[TOUCH] WARN: Top pin HIGH at boot; deep-sleep GPIO wakeup deferred");
  }
#if ENABLE_CHEEK_SENSORS
  touchL.armed = true;
  touchR.armed = true;
#else
  touchL.armed = false;
  touchR.armed = false;
#endif
  touchT.armed = true;
  resyncTouch();
}

static void resyncOneTouch(TouchSensor &ts, uint32_t now) {
  bool raw = (digitalRead(ts.pin) != 0);
  portENTER_CRITICAL(&s_touchMux);
  ts.lastRaw = raw;
  ts.state = raw;
  ts.holdHandled = raw;
  ts.sleepHandled = raw;
  ts.changedAt = now;
  ts.startedAt = raw ? now : 0;
  ts.lastReleaseAt = 0;
  ts.tapCount = 0;
  portEXIT_CRITICAL(&s_touchMux);
}

void resyncTouch() {
  uint32_t now = millis();
#if ENABLE_CHEEK_SENSORS
  resyncOneTouch(touchL, now);
  resyncOneTouch(touchR, now);
#endif
  resyncOneTouch(touchT, now);
}

// ---------- Touch Gesture Action Dispatcher ----------
// Calibrated multi-tap window & single-sensor top-hold thresholds.
constexpr uint32_t DOUBLE_TAP_WINDOW_MS = 430;
constexpr uint32_t TOP_HUNGER_HOLD_MS = 1200;
static bool s_topHoldCuePlayed = false;

TouchAction getSingleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopTap;
#if ENABLE_CHEEK_SENSORS
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftTap;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightTap;
#endif
  return TOUCH_ACT_NONE;
}

TouchAction getDoubleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopDbl;
#if ENABLE_CHEEK_SENSORS
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftDbl;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightDbl;
#endif
  return TOUCH_ACT_NONE;
}

TouchAction getTripleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopTpl;
  return TOUCH_ACT_NONE;
}

void executeTouchAction(TouchAction act, uint8_t pin) {
  powerNotifyActivity();
  if (!bootWakeDone()) {
    return;
  }
  uint32_t now = millis();
  lastUserInteractionAt = now;

  // Protect ongoing speech and tickle mode from accidental cheek touches:
  // Cheek taps while Kiwi is speaking or tickling must NEVER cancel or interrupt speech!
  if (pin == PIN_TOUCH_LEFT || pin == PIN_TOUCH_RIGHT) {
    if (s_inTickleSpeech || isSpeechPlaying() || (now - lastTickleTriggeredAt < 4500 && busyProcessing)) {
      Serial.printf("[TOUCH] Cheek pin %d touched during active speech/tickle -> Absorbed! Speech protected.\n", pin);
      return;
    }
  }

  if (isRobotTimerRinging() || isReminderRinging()) {
    Serial.println("[TOUCH] Action -> Dismissing Timer/Reminder Alarm");
    stopRobotTimerAlarm();
    stopReminderAlarm();
    return;
  }

  if (sleepyWakeIsActive()) {
    sleepyWakeCancel();
    wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
    soundPetSparkle();
    Serial.println(
        "[TOUCH] Second tap during sleepy wake -> Full Wake-up (Happy)");
    return;
  }

  if (sleepyFallAsleepIsActive() || inCircadianSleep || manualSleep) {
    wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, true);
    Serial.println("[TOUCH] Tap during sleep -> Waking up with sleepy "
                   "wake animation!");
    return;
  }

  if (bannerActive) {
    bannerActive = false;
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    soundPetSparkle();
    return;
  }

  if (act != TOUCH_ACT_CLOCK && act != TOUCH_ACT_WEATHER) {
    if (showClockScreen || showWeatherScreen || showEmailScreen) {
      showClockScreen = false;
      showWeatherScreen = false;
      showEmailScreen = false;
      updateDisplayBrightnessMode();
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      soundTouchBlip();
      Serial.println(
          "[TOUCH] Screen active (Clock/Weather) -> Dismissed by touch action!");
      return;
    }
  }

  // Cheek angry guard (rapid 4-tap tickle tracking is handled on press so mapped
  // tap/double-tap cheek actions do not swallow rapid tickle bursts)
  if ((pin == PIN_TOUCH_LEFT || pin == PIN_TOUCH_RIGHT) && isKiwiAngry() &&
      (act == TOUCH_ACT_DISMISS || act == TOUCH_ACT_PET || act == TOUCH_ACT_NONE)) {
    cheekTapCount = 0;
    return;
  }

  switch (act) {
  case TOUCH_ACT_LISTEN: {
    if (isKiwiAngry()) {
      handleAngryRejection();
      return;
    }
    static uint32_t listenStartedAt = 0;
    if (showClockScreen || showWeatherScreen) {
      showClockScreen = false;
      showWeatherScreen = false;
      updateDisplayBrightnessMode();
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      soundPetSparkle();
      Serial.println("[TOUCH] Action LISTEN intercepted -> Dismissed "
                     "Clock/Weather Screen!");
      return;
    }

    if (busyProcessing || startRecording || isSpeechPlaying() ||
        currentEmotion == EMOTION_SPEAKING) {
      if (pin == PIN_TOUCH_TOP) {
        // Single-tap barge-in during active TTS playback: smoothly ramp down
        // current speech and transition directly into listening mode.
        if ((isSpeechPlaying() || currentEmotion == EMOTION_SPEAKING) &&
            !startRecording) {
          Serial.println(
              "[TOUCH] Barge-in (Top) during TTS -> Abort speech & listen!");
          listenStartedAt = millis();
          cancelRequest = true;
          toneStop();
          spkAbortSpeech();
          preWakeReset();
          startRecording = true;
          setEmotion(EMOTION_LISTENING);
          robotStateDesc = "Listening...";
          return;
        }
        // Debounce cancel: only cancel if listening was initiated > 600ms ago.
        // This prevents the user's initial touch release / bounce from
        // immediately cancelling listening!
        if (millis() - listenStartedAt > 600) {
          Serial.println(
              "[TOUCH] Action LISTEN (Top) -> Cancel current request / listening");
          cancelRequest = true;
          startRecording = false;
          toneStop();
          spkAbortSpeech();
          setEmotion(EMOTION_IDLE);
        } else {
          Serial.println("[TOUCH] Action LISTEN -> Ignored cancel bounce (<600ms "
                         "since start)");
        }
      } else {
        Serial.printf("[TOUCH] Action LISTEN (pin %d) -> Ignored cancel during busyProcessing/startRecording\n", pin);
      }
      return;
    } else {
      Serial.println("[TOUCH] Action LISTEN -> Enter Listening Mode!");
      listenStartedAt = millis();
      setEmotion(EMOTION_LISTENING);
      preWakeReset();
      startRecording = true;
    }
    break;
  }

  case TOUCH_ACT_CLOCK:
    showWeatherScreen = false;
    showClockScreen = !showClockScreen;
    if (showClockScreen) {
      soundClock();
      if (!timeSynced && WiFi.status() == WL_CONNECTED)
        syncTimeFromNTP();
    } else {
      updateDisplayBrightnessMode();
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
    }
    break;

  case TOUCH_ACT_WEATHER:
    showClockScreen = false;
    showWeatherScreen = !showWeatherScreen;
    if (showWeatherScreen) {
      soundWeather();
      if (shouldRefreshWeather(600000UL))
        fetchWeatherAsync();
    } else {
      updateDisplayBrightnessMode();
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
    }
    break;

  case TOUCH_ACT_CYCLE_SKIN: {
    int nextSkin = 0;
    {
      FaceStateGuard stateLock;
      nextSkin = ((int)currentEyeSkin.load() + 1) % SKIN_COUNT;
      currentEyeSkin = (EyeSkin)nextSkin;
    }
    soundCoin();
    saveConfig();
    Serial.printf("[TOUCH] Action CYCLE_SKIN -> Skin %d\n", nextSkin);
    break;
  }

  case TOUCH_ACT_PET:
    if (isKiwiAngry()) {
      handleAngryRejection();
      break;
    }
    triggerPetReaction();
    break;

  case TOUCH_ACT_TICKLE:
    if (s_inUpdateTouch) {
      s_pendingTickle = true;
    } else {
      triggerTickleMode();
    }
    break;

  case TOUCH_ACT_VOL_UP:
    speakerVolume = min(100, speakerVolume + 10);
    soundVolUp();
    saveVolumeNvsOnly();
    Serial.printf("[TOUCH] Action VOL_UP -> %d%%\n", speakerVolume);
    break;

  case TOUCH_ACT_VOL_DOWN:
    speakerVolume = max(0, speakerVolume - 10);
    soundVolDown();
    saveVolumeNvsOnly();
    Serial.printf("[TOUCH] Action VOL_DOWN -> %d%%\n", speakerVolume);
    break;

  case TOUCH_ACT_CAMEO: {
    static uint8_t s_touchCameoIdx = 0;
    IdleCameoType t = (IdleCameoType)(CAMEO_CHAI + s_touchCameoIdx);
    s_touchCameoIdx = (s_touchCameoIdx + 1) % (CAMEO_COUNT - 1);
    triggerIdleCameo(t, true);
    Serial.printf("[TOUCH] Action CAMEO -> Triggered %d offline!\n", (int)t);
    break;
  }

  case TOUCH_ACT_DISMISS:
    if (pin != PIN_TOUCH_TOP && (busyProcessing || isSpeechPlaying() || s_inTickleSpeech)) {
      Serial.printf("[TOUCH] Cheek pin %d touched during busy/speech -> Dismiss ignored to protect speech\n", pin);
      return;
    }
    if (busyProcessing) {
      Serial.println(
          "[TOUCH] Action DISMISS -> Cancel current request / listening");
      cancelRequest = true;
      startRecording = false;
      toneStop();
      spkAbortSpeech();
      setEmotion(EMOTION_IDLE);
    } else if (startRecording) {
      Serial.println("[TOUCH] Action DISMISS -> Cancel pending listen");
      startRecording = false;
      toneStop();
      soundPetSparkle();
      setEmotion(EMOTION_IDLE);
    } else if (showClockScreen) {
      showClockScreen = false;
      updateDisplayBrightnessMode();
    } else if (showWeatherScreen) {
      showWeatherScreen = false;
      updateDisplayBrightnessMode();
    } else if (showEmailScreen) {
      showEmailScreen = false;
      updateDisplayBrightnessMode();
    } else if (currentEmotion != EMOTION_IDLE && !busyProcessing) {
      setEmotion(EMOTION_IDLE);
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
      soundPetSparkle();
    } else if (!busyProcessing) {
      FaceStateGuard stateLock;
      gazeTgtX = (pin == PIN_TOUCH_LEFT) ? -8.0f : 8.0f;
      gazeTgtY = 0;
      gazeLockUntil = now + 2500;
      faceTgt.gazeLock = false;
    }
    break;

  case TOUCH_ACT_NONE:
  default:
    break;
  }
}

static void dispatchTopMultiTap(uint8_t taps) {
  if (taps >= 4) {
    Serial.println("[TOUCH] Top 4x RAPID TAP -> Tickle / Reconcile!");
    if (isKiwiAngry()) {
      reconcileKiwi();
    } else if (isKiwiHungry()) {
      feedKiwi();
    } else if (!busyProcessing && !s_inTickleSpeech && !isSpeechPlaying()) {
      if (s_inUpdateTouch) {
        s_pendingTickle = true;
      } else {
        triggerTickleMode();
      }
    }
    return;
  }

  if (taps == 3) {
    TouchAction tplAct = getTripleTapAction(PIN_TOUCH_TOP);
    Serial.printf("[TOUCH] Top TRIPLE TAP confirmed (act=%d)\n", (int)tplAct);
    if (tplAct != TOUCH_ACT_NONE) {
      executeTouchAction(tplAct, PIN_TOUCH_TOP);
    } else {
      TouchAction dblAct = getDoubleTapAction(PIN_TOUCH_TOP);
      executeTouchAction((dblAct != TOUCH_ACT_NONE) ? dblAct : getSingleTapAction(PIN_TOUCH_TOP),
                         PIN_TOUCH_TOP);
    }
    return;
  }

  if (taps == 2) {
    if (isKiwiHungry()) {
      Serial.println("[TOUCH] Top DOUBLE TAP while hungry -> Feed Kiwi!");
      feedKiwi();
      return;
    }
    if (isKiwiAngry()) {
      Serial.println("[TOUCH] Top DOUBLE TAP while angry -> Reconcile Kiwi!");
      reconcileKiwi();
      return;
    }
    TouchAction dblAct = getDoubleTapAction(PIN_TOUCH_TOP);
    Serial.printf("[TOUCH] Top DOUBLE TAP confirmed (act=%d)\n", (int)dblAct);
    executeTouchAction((dblAct != TOUCH_ACT_NONE) ? dblAct : getSingleTapAction(PIN_TOUCH_TOP),
                       PIN_TOUCH_TOP);
    return;
  }

  Serial.printf("[TOUCH] Pin %d SINGLE TAP confirmed\n", PIN_TOUCH_TOP);
  executeTouchAction(getSingleTapAction(PIN_TOUCH_TOP), PIN_TOUCH_TOP);
}

void checkPendingMultiTap(TouchSensor &ts, uint32_t now) {
  // Wait for release AND debounce-raw LOW so the next touch press isn't cut off mid-debounce
  if (ts.tapCount > 0 && !ts.state && !ts.lastRaw &&
      (now - ts.lastReleaseAt > DOUBLE_TAP_WINDOW_MS)) {
    uint8_t taps = ts.tapCount;
    ts.tapCount = 0;
    if (ts.pin == PIN_TOUCH_TOP) {
      dispatchTopMultiTap(taps);
    } else {
      Serial.printf("[TOUCH] Pin %d SINGLE TAP confirmed\n", ts.pin);
      executeTouchAction(getSingleTapAction(ts.pin), ts.pin);
    }
  }
}

static void updateOneTouch(TouchSensor &ts, uint32_t now) {
  if (now < 3500)
    return;
  bool raw = digitalRead(ts.pin);
  if (raw != ts.lastRaw) {
    ts.lastRaw = raw;
    ts.changedAt = now;
  }
  uint32_t deb =
      (touchDebounceMs > 0) ? (uint32_t)touchDebounceMs : TOUCH_DEBOUNCE;
  if (ts.pin == PIN_TOUCH_TOP && raw && deb < 65) {
    deb = 65; // Guard capacitive pad against brief Wi-Fi RF / amp-rail press glitches
  }
  if (now - ts.changedAt >= deb && raw != ts.state) {
    powerNotifyActivity();
    if (raw) {
      portENTER_CRITICAL(&s_touchMux);
      ts.state = true;
      ts.startedAt = now;
      ts.holdHandled = false;
      ts.sleepHandled = false;
      portEXIT_CRITICAL(&s_touchMux);
      if (ts.pin == PIN_TOUCH_TOP) {
        s_topHoldCuePlayed = false;
      }
      returnIdleAt = 0;
      if (bootInfoUntil > 0) {
        bootInfoUntil = 0;
      }
      Serial.printf("[TOUCH] Pin %d PRESSED (feedback=%d, busy=%d)\n", ts.pin,
                    touchFeedbackSound, (int)(bool)busyProcessing);

      // Instant dismissal of repeating timer/reminder alarm on ANY sensor touch (0+ ms)
      if (isRobotTimerRinging() || isReminderRinging()) {
        Serial.printf("[TOUCH] Pin %d touched -> Timer/Reminder Alarm Dismissed!\n",
                      ts.pin);
        stopRobotTimerAlarm();
        stopReminderAlarm();
        setTouchHandledFlags(ts, true, true);
        ts.tapCount = 0;
        return;
      }

      // Instant dismissal of Clock, Weather, or Email screen on ANY sensor touch
      if (showClockScreen || showWeatherScreen || showEmailScreen) {
        Serial.printf("[TOUCH] Pin %d touched -> Overlay Screen Dismissed!\n",
                      ts.pin);
        showClockScreen = false;
        showWeatherScreen = false;
        showEmailScreen = false;
        updateDisplayBrightnessMode();
        setTouchHandledFlags(ts, true, true);
        ts.tapCount = 0;
        bool isCheek = (ts.pin == PIN_TOUCH_LEFT || ts.pin == PIN_TOUCH_RIGHT);
        if (isCheek && !isKiwiAngry() && !busyProcessing &&
            !inCircadianSleep && !manualSleep &&
            cheekTapCount > 0 &&
            (now - lastCheekTouchAt < TICKLE_CHEEK_WINDOW_MS)) {
          cheekTapCount++;
          lastCheekTouchAt = now;
        } else if (isCheek) {
          cheekTapCount = 0;
        }
        setEmotion(EMOTION_IDLE);
        returnIdleAt = 0;
        soundPetSparkle();
        updateTonePlayer();
        return;
      }

      // Instant Audio & Visual Touch Response
      static uint32_t lastTouchBlipAt = 0;
      if (!inCircadianSleep && !manualSleep) {
        if (touchFeedbackSound && !busyProcessing && !isSpeechPlaying() &&
            !isRobotTimerRinging() && !isReminderRinging() &&
            (now - lastTouchBlipAt >= 200)) {
          lastTouchBlipAt = now;
          soundTouchBlip();
          updateTonePlayer();
        }
        if (ts.pin == PIN_TOUCH_LEFT) {
          activeWinkLeft = true;
          activeWinkEnd = now + 180;
          recordCheekTapForCombo(PIN_TOUCH_LEFT, now);
        } else if (ts.pin == PIN_TOUCH_RIGHT) {
          activeWinkLeft = false;
          activeWinkEnd = now + 180;
          recordCheekTapForCombo(PIN_TOUCH_RIGHT, now);
        } else if (ts.pin == PIN_TOUCH_TOP) {
          triggerTouchBlink(now);
        }

        // Left-Right alternating apology combo when angry (leave holdHandled unset
        // until reconciled so simultaneous dual-cheek hold can trigger handleAngryFeedAttempt)
        if (isKiwiAngry() &&
            (ts.pin == PIN_TOUCH_LEFT || ts.pin == PIN_TOUCH_RIGHT)) {
          touchL.tapCount = 0;
          touchR.tapCount = 0;
          cheekTapCount = 0;
          if (checkCheekComboLRLR()) {
            Serial.println("[TOUCH] Alternating cheek combo triggered! "
                           "Reconciling angry Kiwi!");
            setTouchHandledFlags(ts, true, true);
            lastTickleTriggeredAt = now;
            s_tickleSuppressUntil = now + 10000UL; // 10s cooldown for tickle mode
            reconcileKiwi();
          }
          return;
        }

        // Rapid 4-tap cheek tickle tracking independent of tap/double-tap mappings
        if ((ts.pin == PIN_TOUCH_LEFT || ts.pin == PIN_TOUCH_RIGHT) &&
            !busyProcessing && !s_inTickleSpeech && !isSpeechPlaying() &&
            !isKiwiHungry()) {
          if (now - lastCheekTouchAt < TICKLE_CHEEK_WINDOW_MS) {
            cheekTapCount++;
          } else {
            cheekTapCount = 1;
          }
          lastCheekTouchAt = now;
          if (cheekTapCount >= 4 &&
              (s_tickleSuppressUntil == 0 ||
               (int32_t)(now - s_tickleSuppressUntil) >= 0) &&
              now - lastTickleTriggeredAt > TICKLE_COOLDOWN_MS) {
            showClockScreen = false;
            showWeatherScreen = false;
            updateDisplayBrightnessMode();
            touchL.tapCount = 0;
            touchR.tapCount = 0;
            setTouchHandledFlags(ts, true, true);
            s_pendingTickle = true;
            return;
          }
        }
      }
    } else {
      portENTER_CRITICAL(&s_touchMux);
      ts.state = false;
      uint32_t held = (ts.startedAt > 0 && now >= ts.startedAt)
                          ? (now - ts.startedAt)
                          : 0;
      portEXIT_CRITICAL(&s_touchMux);
      if (!touchL.state && !touchR.state && !touchT.state) {
        if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_HAPPY) {
          gazeTgtX = 0.0f;
          gazeTgtY = 0.0f;
        }
      }
      Serial.printf("[TOUCH] Pin %d RELEASED after %lu ms\n", ts.pin,
                    (unsigned long)held);
      constexpr uint32_t SLEEP_WAKE_HOLD_MS = 2000;
      bool isAsleep =
          (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
      uint32_t tapMax =
          (ts.pin == PIN_TOUCH_TOP)
              ? (isAsleep ? SLEEP_WAKE_HOLD_MS : TOUCH_HOLD_TOP_MS)
              : TOUCH_TAP_MAX_MS;
      if (!ts.holdHandled && !ts.sleepHandled && held < tapMax) {
        if (isAsleep) {
          executeTouchAction(TOUCH_ACT_DISMISS, ts.pin);
          ts.tapCount = 0;
          return;
        }
        if (isKiwiAngry() &&
            (ts.pin == PIN_TOUCH_LEFT || ts.pin == PIN_TOUCH_RIGHT)) {
          ts.tapCount = 0;
          return;
        }

        if (ts.pin == PIN_TOUCH_TOP) {
          // Instant 0ms interrupt/cancel when speaking, listening, or processing
          if (busyProcessing || startRecording || isSpeechPlaying() ||
              currentEmotion == EMOTION_SPEAKING) {
            ts.tapCount = 0;
            TouchAction single = getSingleTapAction(ts.pin);
            executeTouchAction((single == TOUCH_ACT_LISTEN) ? TOUCH_ACT_LISTEN : TOUCH_ACT_DISMISS,
                               ts.pin);
            return;
          }
          if (ts.tapCount < 4)
            ts.tapCount++;
          ts.lastReleaseAt = now;
          if (ts.tapCount >= 4) {
            ts.tapCount = 0;
            dispatchTopMultiTap(4);
          }
        } else {
          TouchAction dblAct = getDoubleTapAction(ts.pin);
          bool isSecondTap = (ts.tapCount > 0) &&
                             (dblAct != TOUCH_ACT_NONE) &&
                             ((ts.startedAt - ts.lastReleaseAt <= DOUBLE_TAP_WINDOW_MS) ||
                              (now - ts.lastReleaseAt <= DOUBLE_TAP_WINDOW_MS + 250));

          if (isSecondTap) {
            ts.tapCount = 0;
            Serial.printf("[TOUCH] Pin %d DOUBLE TAP triggered!\n", ts.pin);
            executeTouchAction(dblAct, ts.pin);
          } else if (dblAct == TOUCH_ACT_NONE) {
            executeTouchAction(getSingleTapAction(ts.pin), ts.pin);
          } else {
            ts.tapCount = 1;
            ts.lastReleaseAt = now;
          }
        }
      } else if (ts.pin == PIN_TOUCH_TOP && !ts.holdHandled && !ts.sleepHandled &&
                 bootWakeDone() && held >= TOUCH_HOLD_TOP_MS &&
                 held < SLEEP_HOLD_MS && !busyProcessing && !isAsleep) {
        // Defer top 1.5s hold action until release so holding 7s to sleep never triggers it first
        ts.tapCount = 0;
        setTouchHandledFlags(ts, true, ts.sleepHandled);
        Serial.println("[TOUCH] Top Held 1.5s -> Listen / Hold Action!");
        executeTouchAction(touchActTopHold, ts.pin);
      } else {
        ts.tapCount = 0;
      }
    }
  }
  if (ts.state) {
    if (!ts.sleepHandled) {
      lastUserInteractionAt = now;
      extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
    }
    uint32_t held = (ts.startedAt > 0 && now >= ts.startedAt)
                        ? (now - ts.startedAt)
                        : 0;
    if (held >= 400) {
      ts.tapCount = 0;
    }

    // Directional Gazing: Eyes look towards the touched cheek or head
    if (!ts.sleepHandled && !busyProcessing && !inCircadianSleep && !manualSleep) {
      if (touchL.state && !touchR.state) {
        gazeTgtX = -10.0f;
      } else if (touchR.state && !touchL.state) {
        gazeTgtX = 10.0f;
      } else if (touchT.state) {
        gazeTgtY = -6.0f;
      }
    }

    // Dual-cheek hold (both left & right cheeks pressed simultaneously)
    if (touchL.state && touchR.state) {
      uint32_t heldL = now - touchL.startedAt;
      uint32_t heldR = now - touchR.startedAt;
      if (heldL >= DUAL_CHEEK_HOLD_MS && heldR >= DUAL_CHEEK_HOLD_MS &&
          !touchL.holdHandled && !touchR.holdHandled) {
        setTouchHandledFlags(touchL, true, touchL.sleepHandled);
        setTouchHandledFlags(touchR, true, touchR.sleepHandled);
        if (isKiwiHungry()) {
          feedKiwi();
          return;
        } else if (isKiwiAngry()) {
          handleAngryFeedAttempt();
          return;
        } else if (!busyProcessing && !s_inTickleSpeech &&
                   (s_tickleSuppressUntil == 0 ||
                    (int32_t)(now - s_tickleSuppressUntil) >= 0) &&
                   now - lastTickleTriggeredAt > TICKLE_COOLDOWN_MS &&
                   !inCircadianSleep && !manualSleep) {
          s_pendingTickle = true;
          return;
        }
      }
    }

#if ENABLE_CHEEK_SENSORS
    if (ts.pin == PIN_TOUCH_LEFT && held >= TOUCH_HOLD_MS && !ts.holdHandled &&
        !busyProcessing && !isSpeechPlaying() && !isKiwiAngry()) {
      setTouchHandledFlags(ts, true, ts.sleepHandled);
      executeTouchAction(touchActLeftHold, ts.pin);
    }
    if (ts.pin == PIN_TOUCH_RIGHT && held >= TOUCH_HOLD_MS && !ts.holdHandled &&
        !busyProcessing && !isSpeechPlaying() && !isKiwiAngry()) {
      setTouchHandledFlags(ts, true, ts.sleepHandled);
      executeTouchAction(touchActRightHold, ts.pin);
    }
#endif

    // Single-sensor Top Hold (1.2s) feeds Hungry Kiwi or reconciles Angry Kiwi
    if (ts.pin == PIN_TOUCH_TOP && (isKiwiHungry() || isKiwiAngry()) &&
        held >= TOP_HUNGER_HOLD_MS && !ts.holdHandled && !busyProcessing &&
        !isSpeechPlaying() && !inCircadianSleep && !manualSleep &&
        !sleepyFallAsleepIsActive()) {
      setTouchHandledFlags(ts, true, ts.sleepHandled);
      if (isKiwiHungry()) {
        Serial.println("[TOUCH] Top Hold 1.2s while hungry -> Feed Kiwi!");
        feedKiwi();
      } else {
        Serial.println("[TOUCH] Top Hold 1.2s while angry -> Reconcile Kiwi!");
        reconcileKiwi();
      }
      return;
    }

    // Gentle blip cue when Top hold crosses 1.5s ("release now for Listen, or keep holding 4s for Sleep")
    if (ts.pin == PIN_TOUCH_TOP && held >= TOUCH_HOLD_TOP_MS &&
        !ts.holdHandled && !ts.sleepHandled && !s_topHoldCuePlayed &&
        !busyProcessing && !inCircadianSleep && !manualSleep &&
        !sleepyFallAsleepIsActive()) {
      s_topHoldCuePlayed = true;
      soundTouchBlip();
      updateTonePlayer();
    }

    // Hold 2s while asleep (or 4s while awake) on Top -> Sleep Mode Toggle!
    // (1.5s Listen/Hold fires on release between 1.5s and 4s so sleep-hold never triggers it first.)
    uint32_t sleepHoldRequired =
        (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive())
            ? 2000
            : SLEEP_HOLD_MS;
    if (ts.pin == PIN_TOUCH_TOP && held >= sleepHoldRequired &&
        !ts.sleepHandled && !busyProcessing) {
      setTouchHandledFlags(ts, ts.holdHandled, true);
      sleepyWakeCancel();
      sleepyFallAsleepCancel();
      showClockScreen = false;
      showWeatherScreen = false;
      showEmailScreen = false;
      updateDisplayBrightnessMode();
      if (!inCircadianSleep && !manualSleep && !sleepyFallAsleepIsActive()) {
        startManualSleep();
        Serial.println("[TOUCH] Held to sleep -> Kiwi is falling asleep (Z Z)");
      } else {
        wakeKiwiFromSleep(true, CIRCADIAN_TEMP_WAKE_MS, true);
        Serial.println("[TOUCH] Held to wake -> Kiwi Woke Up!");
      }
    }
  }
}

void updateTouch() {
  if (otaInProgress)
    return;
  bool wasInUpdate = s_inUpdateTouch;
  s_inUpdateTouch = true;
#if ENABLE_CHEEK_SENSORS
  updateOneTouch(touchL, millis());
  updateOneTouch(touchR, millis());
#endif
  updateOneTouch(touchT, millis());

  uint32_t now = millis();
#if ENABLE_CHEEK_SENSORS
  checkPendingMultiTap(touchL, now);
  checkPendingMultiTap(touchR, now);
#endif
  checkPendingMultiTap(touchT, now);
  s_inUpdateTouch = wasInUpdate;

  if (!s_inUpdateTouch && s_pendingTickle) {
    s_pendingTickle = false;
    triggerTickleMode();
  }
}
