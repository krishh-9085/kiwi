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

static ThinkMood pickNextThinkMoodUnlocked() {
  uint8_t cur = (uint8_t)thinkMood.load();
  uint8_t pick = (uint8_t)((cur + 1 + (uint8_t)random(0, THINK_MOOD_COUNT - 1)) %
                           THINK_MOOD_COUNT);
  return (ThinkMood)pick;
}
extern volatile int8_t pendingSound;

static portMUX_TYPE s_faceStateMux = portMUX_INITIALIZER_UNLOCKED;

void faceStateLock() { portENTER_CRITICAL(&s_faceStateMux); }
void faceStateUnlock() { portEXIT_CRITICAL(&s_faceStateMux); }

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

void setEmotion(Emotion e) { setEmotionWithIntensity(e, 1.0f); }


void setEmotionWithIntensity(Emotion e, float intensity) {
  if (intensity < 0.0f)
    intensity = 0.0f;
  else if (intensity > 1.0f)
    intensity = 1.0f;
  if (e == EMOTION_SLEEPING) {
    sleepyWakeCancel();
  } else if (!sleepyFallAsleepIsActive()) {
    sleepyFallAsleepCancel();
  }
  uint32_t now = millis();
  uint32_t lookJitter = (e == EMOTION_IDLE) ? (uint32_t)random(0, 500) : 0;
  Emotion prev = currentEmotion.load();
  {
    FaceStateGuard guard;
    prev = currentEmotion.load();
    if (e != prev) {
      lastEmotionChangeAt = now;
      if (e == EMOTION_THINKING) {
        thinkMood = pickNextThinkMoodUnlocked();
      }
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
      s_holdFaceDeadline.store(0);
      emotionAutoReturnAt = 0;
      nextIdleLookAt = now + 300 + lookJitter;
    } else if (e == EMOTION_SLEEPING || e == EMOTION_LISTENING) {
      s_holdFaceDeadline.store(0);
    } else if (e == EMOTION_SURPRISED && returnIdleAt == 0 &&
               emotionAutoReturnAt == 0) {
      emotionAutoReturnAt = now + 3000;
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
}

void faceTargetsForEmotion(Emotion e, PetMood pm) {
  FaceStateGuard guard;
  faceTargetsForEmotionUnlocked(e, pm);
}


void maybeChangeEmotion() {
  if (showClockScreen || showWeatherScreen || showReminderScreen ||
      bannerActive || isReminderRinging() || isRobotTimerRinging())
    return;
  if (isKiwiAngry()) {
    if (!busyProcessing && !startRecording && !isSpeechPlaying() &&
        !isTonePlaying() && currentEmotion != EMOTION_ANGRY) {
      setEmotion(EMOTION_ANGRY);
    }
    return;
  }
  uint32_t now = millis();
  if (errorFaceUntil != 0 && (int32_t)(now - errorFaceUntil) < 0)
    return;
  if (errorFaceUntil != 0 && (int32_t)(now - errorFaceUntil) >= 0) {
    errorFaceUntil = 0;
    setEmotion(EMOTION_IDLE);
    return;
  }
  if (bootInfoUntil != 0 && (int32_t)(now - bootInfoUntil) < 0)
    return;
  if (gazeLockUntil != 0 && (int32_t)(gazeLockUntil - now) > 0)
    return;
  if (isSpeechPlaying())
    return;
  if (s_holdFaceDeadline.load() == 0) {
    if (emotionAutoReturnAt != 0 && (int32_t)(now - emotionAutoReturnAt) >= 0) {
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
      setEmotion(EMOTION_IDLE);
      return;
    }
    if (returnIdleAt != 0 && (int32_t)(now - returnIdleAt) >= 0) {
      returnIdleAt = 0;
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
    s_holdFaceDeadline.store(0);
    emotionAutoReturnAt = 0;
    returnIdleAt = 0;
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
    s_holdFaceDeadline.store(0);
    return;
  }
  uint32_t deadline = millis() + ms;
  if (deadline == 0)
    deadline = 1;
  s_holdFaceDeadline.store(deadline);
  emotionAutoReturnAt = deadline;
  returnIdleAt = deadline;
}

void showEmotionFor(Emotion e, uint32_t ms) {
  if (e == EMOTION_THINKING && currentEmotion.load() == EMOTION_THINKING) {
    FaceStateGuard guard;
    thinkMood = pickNextThinkMoodUnlocked();
  }
  setEmotion(e);
  if (e != EMOTION_SLEEPING) {
    holdFace(ms);
  }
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
  setEmotion(EMOTION_PETTED);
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
  holdFace(ms);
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
  static const struct EmoteName {
    const char *n;
    Emotion e;
  } emotes[] = {{"idle", EMOTION_IDLE},
                {"listening", EMOTION_LISTENING},
                {"thinking", EMOTION_THINKING},
                {"speaking", EMOTION_SPEAKING},
                {"happy", EMOTION_HAPPY},
                {"excited", EMOTION_EXCITED},
                {"sad", EMOTION_SAD},
                {"confused", EMOTION_CONFUSED},
                {"angry", EMOTION_ANGRY},
                {"sleeping", EMOTION_SLEEPING},
                {"error", EMOTION_ERROR},
                {"surprised", EMOTION_SURPRISED},
                {"wink", EMOTION_WINK},
                {"smug", EMOTION_SMUG},
                {"curious", EMOTION_CURIOUS},
                {"bored", EMOTION_BORED},
                {"laughing", EMOTION_LAUGHING},
                {"scared", EMOTION_SCARED},
                {"suspicious", EMOTION_SUSPICIOUS},
                {"relieved", EMOTION_HAPPY},
                {"calm", EMOTION_HAPPY},
                {"proud", EMOTION_PROUD},
                {"dizzy", EMOTION_DIZZY},
                {"lovestruck", EMOTION_HEARTS},
                {"love", EMOTION_HEARTS},
                {"evil", EMOTION_EVIL},
                {"devil", EMOTION_EVIL},
                {"crying", EMOTION_CRYING},
                {"cry", EMOTION_CRYING},
                {"hearts", EMOTION_HEARTS},
                {"heart", EMOTION_HEARTS},
                {"dead", EMOTION_DEAD},
                {"ko", EMOTION_DEAD},
                {"cool", EMOTION_COOL},
                {"shades", EMOTION_COOL},
                {"shocked", EMOTION_SURPRISED},
                {"gasp", EMOTION_SURPRISED},
                {"singing", EMOTION_SINGING},
                {"music", EMOTION_SINGING},
                {"party", EMOTION_PARTY},
                {"celebrate", EMOTION_PARTY},
                {"nervous", EMOTION_NERVOUS},
                {"cute", EMOTION_CUTE},
                {"puppy", EMOTION_CUTE}};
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
      } else {
        wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
      }
      if (m.e == EMOTION_THINKING && currentEmotion.load() == EMOTION_THINKING) {
        FaceStateGuard guard;
        thinkMood = pickNextThinkMoodUnlocked();
      }
      setEmotionWithIntensity(m.e, intensity);
      if (wasOverlay && m.e == EMOTION_IDLE) {
        updateDisplayBrightnessMode();
      }
      if (m.e == EMOTION_IDLE) {
        emotionAutoReturnAt = 0;
        returnIdleAt = 0;
      } else {
        uint32_t dur =
            (holdMs > 0 ? holdMs
                        : (m.e == EMOTION_CRYING
                               ? 5000
                               : (m.e == EMOTION_LAUGHING ? 5000 : 4000)));
        emotionAutoReturnAt = millis() + dur;
        returnIdleAt = millis() + dur;
      }
      if (withSound && m.e != EMOTION_SLEEPING) {
        if (m.e == EMOTION_HAPPY || m.e == EMOTION_PARTY)
          soundPetPlayful();
        else if (m.e == EMOTION_EXCITED || m.e == EMOTION_SURPRISED)
          soundPetSparkle();
        else if (m.e == EMOTION_CRYING)
          soundCrying();
        else if (m.e == EMOTION_SAD)
          soundPetShy();
        else if (m.e == EMOTION_DEAD || m.e == EMOTION_ERROR)
          soundError();
        else if (m.e == EMOTION_COOL || m.e == EMOTION_PROUD)
          soundPetProud();
        else if (m.e == EMOTION_LAUGHING)
          soundLaughing();
        else if (m.e == EMOTION_SINGING)
          soundPetGiggle();
        else if (m.e == EMOTION_HEARTS)
          soundPetLove();
        else if (m.e == EMOTION_CUTE)
          soundPetKiss();
      }
      return true;
    }
  }
  int mood = -1;
  if (e == "giggle")
    mood = PET_GIGGLE;
  else if (e == "shy")
    mood = PET_SHY;
  else if (e == "sparkle")
    mood = PET_SPARKLE;
  else if (e == "kiss")
    mood = PET_KISS;
  else if (e == "cuddle")
    mood = PET_CUDDLE;
  else if (e == "playful")
    mood = PET_PLAYFUL;
  else if (e == "sleepy")
    mood = PET_SLEEPY;
  else if (e == "proud_pet")
    mood = PET_PROUD;
  else if (e == "random")
    mood = random(0, PET_MOOD_COUNT);
  if (mood >= 0) {
    if (showClockScreen)
      showClockScreen = false;
    if (showWeatherScreen)
      showWeatherScreen = false;
    if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive()) {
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
    setEmotion(EMOTION_PETTED);
    emotionAutoReturnAt = millis() + (holdMs > 0 ? holdMs : 4000);
    if (withSound)
      pendingSound = (int8_t)mood;
    return true;
  }
  return false;
}