#include "hardware/touch/TouchController.h"
#include "ai/shared/AiService.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/AppConfig.h"
#include "config/BehaviorConfig.h"
#include "config/ConfigManager.h"
#include "face/screens/BootWakeAnim.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/screens/FaceScreens.h"
#include "face/emotions/FaceExpressions.h"
#include "face/emotions/MoodState.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/SleepyWakeAnim.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "ai/stt/AiSttService.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchGestureLogic.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/MusicStreamService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include <WiFi.h>
#include <atomic>
#include <esp_sleep.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

// Single-writer invariant: all TouchSensor and s_gestureState mutations happen on
// Core 1 (initTouch, updateTouch, resyncTouch). Core 0 (FaceRenderer) only reads
// a snapshot via getTopTouchHoldProgress() under s_touchMux.
TouchSensor touchT = {PIN_TOUCH_TOP, false, false, 0, 0,
                      false,         false, false, 0, 0};
TouchSensor touchL = {PIN_TOUCH_LEFT, false, false, 0, 0,
                      false,          false, false, 0, 0};
TouchSensor touchR = {PIN_TOUCH_RIGHT, false, false, 0, 0,
                      false,           false, false, 0, 0};
static portMUX_TYPE s_touchMux = portMUX_INITIALIZER_UNLOCKED;
static TouchGestureState s_gestureState;
static TouchGestureState s_leftGestureState;
static TouchGestureState s_rightGestureState;

// Close-proximity crosstalk & swipe/tickle tracking (Core 1 only)
static constexpr uint32_t kNeighborGuardMs = 90UL;
static constexpr uint32_t kSwipeWindowMs = 1800UL;
static constexpr uint32_t kSwipeCooldownMs = 3000UL;
static constexpr uint32_t kVolHoldStartMs = 800UL;
static constexpr uint32_t kVolHoldRepeatMs = 180UL;

struct SwipeHit {
  uint8_t pin;
  uint32_t atMs;
};
static SwipeHit s_swipeBuf[10];
static uint8_t s_swipeCount = 0;
static uint32_t s_lastSwipeTickleAt = 0;
static uint8_t s_lastReleasedPin = 0;
static uint32_t s_lastReleasedAt = 0;

static bool s_leftPrevRawSwipe = false;
static uint32_t s_leftSwipeEdgeAt = 0;
static bool s_rightPrevRawSwipe = false;
static uint32_t s_rightSwipeEdgeAt = 0;
static bool s_topPrevRawSwipe = false;
static uint32_t s_topSwipeEdgeAt = 0;

// Simultaneous Left+Right mute gesture state (Core 1 only)
static constexpr uint32_t kMuteSyncWindowMs = 250UL;
static constexpr uint32_t kMuteHoldMinMs = 1000UL;
static uint32_t s_muteLeftDownAt = 0;
static uint32_t s_muteRightDownAt = 0;
static bool s_muteHoldLatched = false;

// Music playback touch state (Core 1 only): Left=Vol-, Right=Vol+, Center hold 1s=Stop
static constexpr uint32_t kMusicStopHoldMs = 1000UL;
static uint32_t s_musicTopDownAt = 0;
static bool s_musicStopHoldLatched = false;

static void clearAllPendingTaps() {
  portENTER_CRITICAL(&s_touchMux);
  s_gestureState.tapCount = 0;
  s_gestureState.pentaSeqValid = false;
  s_leftGestureState.tapCount = 0;
  s_leftGestureState.pentaSeqValid = false;
  s_rightGestureState.tapCount = 0;
  s_rightGestureState.pentaSeqValid = false;
  touchT.tapCount = 0;
  touchL.tapCount = 0;
  touchR.tapCount = 0;
  portEXIT_CRITICAL(&s_touchMux);
}

static bool recordSwipeEdgeAndCheck(uint8_t pin, uint32_t now) {
  if (s_swipeCount > 0 && s_swipeBuf[s_swipeCount - 1].pin == pin) {
    return false;
  }
  // Drop entries outside the sliding window
  uint8_t keep = 0;
  for (uint8_t i = 0; i < s_swipeCount; i++) {
    if ((uint32_t)(now - s_swipeBuf[i].atMs) <= kSwipeWindowMs) {
      s_swipeBuf[keep++] = s_swipeBuf[i];
    }
  }
  s_swipeCount = keep;
  if (s_swipeCount < 10) {
    s_swipeBuf[s_swipeCount++] = {pin, now};
  } else {
    for (uint8_t i = 1; i < 10; i++)
      s_swipeBuf[i - 1] = s_swipeBuf[i];
    s_swipeBuf[9] = {pin, now};
  }
  uint8_t cntL = 0, cntC = 0, cntR = 0;
  for (uint8_t i = 0; i < s_swipeCount; i++) {
    if (s_swipeBuf[i].pin == PIN_TOUCH_LEFT)
      cntL++;
    else if (s_swipeBuf[i].pin == PIN_TOUCH_TOP)
      cntC++;
    else if (s_swipeBuf[i].pin == PIN_TOUCH_RIGHT)
      cntR++;
  }
  int distinct = (cntL > 0 ? 1 : 0) + (cntC > 0 ? 1 : 0) + (cntR > 0 ? 1 : 0);
  // Require sustained 2-3x random tapping across sensors (never a single slide)
  bool multiPassAll3 = (cntL >= 2 && cntC >= 2 && cntR >= 2);
  bool rapidZigZag = (distinct >= 2 && s_swipeCount >= 7);
  if ((multiPassAll3 || rapidZigZag) &&
      (uint32_t)(now - s_lastSwipeTickleAt) >= kSwipeCooldownMs) {
    s_swipeCount = 0;
    s_lastSwipeTickleAt = now;
    return true;
  }
  return false;
}

void triggerPetReaction();
void triggerTickleMode();

// ---------- Tickle / Gudgudi Tracking & Offloaded Worker ----------
uint32_t lastTickleTriggeredAt = 0;
static std::atomic<bool> s_inTickleSpeech{false};
static std::atomic<bool> s_ticklePending{false};
static QueueHandle_t s_tickleQueue = nullptr;
static TaskHandle_t s_tickleTaskHandle = nullptr;

// H20: Lightweight IRAM edge-latch queue so brief taps during busy loops are never lost
static constexpr uint8_t kTouchEdgeCap = 8;
struct TouchEdgeEvent {
  uint8_t level;
  uint32_t atMs;
};
static volatile TouchEdgeEvent s_touchEdgeBuf[kTouchEdgeCap];
static volatile uint8_t s_touchEdgeHead = 0;
static volatile uint8_t s_touchEdgeTail = 0;
static volatile uint32_t s_touchEdgeOverflows = 0;

static volatile uint32_t s_lastIsrEdgeAtMs = 0;

static void IRAM_ATTR onTouchTopEdgeIsr() {
  uint32_t nowMs = (uint32_t)(esp_timer_get_time() / 1000ULL);
  portENTER_CRITICAL_ISR(&s_touchMux);
  // Drop rapid bounce glitches (<8ms) so the 8-slot ring does not overflow
  if ((uint32_t)(nowMs - s_lastIsrEdgeAtMs) >= 8U) {
    s_lastIsrEdgeAtMs = nowMs;
    uint8_t next = (uint8_t)((s_touchEdgeHead + 1U) % kTouchEdgeCap);
    if (next == s_touchEdgeTail) {
      s_touchEdgeOverflows = s_touchEdgeOverflows + 1U;
    } else {
      s_touchEdgeBuf[s_touchEdgeHead].level = (uint8_t)digitalRead(PIN_TOUCH_TOP);
      s_touchEdgeBuf[s_touchEdgeHead].atMs = nowMs;
      s_touchEdgeHead = next;
    }
  }
  portEXIT_CRITICAL_ISR(&s_touchMux);
}

static void tickleWorkerTask(void *params) {
  (void)params;
  uint8_t sig = 0;
  bool loggedHwm = false;
  for (;;) {
    if (xQueueReceive(s_tickleQueue, &sig, pdMS_TO_TICKS(500)) == pdTRUE) {
      // H23 (sole owner): worker claims and releases both busyProcessing and s_inTickleSpeech
      bool expectedBusy = false;
      if (!busyProcessing.compare_exchange_strong(expectedBusy, true,
                                                  std::memory_order_acq_rel)) {
        Serial.println("[TICKLE] Skipped, another turn is active");
      } else {
        bool expectedTickle = false;
        if (s_inTickleSpeech.compare_exchange_strong(expectedTickle, true,
                                                     std::memory_order_acq_rel)) {
          triggerTickleMode();
          s_inTickleSpeech.store(false, std::memory_order_release);
        }
        busyProcessing.store(false, std::memory_order_release);
      }
      if (!loggedHwm) {
        loggedHwm = true;
        Serial.printf("[TICKLE] Worker stack high-water mark: %u bytes free\n",
                      (unsigned)(uxTaskGetStackHighWaterMark(nullptr) *
                                 sizeof(StackType_t)));
      }
      s_ticklePending.store(false, std::memory_order_release);
    }
  }
}

static void requestTickleMode() {
  if (s_inTickleSpeech.load()) {
    return;
  }
  if (busyProcessing.load()) {
    Serial.println("[TICKLE] Skipped, another turn is active");
    return;
  }
  if (!s_tickleQueue || !s_tickleTaskHandle) {
    // Worker unavailable: never block touch loop with synchronous LLM/TTS
    setEmotion(EMOTION_LAUGHING);
    soundPetGiggle();
    moodOnPet(1.2f);
    return;
  }
  bool expected = false;
  if (!s_ticklePending.compare_exchange_strong(expected, true,
                                              std::memory_order_acq_rel)) {
    return;
  }
  uint8_t sig = 1;
  if (xQueueSend(s_tickleQueue, &sig, 0) != pdTRUE) {
    // Queue length is 1: drop duplicate request cleanly
    s_ticklePending.store(false, std::memory_order_release);
  }
}

static inline void setTouchHandledFlags(TouchSensor &ts, bool holdVal,
                                        bool sleepVal) {
  portENTER_CRITICAL(&s_touchMux);
  ts.holdHandled = holdVal;
  ts.sleepHandled = sleepVal;
  s_gestureState.holdHandled = holdVal;
  s_gestureState.sleepHandled = sleepVal;
  s_gestureState.sleepReadyHandled = sleepVal;
  s_gestureState.powerHandled = sleepVal;
  portEXIT_CRITICAL(&s_touchMux);
}

static inline void syncSensorFromGestureLocked(TouchSensor &ts,
                                               const TouchGestureState &gs) {
  ts.state = gs.state;
  ts.lastRaw = gs.lastRaw;
  ts.changedAt = gs.changedAt;
  ts.startedAt = gs.startedAt;
  ts.lastReleaseAt = gs.lastReleaseAt;
  ts.tapCount = gs.tapCount;
  ts.holdHandled = gs.holdHandled;
  ts.sleepHandled = gs.sleepHandled;
}

bool isTickleActive() { return s_inTickleSpeech.load(); }

float getTopTouchHoldProgress() {
  portENTER_CRITICAL(&s_touchMux);
  bool tState = touchT.state;
  uint32_t tStarted = touchT.startedAt;
  bool tHold = touchT.holdHandled;
  bool tSleep = touchT.sleepHandled;
  bool sleepArm = s_gestureState.sleepHoldArmed;
  portEXIT_CRITICAL(&s_touchMux);

  if (!tState || busyProcessing || inCircadianSleep || manualSleep ||
      sleepyFallAsleepIsActive() || sleepyWakeIsActive()) {
    return 0.0f;
  }
  uint32_t held = millis() - tStarted;
  if (tSleep)
    return 0.0f;
  if ((isKiwiHungry() || isKiwiAngry()) && !tHold && !sleepArm) {
    if (held < TOUCH_HUNGER_BAR_START_MS)
      return 0.0f;
    if (held >= TOUCH_HUNGER_HOLD_MS)
      return 1.0f;
    return (float)(held - TOUCH_HUNGER_BAR_START_MS) /
           (float)(TOUCH_HUNGER_HOLD_MS - TOUCH_HUNGER_BAR_START_MS);
  }
  if (held < TOUCH_HOLD_CUE_START_MS)
    return 0.0f;
  if (sleepArm) {
    float p = (float)(held - TOUCH_HOLD_CUE_START_MS) /
              (float)(POWER_OFF_HOLD_MS - TOUCH_HOLD_CUE_START_MS);
    return (p > 1.0f) ? 1.0f : p;
  }
  if (tHold)
    return 0.0f;
  if (held >= TOUCH_HOLD_TOP_MS)
    return 1.0f;
  return (float)(held - TOUCH_HOLD_CUE_START_MS) /
         (float)(TOUCH_HOLD_TOP_MS - TOUCH_HOLD_CUE_START_MS);
}

void triggerTickleMode() {
  // Caller (tickleWorkerTask) exclusively owns busyProcessing and s_inTickleSpeech
  cancelRequest = false;
  startRecording = false;
  lastTickleTriggeredAt = millis();
  lastUserInteractionAt = millis();
  Serial.println("[TICKLE] Triggering Gudgudi mode!");
  setEmotion(EMOTION_LAUGHING);
  moodOnPet(1.3f);
  soundPetGiggle();

  static const char *const tickleReplies[] = {
      "Arey arey pet me gudgudi ho rahi hai, chhodo mujhe!",
      "Haha bas karo bhai, pet pe bohot ticklish hoon main!",
      "Hehe haha! Pet me itni tez gudgudi mat karo!",
      "Hihihi ruk jao, hasi nahi ruk rahi meri!",
      "Arey yaar, pet pe haath lagate hi gudgudi chhoot jati hai!",
      "Haha stop! Main hass hass ke gir jaunga!",
      "Ohoho itni gudgudi! Tum bhi na bade shaitaan ho!",
      "Hehe bas bas, ab main bhi tumhe gudgudi karunga!",
      "Haha pet pakad liya maine, aur mat chhedo!",
      "Arey baap re, itni fast gudgudi kaun karta hai!",
      "Hihi mujhe saans lene do, hasi control nahi ho rahi!",
      "Hehe pet pe tickle attack! Surrender karta hoon main!",
      "Haha ye kya tha, ekdum se gudgudi chalu kar di!",
      "Arey chhodo na, pet ke paas bohot zyada ticklish lagta hai!",
      "Hehehe! Tumhara haath lagte hi hasi aa jati hai!",
      "Haha bas ek second break do, bohot hassa diya tumne!",
      "Oho tickle monster aa gaya! Bachao koi mujhe!",
      "Hehe hasi ke maare aankhon me aansu aa gaye!"};
  constexpr size_t kTickleReplyCount =
      sizeof(tickleReplies) / sizeof(tickleReplies[0]);

  if (speakerVolume <= 0 || audioIsMuted()) {
    Serial.println("[TICKLE] Muted/vol=0 -> silent laughing face only (skipping LLM/TTS)");
    return;
  }

  String reply;
  // Use LLM only occasionally (1 in 4) to save latency & API cost
  if (WiFi.status() == WL_CONNECTED && !cancelRequest && random(0, 4) == 0) {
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
    if (isGnaniTtsSelected()) {
      static const char *const tickleRepliesHi[] = {
          "अरे अरे पेट में गुदगुदी हो रही है, छोड़ो मुझे!",
          "हाहा बस करो भाई, पेट पर बहुत गुदगुदी होती है!",
          "हिहिहि रुक जाओ, हँसी नहीं रुक रही मेरी!",
          "अरे यार, हाथ लगाते ही गुदगुदी छूट जाती है!",
          "हाहा रुक जाओ, मैं हँस हँस के गिर जाऊँगा!",
          "ओहोहो इतनी गुदगुदी! तुम भी ना बड़े शैतान हो!"};
      constexpr size_t kTickleHiCount =
          sizeof(tickleRepliesHi) / sizeof(tickleRepliesHi[0]);
      reply = tickleRepliesHi[random(0, (long)kTickleHiCount)];
    } else {
      reply = tickleReplies[random(0, (long)kTickleReplyCount)];
    }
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
}

bool armTouchDeepSleepWakeup() {
  if (digitalRead(PIN_TOUCH_TOP) == LOW) {
#if defined(ESP_GPIO_WAKEUP_GPIO_HIGH)
    esp_deep_sleep_enable_gpio_wakeup(1ULL << PIN_TOUCH_TOP,
                                      ESP_GPIO_WAKEUP_GPIO_HIGH);
#else
    esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_TOUCH_TOP, 1);
#endif
    return true;
  }
  Serial.println("[TOUCH] WARN: Top pin HIGH; deep-sleep GPIO wakeup deferred");
  return false;
}

void initTouch() {
  pinMode(PIN_TOUCH_TOP, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH_LEFT, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH_RIGHT, INPUT_PULLDOWN);
  touchL.armed = true;
  touchR.armed = true;
  attachInterrupt(digitalPinToInterrupt(PIN_TOUCH_TOP), onTouchTopEdgeIsr,
                  CHANGE);
  armTouchDeepSleepWakeup();
  if (!s_tickleQueue) {
    s_tickleQueue = xQueueCreate(1, sizeof(uint8_t));
  }
  if (s_tickleQueue && !s_tickleTaskHandle) {
    // H23: 16384-byte stack provides headroom above ARDUINO_LOOP_STACK_SIZE for askLLM/speakText
    xTaskCreatePinnedToCore(tickleWorkerTask, "tickle_task", 16384, nullptr, 1,
                            &s_tickleTaskHandle, 1);
  }
  touchT.armed = true;
  resyncTouch();
  if (!touchLeftEnabled || !touchRightEnabled) {
    Serial.println("[TOUCH] Mute gesture disabled (side sensor off)");
  }
}

static void resyncOneTouch(TouchSensor &ts, TouchGestureState &gs, uint32_t now) {
  bool raw = (digitalRead(ts.pin) != 0);
  portENTER_CRITICAL(&s_touchMux);
  gs = TouchGestureState{};
  gs.lastRaw = raw;
  gs.state = raw;
  gs.holdHandled = raw;
  gs.sleepHandled = raw;
  gs.sleepReadyHandled = raw;
  gs.powerHandled = raw;
  gs.changedAt = now;
  gs.startedAt = raw ? now : 0;
  syncSensorFromGestureLocked(ts, gs);
  portEXIT_CRITICAL(&s_touchMux);
}

void resyncTouch() {
  uint32_t now = millis();
  portENTER_CRITICAL(&s_touchMux);
  // Drop stale pre-resync ISR edges so closed games/menus never leak a tap
  s_touchEdgeTail = s_touchEdgeHead;
  s_touchEdgeOverflows = 0;
  portEXIT_CRITICAL(&s_touchMux);

  resyncOneTouch(touchT, s_gestureState, now);
  resyncOneTouch(touchL, s_leftGestureState, now);
  resyncOneTouch(touchR, s_rightGestureState, now);

  portENTER_CRITICAL(&s_touchMux);
  s_muteLeftDownAt = 0;
  s_muteRightDownAt = 0;
  s_muteHoldLatched = false;
  s_musicTopDownAt = 0;
  s_musicStopHoldLatched = false;
  s_swipeCount = 0;
  s_lastReleasedPin = 0;
  s_lastReleasedAt = 0;
  portEXIT_CRITICAL(&s_touchMux);
}

TouchAction getSingleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopTap;
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftTap;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightTap;
  return TOUCH_ACT_NONE;
}

TouchAction getDoubleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopDbl;
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftDbl;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightDbl;
  return TOUCH_ACT_NONE;
}

TouchAction getTripleTapAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopTpl;
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftTpl;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightTpl;
  return TOUCH_ACT_NONE;
}

static TouchAction getHoldAction(uint8_t pin) {
  if (pin == PIN_TOUCH_TOP)
    return touchActTopHold;
  if (pin == PIN_TOUCH_LEFT)
    return touchActLeftHold;
  if (pin == PIN_TOUCH_RIGHT)
    return touchActRightHold;
  return TOUCH_ACT_NONE;
}

static std::atomic<uint32_t> s_pendingSkinSaveAt{0};

void executeTouchAction(TouchAction act, uint8_t pin) {
  powerNotifyActivity();
  if (!bootWakeDone()) {
    return;
  }
  uint32_t now = millis();
  lastUserInteractionAt = now;
  moodOnTouch(0.5f);

  if (isReminderRinging()) {
    Serial.println("[TOUCH] Action -> Snoozing Reminder (+5m)");
    snoozeReminder(300);
    return;
  }
  if (isRobotTimerRinging()) {
    Serial.println("[TOUCH] Action -> Snoozing Timer Alarm (+5m)");
    snoozeRobotTimer(300);
    return;
  }

  if (sleepyWakeIsActive()) {
    sleepyWakeCancel();
    wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
    soundWakeBell();
    Serial.println(
        "[TOUCH] Second tap during sleepy wake -> Full Wake-up (Happy)");
    return;
  }

  if (sleepyFallAsleepIsActive() || inCircadianSleep || manualSleep) {
    // Sleep wake is hold-only; ignore short taps completely.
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
    if (showClockScreen || showWeatherScreen) {
      showClockScreen = false;
      showWeatherScreen = false;
      updateDisplayBrightnessMode();
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      soundTouchBlip();
      Serial.println(
          "[TOUCH] Screen active (Clock/Weather) -> Dismissed by touch action!");
      return;
    }
  }

  // Feeding Kiwi works on a Top tap, or any sensor mapped to LISTEN/PET when hungry
  // (side utility actions like CLOCK/WEATHER/CAMEO/VOL keep working)
  if (isKiwiHungry() && !busyProcessing && !startRecording &&
      !isSpeechPlaying() &&
      (pin == PIN_TOUCH_TOP || act == TOUCH_ACT_LISTEN ||
       act == TOUCH_ACT_PET)) {
    Serial.printf("[TOUCH] Pin %d tap while hungry -> Feed Kiwi!\n", (int)pin);
    feedKiwi();
    return;
  }

  switch (act) {
  case TOUCH_ACT_LISTEN: {
    if (isKiwiAngry()) {
      handleAngryRejection();
      return;
    }
    static uint32_t listenStartedAt = 0;

    if (busyProcessing || startRecording || isSpeechPlaying() ||
        currentEmotion == EMOTION_SPEAKING) {
      if ((isSpeechPlaying() || currentEmotion == EMOTION_SPEAKING) &&
          !startRecording) {
        Serial.printf(
            "[TOUCH] Barge-in (pin %d) during TTS -> Abort speech & listen!\n",
            pin);
        listenStartedAt = millis();
        cancelRequest = true;
        toneStop();
        spkAbortSpeech();
        preWakeReset();
        // STT TLS is never prewarmed (capture-first records to PSRAM before upload).
        startRecording = true;
        setEmotion(EMOTION_LISTENING);
        robotStateDesc = "Listening...";
        return;
      }
      if (millis() - listenStartedAt > TOUCH_LISTEN_BOUNCE_MS) {
        Serial.printf(
            "[TOUCH] Action LISTEN (pin %d) -> Cancel current request / listening\n",
            pin);
        cancelRequest = true;
        startRecording = false;
        toneStop();
        spkAbortSpeech();
        setEmotion(EMOTION_IDLE);
      } else {
        Serial.println("[TOUCH] Action LISTEN -> Ignored cancel bounce (<600ms "
                       "since start)");
      }
      return;
    } else {
      Serial.println("[TOUCH] Action LISTEN -> Enter Listening Mode!");
      listenStartedAt = millis();
      setEmotion(EMOTION_LISTENING);
      preWakeReset();
      // STT TLS is never prewarmed (capture-first records to PSRAM before upload).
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
      if (!stateLock.locked())
        break;
      nextSkin = (int)nextEyeSkin(currentEyeSkin.load());
      currentEyeSkin = (EyeSkin)nextSkin;
    }
    soundCoin();
    uint32_t saveAt = now + 3000UL;
    s_pendingSkinSaveAt.store(saveAt == 0 ? 1 : saveAt);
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
    requestTickleMode();
    break;

  case TOUCH_ACT_VOL_UP: {
    if (speakerVolume >= 100) {
      triggerVolumeOverlay(100, +1);
      break;
    }
    speakerVolume = min(100, speakerVolume + 10);
    soundVolUp();
    triggerVolumeOverlay(speakerVolume, +1);
    // H19: defer NVS write by 3s to prevent flash wear/hitch during hold-repeat
    uint32_t saveAt = millis() + 3000UL;
    s_pendingSkinSaveAt.store(saveAt == 0 ? 1 : saveAt);
    Serial.printf("[TOUCH] Action VOL_UP -> %d%%\n", speakerVolume);
    break;
  }

  case TOUCH_ACT_VOL_DOWN: {
    if (speakerVolume <= 0) {
      triggerVolumeOverlay(0, -1);
      break;
    }
    speakerVolume = max(0, speakerVolume - 10);
    soundVolDown();
    triggerVolumeOverlay(speakerVolume, -1);
    // H19: defer NVS write by 3s to prevent flash wear/hitch during hold-repeat
    uint32_t saveAt = millis() + 3000UL;
    s_pendingSkinSaveAt.store(saveAt == 0 ? 1 : saveAt);
    Serial.printf("[TOUCH] Action VOL_DOWN -> %d%%\n", speakerVolume);
    break;
  }

  case TOUCH_ACT_CAMEO: {
    static const IdleCameoType kTouchCameos[] = {
        CAMEO_CHAI,  CAMEO_COOKIE, CAMEO_SNEEZE,  CAMEO_BUBBLE,
        CAMEO_BOOK,  CAMEO_LOFI,   CAMEO_STRETCH, CAMEO_WHISTLE};
    constexpr size_t kNumTouchCameos =
        sizeof(kTouchCameos) / sizeof(kTouchCameos[0]);
    static size_t s_touchCameoIdx = 0;
    IdleCameoType t = kTouchCameos[s_touchCameoIdx % kNumTouchCameos];
    s_touchCameoIdx = (s_touchCameoIdx + 1) % kNumTouchCameos;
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
      soundDismiss();
      setEmotion(EMOTION_IDLE);
    } else if (showClockScreen) {
      showClockScreen = false;
      updateDisplayBrightnessMode();
    } else if (showWeatherScreen) {
      showWeatherScreen = false;
      updateDisplayBrightnessMode();
    } else if (currentEmotion != EMOTION_IDLE && !busyProcessing) {
      setEmotion(EMOTION_IDLE);
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
      soundDismiss();
    } else if (!busyProcessing) {
      FaceStateGuard stateLock;
      if (stateLock.locked()) {
        gazeTgtX = 0;
        gazeTgtY = -6.0f;
        gazeLockUntil = now + 2500;
        faceTgt.gazeLock = false;
      }
    }
    break;

  case TOUCH_ACT_LOOK_LEFT:
    if (!busyProcessing) {
      FaceStateGuard stateLock;
      if (stateLock.locked()) {
        gazeTgtX = -12.0f;
        gazeTgtY = 0.0f;
        gazeLockUntil = now + 2200UL;
        faceTgt.gazeLock = false;
      }
      if (touchFeedbackSound) {
        soundTouchBlip();
      }
      Serial.println("[TOUCH] Action LOOK_LEFT -> Gaze left");
    }
    break;

  case TOUCH_ACT_LOOK_RIGHT:
    if (!busyProcessing) {
      FaceStateGuard stateLock;
      if (stateLock.locked()) {
        gazeTgtX = 12.0f;
        gazeTgtY = 0.0f;
        gazeLockUntil = now + 2200UL;
        faceTgt.gazeLock = false;
      }
      if (touchFeedbackSound) {
        soundTouchBlip();
      }
      Serial.println("[TOUCH] Action LOOK_RIGHT -> Gaze right");
    }
    break;

  case TOUCH_ACT_GAMES:
    if (!busyProcessing && !isReminderRinging() && !isRobotTimerRinging() &&
        !inCircadianSleep && !manualSleep) {
      gamesOpenMenu();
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
    } else if (!busyProcessing && !s_inTickleSpeech.load() &&
               !isSpeechPlaying()) {
      requestTickleMode();
    }
    return;
  }

  if (taps == 3) {
    if (apMode) {
      Serial.println("[TOUCH] Top TRIPLE TAP in AP mode -> Show Wi-Fi QR!");
      showApQrScreen(30000UL);
      return;
    }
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
    TouchAction dblAct = getDoubleTapAction(PIN_TOUCH_TOP);
    bool dblOverridable = (dblAct == TOUCH_ACT_NONE || dblAct == TOUCH_ACT_PET ||
                           dblAct == TOUCH_ACT_LISTEN);
    if (isKiwiHungry() && dblOverridable) {
      Serial.println("[TOUCH] Top DOUBLE TAP while hungry -> Feed Kiwi!");
      robotStateDesc = "Hungry! 2x/Hold: Feed";
      feedKiwi();
      return;
    }
    if (isKiwiAngry() && dblOverridable) {
      Serial.println("[TOUCH] Top DOUBLE TAP while angry -> Reconcile Kiwi!");
      robotStateDesc = "Angry! 2x/Hold: Calm";
      reconcileKiwi();
      return;
    }
    Serial.printf("[TOUCH] Top DOUBLE TAP confirmed (act=%d)\n", (int)dblAct);
    executeTouchAction((dblAct != TOUCH_ACT_NONE) ? dblAct : getSingleTapAction(PIN_TOUCH_TOP),
                       PIN_TOUCH_TOP);
    return;
  }

  Serial.printf("[TOUCH] Pin %d SINGLE TAP confirmed\n", PIN_TOUCH_TOP);
  executeTouchAction(getSingleTapAction(PIN_TOUCH_TOP), PIN_TOUCH_TOP);
}

static void updateOneTouch(TouchSensor &ts, uint32_t now, int rawOverride = -1) {
  bool bootReady = (bootCompleted.load() && bootWakeDone());
  if (!bootReady && now < TOUCH_BOOT_FALLBACK_MS)
    return;

  bool raw = (rawOverride >= 0) ? (rawOverride != 0) : (digitalRead(ts.pin) != 0);
  uint32_t deb = (touchDebounceMs >= (int)TOUCH_DEBOUNCE)
                     ? (uint32_t)touchDebounceMs
                     : TOUCH_DEBOUNCE;
  uint32_t tapWin =
      (touchDoubleTapWindowMs >= (int)TOUCH_DOUBLE_TAP_MIN_MS &&
       touchDoubleTapWindowMs <= (int)TOUCH_DOUBLE_TAP_MAX_MS)
          ? (uint32_t)touchDoubleTapWindowMs
          : DEFAULT_DOUBLE_TAP_WINDOW_MS;

  bool isAsleep =
      (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
  bool isHungryOrAngry =
      !gamesIsActive() && (isKiwiHungry() || isKiwiAngry());
  bool isBusyOrOutputting =
      (busyProcessing || startRecording || isSpeechPlaying() ||
       currentEmotion == EMOTION_SPEAKING);

  TouchGestureInput in;
  in.raw = raw;
  in.nowMs = now;
  in.debounceMs = deb;
  in.doubleTapWindowMs = tapWin;
  in.holdTopMs = TOUCH_HOLD_TOP_MS;
  in.hungerHoldMs = TOUCH_HUNGER_HOLD_MS;
  in.sleepHoldMs = SLEEP_HOLD_MS;
  in.powerOffHoldMs = POWER_OFF_HOLD_MS;
  in.sleepWakeHoldMs = TOUCH_SLEEP_WAKE_HOLD_MS;
  in.tapCountResetMs = TOUCH_TAP_COUNT_RESET_MS;
  in.busyDismissMinMs = TOUCH_BUSY_DISMISS_MIN_MS;
  in.holdRepeatMs = (touchActTopHold == TOUCH_ACT_VOL_UP ||
                     touchActTopHold == TOUCH_ACT_VOL_DOWN)
                        ? 260
                        : 0;
  in.isAsleep = isAsleep;
  in.isHungryOrAngry = isHungryOrAngry;
  in.isBusyOrOutputting = isBusyOrOutputting;
  in.isAlarmRinging = (isReminderRinging() || isRobotTimerRinging());
  in.bootReady = bootWakeDone();
  in.pentaTapEnabled = (!gamesIsActive() && !isAsleep && !isBusyOrOutputting &&
                        !showClockScreen && !showWeatherScreen &&
                        !isReminderRinging() &&
                        !isRobotTimerRinging());

  TouchGestureOutput out;
  bool sleepHandledSnapshot = false;
  portENTER_CRITICAL(&s_touchMux);
  touchGestureStep(s_gestureState, in, out);
  syncSensorFromGestureLocked(ts, s_gestureState);
  sleepHandledSnapshot = ts.sleepHandled;
  bool isPressedNow = ts.state;
  portEXIT_CRITICAL(&s_touchMux);

  static bool s_touchGazeApplied = false;
  static bool s_holdLedOverride = false;
  auto clearTouchHoldLed = [&]() {
    if (s_holdLedOverride) {
      s_holdLedOverride = false;
      rgbLedClearOverride();
    }
  };

  if (out.ignoredBusyShortPress) {
    Serial.printf("[TOUCH] Ignored short press while busy: %lu ms\n",
                  (unsigned long)out.heldMs);
    return;
  }

  // Handle debounced press side-effects outside s_touchMux
  if (out.event == GESTURE_PRESS) {
    powerNotifyActivity();
    returnIdleAt = 0;
    if (bootInfoUntil > 0) {
      bootInfoUntil = 0;
    }
    if (gamesIsActive() && !isReminderRinging() && !isRobotTimerRinging()) {
      gamesHandlePress(now);
      return;
    }
    Serial.printf("[TOUCH] Pin %d PRESSED (feedback=%d, busy=%d)\n", ts.pin,
                  touchFeedbackSound, (int)(bool)busyProcessing);

    if (isReminderRinging() || isRobotTimerRinging()) {
      // Wait for tap (+5m snooze) or hold 1s (dismiss)
      return;
    }

    static uint32_t lastTouchBlipAt = 0;
    if (!inCircadianSleep && !manualSleep) {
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
    return;
  }

  if (gamesIsActive() && !isReminderRinging() && !isRobotTimerRinging() &&
      (out.event == GESTURE_RELEASE || out.event == GESTURE_QUAD_TAP ||
       out.event == GESTURE_PENTA_TAP || out.event == GESTURE_HOLD_LISTEN ||
       out.event == GESTURE_BARGE_IN_OR_BUSY_TAP ||
       out.event == GESTURE_ASLEEP_TAP)) {
    if (!isPressedNow) {
      gamesHandleRelease(now);
    }
    return;
  }

  if (out.event == GESTURE_RELEASE || out.event == GESTURE_ASLEEP_TAP ||
      out.event == GESTURE_BARGE_IN_OR_BUSY_TAP ||
      out.event == GESTURE_QUAD_TAP || out.event == GESTURE_PENTA_TAP ||
      out.event == GESTURE_HOLD_LISTEN) {
    clearTouchHoldLed();
    if (s_touchGazeApplied) {
      s_touchGazeApplied = false;
      gazeTgtX = 0.0f;
      gazeTgtY = 0.0f;
    }
    Serial.printf("[TOUCH] Pin %d RELEASED after %lu ms\n", ts.pin,
                  (unsigned long)out.heldMs);

    if (out.sleepHoldCancelled) {
      soundTouchBlip();
      updateTonePlayer();
      robotStateDesc = "Hold 5s for sleep";
    }
    if (out.event == GESTURE_ASLEEP_TAP) {
      executeTouchAction(TOUCH_ACT_DISMISS, ts.pin);
      return;
    }
    if (out.event == GESTURE_BARGE_IN_OR_BUSY_TAP) {
      if (isReminderRinging()) {
        snoozeReminder(300);
        return;
      }
      if (isRobotTimerRinging()) {
        snoozeRobotTimer(300);
        return;
      }
      // Do not cancel an active tickle reaction while the user keeps sliding/tickling
      if (s_inTickleSpeech.load() || s_ticklePending.load()) {
        return;
      }
      // Guard against accidental desk bump during busy processing
      if (busyProcessing && !isSpeechPlaying() && !startRecording &&
          out.heldMs < 80) {
        return;
      }
      TouchAction single = getSingleTapAction(ts.pin);
      executeTouchAction((single == TOUCH_ACT_LISTEN) ? TOUCH_ACT_LISTEN : TOUCH_ACT_DISMISS,
                         ts.pin);
      return;
    }
    if (out.event == GESTURE_PENTA_TAP) {
      Serial.println("[TOUCH] Top 5x RAPID TAP -> Games Menu!");
      gamesOpenMenu();
      return;
    }
    if (out.event == GESTURE_QUAD_TAP) {
      dispatchTopMultiTap(4);
      return;
    }
    if (out.event == GESTURE_HOLD_LISTEN) {
      if (isReminderRinging()) {
        stopReminderAlarm();
        return;
      }
      if (isRobotTimerRinging()) {
        stopRobotTimerAlarm();
        return;
      }
      Serial.println("[TOUCH] Top Held 1.0s -> Listen / Hold Action!");
      executeTouchAction(touchActTopHold, ts.pin);
      return;
    }
    return;
  }

  if (out.event == GESTURE_SINGLE_TAP || out.event == GESTURE_DOUBLE_TAP ||
      out.event == GESTURE_TRIPLE_TAP) {
    clearTouchHoldLed();
    if (isReminderRinging()) {
      snoozeReminder(300);
      return;
    }
    if (isRobotTimerRinging()) {
      snoozeRobotTimer(300);
      return;
    }
    dispatchTopMultiTap(out.tapCount);
    return;
  }

  if (out.event == GESTURE_HOLD_FEED) {
    clearTouchHoldLed();
    if (isReminderRinging()) {
      stopReminderAlarm();
      return;
    }
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      return;
    }
    if (isKiwiHungry()) {
      Serial.println("[TOUCH] Top Hold 1.2s while hungry -> Feed Kiwi!");
      feedKiwi();
    } else {
      Serial.println("[TOUCH] Top Hold 1.2s while angry -> Reconcile Kiwi!");
      reconcileKiwi();
    }
    return;
  }

  if (out.event == GESTURE_HOLD_CUE) {
    if (isReminderRinging()) {
      stopReminderAlarm();
      return;
    }
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      return;
    }
    soundTouchBlip();
    updateTonePlayer();
    return;
  }

  if (out.event == GESTURE_HOLD_REPEAT) {
    if ((touchActTopHold == TOUCH_ACT_VOL_UP && speakerVolume < 100) ||
        (touchActTopHold == TOUCH_ACT_VOL_DOWN && speakerVolume > 0)) {
      executeTouchAction(touchActTopHold, ts.pin);
    }
    return;
  }

  if (out.event == GESTURE_HOLD_SLEEP_READY) {
    if (isReminderRinging()) {
      stopReminderAlarm();
      return;
    }
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      return;
    }
    showPowerHoldScreen(POWER_UI_SLEEP_READY, nullptr, 3200);
    robotStateDesc = "Hold for Power Off";
    soundTouchBlip();
    updateTonePlayer();
    Serial.println("[POWER] Power off armed: keep holding to power off");
    return;
  }

  if (out.event == GESTURE_HOLD_POWER_OFF) {
    clearTouchHoldLed();
    if (s_touchGazeApplied) {
      s_touchGazeApplied = false;
      gazeTgtX = 0.0f;
      gazeTgtY = 0.0f;
    }
    if (!powerOffNow()) {
      showPowerHoldScreen(POWER_UI_BLOCKED, nullptr, 2500);
      resyncTouch();
    }
    return;
  }

  if (out.event == GESTURE_HOLD_SLEEP_TOGGLE) {
    clearTouchHoldLed();
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      return;
    }
    sleepyWakeCancel();
    sleepyFallAsleepCancel();
    showClockScreen = false;
    showWeatherScreen = false;
    updateDisplayBrightnessMode();
    if (!inCircadianSleep && !manualSleep && !sleepyFallAsleepIsActive()) {
      startManualSleep();
      Serial.println("[TOUCH] Held to sleep -> Kiwi is falling asleep (Z Z)");
    } else {
      wakeKiwiFromSleep(true, CIRCADIAN_TEMP_WAKE_MS, true);
      Serial.println("[TOUCH] Held to wake -> Kiwi Woke Up!");
    }
    return;
  }

  if (isPressedNow) {
    if (!sleepHandledSnapshot) {
      lastUserInteractionAt = now;
      extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
    }
    if (!sleepHandledSnapshot && !busyProcessing && !inCircadianSleep &&
        !manualSleep) {
      gazeTgtY = -6.0f;
      s_touchGazeApplied = true;
    }
    float holdProg = getTopTouchHoldProgress();
    if (holdProg > 0.01f && rgbLedIsEnabled()) {
      s_holdLedOverride = true;
      if (s_gestureState.sleepHoldArmed) {
        uint32_t heldMs = (uint32_t)(now - touchT.startedAt);
        if (heldMs < SLEEP_HOLD_MS) {
          uint8_t v = (uint8_t)(80.0f * (1.0f - holdProg));
          rgbLedSetOverride(v / 2, 0, v);
        } else {
          float p = (float)(heldMs - SLEEP_HOLD_MS) / 3000.0f;
          if (p > 1.0f)
            p = 1.0f;
          uint8_t r = (uint8_t)(60.0f + 180.0f * p);
          rgbLedSetOverride(r, 0, 0);
        }
      } else if (isHungryOrAngry) {
        uint8_t g = (uint8_t)(40.0f + 160.0f * holdProg);
        rgbLedSetOverride(g, (uint8_t)(g * 0.6f), 0);
      } else {
        uint8_t c = (uint8_t)(40.0f + 180.0f * holdProg);
        rgbLedSetOverride(0, c, c);
      }
    }
  } else {
    clearTouchHoldLed();
  }
}

static void updateSideTouch(TouchSensor &ts, TouchGestureState &gs,
                            const char *label, uint32_t now, bool rawIn) {
  bool bootReady = (bootCompleted.load() && bootWakeDone());
  if (!bootReady && now < TOUCH_BOOT_FALLBACK_MS)
    return;

  // Mutual exclusion & neighbor release guard against capacitive crosstalk
  bool otherActive = (ts.pin == PIN_TOUCH_LEFT)
                         ? (touchT.state || touchR.state)
                         : (touchT.state || touchL.state);
  bool neighborCooldown =
      (s_lastReleasedPin != 0 && s_lastReleasedPin != ts.pin &&
       (uint32_t)(now - s_lastReleasedAt) < kNeighborGuardMs);
  bool raw = rawIn;
  if (raw && !gs.state && (otherActive || neighborCooldown)) {
    raw = false;
  }

  TouchAction tapAct = getSingleTapAction(ts.pin);
  TouchAction dblAct = getDoubleTapAction(ts.pin);
  TouchAction tplAct = getTripleTapAction(ts.pin);
  TouchAction hldAct = getHoldAction(ts.pin);
  // If user mapped volume to single tap and left hold unmapped, allow hold to ramp volume too
  TouchAction effectiveHold =
      (hldAct != TOUCH_ACT_NONE)
          ? hldAct
          : ((tapAct == TOUCH_ACT_VOL_UP || tapAct == TOUCH_ACT_VOL_DOWN)
                 ? tapAct
                 : TOUCH_ACT_NONE);
  bool isVolTap = (tapAct == TOUCH_ACT_VOL_UP || tapAct == TOUCH_ACT_VOL_DOWN);
  bool hasSideMultiTap = (dblAct != TOUCH_ACT_NONE || tplAct != TOUCH_ACT_NONE);
  bool isVolHold = (effectiveHold == TOUCH_ACT_VOL_UP ||
                    effectiveHold == TOUCH_ACT_VOL_DOWN);

  int sensorDebCfg = (ts.pin == PIN_TOUCH_RIGHT) ? touchRightDebounceMs
                                                 : touchLeftDebounceMs;
  uint32_t deb = (sensorDebCfg >= (int)TOUCH_DEBOUNCE)
                     ? (uint32_t)sensorDebCfg
                     : TOUCH_DEBOUNCE;
  if (deb > TOUCH_DEBOUNCE_MAX_MS)
    deb = TOUCH_DEBOUNCE_MAX_MS;
  uint32_t tapWin =
      (touchDoubleTapWindowMs >= (int)TOUCH_DOUBLE_TAP_MIN_MS &&
       touchDoubleTapWindowMs <= (int)TOUCH_DOUBLE_TAP_MAX_MS)
          ? (uint32_t)touchDoubleTapWindowMs
          : DEFAULT_DOUBLE_TAP_WINDOW_MS;

  bool isAsleep =
      (inCircadianSleep || manualSleep || sleepyFallAsleepIsActive());
  bool isBusyOrOutputting =
      !isMusicStreaming() &&
      (busyProcessing || startRecording || isSpeechPlaying() ||
       currentEmotion == EMOTION_SPEAKING);

  TouchGestureInput in;
  in.raw = raw;
  in.nowMs = now;
  in.debounceMs = deb;
  // Side-sensor volume path bypasses the doubleTapWindowMs wait when no multi-tap is configured
  in.doubleTapWindowMs = (isVolTap && !hasSideMultiTap) ? 0UL : tapWin;
  in.holdTopMs = isVolHold ? kVolHoldStartMs : TOUCH_HOLD_TOP_MS;
  in.hungerHoldMs = 0x7FFFFFFFUL;
  in.sleepHoldMs = 0x7FFFFFFFUL;
  in.powerOffHoldMs = 0x7FFFFFFFUL;
  in.sleepWakeHoldMs = 0x7FFFFFFFUL;
  in.tapCountResetMs = TOUCH_TAP_COUNT_RESET_MS;
  in.busyDismissMinMs = TOUCH_BUSY_DISMISS_MIN_MS;
  in.holdRepeatMs = isVolHold ? kVolHoldRepeatMs : 0UL;
  in.isAsleep = false; // Left/Right never sleep or deep-sleep wake
  in.isHungryOrAngry = false;
  in.isBusyOrOutputting = isBusyOrOutputting;
  in.isAlarmRinging = (isReminderRinging() || isRobotTimerRinging());
  in.bootReady = bootWakeDone();
  in.pentaTapEnabled = false;

  TouchGestureOutput out;
  touchGestureStep(gs, in, out);
  ts.state = gs.state;
  ts.lastRaw = gs.lastRaw;
  ts.changedAt = gs.changedAt;
  ts.startedAt = gs.startedAt;
  ts.lastReleaseAt = gs.lastReleaseAt;
  ts.tapCount = gs.tapCount;
  ts.holdHandled = gs.holdHandled;

  if (isAsleep) {
    // Ignore all side-sensor actions while asleep
    return;
  }

  if (out.event == GESTURE_PRESS) {
    powerNotifyActivity();
    returnIdleAt = 0;
    if (isReminderRinging() || isRobotTimerRinging()) {
      // Wait for tap (+5m snooze) or hold 1s (dismiss)
      return;
    }
    static uint32_t lastSideTouchBlipAt = 0;
    if (!isVolTap && !isMusicStreaming() && touchFeedbackSound &&
        !busyProcessing && !isSpeechPlaying() && !isRobotTimerRinging() &&
        !isReminderRinging() && (uint32_t)(now - lastSideTouchBlipAt) >= 200UL) {
      lastSideTouchBlipAt = now;
      soundTouchBlip();
      updateTonePlayer();
    }
    return;
  }

  if (out.event == GESTURE_RELEASE || out.event == GESTURE_QUAD_TAP ||
      out.event == GESTURE_BARGE_IN_OR_BUSY_TAP ||
      out.event == GESTURE_HOLD_LISTEN) {
    s_lastReleasedPin = ts.pin;
    s_lastReleasedAt = now;
    if (out.event == GESTURE_BARGE_IN_OR_BUSY_TAP) {
      if (isReminderRinging()) {
        snoozeReminder(300);
        return;
      }
      if (isRobotTimerRinging()) {
        snoozeRobotTimer(300);
        return;
      }
      // Do not cancel an active tickle reaction while the user keeps sliding/tickling
      if (s_inTickleSpeech.load() || s_ticklePending.load()) {
        return;
      }
      if (busyProcessing && !isSpeechPlaying() && !startRecording &&
          out.heldMs < 80) {
        return;
      }
      executeTouchAction(
          (tapAct == TOUCH_ACT_LISTEN) ? TOUCH_ACT_LISTEN : TOUCH_ACT_DISMISS,
          ts.pin);
      return;
    }
    if (out.event == GESTURE_HOLD_LISTEN && effectiveHold != TOUCH_ACT_NONE) {
      if (!isVolHold) {
        Serial.printf("[TOUCH] %s HOLD (pin %d)\n", label, (int)ts.pin);
        executeTouchAction(effectiveHold, ts.pin);
      }
      return;
    }
    // Instant volume tap on release for side sensors (do not wait for doubleTapWindowMs)
    if (out.event == GESTURE_RELEASE && isVolTap && !isReminderRinging() &&
        !isRobotTimerRinging() && !in.isBusyOrOutputting && !in.isAsleep &&
        out.tapCount >= 1 && out.heldMs < in.holdTopMs) {
      bool shouldStepNow =
          (out.tapCount == 1) ||
          (out.tapCount == 2 && dblAct == TOUCH_ACT_NONE) ||
          (out.tapCount == 3 && tplAct == TOUCH_ACT_NONE);
      if (shouldStepNow) {
        Serial.printf("[TOUCH] %s VOL instant tap (pin %d, act=%d)\n", label,
                      (int)ts.pin, (int)tapAct);
        executeTouchAction(tapAct, ts.pin);
        updateTonePlayer();
      }
    }
    return;
  }

  if (out.event == GESTURE_HOLD_CUE) {
    if (isReminderRinging()) {
      stopReminderAlarm();
      return;
    }
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      return;
    }
    if (isVolHold) {
      if ((effectiveHold == TOUCH_ACT_VOL_UP && speakerVolume < 100) ||
          (effectiveHold == TOUCH_ACT_VOL_DOWN && speakerVolume > 0)) {
        Serial.printf("[TOUCH] %s VOL HOLD start (pin %d)\n", label,
                      (int)ts.pin);
      }
      executeTouchAction(effectiveHold, ts.pin);
    }
    return;
  }

  if (out.event == GESTURE_HOLD_REPEAT && isVolHold) {
    if ((effectiveHold == TOUCH_ACT_VOL_UP && speakerVolume < 100) ||
        (effectiveHold == TOUCH_ACT_VOL_DOWN && speakerVolume > 0)) {
      executeTouchAction(effectiveHold, ts.pin);
    }
    return;
  }

  if (out.event == GESTURE_SINGLE_TAP || out.event == GESTURE_DOUBLE_TAP ||
      out.event == GESTURE_TRIPLE_TAP) {
    if (isReminderRinging()) {
      snoozeReminder(300);
      return;
    }
    if (isRobotTimerRinging()) {
      snoozeRobotTimer(300);
      return;
    }
    if (out.tapCount == 3 && tplAct != TOUCH_ACT_NONE) {
      Serial.printf("[TOUCH] %s TRIPLE TAP (pin %d, act=%d)\n", label,
                    (int)ts.pin, (int)tplAct);
      executeTouchAction(tplAct, ts.pin);
    } else if (out.tapCount == 2 && dblAct != TOUCH_ACT_NONE) {
      Serial.printf("[TOUCH] %s DOUBLE TAP (pin %d, act=%d)\n", label,
                    (int)ts.pin, (int)dblAct);
      executeTouchAction(dblAct, ts.pin);
    } else if (!isVolTap) {
      Serial.printf("[TOUCH] %s SINGLE TAP (pin %d, act=%d)\n", label,
                    (int)ts.pin, (int)tapAct);
      executeTouchAction(tapAct, ts.pin);
    }
  }
}

void updateTouch() {
  static bool s_wasOtaInProgress = false;
  if (otaInProgress) {
    s_wasOtaInProgress = true;
    return;
  }
  if (s_wasOtaInProgress) {
    s_wasOtaInProgress = false;
    resyncTouch();
  }
  uint32_t skinSaveAt = s_pendingSkinSaveAt.load();
  if (skinSaveAt != 0 && (int32_t)(millis() - skinSaveAt) >= 0) {
    s_pendingSkinSaveAt.store(0);
    saveConfig();
  }
  // Check music ownership BEFORE draining ISR edge queue so music mode never
  // double-fires normal gesture state machine actions.
  bool musicOwnsTop = isMusicStreaming() && !gamesIsActive() &&
                      !inCircadianSleep && !manualSleep &&
                      !sleepyFallAsleepIsActive();

  // H20-gap: drain & consume all ISR edge events in timestamp order so busy-loop taps register
  TouchEdgeEvent pendingEdges[kTouchEdgeCap];
  uint8_t edgeCount = 0;
  uint32_t edgeOvf = 0;
  portENTER_CRITICAL(&s_touchMux);
  edgeOvf = s_touchEdgeOverflows;
  s_touchEdgeOverflows = 0;
  while (s_touchEdgeTail != s_touchEdgeHead && edgeCount < kTouchEdgeCap) {
    pendingEdges[edgeCount].level = s_touchEdgeBuf[s_touchEdgeTail].level;
    pendingEdges[edgeCount].atMs = s_touchEdgeBuf[s_touchEdgeTail].atMs;
    s_touchEdgeTail = (uint8_t)((s_touchEdgeTail + 1U) % kTouchEdgeCap);
    edgeCount++;
  }
  portEXIT_CRITICAL(&s_touchMux);
  if (edgeOvf > 0) {
    Serial.printf("[TOUCH] WARN: edge latch queue overflow=%lu\n",
                  (unsigned long)edgeOvf);
  }
  if (!musicOwnsTop) {
    for (uint8_t e = 0; e < edgeCount; e++) {
      updateOneTouch(touchT, pendingEdges[e].atMs, pendingEdges[e].level);
    }
  }
  uint32_t now = millis();
  bool rawT = (digitalRead(touchT.pin) != 0);
  bool rawL = touchLeftEnabled && (digitalRead(touchL.pin) != 0);
  bool rawR = touchRightEnabled && (digitalRead(touchR.pin) != 0);

  // Hissa 2: Simultaneous Left+Right press toggles mute (takes priority over neighbor guard)
  if (touchLeftEnabled && touchRightEnabled && !gamesIsActive() &&
      !inCircadianSleep && !manualSleep && !sleepyFallAsleepIsActive()) {
    if (rawL && s_muteLeftDownAt == 0)
      s_muteLeftDownAt = now;
    if (!rawL)
      s_muteLeftDownAt = 0;
    if (rawR && s_muteRightDownAt == 0)
      s_muteRightDownAt = now;
    if (!rawR)
      s_muteRightDownAt = 0;

    if (!rawL && !rawR) {
      s_muteHoldLatched = false;
    } else if (rawL && rawR && !s_muteHoldLatched &&
               s_muteLeftDownAt != 0 && s_muteRightDownAt != 0) {
      uint32_t startDiff =
          (s_muteLeftDownAt >= s_muteRightDownAt)
              ? (s_muteLeftDownAt - s_muteRightDownAt)
              : (s_muteRightDownAt - s_muteLeftDownAt);
      uint32_t heldL = (uint32_t)(now - s_muteLeftDownAt);
      uint32_t heldR = (uint32_t)(now - s_muteRightDownAt);
      if (startDiff <= kMuteSyncWindowMs && heldL >= kMuteHoldMinMs &&
          heldR >= kMuteHoldMinMs) {
        s_muteHoldLatched = true;
        // Cancel any pending side taps so volume does not also step
        s_leftGestureState.tapCount = 0;
        s_leftGestureState.holdHandled = true;
        s_leftGestureState.sleepHandled = true;
        s_rightGestureState.tapCount = 0;
        s_rightGestureState.holdHandled = true;
        s_rightGestureState.sleepHandled = true;
        touchL.tapCount = 0;
        touchR.tapCount = 0;
        touchL.holdHandled = true;
        touchR.holdHandled = true;
        s_swipeCount = 0;

        bool nowMuted = audioToggleMute();
        if (nowMuted) {
          Serial.println("[TOUCH] Mute on");
          triggerVolumeOverlay(0, -1);
          toneStop();
        } else {
          Serial.println("[TOUCH] Mute off");
          triggerVolumeOverlay(speakerVolume, +1);
        }
        return;
      }
    }
    if (s_muteHoldLatched) {
      return;
    }
  } else {
    s_muteLeftDownAt = 0;
    s_muteRightDownAt = 0;
    s_muteHoldLatched = false;
  }

  // Rapid multi-sensor swipe / tickle detection (works even before tap window expires)
  if (!gamesIsActive() && !inCircadianSleep && !manualSleep &&
      !sleepyFallAsleepIsActive() && !busyProcessing && !isSpeechPlaying() &&
      !startRecording && !isReminderRinging() && !isRobotTimerRinging()) {
    bool swipeTriggered = false;
    auto checkSwipeEdge = [&](uint8_t pin, bool raw, bool &prev,
                              uint32_t &edgeAt) {
      if (raw && !prev) {
        edgeAt = now;
      } else if (!raw) {
        edgeAt = 0;
      } else if (edgeAt != 0 && (uint32_t)(now - edgeAt) >= 18UL) {
        edgeAt = 0;
        if (recordSwipeEdgeAndCheck(pin, now)) {
          swipeTriggered = true;
        }
      }
      prev = raw;
    };
    checkSwipeEdge(PIN_TOUCH_LEFT, rawL, s_leftPrevRawSwipe, s_leftSwipeEdgeAt);
    checkSwipeEdge(PIN_TOUCH_TOP, rawT, s_topPrevRawSwipe, s_topSwipeEdgeAt);
    checkSwipeEdge(PIN_TOUCH_RIGHT, rawR, s_rightPrevRawSwipe,
                   s_rightSwipeEdgeAt);
    if (swipeTriggered) {
      Serial.println("[TOUCH] 3-sensor rapid swipe -> Tickle mode!");
      clearAllPendingTaps();
      requestTickleMode();
      return;
    }
  }

  // Music mode center controls: short tap toggles Pause/Resume, 1s hold stops song.
  if (musicOwnsTop) {
    uint32_t musicTapMinMs =
        (touchDebounceMs >= 40) ? (uint32_t)touchDebounceMs : 40UL;
    if (rawT) {
      if (s_musicTopDownAt == 0 && !rawL && !rawR) {
        s_musicTopDownAt = now;
      }
      if (s_musicTopDownAt != 0 && !s_musicStopHoldLatched &&
          (uint32_t)(now - s_musicTopDownAt) >= kMusicStopHoldMs) {
        s_musicStopHoldLatched = true;
        clearAllPendingTaps();
        setTouchHandledFlags(touchT, true, false);
        portENTER_CRITICAL(&s_touchMux);
        s_gestureState.state = true;
        s_gestureState.lastRaw = true;
        touchT.state = true;
        touchT.lastRaw = true;
        portEXIT_CRITICAL(&s_touchMux);
        Serial.println("[TOUCH] Music stopped (center hold 1s)");
        stopMusicStream();
        soundDismiss();
        return;
      }
    } else {
      if (s_musicTopDownAt != 0 && !s_musicStopHoldLatched) {
        uint32_t heldMs = (uint32_t)(now - s_musicTopDownAt);
        if (heldMs >= musicTapMinMs && heldMs < kMusicStopHoldMs) {
          clearAllPendingTaps();
          setTouchHandledFlags(touchT, true, false);
          if (isMusicPaused()) {
            resumeMusicStream();
            Serial.println("[TOUCH] Music resumed (center tap)");
          } else {
            pauseMusicStream();
            Serial.println("[TOUCH] Music paused (center tap)");
          }
        }
        s_lastReleasedPin = PIN_TOUCH_TOP;
        s_lastReleasedAt = now;
      }
      s_musicTopDownAt = 0;
      s_musicStopHoldLatched = false;
      portENTER_CRITICAL(&s_touchMux);
      s_gestureState.state = false;
      s_gestureState.lastRaw = false;
      touchT.state = false;
      touchT.lastRaw = false;
      portEXIT_CRITICAL(&s_touchMux);
    }
    if (s_musicStopHoldLatched) {
      return;
    }
  } else {
    s_musicTopDownAt = 0;
    s_musicStopHoldLatched = false;
  }

  // Mutual-exclusion guard on Centre when a side sensor is actively held
  if (!musicOwnsTop) {
    bool topGuard = (touchL.state || touchR.state) ||
                    (s_lastReleasedPin != 0 && s_lastReleasedPin != PIN_TOUCH_TOP &&
                     (uint32_t)(now - s_lastReleasedAt) < kNeighborGuardMs);
    bool wasTopPressed = touchT.state;
    updateOneTouch(touchT, now, (rawT && !touchT.state && topGuard) ? 0 : (rawT ? 1 : 0));
    if (wasTopPressed && !touchT.state) {
      s_lastReleasedPin = PIN_TOUCH_TOP;
      s_lastReleasedAt = now;
    }
  }

  // Left & Right multi-tap + hold-to-repeat polling (or instant GamesMenu nav)
  if (gamesMenuIsOpen()) {
    auto pollMenuSide = [&](TouchSensor &ts, TouchGestureState &gs,
                            uint32_t sensorDeb, bool isUp) {
      bool raw = (ts.pin == PIN_TOUCH_LEFT) ? rawL : rawR;
      // Only suppress fresh presses when both side sensors are held; always allow release
      if (raw && !gs.state && rawL && rawR)
        return;
      if (raw != gs.lastRaw) {
        gs.lastRaw = raw;
        gs.changedAt = now;
      }
      if ((uint32_t)(now - gs.changedAt) >= sensorDeb && raw != gs.state) {
        gs.state = raw;
        gs.holdHandled = raw;
        ts.state = raw;
        ts.lastRaw = raw;
        ts.changedAt = gs.changedAt;
        ts.holdHandled = raw;
        if (raw) {
          if (isUp) {
            gamesMenuMoveUp(now);
            Serial.println("[TOUCH] GamesMenu -> Left (UP)");
          } else {
            gamesMenuMoveDown(now);
            Serial.println("[TOUCH] GamesMenu -> Right (DOWN)");
          }
        }
      }
    };
    if (touchLeftEnabled)
      pollMenuSide(touchL, s_leftGestureState, (uint32_t)touchLeftDebounceMs, true);
    if (touchRightEnabled)
      pollMenuSide(touchR, s_rightGestureState, (uint32_t)touchRightDebounceMs, false);
  } else if (!gamesIsActive()) {
    if (touchLeftEnabled)
      updateSideTouch(touchL, s_leftGestureState, "Left", now, rawL);
    if (touchRightEnabled)
      updateSideTouch(touchR, s_rightGestureState, "Right", now, rawR);
  } else if (isMusicStreaming()) {
    // Allow side volume adjustments even while playing a game with music on
    auto pollGameSideVol = [&](TouchSensor &ts, TouchGestureState &gs,
                               uint32_t sensorDeb, TouchAction act) {
      if (act != TOUCH_ACT_VOL_UP && act != TOUCH_ACT_VOL_DOWN)
        return;
      bool raw = (ts.pin == PIN_TOUCH_LEFT) ? rawL : rawR;
      if (raw != gs.lastRaw) {
        gs.lastRaw = raw;
        gs.changedAt = now;
      }
      if ((uint32_t)(now - gs.changedAt) >= sensorDeb && raw != gs.state) {
        gs.state = raw;
        ts.state = raw;
        ts.lastRaw = raw;
        ts.changedAt = gs.changedAt;
        if (raw) {
          executeTouchAction(act, ts.pin);
          updateTonePlayer();
        }
      }
    };
    if (touchLeftEnabled)
      pollGameSideVol(touchL, s_leftGestureState, (uint32_t)touchLeftDebounceMs,
                      getSingleTapAction(PIN_TOUCH_LEFT));
    if (touchRightEnabled)
      pollGameSideVol(touchR, s_rightGestureState, (uint32_t)touchRightDebounceMs,
                      getSingleTapAction(PIN_TOUCH_RIGHT));
  }
}
