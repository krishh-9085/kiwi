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
#include "face/MoodState.h"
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

TouchSensor touchT = {PIN_TOUCH_TOP, false, false, 0, 0,
                      false,         false, false, 0, 0};

void triggerPetReaction();

// ---------- Tickle / Gudgudi Tracking ----------
uint32_t lastTickleTriggeredAt = 0;
static volatile bool s_inTickleSpeech = false;
static bool s_pendingTickle = false;
static bool s_inUpdateTouch = false;
static bool s_sleepHoldArmed = false;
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

constexpr uint32_t TOP_HUNGER_HOLD_MS = 950;
constexpr uint32_t HUNGER_BAR_START_MS = 200;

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
  if ((isKiwiHungry() || isKiwiAngry()) && !tHold && !s_sleepHoldArmed) {
    if (held < HUNGER_BAR_START_MS)
      return 0.0f;
    if (held >= TOP_HUNGER_HOLD_MS)
      return 1.0f;
    return (float)(held - HUNGER_BAR_START_MS) /
           (float)(TOP_HUNGER_HOLD_MS - HUNGER_BAR_START_MS);
  }
  if (held < 350)
    return 0.0f;
  if (s_sleepHoldArmed) {
    if (held >= SLEEP_HOLD_MS)
      return 1.0f;
    return (float)(held - 350) / (float)(SLEEP_HOLD_MS - 350);
  }
  if (tHold)
    return 0.0f;
  if (held >= TOUCH_HOLD_TOP_MS)
    return 1.0f;
  return (float)(held - 350) / (float)(TOUCH_HOLD_TOP_MS - 350);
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
  Serial.println("[TICKLE] Triggering Gudgudi mode!");
  setEmotion(EMOTION_LAUGHING);
  soundPetGiggle();

  static const char *const tickleReplies[] = {
      "Arey arey pet me gudgudi ho rahi hai, chhodo mujhe!",
      "Haha bas karo bhai, pet pe bohot ticklish hoon main!",
      "Hehe haha! Pet me itni tez gudgudi mat karo!"};

  String reply;
  if (WiFi.status() == WL_CONNECTED && !cancelRequest) {
    static uint32_t s_tickleCount = 0;
    s_tickleCount++;
    String prompt =
        "The user just rapidly tapped/tickled your tummy/belly (pet) 4 times! "
        "Give a fresh, playful, expressive 1-2 sentence reaction laughing/giggling "
        "about your tummy being ticklish or playfully telling them to stop (variation #" +
        String(s_tickleCount) +
        "). Be spontaneous and different every time. No markdown, no action tags.";
    reply = askLLM(prompt, nullptr, false, false);
    reply.trim();
  }
  if (!reply.length()) {
    reply = tickleReplies[random(0, 3)];
  }
  if (!cancelRequest) {
    speakText(reply);
  }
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
  s_sleepHoldArmed = false;
  resyncOneTouch(touchT, now);
}

// ---------- Touch Gesture Action Dispatcher ----------
// Calibrated multi-tap window & single-sensor top-hold thresholds.
constexpr uint32_t DOUBLE_TAP_WINDOW_MS = 430;
// TOP_HUNGER_HOLD_MS defined above getTopTouchHoldProgress()
static bool s_topHoldCuePlayed = false;

TouchAction getSingleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopTap;
  return TOUCH_ACT_NONE;
}

TouchAction getDoubleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopDbl;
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
      gazeTgtX = 0;
      gazeTgtY = -6.0f;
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
        bool asleepNow =
            (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
        s_sleepHoldArmed = (!asleepNow && ts.tapCount == 1 &&
                            (now - ts.lastReleaseAt <= DOUBLE_TAP_WINDOW_MS + 120));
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
        setEmotion(EMOTION_IDLE);
        returnIdleAt = 0;
        soundPetSparkle();
        updateTonePlayer();
        return;
      }

      // Instant Audio & Visual Touch Response
      static uint32_t lastTouchBlipAt = 0;
      if (!inCircadianSleep && !manualSleep) {
        moodOnTouch(1.0f);
        if (touchFeedbackSound && !busyProcessing && !isSpeechPlaying() &&
            !isRobotTimerRinging() && !isReminderRinging() &&
            (now - lastTouchBlipAt >= 200)) {
          lastTouchBlipAt = now;
          soundTouchBlip();
          updateTonePlayer();
        }
        if (ts.pin == PIN_TOUCH_TOP) {
          triggerTouchBlink(now);
        }
      }
    } else {
      portENTER_CRITICAL(&s_touchMux);
      ts.state = false;
      uint32_t held = (ts.startedAt > 0 && now >= ts.startedAt)
                          ? (now - ts.startedAt)
                          : 0;
      portEXIT_CRITICAL(&s_touchMux);
      if (!touchT.state) {
        if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_HAPPY) {
          gazeTgtX = 0.0f;
          gazeTgtY = 0.0f;
        }
      }
      Serial.printf("[TOUCH] Pin %d RELEASED after %lu ms\n", ts.pin,
                    (unsigned long)held);
      constexpr uint32_t SLEEP_WAKE_HOLD_MS = 2000;
      bool wasSleepHoldArmed = s_sleepHoldArmed;
      s_sleepHoldArmed = false;
      bool isAsleep =
          (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
      uint32_t tapMax = isAsleep ? SLEEP_WAKE_HOLD_MS : TOUCH_HOLD_TOP_MS;
      if (!ts.holdHandled && !ts.sleepHandled && held < tapMax) {
        if (isAsleep) {
          executeTouchAction(TOUCH_ACT_DISMISS, ts.pin);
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
        }
      } else if (ts.pin == PIN_TOUCH_TOP && !wasSleepHoldArmed &&
                 !ts.holdHandled && !ts.sleepHandled && bootWakeDone() &&
                 held >= TOUCH_HOLD_TOP_MS && !busyProcessing && !isAsleep) {
        // Normal 1.5s hold (without preceding tap) -> Listen / Hold Action
        ts.tapCount = 0;
        setTouchHandledFlags(ts, true, ts.sleepHandled);
        Serial.println("[TOUCH] Top Held 1.0s -> Listen / Hold Action!");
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

    // Directional Gazing: Eyes look up towards the touched head sensor
    if (!ts.sleepHandled && !busyProcessing && !inCircadianSleep && !manualSleep) {
      if (touchT.state) {
        gazeTgtY = -6.0f;
      }
    }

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

    // Gentle blip cue when normal Top hold crosses TOUCH_HOLD_TOP_MS (Listen)
    if (ts.pin == PIN_TOUCH_TOP && !s_sleepHoldArmed &&
        !(isKiwiHungry() || isKiwiAngry()) &&
        held >= TOUCH_HOLD_TOP_MS && !ts.holdHandled && !ts.sleepHandled &&
        !s_topHoldCuePlayed && !busyProcessing && !inCircadianSleep &&
        !manualSleep && !sleepyFallAsleepIsActive()) {
      s_topHoldCuePlayed = true;
      soundTouchBlip();
      updateTonePlayer();
    }

    // Sleep Mode Toggle:
    // - Awake: Single tap, then Tap & Hold 5s (SLEEP_HOLD_MS) -> Sleep
    // - Asleep: Hold 2s -> Wake up
    bool isAsleepHold =
        (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
    uint32_t sleepHoldRequired = isAsleepHold ? 2000 : SLEEP_HOLD_MS;
    bool sleepGestureAllowed = isAsleepHold || s_sleepHoldArmed;
    if (ts.pin == PIN_TOUCH_TOP && sleepGestureAllowed &&
        held >= sleepHoldRequired && !ts.sleepHandled && !busyProcessing) {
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
  updateOneTouch(touchT, millis());
  checkPendingMultiTap(touchT, millis());
  s_inUpdateTouch = wasInUpdate;

  if (!s_inUpdateTouch && s_pendingTickle) {
    s_pendingTickle = false;
    triggerTickleMode();
  }
}
