#include "face/FaceRenderer.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "face/FaceIdle.h"
#include "face/FaceSkins.h"
#include "face/MoodState.h"
#include "face/Noise1D.h"
#include "face/SpringValue.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include "hardware/TouchController.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// ---------------------------------------------------------------------------
// Small math helpers
// ---------------------------------------------------------------------------
static const float TWO_PI_F = 6.2831853f;
static const float PI_F = 3.1415927f;
static const float HALF_PI_F = 1.5707963f;

static inline float clampf(float v, float lo, float hi) {
  if (!isfinite(v))
    return lo;
  return v < lo ? lo : (v > hi ? hi : v);
}
static inline int iround(float v) {
  if (!isfinite(v))
    return 0;
  return (int)lroundf(v);
}
static inline int minI(int a, int b) { return a < b ? a : b; }
static inline int maxI(int a, int b) { return a > b ? a : b; }

static inline float approachK(float cur, float tgt, float k) {
  if (!isfinite(tgt))
    return isfinite(cur) ? cur : 0.0f;
  if (!isfinite(cur) || !isfinite(k))
    return tgt;
  return cur + (tgt - cur) * k;
}

// Frame-rate independent exponential smoothing.
static inline float approach(float cur, float tgt, float rate, float dt) {
  if (!isfinite(tgt))
    return isfinite(cur) ? cur : 0.0f;
  if (!isfinite(cur) || !isfinite(rate) || !isfinite(dt))
    return tgt;
  if (fabsf(tgt - cur) < 1e-4f)
    return tgt;
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
}

// Fast lookup for sqrt(1 - t^2) on t in [0..1] (avoids ~28 soft sqrtf/frame)
static inline float semiCircleHeight(float absT) {
  static const uint16_t kQ15[33] = {
      32768, 32752, 32704, 32624, 32511, 32365, 32187, 31975, 31730,
      31451, 31138, 30789, 30404, 29982, 29522, 29021, 28479, 27892,
      27260, 26579, 25846, 25056, 24205, 23285, 22290, 21208, 20025,
      18723, 17274, 15639, 13751, 11466, 0};
  if (absT >= 1.0f)
    return 0.0f;
  float pos = absT * 32.0f;
  int idx = (int)pos;
  if (idx >= 32)
    return 0.0f;
  float frac = pos - (float)idx;
  float a = (float)kQ15[idx];
  float b = (float)kQ15[idx + 1];
  return (a + (b - a) * frac) * (1.0f / 32768.0f);
}

// Precomputed 256-entry Q15 fixed-point sin lookup table in Flash (0 bytes RAM)
static constexpr int SIN_LUT_SIZE = 256;
static const int16_t SIN_Q15_LUT[SIN_LUT_SIZE] PROGMEM = {
    0,      804,    1608,   2410,   3212,   4011,   4808,   5602,   6393,
    7179,   7962,   8739,   9512,   10278,  11039,  11793,  12539,  13279,
    14010,  14732,  15446,  16151,  16846,  17530,  18204,  18868,  19519,
    20159,  20787,  21403,  22005,  22594,  23170,  23731,  24279,  24811,
    25329,  25832,  26319,  26790,  27245,  27683,  28105,  28510,  28898,
    29268,  29621,  29956,  30273,  30571,  30852,  31113,  31356,  31580,
    31785,  31971,  32137,  32285,  32412,  32521,  32609,  32678,  32728,
    32757,  32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
    32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,  30273,
    29956,  29621,  29268,  28898,  28510,  28105,  27683,  27245,  26790,
    26319,  25832,  25329,  24811,  24279,  23731,  23170,  22594,  22005,
    21403,  20787,  20159,  19519,  18868,  18204,  17530,  16846,  16151,
    15446,  14732,  14010,  13279,  12539,  11793,  11039,  10278,  9512,
    8739,   7962,   7179,   6393,   5602,   4808,   4011,   3212,   2410,
    1608,   804,    0,      -804,   -1608,  -2410,  -3212,  -4011,  -4808,
    -5602,  -6393,  -7179,  -7962,  -8739,  -9512,  -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530, -18204,
    -18868, -19519, -20159, -20787, -21403, -22005, -22594, -23170, -23731,
    -24279, -24811, -25329, -25832, -26319, -26790, -27245, -27683, -28105,
    -28510, -28898, -29268, -29621, -29956, -30273, -30571, -30852, -31113,
    -31356, -31580, -31785, -31971, -32137, -32285, -32412, -32521, -32609,
    -32678, -32728, -32757, -32767, -32757, -32728, -32678, -32609, -32521,
    -32412, -32285, -32137, -31971, -31785, -31580, -31356, -31113, -30852,
    -30571, -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731, -23170,
    -22594, -22005, -21403, -20787, -20159, -19519, -18868, -18204, -17530,
    -16846, -16151, -15446, -14732, -14010, -13279, -12539, -11793, -11039,
    -10278, -9512,  -8739,  -7962,  -7179,  -6393,  -5602,  -4808,  -4011,
    -3212,  -2410,  -1608,  -804};

static inline int16_t sinQ15(uint8_t idx) {
  return (int16_t)pgm_read_word(&SIN_Q15_LUT[idx]);
}

static inline float fastSinNorm(float turns) {
  if (!isfinite(turns))
    return 0.0f;
  float f = turns - floorf(turns);
  float idxF = f * (float)SIN_LUT_SIZE;
  int i0 = (int)idxF & (SIN_LUT_SIZE - 1);
  int i1 = (i0 + 1) & (SIN_LUT_SIZE - 1);
  float frac = idxF - (float)(int)idxF;
  int16_t v0 = sinQ15((uint8_t)i0);
  int16_t v1 = sinQ15((uint8_t)i1);
  return ((float)v0 + (float)(v1 - v0) * frac) * (1.0f / 32767.0f);
}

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
static inline uint32_t periodOf(float div) {
  uint32_t p = (uint32_t)(div * TWO_PI_F + 0.5f);
  return p ? p : 1;
}
static inline float swing(uint32_t t, float div) {
  uint32_t p = periodOf(div);
  return fastSinNorm((float)(t % p) / (float)p);
}
static inline float cwing(uint32_t t, float div) {
  uint32_t p = periodOf(div);
  return fastSinNorm((float)(t % p) / (float)p + 0.25f);
}

#if !USE_SPRING_FACE_ANIM
// Damped spring (semi-implicit Euler, sub-stepped so it is always stable).
// Gives sizes a lively, slightly elastic "squash & stretch" settle.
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

// ---------------------------------------------------------------------------
// Face state integration
// ---------------------------------------------------------------------------
static uint32_t lastRenderAt = 0;
static float velW = 0, velH = 0, velGap = 0, velY = 0;
#if !USE_SPRING_FACE_ANIM
static float velGazeX = 0, velGazeY = 0;
#endif
static float speakW = 16, speakH = 3;
static float s_mouthMorphGain = 1.0f;
static uint8_t s_mouthStyleActive = MOUTH_NORMAL;
static bool s_wasMouthTalking = false;
static float singMouthShift = 0.0f;
static float headLagX = 0.0f, headLagY = 0.0f;
static uint32_t speakNextSaccadeAt = 0;
static float speakGazeTgtX = 0.0f;
static float speakGazeTgtY = -1.2f;
static bool speakLookingAtUser = true;

static float s_animOffX = 0.0f, s_animOffY = 0.0f, s_animSc = 1.0f;
static float s_animTilt = 0.0f;
static float s_spkAmpEye = 0.0f, s_spkStressEye = 0.0f;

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

// ---------------------------------------------------------------------------
// Small drawing pieces
// ---------------------------------------------------------------------------
static void drawBlushMarks(int cx, int cy, float amt) {
  if (amt < 0.2f)
    return;
  if (amt > 0.65f) {
    // Plush three-dot horizontal cheek glow (zero slanted stairstep lines)
    display.fillRoundRect(cx - 7, cy + 1, 4, 2, 1, SSD1306_WHITE);
    display.fillRoundRect(cx - 2, cy, 5, 3, 1, SSD1306_WHITE);
    display.fillRoundRect(cx + 4, cy + 1, 4, 2, 1, SSD1306_WHITE);
  } else {
    // Clean twin rounded kawaii cheek ovals
    display.fillRoundRect(cx - 5, cy, 4, 2, 1, SSD1306_WHITE);
    display.fillRoundRect(cx + 1, cy, 4, 2, 1, SSD1306_WHITE);
  }
}

// Mouth shapes supporting expressive primitives + emotion-colored open shapes
static int calcMouthBottomExtent(int w, int h, float curve, uint8_t style) {
  int halfW = maxI(2, w / 2);
  float ac = fabsf(curve);

  if (style == MOUTH_WHISTLE) {
    return 5;
  }
  if (style == MOUTH_KISS) {
    return maxI(2, minI(halfW, maxI(2, h / 2)));
  }
  if (style == MOUTH_WAVY) {
    int amp = iround(clampf((float)maxI(1, h / 2), 1.0f, 3.0f));
    return amp + 1;
  }
  if (style == MOUTH_CAT) {
    return maxI(2, minI(4, h));
  }
  if (style == MOUTH_SMIRK) {
    int amp = maxI(2, minI(4, h + 1));
    return (curve < 0.0f) ? (iround(-curve * amp) + 1) : 1;
  }
  if (style == MOUTH_TONGUE && h >= 4) {
    return maxI(h / 2 + 2, h - (h / 4) - 1);
  }
  if (h >= 5 && curve > 0.45f) {
    return h - (h / 4) - 1;
  }
  if (h >= 5 && curve < -0.45f) {
    return maxI(0, (h / 4) + iround(-curve * 2.0f) - 1);
  }
  if (h >= 4 && ac <= 0.45f) {
    return h - (h / 2) - 1;
  }
  int thick = maxI(1, minI(3, h));
  int amp = maxI(2, thick * 2);
  return ((curve > 0.0f) ? iround(curve * amp) : 0) + thick - 1;
}

static void drawMouthShape(int cx, int cy, int w, int h, float curve,
                           uint8_t style) {
  if (w < 4)
    return;
  int halfW = w / 2;
  if (halfW < 2)
    halfW = 2;
  float ac = fabsf(curve);

  int belowCy = calcMouthBottomExtent(w, h, curve, style);
  const int maxBottomY =
      SCREEN_HEIGHT - 2; // Preserve clean chin margin (y <= 62)
  if (cy + belowCy > maxBottomY) {
    cy = maxBottomY - belowCy;
  }
  if (cy < 36) {
    cy = 36;
  }

  if (style == MOUTH_WHISTLE) {
    // Cute pursed '3' / epsilon whistling lips stacked under eyes
    display.drawCircle(cx, cy - 2, 2, SSD1306_WHITE);
    display.drawCircle(cx, cy + 2, 2, SSD1306_WHITE);
    display.drawFastVLine(cx + 2, cy - 3, 2, SSD1306_BLACK);
    display.drawFastVLine(cx + 2, cy + 1, 2, SSD1306_BLACK);
    display.drawPixel(cx - 1, cy, SSD1306_WHITE);
    return;
  }

  if (style == MOUTH_KISS) {
    int r = maxI(2, minI(halfW, maxI(2, h / 2)));
    display.drawCircle(cx, cy, r, SSD1306_WHITE);
    if (r >= 3) {
      display.drawPixel(cx - 1, cy - 1, SSD1306_BLACK);
    }
    return;
  }

  if (style == MOUTH_WAVY) {
    int amp = iround(clampf((float)maxI(1, h / 2), 1.0f, 3.0f));
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int y = cy + iround(fastSinNorm(t) * (float)amp);
      int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0);
      float tn = (float)nx / (float)halfW;
      int yn = cy + iround(fastSinNorm(tn) * (float)amp);
      int lo = minI(y, yn);
      int hi = maxI(y, yn);
      display.drawFastVLine(cx + x, lo, (hi - lo) + 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_CAT) {
    int amp = maxI(2, minI(4, h));
    int lobeW = maxI(1, halfW / 2);
    auto catY = [&](int x) -> int {
      float u = (x < 0) ? ((float)(x + lobeW) / (float)lobeW)
                        : ((float)(x - lobeW) / (float)lobeW);
      u = clampf(u, -1.0f, 1.0f);
      return cy + iround((1.0f - u * u) * (float)amp) - 1;
    };
    for (int x = -halfW; x <= halfW; x++) {
      int y = catY(x);
      int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0);
      int yn = catY(nx);
      int lo = minI(y, yn);
      int hi = maxI(y, yn);
      display.drawFastVLine(cx + x, lo, (hi - lo) + 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_SMIRK) {
    int amp = maxI(2, minI(4, h + 1));
    for (int x = -halfW; x <= halfW; x++) {
      float t = ((float)x / (float)halfW + 1.0f) * 0.5f; // 0..1 left->right
      int y = cy - iround(curve * amp * (t * t));
      display.drawFastVLine(cx + x, y, 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_TONGUE && h >= 4) {
    int top = cy - h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int lift = iround(curve * 2.0f * t * t);
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, top - lift, depth, SSD1306_WHITE);
    }
    // Cute rounded tongue peeking out of bottom center
    int tw = minI(10, maxI(6, w / 3));
    int th = 4;
    int tx = cx - tw / 2;
    int ty = cy + h / 2 - 1;
    display.fillRoundRect(tx, ty, tw, th, 2, SSD1306_BLACK);
    display.drawRoundRect(tx, ty, tw, th, 2, SSD1306_WHITE);
    display.drawFastVLine(cx, ty, 2, SSD1306_WHITE);
    return;
  }

  // Smiling open D-mouth
  if (h >= 5 && curve > 0.45f) {
    int top = cy - h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int lift = iround(curve * 2.0f * t * t); // corners curl upward
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, top - lift, depth, SSD1306_WHITE);
    }
    if (h >= 7 && w >= 14) {
      int tw = maxI(4, w / 4);
      display.fillRoundRect(cx - tw / 2, top + h - 3, tw, 2, 1, SSD1306_BLACK);
    }
    return;
  }

  // Frowning / angry open mouth (upturned arch with downturned corners)
  if (h >= 5 && curve < -0.45f) {
    int bot = cy + h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int drop = iround(-curve * 2.0f * t * t);
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, bot + drop - depth, depth, SSD1306_WHITE);
    }
    return;
  }

  if (h >= 4 && ac <= 0.45f) {
    int rad = minI(w, h) / 2;
    int rx = cx - halfW;
    int ry = cy - h / 2;
    int rw = halfW * 2;
    // Elegant hollow round outline with bold 2-pixel lip border
    display.fillRoundRect(rx, ry, rw, h, rad, SSD1306_BLACK);
    display.drawRoundRect(rx, ry, rw, h, rad, SSD1306_WHITE);
    if (h >= 6 && rw >= 8) {
      display.drawRoundRect(rx + 1, ry + 1, rw - 2, h - 2, maxI(1, rad - 1),
                            SSD1306_WHITE);
    }
    if (h >= 9 && rw >= 12) {
      int tw = maxI(4, rw / 3);
      display.drawFastHLine(cx - tw / 2, ry + h - 3, tw, SSD1306_WHITE);
    }
    return;
  }

  int thick = (h < 1) ? 1 : h;
  if (thick > 3)
    thick = 3;
  int amp = thick * 2;
  if (amp < 2)
    amp = 2;
  for (int x = -halfW; x <= halfW; x++) {
    float t = (float)x / (float)halfW;
    int y = cy + iround(curve * amp * (1.0f - t * t));
    int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0); // neighbour toward centre
    float tn = (float)nx / (float)halfW;
    int yn = cy + iround(curve * amp * (1.0f - tn * tn));
    int lo = y < yn ? y : yn;
    int hi = y > yn ? y : yn;
    display.drawFastVLine(cx + x, lo, (hi - lo) + thick, SSD1306_WHITE);
  }
}

static const uint8_t PROGMEM heartBmp[] = {0x6C, 0xFE, 0xFE, 0x7C, 0x38, 0x10};

static void drawSingingMicSprite(int x, int y, bool mirrorRightHand) {
  auto mx = [&](int dx) -> int { return mirrorRightHand ? (x + 30 - dx) : (x + dx); };
  auto mr = [&](int dx, int dy, int rw, int rh, int rr, uint16_t c) {
    int rx = mirrorRightHand ? (x + 30 - dx - rw + 1) : (x + dx);
    display.fillRoundRect(rx, y + dy, rw, rh, rr, c);
  };
  auto drawSeg = [&](int x0, int y0, int x1, int y1, int thick, uint16_t c) {
    int ax0 = mx(x0), ax1 = mx(x1);
    for (int i = -thick; i <= thick; i++) {
      display.drawLine(ax0 + i, y + y0, ax1 + i, y + y1, c);
    }
  };

  // 1. Thick angled mic handle extending down to bottom edge
  drawSeg(18, 13, 5, 34, 3, SSD1306_WHITE);
  display.drawLine(mx(15), y + 13, mx(2), y + 34, SSD1306_WHITE);

  // 2. Big round stage mic head (centered at lips area: hx = mx(22), hy = y+9)
  int hx = mx(22);
  int hy = y + 9;
  int dir = mirrorRightHand ? -1 : 1;
  display.fillCircle(hx, hy, 8, SSD1306_BLACK);
  display.fillCircle(hx, hy, 7, SSD1306_WHITE);
  // Grille mesh stipple in upper dome
  display.drawPixel(hx - 3 * dir, hy - 3, SSD1306_BLACK);
  display.drawPixel(hx, hy - 4, SSD1306_BLACK);
  display.drawPixel(hx + 3 * dir, hy - 2, SSD1306_BLACK);
  display.drawPixel(hx - 1 * dir, hy - 1, SSD1306_BLACK);
  display.drawPixel(hx + 2 * dir, hy, SSD1306_BLACK);
  // Angled collar ring separating grille dome from base cup
  display.drawLine(hx - 5 * dir, hy + 1, hx + 1 * dir, hy + 7, SSD1306_BLACK);
  display.drawLine(hx - 4 * dir, hy, hx + 2 * dir, hy + 6, SSD1306_BLACK);
  display.drawLine(hx - 6 * dir, hy + 2, hx, hy + 8, SSD1306_WHITE);

  // 3. Cute big hand + 4 curled fingers gripping the handle (front layer)
  mr(3, 13, 18, 22, 4, SSD1306_BLACK);

  // Palm & wrist base going down-edge
  drawSeg(11, 21, 1, 36, 4, SSD1306_WHITE);

  // 4 stacked rounded fingers wrapping across the handle
  for (int f = 0; f < 4; f++) {
    int fw = 11 - (f == 3 ? 2 : 0);
    int fx = 6 + f;
    int fy = 13 + f * 4;
    mr(fx, fy, fw, 3, 1, SSD1306_WHITE);
    int gx = mirrorRightHand ? (x + 30 - fx - fw + 2) : (x + fx + 1);
    display.drawFastHLine(gx, y + fy + 3, fw - 2, SSD1306_BLACK);
  }

  // Thumb curving around inner-upper side of grip
  mr(17, 19, 4, 7, 1, SSD1306_WHITE);
  display.drawFastVLine(mx(16), y + 20, 5, SSD1306_BLACK);
}

// Cute 14x11 ceramic chai/coffee mug with D-handle, tea rim & rising wavy steam
static void drawChaiCupSprite(int cx, int cy, float sipAmt, int eyeClearBotY,
                              uint32_t now) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  display.fillRoundRect(cx - 1, cy - 1, 16, 13, 2, SSD1306_BLACK);
  display.fillRoundRect(cx, cy, 10, 10, 2, SSD1306_WHITE);
  display.drawFastHLine(cx, cy, 10, SSD1306_WHITE);
  display.drawFastHLine(cx + 2, cy + 2, 6, SSD1306_BLACK);
  display.drawFastVLine(cx + 2, cy + 4, 3, SSD1306_BLACK);
  if (sipAmt < 0.35f && cy + 10 < SCREEN_HEIGHT) {
    display.drawFastHLine(cx - 1, cy + 10, 12, SSD1306_WHITE);
  }
  display.drawRoundRect(cx + 9, cy + 2, 4, 6, 1, SSD1306_WHITE);
  display.drawFastVLine(cx + 10, cy + 3, 4, SSD1306_BLACK);
  display.drawFastVLine(cx + 11, cy + 3, 4, SSD1306_BLACK);

  if (sipAmt < 0.65f) {
    uint32_t ph = now / 170UL;
    for (int w = 0; w < 2; w++) {
      int sx = cx + 2 + w * 4;
      for (int k = 0; k < 3; k++) {
        int sy = cy - 2 - k * 2;
        if (sy > eyeClearBotY && sy >= 1) {
          int sway = (((k + (int)ph + w) & 1) != 0) ? 1 : 0;
          display.drawPixel(sx + sway, sy, SSD1306_WHITE);
        }
      }
    }
  }
}

// Crisp chocolate-chip cookie with progressive 3-bite notches & falling crumbs
static void drawCookieSprite(int cx, int cy, uint8_t bitesTaken, uint32_t tMs) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  if (bitesTaken < 3) {
    display.fillCircle(cx, cy, 7, SSD1306_BLACK);
    display.fillCircle(cx, cy, 6, SSD1306_WHITE);
    // Chocolate chips
    display.drawPixel(cx - 2, cy - 2, SSD1306_BLACK);
    display.drawPixel(cx + 2, cy - 1, SSD1306_BLACK);
    display.drawPixel(cx - 1, cy + 2, SSD1306_BLACK);
    display.drawPixel(cx + 2, cy + 3, SSD1306_BLACK);
    // Progressive bite cuts from upper-left mouth side
    if (bitesTaken >= 1) {
      display.fillCircle(cx - 4, cy - 3, 3, SSD1306_BLACK);
    }
    if (bitesTaken >= 2) {
      display.fillCircle(cx - 3, cy + 2, 4, SSD1306_BLACK);
      display.fillCircle(cx + 1, cy - 4, 3, SSD1306_BLACK);
    }
  }
  // Tiny falling crumbs right after each bite window
  auto drawCrumbs = [&](uint32_t biteT) {
    if (tMs < biteT || tMs > biteT + 750UL)
      return;
    int fall = (int)((tMs - biteT) / 80UL);
    int y1 = cy + 2 + fall;
    int y2 = cy + 4 + (fall * 3) / 4;
    if (y1 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx - 4, y1, SSD1306_WHITE);
    if (y2 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx + 1, y2, SSD1306_WHITE);
  };
  drawCrumbs(1650UL);
  drawCrumbs(3350UL);
  drawCrumbs(5050UL);
}

// Realistic 3D perspective open V-book (36x14) with bookmark & curling page-flip
static void drawOpenBookSprite(int cx, int cy, float flipProg) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  int bx = cx - 18;
  // Dark outer hard-cover silhouette + subtle desk edge
  display.fillRoundRect(bx - 1, cy - 2, 38, 16, 2, SSD1306_BLACK);
  display.drawFastHLine(bx, cy + 12, 36, SSD1306_WHITE);
  // Perspective angled V-pages (rises gracefully at center spine)
  for (int col = 0; col < 17; col++) {
    int leftLift = (col * 2) / 16; // 0 at outer edge -> +2px at spine
    int xL = bx + 1 + col;
    int xR = bx + 34 - col;
    display.drawFastVLine(xL, cy + leftLift - 1, 11, SSD1306_WHITE);
    display.drawFastVLine(xR, cy + leftLift - 1, 11, SSD1306_WHITE);
  }
  // Crisp spine crease notch & bottom hanging bookmark tip
  display.drawFastVLine(cx - 1, cy + 1, 10, SSD1306_BLACK);
  display.drawFastVLine(cx, cy + 1, 10, SSD1306_BLACK);
  display.drawFastVLine(cx, cy + 12, 2, SSD1306_WHITE);
  display.drawPixel(cx - 1, cy + 13, SSD1306_WHITE);

  // Page text lines (left & right columns following page perspective)
  if (flipProg <= 0.01f || flipProg >= 0.99f) {
    for (int row = 0; row < 3; row++) {
      int ry = cy + 2 + row * 3;
      int wL = (row == 2) ? 9 : 12;
      int wR = (row == 2) ? 10 : 12;
      display.drawFastHLine(bx + 3, ry, wL, SSD1306_BLACK);
      display.drawFastHLine(cx + 3, ry, wR, SSD1306_BLACK);
    }
  } else {
    // Sweeping turning page sheet curling from right page -> center -> left page
    int turnX = cx + 14 - iround(flipProg * 28.0f);
    int archY = cy - 3 - iround(sinf(flipProg * PI_F) * 4.0f);
    display.drawLine(cx, cy + 9, turnX, archY, SSD1306_BLACK);
    display.drawLine(cx, cy + 8, turnX, archY + 1, SSD1306_WHITE);
    display.drawLine(turnX, archY + 1, turnX, minI(SCREEN_HEIGHT - 2, archY + 9),
                     SSD1306_WHITE);
  }
}

// Chunky solid slanted rectangular bar matching Kiwi's rectangular face DNA
// innerDropPx > 0 => "\  /" inward squeeze (sneeze), < 0 => "/  \" upward stretch
static void drawSlantedRectBar(int cx, int cy, int w, int thick, int innerDropPx,
                               bool isLeft) {
  int halfW = maxI(8, w / 2);
  int outerY = cy - innerDropPx / 2;
  int innerY = cy + innerDropPx / 2;
  int yL = isLeft ? outerY : innerY;
  int yR = isLeft ? innerY : outerY;
  int halfT = thick / 2;
  int yTopL = yL - halfT;
  int yBotL = yL + (thick - 1 - halfT);
  int yTopR = yR - halfT;
  int yBotR = yR + (thick - 1 - halfT);
  int x0 = cx - halfW;
  int x1 = cx + halfW;
  display.fillTriangle(x0, yTopL, x1, yTopR, x1, yBotR, SSD1306_WHITE);
  display.fillTriangle(x0, yTopL, x1, yBotR, x0, yBotL, SSD1306_WHITE);
  // Crisp 1px outer-corner rounding to match Kiwi rounded rectangles
  display.drawPixel(x0, yTopL, SSD1306_BLACK);
  display.drawPixel(x1, yTopR, SSD1306_BLACK);
  display.drawPixel(x0, yBotL, SSD1306_BLACK);
  display.drawPixel(x1, yBotR, SSD1306_BLACK);
}

static void drawOneFlourishGlyph(Flourish fl, int x, int y, bool smallOnly);

struct CameoPose {
  bool active = false;
  IdleCameoType type = CAMEO_NONE;
  uint32_t t = 0;
  uint32_t dur = 0;
  float weight = 0.0f;
  float gazeX = 0.0f;
  float gazeY = 0.0f;
  bool overrideGaze = false;
  float tilt = 0.0f;
  float offY = 0.0f;
  float offX = 0.0f;
  float scale = 1.0f;
  float eyePerk = 0.0f;
  float extraLidIn = 0.0f;
  float extraLidOut = 0.0f;
  float extraLidInR = -1.0f;
  float hRScale = 1.0f;
  float eyeConvergence = 0.0f;
  int8_t slantedCloseDir = 0; // 0=none, +px=\ / sneeze pinch, -px=/ \ stretch
  bool wideShockEyes = false;
  float closeAmtL = 0.0f; // 0..1 smooth squash into flat rectangular bar
  float closeAmtR = 0.0f;
  float blush = 0.0f;
  uint8_t mouthMode = 0; // 0=default, 1=oval/shape, 2=hide (book)
  uint8_t mouthStyle = MOUTH_NORMAL;
  int mouthW = 12;
  int mouthH = 3;
  float mouthCurve = 0.6f;
  float propLift = 0.0f;
  int slideY = 0;
  uint8_t bitesTaken = 0;
  bool showAfterSparkle = false;
};

static CameoPose computeCameoPose(Emotion em, uint32_t now) {
  CameoPose cp;
  if (em != EMOTION_IDLE || idleCameoWeight <= 0.05f)
    return cp;
  uint32_t t0 = idleCameoStartAt.load();
  IdleCameoType tp = (IdleCameoType)idleCameoType.load();
  uint32_t dur = getIdleCameoDurationMs(tp);
  if (t0 == 0 || tp <= CAMEO_NONE || tp >= CAMEO_COUNT || dur == 0)
    return cp;

  uint32_t t = (uint32_t)(now - t0);
  if (t >= dur)
    return cp;

  cp.active = true;
  cp.type = tp;
  cp.t = t;
  cp.dur = dur;
  cp.weight = idleCameoWeight;

  auto calcSlide = [&](uint32_t inMs, uint32_t outMs, int maxPx) -> int {
    if (t < inMs) {
      float p = 1.0f - (float)t / (float)inMs;
      return iround(p * p * (float)maxPx);
    }
    if (t > dur - outMs) {
      float p = (float)(t - (dur - outMs)) / (float)outMs;
      return iround(p * p * (float)maxPx);
    }
    return 0;
  };

  switch (tp) {
  case CAMEO_CHAI: {
    cp.slideY = calcSlide(550UL, 600UL, 18);
    auto evalSip = [&](uint32_t winStart) {
      if (t < winStart || t >= winStart + 1400UL)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      if (u < 320UL)
        lift = 0.5f - 0.5f * cosf(((float)u / 320.0f) * PI_F);
      else if (u >= 1050UL)
        lift = 0.5f + 0.5f * cosf(((float)(u - 1050UL) / 350.0f) * PI_F);
      cp.propLift = fmaxf(cp.propLift, lift);
      float closeK = 0.0f;
      if (u >= 200UL && u < 1260UL) {
        if (u < 380UL)
          closeK = (float)(u - 200UL) / 180.0f;
        else if (u < 1060UL)
          closeK = 1.0f;
        else
          closeK = (float)(1260UL - u) / 200.0f;
      }
      float ck = clampf(closeK, 0.0f, 1.0f);
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
    };
    evalSip(1250UL);
    evalSip(4150UL);
    cp.showAfterSparkle = (t >= 5600UL && t < 6850UL);
    // Warm cozy dreamy lids while sniffing steam -> relaxed rectangular bars on sip
    cp.extraLidIn = 4.2f * (1.0f - fminf(1.0f, cp.propLift));
    cp.extraLidOut = 3.4f * (1.0f - fminf(1.0f, cp.propLift));
    cp.overrideGaze = true;
    cp.gazeX = (cp.propLift >= 0.35f) ? 1.8f : (4.2f + swing(now, 900.0f) * 0.35f);
    cp.gazeY = (cp.propLift >= 0.35f) ? 1.5f : 2.6f;
    cp.tilt = -1.6f * cp.propLift + swing(now, 800.0f) * 0.4f;
    cp.blush = 0.72f * cp.weight;
    cp.mouthMode = 1;
    if (cp.propLift > 0.55f) {
      cp.mouthW = 5;
      cp.mouthH = 4;
      cp.mouthCurve = 0.0f;
    } else {
      cp.mouthW = 13;
      cp.mouthH = 3;
      cp.mouthCurve = 0.85f;
    }
    break;
  }

  case CAMEO_COOKIE: {
    cp.slideY = calcSlide(520UL, 600UL, 18);
    if (t >= 1650UL) cp.bitesTaken = 1;
    if (t >= 3350UL) cp.bitesTaken = 2;
    if (t >= 5050UL) cp.bitesTaken = 3;

    bool isChompOpen = false;
    bool isChewHappy = false;
    bool isBiteTwo = false;
    auto evalBite = [&](uint32_t winStart, bool secondBite) {
      if (t < winStart || t >= winStart + 1250UL)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      if (u < 280UL)
        lift = 0.5f - 0.5f * cosf(((float)u / 280.0f) * PI_F);
      else if (u >= 720UL)
        lift = 0.5f + 0.5f * cosf(((float)(u - 720UL) / 530.0f) * PI_F);
      cp.propLift = fmaxf(cp.propLift, lift);
      if (u >= 180UL && u < 480UL)
        isChompOpen = true;
      if (u >= 500UL && u < 1180UL) {
        isChewHappy = true;
        if (secondBite)
          isBiteTwo = true;
        else {
          cp.closeAmtL = 1.0f;
          cp.closeAmtR = 1.0f;
        }
      }
    };
    evalBite(1150UL, false);
    evalBite(2850UL, true);
    evalBite(4550UL, false);
    if (isBiteTwo) {
      cp.closeAmtR = 1.0f; // Cheeky rectangular bar wink on Bite 2!
    }
    // Wide eager hungry puppy eyes staring at cookie before bites!
    if (!isChewHappy && cp.bitesTaken < 3) {
      cp.eyePerk = 4.0f;
      cp.scale = 1.06f;
    }
    if (t >= 5500UL && t < 6600UL) {
      float ck = 1.0f - (float)(t - 5500UL) / 1100.0f;
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
      cp.showAfterSparkle = true;
    }
    cp.overrideGaze = true;
    cp.gazeX = (cp.bitesTaken >= 3) ? 0.0f : (4.2f * (1.0f - 0.5f * cp.propLift));
    cp.gazeY = (cp.bitesTaken >= 3) ? 0.0f : 2.8f;
    cp.tilt = isChewHappy ? swing(now, 170.0f) * 1.6f : -1.2f * cp.propLift;
    cp.blush = 0.78f * cp.weight;
    cp.mouthMode = 1;
    if (isChompOpen) {
      cp.mouthW = 10;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else if (isChewHappy) {
      int chewOsc = iround(fabsf(swing(now, 150.0f)) * 4.0f);
      cp.mouthW = 11 + chewOsc;
      cp.mouthH = 2 + (chewOsc & 1);
      cp.mouthCurve = 0.8f;
    } else {
      cp.mouthW = 13;
      cp.mouthH = 3;
      cp.mouthCurve = 0.9f;
    }
    break;
  }

  case CAMEO_SNEEZE: {
    cp.overrideGaze = true;
    if (t < 1450UL) {
      // Cute human itchy-nose buildup leaning back slowly -> tight "\ /" rect squeeze
      float p = (float)t / 1450.0f;
      float ease = p * p;
      cp.offY = -3.4f * ease + ((p > 0.45f) ? swing(now, 45.0f) * 0.8f : 0.0f);
      cp.tilt = -3.6f * ease;
      if (t >= 850UL) {
        cp.slantedCloseDir = 6;
      } else {
        cp.eyePerk = -11.0f * ease;
        cp.extraLidIn = 7.5f * ease;
        cp.extraLidOut = 4.0f * ease;
      }
      cp.gazeX = 0.0f;
      cp.gazeY = -1.6f * ease;
      cp.mouthMode = 1;
      cp.mouthW = 6;
      cp.mouthH = 3;
      cp.mouthCurve = -0.55f;
    } else if (t < 1950UL) {
      // Realistic human reflex: EYES SLAM TIGHTLY SHUT ("\ /" rect bars) AT SNEEZE!
      float u = (float)(t - 1450UL) / 500.0f;
      float snap = expf(-u * 4.2f);
      cp.slantedCloseDir = 6;
      cp.offY = 4.8f * snap;
      cp.offX = -2.2f * snap;
      cp.tilt = 3.5f * snap * cosf(u * 14.0f);
      cp.scale = 1.0f + 0.08f * snap;
      cp.mouthMode = 1;
      cp.mouthW = 12;
      cp.mouthH = 8;
      cp.mouthCurve = 0.0f;
    } else {
      // Post-sneeze asymmetric blink open + shy embarrassed blush & side glance
      float rp = (float)(t - 1950UL) / 2250.0f;
      float shy = (rp < 0.78f) ? 1.0f : (1.0f - (rp - 0.78f) / 0.22f);
      cp.extraLidIn = 5.5f * (1.0f - fminf(1.0f, rp * 1.8f));
      cp.extraLidOut = 4.0f * (1.0f - fminf(1.0f, rp * 1.8f));
      cp.hRScale = (rp < 0.45f) ? 0.72f : (0.72f + 0.28f * ((rp - 0.45f) / 0.55f));
      cp.blush = 0.92f * shy;
      cp.gazeX = -3.8f * shy;
      cp.gazeY = 1.6f * shy;
      cp.tilt = -1.4f * shy;
      cp.mouthMode = 1;
      cp.mouthW = 10;
      cp.mouthH = 2;
      cp.mouthCurve = 0.7f;
    }
    break;
  }

  case CAMEO_WHISTLE: {
    cp.overrideGaze = true;
    // Innocent whistling look: eyes glance upward-sideways with subtle squint & head bob
    cp.gazeX = 4.0f + swing(now, 1400.0f) * 1.4f;
    cp.gazeY = -3.8f + swing(now, 900.0f) * 0.6f;
    cp.extraLidIn = 1.6f;
    cp.extraLidOut = 1.6f;
    cp.offY = swing(now, 420.0f) * 0.9f;
    cp.blush = 0.55f * cp.weight;
    cp.mouthMode = 1;
    cp.mouthStyle = MOUTH_WHISTLE;
    cp.mouthW = 6;
    cp.mouthH = 8;
    break;
  }

  case CAMEO_BUBBLE: {
    cp.overrideGaze = true;
    if (t < 3950UL) {
      // Slightly cross-eyed concentrated puffing stare right at growing bubble
      float puffFrac = (float)t / 3950.0f;
      cp.eyeConvergence = 2.5f + puffFrac * 2.0f;
      cp.gazeX = swing(now, 800.0f) * 0.4f;
      cp.gazeY = 3.4f;
      cp.extraLidIn = 4.2f;
      cp.extraLidOut = 2.0f;
      cp.blush = 0.58f * cp.weight;
      cp.mouthMode = 1;
      cp.mouthW = 4;
      cp.mouthH = 3;
      cp.mouthCurve = 0.0f;
    } else if (t < 4500UL) {
      // POP! Startled O_O shock eyes with wide jump!
      float snap = 1.0f - (float)(t - 3950UL) / 550.0f;
      cp.wideShockEyes = true;
      cp.scale = 1.0f + 0.14f * snap;
      cp.eyePerk = 6.0f * snap;
      cp.mouthMode = 1;
      cp.mouthW = 8;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else {
      // Cheeky playful rectangular wink + giggle recovery
      float gp = (float)(t - 4500UL) / 1900.0f;
      float k = (gp < 0.7f) ? 1.0f : (1.0f - (gp - 0.7f) / 0.3f);
      if (t < 5450UL) {
        cp.closeAmtR = 1.0f;
      } else {
        cp.closeAmtL = k;
        cp.closeAmtR = k;
      }
      cp.blush = 0.85f * k;
      cp.offY = swing(now, 240.0f) * 1.0f * k;
      cp.mouthMode = 1;
      cp.mouthW = 16;
      cp.mouthH = 5;
      cp.mouthCurve = 1.0f;
    }
    break;
  }

  case CAMEO_BOOK: {
    cp.slideY = calcSlide(480UL, 560UL, 16);
    cp.offY = -2.2f;
    // Studious slightly squinted left lid + curious perked right brow!
    cp.extraLidIn = 4.2f;
    cp.extraLidOut = 2.4f;
    cp.extraLidInR = 1.8f;
    cp.hRScale = 1.08f;
    cp.mouthMode = 2; // Hide bottom mouth cleanly behind 3D open book
    cp.overrideGaze = true;
    uint32_t lineMs = t % 1100UL;
    if (t >= 3750UL && t < 4250UL) {
      // Page turn moment: glance to center + quick natural blink
      cp.gazeX = 0.0f;
      cp.gazeY = 2.8f;
      if (t >= 3900UL && t < 4100UL) {
        cp.closeAmtL = 1.0f;
        cp.closeAmtR = 1.0f;
      }
    } else if (lineMs < 880UL) {
      float lp = (float)lineMs / 880.0f;
      cp.gazeX = -5.8f + lp * 11.6f;
      cp.gazeY = 3.2f + ((t / 1100UL) % 2) * 0.9f;
    } else {
      float rp = (float)(lineMs - 880UL) / 220.0f;
      cp.gazeX = 5.8f - rp * 11.6f;
      cp.gazeY = 3.0f;
    }
    if (t >= 5800UL && t < 6900UL) {
      // Brief "Aha! interesting line" bright-eyed focus
      cp.extraLidIn = 1.0f;
      cp.extraLidInR = 0.0f;
      cp.eyePerk = 2.5f;
    }
    break;
  }

  case CAMEO_LOFI: {
    cp.slideY = calcSlide(520UL, 600UL, 18);
    float fade = 1.0f;
    if (t < 450UL)
      fade = (float)t / 450.0f;
    else if (t > dur - 550UL)
      fade = (float)(dur - t) / 550.0f;
    cp.offY = 3.2f * fade + swing(now, 350.0f) * 1.7f * fade;
    cp.tilt = swing(now, 700.0f) * 1.6f * fade;
    cp.extraLidIn = 8.2f * fade;
    cp.extraLidOut = 7.2f * fade;
    if (t >= 4800UL && t < 6100UL) {
      cp.closeAmtL = fade; // Blissed-out chorus beat rectangular bar close
      cp.closeAmtR = fade;
    }
    cp.overrideGaze = true;
    cp.gazeX = swing(now, 1400.0f) * 1.8f;
    cp.gazeY = 1.4f;
    cp.blush = 0.45f * fade;
    cp.mouthMode = 1;
    cp.mouthW = 12;
    cp.mouthH = 3;
    cp.mouthCurve = 0.65f;
    break;
  }

  case CAMEO_STRETCH: {
    cp.overrideGaze = true;
    if (t < 1900UL) {
      // Intense tight "/ \" upward rectangular morning stretch rising high!
      float k = (t < 420UL) ? ((float)t / 420.0f) : 1.0f;
      cp.slantedCloseDir = -4;
      cp.offY = -4.2f * k;
      cp.scale = 1.0f + 0.09f * k;
      cp.tilt = swing(now, 380.0f) * 2.2f * k;
      cp.mouthMode = 1;
      cp.mouthW = 9;
      cp.mouthH = 6;
      cp.mouthCurve = 0.0f;
    } else if (t < 2900UL) {
      // Lazy heavy-eyelid exhale drop
      float ep = (float)(t - 1900UL) / 1000.0f;
      cp.offY = -4.2f * (1.0f - ep);
      cp.scale = 1.0f + 0.09f * (1.0f - ep);
      cp.extraLidIn = 7.5f;
      cp.extraLidOut = 7.5f;
      cp.blush = 0.55f * ep;
      cp.mouthMode = 1;
      cp.mouthW = 13;
      cp.mouthH = 4;
      cp.mouthCurve = 0.7f;
    } else {
      // Satisfied cozy post-stretch glow
      float k = 1.0f - (float)(t - 2900UL) / (float)(dur - 2900UL);
      cp.extraLidIn = 3.0f * k;
      cp.extraLidOut = 3.0f * k;
      cp.blush = 0.75f * k;
      cp.mouthMode = 1;
      cp.mouthW = 15;
      cp.mouthH = 3;
      cp.mouthCurve = 0.90f;
    }
    break;
  }

  default:
    break;
  }
  return cp;
}

static void drawCameoProps(const CameoPose &cp, int mx, int myBase, int eyeLeftOuter,
                           int eyeRightOuter, int eyeTopL, int eyeTopR,
                           int eyeBotR, bool showMouth, uint32_t now) {
  if (!cp.active)
    return;

  switch (cp.type) {
  case CAMEO_CHAI: {
    int cupX = mx + 15 - iround(cp.propLift * 10.0f);
    int cupY = maxI(46, myBase - 1) - iround(cp.propLift * 3.0f) + cp.slideY;
    drawChaiCupSprite(cupX, cupY, cp.propLift, eyeBotR, now);
    break;
  }

  case CAMEO_COOKIE: {
    int ckX = mx + 17 - iround(cp.propLift * 11.0f);
    int ckY = maxI(48, myBase + 2) - iround(cp.propLift * 3.0f) + cp.slideY;
    drawCookieSprite(ckX, ckY, cp.bitesTaken, cp.t);
    break;
  }

  case CAMEO_SNEEZE: {
    if (cp.t >= 1450UL && cp.t < 2050UL) {
      int sp = (int)((cp.t - 1450UL) / 40UL);
      int dx = mx + 8 + sp;
      int dy = myBase - 2 + (sp / 2);
      if (dx < SCREEN_WIDTH - 2 && dy < SCREEN_HEIGHT - 1) {
        display.fillCircle(dx, dy, 1, SSD1306_WHITE);
        display.drawPixel(dx + 3, dy - 3, SSD1306_WHITE);
        display.drawPixel(dx + 4, dy + 2, SSD1306_WHITE);
      }
    }
    break;
  }

  case CAMEO_WHISTLE: {
    // Floating little musical notes drifting up-right from pursed lips
    for (int i = 0; i < 2; i++) {
      uint32_t ph = (cp.t + (uint32_t)i * 850UL) % 1700UL;
      float f = (float)ph / 1700.0f;
      int nx = mx + 10 + iround(f * 14.0f) + i * 6;
      int ny = myBase - 2 - iround(f * 16.0f);
      if (ny >= 2 && nx < SCREEN_WIDTH - 5) {
        display.fillCircle(nx, ny + 3, 1, SSD1306_WHITE);
        display.drawFastVLine(nx + 1, ny - 1, 4, SSD1306_WHITE);
        display.drawFastHLine(nx + 1, ny - 1, 3, SSD1306_WHITE);
      }
    }
    break;
  }

  case CAMEO_BUBBLE: {
    if (!showMouth)
      break;
    if (cp.t < 3950UL) {
      float frac = (float)cp.t / 3950.0f;
      int br = 2 + iround(frac * 6.0f);
      int bx = mx + iround(swing(now, 450.0f) * 0.7f);
      int by = maxI(eyeBotR + br + 1, minI(SCREEN_HEIGHT - br - 2, myBase + 2 - br / 2));
      display.fillCircle(bx, by, br + 1, SSD1306_BLACK);
      display.drawCircle(bx, by, br, SSD1306_WHITE);
      if (br >= 4) {
        display.drawPixel(bx - br / 2, by - br / 2 + 1, SSD1306_WHITE);
      }
    } else if (cp.t < 4450UL) {
      int sp = 3 + (int)((cp.t - 3950UL) / 45UL);
      int cxP = mx;
      int cyP = myBase;
      display.drawPixel(cxP - sp, cyP - sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP + sp, cyP - sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP - sp, cyP + sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP + sp, cyP + sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP, maxI(1, cyP - sp), SSD1306_WHITE);
      display.drawPixel(cxP, minI(62, cyP + sp), SSD1306_WHITE);
    }
    break;
  }

  case CAMEO_BOOK: {
    float flipProg = 0.0f;
    if (cp.t >= 3750UL && cp.t < 4250UL) {
      flipProg = (float)(cp.t - 3750UL) / 500.0f;
    }
    drawOpenBookSprite(mx, 50 + cp.slideY, flipProg);
    break;
  }

  case CAMEO_LOFI: {
    int hbY = 1 - (cp.slideY / 2);
    if (hbY >= 0) {
      // Sleek curved overhead headphone band well above eyes
      int archL = maxI(4, eyeLeftOuter - 5);
      int archR = minI(123, eyeRightOuter + 5);
      display.drawFastHLine(archL + 6, hbY, (archR - archL) - 12, SSD1306_WHITE);
      display.drawFastHLine(archL + 5, hbY + 1, (archR - archL) - 10, SSD1306_WHITE);
      display.drawLine(archL, hbY + 6, archL + 6, hbY + 1, SSD1306_WHITE);
      display.drawLine(archR, hbY + 6, archR - 6, hbY + 1, SSD1306_WHITE);
    }
    int cupL = maxI(1, eyeLeftOuter - 6) - (cp.slideY / 2);
    int cupR = minI(122, eyeRightOuter + 2) + (cp.slideY / 2);
    int earY = maxI(14, ((eyeTopL + eyeTopR) / 2) + 2);
    if (cupL + 4 < eyeLeftOuter && cupL >= 0) {
      display.fillRoundRect(cupL, earY, 5, 16, 2, SSD1306_WHITE);
      display.drawFastVLine(cupL + 1, earY + 4, 8, SSD1306_BLACK);
    }
    if (cupR > eyeRightOuter && cupR + 5 <= SCREEN_WIDTH) {
      display.fillRoundRect(cupR, earY, 5, 16, 2, SSD1306_WHITE);
      display.drawFastVLine(cupR + 3, earY + 4, 8, SSD1306_BLACK);
    }
    // Pulsing lo-fi beat spark at top-right when not sliding
    if (cp.slideY <= 2) {
      int ny = 3 + iround(swing(now, 350.0f) * 1.5f);
      drawOneFlourishGlyph(FL_NOTE, 121, maxI(1, ny), ((now / 420UL) & 1) != 0);
    }
    break;
  }

  case CAMEO_STRETCH:
    break;

  default:
    break;
  }

  (void)cp.showAfterSparkle;
}

static void drawOneFlourishGlyph(Flourish fl, int x, int y, bool smallOnly) {
  switch (fl) {
  case FL_HEART:
    if (smallOnly) {
      display.drawPixel(x - 1, y + 1, SSD1306_WHITE);
      display.drawPixel(x + 1, y + 1, SSD1306_WHITE);
      display.drawFastHLine(x - 1, y + 2, 3, SSD1306_WHITE);
      display.drawPixel(x, y + 3, SSD1306_WHITE);
    } else {
      display.drawBitmap(x - 3, y, heartBmp, 7, 6, SSD1306_WHITE);
    }
    break;
  case FL_SPARKLE:
    if (smallOnly) {
      display.drawFastHLine(x - 1, y + 2, 3, SSD1306_WHITE);
      display.drawFastVLine(x, y + 1, 3, SSD1306_WHITE);
    } else {
      display.drawFastHLine(x - 2, y + 3, 5, SSD1306_WHITE);
      display.drawFastVLine(x, y + 1, 5, SSD1306_WHITE);
    }
    break;
  case FL_NOTE:
    display.fillCircle(x - 2, y + 4, smallOnly ? 1 : 2, SSD1306_WHITE);
    display.drawFastVLine(x, y, smallOnly ? 4 : 5, SSD1306_WHITE);
    if (!smallOnly)
      display.drawFastHLine(x, y, 3, SSD1306_WHITE);
    break;
  case FL_MOON:
    display.drawCircle(x, y + 3, 3, SSD1306_WHITE);
    display.fillCircle(x + 1, y + 2, 2, SSD1306_BLACK);
    break;
  case FL_STAR:
    display.drawPixel(x, y, SSD1306_WHITE);
    display.drawPixel(x, y + 2, SSD1306_WHITE);
    display.drawPixel(x, y + 4, SSD1306_WHITE);
    display.drawPixel(x - 2, y + 2, SSD1306_WHITE);
    display.drawPixel(x + 2, y + 2, SSD1306_WHITE);
    break;
  default:
    break;
  }
}

static void drawFlourishAt(uint32_t now, const FaceRenderState &rs) {
  (void)now;
  // Lip-originating sparkle/flourish particles intentionally disabled
  if (rs.flourish != FL_NONE) {
    Flourish expected = rs.flourish;
    flourish.compare_exchange_strong(expected, FL_NONE);
  }
}

static void drawQuestionMarkGlyph(int qx, int qy) {
  display.drawFastHLine(qx - 1, qy, 4, SSD1306_WHITE);
  display.drawPixel(qx - 2, qy + 1, SSD1306_WHITE);
  display.drawFastVLine(qx + 2, qy + 1, 2, SSD1306_WHITE);
  display.drawFastHLine(qx, qy + 3, 2, SSD1306_WHITE);
  display.drawFastVLine(qx, qy + 4, 2, SSD1306_WHITE);
  display.drawPixel(qx, qy + 7, SSD1306_WHITE);
}

// Custom clean vector Z renderer (crisp 1px small/medium, 2px bold bars for size >= 7)
void drawCrispZ(int x, int y, int size) {
  if (size < 3 || x < 0 || x + size > 128 || y < 0 || y + size > 64)
    return;
  if (size >= 7) {
    display.fillRect(x, y, size, 2, SSD1306_WHITE);
    display.fillRect(x, y + size - 2, size, 2, SSD1306_WHITE);
    display.drawLine(x + size - 1, y + 1, x, y + size - 2, SSD1306_WHITE);
    display.drawLine(x + size - 2, y + 1, x + 1, y + size - 2, SSD1306_WHITE);
  } else {
    display.drawFastHLine(x, y, size, SSD1306_WHITE);
    display.drawFastHLine(x, y + size - 1, size, SSD1306_WHITE);
    display.drawLine(x + size - 1, y, x, y + size - 1, SSD1306_WHITE);
  }
}

static void drawSleepingFace(uint32_t now) {
  display.clearDisplay();

  // 1. Organic, peaceful respiratory rhythm (3.8s period = ~16 breaths/min)
  // Asymmetric cycle: gentle inhale lift (38%), relaxed exhale settle (62%)
  static constexpr uint32_t kSleepCycleMs = 3800UL;
  uint32_t breathTime = now % kSleepCycleMs;
  float phase = (float)breathTime / (float)kSleepCycleMs;
  float breath;
  if (phase < 0.38f) {
    breath = sinf((phase / 0.38f) * HALF_PI_F); // 0.0 -> 1.0 inhale
  } else {
    breath = cosf(((phase - 0.38f) / 0.62f) * HALF_PI_F); // 1.0 -> 0.0 exhale
  }

  // Smooth chest/face elevation (0 to 2 pixels)
  int by = iround(breath * 2.0f);

  // 2. Subtle REM micro-flutter once per 11.4s (never jerky)
  int flutter = 0;
  if ((now % 11400UL < 160UL) && ((now / 45UL) & 1U)) {
    flutter = 1;
  }

  int sleepY = 30 + by - flutter;
  const int gapVal = 31;
  const int cL = 64 - gapVal; // 33
  const int cR = 64 + gapVal; // 95

  // 3. Flat sleeping eye bars scaled cleanly for 1.3" OLED
  const int SLEEP_W = 35;
  const int SLEEP_H = 3;
  const int SLEEP_R = 1;
  display.fillRoundRect(cL - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);
  display.fillRoundRect(cR - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);

  // 4. Breath-synced relaxed sleep mouth (respects showMouth toggle)
  if (showMouth.load()) {
    int my = sleepY + 19;
    float puff = 0.0f;
    if (phase >= 0.38f) {
      float ex = (phase - 0.38f) / 0.62f; // 0..1 across exhale
      if (ex >= 0.08f && ex <= 0.78f) {
        puff = sinf(((ex - 0.08f) / 0.70f) * PI_F);
      }
    }
    if (puff < 0.25f) {
      // Calm resting dash line
      display.drawFastHLine(61, my, 6, SSD1306_WHITE);
    } else if (puff < 0.65f) {
      // Gentle transition into tiny soft puff oval (4x3)
      display.drawRoundRect(62, my - 1, 4, 3, 1, SSD1306_WHITE);
    } else {
      // Peak soft exhale sigh puff (5x4)
      display.drawRoundRect(61, my - 2, 5, 4, 1, SSD1306_WHITE);
    }
  }

  // 5. Occasional anime teardrop sleep nose-bubble (every 4th breath = ~15.2s)
  uint32_t bubbleCycle = now % (kSleepCycleMs * 4UL);
  if (bubbleCycle >= 1500UL && bubbleCycle < 5150UL) {
    uint32_t bt = bubbleCycle - 1500UL;
    int anchorX = 64;
    int anchorY = sleepY + 5;
    if (bt < 3350UL) {
      int rad = 2;
      if (bt < 900UL) {
        float inf = (float)bt / 900.0f;
        rad = 2 + iround(inf * 3.0f);
      } else {
        float throb = sinf(((float)(bt - 900UL) / (float)kSleepCycleMs) * PI_F * 2.0f);
        rad = 5 + (throb < -0.45f ? -1 : 0);
      }
      // Teardrop bulb offset down-right from pointed nose tip (anchorX, anchorY)
      int bx = anchorX + rad + 1;
      int byB = anchorY + rad;
      int tMaj = (rad == 5) ? 4 : (rad >= 3 ? rad - 1 : 1);
      int tMin = (rad == 5) ? 3 : tMaj;
      display.fillCircle(bx, byB, rad, SSD1306_BLACK);
      display.drawCircle(bx, byB, rad, SSD1306_WHITE);
      display.fillTriangle(anchorX, anchorY, bx + tMaj, byB - tMin,
                           bx - tMin, byB + tMaj, SSD1306_BLACK);
      display.drawLine(anchorX, anchorY, bx + tMaj, byB - tMin, SSD1306_WHITE);
      display.drawLine(anchorX, anchorY, bx - tMin, byB + tMaj, SSD1306_WHITE);
      if (rad >= 4) {
        display.drawPixel(bx + 1, byB + 2, SSD1306_WHITE);
        display.drawPixel(bx + 2, byB + 1, SSD1306_WHITE);
      }
    } else {
      // Cute 300ms pop burst before vanishing
      int px = anchorX + 6;
      int py = anchorY + 5;
      int dOut = (bt < 3500UL) ? 4 : 6;
      display.drawLine(px - dOut, py - dOut, px - dOut + 1, py - dOut + 1, SSD1306_WHITE);
      display.drawLine(px + dOut, py - dOut, px + dOut - 1, py - dOut + 1, SSD1306_WHITE);
      display.drawLine(px - dOut, py + dOut, px - dOut + 1, py + dOut - 1, SSD1306_WHITE);
      display.drawLine(px + dOut, py + dOut, px + dOut - 1, py + dOut - 1, SSD1306_WHITE);
    }
  }

  // 6. Three non-overlapping staggered z -> z -> Z glyphs synced with exhale
  static const uint32_t kZSpawnMs[3] = {1350UL, 2100UL, 2850UL};
  static constexpr uint32_t kZLifeMs = 2250UL;
  for (int i = 0; i < 3; i++) {
    uint32_t age = (breathTime + kSleepCycleMs - kZSpawnMs[i]) % kSleepCycleMs;
    if (age >= kZLifeMs)
      continue;
    float zp = (float)age / (float)kZLifeMs; // 0.0 -> 1.0

    int sz = 4;
    if (zp < 0.28f) {
      sz = 4;
    } else if (zp < 0.58f) {
      sz = 6;
    } else if (zp < 0.88f) {
      sz = 7;
    } else if (zp < 0.94f) {
      sz = 5; // Soft shrink-out dissolve
    } else {
      sz = 4;
    }

    float sway = sinf(zp * PI_F * 2.0f) * 1.2f;
    int zx = 86 + iround(zp * 30.0f + sway);
    int zy = 23 - iround(zp * 21.0f);

    if (zy >= 1 && zy + sz <= 64 && zx >= 0 && zx + sz <= 128) {
      drawCrispZ(zx, zy, sz);
    }
  }

  display.setTextSize(1);
  presentDisplay();
}

// ---------------------------------------------------------------------------
// Main face renderer
// ---------------------------------------------------------------------------
static EyeSkin lastEyeSkin = (EyeSkin)-1;

static void drawDizzySpiral(int cx, int cy, int maxR, uint32_t now,
                            bool reverse) {
  const uint32_t spinPeriod = 449UL;
  float spin = (float)(now % spinPeriod) / (float)spinPeriod;
  if (reverse)
    spin = -spin;
  int prevX = cx, prevY = cy;
  const int STEPS = 42;
  for (int i = 1; i <= STEPS; i++) {
    float frac = (float)i / (float)STEPS;
    float turns = frac * 2.15f + spin;
    float rad = 1.5f + frac * (float)(maxR - 1);
    int px = cx + iround(fastSinNorm(turns + 0.25f) * rad);
    int py = cy + iround(fastSinNorm(turns) * rad);
    display.drawLine(prevX, prevY, px, py, SSD1306_WHITE);
    display.drawLine(prevX + 1, prevY, px + 1, py, SSD1306_WHITE);
    display.drawLine(prevX, prevY + 1, px, py + 1, SSD1306_WHITE);
    prevX = px;
    prevY = py;
  }
}

static void drawThickRoundLine(int x0, int y0, int x1, int y1, int rad) {
  if (rad <= 0) {
    display.drawLine(x0, y0, x1, y1, SSD1306_WHITE);
    return;
  }
  const int r2 = rad * rad;
  for (int dy = -rad; dy <= rad; dy++) {
    for (int dx = -rad; dx <= rad; dx++) {
      if (dx * dx + dy * dy <= r2) {
        display.drawLine(x0 + dx, y0 + dy, x1 + dx, y1 + dy, SSD1306_WHITE);
      }
    }
  }
}

static void drawDeadKoEye(int cx, int cy, int w, int h) {
  int rx = maxI(10, (w * 42) / 100);
  int ry = maxI(9, (h * 42) / 100);
  drawThickRoundLine(cx - rx, cy - ry, cx + rx, cy + ry, 2);
  drawThickRoundLine(cx - rx, cy + ry, cx + rx, cy - ry, 2);
}

static void drawCoolSunglasses(int cxL, int cyL, int cxR, int cyR, int wL,
                               int wR, int hL, int hR, uint32_t now) {
  int lw = maxI(34, wL);
  int rw = maxI(34, wR);
  int lh = iround(clampf((float)maxI(20, hL), 20.0f, 26.0f));
  int rh = iround(clampf((float)maxI(20, hR), 20.0f, 26.0f));
  int lx0 = cxL - lw / 2;
  int ly0 = cyL - lh / 2;
  int rx0 = cxR - rw / 2;
  int ry0 = cyR - rh / 2;

  auto drawShadeLens = [&](int x0, int y0, int w, int h, bool isLeft) {
    // Wayfarer outer shell: wider top browline wing + rounded lower cheek rim
    int wingL = isLeft ? 2 : 0;
    int wingR = isLeft ? 0 : 2;
    display.fillRoundRect(x0 - wingL, y0, w + wingL + wingR, 6, 2,
                          SSD1306_WHITE);
    display.fillRoundRect(x0, y0 + 2, w, h - 2, 6, SSD1306_WHITE);
    // Dark tinted inner lens with bold top brow rim
    display.fillRoundRect(x0 + 2, y0 + 4, w - 4, h - 6, 4, SSD1306_BLACK);
    // Crisp specular brow rim accent
    display.drawFastHLine(x0 + 4, y0 + 5, maxI(4, w - 10), SSD1306_WHITE);
  };
  drawShadeLens(lx0, ly0, lw, lh, true);
  drawShadeLens(rx0, ry0, rw, rh, false);

  // Solid upper nose bridge + beveled temple arms
  int bridgeX = lx0 + lw - 1;
  int bridgeW = (rx0 + 1) - bridgeX;
  if (bridgeW > 0) {
    display.fillRoundRect(bridgeX - 1, minI(ly0, ry0) + 2, bridgeW + 2, 4, 1,
                          SSD1306_WHITE);
  }
  display.fillRoundRect(maxI(0, lx0 - 8), ly0 + 1, 7, 3, 1, SSD1306_WHITE);
  display.fillRoundRect(minI(SCREEN_WIDTH - 7, rx0 + rw + 1), ry0 + 1, 7, 3, 1,
                        SSD1306_WHITE);

  // Dual parallel diagonal shine sweep across both lenses
  float phase = (float)(now % 2600UL) / 2600.0f;
  int sweep = (phase < 0.48f) ? iround((phase / 0.48f) * (lw - 12)) : -99;
  auto drawLensGlare = [&](int x0, int y0, int w, int h, int sx) {
    int topY = y0 + 6;
    int botY = y0 + h - 4;
    if (sx + 6 < x0 + w - 3) {
      display.drawLine(sx, botY, sx + 5, topY, SSD1306_WHITE);
      display.drawLine(sx + 1, botY, sx + 6, topY, SSD1306_WHITE);
    }
    if (sx + 9 < x0 + w - 3) {
      display.drawLine(sx + 4, botY, sx + 8, topY + 2, SSD1306_WHITE);
    }
  };
  if (sweep >= 0) {
    drawLensGlare(lx0, ly0, lw, lh, lx0 + 4 + sweep);
    drawLensGlare(rx0, ry0, rw, rh, rx0 + 4 + sweep);
  } else {
    drawLensGlare(lx0, ly0, lw, lh, lx0 + 6);
    drawLensGlare(rx0, ry0, rw, rh, rx0 + 6);
  }
}

void drawFace(float soundLevel) {
  if (!oledOK)
    return;
  uint32_t infoUntil = bootInfoUntil.load();
  if (infoUntil != 0 && (int32_t)(millis() - infoUntil) < 0)
    return;
  uint32_t now = millis();
  if (!isfinite(soundLevel))
    soundLevel = 0.0f;

  FaceRenderState rs;
  faceStateSnapshot(rs);

  bool speechActive = isSpeechPlaying();
  float eyeOffset = 0.0f;
  const float mouthPulse = 0.0f;
  const float reactNorm = 0.0f;

  bool skinChanged = false;
  if (lastEyeSkin != rs.skin) {
    skinChanged = true;
    lastEyeSkin = rs.skin;
  }

  float dt =
      (lastRenderAt == 0) ? 0.033f : (float)(now - lastRenderAt) / 1000.0f;
  lastRenderAt = now;
  dt = clampf(dt, 0.001f, 0.05f);

  if (rs.tweenMs <= 0 || skinChanged) {
    faceNow = rs.tgt;
#if USE_SPRING_FACE_ANIM
    s_gestureActive = false;
    s_prevGestureEmotion = rs.emotion;
    if (!s_faceSprings.initialized) {
      s_faceSprings.initFrom(rs.tgt);
    } else {
      s_faceSprings.snapAll(rs.tgt);
    }
#endif
    s_mouthStyleActive = rs.tgt.mouthStyle;
    s_mouthMorphGain = 1.0f;
    velW = velH = velGap = velY = 0.0f;
  } else {
#if USE_SPRING_FACE_ANIM
    if (rs.emotion != s_prevGestureEmotion) {
      s_prevGestureEmotion = rs.emotion;
      if (!reducedMotionEnabled.load() && isBigGestureEmotion(rs.emotion) &&
          (uint32_t)(now - s_gestureStartAt) >= 350UL) {
        s_gestureActive = true;
        s_gestureEmotion = rs.emotion;
        s_gestureStartAt = now;
      } else {
        s_gestureActive = false;
      }
    }
#endif
    float speedScale = clampf(220.0f / (float)rs.tweenMs, 0.35f, 2.5f);
    stepFace(rs, clampf(dt * speedScale, 0.001f, 0.05f));
  }

  if (rs.emotion == EMOTION_SLEEPING) {
    drawSleepingFace(now);
    return;
  }

  // ---- Dynamic Singing Choreography (EMO-style: open <-> happy close eyes, big center mic switching Left <-> Right hand, NO lips)
  bool isSingingMood = (rs.emotion == EMOTION_SINGING);
  bool singHandRight = false;
  float singCloseAmt = 0.0f;
  int singMicSlideY = 0;
  if (isSingingMood) {
    uint32_t singElapsed = (uint32_t)(now - rs.emotionStartedAt);
    const uint32_t HAND_PERIOD = 4400UL;
    singHandRight = ((singElapsed / HAND_PERIOD) & 1) == 1;
    uint32_t singLocalT = singElapsed % HAND_PERIOD;

    // Smooth slide-in (0..240ms) and slide-out (4160..4400ms) for hand swap
    if (singLocalT < 240UL) {
      float p = 1.0f - (float)singLocalT / 240.0f;
      singMicSlideY = iround(p * p * 28.0f);
    } else if (singLocalT > HAND_PERIOD - 240UL) {
      float p = (float)(singLocalT - (HAND_PERIOD - 240UL)) / 240.0f;
      singMicSlideY = iround(p * p * 28.0f);
    }

    // Smooth Eyes Open <-> Happy Closed Singing Eyes (no abrupt snapping)
    if (singLocalT >= 1600UL && singLocalT < 3400UL) {
      if (singLocalT < 1950UL) {
        float u = (float)(singLocalT - 1600UL) / 350.0f;
        singCloseAmt = u * u * (3.0f - 2.0f * u);
      } else if (singLocalT < 3050UL) {
        singCloseAmt = 1.0f;
      } else {
        float u = (float)(3400UL - singLocalT) / 350.0f;
        singCloseAmt = u * u * (3.0f - 2.0f * u);
      }
    }
  }
  singMouthShift = 0.0f;

  // ---- Living-Pet Idle Cameo Choreography -------------------------------
  CameoPose cameo = computeCameoPose(rs.emotion, now);

  // ---- Gaze -------------------------------------------------------------
  float tx = rs.gazeTgtX, ty = rs.gazeTgtY;
  if (!isfinite(tx))
    tx = 0.0f;
  if (!isfinite(ty))
    ty = 0.0f;
  bool speechGazeActive = (rs.emotion == EMOTION_SPEAKING) ||
                          (isSpeechPlaying() && !rs.tgt.gazeLock);

  float spkAmp = speechActive ? getSpeechAmplitude() : 0.0f;
  float spkStress = speechActive ? getSpeechStress() : 0.0f;
  // Keep fast amplitude on mouth lip-sync, while heavily damping eye envelope
  // so eyes stay calm and grounded instead of shaking on every syllable.
  s_spkAmpEye = approachK(s_spkAmpEye, spkAmp, 1.0f - expf(-5.5f * dt));
  s_spkStressEye =
      approachK(s_spkStressEye, spkStress,
                1.0f - expf((spkStress > s_spkStressEye ? -7.0f : -3.2f) * dt));

  float spkTilt = 0.0f;
  float spkEyePerk = 0.0f;
  if (reactNorm > 0.0f) {
    spkTilt += swing(now, 520.0f) * reactNorm * 1.8f;
  }
  if (isSingingMood) {
    spkTilt = swing(now, 320.0f) * 1.4f;
  } else if (cameo.active) {
    spkTilt = cameo.tilt;
  } else if (rs.emotion == EMOTION_DIZZY) {
    spkTilt = swing(now, 180.0f) * 2.2f;
  }
  static uint32_t s_spkExprNextAt = 0;
  static uint8_t s_spkExprIdx = 0;
  static float s_spkScaleL = 1.0f, s_spkScaleR = 1.0f;
  static float s_spkLidL = 0.0f, s_spkLidR = 0.0f;
  static float s_spkCheekL = 0.0f, s_spkCheekR = 0.0f;
  static float s_spkExprTilt = 0.0f;

  const bool allowTalkMicroExpr =
      !reducedMotionEnabled.load() && !cameo.active && !isSingingMood &&
      (speechActive || rs.emotion == EMOTION_SPEAKING) &&
      (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_IDLE ||
       rs.emotion == EMOTION_HAPPY || rs.emotion == EMOTION_CURIOUS);
  {
    float tgtScaleL = 1.0f, tgtScaleR = 1.0f;
    float tgtLidL = 0.0f, tgtLidR = 0.0f;
    float tgtCheekL = 0.0f, tgtCheekR = 0.0f;
    float tgtExprTilt = 0.0f;
    if (allowTalkMicroExpr) {
      if (s_spkExprNextAt == 0 || (int32_t)(now - s_spkExprNextAt) >= 0) {
        s_spkExprIdx = (uint8_t)((s_spkExprIdx + 1 + random(0, 3)) % 5);
        s_spkExprNextAt = now + 1400UL + (uint32_t)random(0, 1400);
      }
      switch (s_spkExprIdx) {
      case 1: // One eye softly squinted, other attentive ("ek choti ek badi")
        tgtScaleL = 0.80f;
        tgtScaleR = 1.05f;
        tgtLidL = 2.5f;
        tgtCheekL = 1.5f;
        tgtExprTilt = -1.1f;
        break;
      case 2: // Gentle earnest squint on both eyes
        tgtScaleL = 0.84f;
        tgtScaleR = 0.84f;
        tgtLidL = 2.0f;
        tgtLidR = 2.0f;
        tgtCheekL = 2.2f;
        tgtCheekR = 2.2f;
        break;
      case 3: // Opposite asymmetric squint (right slightly smaller, left open)
        tgtScaleL = 1.06f;
        tgtScaleR = 0.78f;
        tgtLidR = 2.8f;
        tgtCheekR = 1.5f;
        tgtExprTilt = 1.1f;
        break;
      case 4: // Lightly engaged / soft cheek lift
        tgtScaleL = 0.96f;
        tgtScaleR = 0.96f;
        tgtCheekL = 1.8f;
        tgtCheekR = 1.8f;
        break;
      case 0:
      default:
        break;
      }
    } else {
      s_spkExprNextAt = 0;
    }
    const float kExpr = 1.0f - expf(-5.0f * dt);
    s_spkScaleL = approachK(s_spkScaleL, tgtScaleL, kExpr);
    s_spkScaleR = approachK(s_spkScaleR, tgtScaleR, kExpr);
    s_spkLidL = approachK(s_spkLidL, tgtLidL, kExpr);
    s_spkLidR = approachK(s_spkLidR, tgtLidR, kExpr);
    s_spkCheekL = approachK(s_spkCheekL, tgtCheekL, kExpr);
    s_spkCheekR = approachK(s_spkCheekR, tgtCheekR, kExpr);
    s_spkExprTilt = approachK(s_spkExprTilt, tgtExprTilt, kExpr);
  }

  if (speechActive || rs.emotion == EMOTION_SPEAKING) {
    if (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_HAPPY ||
        rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PROUD ||
        rs.emotion == EMOTION_CURIOUS || rs.emotion == EMOTION_CUTE) {
      spkTilt = swing(now, 3600.0f) * 0.75f + s_spkExprTilt;
    }
    if (s_spkStressEye > 0.18f) {
      spkEyePerk = clampf((s_spkStressEye - 0.18f) * 1.1f, 0.0f, 0.8f);
    }
  }

  if (rs.tgt.gazeLock) {
    tx = isfinite(rs.tgt.lockX) ? rs.tgt.lockX : 0.0f;
    ty = isfinite(rs.tgt.lockY) ? rs.tgt.lockY : 0.0f;
  } else if (rs.emotion != EMOTION_THINKING &&
             rs.emotion != EMOTION_LISTENING && !speechGazeActive) {
    tx += gazeMicroX; // involuntary micro-saccades
    ty += gazeMicroY;
  }
  if (rs.emotion == EMOTION_THINKING) {
    // Upward-side drift modulated by smooth low-frequency noise (0.2-0.4 Hz)
    float tTh = (float)(now % 600000UL) * 0.001f;
    float nX = noise1D(tTh * 0.30f + 5.0f);
    float nY = noise1D(tTh * 0.24f + 19.0f);
    switch (rs.thinkMood) {
    case THINK_CURIOUS_LEFT:
      tx = -2.8f + nX * 0.60f;
      ty = -4.0f + nY * 0.45f;
      break;
    case THINK_DEEP_CALCULATE:
      tx = 1.2f + nX * 1.45f;
      ty = -2.8f + nY * 0.45f;
      break;
    case THINK_RECALL_SKY:
      tx = 1.4f + nX * 0.95f;
      ty = -4.8f + nY * 0.40f;
      break;
    case THINK_PUZZLED_TILT:
      tx = -2.2f + nX * 0.85f;
      ty = -3.4f + nY * 0.45f;
      break;
    case THINK_AHA_BREW:
      tx = 2.8f + nX * 0.70f;
      ty = -3.6f + nY * 0.40f;
      break;
    case THINK_QUIZZICAL_RIGHT:
    default:
      tx = 2.4f + nX * 0.65f;
      ty = -3.8f + nY * 0.45f;
      break;
    }
  } else if (rs.emotion == EMOTION_LISTENING) {
    // Steady centered attention (single mic: no directional assumption)
    if (soundLevelIsSpeechLocked()) {
      float liveMic = fmaxf(soundLevel, soundLevelGetListening());
      tx = 0.0f;
      ty = -3.6f - clampf(liveMic * 2.0f, 0.0f, 0.8f);
      eyeOffset += 2.0f;
    } else {
      tx = 0.0f;
      ty = -3.6f;
    }
  } else if (isSingingMood) {
    // Gentle musical stage eye groove
    tx = swing(now, 620.0f) * 2.2f;
    ty = 0.5f + cwing(now, 380.0f) * 0.6f;
  } else if (cameo.active && cameo.overrideGaze) {
    tx = cameo.gazeX;
    ty = cameo.gazeY;
  } else if (speechGazeActive) {
    // Dynamic conversational gaze: eye contact on user, natural phrase-pause
    // blinks, and brief thinking glances during pauses.
    static uint32_t s_speechPauseAt = 0;
    static uint32_t s_speechActiveMs = 0;
    static uint32_t s_lastPauseBlinkAt = 0;
    if (speechActive) {
      if (spkAmp >= 0.025f) {
        s_speechActiveMs += (uint32_t)(dt * 1000.0f);
        if (s_speechPauseAt != 0) {
          s_speechPauseAt = 0;
          // Re-lock eye contact smoothly when a new stressed phrase starts
          speakLookingAtUser = true;
          speakGazeTgtX = (float)random(-6, 7) * 0.1f;
          speakGazeTgtY = -1.2f + (float)random(-3, 4) * 0.1f;
          speakNextSaccadeAt = now + 1500 + random(0, 1300);
        }
      } else {
        if (s_speechPauseAt == 0)
          s_speechPauseAt = now;
        if ((uint32_t)(now - s_speechPauseAt) >= 140UL &&
            s_speechActiveMs >= 450UL && !eyeBlinking &&
            (uint32_t)(now - s_lastPauseBlinkAt) >= 1500UL) {
          triggerTouchBlink(now);
          s_lastPauseBlinkAt = now;
          s_speechActiveMs = 0;
          if (random(0, 100) < 35) {
            speakLookingAtUser = false;
            speakGazeTgtX = (random(0, 2) == 0) ? -3.4f : 3.4f;
            speakGazeTgtY = -1.6f;
            speakNextSaccadeAt = now + 380 + random(0, 260);
          }
        }
      }
    } else {
      s_speechPauseAt = 0;
      s_speechActiveMs = 0;
    }

    if ((int32_t)(now - speakNextSaccadeAt) >= 0) {
      if (!speakLookingAtUser) {
        speakLookingAtUser = true;
        speakGazeTgtX = (float)random(-8, 9) * 0.1f;
        speakGazeTgtY = -1.2f + (float)random(-4, 5) * 0.1f;
        speakNextSaccadeAt = now + 1500 + random(0, 1500);
      } else {
        speakLookingAtUser = false;
        int r = random(0, 100);
        if (r < 45) {
          speakGazeTgtX = (random(0, 2) == 0) ? -4.5f : 4.5f;
          speakGazeTgtY = -3.2f;
          speakNextSaccadeAt = now + 450 + random(0, 450);
        } else if (r < 75) {
          speakGazeTgtX = (random(0, 2) == 0) ? -5.2f : 5.2f;
          speakGazeTgtY = -0.5f;
          speakNextSaccadeAt = now + 380 + random(0, 400);
        } else {
          speakGazeTgtX = (float)random(-15, 16) * 0.1f;
          speakGazeTgtY = 2.0f;
          speakNextSaccadeAt = now + 340 + random(0, 350);
        }
      }
    }

    float driftX = swing(now, 1200.0f) * 0.25f;
    float driftY = cwing(now, 1300.0f) * 0.18f;
    tx = speakGazeTgtX + driftX;
    ty = speakGazeTgtY + driftY + (s_spkAmpEye * 0.45f);
  }
  if (!rs.tgt.gazeLock && reactNorm > 0.05f) {
    ty -= reactNorm * 2.2f;
  }
#if USE_SPRING_FACE_ANIM
  s_faceSprings.gazeX.target = tx;
  s_faceSprings.gazeY.target = ty;
  s_faceSprings.gazeX.stepClamped(dt, -12.0f, 12.0f);
  s_faceSprings.gazeY.stepClamped(dt, -8.0f, 8.0f);
  gazeX = s_faceSprings.gazeX.value;
  gazeY = s_faceSprings.gazeY.value;
#else
  // Ballistic biological saccade spring (omega ~32 rad/s, zeta ~0.68)
  // Rapid acceleration, crisp ~5% micro-overshoot and elastic settle!
  const float SACCADE_OMEGA = 32.0f;
  const float SACCADE_ZETA = 0.68f;
  springStep(gazeX, velGazeX, tx, SACCADE_OMEGA, SACCADE_ZETA, dt);
  springStep(gazeY, velGazeY, ty, SACCADE_OMEGA, SACCADE_ZETA, dt);
#endif
  // Eye-lead / head-follow lag (~80ms time constant: 1 / 12.5 s)
  headLagX = approach(headLagX, gazeX, 12.5f, dt);
  headLagY = approach(headLagY, gazeY, 12.5f, dt);

  // ---- Per-emotion body motion -----------------------------------------
  float offX = 0, offY = 0, sc = 1.0f;
  bool redMot = reducedMotionEnabled.load();
  switch (rs.emotion) {
  case EMOTION_IDLE: {
    // Organic dual-harmonic Q15 breathing + desk sigh offset
    float breath = organicBreathNorm(now, rs.emotion, rs.petMood);
    float bScale = redMot ? 0.60f : 1.0f;
    offY = breath * 0.70f * bScale + idleSighY;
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
  case EMOTION_SPEAKING: {
    // Calm conversational nod without continuously ballooning both eyes
    offY = swing(now, 1400.0f) * 0.35f + s_spkAmpEye * 0.75f +
           s_spkStressEye * 0.40f;
    break;
  }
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
  default:
    break;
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
  if (isSpeechPlaying() && rs.emotion != EMOTION_SPEAKING) {
    offY += s_spkAmpEye * 0.8f + s_spkStressEye * 0.45f;
    sc += s_spkAmpEye * 0.012f;
  } else if (reactNorm > 0.0f) {
    offY -= reactNorm * 2.2f + swing(now, 320.0f) * reactNorm * 1.3f;
    sc += reactNorm * 0.03f;
  }

  if (cameo.active) {
    offX += cameo.offX;
    offY += cameo.offY;
    sc *= cameo.scale;
    eyeOffset += cameo.eyePerk;
  }

  // Smooth per-emotion body offsets & tilt so emotion changes glide seamlessly
  const float kPose = 1.0f - expf(-9.5f * dt);
  s_animOffX = approachK(s_animOffX, offX, kPose);
  s_animOffY = approachK(s_animOffY, offY, kPose);
  s_animSc = approachK(s_animSc, sc, kPose);
  s_animTilt = approachK(s_animTilt, spkTilt, kPose);
  offX = s_animOffX;
  offY = s_animOffY;
  sc = s_animSc;
  spkTilt = s_animTilt;

  // ---- Eye geometry -----------------------------------------------------
  float openL = clampf(eyeOpenAmtL, 0.0f, 1.0f);
  float openR = clampf(eyeOpenAmtR, 0.0f, 1.0f);
  // Elastic Squash & Stretch (per eye for 8-12ms blink lag) + 3D Eyeball
  // Foreshortening
  float squashL = 1.0f + 0.075f * (1.0f - openL) * (1.0f - openL);
  float squashR = 1.0f + 0.075f * (1.0f - openR) * (1.0f - openR);
  float gazeFactorL =
      1.0f -
      clampf(fabsf(gazeX) * (gazeX < 0.0f ? 0.011f : 0.006f), 0.0f, 0.08f);
  float gazeFactorR =
      1.0f -
      clampf(fabsf(gazeX) * (gazeX > 0.0f ? 0.011f : 0.006f), 0.0f, 0.08f);
  int wL = maxI(2, iround(faceNow.w * sc * squashL * gazeFactorL));
  int wR = maxI(2, iround(faceNow.w * sc * squashR *
                          clampf(faceNow.wR, 0.2f, 2.0f) * gazeFactorR));

  // Eyelid-Gaze Coupling: Looking UP widens eye (+2.5px); Looking DOWN droops
  // upper lid (-2.5px)
  float couplingH = 0.0f;
  float couplingLid = 0.0f;
  if (gazeY < 0.0f) {
    // Looking up: attentive & curious opening
    couplingH = -gazeY * 0.38f;
    if (couplingH > 2.5f)
      couplingH = 2.5f;
  } else if (gazeY > 0.0f) {
    // Looking down: relaxed desk posture, upper eyelids follow gaze downward
    couplingH = -gazeY * 0.45f;
    if (couplingH < -2.5f)
      couplingH = -2.5f;
    couplingLid = gazeY * 0.35f;
  }

  float hBase = faceNow.h * sc;
  float hBaseReact = hBase + eyeOffset + couplingH + spkEyePerk;
  if (!isfinite(hBaseReact) || hBaseReact < 4.0f)
    hBaseReact = 4.0f;
  int r = iround(faceNow.r);
  int gap = iround(faceNow.gap);

  // 3D Spherical Parallax: Outer eye socket / head follows eye jump ~80ms
  // behind
  int scleraShiftX = iround((headLagX + offX) * 0.45f);
  int scleraShiftY = iround((headLagY + offY) * 0.45f);
  float headFollowTilt = redMot ? 0.0f : clampf(headLagX * 0.09f, -0.7f, 0.7f);
  float tNoiseSec = (float)(now % 600000UL) * 0.001f;
  float microTiltNoise =
      redMot ? 0.0f : (noise1D(tNoiseSec * 0.26f + 7.3f) * 0.45f);
#if FACE_MOVEMENT_POLISH
  float blinkTilt = (eyeBlinking && !redMot)
                        ? (0.65f * (1.0f - clampf(eyeOpenAmt, 0.0f, 1.0f)))
                        : 0.0f;
#else
  float blinkTilt = 0.0f;
#endif
  int tiltPx =
      redMot ? 0
             : iround(faceNow.headTilt + spkTilt + headFollowTilt +
                      microTiltNoise + blinkTilt);
  int cy = iround(faceNow.y + scleraShiftY);
  int cyL = cy - tiltPx - (cameo.active ? iround(cameo.closeAmtL * 2.5f) : 0);
  int cyR = cy + tiltPx - (cameo.active ? iround(cameo.closeAmtR * 2.5f) : 0);
  int convPx = cameo.active ? iround(cameo.eyeConvergence) : 0;
  int cxL = 64 - gap + scleraShiftX + convPx;
  int cxR = 64 + gap + scleraShiftX - convPx;

  float hLf = hBaseReact * openL * s_spkScaleL;
  float hRf = hBaseReact *
              clampf(faceNow.hR * (cameo.active ? cameo.hRScale : 1.0f), 0.1f,
                     2.0f) *
              openR * s_spkScaleR;
  if (cameo.active) {
    if (cameo.closeAmtL > 0.001f)
      hLf += (5.0f - hLf) * clampf(cameo.closeAmtL, 0.0f, 1.0f);
    if (cameo.closeAmtR > 0.001f)
      hRf += (5.0f - hRf) * clampf(cameo.closeAmtR, 0.0f, 1.0f);
  }
#if FACE_NIGHT_YAWN
  if (idleYawnLid > 0.01f) {
    float yawnShrink = idleYawnLid * NIGHT_YAWN_HEIGHT_SHRINK_RATIO;
    hLf = fmaxf(5.0f, hLf - yawnShrink);
    hRf = fmaxf(5.0f, hRf - yawnShrink);
  }
#endif
  float speechCheekScale =
      (speechActive && rs.emotion == EMOTION_HAPPY) ? 0.45f : 1.0f;
  float spkCheekBump = 0.0f;
  if (speechActive &&
      (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_EXCITED ||
       rs.emotion == EMOTION_PROUD || rs.emotion == EMOTION_CUTE)) {
    spkCheekBump = clampf((s_spkAmpEye - 0.14f) * 6.0f, 0.0f, 1.8f);
  }
  float singCheekAdd = isSingingMood ? (singCloseAmt * 11.0f) : 0.0f;
  float cheekL = (cameo.active && cameo.closeAmtL > 0.01f)
                     ? 0.0f
                     : (faceNow.cheek * speechCheekScale + spkCheekBump +
                        s_spkCheekL + singCheekAdd);
  float cheekR = (cameo.active && cameo.closeAmtR > 0.01f)
                     ? 0.0f
                     : (faceNow.cheekR * speechCheekScale + spkCheekBump +
                        s_spkCheekR + singCheekAdd);
  if (eyeBlinking) {
    // Arch (happy) eyes never fully disappear while blinking
    if (cheekL >= 5 && hLf < 3)
      hLf = 3;
    if (cheekR >= 5 && hRf < 3)
      hRf = 3;
  }

  // Active micro-wink during non-idle emotions: smooth close and re-open
  uint32_t winkEnd = activeWinkEnd.load();
  if (winkEnd != 0 && (int32_t)(winkEnd - now) > 0) {
    float rem = (float)(winkEnd - now);
    float t = clampf(1.0f - rem / 260.0f, 0.0f, 1.0f);
    float wink = clampf(sinf(PI_F * t) * 1.6f, 0.0f, 1.0f);
    if (activeWinkLeft.load()) {
      hLf += (3.0f - hLf) * wink;
      cheekL *= (1.0f - wink);
    } else {
      hRf += (3.0f - hRf) * wink;
      cheekR *= (1.0f - wink);
    }
  }

  int hL = maxI(0, minI(iround(hLf), SCREEN_HEIGHT - 4));
  int hR = maxI(0, minI(iround(hRf), SCREEN_HEIGHT - 4));

  // Clamp eye centers horizontally and vertically inside the 128x64 OLED.
  int minCxL = wL / 2;
  int maxCxL = SCREEN_WIDTH - (wL - minCxL);
  if (minCxL > maxCxL)
    minCxL = maxCxL = SCREEN_WIDTH / 2;
  if (cxL < minCxL)
    cxL = minCxL;
  else if (cxL > maxCxL)
    cxL = maxCxL;

  int minCxR = wR / 2;
  int maxCxR = SCREEN_WIDTH - (wR - minCxR);
  if (minCxR > maxCxR)
    minCxR = maxCxR = SCREEN_WIDTH / 2;
  if (cxR < minCxR)
    cxR = minCxR;
  else if (cxR > maxCxR)
    cxR = maxCxR;

  int minCyL = hL / 2 + 1;
  int maxCyL = SCREEN_HEIGHT - 2 - hL / 2;
  if (cyL < minCyL)
    cyL = minCyL;
  else if (cyL > maxCyL)
    cyL = maxCyL;

  int minCyR = hR / 2 + 1;
  int maxCyR = SCREEN_HEIGHT - 2 - hR / 2;
  if (cyR < minCyR)
    cyR = minCyR;
  else if (cyR > maxCyR)
    cyR = maxCyR;

  cy = (cyL + cyR) / 2;

  float lidBreathNoise =
      (redMot || rs.emotion != EMOTION_IDLE)
          ? 0.0f
          : (0.35f + 0.35f * noise1D(tNoiseSec * 0.35f + 29.1f));
  float extraLid =
      couplingLid + idleSighLid + idleYawnLid + idleSleepyDroop + lidBreathNoise;
  float cLidInL = cameo.active ? cameo.extraLidIn : 0.0f;
  float cLidInR = cameo.active
                      ? (cameo.extraLidInR >= 0.0f ? cameo.extraLidInR
                                                   : cameo.extraLidIn)
                      : 0.0f;
  float cLidOut = cameo.active ? cameo.extraLidOut : 0.0f;
#if FACE_NIGHT_YAWN
  float yawnAsymOut = idleYawnLid * NIGHT_YAWN_ASYM_OUT_RATIO;
#else
  float yawnAsymOut = 0.0f;
#endif
  int lidInL = maxI(0, iround(faceNow.lidIn + extraLid + s_spkLidL + cLidInL));
  int lidOutL = maxI(0, iround(faceNow.lidOut + extraLid + yawnAsymOut + s_spkLidL * 0.5f + cLidOut));
  int lidInR = maxI(0, iround(faceNow.lidInR + extraLid + s_spkLidR + cLidInR));
  int lidOutR = maxI(0, iround(faceNow.lidOutR + extraLid + yawnAsymOut + s_spkLidR * 0.5f + cLidOut));

  display.clearDisplay();
  bool gl = (faceNow.glint > 0.5f) || (reactNorm > 0.25f) ||
            (cameo.active && cameo.type == CAMEO_COOKIE);
  auto drawClosedRectBar = [&](int cxB, int cyB, int wB, int hB) {
    int barH = maxI(4, minI(5, hB > 0 ? hB : 5));
    display.fillRoundRect(cxB - wB / 2, cyB - barH / 2, wB, barH, 1,
                          SSD1306_WHITE);
  };
  if (cameo.active && cameo.slantedCloseDir != 0) {
    drawSlantedRectBar(cxL, cyL, wL, 5, cameo.slantedCloseDir, true);
    drawSlantedRectBar(cxR, cyR, wR, 5, cameo.slantedCloseDir, false);
  } else if (cameo.active && cameo.wideShockEyes) {
    int shockR = minI(r + 2, minI(wL, hL) / 3);
    drawEyeWithSkin(rs.skin, EMOTION_SURPRISED, rs.petMood, cxL, cyL, wL + 2,
                    hL + 2, shockR, 0, 0, 0, true, true);
    drawEyeWithSkin(rs.skin, EMOTION_SURPRISED, rs.petMood, cxR, cyR, wR + 2,
                    hR + 2, shockR, 0, 0, 0, false, true);
  } else if (rs.emotion == EMOTION_COOL) {
    drawCoolSunglasses(cxL, cyL, cxR, cyR, wL, wR, hL, hR, now);
  } else if (rs.emotion == EMOTION_DIZZY) {
    int maxR = maxI(12, minI(wL, hL) / 2);
    drawDizzySpiral(cxL, cyL, maxR, now, false);
    drawDizzySpiral(cxR, cyR, maxR, now, true);
  } else if (rs.emotion == EMOTION_DEAD) {
    drawDeadKoEye(cxL, cyL, wL, hL);
    drawDeadKoEye(cxR, cyR, wR, hR);
  } else {
    if (cameo.active && (cameo.closeAmtL >= 0.82f || (cameo.closeAmtL > 0.35f && hL <= 6))) {
      drawClosedRectBar(cxL, cyL, wL, hL);
    } else {
      drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxL, cyL, wL, hL, r,
                      lidInL, lidOutL, iround(cheekL), true, gl);
    }
    if (cameo.active && (cameo.closeAmtR >= 0.82f || (cameo.closeAmtR > 0.35f && hR <= 6))) {
      drawClosedRectBar(cxR, cyR, wR, hR);
    } else {
      drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxR, cyR, wR, hR, r,
                      lidInR, lidOutR, iround(cheekR), false, gl);
    }
  }

  // Under-eye blush/crinkle marks intentionally omitted across all emotions
  // for clean monochrome OLED eyes.
  (void)faceNow.blush;
  (void)drawBlushMarks;

  // ---- Mouth (hidden completely in EMO-style EMOTION_SINGING so big mic shines)
  int mx = 64 + iround((headLagX + offX) * 0.35f);
  int myBase =
      50 + iround(clampf(offY * 0.45f + headLagY * 0.20f, -2.0f, 2.0f));
  int mxMouth = mx;
  bool mouthTalking = !isSingingMood && ((rs.emotion == EMOTION_SPEAKING) || speechActive);
  if (mouthTalking && !s_wasMouthTalking) {
    speakW = fmaxf(8.0f, faceNow.mouthW);
    speakH = fmaxf(2.0f, faceNow.mouthH);
  } else if (!mouthTalking && s_wasMouthTalking) {
    faceNow.mouthW = speakW;
    faceNow.mouthH = speakH;
  }
  s_wasMouthTalking = mouthTalking;

  if (rs.emotion == EMOTION_IDLE && idleYawnMouth > 0.08f) {
    int mw = 8 + iround(idleYawnMouth * 6.0f);
    int mh = 3 + iround(idleYawnMouth * 8.0f);
    drawMouthShape(mxMouth, myBase, mw, mh, 0.0f, MOUTH_NORMAL);
  } else if (mouthTalking) {
    float activeAmp = speechActive ? getSpeechAmplitude() : 0.0f;
    float bright = speechActive ? getSpeechBrightness() : 0.0f;
    if (activeAmp < 0.015f) {
      // Natural pause between words: smoothly settle into expression's resting
      // curve
      float restW =
          fmaxf(isSingingMood ? 11.0f : 14.0f, faceNow.mouthW * 0.85f);
      speakW = approach(speakW, restW, 34.0f, dt);
      speakH = approach(speakH, 2.0f, 38.0f, dt);
      int mw = iround(speakW);
      drawMouthShape(mxMouth, myBase + iround(faceNow.mouthY), mw, 2,
                     faceNow.mouthCurve, faceNow.mouthStyle);
    } else {
      // Real DMA-aligned audio-driven viseme lip sync (vocals-only gate during singing)
      float linSpk = 0.0f;
      if (isSingingMood) {
        static float s_songEnv = 0.05f;
        s_songEnv += (activeAmp - s_songEnv) * clampf(dt * 2.5f, 0.01f, 0.2f);
        float vocalGate = clampf((bright - 0.22f) * 3.8f, 0.0f, 1.0f);
        float relBeat = clampf((activeAmp - s_songEnv * 0.55f) * 7.5f, 0.0f, 1.0f);
        float stressBoost = clampf(getSpeechStress() * 0.85f, 0.0f, 0.45f);
        linSpk = clampf((relBeat + stressBoost) * vocalGate, 0.0f, 1.0f);
      } else {
        linSpk = clampf((activeAmp - 0.015f) * 4.2f, 0.0f, 1.0f);
      }
      float normSpk =
          powf(linSpk, 0.72f); // Gentle boost so normal speech opens clearly
      // Blend LipSyncFrame amplitude with current mood (sad = lower cap, excited = wider)
      Mood curMood = moodGetCurrent();
      float moodAmpScale = 1.0f;
      float moodAmpCap = 1.0f;
      if (curMood.valence < -0.25f) {
        moodAmpCap = 0.72f;
        moodAmpScale = 0.82f;
      } else if (curMood.valence > 0.35f && curMood.arousal > 0.58f) {
        moodAmpScale = 1.15f;
        moodAmpCap = 1.05f;
      }
      normSpk = clampf(normSpk * moodAmpScale, 0.0f, moodAmpCap);
      float t = (float)(now % 600000UL) / 1000.0f;
      float nuance = 0.90f + 0.10f * sinf(t * 14.5f);

      // Spectral vowel shaping: low <500Hz formants -> rounder 'O'/'U' oval,
      // sibilants -> wider tighter slit; crisp closure speed on consonants
      float vowelRound =
          (!isSingingMood)
              ? clampf((0.40f - bright) * 2.6f * normSpk, 0.0f, 1.0f)
              : 0.0f;
      float wShape = 0.88f + 0.34f * bright - 0.26f * vowelRound;
      float hShape = 1.12f - 0.34f * bright + 0.22f * vowelRound;
      float tw = (13.0f + 8.0f * normSpk * nuance) * wShape;
      float th = (4.0f + 8.5f * normSpk) * hShape;
      speakW = approach(speakW, clampf(tw, 8.0f, isSingingMood ? 15.0f : 26.0f),
                        40.0f, dt);
      speakH = approach(speakH, clampf(th, 3.0f, 12.0f), 56.0f, dt);
      int mw = iround(speakW);
      int mh = iround(speakH);
      int myTalk =
          minI(53, myBase + iround(faceNow.mouthY) + maxI(0, (mh - 3) / 4));

      if (mh <= 3) {
        drawMouthShape(mxMouth, myTalk, mw, 2, faceNow.mouthCurve * 0.85f,
                       MOUTH_NORMAL);
      } else if (vowelRound > 0.50f && mh >= 6) {
        drawMouthShape(mxMouth, myTalk, mw, mh, 0.0f, MOUTH_NORMAL);
      } else if (faceNow.mouthCurve > 0.40f) {
        drawMouthShape(mxMouth, myTalk, mw, mh, faceNow.mouthCurve,
                       MOUTH_NORMAL);
      } else if (faceNow.mouthCurve < -0.40f) {
        drawMouthShape(mxMouth, myTalk, mw, mh, faceNow.mouthCurve,
                       MOUTH_NORMAL);
      } else {
        drawMouthShape(mxMouth, myTalk, mw, mh, 0.0f, MOUTH_NORMAL);
      }
    }
  } else if (cameo.active && cameo.mouthMode != 0) {
    if (cameo.mouthMode == 1 && rs.showMouth) {
      drawMouthShape(mx, myBase + 1, cameo.mouthW, cameo.mouthH,
                     cameo.mouthCurve, cameo.mouthStyle);
    }
    // mouthMode == 2 cleanly hides bottom mouth behind open book prop
  } else if (!isSingingMood && rs.showMouth && faceNow.mouthW > 3) {
    float gMorph = clampf(s_mouthMorphGain, 0.0f, 1.0f);
    int mwReact = iround(faceNow.mouthW) +
                  ((reactNorm > 0.78f) ? 3 : iround(reactNorm * 2.5f));
    float mhEff = 2.0f + (faceNow.mouthH - 2.0f) * gMorph + mouthPulse;
    float curveReact =
        ((reactNorm > 0.78f) ? 0.0f : faceNow.mouthCurve) * gMorph;
    uint8_t styleDraw =
        (gMorph < 0.28f) ? (uint8_t)MOUTH_NORMAL : faceNow.mouthStyle;
    drawMouthShape(mxMouth, myBase + iround(faceNow.mouthY), mwReact,
                   iround(mhEff), curveReact, styleDraw);
  }

  if (rs.emotion == EMOTION_LISTENING) {
    // -----------------------------------------------------------------------
    // MINIMAL & MODERN VOICE DOTS (Google / Siri / ChatGPT style):
    // 4 smooth rounded glowing capsules reacting to live microphone energy!
    // -----------------------------------------------------------------------
    const int centerY = 53;
    float liveMic = fmaxf(soundLevel, soundLevelGetListening());
    bool locked = soundLevelIsSpeechLocked();
    float t = (float)(now % 100000UL) / (locked ? 95.0f : 150.0f);
    float liveSnd = clampf(liveMic * 12.0f, locked ? 1.5f : 0.0f, 10.0f);

    const int dotX[4] = {50, 58, 66, 74};
    for (int i = 0; i < 4; i++) {
      float phase = (float)i * 0.85f;
      float wave = 0.5f + 0.5f * sinf(t * 3.6f - phase);
      int dotH = 4 + iround(wave * (3.0f + liveSnd));
      if (dotH > 16)
        dotH = 16;
      int rx = dotX[i];
      int ry = centerY - dotH / 2;
      display.fillRoundRect(rx, ry, 4, dotH, 2, SSD1306_WHITE);
    }
  }

  if (rs.emotion == EMOTION_ERROR && !eyeBlinking) {
    if (((now / 260) & 1) == 0 && hL > 12) {
      // Draw bold high-contrast '!' badge in center between eyes so it pops on
      // all 5 skins
      display.fillRoundRect(60, cy - 8, 8, 15, 2, SSD1306_BLACK);
      display.drawRoundRect(60, cy - 8, 8, 15, 2, SSD1306_WHITE);
      display.fillRect(63, cy - 5, 2, 5, SSD1306_WHITE);
      display.fillRect(63, cy + 2, 2, 2, SSD1306_WHITE);
    }
  }

  const int eyeLeftOuter = cxL - wL / 2;
  const int eyeRightOuter = cxR + wR / 2;
  const int eyeTopL = cyL - hL / 2;
  const int eyeTopR = cyR - hR / 2;
  auto placeTopRightBadge = [&](int halfW, int badgeH, int prefY, int &outX,
                                int &outY) -> bool {
    outX = maxI(118, minI(127 - halfW, eyeRightOuter + halfW + 2));
    outY = maxI(1, prefY);
    if (outX - halfW <= eyeRightOuter + 1 && outY + badgeH >= eyeTopR) {
      int aboveY = eyeTopR - badgeH - 2;
      if (aboveY >= 1) {
        outY = aboveY;
      } else if (outX - halfW <= eyeRightOuter) {
        return false; // Skip drawing over eye when pressed into top-right corner
      }
    }
    return true;
  };

  if (rs.emotion == EMOTION_THINKING) {
    auto drawThoughtTrail = [&](bool onLeft, bool brightTip) {
      float p = (float)(now % 1200UL) / 1200.0f;
      if (onLeft) {
        int bx = minI(10, maxI(7, eyeLeftOuter - 3));
        if (p > 0.15f && bx + 1 < eyeLeftOuter)
          display.fillCircle(bx, 13, 1, SSD1306_WHITE);
        if (p > 0.45f)
          display.fillCircle(maxI(5, bx - 2), 9, 2, SSD1306_WHITE);
        if (p > 0.72f) {
          int b3x = maxI(3, bx - 6);
          display.fillCircle(b3x, 4, 3, SSD1306_WHITE);
          if (!brightTip)
            display.drawPixel(b3x + 1, 3, SSD1306_BLACK);
        }
      } else {
        int bx = maxI(117, minI(120, eyeRightOuter + 3));
        if (p > 0.15f && bx - 1 > eyeRightOuter)
          display.fillCircle(bx, 13, 1, SSD1306_WHITE);
        if (p > 0.45f)
          display.fillCircle(minI(122, bx + 2), 9, 2, SSD1306_WHITE);
        if (p > 0.72f) {
          int b3x = minI(124, bx + 6);
          display.fillCircle(b3x, 4, 3, SSD1306_WHITE);
          if (!brightTip)
            display.drawPixel(b3x - 1, 3, SSD1306_BLACK);
        }
      }
    };

    switch (rs.thinkMood) {
    case THINK_CURIOUS_LEFT:
    case THINK_PUZZLED_TILT:
      drawThoughtTrail(true, false);
      break;
    case THINK_DEEP_CALCULATE: {
      int active = (int)((now / 360UL) % 3);
      for (int i = 0; i < 3; i++) {
        display.fillCircle(57 + i * 7, 4, (i == active) ? 2 : 1,
                           SSD1306_WHITE);
      }
      break;
    }
    case THINK_AHA_BREW:
      drawThoughtTrail(false, true);
      break;
    case THINK_RECALL_SKY:
    case THINK_QUIZZICAL_RIGHT:
    default:
      drawThoughtTrail(false, false);
      break;
    }
  }

  if (rs.emotion == EMOTION_EVIL) {
    int baseL = maxI(9, eyeTopL - 1);
    int baseR = maxI(9, eyeTopR - 1);
    display.fillTriangle(cxL - 10, baseL, cxL - 16, maxI(1, baseL - 8),
                         cxL - 4, baseL, SSD1306_WHITE);
    display.fillTriangle(cxR + 4, baseR, cxR + 16, maxI(1, baseR - 8),
                         cxR + 10, baseR, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_CRYING) {
    int baseY_L = cyL + maxI(6, hL / 2 - iround(cheekL) / 2);
    int baseY_R = cyR + maxI(6, hR / 2 - iround(cheekR) / 2);
    int fallSpan = 14;
    int tearL = (int)((now / 48UL) % (uint32_t)fallSpan);
    int tearR = (tearL + fallSpan / 2) % fallSpan;
    int dropXL = cxL - maxI(4, wL / 5);
    int dropXR = cxR + maxI(4, wR / 5);
    int dropYL = minI(60, baseY_L + 1 + tearL);
    int dropYR = minI(60, baseY_R + 1 + tearR);
    // Crisp glistening tear well + falling 2px teardrop from both eyes
    display.drawFastHLine(dropXL - 2, baseY_L, 5, SSD1306_WHITE);
    display.drawFastHLine(dropXR - 2, baseY_R, 5, SSD1306_WHITE);
    display.fillRoundRect(dropXL - 1, dropYL, 3, (tearL > 10) ? 3 : 4, 1,
                          SSD1306_WHITE);
    display.fillRoundRect(dropXR - 1, dropYR, 3, (tearR > 10) ? 3 : 4, 1,
                          SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_HEARTS) {
    int hYL = maxI(1, 5 + iround(swing(now, 650.0f) * 2.0f));
    int hYR = maxI(1, 5 + iround(swing(now + 325UL, 650.0f) * 2.0f));
    int lx = maxI(1, minI(3, eyeLeftOuter - 9));
    int rx = minI(120, maxI(118, eyeRightOuter + 2));
    if (lx + 6 < eyeLeftOuter)
      display.drawBitmap(lx, hYL, heartBmp, 7, 6, SSD1306_WHITE);
    if (rx > eyeRightOuter)
      display.drawBitmap(rx, hYR, heartBmp, 7, 6, SSD1306_WHITE);
  }

  if (isSingingMood) {
    // Big EMO-style mic head stays centered at lips area (y ~ 36..52 -> hy=45),
    // while Left <-> Right hand swaps smoothly every phrase and bobs to beat.
    int micBob = speechActive
                     ? -iround(clampf(spkAmp * 9.0f, 0.0f, 3.0f))
                     : iround(swing(now, 280.0f) * 1.2f);
    int micSwayX = iround(swing(now, 640.0f) * 1.5f);
    int micBaseX = singHandRight ? 56 : 42; // keeps mic ball centered at x=64
    int micX = micBaseX + micSwayX;
    int micY = 36 + micBob + singMicSlideY;
    if (micY < SCREEN_HEIGHT - 1) {
      drawSingingMicSprite(micX, micY, singHandRight);
    }
  }

  if (cameo.active) {
    drawCameoProps(cameo, mx, myBase, eyeLeftOuter, eyeRightOuter, eyeTopL,
                   eyeTopR, cyR + hR / 2, rs.showMouth, now);
  }

  if (rs.emotion == EMOTION_NERVOUS) {
    int swX = 0, swY = 0;
    if (placeTopRightBadge(3, 7, 5 + iround(swing(now, 200.0f) * 2.0f), swX,
                           swY)) {
      display.fillCircle(swX, swY + 4, 2, SSD1306_WHITE);
      display.drawFastVLine(swX, swY, 3, SSD1306_WHITE);
      display.drawPixel(swX - 1, swY + 2, SSD1306_WHITE);
      display.drawPixel(swX + 1, swY + 2, SSD1306_WHITE);
    }
  }

  // Side/top star & sparkle glyphs removed across all emotions (excited, proud, smug, dizzy)
  if (rs.emotion == EMOTION_CURIOUS && !eyeBlinking) {
    int qx = 0, qy = 0;
    if (placeTopRightBadge(3, 8, 2 + iround(swing(now, 420.0f) * 1.5f), qx,
                           qy)) {
      drawQuestionMarkGlyph(qx, qy);
    }
  }

  if (rs.emotion == EMOTION_CONFUSED && !eyeBlinking) {
    int qx = 0, qy = 0;
    if (placeTopRightBadge(3, 8, 3 + iround(swing(now, 240.0f) * 2.0f), qx,
                           qy)) {
      drawQuestionMarkGlyph(qx, qy);
    }
  }

  if (rs.emotion == EMOTION_ANGRY) {
    int ax = 0, ay0 = 0;
    if (placeTopRightBadge(4, 7, 2, ax, ay0)) {
      int ay = ay0 + 3;
      bool big = (((now / 260UL) & 1) == 0);
      int rOff = big ? 3 : 2;
      display.drawFastHLine(ax - rOff, ay - 1, 2, SSD1306_WHITE);
      display.drawFastVLine(ax - 1, ay - rOff, 2, SSD1306_WHITE);
      display.drawFastHLine(ax + 1, ay + 1, 2, SSD1306_WHITE);
      display.drawFastVLine(ax + 1, ay + 1, 2, SSD1306_WHITE);
      if (big) {
        display.drawPixel(ax - 2, ay + 2, SSD1306_WHITE);
        display.drawPixel(ax + 2, ay - 2, SSD1306_WHITE);
      }
    }
  }

  if (rs.emotion == EMOTION_SURPRISED &&
      (uint32_t)(now - rs.emotionStartedAt) < 550UL) {
    display.drawLine(1, 4, 5, 7, SSD1306_WHITE);
    display.drawLine(2, 10, 6, 11, SSD1306_WHITE);
    display.drawLine(126, 4, 122, 7, SSD1306_WHITE);
    display.drawLine(125, 10, 121, 11, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_PARTY) {
    if (((now / 150) % 2) == 0) {
      display.fillRect(3, 8, 2, 2, SSD1306_WHITE);
      display.fillRect(123, 10, 2, 2, SSD1306_WHITE);
      display.fillRect(58, 5, 2, 2, SSD1306_WHITE);
      display.fillRect(68, 13, 2, 2, SSD1306_WHITE);
    } else {
      display.fillRect(2, 16, 2, 2, SSD1306_WHITE);
      display.fillRect(124, 18, 2, 2, SSD1306_WHITE);
      display.fillRect(63, 7, 2, 2, SSD1306_WHITE);
      display.fillRect(59, 15, 2, 2, SSD1306_WHITE);
    }
  }

  drawFlourishAt(now, rs);

  float holdProg = getTopTouchHoldProgress();
  if (holdProg > 0.01f) {
    int bw = maxI(4, iround(60.0f * clampf(holdProg, 0.0f, 1.0f)));
    display.fillRect(32, 59, 64, 5, SSD1306_BLACK);
    display.drawRoundRect(33, 60, 62, 4, 1, SSD1306_WHITE);
    display.fillRect(34, 61, bw, 2, SSD1306_WHITE);
  }

  presentDisplay(false);
}

void drawBootMouth(int cx, int cy, int w, int h, float curve) {
  drawMouthShape(cx, cy, w, h, curve, MOUTH_NORMAL);
}