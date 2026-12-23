#include "face/emotions/FaceEmotionTargets.h"
#include "face/emotions/FaceExpressions.h"
extern std::atomic<ThinkMood> thinkMood;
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


void setFaceUnlocked(float w, float h, float gap, float y, float r,
                            float lidIn, float lidOut, float cheek,
                            float blush) {
  // HI10: reject non-finite targets so malformed values never corrupt the active face
  if (!isfinite(w) || !isfinite(h) || !isfinite(gap) || !isfinite(y) ||
      !isfinite(r) || !isfinite(lidIn) || !isfinite(lidOut) ||
      !isfinite(cheek) || !isfinite(blush)) {
    return;
  }
  w = fmaxf(2.0f, fminf((float)SCREEN_WIDTH, w));
  h = fmaxf(0.0f, fminf((float)SCREEN_HEIGHT, h));
  gap = fmaxf(0.0f, fminf((float)SCREEN_WIDTH, gap));
  y = fmaxf(0.0f, fminf((float)SCREEN_HEIGHT, y));
  r = fmaxf(0.0f, fminf(24.0f, r));
  lidIn = fmaxf(-20.0f, fminf(30.0f, lidIn));
  lidOut = fmaxf(-20.0f, fminf(30.0f, lidOut));
  cheek = fmaxf(0.0f, fminf(24.0f, cheek));
  blush = fmaxf(0.0f, fminf(1.0f, blush));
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

void blendFaceTargetsWithNeutral(float intensity) {
  if (intensity >= 0.99f)
    return;
  if (intensity < 0.0f)
    intensity = 0.0f;
  // Neutral reference (IDLE baseline, scaled for SH1106 if active)
  FaceState neutral = {};
  float nw, nh, ngap, ny, nr;
#if OLED_DRIVER_SH1106
  getIdleEyeScaledGeometry(true, nw, nh, ngap, ny, nr);
#else
  getIdleEyeScaledGeometry(false, nw, nh, ngap, ny, nr);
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

void faceTargetsForEmotionUnlocked(Emotion e, PetMood pm) {
  auto setFace = [&](float w, float h, float gap, float y, float r,
                     float lidIn = 0, float lidOut = 0, float cheek = 0,
                     float blush = 0) {
    setFaceUnlocked(w, h, gap, y, r, lidIn, lidOut, cheek, blush);
  };
  switch (e) {
  case EMOTION_IDLE:
    setFace(IDLE_EYE_RAW_W, IDLE_EYE_RAW_H, IDLE_EYE_RAW_GAP,
            IDLE_EYE_RAW_Y, IDLE_EYE_RAW_R);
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
    // Pure-face asymmetric squeezed thinking variants (NO brows, NO props; idle H=32)
    switch (thinkMood.load()) {
    case THINK_RECALL:
      // 1. Recall: L ~78% (25), R ~38% (12), gaze up-left, mouth pulled left, slight left tilt
      setFace(33, 25, 29, 29, 6, 1, 1);
      faceTgt.hR = 0.48f;
      faceTgt.glint = 1;
      faceTgt.headTilt = -1.6f;
      faceTgt.mouthW = 12;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = -0.08f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.96f;
      break;
    case THINK_IMAGINE:
      // 2. Imagine: L ~38% (12), R ~78% (25), gaze up-right, soft smile, slight right tilt
      setFace(33, 12, 29, 29, 6, 1, 1);
      faceTgt.hR = 2.08f;
      faceTgt.glint = 1;
      faceTgt.headTilt = 1.6f;
      faceTgt.mouthW = 15;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.42f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 1.00f;
      break;
    case THINK_CALCULATE:
      // 3. Calculate: L ~52% (17), R ~42% (13), gaze up L-R scan, flat tight mouth line
      setFace(34, 17, 30, 29, 5, 2, 1);
      faceTgt.hR = 0.78f;
      faceTgt.glint = 1;
      faceTgt.headTilt = 0.0f;
      faceTgt.mouthW = 11;
      faceTgt.mouthH = 1;
      faceTgt.mouthCurve = 0.0f;
      faceTgt.mouthStyle = MOUTH_NORMAL;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.88f;
      break;
    case THINK_DEEP_SQUEEZE:
      // 4. Deep Squeeze: L ~34% (11), R ~46% (15), gaze up-center, small 'o' mouth
      setFace(34, 11, 30, 30, 5, 1, 1);
      faceTgt.hR = 1.36f;
      faceTgt.glint = 1;
      faceTgt.headTilt = 0.0f;
      faceTgt.mouthW = 6;
      faceTgt.mouthH = 5;
      faceTgt.mouthCurve = 0.0f;
      faceTgt.mouthStyle = MOUTH_KISS;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.88f;
      break;
    case THINK_HMM:
      // 5. Hmm: L ~88% (28), R slit ~28% (9), gaze up-left, asymmetric lip-bite, strong left tilt
      setFace(33, 28, 30, 29, 6, 0, 1);
      faceTgt.hR = 0.32f;
      faceTgt.glint = 1;
      faceTgt.headTilt = -2.4f;
      faceTgt.mouthW = 12;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = -0.18f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.94f;
      break;
    case THINK_HMM_MIRROR:
      // 6. Hmm Mirror: L slit ~28% (9), R ~88% (28), gaze up-right, mouth right, strong right tilt
      setFace(33, 9, 30, 29, 6, 1, 0);
      faceTgt.hR = 3.11f;
      faceTgt.glint = 1;
      faceTgt.headTilt = 2.4f;
      faceTgt.mouthW = 12;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = -0.10f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.94f;
      break;
    case THINK_SMUG_IDEA:
      // 7. Smug Idea: L ~62% (20), R ~45% (14), gaze side-up right, smirk, slight right tilt
      setFace(33, 20, 30, 28, 6, 1, 1);
      faceTgt.hR = 0.70f;
      faceTgt.glint = 1;
      faceTgt.headTilt = 1.6f;
      faceTgt.mouthW = 16;
      faceTgt.mouthH = 2;
      faceTgt.mouthCurve = 0.45f;
      faceTgt.mouthStyle = MOUTH_SMIRK;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.92f;
      break;
    case THINK_PUZZLED:
    default:
      // 8. Puzzled: L ~45% (14), R ~82% (26), gaze up-left -> center, wavy mouth, strongest tilt
      setFace(33, 14, 30, 29, 6, 1, 1);
      faceTgt.hR = 1.86f;
      faceTgt.glint = 1;
      faceTgt.headTilt = -3.2f;
      faceTgt.mouthW = 15;
      faceTgt.mouthH = 3;
      faceTgt.mouthCurve = 0.0f;
      faceTgt.mouthStyle = MOUTH_WAVY;
      faceTgt.mouthY = 1;
      faceTgt.pupilScale = 0.96f;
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
    // Max lid-height asymmetry + wavy mouth (rectangular eyes, no X/spiral)
    setFace(32, 28, 32, 30, 5, 0, 10);
    faceTgt.hR = 0.62f;
    faceTgt.lidInR = 10.0f;
    faceTgt.lidOutR = 2.0f;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = -0.45f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 0.78f;
    break;
  case EMOTION_SURPRISED:
    // Big rect + SMALL pupil + round O mouth
    setFace(40, 42, 32, 26, 8);
    faceTgt.glint = 1;
    faceTgt.mouthW = 10;
    faceTgt.mouthH = 8;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.pupilScale = 0.68f;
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
    // Squeezed thin rectangular slits + tongue + blush
    setFace(36, 12, 30, 28, 4, 0, 0, 6, 0.55f);
    faceTgt.glint = 0;
    faceTgt.mouthW = 28;
    faceTgt.mouthH = 7;
    faceTgt.mouthCurve = 0.90f;
    faceTgt.mouthStyle = MOUTH_TONGUE;
    faceTgt.pupilScale = 1.0f;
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
    // Closed droopy rectangular slits + crying mouth
    setFace(34, 5, 29, 29, 2, 0, 2, 0, 0.55f);
    faceTgt.gazeLock = true;
    faceTgt.lockY = 3;
    faceTgt.mouthW = 22;
    faceTgt.mouthH = 6;
    faceTgt.mouthCurve = -0.90f;
    faceTgt.pupilScale = 1.0f;
    break;
  case EMOTION_HEARTS:
    // Big rect + big pupil + blush + cat mouth (NO heart-shaped eyes)
    setFace(38, 38, 30, 27, 8, 0, 0, 0, 0.70f);
    faceTgt.glint = 1;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = 0.65f;
    faceTgt.mouthStyle = MOUTH_CAT;
    faceTgt.pupilScale = 1.32f;
    break;
  case EMOTION_DEAD:
    // Closed rectangular slits + tilt (no sustained X eyes)
    setFace(34, 3, 31, 31, 1);
    faceTgt.headTilt = 2.0f;
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 4;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.mouthStyle = MOUTH_TONGUE;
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
    // Asymmetry: left slit, right wide-open + tongue + blush
    setFace(36, 14, 31, 27, 6, 0, 0, 4, 0.70f);
    faceTgt.hR = 2.4f;
    faceTgt.cheekR = 0;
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
  case EMOTION_WHISPER:
    // Side-glance, one eye squint, small O mouth, lean-in
    setFace(34, 24, 31, 30, 7, 1, 2);
    faceTgt.gazeLock = true;
    faceTgt.lockX = 5;
    faceTgt.lockY = 1;
    faceTgt.headTilt = 2.0f;
    faceTgt.mouthW = 8;
    faceTgt.mouthH = 6;
    faceTgt.mouthCurve = 0.0f;
    faceTgt.mouthStyle = MOUTH_NORMAL;
    faceTgt.pupilScale = 1.12f;
    break;
  case EMOTION_CALM:
    // Half-closed eyes, soft smile, serene posture
    setFace(34, 18, 32, 32, 8);
    faceTgt.blush = 0.25f;
    faceTgt.mouthW = 18;
    faceTgt.mouthH = 2;
    faceTgt.mouthCurve = 0.45f;
    faceTgt.mouthStyle = MOUTH_NORMAL;
    faceTgt.pupilScale = 1.0f;
    break;
  case EMOTION_TIRED:
    // Asymmetric lids, yawn mouth, sleepy droop
    setFace(34, 13, 33, 31, 7, 0, 2);
    faceTgt.headTilt = -2.2f;
    faceTgt.mouthW = 14;
    faceTgt.mouthH = 8;
    faceTgt.mouthCurve = -0.15f;
    faceTgt.mouthStyle = MOUTH_NORMAL;
    faceTgt.pupilScale = 0.85f;
    break;
  case EMOTION_SHY:
    // Promoted from PET_SHY: blush hatch, gaze avert + tilt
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
  case EMOTION_CARING:
    // Soft inner brows, large pupils, light blush, gentle smile
    setFace(38, 36, 31, 29, 8, 2, 0, 0, 0.55f);
    faceTgt.glint = 1;
    faceTgt.headTilt = 1.6f;
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 3;
    faceTgt.mouthCurve = 0.65f;
    faceTgt.mouthStyle = MOUTH_NORMAL;
    faceTgt.pupilScale = 1.32f;
    break;
  case EMOTION_SHIVER:
    // Squeezed rect eyes, gaze offset side, small wavy mouth (tremble in FaceMotion)
    setFace(34, 16, 30, 30, 5, 6, 6);
    faceTgt.gazeLock = true;
    faceTgt.lockX = -2.5f;
    faceTgt.lockY = 0.0f;
    faceTgt.mouthW = 20;
    faceTgt.mouthH = 4;
    faceTgt.mouthCurve = -0.2f;
    faceTgt.mouthStyle = MOUTH_WAVY;
    faceTgt.pupilScale = 0.80f;
    break;
  default:
    setFace(34, 32, 30, 29, 6);
    break;
  }
}
