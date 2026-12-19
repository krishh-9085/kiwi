#include "face/render/FaceMotion.h"
#include "face/render/FaceRenderer.h"
#include "face/idle/FaceCameos.h"
#include "face/core/FaceMath.h"
#include "face/render/FaceMouth.h"
#include "face/render/FaceSpecialEyes.h"
#include "face/core/SpringValue.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/core/FaceMath.h"
#include "face/render/FaceSkins.h"
#include "face/emotions/MoodState.h"
#include "face/core/Noise1D.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/touch/TouchController.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// Q15 fixed-point dual-harmonic organic breathing (sin(wt) +
// 0.15*sin(2.3wt+phi))

static float organicBreathNorm(uint32_t now, Emotion em, PetMood pm) {
  static uint32_t s_lastBreathAt = 0;
  static uint32_t s_phase1Q16 = 0;
  static uint32_t s_phase2Q16 = (105UL << 16); // non-zero phase offset phi

  uint32_t dtMs = (s_lastBreathAt == 0) ? 33UL : (now - s_lastBreathAt);
  s_lastBreathAt = now;
  if (dtMs > 120UL)
    dtMs = 120UL;

  uint16_t speedPct = 100U;
  if (idleSleepyDroop > 0.5f || em == EMOTION_BORED ||
      (em == EMOTION_PETTED && pm == PET_SLEEPY)) {
    speedPct = 68U; // slow sleepy breath
  } else if (em == EMOTION_CURIOUS || em == EMOTION_EXCITED ||
             em == EMOTION_NERVOUS) {
    speedPct = 128U; // slightly brisker curious/excited breath
  }
  if (reducedMotionEnabled.load()) {
    speedPct = 75U;
  }

  // 256 bins / 3200 ms -> 5243 in Q16 per ms; 2.3x -> 12059 in Q16 per ms
  s_phase1Q16 += (uint32_t)(((uint64_t)dtMs * 5243ULL * speedPct) / 100ULL);
  s_phase2Q16 += (uint32_t)(((uint64_t)dtMs * 12059ULL * speedPct) / 100ULL);

  uint8_t idx1 = (uint8_t)((s_phase1Q16 >> 16) & 0xFFU);
  uint8_t idx2 = (uint8_t)((s_phase2Q16 >> 16) & 0xFFU);
  int32_t q15Mix = (int32_t)sinQ15(idx1) + (((int32_t)sinQ15(idx2) * 38L) >> 8);
  return clampf((float)q15Mix * (1.0f / 37682.0f), -1.0f, 1.0f);
}

// sin()/cos() of (t / div) that stay precise after days of uptime: the phase is
// reduced with integer arithmetic before it ever reaches a float.

float s_mouthMorphGain = 1.0f;
static uint8_t s_mouthStyleActive = MOUTH_NORMAL;
static float velW = 0.0f, velH = 0.0f, velGap = 0.0f, velY = 0.0f;

#if !USE_SPRING_FACE_ANIM
static void springStep(float &x, float &v, float tgt, float omega, float zeta,
                       float dt) {
  if (!isfinite(tgt))
    return;
  if (!isfinite(x) || !isfinite(v) || !isfinite(dt) || !isfinite(omega) ||
      !isfinite(zeta)) {
    x = tgt;
    v = 0.0f;
    return;
  }
  float left = dt;
  while (left > 0.0001f) {
    float h = left > 0.008f ? 0.008f : left;
    float a = omega * omega * (tgt - x) - 2.0f * zeta * omega * v;
    v += a * h;
    x += v * h;
    left -= h;
  }
  if (!isfinite(x) || !isfinite(v)) {
    x = tgt;
    v = 0.0f;
  }
}
#endif
float s_spkAmpEye = 0.0f, s_spkStressEye = 0.0f;

#if USE_SPRING_FACE_ANIM
static Emotion s_prevGestureEmotion = EMOTION_IDLE;
static Emotion s_gestureEmotion = EMOTION_IDLE;
static uint32_t s_gestureStartAt = 0;
static bool s_gestureActive = false;

static bool isBigGestureEmotion(Emotion e) {
  return e == EMOTION_HAPPY || e == EMOTION_EXCITED ||
         e == EMOTION_LAUGHING || e == EMOTION_SURPRISED ||
         e == EMOTION_SCARED || e == EMOTION_ANGRY || e == EMOTION_PARTY;
}
#endif

#if USE_SPRING_FACE_ANIM
struct FaceSpringBank {
  bool initialized = false;
  SpringValue w, h, gap, y, r, wR, hR;
  SpringValue lidIn, lidOut, lidInR, lidOutR;
  SpringValue cheek, cheekR, blush;
  SpringValue headTilt, glint, pupilScale;
  SpringValue mouthW, mouthH, mouthCurve, mouthY;
  SpringValue gazeX, gazeY;

  void initFrom(const FaceState &s) {
    w.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    h.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    gap.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    y.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    r.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    wR.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);
    hR.setOmegaZeta(SPRING_EYE_SIZE_OMEGA, SPRING_EYE_SIZE_ZETA);

    lidIn.setOmegaZeta(SPRING_EYELID_OMEGA, SPRING_EYELID_ZETA);
    lidOut.setOmegaZeta(SPRING_EYELID_OMEGA, SPRING_EYELID_ZETA);
    lidInR.setOmegaZeta(SPRING_EYELID_OMEGA, SPRING_EYELID_ZETA);
    lidOutR.setOmegaZeta(SPRING_EYELID_OMEGA, SPRING_EYELID_ZETA);

    cheek.setOmegaZeta(SPRING_CHEEK_OMEGA, SPRING_CHEEK_ZETA);
    cheekR.setOmegaZeta(SPRING_CHEEK_OMEGA, SPRING_CHEEK_ZETA);
    blush.setOmegaZeta(SPRING_BLUSH_OMEGA, SPRING_BLUSH_ZETA);

    headTilt.setOmegaZeta(SPRING_TILT_OMEGA, SPRING_TILT_ZETA);
    glint.setOmegaZeta(SPRING_EYELID_OMEGA, 0.95f);
    pupilScale.setOmegaZeta(SPRING_PUPIL_OMEGA, SPRING_PUPIL_ZETA);

    mouthW.setOmegaZeta(SPRING_MOUTH_OMEGA, SPRING_MOUTH_ZETA);
    mouthH.setOmegaZeta(SPRING_MOUTH_OMEGA, SPRING_MOUTH_ZETA);
    mouthCurve.setOmegaZeta(SPRING_MOUTH_OMEGA, SPRING_MOUTH_ZETA);
    mouthY.setOmegaZeta(SPRING_MOUTH_OMEGA, SPRING_MOUTH_ZETA);

    gazeX.setOmegaZeta(SPRING_GAZE_OMEGA, SPRING_GAZE_ZETA);
    gazeY.setOmegaZeta(SPRING_GAZE_OMEGA, SPRING_GAZE_ZETA);

    snapAll(s);
    initialized = true;
  }

  void snapAll(const FaceState &s) {
    w.snap(s.w);
    h.snap(s.h);
    gap.snap(s.gap);
    y.snap(s.y);
    r.snap(s.r);
    wR.snap(s.wR);
    hR.snap(s.hR);
    lidIn.snap(s.lidIn);
    lidOut.snap(s.lidOut);
    lidInR.snap(s.lidInR);
    lidOutR.snap(s.lidOutR);
    cheek.snap(s.cheek);
    cheekR.snap(s.cheekR);
    blush.snap(s.blush);
    headTilt.snap(s.headTilt);
    glint.snap(s.glint);
    pupilScale.snap(s.pupilScale);
    mouthW.snap(s.mouthW);
    mouthH.snap(s.mouthH);
    mouthCurve.snap(s.mouthCurve);
    mouthY.snap(s.mouthY);
    gazeX.snap(0.0f);
    gazeY.snap(0.0f);
  }
};
static FaceSpringBank s_faceSprings;
#endif

static void stepFace(const FaceRenderState &rs, float dt) {
  const FaceState &tgt = rs.tgt;

#if USE_SPRING_FACE_ANIM
  if (!s_faceSprings.initialized) {
    s_faceSprings.initFrom(tgt);
    faceNow = tgt;
    return;
  }

  // Tune eye-size spring speed by emotion energy while keeping overshoot bounded
  float sizeOmega = SPRING_EYE_SIZE_OMEGA;
  float sizeZeta = SPRING_EYE_SIZE_ZETA;
  float lidZeta = SPRING_EYELID_ZETA;
  float cheekZeta = SPRING_CHEEK_ZETA;
  if (rs.emotion == EMOTION_SURPRISED || rs.emotion == EMOTION_SCARED ||
      rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PARTY) {
    sizeOmega = 18.0f;
    sizeZeta = 0.86f;
  } else if (rs.emotion == EMOTION_BORED || rs.emotion == EMOTION_SAD ||
             rs.emotion == EMOTION_CRYING || rs.emotion == EMOTION_SLEEPING) {
#if FACE_MOVEMENT_POLISH
    if (rs.emotion == EMOTION_SAD || rs.emotion == EMOTION_CRYING) {
      sizeOmega = 9.5f;
      sizeZeta = 1.02f;
      lidZeta = 1.00f;
      cheekZeta = 1.00f;
    } else {
      sizeOmega = 11.5f;
      sizeZeta = 0.95f;
    }
#else
    sizeOmega = 11.5f;
    sizeZeta = 0.95f;
#endif
  }

  // Step 3: Anticipation (first 95ms opposite offset) + follow-through (~5-10% overshoot settle)
  FaceState adjTgt = tgt;
  if (s_gestureActive) {
    uint32_t gElapsed = (uint32_t)(millis() - s_gestureStartAt);
    if (gElapsed < 95UL) {
      if (s_gestureEmotion == EMOTION_SURPRISED ||
          s_gestureEmotion == EMOTION_SCARED) {
        adjTgt.lidIn += 3.5f;
        adjTgt.lidOut += 3.5f;
        adjTgt.lidInR += 3.5f;
        adjTgt.lidOutR += 3.5f;
        adjTgt.h = fmaxf(8.0f, adjTgt.h - 4.0f);
      } else if (s_gestureEmotion == EMOTION_ANGRY) {
        adjTgt.h += 3.0f;
        adjTgt.lidIn = fmaxf(0.0f, adjTgt.lidIn - 4.0f);
        adjTgt.lidInR = fmaxf(0.0f, adjTgt.lidInR - 4.0f);
      } else {
        // HAPPY / EXCITED / LAUGHING / PARTY: subtle squash dip before pop
        adjTgt.h = fmaxf(8.0f, adjTgt.h - 3.0f);
        adjTgt.cheek = fmaxf(0.0f, adjTgt.cheek - 2.0f);
        adjTgt.cheekR = fmaxf(0.0f, adjTgt.cheekR - 2.0f);
        adjTgt.mouthH = fmaxf(1.0f, adjTgt.mouthH - 2.0f);
      }
    } else if (gElapsed < 420UL) {
      // Slightly underdamped follow-through (~5-10% elastic overshoot settle)
#if FACE_MOVEMENT_POLISH
      if (s_gestureEmotion == EMOTION_HAPPY ||
          s_gestureEmotion == EMOTION_EXCITED ||
          s_gestureEmotion == EMOTION_PARTY) {
        sizeZeta = 0.62f;
        lidZeta = 0.68f;
        cheekZeta = 0.68f;
      } else {
        sizeZeta = 0.68f;
        lidZeta = 0.72f;
        cheekZeta = 0.74f;
      }
#else
      sizeZeta = 0.68f;
      lidZeta = 0.72f;
      cheekZeta = 0.74f;
#endif
    } else {
      s_gestureActive = false;
    }
  }
  s_faceSprings.w.setOmegaZeta(sizeOmega, sizeZeta);
  s_faceSprings.h.setOmegaZeta(sizeOmega, sizeZeta);
  s_faceSprings.gap.setOmegaZeta(sizeOmega, sizeZeta);
  s_faceSprings.y.setOmegaZeta(sizeOmega, sizeZeta);
  s_faceSprings.lidIn.setOmegaZeta(SPRING_EYELID_OMEGA, lidZeta);
  s_faceSprings.lidOut.setOmegaZeta(SPRING_EYELID_OMEGA, lidZeta);
  s_faceSprings.lidInR.setOmegaZeta(SPRING_EYELID_OMEGA, lidZeta);
  s_faceSprings.lidOutR.setOmegaZeta(SPRING_EYELID_OMEGA, lidZeta);
  s_faceSprings.cheek.setOmegaZeta(SPRING_CHEEK_OMEGA, cheekZeta);
  s_faceSprings.cheekR.setOmegaZeta(SPRING_CHEEK_OMEGA, cheekZeta);

  s_faceSprings.w.target = adjTgt.w;
  s_faceSprings.h.target = adjTgt.h;
  s_faceSprings.gap.target = adjTgt.gap;
  s_faceSprings.y.target = adjTgt.y;
  s_faceSprings.r.target = adjTgt.r;
  s_faceSprings.wR.target = adjTgt.wR;
  s_faceSprings.hR.target = adjTgt.hR;
  s_faceSprings.lidIn.target = adjTgt.lidIn;
  s_faceSprings.lidOut.target = adjTgt.lidOut;
  s_faceSprings.lidInR.target = adjTgt.lidInR;
  s_faceSprings.lidOutR.target = adjTgt.lidOutR;
  s_faceSprings.cheek.target = adjTgt.cheek;
  s_faceSprings.cheekR.target = adjTgt.cheekR;
  s_faceSprings.blush.target = adjTgt.blush;
  s_faceSprings.headTilt.target = adjTgt.headTilt;
  s_faceSprings.glint.target = adjTgt.glint;
  s_faceSprings.pupilScale.target = adjTgt.pupilScale;
  s_faceSprings.mouthW.target = adjTgt.mouthW;
  s_faceSprings.mouthH.target = adjTgt.mouthH;
  s_faceSprings.mouthCurve.target = adjTgt.mouthCurve;
  s_faceSprings.mouthY.target = adjTgt.mouthY;

  s_faceSprings.w.stepClamped(dt, 2.0f, 52.0f);
  s_faceSprings.h.stepClamped(dt, 0.0f, 52.0f);
  s_faceSprings.gap.stepClamped(dt, 16.0f, 44.0f);
  s_faceSprings.y.stepClamped(dt, 10.0f, 48.0f);
  s_faceSprings.r.stepClamped(dt, 0.0f, 14.0f);
  s_faceSprings.wR.stepClamped(dt, 0.2f, 2.0f);
  s_faceSprings.hR.stepClamped(dt, 0.1f, 2.0f);
  s_faceSprings.lidIn.stepClamped(dt, 0.0f, 24.0f);
  s_faceSprings.lidOut.stepClamped(dt, 0.0f, 24.0f);
  s_faceSprings.lidInR.stepClamped(dt, 0.0f, 24.0f);
  s_faceSprings.lidOutR.stepClamped(dt, 0.0f, 24.0f);
  s_faceSprings.cheek.stepClamped(dt, 0.0f, 22.0f);
  s_faceSprings.cheekR.stepClamped(dt, 0.0f, 22.0f);
  s_faceSprings.blush.stepClamped(dt, 0.0f, 1.0f);
  s_faceSprings.headTilt.stepClamped(dt, -8.0f, 8.0f);
  s_faceSprings.glint.stepClamped(dt, 0.0f, 1.0f);
  s_faceSprings.pupilScale.stepClamped(dt, 0.50f, 1.60f);
  s_faceSprings.mouthW.stepClamped(dt, 0.0f, 36.0f);
  s_faceSprings.mouthH.stepClamped(dt, 0.0f, 16.0f);
  s_faceSprings.mouthCurve.stepClamped(dt, -1.2f, 1.2f);
  s_faceSprings.mouthY.stepClamped(dt, -6.0f, 6.0f);

  faceNow.w = s_faceSprings.w.value;
  faceNow.h = s_faceSprings.h.value;
  faceNow.gap = s_faceSprings.gap.value;
  faceNow.y = s_faceSprings.y.value;
  faceNow.r = s_faceSprings.r.value;
  faceNow.wR = s_faceSprings.wR.value;
  faceNow.hR = s_faceSprings.hR.value;
  faceNow.lidIn = s_faceSprings.lidIn.value;
  faceNow.lidOut = s_faceSprings.lidOut.value;
  faceNow.lidInR = s_faceSprings.lidInR.value;
  faceNow.lidOutR = s_faceSprings.lidOutR.value;
  faceNow.cheek = s_faceSprings.cheek.value;
  faceNow.cheekR = s_faceSprings.cheekR.value;
  faceNow.blush = s_faceSprings.blush.value;
  faceNow.headTilt = s_faceSprings.headTilt.value;
  faceNow.glint = s_faceSprings.glint.value;
  faceNow.pupilScale = s_faceSprings.pupilScale.value;
  faceNow.mouthW = s_faceSprings.mouthW.value;
  faceNow.mouthH = s_faceSprings.mouthH.value;
  faceNow.mouthCurve = s_faceSprings.mouthCurve.value;
  faceNow.mouthY = s_faceSprings.mouthY.value;

  if (s_mouthStyleActive != tgt.mouthStyle) {
    s_mouthMorphGain = approach(s_mouthMorphGain, 0.0f, 11.0f, dt);
    if (s_mouthMorphGain <= 0.08f) {
      s_mouthStyleActive = tgt.mouthStyle;
    }
  } else {
    s_mouthMorphGain = approach(s_mouthMorphGain, 1.0f, 11.0f, dt);
  }
  faceNow.mouthStyle = s_mouthStyleActive;
#else
  float omega = 15.5f;
  float zeta = 0.94f;
  if (rs.emotion == EMOTION_SURPRISED || rs.emotion == EMOTION_SCARED ||
      rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PARTY) {
    omega = 18.5f;
    zeta = 0.88f;
  } else if (rs.emotion == EMOTION_BORED || rs.emotion == EMOTION_SAD ||
             rs.emotion == EMOTION_CRYING || rs.emotion == EMOTION_SLEEPING) {
    omega = 12.0f;
    zeta = 0.96f;
  }

  springStep(faceNow.w, velW, tgt.w, omega, zeta, dt);
  springStep(faceNow.h, velH, tgt.h, omega, zeta, dt);
  springStep(faceNow.gap, velGap, tgt.gap, omega, zeta, dt);
  springStep(faceNow.y, velY, tgt.y, omega, zeta, dt);
  if (!isfinite(faceNow.w) || faceNow.w < 2.0f)
    faceNow.w = 2.0f;
  if (!isfinite(faceNow.h) || faceNow.h < 0.0f)
    faceNow.h = 0.0f;

  // Unified smooth morph curve so lids, cheeks, corners, tilt, pupils & mouth
  // glide together in one seamless flow without snappy overshoot or lag.
  const float kR = 1.0f - expf(-9.0f * dt);
  faceNow.r = approachK(faceNow.r, tgt.r, kR);
  faceNow.lidIn = approachK(faceNow.lidIn, tgt.lidIn, kR);
  faceNow.lidOut = approachK(faceNow.lidOut, tgt.lidOut, kR);
  faceNow.lidInR = approachK(faceNow.lidInR, tgt.lidInR, kR);
  faceNow.lidOutR = approachK(faceNow.lidOutR, tgt.lidOutR, kR);
  faceNow.cheek = approachK(faceNow.cheek, tgt.cheek, kR);
  faceNow.cheekR = approachK(faceNow.cheekR, tgt.cheekR, kR);
  faceNow.hR = approachK(faceNow.hR, tgt.hR, kR);
  faceNow.wR = approachK(faceNow.wR, tgt.wR, kR);
  faceNow.headTilt = approachK(faceNow.headTilt, tgt.headTilt, kR);
  faceNow.glint = approachK(faceNow.glint, tgt.glint, kR);
  faceNow.blush = approach(faceNow.blush, tgt.blush, 4.5f, dt);
  faceNow.mouthW = approachK(faceNow.mouthW, tgt.mouthW, kR);
  faceNow.mouthH = approachK(faceNow.mouthH, tgt.mouthH, kR);
  faceNow.mouthCurve = approachK(faceNow.mouthCurve, tgt.mouthCurve, kR);
  faceNow.mouthY = approachK(faceNow.mouthY, tgt.mouthY, kR);
  if (s_mouthStyleActive != tgt.mouthStyle) {
    s_mouthMorphGain = approach(s_mouthMorphGain, 0.0f, 11.0f, dt);
    if (s_mouthMorphGain <= 0.08f) {
      s_mouthStyleActive = tgt.mouthStyle;
    }
  } else {
    s_mouthMorphGain = approach(s_mouthMorphGain, 1.0f, 11.0f, dt);
  }
  faceNow.mouthStyle = s_mouthStyleActive;
  faceNow.pupilScale = approachK(faceNow.pupilScale, tgt.pupilScale, kR);
#endif
}


void initOrSnapFaceMotion(const FaceState &tgt) {
#if USE_SPRING_FACE_ANIM
  s_gestureActive = false;
  s_prevGestureEmotion = currentEmotion.load();
  if (!s_faceSprings.initialized) {
    s_faceSprings.initFrom(tgt);
  } else {
    s_faceSprings.snapAll(tgt);
  }
#endif
  velW = velH = velGap = velY = 0.0f;
  s_mouthStyleActive = tgt.mouthStyle;
  s_mouthMorphGain = 1.0f;
}

void onEmotionMotionChange(Emotion em, uint32_t now) {
#if USE_SPRING_FACE_ANIM
  if (em != s_prevGestureEmotion) {
    s_prevGestureEmotion = em;
    if (!reducedMotionEnabled.load() && isBigGestureEmotion(em) &&
        (uint32_t)(now - s_gestureStartAt) >= 350UL) {
      s_gestureActive = true;
      s_gestureEmotion = em;
      s_gestureStartAt = now;
    } else {
      s_gestureActive = false;
    }
  }
#else
  (void)em;
  (void)now;
#endif
}

void stepFaceMotion(const FaceRenderState &rs, float dt) {
  stepFace(rs, dt);
}

void stepFaceGaze(float tx, float ty, float dt) {
#if USE_SPRING_FACE_ANIM
  s_faceSprings.gazeX.target = tx;
  s_faceSprings.gazeY.target = ty;
  s_faceSprings.gazeX.stepClamped(dt, -12.0f, 12.0f);
  s_faceSprings.gazeY.stepClamped(dt, -8.0f, 8.0f);
  gazeX = s_faceSprings.gazeX.value;
  gazeY = s_faceSprings.gazeY.value;
#else
  static float velGazeX = 0.0f, velGazeY = 0.0f;
  const float SACCADE_OMEGA = 32.0f;
  const float SACCADE_ZETA = 0.68f;
  springStep(gazeX, velGazeX, tx, SACCADE_OMEGA, SACCADE_ZETA, dt);
  springStep(gazeY, velGazeY, ty, SACCADE_OMEGA, SACCADE_ZETA, dt);
#endif
}

void computeEmotionBodyOffset(const FaceRenderState &rs, uint32_t now,
                                     bool redMot, bool speechActive,
                                     float &offX, float &offY, float &sc) {
  offX = 0.0f;
  offY = 0.0f;
  sc = 1.0f;
  switch (rs.emotion) {
  case EMOTION_IDLE: {
    // Organic dual-harmonic Q15 breathing + desk sigh offset
    float breath = organicBreathNorm(now, rs.emotion, rs.petMood);
    float bScale = redMot ? 0.60f : 1.0f;
    offY = breath * 0.70f * bScale + idleSighY + idleYawnLiftY;
    sc = 1.0f + 0.02f * breath * bScale;
    break;
  }
  case EMOTION_LISTENING:
    sc = 1.0f + 0.035f * swing(now, 160.0f);
    break;
  case EMOTION_THINKING:
    if (!redMot) {
      switch (rs.thinkMood) {
      case THINK_DEEP_CALCULATE:
        offX = swing(now, 900.0f) * 1.1f;
        sc = 1.0f + 0.015f * swing(now, 500.0f);
        break;
      case THINK_RECALL_SKY:
        offY = -1.0f + swing(now, 1600.0f) * 0.9f;
        break;
      case THINK_PUZZLED_TILT:
        offX = swing(now, 1100.0f) * 1.4f;
        offY = swing(now, 1400.0f) * 0.6f;
        break;
      case THINK_AHA_BREW:
        offY = swing(now, 700.0f) * 0.8f;
        sc = 1.0f + 0.02f * fabsf(swing(now, 700.0f));
        break;
      case THINK_CURIOUS_LEFT:
      case THINK_QUIZZICAL_RIGHT:
      default:
        offY = swing(now, 1400.0f) * 0.7f;
        break;
      }
    }
    break;
  case EMOTION_SPEAKING:
    // Calm conversational nod without continuously ballooning both eyes
    offY = swing(now, 1400.0f) * 0.35f + s_spkAmpEye * 0.75f +
           s_spkStressEye * 0.40f;
    break;
  case EMOTION_EXCITED:
    offY = swing(now, 110.0f) * 2.0f;
    break;
  case EMOTION_ERROR: {
    uint32_t t = now - rs.emotionStartedAt;
    if (t < 800) {
      float damp = 1.0f - (float)t / 800.0f; // shake decays smoothly
      offX = sinf((float)t * 0.11f) * 3.0f * damp;
    }
    break;
  }
  case EMOTION_PETTED: {
    uint32_t t = now - rs.petMoodT0;
    switch (rs.petMood) {
    case PET_LOVE:
      offX = swing(t, 230.0f) * 2.5f;
      break;
    case PET_GIGGLE:
      offY = swing(t, 65.0f) * 2.0f;
      break;
    case PET_SPARKLE:
      sc = 1.0f + 0.05f * swing(t, 90.0f);
      break;
    case PET_CUDDLE:
      sc = 1.0f + 0.02f * swing(t, 500.0f);
      break;
    case PET_PLAYFUL:
      offX = swing(t, 180.0f) * 3.0f;
      break;
    case PET_SLEEPY:
      offY = swing(t, 900.0f) * 1.2f;
      break;
    case PET_PROUD:
      offY = -1 + swing(t, 700.0f) * 0.5f;
      break;
    case PET_SURPRISED:
      sc = 1.0f + 0.03f * swing(t, 150.0f);
      break;
    default:
      break;
    }
    break;
  }
  case EMOTION_SURPRISED:
    sc = 1.0f + 0.03f * swing(now, 200.0f);
    break;
  case EMOTION_WINK:
    offX = -2;
    break;
  case EMOTION_SMUG:
    offY = -1;
    break;
  case EMOTION_CURIOUS:
    offX = swing(now, 500.0f) * 3.0f;
    break;
  case EMOTION_BORED:
    offY = swing(now, 1400.0f) * 0.8f;
    break;
  case EMOTION_LAUGHING:
    offY = swing(now, 130.0f) * 2.5f;
    break;
  case EMOTION_SCARED: {
    uint32_t t = now - rs.emotionStartedAt;
    if (t < 500) {
      float damp = 1.0f - (float)t / 500.0f;
      offX = sinf((float)t * 0.14f) * 3.5f * damp;
    }
    break;
  }
  case EMOTION_SUSPICIOUS:
    offX = swing(now, 900.0f) * 2.0f;
    break;
  case EMOTION_PROUD:
    offY = -2;
    break;
  case EMOTION_DIZZY:
    offX = swing(now, 180.0f) * 3.0f;
    offY = cwing(now, 180.0f) * 2.0f;
    break;
  case EMOTION_DEAD: {
    uint32_t t = now - rs.emotionStartedAt;
    if (t < 420) {
      float damp = 1.0f - (float)t / 420.0f;
      offY = sinf((float)t * 0.045f) * 3.0f * damp;
    }
    break;
  }
  case EMOTION_EVIL:
    offY = swing(now, 150.0f) * 1.5f;
    break;
  case EMOTION_CRYING: {
    float sobHeave = swing(now, 320.0f) * 1.6f;
    float sniffJolt = (fastSinNorm((float)(now % 900UL) / 900.0f) > 0.85f) ? 1.4f : 0.0f;
    offY = sobHeave + sniffJolt;
    offX = swing(now, 190.0f) * 0.8f;
    break;
  }
  case EMOTION_HEARTS:
    sc = 1.0f + 0.03f * fabsf(swing(now, 850.0f));
    break;
  case EMOTION_SINGING:
    offX = swing(now, 250.0f) * 3.0f;
    offY = fabsf(cwing(now, 250.0f)) * 2.0f;
    break;
  case EMOTION_PARTY:
    offY = -fabsf(swing(now, 120.0f)) * 3.5f;
    break;
  case EMOTION_NERVOUS:
    offX = ((now / 40) & 1) ? 1.5f : -1.5f;
    break;
  case EMOTION_COOL:
    offY = -1;
    break;
  case EMOTION_CUTE:
    sc = 1.0f + 0.03f * swing(now, 300.0f);
    break;
  case EMOTION_WHISPER:
    offX = 1.5f;
    sc = 1.06f; // subtle lean-in
    break;
  case EMOTION_CALM:
    offX = swing(now, 900.0f) * 0.9f;
    offY = swing(now, 1200.0f) * 0.7f;
    break;
  case EMOTION_TIRED:
    offY = fmaxf(0.0f, swing(now, 1000.0f)) * 2.4f; // slow nod-dip
    break;
  case EMOTION_SHY:
    offX = -1.2f + swing(now, 700.0f) * 1.4f; // avert then peek
    break;
  case EMOTION_CARING:
    sc = 1.0f + 0.025f * swing(now, 650.0f);
    break;
  default:
    break;
  }

  if (redMot && rs.emotion != EMOTION_IDLE && rs.emotion != EMOTION_THINKING) {
    offX *= 0.40f;
    offY *= 0.40f;
    sc = 1.0f + (sc - 1.0f) * 0.40f;
  }

  bool hasLivelyBounce =
      (rs.emotion == EMOTION_HAPPY || rs.emotion == EMOTION_EXCITED ||
       rs.emotion == EMOTION_PETTED || rs.emotion == EMOTION_PARTY ||
       rs.emotion == EMOTION_SINGING || rs.emotion == EMOTION_LAUGHING ||
       rs.emotion == EMOTION_CUTE || rs.emotion == EMOTION_HEARTS ||
       rs.emotion == EMOTION_PROUD || rs.emotion == EMOTION_CURIOUS ||
       rs.emotion == EMOTION_WINK || rs.emotion == EMOTION_SMUG ||
       rs.emotion == EMOTION_COOL || rs.emotion == EMOTION_SURPRISED);
  if (hasLivelyBounce && !redMot && !speechActive) {
    offY += swing(now, 480.0f) * 1.3f;
  }
}

