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
#include "face/idle/FaceEyeBlinkGaze.h"
#include "face/screens/FaceScreens.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"

#include "face/emotions/FaceEmotionTargets.h"

FaceState faceNow, faceTgt;
std::atomic<uint32_t> emotionStartedAt{0};
std::atomic<ThinkMood> thinkMood{THINK_RECALL};
static std::atomic<uint32_t> s_holdFaceDeadline{0};
static std::atomic<uint32_t> s_emotionGen{1};
static std::atomic<uint8_t> s_activePrio{EMO_PRIO_IDLE_MOOD};
static std::atomic<float> s_lastAppliedIntensity{1.0f};
static std::atomic<bool> s_wasAngry{false};

static constexpr size_t kEmotionHistoryCap = 8;
static EmotionHistoryEntry s_emotionHistory[kEmotionHistoryCap] = {};
static size_t s_emotionHistHead = 0;
static size_t s_emotionHistCount = 0;

// Shuffle bag for thinking variants (8 different faces, no repeat within 8 episodes)
static ThinkMood s_thinkBag[THINK_MOOD_COUNT] = {};
static uint8_t s_thinkBagIdx = THINK_MOOD_COUNT;
static uint8_t s_lastThinkDealt = 0xFF;
static uint32_t s_thinkMorphAt = 0;

const char *thinkMoodName(ThinkMood m) {
  switch (m) {
  case THINK_RECALL:
    return "RECALL";
  case THINK_IMAGINE:
    return "IMAGINE";
  case THINK_CALCULATE:
    return "CALCULATE";
  case THINK_DEEP_SQUEEZE:
    return "DEEP_SQUEEZE";
  case THINK_HMM:
    return "HMM";
  case THINK_HMM_MIRROR:
    return "HMM_MIRROR";
  case THINK_SMUG_IDEA:
    return "SMUG_IDEA";
  case THINK_PUZZLED:
    return "PUZZLED";
  default:
    return "UNKNOWN";
  }
}

static void reshuffleThinkBagUnlocked() {
  for (uint8_t i = 0; i < THINK_MOOD_COUNT; i++) {
    s_thinkBag[i] = (ThinkMood)i;
  }
  for (int i = THINK_MOOD_COUNT - 1; i > 0; i--) {
    int j = (int)random(0, i + 1);
    ThinkMood tmp = s_thinkBag[i];
    s_thinkBag[i] = s_thinkBag[j];
    s_thinkBag[j] = tmp;
  }
  // Ensure the last-dealt variant is not first of the new bag
  if (s_lastThinkDealt < THINK_MOOD_COUNT &&
      (uint8_t)s_thinkBag[0] == s_lastThinkDealt) {
    int swapIdx = 1 + (int)random(0, THINK_MOOD_COUNT - 1);
    ThinkMood tmp = s_thinkBag[0];
    s_thinkBag[0] = s_thinkBag[swapIdx];
    s_thinkBag[swapIdx] = tmp;
  }
  s_thinkBagIdx = 0;
}

static ThinkMood pickNextThinkMoodUnlocked() {
  if (s_thinkBagIdx >= THINK_MOOD_COUNT) {
    reshuffleThinkBagUnlocked();
  }
  ThinkMood picked = s_thinkBag[s_thinkBagIdx++];
  s_lastThinkDealt = (uint8_t)picked;
  Serial.printf("[FACE] think=%s\n", thinkMoodName(picked));
  return picked;
}

void maybeMorphThinkMood(uint32_t now) {
  if (currentEmotion.load() != EMOTION_THINKING) {
    s_thinkMorphAt = 0;
    return;
  }
  if (s_thinkMorphAt == 0) {
    s_thinkMorphAt = now + 2600UL;
    return;
  }
  if ((int32_t)(now - s_thinkMorphAt) >= 0) {
    FaceStateGuard guard;
    if (!guard.locked())
      return;
    if (currentEmotion.load() == EMOTION_THINKING) {
      thinkMood = pickNextThinkMoodUnlocked();
      faceTargetsForEmotionUnlocked(EMOTION_THINKING, petMood.load());
      s_thinkMorphAt = now + 2600UL + (uint32_t)random(0, 800);
    }
  }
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

bool faceStateLock() {
  if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {
    if (xSemaphoreTakeRecursive(getFaceMutex(), pdMS_TO_TICKS(50)) != pdTRUE) {
      Serial.println("[FACE] WARN: faceStateLock timed out after 50ms");
      return false;
    }
  }
  return true;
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
  if (!guard.locked())
    return 0;
  size_t count = (s_emotionHistCount < maxEntries) ? s_emotionHistCount
                                                   : maxEntries;
  for (size_t i = 0; i < count; i++) {
    size_t idx = (s_emotionHistHead + kEmotionHistoryCap - 1 - i) %
                 kEmotionHistoryCap;
    out[i] = s_emotionHistory[idx];
  }
  return count;
}

bool faceStateSnapshot(FaceRenderState &out) {
  if (!faceStateLock())
    return false;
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
  return true;
}

void setFlourish(Flourish fl, uint32_t t0) {
  uint32_t stamp = (t0 != 0) ? t0 : millis();
  FaceStateGuard guard;
  if (!guard.locked())
    return;
  flourishT0 = stamp;
  flourish = fl;
}

void setFace(float w, float h, float gap, float y, float r, float lidIn,
             float lidOut, float cheek, float blush) {
  FaceStateGuard guard;
  if (!guard.locked())
    return;
  setFaceUnlocked(w, h, gap, y, r, lidIn, lidOut, cheek, blush);
}

// Emotions whose entrance should "pop" instead of being hidden by a blink
static bool emotionSkipsTransitionBlink(Emotion e) {
  return e == EMOTION_SLEEPING || e == EMOTION_ERROR ||
         e == EMOTION_SURPRISED || e == EMOTION_SCARED || e == EMOTION_DEAD ||
         e == EMOTION_LISTENING;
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
      e != EMOTION_THINKING) {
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
    if (!guard.locked())
      return false;
    prev = currentEmotion.load();
    if (e != prev) {
      lastEmotionChangeAt = now;
      if (e == EMOTION_THINKING) {
        thinkMood = pickNextThinkMoodUnlocked();
        s_thinkMorphAt = now + 2600UL;
      } else {
        s_thinkMorphAt = 0;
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
  // A quick 45ms blink hides the face morph on big emotion jumps (like a person
  // changing expression) — even when smooth tweening is active.
  if (e != prev && prev != EMOTION_SLEEPING &&
      !emotionSkipsTransitionBlink(e) && !eyeBlinking) {
    bool isMajorJump =
        (faceTweenMs.load() == 0) ||
        (prev == EMOTION_IDLE || prev == EMOTION_THINKING ||
         prev == EMOTION_SAD || prev == EMOTION_ANGRY ||
         e == EMOTION_ANGRY || e == EMOTION_EXCITED ||
         e == EMOTION_SURPRISED || e == EMOTION_SCARED ||
         e == EMOTION_HAPPY || e == EMOTION_SAD);
    if (isMajorJump) {
      triggerTransitionBlink(now);
    }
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
  if (!guard.locked())
    return;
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
    if (!guard.locked())
      return;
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
    if (!guard.locked())
      return;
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

EmotionSoundFn emotionSoundFn(Emotion e) {
  switch (e) {
  case EMOTION_LISTENING: return soundListening;
  case EMOTION_THINKING: return soundThinking;
  case EMOTION_HAPPY: return soundHappy;
  case EMOTION_EXCITED: return soundExcited;
  case EMOTION_SAD: return soundSad;
  case EMOTION_CONFUSED: return soundConfused;
  case EMOTION_ANGRY: return soundAngry;
  case EMOTION_SLEEPING: return soundSleeping;
  case EMOTION_ERROR: return soundError;
  case EMOTION_SURPRISED: return soundSurprised;
  case EMOTION_WINK: return soundWink;
  case EMOTION_SMUG: return soundSmug;
  case EMOTION_CURIOUS: return soundCurious;
  case EMOTION_BORED: return soundBored;
  case EMOTION_LAUGHING: return soundLaughing;
  case EMOTION_SCARED: return soundScared;
  case EMOTION_SUSPICIOUS: return soundSuspicious;
  case EMOTION_PROUD: return soundPetProud;
  case EMOTION_DIZZY: return soundDizzy;
  case EMOTION_HEARTS: return soundHearts;
  case EMOTION_EVIL: return soundEvil;
  case EMOTION_CRYING: return soundCrying;
  case EMOTION_DEAD: return soundDead;
  case EMOTION_COOL: return soundCool;
  case EMOTION_SINGING: return soundSinging;
  case EMOTION_PARTY: return soundParty;
  case EMOTION_NERVOUS: return soundNervous;
  case EMOTION_CUTE: return soundCute;
  case EMOTION_WHISPER: return soundWhisper;
  case EMOTION_CALM: return soundCalm;
  case EMOTION_TIRED: return soundTired;
  case EMOTION_SHY: return soundShy;
  case EMOTION_CARING: return soundCaring;
  case EMOTION_SHIVER: return soundShiver;
  default: return nullptr;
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
      {"listening", EMOTION_LISTENING, 4000, soundListening},
      {"thinking", EMOTION_THINKING, 4000, soundThinking},
      {"speaking", EMOTION_SPEAKING, 4000, nullptr},
      {"happy", EMOTION_HAPPY, 4000, soundHappy},
      {"excited", EMOTION_EXCITED, 4000, soundExcited},
      {"sad", EMOTION_SAD, 4000, soundSad},
      {"confused", EMOTION_CONFUSED, 4000, soundConfused},
      {"angry", EMOTION_ANGRY, 4000, soundAngry},
      {"sleeping", EMOTION_SLEEPING, 0, soundSleeping},
      {"error", EMOTION_ERROR, 4000, soundError},
      {"surprised", EMOTION_SURPRISED, 4000, soundSurprised},
      {"wink", EMOTION_WINK, 4000, soundWink},
      {"smug", EMOTION_SMUG, 4000, soundSmug},
      {"curious", EMOTION_CURIOUS, 4000, soundCurious},
      {"bored", EMOTION_BORED, 4000, soundBored},
      {"laughing", EMOTION_LAUGHING, 5000, soundLaughing},
      {"scared", EMOTION_SCARED, 4000, soundScared},
      {"suspicious", EMOTION_SUSPICIOUS, 4000, soundSuspicious},
      {"relieved", EMOTION_CALM, 4000, soundHappy},
      {"proud", EMOTION_PROUD, 4000, soundPetProud},
      {"dizzy", EMOTION_DIZZY, 4000, soundDizzy},
      {"lovestruck", EMOTION_HEARTS, 4000, soundHearts},
      {"love", EMOTION_HEARTS, 4000, soundHearts},
      {"evil", EMOTION_EVIL, 4000, soundEvil},
      {"devil", EMOTION_EVIL, 4000, soundEvil},
      {"crying", EMOTION_CRYING, 5000, soundCrying},
      {"cry", EMOTION_CRYING, 5000, soundCrying},
      {"hearts", EMOTION_HEARTS, 4000, soundHearts},
      {"heart", EMOTION_HEARTS, 4000, soundHearts},
      {"dead", EMOTION_DEAD, 4000, soundDead},
      {"ko", EMOTION_DEAD, 4000, soundDead},
      {"cool", EMOTION_COOL, 4000, soundCool},
      {"shades", EMOTION_COOL, 4000, soundCool},
      {"shocked", EMOTION_SURPRISED, 4000, soundSurprised},
      {"gasp", EMOTION_SURPRISED, 4000, soundSurprised},
      {"singing", EMOTION_SINGING, 4000, soundSinging},
      {"music", EMOTION_SINGING, 4000, soundSinging},
      {"party", EMOTION_PARTY, 4000, soundParty},
      {"celebrate", EMOTION_PARTY, 4000, soundParty},
      {"nervous", EMOTION_NERVOUS, 4000, soundNervous},
      {"cute", EMOTION_CUTE, 4000, soundCute},
      {"puppy", EMOTION_CUTE, 4000, soundCute},
      {"sleepy", EMOTION_TIRED, 4000, soundPetSleepy},
      {"petted", EMOTION_CUTE, 4000, soundCute},
      {"pet", EMOTION_CUTE, 4000, soundCute},
      {"whisper", EMOTION_WHISPER, 4000, soundWhisper},
      {"calm", EMOTION_CALM, 4000, soundCalm},
      {"tired", EMOTION_TIRED, 4000, soundTired},
      {"shy", EMOTION_SHY, 4000, soundShy},
      {"caring", EMOTION_CARING, 4000, soundCaring},
      {"shiver", EMOTION_SHIVER, 4000, soundShiver},
      {"shivering", EMOTION_SHIVER, 4000, soundShiver},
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
        if (guard.locked())
          thinkMood = pickNextThinkMoodUnlocked();
      }
      uint32_t soundHoldMs = m.defaultMs;
      uint32_t soundOffsetMs = 120UL;
      switch (m.e) {
      case EMOTION_HAPPY:
        soundHoldMs = 1600UL;
        soundOffsetMs = 140UL;
        break;
      case EMOTION_EXCITED:
        soundHoldMs = 1700UL;
        soundOffsetMs = 120UL;
        break;
      case EMOTION_PARTY:
        soundHoldMs = 1900UL;
        soundOffsetMs = 120UL;
        break;
      case EMOTION_SAD:
        soundHoldMs = 2000UL;
        soundOffsetMs = 220UL;
        break;
      case EMOTION_SURPRISED:
      case EMOTION_SCARED:
        soundHoldMs = 1500UL;
        soundOffsetMs = 60UL;
        break;
      case EMOTION_ANGRY:
        soundHoldMs = 1700UL;
        soundOffsetMs = 100UL;
        break;
      case EMOTION_LAUGHING:
        soundHoldMs = 1900UL;
        soundOffsetMs = 120UL;
        break;
      case EMOTION_CRYING:
        soundHoldMs = 5000UL;
        soundOffsetMs = 200UL;
        break;
      case EMOTION_HEARTS:
        soundHoldMs = 1800UL;
        soundOffsetMs = 160UL;
        break;
      case EMOTION_CUTE:
        soundHoldMs = 1500UL;
        soundOffsetMs = 160UL;
        break;
      case EMOTION_SHY:
        soundHoldMs = 1600UL;
        soundOffsetMs = 160UL;
        break;
      case EMOTION_CARING:
        soundHoldMs = 1800UL;
        soundOffsetMs = 160UL;
        break;
      case EMOTION_SHIVER:
        soundHoldMs = 1700UL;
        soundOffsetMs = 80UL;
        break;
      case EMOTION_WHISPER:
        soundHoldMs = 2000UL;
        soundOffsetMs = 180UL;
        break;
      case EMOTION_CALM:
      case EMOTION_TIRED:
        soundHoldMs = 2100UL;
        soundOffsetMs = 220UL;
        break;
      default:
        break;
      }
      EmotionRequest req;
      req.emotion = m.e;
      req.intensity = intensity;
      req.durationMs = (m.e == EMOTION_IDLE)
                           ? 0
                           : (holdMs > 0 ? holdMs : (withSound ? soundHoldMs : m.defaultMs));
      req.priority = EMO_PRIO_LLM;
      req.source = EMO_SRC_LLM;
      bool accepted = requestEmotion(req);
      if (wasOverlay && m.e == EMOTION_IDLE) {
        updateDisplayBrightnessMode();
      }
      if (accepted && withSound && m.soundFn != nullptr) {
        scheduleSoundAt(millis() + soundOffsetMs, m.soundFn, m.n, 1);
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
      if (!guard.locked())
        return false;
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