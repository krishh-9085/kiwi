#include "face/emotions/FaceExpressions.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/FaceScreens.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"

#include "face/emotions/FaceEmotionTargets.h"

FaceState faceNow, faceTgt;
std::atomic<uint32_t> emotionStartedAt{0};
std::atomic<ThinkMood> thinkMood{THINK_QUIZZICAL_RIGHT};
static std::atomic<uint32_t> s_holdFaceDeadline{0};
static std::atomic<uint32_t> s_emotionGen{1};
static std::atomic<uint8_t> s_activePrio{EMO_PRIO_IDLE_MOOD};
static std::atomic<float> s_lastAppliedIntensity{1.0f};
static std::atomic<bool> s_wasAngry{false};

static constexpr size_t kEmotionHistoryCap = 8;
static EmotionHistoryEntry s_emotionHistory[kEmotionHistoryCap] = {};
static size_t s_emotionHistHead = 0;
static size_t s_emotionHistCount = 0;

static ThinkMood pickNextThinkMoodUnlocked() {
  uint8_t cur = (uint8_t)thinkMood.load();
  uint8_t pick = (uint8_t)((cur + 1 + (uint8_t)random(0, THINK_MOOD_COUNT - 1)) %
                           THINK_MOOD_COUNT);
  return (ThinkMood)pick;
}
extern volatile int8_t pendingSound;

static portMUX_TYPE s_faceInitMux = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_faceMutexBuf;
static SemaphoreHandle_t s_faceMutex = nullptr;

static inline SemaphoreHandle_t getFaceMutex() {
  if (s_faceMutex == nullptr) {
    portENTER_CRITICAL(&s_faceInitMux);
    if (s_faceMutex == nullptr) {
      s_faceMutex = xSemaphoreCreateRecursiveMutexStatic(&s_faceMutexBuf);
    }
    portEXIT_CRITICAL(&s_faceInitMux);
  }
  return s_faceMutex;
}

void faceStateLock() {
  if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
    xSemaphoreTakeRecursive(getFaceMutex(), portMAX_DELAY);
  }
}

void faceStateUnlock() {
  if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && s_faceMutex != nullptr) {
    xSemaphoreGiveRecursive(s_faceMutex);
  }
}

static inline uint32_t makeDeadline(uint32_t now, uint32_t durMs) {
  uint32_t dl = now + durMs;
  return (dl == 0) ? 1 : dl;
}

static inline void clearAllEmotionDeadlines() {
  s_holdFaceDeadline.store(0);
  emotionAutoReturnAt.store(0);
  returnIdleAt.store(0);
}

static void recordEmotionHistoryUnlocked(Emotion e, EmotionSource src,
                                         uint32_t now) {
  s_emotionHistory[s_emotionHistHead] = {e, src, now};
  s_emotionHistHead = (s_emotionHistHead + 1) % kEmotionHistoryCap;
  if (s_emotionHistCount < kEmotionHistoryCap) {
    s_emotionHistCount++;
  }
}

size_t getEmotionHistory(EmotionHistoryEntry *out, size_t maxEntries) {
  if (!out || maxEntries == 0)
    return 0;
  FaceStateGuard guard;
  size_t count = (s_emotionHistCount < maxEntries) ? s_emotionHistCount
                                                   : maxEntries;
  for (size_t i = 0; i < count; i++) {
    size_t idx = (s_emotionHistHead + kEmotionHistoryCap - 1 - i) %
                 kEmotionHistoryCap;
    out[i] = s_emotionHistory[idx];
  }
  return count;
}

void faceStateSnapshot(FaceRenderState &out) {
  faceStateLock();
  out.tgt = faceTgt;
  out.emotion = currentEmotion.load();
  out.petMood = petMood.load();
  out.thinkMood = thinkMood.load();
  out.flourish = flourish.load();
  out.emotionStartedAt = emotionStartedAt.load();
  out.petMoodT0 = petMoodT0.load();
  out.flourishT0 = flourishT0.load();
  out.gazeTgtX = gazeTgtX.load();
  out.gazeTgtY = gazeTgtY.load();
  out.skin = currentEyeSkin.load();
  out.showMouth = showMouth.load();
  out.tweenMs = faceTweenMs.load();
  faceStateUnlock();
}

void setFlourish(Flourish fl, uint32_t t0) {
  uint32_t stamp = (t0 != 0) ? t0 : millis();
  FaceStateGuard guard;
  flourishT0 = stamp;
  flourish = fl;
}

void setFace(float w, float h, float gap, float y, float r, float lidIn,
             float lidOut, float cheek, float blush) {
  FaceStateGuard guard;
  setFaceUnlocked(w, h, gap, y, r, lidIn, lidOut, cheek, blush);
}

// Emotions whose entrance should "pop" instead of being hidden by a blink
static bool emotionSkipsTransitionBlink(Emotion e) {
  return e == EMOTION_SLEEPING || e == EMOTION_ERROR ||
         e == EMOTION_SURPRISED || e == EMOTION_SCARED || e == EMOTION_DEAD;
}

bool requestEmotion(const EmotionRequest &reqIn) {
  Emotion e = reqIn.emotion;
  float intensity = reqIn.intensity;
  // Guard against NaN and out-of-range intensity
  if (!(intensity >= 0.0f))
    intensity = 0.0f;
  else if (intensity > 1.0f)
    intensity = 1.0f;

  uint32_t now = millis();
  Emotion prev = currentEmotion.load();
  uint8_t curPrio = s_activePrio.load();

  // Respect higher-priority active emotion unless preempted by equal/higher
  // priority (or deadline already expired).
  if (prev != EMOTION_IDLE && (uint8_t)reqIn.priority < curPrio) {
    uint32_t dl = s_holdFaceDeadline.load();
    uint32_t ar = emotionAutoReturnAt.load();
    uint32_t ri = returnIdleAt.load();
    bool stillActive = (dl != 0 && (int32_t)(now - dl) < 0) ||
                       (ar != 0 && (int32_t)(now - ar) < 0) ||
                       (ri != 0 && (int32_t)(now - ri) < 0) ||
                       (prev == EMOTION_ERROR && errorFaceUntil.load() != 0 &&
                        (int32_t)(now - errorFaceUntil.load()) < 0);
    if (stillActive) {
      return false;
    }
  }

  // Same emotion + same intensity early-return (avoids resetting springs/moods)
  float prevIntensity = s_lastAppliedIntensity.load();
  if (e == prev && fabsf(intensity - prevIntensity) < 0.01f &&
      e != EMOTION_THINKING && e != EMOTION_PETTED) {
    if (reqIn.durationMs > 0 && e != EMOTION_IDLE && e != EMOTION_SLEEPING) {
      uint32_t dl = makeDeadline(now, reqIn.durationMs);
      s_holdFaceDeadline.store(dl);
      emotionAutoReturnAt.store(dl);
      returnIdleAt.store(dl);
    } else if (reqIn.durationMs == 0) {
      clearAllEmotionDeadlines();
    }
    s_activePrio.store((e == EMOTION_IDLE) ? (uint8_t)EMO_PRIO_IDLE_MOOD
                                           : (uint8_t)reqIn.priority);
    return true;
  }

  if (e == EMOTION_SLEEPING) {
    sleepyWakeCancel();
  } else if (sleepyFallAsleepIsActive()) {
    sleepyFallAsleepCancel();
  }

  // Clear stale deadlines from previous emotion so old timers never cut off new ones
  clearAllEmotionDeadlines();
  if (e != EMOTION_ERROR) {
    errorFaceUntil.store(0);
  }
  s_emotionGen.fetch_add(1);
  s_lastAppliedIntensity.store(intensity);
  s_activePrio.store((e == EMOTION_IDLE) ? (uint8_t)EMO_PRIO_IDLE_MOOD
                                         : (uint8_t)reqIn.priority);

  uint32_t lookJitter = (e == EMOTION_IDLE) ? (uint32_t)random(0, 500) : 0;
  {
    FaceStateGuard guard;
    prev = currentEmotion.load();
    if (e != prev) {
      lastEmotionChangeAt = now;
      if (e == EMOTION_THINKING) {
        thinkMood = pickNextThinkMoodUnlocked();
      }
      recordEmotionHistoryUnlocked(e, reqIn.source, now);
    }
    currentEmotion = e;
    emotionStartedAt = now;
    faceTargetsForEmotionUnlocked(e, petMood.load());
    if (e != EMOTION_IDLE && e != EMOTION_SLEEPING &&
        e != EMOTION_LISTENING && e != EMOTION_THINKING &&
        e != EMOTION_SPEAKING && e != EMOTION_ERROR && e != EMOTION_DEAD) {
      blendFaceTargetsWithNeutral(intensity);
    }
    if (e == EMOTION_IDLE) {
      nextIdleLookAt = now + 300 + lookJitter;
    } else if (reqIn.durationMs > 0 && e != EMOTION_SLEEPING) {
      uint32_t dl = makeDeadline(now, reqIn.durationMs);
      s_holdFaceDeadline.store(dl);
      emotionAutoReturnAt.store(dl);
      returnIdleAt.store(dl);
    } else if (e == EMOTION_SURPRISED) {
      uint32_t dl = makeDeadline(now, 3000);
      emotionAutoReturnAt.store(dl);
      returnIdleAt.store(dl);
    }
  }
  moodSetTargetForEmotion(e, intensity);
  // A quick blink hides the face morph, exactly like a person changing
  // expression (only when tweening is disabled).
  if (e != prev && prev != EMOTION_SLEEPING &&
      !emotionSkipsTransitionBlink(e) && !eyeBlinking &&
      faceTweenMs.load() == 0) {
    triggerTouchBlink(now);
  }
  if (e != EMOTION_IDLE && !isTriggeringIdleMood()) {
    resetIdleMoodTimer();
  }
  return true;
}

void setEmotion(Emotion e) { setEmotionWithIntensity(e, 1.0f); }

void setEmotionWithIntensity(Emotion e, float intensity) {
  EmotionRequest req;
  req.emotion = e;
  req.intensity = intensity;
  req.durationMs = 0;
  req.priority = (e == EMOTION_IDLE) ? EMO_PRIO_IDLE_MOOD : EMO_PRIO_SYSTEM;
  req.source = isTriggeringIdleMood() ? EMO_SRC_IDLE_MOOD : EMO_SRC_SYSTEM;
  requestEmotion(req);
}

void faceTargetsForEmotion(Emotion e, PetMood pm) {
  FaceStateGuard guard;
  faceTargetsForEmotionUnlocked(e, pm);
}

void maybeChangeEmotion() {
  bool overlayActive = showClockScreen || showWeatherScreen ||
                       showReminderScreen || bannerActive ||
                       isReminderRinging() || isRobotTimerRinging();
  if (isKiwiAngry()) {
    s_wasAngry.store(true);
    if (overlayActive)
      return;
    if (!busyProcessing && !startRecording && !isSpeechPlaying() &&
        !isTonePlaying() && currentEmotion != EMOTION_ANGRY) {
      setEmotion(EMOTION_ANGRY);
    }
    return;
  } else if (s_wasAngry.exchange(false)) {
    if (currentEmotion.load() == EMOTION_ANGRY) {
      s_activePrio.store(EMO_PRIO_IDLE_MOOD);
      setEmotion(EMOTION_IDLE);
    }
  }
  if (overlayActive)
    return;

  uint32_t now = millis();
  uint32_t errUntil = errorFaceUntil.load();
  if (errUntil != 0) {
    if ((int32_t)(now - errUntil) < 0)
      return;
    errorFaceUntil.store(0);
    if (currentEmotion.load() == EMOTION_ERROR) {
      s_activePrio.store(EMO_PRIO_IDLE_MOOD);
      setEmotion(EMOTION_IDLE);
      return;
    }
  }
  if (bootInfoUntil != 0 && (int32_t)(now - bootInfoUntil) < 0)
    return;
  if (gazeLockUntil != 0 && (int32_t)(gazeLockUntil - now) > 0)
    return;
  if (isSpeechPlaying())
    return;
  if (s_holdFaceDeadline.load() == 0) {
    uint32_t ar = emotionAutoReturnAt.load();
    if (ar != 0 && (int32_t)(now - ar) >= 0) {
      clearAllEmotionDeadlines();
      s_activePrio.store(EMO_PRIO_IDLE_MOOD);
      setEmotion(EMOTION_IDLE);
      return;
    }
    uint32_t ri = returnIdleAt.load();
    if (ri != 0 && (int32_t)(now - ri) >= 0) {
      clearAllEmotionDeadlines();
      s_activePrio.store(EMO_PRIO_IDLE_MOOD);
      setEmotion(EMOTION_IDLE);
      return;
    }
  }
  if (!uiTaskRunning.load()) {
    checkHoldFaceExpiry(now);
  }
  // Face stays steady in currentEmotion until manually changed via UI or touch!
}

static Flourish flourishForMood(int m) {
  switch (m) {
  case PET_LOVE:
    return FL_HEART;
  case PET_GIGGLE:
    return FL_NOTE;
  case PET_SHY:
    return FL_HEART;
  case PET_SPARKLE:
    return FL_SPARKLE;
  case PET_KISS:
    return FL_HEART;
  case PET_CUDDLE:
    return FL_MOON;
  case PET_PLAYFUL:
    return FL_NOTE;
  case PET_SLEEPY:
    return FL_MOON;
  case PET_PROUD:
    return FL_STAR;
  case PET_SURPRISED:
    return FL_SPARKLE;
  default:
    return FL_SPARKLE;
  }
}

void checkHoldFaceExpiry(uint32_t now) {
  uint32_t dl = s_holdFaceDeadline.load();
  if (dl == 0)
    return;
  if (cancelRequest.load() || (int32_t)(now - dl) >= 0) {
    clearAllEmotionDeadlines();
    s_activePrio.store(EMO_PRIO_IDLE_MOOD);
    if (!startRecording.load() && currentEmotion.load() != EMOTION_IDLE &&
        currentEmotion.load() != EMOTION_SLEEPING) {
      setEmotion(EMOTION_IDLE);
    }
  }
}

void holdFaceBlocking(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (cancelRequest)
      break;
    serviceUi();
    yield();
  }
}

void holdFace(uint32_t ms) {
  if (ms == 0 || cancelRequest.load()) {
    clearAllEmotionDeadlines();
    return;
  }
  uint32_t deadline = makeDeadline(millis(), ms);
  s_holdFaceDeadline.store(deadline);
  emotionAutoReturnAt.store(deadline);
  returnIdleAt.store(deadline);
}

void showEmotionFor(Emotion e, uint32_t ms) {
  if (e == EMOTION_THINKING && currentEmotion.load() == EMOTION_THINKING) {
    FaceStateGuard guard;
    thinkMood = pickNextThinkMoodUnlocked();
  }
  EmotionRequest req;
  req.emotion = e;
  req.intensity = 1.0f;
  req.durationMs = (e != EMOTION_SLEEPING) ? ms : 0;
  req.priority = EMO_PRIO_SYSTEM;
  req.source = EMO_SRC_SYSTEM;
  requestEmotion(req);
}

void showPetMood(PetMood m, uint32_t ms) {
  uint32_t now = millis();
  Flourish fl = flourishForMood((int)m);
  {
    FaceStateGuard guard;
    petMood = m;
    petMoodT0 = now;
    flourishT0 = now;
    flourish = fl;
  }
  EmotionRequest req;
  req.emotion = (m == PET_LOVE) ? EMOTION_CUTE : EMOTION_HAPPY;
  req.intensity = 1.0f;
  req.durationMs = ms;
  req.priority = EMO_PRIO_TOUCH;
  req.source = EMO_SRC_TOUCH;
  requestEmotion(req);
  switch (m) {
  case PET_LOVE:
    soundPetLove();
    break;
  case PET_GIGGLE:
    soundPetGiggle();
    break;
  case PET_SHY:
    soundPetShy();
    break;
  case PET_SPARKLE:
    soundPetSparkle();
    break;
  case PET_KISS:
    soundPetKiss();
    break;
  case PET_CUDDLE:
    soundPetCuddle();
    break;
  case PET_PLAYFUL:
    soundPetPlayful();
    break;
  case PET_SLEEPY:
    soundPetSleepy();
    break;
  case PET_PROUD:
    soundPetProud();
    break;
  case PET_SURPRISED:
    soundPetSurprised();
    break;
  }
}

bool triggerEmotionByName(const String &nameIn, uint32_t holdMs,
                          bool withSound) {
  char parsedName[32];
  float intensity = 1.0f;
  if (!parseEmotionIntensityToken(nameIn.c_str(), parsedName,
                                  sizeof(parsedName), intensity)) {
    return false;
  }
  String e = String(parsedName);
  using SoundFn = void (*)();
  static const struct EmoteEntry {
    const char *n;
    Emotion e;
    uint32_t defaultMs;
    SoundFn soundFn;
  } emotes[] = {
      {"idle", EMOTION_IDLE, 0, nullptr},
      {"listening", EMOTION_LISTENING, 4000, nullptr},
      {"thinking", EMOTION_THINKING, 4000, nullptr},
      {"speaking", EMOTION_SPEAKING, 4000, nullptr},
      {"happy", EMOTION_HAPPY, 4000, soundPetPlayful},
      {"excited", EMOTION_EXCITED, 4000, soundPetSparkle},
      {"sad", EMOTION_SAD, 4000, soundPetShy},
      {"confused", EMOTION_CONFUSED, 4000, nullptr},
      {"angry", EMOTION_ANGRY, 4000, nullptr},
      {"sleeping", EMOTION_SLEEPING, 0, nullptr},
      {"error", EMOTION_ERROR, 4000, soundError},
      {"surprised", EMOTION_SURPRISED, 4000, soundPetSparkle},
      {"wink", EMOTION_WINK, 4000, nullptr},
      {"smug", EMOTION_SMUG, 4000, nullptr},
      {"curious", EMOTION_CURIOUS, 4000, nullptr},
      {"bored", EMOTION_BORED, 4000, nullptr},
      {"laughing", EMOTION_LAUGHING, 5000, soundLaughing},
      {"scared", EMOTION_SCARED, 4000, nullptr},
      {"suspicious", EMOTION_SUSPICIOUS, 4000, nullptr},
      {"relieved", EMOTION_HAPPY, 4000, soundPetPlayful},
      {"proud", EMOTION_PROUD, 4000, soundPetProud},
      {"dizzy", EMOTION_DIZZY, 4000, nullptr},
      {"lovestruck", EMOTION_HEARTS, 4000, soundPetLove},
      {"love", EMOTION_HEARTS, 4000, soundPetLove},
      {"evil", EMOTION_EVIL, 4000, nullptr},
      {"devil", EMOTION_EVIL, 4000, nullptr},
      {"crying", EMOTION_CRYING, 5000, soundCrying},
      {"cry", EMOTION_CRYING, 5000, soundCrying},
      {"hearts", EMOTION_HEARTS, 4000, soundPetLove},
      {"heart", EMOTION_HEARTS, 4000, soundPetLove},
      {"dead", EMOTION_DEAD, 4000, soundError},
      {"ko", EMOTION_DEAD, 4000, soundError},
      {"cool", EMOTION_COOL, 4000, soundPetProud},
      {"shades", EMOTION_COOL, 4000, soundPetProud},
      {"shocked", EMOTION_SURPRISED, 4000, soundPetSparkle},
      {"gasp", EMOTION_SURPRISED, 4000, soundPetSparkle},
      {"singing", EMOTION_SINGING, 4000, soundPetGiggle},
      {"music", EMOTION_SINGING, 4000, soundPetGiggle},
      {"party", EMOTION_PARTY, 4000, soundPetPlayful},
      {"celebrate", EMOTION_PARTY, 4000, soundPetPlayful},
      {"nervous", EMOTION_NERVOUS, 4000, nullptr},
      {"cute", EMOTION_CUTE, 4000, soundPetKiss},
      {"puppy", EMOTION_CUTE, 4000, soundPetKiss},
      {"whisper", EMOTION_WHISPER, 4000, nullptr},
      {"calm", EMOTION_CALM, 4000, nullptr},
      {"tired", EMOTION_TIRED, 4000, soundPetSleepy},
      {"shy", EMOTION_SHY, 4000, soundPetKiss},
      {"caring", EMOTION_CARING, 4000, soundPetLove},
  };
  for (const auto &m : emotes) {
    if (e == m.n) {
      bool wasOverlay = showClockScreen.load() || showWeatherScreen.load();
      if (showClockScreen)
        showClockScreen = false;
      if (showWeatherScreen)
        showWeatherScreen = false;
      if (m.e == EMOTION_SLEEPING) {
        startManualSleep();
        return true;
      }
      if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive() ||
          currentEmotion.load() == EMOTION_SLEEPING) {
        wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
      }
      if (m.e == EMOTION_THINKING && currentEmotion.load() == EMOTION_THINKING) {
        FaceStateGuard guard;
        thinkMood = pickNextThinkMoodUnlocked();
      }
      EmotionRequest req;
      req.emotion = m.e;
      req.intensity = intensity;
      req.durationMs = (m.e == EMOTION_IDLE)
                           ? 0
                           : (holdMs > 0 ? holdMs : m.defaultMs);
      req.priority = EMO_PRIO_LLM;
      req.source = EMO_SRC_LLM;
      bool accepted = requestEmotion(req);
      if (wasOverlay && m.e == EMOTION_IDLE) {
        updateDisplayBrightnessMode();
      }
      if (accepted && withSound && m.soundFn != nullptr) {
        m.soundFn();
      }
      return true;
    }
  }
  static const struct PetMoodEntry {
    const char *n;
    PetMood mood;
  } petMoods[] = {
      {"giggle", PET_GIGGLE},   {"shy", PET_SHY},
      {"sparkle", PET_SPARKLE}, {"kiss", PET_KISS},
      {"cuddle", PET_CUDDLE},   {"playful", PET_PLAYFUL},
      {"sleepy", PET_SLEEPY},   {"proud_pet", PET_PROUD},
  };
  int mood = -1;
  if (e == "random") {
    mood = random(0, PET_MOOD_COUNT);
  } else {
    for (const auto &pm : petMoods) {
      if (e == pm.n) {
        mood = pm.mood;
        break;
      }
    }
  }
  if (mood >= 0) {
    if (showClockScreen)
      showClockScreen = false;
    if (showWeatherScreen)
      showWeatherScreen = false;
    if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive() ||
        currentEmotion.load() == EMOTION_SLEEPING) {
      wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
    } else {
      setOledDim(false);
    }
    uint32_t now = millis();
    Flourish fl = flourishForMood(mood);
    {
      FaceStateGuard guard;
      petMood = (PetMood)mood;
      petMoodT0 = now;
      flourishT0 = now;
      flourish = fl;
    }
    EmotionRequest req;
    req.emotion = (mood == (int)PET_LOVE) ? EMOTION_CUTE : EMOTION_HAPPY;
    req.intensity = 1.0f;
    req.durationMs = (holdMs > 0) ? holdMs : 4000;
    req.priority = EMO_PRIO_LLM;
    req.source = EMO_SRC_LLM;
    requestEmotion(req);
    if (withSound)
      pendingSound = (int8_t)mood;
    return true;
  }
  return false;
}