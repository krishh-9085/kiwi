#include "face/FaceExpressions.h"
#include "behavior/CircadianEngine.h"
#include "behavior/HungerEngine.h"
#include "behavior/InteractionManager.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "core/Timing.h"
#include "face/FaceDisplay.h"
#include "face/FaceIdle.h"
#include "face/FaceScreens.h"
#include "face/MoodState.h"
#include "face/SleepyWakeAnim.h"
#include "hardware/AudioEngine.h"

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

static void setFaceUnlocked(float w, float h, float gap, float y, float r,
                            float lidIn, float lidOut, float cheek,
                            float blush) {
#if OLED_DRIVER_SH1106
  // 1.3" OLED scaling: trim unused side/top margins while preserving mouth &
  // corner badge clearance.
  if (h >= 10.0f) {
    w = fminf(40.0f, w * 1.11f);
    h = fminf(40.0f, h * 1.10f);
    gap = fminf(34.0f, gap + 2.0f);
    y = fmaxf(23.0f, y - 2.0f);
    r = fminf(9.0f, r * 1.12f);
    lidIn *= 1.08f;
    lidOut *= 1.08f;
    cheek *= 1.08f;
  } else {
    w = fminf(36.0f, w * 1.10f);
    gap = fminf(34.0f, gap + 2.0f);
    y = fmaxf(24.0f, y - 1.5f);
  }
#endif
  faceTgt.w = w;
  faceTgt.h = h;
  faceTgt.gap = gap;
  faceTgt.y = y;
  faceTgt.r = r;
  faceTgt.lidIn = lidIn;
  faceTgt.lidOut = lidOut;
  faceTgt.lidInR = lidIn;
  faceTgt.lidOutR = lidOut;
  faceTgt.cheek = cheek;
  faceTgt.cheekR = cheek;
  faceTgt.blush = blush;
  faceTgt.hR = 1.0f;
  faceTgt.wR = 1.0f;
  faceTgt.headTilt = 0.0f;
  faceTgt.glint = 0;
  faceTgt.gazeLock = false;
  faceTgt.lockX = 0;
  faceTgt.lockY = 0;
  faceTgt.mouthW = 20;
  faceTgt.mouthH = 2;
  faceTgt.mouthCurve = 0.4f;
  faceTgt.mouthY = 0;
  faceTgt.mouthStyle = MOUTH_NORMAL;
  faceTgt.pupilScale = 1.0f;
}

static void faceTargetsForEmotionUnlocked(Emotion e, PetMood pm);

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

static void blendFaceTargetsWithNeutral(float intensity) {
  if (intensity >= 0.99f)
    return;
  if (intensity < 0.0f)
    intensity = 0.0f;
  // Neutral reference (IDLE baseline, scaled for SH1106 if active)
  FaceState neutral = {};
  float nw = 34.0f, nh = 32.0f, ngap = 30.0f, ny = 29.0f, nr = 6.0f;
#if OLED_DRIVER_SH1106
  nw = fminf(40.0f, nw * 1.11f);
  nh = fminf(40.0f, nh * 1.10f);
  ngap = fminf(34.0f, ngap + 2.0f);
  ny = fmaxf(23.0f, ny - 2.0f);
  nr = fminf(9.0f, nr * 1.12f);
#endif
  neutral.w = nw;
  neutral.h = nh;
  neutral.gap = ngap;
  neutral.y = ny;
  neutral.r = nr;
  neutral.hR = 1.0f;
  neutral.wR = 1.0f;
  neutral.mouthW = 20.0f;
  neutral.mouthH = 2.0f;
  neutral.mouthCurve = 0.4f;
  neutral.pupilScale = 1.0f;

  auto lerpF = [&](float a, float b) { return a + (b - a) * intensity; };
  faceTgt.w = lerpF(neutral.w, faceTgt.w);
  faceTgt.h = lerpF(neutral.h, faceTgt.h);
  faceTgt.gap = lerpF(neutral.gap, faceTgt.gap);
  faceTgt.y = lerpF(neutral.y, faceTgt.y);
  faceTgt.r = lerpF(neutral.r, faceTgt.r);
  faceTgt.lidIn = lerpF(0.0f, faceTgt.lidIn);
  faceTgt.lidOut = lerpF(0.0f, faceTgt.lidOut);
  faceTgt.lidInR = lerpF(0.0f, faceTgt.lidInR);
  faceTgt.lidOutR = lerpF(0.0f, faceTgt.lidOutR);
  faceTgt.cheek = lerpF(0.0f, faceTgt.cheek);
  faceTgt.cheekR = lerpF(0.0f, faceTgt.cheekR);
  faceTgt.blush = lerpF(0.0f, faceTgt.blush);
  faceTgt.hR = lerpF(1.0f, faceTgt.hR);
  faceTgt.wR = lerpF(1.0f, faceTgt.wR);
  faceTgt.headTilt = lerpF(0.0f, faceTgt.headTilt);
  faceTgt.mouthW = lerpF(neutral.mouthW, faceTgt.mouthW);
  faceTgt.mouthH = lerpF(neutral.mouthH, faceTgt.mouthH);
  faceTgt.mouthCurve = lerpF(neutral.mouthCurve, faceTgt.mouthCurve);
  faceTgt.mouthY = lerpF(0.0f, faceTgt.mouthY);
  faceTgt.pupilScale = lerpF(1.0f, faceTgt.pupilScale);
}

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

static void faceTargetsForEmotionUnlocked(Emotion e, PetMood pm) {
  auto setFace = [&](float w, float h, float gap, float y, float r,
                     float lidIn = 0, float lidOut = 0, float cheek = 0,
                     float blush = 0) {
    setFaceUnlocked(w, h, gap, y, r, lidIn, lidOut, cheek, blush);
  };
  switch (e) {
  case EMOTION_IDLE:
    setFace(34, 32, 30, 29, 6);
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.4f;
    break;
  case EMOTION_LISTENING:
    // Attentive focused eyes with subtle listening squint and clear mouth area
    // for voice dots
    setFace(34, 27, 30, 27, 6, 2, 2);
    faceTgt.glint = 1;
    faceTgt.blush = 0.0f;
    faceTgt.headTilt = -1.2f;
    faceTgt.mouthW = 0;
    break;
  case EMOTION_THINKING:
    switch (thinkMood.load()) {
    case THINK_CURIOUS_LEFT:
      // Human pondering up-left: thoughtful left squint, open right eye, quiet pensive lip
      setFace(30, 23, 29, 29, 6, 4, 2, 0);
      faceTgt.wR = 1.05f;
      faceTgt.hR = 1.24f;
      faceTgt.lidInR = 1.0f;
      faceTgt.lidOutR = 1.0f;
      faceTgt.cheekR = 0.0f;
      faceTgt.glint = 1;
      faceTgt.headTilt = -1.8f;
      faceTgt.mouthW = 13;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.08f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.96f;
      break;
    case THINK_DEEP_CALCULATE:
      // Deep concentration: relaxed lowered brows, tight focused mouth
      setFace(34, 22, 30, 29, 6, 4, 2, 1);
      faceTgt.headTilt = 0.8f;
      faceTgt.mouthW = 11;
      faceTgt.mouthH = 1;
      faceTgt.mouthCurve = -0.06f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.88f;
      break;
    case THINK_RECALL_SKY:
      // Memory recall: soft upward stare, calm slightly-pursed lips
      setFace(32, 27, 29, 29, 7, 2, 1);
      faceTgt.glint = 1;
      faceTgt.headTilt = -1.4f;
      faceTgt.mouthW = 10;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.06f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 1.04f;
      break;
    case THINK_PUZZLED_TILT:
      // Hand-on-chin wonder: tilted head, raised left brow, narrowed right brow
      setFace(33, 31, 30, 28, 6, 0, 2);
      faceTgt.hR = 0.72f;
      faceTgt.lidInR = 5.0f;
      faceTgt.lidOutR = 2.0f;
      faceTgt.glint = 1;
      faceTgt.headTilt = -2.6f;
      faceTgt.mouthW = 13;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = -0.10f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.95f;
      break;
    case THINK_AHA_BREW:
      // Quiet realization: focused eyes with bright glint & subtle knowing half-smile
      setFace(33, 26, 30, 29, 6, 3, 1, 2);
      faceTgt.glint = 1;
      faceTgt.headTilt = 1.8f;
      faceTgt.mouthW = 16;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.30f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.94f;
      break;
    case THINK_QUIZZICAL_RIGHT:
    default:
      // Classic pensive quizzical look: Left eye open, Right eye lightly narrowed
      setFace(32, 29, 29, 29, 6, 1, 1);
      faceTgt.wR = 0.90f;
      faceTgt.hR = 0.72f;
      faceTgt.lidInR = 5.0f;
      faceTgt.lidOutR = 3.0f;
      faceTgt.cheekR = 2.0f;
      faceTgt.headTilt = 1.6f;
      faceTgt.mouthW = 14;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.25f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.92f;
      break;
    }
    break;
  case EMOTION_SPEAKING:
    setFace(34, 30, 30, 24, 6);
    faceTgt.glint = 1;
    faceTgt.mouthW = 16;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.35f;
    break;
  case EMOTION_HAPPY:
    // Clean, full open gleaming eyes (no bottom cheek-slice or diagonal blush)
    // paired with a crisp rounded open ':D' smile
    setFace(36, 33, 30, 27, 7);
    faceTgt.glint = 1;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 6;
    faceTgt.mouthCurve = 0.58f;
    faceTgt.mouthY = -1;
    faceTgt.pupilScale = 1.18f;
    break;
  case EMOTION_EXCITED:
    // Wide starry-eyed thrill with rosy blush, big open ':D' grin & corner
    // sparkles (no bottom cheek slice)
    setFace(38, 38, 31, 27, 8, 0, 0, 0, 0.50f);
    faceTgt.glint = 1;
    faceTgt.mouthW = 26;
    faceTgt.mouthH = 7;
    faceTgt.mouthCurve = 0.90f;
    faceTgt.pupilScale = 1.24f;
    break;
  case EMOTION_SAD:
    setFace(34, 28, 30, 30, 6, 0, 10);
    faceTgt.gazeLock = true;
    faceTgt.lockY = 3;
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = -0.75f;
    break;
  case EMOTION_CONFUSED:
    setFace(34, 34, 30, 28, 6);
    faceTgt.hR = 0.65f;
    faceTgt.lidInR = 4.0f;
    faceTgt.lidOutR = 2.0f;
    faceTgt.headTilt = -2.5f;
    faceTgt.mouthW = 16;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = -0.2f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    break;
  case EMOTION_ANGRY:
    setFace(34, 30, 30, 30, 5, 12, 0);
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = -0.9f;
    faceTgt.pupilScale = 0.72f;
    break;
  case EMOTION_SLEEPING:
    setFace(30, 3, 30, 34, 1);
    faceTgt.gazeLock = true;
    faceTgt.mouthW = 0;
    faceTgt.mouthH = 0;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.pupilScale = 0.6f;
    break;
  case EMOTION_ERROR:
    setFace(30, 26, 32, 30, 4, 0, 8);
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = -0.4f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 0.80f;
    break;
  case EMOTION_SURPRISED:
    setFace(40, 42, 32, 26, 8);
    faceTgt.glint = 1;
    faceTgt.mouthW = 10;
    faceTgt.mouthH = 8;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.pupilScale = 1.28f;
    break;
  case EMOTION_WINK:
    setFace(34, 32, 30, 29, 6);
    faceTgt.hR = 0.34f;
    faceTgt.cheekR = 16;
    faceTgt.headTilt = 1.5f;
    faceTgt.glint = 1;
    faceTgt.blush = 0.35f;
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.70f;
    faceTgt.mouthStyle = MOUTH_NORMAL;
    faceTgt.pupilScale = 1.15f;
    break;
  case EMOTION_SMUG:
    setFace(34, 28, 30, 30, 6, 9, 4);
    faceTgt.lidInR = 2.0f;
    faceTgt.lidOutR = 1.0f;
    faceTgt.hR = 0.96f;
    faceTgt.headTilt = 1.5f;
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.6f;
    faceTgt.mouthStyle = MOUTH_SMIRK;
    faceTgt.mouthY = 1;
    faceTgt.pupilScale = 0.82f;
    break;
  case EMOTION_CURIOUS:
    // Unmistakable inquisitive look: left brow squinted, right eye popped tall,
    // strong head tilt, tiny 'o' mouth & floating '?'
    setFace(32, 26, 30, 29, 6, 8, 4);
    faceTgt.lidInR = 0.0f;
    faceTgt.lidOutR = 0.0f;
    faceTgt.hR = 1.32f;
    faceTgt.wR = 1.08f;
    faceTgt.headTilt = -3.8f;
    faceTgt.glint = 1;
    faceTgt.mouthW = 10;
    faceTgt.mouthH = 4;
    faceTgt.mouthCurve = 0.10f;
    faceTgt.pupilScale = 1.26f;
    break;
  case EMOTION_BORED:
    setFace(34, 28, 30, 31, 6, 11, 11);
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 1;
    faceTgt.mouthCurve = -0.1f;
    faceTgt.pupilScale = 0.88f;
    break;
  case EMOTION_LAUGHING:
    // Open happy squinted eyes (cheeks pushed up, gleaming pupils visible,
    // no crinkle lines or closed bars)
    setFace(35, 25, 30, 28, 6, 0, 0, 8, 0.0f);
    faceTgt.glint = 1;
    faceTgt.mouthW = 28;
    faceTgt.mouthH = 6;
    faceTgt.mouthCurve = 0.85f;
    faceTgt.mouthStyle = MOUTH_TONGUE;
    faceTgt.pupilScale = 1.15f;
    break;
  case EMOTION_SCARED:
    setFace(38, 42, 32, 27, 8, 1, 5);
    faceTgt.mouthW = 16;
    faceTgt.mouthH = 4;
    faceTgt.mouthCurve = -0.4f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 0.72f;
    break;
  case EMOTION_SUSPICIOUS:
    setFace(36, 15, 30, 30, 5, 4, 4);
    faceTgt.hR = 1.25f;
    faceTgt.lidInR = 6.0f;
    faceTgt.lidOutR = 2.0f;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 1;
    faceTgt.mouthCurve = 0.1f;
    faceTgt.mouthStyle = MOUTH_SMIRK;
    faceTgt.pupilScale = 0.76f;
    break;
  case EMOTION_PROUD:
    setFace(34, 24, 30, 26, 6, 0, 0, 6);
    faceTgt.mouthW = 24;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.55f;
    faceTgt.pupilScale = 1.08f;
    break;
  case EMOTION_DIZZY:
    setFace(38, 36, 31, 26, 7);
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 4;
    faceTgt.mouthCurve = -0.2f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 1.15f;
    break;
  case EMOTION_EVIL:
    setFace(34, 28, 30, 29, 6, 12, 1);
    faceTgt.mouthW = 24;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = 0.85f;
    faceTgt.mouthY = 1;
    faceTgt.pupilScale = 0.75f;
    break;
  case EMOTION_CRYING:
    setFace(33, 27, 29, 28, 7, 1, 8, 5, 0.45f);
    faceTgt.gazeLock = true;
    faceTgt.lockY = 3;
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 5;
    faceTgt.mouthCurve = -0.85f;
    faceTgt.pupilScale = 1.18f;
    break;
  case EMOTION_HEARTS:
    setFace(32, 30, 30, 27, 7);
    faceTgt.glint = 1;
    faceTgt.blush = 0.50f;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.65f;
    faceTgt.pupilScale = 1.25f;
    break;
  case EMOTION_DEAD:
    setFace(34, 30, 31, 27, 6);
    faceTgt.headTilt = 1.5f;
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.mouthY = 1;
    break;
  case EMOTION_COOL:
    setFace(38, 26, 27, 29, 6, 5, 5);
    faceTgt.headTilt = 1.0f;
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.6f;
    faceTgt.mouthStyle = MOUTH_SMIRK;
    faceTgt.mouthY = 1;
    break;
  case EMOTION_SINGING:
    setFace(32, 24, 29, 18, 6, 0, 0, 0, 0.35f);
    faceTgt.glint = 1;
    faceTgt.mouthW = 0;
    faceTgt.mouthH = 0;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.pupilScale = 1.15f;
    break;
  case EMOTION_PARTY:
    setFace(38, 36, 31, 27, 7, 0, 0, 12, 0.7f);
    faceTgt.glint = 1;
    faceTgt.mouthW = 28;
    faceTgt.mouthH = 6;
    faceTgt.mouthCurve = 0.85f;
    faceTgt.mouthStyle = MOUTH_TONGUE;
    faceTgt.pupilScale = 1.25f;
    break;
  case EMOTION_NERVOUS:
    setFace(32, 28, 30, 29, 6, 8, 4);
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = -0.3f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 0.78f;
    break;
  case EMOTION_CUTE:
    setFace(40, 42, 31, 27, 8);
    faceTgt.glint = 1;
    faceTgt.blush = 0.9f;
    faceTgt.headTilt = -1.8f;
    faceTgt.mouthW = 16;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = 0.5f;
    faceTgt.mouthStyle = MOUTH_CAT;
    faceTgt.pupilScale = 1.35f;
    break;
  case EMOTION_PETTED:
    switch (pm) {
    case PET_LOVE:
      setFace(34, 30, 30, 29, 7, 0, 0, 15, 0.9f);
      faceTgt.mouthW = 24;
      faceTgt.mouthH = 3;
      faceTgt.mouthCurve = 0.85f;
      faceTgt.pupilScale = 1.32f;
      break;
    case PET_GIGGLE:
      setFace(34, 30, 30, 29, 7, 0, 0, 13, 0.5f);
      faceTgt.mouthW = 26;
      faceTgt.mouthH = 5;
      faceTgt.mouthCurve = 0.7f;
      faceTgt.pupilScale = 1.15f;
      break;
    case PET_SHY:
      setFace(32, 26, 30, 32, 6, 0, 5, 0, 1.0f);
      faceTgt.gazeLock = true;
      faceTgt.lockX = -5;
      faceTgt.lockY = 4;
      faceTgt.headTilt = -2.0f;
      faceTgt.mouthW = 14;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.4f;
      faceTgt.mouthStyle = MOUTH_CAT;
      faceTgt.pupilScale = 1.20f;
      break;
    case PET_SPARKLE:
      setFace(38, 38, 32, 28, 7);
      faceTgt.glint = 1;
      faceTgt.mouthW = 24;
      faceTgt.mouthH = 6;
      faceTgt.mouthCurve = 0.85f;
      faceTgt.pupilScale = 1.25f;
      break;
    case PET_KISS:
      setFace(34, 32, 30, 29, 6, 0, 0, 0, 0.7f);
      faceTgt.hR = 0.34f;
      faceTgt.cheekR = 14;
      faceTgt.headTilt = 1.5f;
      faceTgt.mouthW = 10;
      faceTgt.mouthH = 5;
      faceTgt.mouthCurve = 0.5f;
      faceTgt.mouthStyle = MOUTH_KISS;
      faceTgt.pupilScale = 1.16f;
      break;
    case PET_CUDDLE:
      setFace(34, 20, 30, 31, 6, 0, 0, 0, 0.6f);
      faceTgt.lidIn = 8;
      faceTgt.lidOut = 8;
      faceTgt.lidInR = 8;
      faceTgt.lidOutR = 8;
      faceTgt.mouthW = 20;
      faceTgt.mouthH = 3;
      faceTgt.mouthCurve = 0.6f;
      faceTgt.pupilScale = 1.22f;
      break;
    case PET_PLAYFUL:
      setFace(36, 30, 30, 28, 7);
      faceTgt.hR = 0.36f;
      faceTgt.cheekR = 12;
      faceTgt.headTilt = -2.0f;
      faceTgt.mouthW = 26;
      faceTgt.mouthH = 5;
      faceTgt.mouthCurve = 0.85f;
      faceTgt.mouthStyle = MOUTH_TONGUE;
      faceTgt.pupilScale = 1.18f;
      break;
    case PET_SLEEPY:
      setFace(34, 18, 30, 31, 6);
      faceTgt.lidIn = 6;
      faceTgt.lidOut = 6;
      faceTgt.lidInR = 6;
      faceTgt.lidOutR = 6;
      faceTgt.mouthW = 16;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.3f;
      faceTgt.gazeLock = true;
      faceTgt.lockY = 3;
      break;
    case PET_PROUD:
      setFace(34, 20, 30, 28, 6);
      faceTgt.lidIn = 5;
      faceTgt.lidOut = 5;
      faceTgt.lidInR = 5;
      faceTgt.lidOutR = 5;
      faceTgt.mouthW = 22;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.4f;
      faceTgt.mouthY = -1;
      faceTgt.gazeLock = true;
      faceTgt.lockY = -2;
      break;
    case PET_SURPRISED:
      // Map to happy sparkle reaction instead of wide-eyed surprise
      setFace(34, 30, 30, 28, 7, 0, 0, 14, 0.3f);
      faceTgt.glint = 1;
      faceTgt.mouthW = 26;
      faceTgt.mouthH = 3;
      faceTgt.mouthCurve = 0.9f;
      break;
    default:
      break;
    }
    break;
  default:
    setFace(34, 32, 30, 29, 6);
    break;
  }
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
  if (emotionAutoReturnAt != 0 && (int32_t)(now - emotionAutoReturnAt) >= 0) {
    s_holdFaceDeadline.store(0);
    emotionAutoReturnAt = 0;
    returnIdleAt = 0;
    setEmotion(EMOTION_IDLE);
    return;
  }
  if (returnIdleAt != 0 && (int32_t)(now - returnIdleAt) >= 0) {
    s_holdFaceDeadline.store(0);
    returnIdleAt = 0;
    setEmotion(EMOTION_IDLE);
    return;
  }
  checkHoldFaceExpiry(now);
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