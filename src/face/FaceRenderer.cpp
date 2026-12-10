#include "face/FaceRenderer.h"
#include "config/AppConfig.h"
#include "face/BootWakeAnim.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "face/FaceIdle.h"
#include "face/FaceSkins.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include "hardware/TouchController.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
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
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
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

// ---------------------------------------------------------------------------
// Face state integration
// ---------------------------------------------------------------------------
static uint32_t lastRenderAt = 0;
static float velW = 0, velH = 0, velGap = 0, velY = 0;
static float velGazeX = 0, velGazeY = 0;
static float speakW = 16, speakH = 3;
static float singMouthShift = 0.0f;
static float headLagX = 0.0f, headLagY = 0.0f;
static uint32_t speakNextSaccadeAt = 0;
static float speakGazeTgtX = 0.0f;
static float speakGazeTgtY = -1.2f;
static bool speakLookingAtUser = true;

static void stepFace(const FaceRenderState &rs, float dt) {
  float omega = 24.0f;
  float zeta = 0.62f;
  if (rs.emotion == EMOTION_SURPRISED || rs.emotion == EMOTION_SCARED ||
      rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PARTY) {
    omega = 29.0f;
    zeta = 0.52f;
  } else if (rs.emotion == EMOTION_BORED || rs.emotion == EMOTION_SAD ||
             rs.emotion == EMOTION_CRYING || rs.emotion == EMOTION_SLEEPING) {
    omega = 16.0f;
    zeta = 0.84f;
  }

  const FaceState &tgt = rs.tgt;
  springStep(faceNow.w, velW, tgt.w, omega, zeta, dt);
  springStep(faceNow.h, velH, tgt.h, omega, zeta, dt);
  springStep(faceNow.gap, velGap, tgt.gap, omega, zeta, dt);
  springStep(faceNow.y, velY, tgt.y, omega, zeta, dt);
  if (!isfinite(faceNow.w) || faceNow.w < 2.0f)
    faceNow.w = 2.0f;
  if (!isfinite(faceNow.h) || faceNow.h < 0.0f)
    faceNow.h = 0.0f;

  // Factor shared R = 11.5f exponential coefficient once per frame.
  const float kR = 1.0f - expf(-11.5f * dt);
  faceNow.r = approachK(faceNow.r, tgt.r, kR);
  faceNow.lidIn = approachK(faceNow.lidIn, tgt.lidIn, kR);
  faceNow.lidOut = approachK(faceNow.lidOut, tgt.lidOut, kR);
  faceNow.lidInR = approachK(faceNow.lidInR, tgt.lidInR, kR);
  faceNow.lidOutR = approachK(faceNow.lidOutR, tgt.lidOutR, kR);
  faceNow.cheek = approachK(faceNow.cheek, tgt.cheek, kR);
  faceNow.cheekR = approachK(faceNow.cheekR, tgt.cheekR, kR);
  faceNow.hR = approachK(faceNow.hR, tgt.hR, kR);
  faceNow.wR = approachK(faceNow.wR, tgt.wR, kR);
  faceNow.headTilt = approach(faceNow.headTilt, tgt.headTilt, 10.0f, dt);
  faceNow.glint = approach(faceNow.glint, tgt.glint, 13.0f, dt);
  faceNow.blush = approach(faceNow.blush, tgt.blush, 5.5f, dt);
  faceNow.mouthW = approachK(faceNow.mouthW, tgt.mouthW, kR);
  faceNow.mouthH = approachK(faceNow.mouthH, tgt.mouthH, kR);
  faceNow.mouthCurve = approachK(faceNow.mouthCurve, tgt.mouthCurve, kR);
  faceNow.mouthY = approachK(faceNow.mouthY, tgt.mouthY, kR);
  faceNow.mouthStyle = tgt.mouthStyle;
  faceNow.pupilScale = approach(faceNow.pupilScale, tgt.pupilScale, 9.0f, dt);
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
    display.fillRoundRect(cx - 5, cy + 1, 4, 2, 1, SSD1306_WHITE);
    display.fillRoundRect(cx + 1, cy + 1, 4, 2, 1, SSD1306_WHITE);
  }
}

// Mouth shapes supporting expressive primitives + emotion-colored open shapes
static int calcMouthBottomExtent(int w, int h, float curve, uint8_t style) {
  int halfW = maxI(2, w / 2);
  float ac = fabsf(curve);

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
      int depth = iround(h * sqrtf(fmaxf(0.0f, 1.0f - t * t)));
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
      int depth = iround(h * sqrtf(fmaxf(0.0f, 1.0f - t * t)));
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
      int depth = iround(h * sqrtf(fmaxf(0.0f, 1.0f - t * t)));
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
// Tilted 12x16 handheld vocal mic (perforated grille + collar + tapered handle)
static const uint8_t PROGMEM micBmp[] = {
    0x1C, 0x00, 0x3E, 0x00, 0x55, 0x00, 0xEB, 0x80, 0xD5, 0x80, 0xFE,
    0x00, 0x7C, 0xC0, 0x31, 0xC0, 0x03, 0x80, 0x01, 0xC0, 0x00, 0xA0,
    0x00, 0xE0, 0x00, 0x60, 0x00, 0x60, 0x00, 0x30, 0x00, 0x30};

static void drawSingingMicSprite(int x, int y, bool mirrorLeftSide) {
  if (!mirrorLeftSide) {
    display.drawBitmap(x, y, micBmp, 12, 16, SSD1306_WHITE);
    return;
  }
  for (int r = 0; r < 16; r++) {
    uint8_t b0 = pgm_read_byte(&micBmp[r * 2]);
    uint8_t b1 = pgm_read_byte(&micBmp[r * 2 + 1]);
    uint16_t rowBits = ((uint16_t)b0 << 4) | ((uint16_t)(b1 >> 4));
    for (int c = 0; c < 12; c++) {
      if (rowBits & (1U << (11 - c))) {
        display.drawPixel(x + (11 - c), y + r, SSD1306_WHITE);
      }
    }
  }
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
  if (rs.flourish == FL_NONE)
    return;
  uint32_t dt = now - rs.flourishT0;
  if (dt > 1300) {
    Flourish expected = rs.flourish;
    flourish.compare_exchange_strong(expected, FL_NONE);
    return;
  }
  if (rs.emotion == EMOTION_SLEEPING)
    return;
  float p = dt / 1300.0f;
  if (p > 0.85f)
    return;
  // Ease-out rise with a little side-to-side float
  float e = 1.0f - (1.0f - p) * (1.0f - p);
  int y = 50 - iround(e * 26.0f);
  int dx = iround(swing(dt, 120.0f) * 3.0f * p);
  // Flicker out near the end instead of vanishing abruptly
  if (!(p > 0.7f && ((now / 60) & 1))) {
    drawOneFlourishGlyph(rs.flourish, 64 + dx, y, false);
  }
  // Secondary trailing mini-particle for extra sparkle
  if (dt > 180) {
    float p2 = (float)(dt - 180) / 1120.0f;
    if (p2 < 0.80f && !(p2 > 0.65f && (((now + 30) / 60) & 1))) {
      float e2 = 1.0f - (1.0f - p2) * (1.0f - p2);
      int y2 = 52 - iround(e2 * 22.0f);
      int dx2 = -iround(swing(dt, 140.0f) * 4.0f * p2);
      drawOneFlourishGlyph(rs.flourish, 64 + 12 + dx2, y2, true);
    }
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

// Custom clean vector Z renderer (crisp 1px lines on 128x64 OLED)
void drawCrispZ(int x, int y, int size) {
  if (x < 0 || x + size > 128 || y < 0 || y + size > 64)
    return;
  display.drawFastHLine(x, y, size, SSD1306_WHITE);
  display.drawFastHLine(x, y + size - 1, size, SSD1306_WHITE);
  display.drawLine(x + size - 1, y, x, y + size - 1, SSD1306_WHITE);
  if (size >= 8) {
    display.drawLine(x + size - 2, y, x - 1, y + size - 1, SSD1306_WHITE);
  }
}

static void drawSleepingFace(uint32_t now) {
  display.clearDisplay();

  // 1. Organic, peaceful respiratory rhythm (~3.8s period = ~16 breaths/min)
  // Asymmetric cycle: gentle inhale lift (38%), relaxed exhale settle (62%)
  uint32_t breathTime = now % 3800;
  float phase = (float)breathTime / 3800.0f;
  float breath;
  if (phase < 0.38f) {
    breath = sinf((phase / 0.38f) * HALF_PI_F); // 0.0 -> 1.0 inhale
  } else {
    breath = cosf(((phase - 0.38f) / 0.62f) * HALF_PI_F); // 1.0 -> 0.0 exhale
  }

  // Smooth chest/face elevation (0 to 2 pixels)
  int by = iround(breath * 2.0f);

  // 2. Rare REM dream flutter: every 10 seconds, a subtle 180ms micro-flutter
  int flutter = 0;
  if ((now % 10000 < 180) && ((now / 45) & 1)) {
    flutter = 1;
  }

  int sleepY = 32 + by - flutter;
  const int gapVal = 28;
  const int cL = 64 - gapVal; // 36
  const int cR = 64 + gapVal; // 92

  // 3. Flat sleeping eye bars ("asleep": { "w": 30, "h": 3, "rt": 1, "rb": 1 })
  const int SLEEP_W = 30;
  const int SLEEP_H = 3;
  const int SLEEP_R = 1;
  display.fillRoundRect(cL - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);
  display.fillRoundRect(cR - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);

  // 4. Subtle REM sleep murmur mouth when dreaming (10s window)
  uint32_t remCycle = now % 10000UL;
  if (remCycle < 900) {
    if ((remCycle >= 100 && remCycle < 300) ||
        (remCycle >= 500 && remCycle < 720)) {
      display.drawCircle(64, sleepY + 18, 2, SSD1306_WHITE);
    } else {
      display.drawFastHLine(62, sleepY + 18, 5, SSD1306_WHITE);
    }
  }

  // 5. Two floating Z snore glyphs rising from right eye corner
  for (int i = 0; i < 2; i++) {
    uint32_t zTime = (now + (uint32_t)i * 1500) % 3000;
    float zp = (float)zTime / 3000.0f; // 0.0 to 1.0

    // Drift upward and to the right from the right eye corner
    float sway = sinf(zp * PI_F) * 2.0f;
    int zx = 106 + iround(zp * 10.0f + sway);
    int zy = 24 - iround(zp * 20.0f);

    if (zy >= 2 && zy <= 30 && zx <= 120) {
      int zSize = (zp < 0.5f) ? 5 : 7;
      bool visible = (zp <= 0.85f) || (((now / 50) & 1) != 0);
      if (visible) {
        drawCrispZ(zx, zy, zSize);
      }
    }
  }

  display.setTextSize(1);
  presentDisplay();
}

// ---------------------------------------------------------------------------
// Skin accents and decorations
// ---------------------------------------------------------------------------
void drawSkinAccents(uint32_t now, int cxL, int cxR, int cy, int w, int h,
                     int lidIn, int lidOut) {
  // Accents reserved for future themes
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
  int dx = x1 - x0;
  int dy = y1 - y0;
  int steps = maxI(1, maxI(abs(dx), abs(dy)));
  for (int i = 0; i <= steps; i++) {
    int px = x0 + (dx * i) / steps;
    int py = y0 + (dy * i) / steps;
    display.fillCircle(px, py, rad, SSD1306_WHITE);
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
  float mouthPulse = 0.0f;
  float reactNorm = 0.0f;
  bool canReactSound =
      soundReactiveEnabled && bootWakeDone() && !speechActive &&
      (soundLevel > SOUND_REACT_ACTIVE_LEVEL) &&
      rs.emotion != EMOTION_SLEEPING && rs.emotion != EMOTION_LISTENING &&
      rs.emotion != EMOTION_THINKING && rs.emotion != EMOTION_ERROR &&
      rs.emotion != EMOTION_DEAD && rs.emotion != EMOTION_CRYING &&
      rs.emotion != EMOTION_SPEAKING;
  if (canReactSound) {
    reactNorm = clampf((soundLevel - SOUND_REACT_ACTIVE_LEVEL) /
                           (1.0f - SOUND_REACT_ACTIVE_LEVEL),
                       0.0f, 1.0f);
    if (reactNorm > 0.78f) {
      // Crisp wide-eyed "O" perk on sudden claps or loud bursts
      eyeOffset = 4.5f + (reactNorm - 0.78f) * 8.0f;
      mouthPulse = 6.5f + (reactNorm - 0.78f) * 8.0f;
    } else {
      // Attentive wide eyes & expressive mouth bounce on voice/music
      eyeOffset = reactNorm * 5.2f;
      mouthPulse = reactNorm * 6.8f;
    }
  }

  bool skinChanged = false;
  if (lastEyeSkin != rs.skin) {
    skinChanged = true;
    lastEyeSkin = rs.skin;
  }

  float dt =
      (lastRenderAt == 0) ? 0.033f : (float)(now - lastRenderAt) / 1000.0f;
  lastRenderAt = now;
  dt = clampf(dt, 0.001f, 0.08f);

  if (rs.tweenMs <= 0 || skinChanged) {
    faceNow = rs.tgt;
    velW = velH = velGap = velY = 0.0f;
  } else {
    float speedScale = clampf(220.0f / (float)rs.tweenMs, 0.35f, 2.5f);
    stepFace(rs, dt * speedScale);
  }

  if (rs.emotion == EMOTION_SLEEPING) {
    drawSleepingFace(now);
    return;
  }

  // ---- Dynamic Singing Choreography (Left <-> Right mic, Eyes Open <-> ^ ^)
  bool isSingingMood = (rs.emotion == EMOTION_SINGING);
  bool singMicRight = true;
  float singCloseAmt = 0.0f;
  int singMicSlideY = 0;
  uint32_t singLocalT = 0;
  if (isSingingMood) {
    uint32_t singElapsed = (uint32_t)(now - rs.emotionStartedAt);
    const uint32_t SIDE_PERIOD = 2800UL;
    singMicRight = ((singElapsed / SIDE_PERIOD) & 1) == 0;
    singLocalT = singElapsed % SIDE_PERIOD;

    // Smooth slide-in (0..180ms) and slide-out (2620..2800ms) for mic handoffs
    if (singLocalT < 180UL) {
      float p = 1.0f - (float)singLocalT / 180.0f;
      singMicSlideY = iround(p * p * 16.0f);
    } else if (singLocalT > SIDE_PERIOD - 180UL) {
      float p = (float)(singLocalT - (SIDE_PERIOD - 180UL)) / 180.0f;
      singMicSlideY = iround(p * p * 16.0f);
    }

    // Expressive eyes: open groove -> joyful ^ ^ closed chorus -> back open
    if (singLocalT >= 1100UL && singLocalT < 2250UL) {
      if (singLocalT < 1300UL) {
        singCloseAmt = (float)(singLocalT - 1100UL) / 200.0f;
      } else if (singLocalT < 2050UL) {
        singCloseAmt = 1.0f;
      } else {
        singCloseAmt = (float)(2250UL - singLocalT) / 200.0f;
      }
    }

    float singSideTgt = (singLocalT < SIDE_PERIOD - 180UL)
                            ? (singMicRight ? -7.0f : 7.0f)
                            : 0.0f;
    singMouthShift = approach(singMouthShift, singSideTgt, 14.0f, dt);
  } else {
    singMouthShift = approach(singMouthShift, 0.0f, 16.0f, dt);
  }

  // ---- Gaze -------------------------------------------------------------
  float tx = rs.gazeTgtX, ty = rs.gazeTgtY;
  if (!isfinite(tx))
    tx = 0.0f;
  if (!isfinite(ty))
    ty = 0.0f;
  bool speechGazeActive = (rs.emotion == EMOTION_SPEAKING) ||
                          (isSpeechPlaying() && !rs.tgt.gazeLock);

  float spkAmp = speechActive ? getSpeechAmplitude() : 0.0f;
  float spkTilt = 0.0f;
  float spkEyePerk = 0.0f;
  if (reactNorm > 0.0f) {
    spkTilt += swing(now, 520.0f) * reactNorm * 1.8f;
  }
  if (isSingingMood) {
    float lean = singMicRight ? 1.0f : -1.0f;
    spkTilt = lean + swing(now, 250.0f) * 1.2f;
  } else if (rs.emotion == EMOTION_DIZZY) {
    spkTilt = swing(now, 180.0f) * 2.2f;
  }
  if (speechActive || rs.emotion == EMOTION_SPEAKING) {
    if (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_HAPPY ||
        rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PROUD ||
        rs.emotion == EMOTION_CURIOUS || rs.emotion == EMOTION_CUTE) {
      float storyAlt = (((now / 5000UL) & 1) == 0) ? 0.8f : -0.8f;
      spkTilt = swing(now, 1450.0f) * 1.4f + storyAlt;
    }
    if (spkAmp > 0.14f) {
      spkEyePerk = clampf((spkAmp - 0.14f) * 8.0f, 0.0f, 2.0f);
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
    // Varied thinking gaze choreography matching current ThinkMood
    switch (rs.thinkMood) {
    case THINK_CURIOUS_LEFT:
      tx = -2.6f + swing(now, 2200.0f) * 0.5f;
      ty = -3.6f + swing(now, 1800.0f) * 0.35f;
      break;
    case THINK_DEEP_CALCULATE:
      tx = swing(now, 900.0f) * 3.8f;
      ty = -1.6f + cwing(now, 650.0f) * 0.5f;
      break;
    case THINK_RECALL_SKY:
      tx = swing(now, 1800.0f) * 1.6f;
      ty = -5.0f + swing(now, 1300.0f) * 0.4f;
      break;
    case THINK_PUZZLED_TILT:
      tx = -1.6f + swing(now, 1250.0f) * 1.8f;
      ty = -3.2f + cwing(now, 1000.0f) * 0.6f;
      break;
    case THINK_AHA_BREW:
      tx = 3.2f + swing(now, 1500.0f) * 0.8f;
      ty = -2.2f + swing(now, 1200.0f) * 0.4f;
      break;
    case THINK_QUIZZICAL_RIGHT:
    default:
      tx = 2.4f + swing(now, 2400.0f) * 0.5f;
      ty = -3.8f + swing(now, 1900.0f) * 0.35f;
      break;
    }
  } else if (rs.emotion == EMOTION_LISTENING) {
    // Attentive listening gaze: scans expectantly, then locks onto user when
    // speech starts
    if (soundLevelIsSpeechLocked()) {
      float liveMic = fmaxf(soundLevel, soundLevelGetListening());
      tx = swing(now, 1400.0f) * 0.45f;
      ty = -4.2f - clampf(liveMic * 3.0f, 0.0f, 1.0f);
      eyeOffset += 2.0f;
    } else {
      tx = swing(now, 500.0f) * 1.5f;
      ty = -4.5f;
    }
  } else if (isSingingMood) {
    // Glance toward active mic right after handoff, then lively stage eye
    // contact
    float dir = singMicRight ? 1.0f : -1.0f;
    if (singLocalT < 750UL) {
      tx = dir * 3.0f + swing(now, 400.0f) * 0.6f;
      ty = 0.6f + swing(now, 320.0f) * 0.4f;
    } else {
      tx = dir * 1.2f + swing(now, 360.0f) * 1.1f;
      ty = -2.0f + cwing(now, 280.0f) * 0.7f;
    }
  } else if (speechGazeActive) {
    // Dynamic conversational gaze: mostly direct eye contact with user,
    // punctuated by realistic thinking saccades and speech-reactive micro-nods.
    if ((int32_t)(now - speakNextSaccadeAt) >= 0) {
      if (!speakLookingAtUser) {
        speakLookingAtUser = true;
        speakGazeTgtX = (float)random(-8, 9) * 0.1f;
        speakGazeTgtY = -1.2f + (float)random(-4, 5) * 0.1f;
        speakNextSaccadeAt = now + 1500 + random(0, 1500);
        if (!eyeBlinking && random(0, 100) < 35)
          triggerTouchBlink(now);
      } else {
        speakLookingAtUser = false;
        int r = random(0, 100);
        if (r < 45) {
          speakGazeTgtX = (random(0, 2) == 0) ? -4.5f : 4.5f;
          speakGazeTgtY = -3.2f;
          speakNextSaccadeAt = now + 500 + random(0, 500);
        } else if (r < 75) {
          speakGazeTgtX = (random(0, 2) == 0) ? -5.2f : 5.2f;
          speakGazeTgtY = -0.5f;
          speakNextSaccadeAt = now + 400 + random(0, 450);
        } else {
          speakGazeTgtX = (float)random(-15, 16) * 0.1f;
          speakGazeTgtY = 2.0f;
          speakNextSaccadeAt = now + 350 + random(0, 400);
        }
        if (!eyeBlinking && random(0, 100) < 25)
          triggerTouchBlink(now);
      }
    }

    float spk = spkAmp;
    float driftX = swing(now, 750.0f) * 0.35f;
    float driftY = cwing(now, 820.0f) * 0.25f;
    tx = speakGazeTgtX + driftX;
    ty = speakGazeTgtY + driftY + (spk * 1.6f);
  }
  if (!rs.tgt.gazeLock && reactNorm > 0.05f) {
    ty -= reactNorm * 2.2f;
  }
  // Ballistic biological saccade spring (omega ~32 rad/s, zeta ~0.68)
  // Rapid acceleration, crisp ~5% micro-overshoot and elastic settle!
  const float SACCADE_OMEGA = 32.0f;
  const float SACCADE_ZETA = 0.68f;
  springStep(gazeX, velGazeX, tx, SACCADE_OMEGA, SACCADE_ZETA, dt);
  springStep(gazeY, velGazeY, ty, SACCADE_OMEGA, SACCADE_ZETA, dt);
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
    // Natural conversational speech cadence & head bounce tied to live speech
    // energy!
    float spk = getSpeechAmplitude();
    offY = (swing(now, 450.0f) * 0.5f + spk * 3.2f);
    sc = 1.0f + 0.015f * swing(now, 380.0f) + spk * 0.04f;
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
  case EMOTION_CRYING:
    offY = swing(now, 90.0f) * 1.5f;
    break;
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
  if (hasLivelyBounce && !redMot) {
    offY += swing(now, 480.0f) * 1.3f;
  }
  if (isSpeechPlaying() && rs.emotion != EMOTION_SPEAKING) {
    float spk = getSpeechAmplitude();
    offY += spk * 2.8f;
    sc += spk * 0.035f;
  } else if (reactNorm > 0.0f) {
    offY -= reactNorm * 2.2f + swing(now, 320.0f) * reactNorm * 1.3f;
    sc += reactNorm * 0.03f;
  }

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
  int w = maxI(2, iround(faceNow.w * sc));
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
  int tiltPx = redMot ? 0 : iround(faceNow.headTilt + spkTilt + headFollowTilt);
  int cy = iround(faceNow.y + scleraShiftY);
  int cyL = cy - tiltPx;
  int cyR = cy + tiltPx;
  int cxL = 64 - gap + scleraShiftX;
  int cxR = 64 + gap + scleraShiftX;

  float hLf = hBaseReact * openL;
  float hRf = hBaseReact * clampf(faceNow.hR, 0.1f, 2.0f) * openR;
  float speechCheekScale =
      (speechActive && rs.emotion == EMOTION_HAPPY) ? 0.45f : 1.0f;
  float spkCheekBump = 0.0f;
  if (speechActive &&
      (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_EXCITED ||
       rs.emotion == EMOTION_PROUD || rs.emotion == EMOTION_CUTE)) {
    spkCheekBump = clampf((spkAmp - 0.12f) * 14.0f, 0.0f, 3.5f);
  }
  float singCheekAdd = isSingingMood ? (singCloseAmt * 11.0f) : 0.0f;
  float cheekL = faceNow.cheek * speechCheekScale + spkCheekBump + singCheekAdd;
  float cheekR =
      faceNow.cheekR * speechCheekScale + spkCheekBump + singCheekAdd;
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

  int h = maxI(0, minI(iround(hBase), SCREEN_HEIGHT - 4));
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

  float extraLid = couplingLid + idleSighLid + idleYawnLid + idleSleepyDroop;
  int lidInL = maxI(0, iround(faceNow.lidIn + extraLid));
  int lidOutL = maxI(0, iround(faceNow.lidOut + extraLid));
  int lidInR = maxI(0, iround(faceNow.lidInR + extraLid));
  int lidOutR = maxI(0, iround(faceNow.lidOutR + extraLid));

  display.clearDisplay();
  bool gl = (faceNow.glint > 0.5f) || (reactNorm > 0.25f);
  if (rs.emotion == EMOTION_COOL) {
    drawCoolSunglasses(cxL, cyL, cxR, cyR, wL, wR, hL, hR, now);
  } else if (rs.emotion == EMOTION_DIZZY) {
    int maxR = maxI(12, minI(wL, hL) / 2);
    drawDizzySpiral(cxL, cyL, maxR, now, false);
    drawDizzySpiral(cxR, cyR, maxR, now, true);
  } else if (rs.emotion == EMOTION_DEAD) {
    drawDeadKoEye(cxL, cyL, wL, hL);
    drawDeadKoEye(cxR, cyR, wR, hR);
  } else {
    drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxL, cyL, wL, hL, r,
                    lidInL, lidOutL, iround(cheekL), true, gl);
    drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxR, cyR, wR, hR, r,
                    lidInR, lidOutR, iround(cheekR), false, gl);
    drawSkinAccents(now, cxL, cxR, cy, w, h, lidInL, lidOutL);
  }

  if (faceNow.blush > 0.2f) {
    int blushYL = minI(48, cyL + maxI(8, h / 2 - iround(cheekL) / 3) + 2);
    int blushYR = minI(48, cyR + maxI(8, h / 2 - iround(cheekR) / 3) + 2);
    drawBlushMarks(cxL - 6, blushYL, faceNow.blush);
    drawBlushMarks(cxR + 6, blushYR, faceNow.blush);
  }

  // ---- Mouth (follows the head socket smoothly) -------------------------
  int mx = 64 + iround((headLagX + offX) * 0.35f);
  int myBase =
      50 + iround(clampf(offY * 0.45f + headLagY * 0.20f, -2.0f, 2.0f));
  int mxMouth = isSingingMood ? (mx + iround(singMouthShift)) : mx;
  float toneSpk =
      (!speechActive && isTonePlaying()) ? getToneMouthAmplitude() : 0.0f;
  bool mouthTalking =
      (rs.emotion == EMOTION_SPEAKING) || speechActive || (toneSpk > 0.02f);
  bool singingWaveActive = false;

  if (rs.emotion == EMOTION_IDLE && idleYawnMouth > 0.08f) {
    int mw = 8 + iround(idleYawnMouth * 6.0f);
    int mh = 3 + iround(idleYawnMouth * 8.0f);
    drawMouthShape(mxMouth, myBase, mw, mh, 0.0f, MOUTH_NORMAL);
  } else if (mouthTalking) {
    float activeAmp = speechActive ? getSpeechAmplitude() : toneSpk;
    float bright = speechActive ? getSpeechBrightness()
                                : (1.0f - getTonePitchNorm() * 0.5f);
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
      // Real DMA-aligned audio-driven viseme lip sync with asymmetric downward
      // jaw-drop!
      float linSpk = clampf((activeAmp - 0.015f) * 4.2f, 0.0f, 1.0f);
      float normSpk =
          powf(linSpk, 0.72f); // Gentle boost so normal speech opens clearly
      float t = (float)(now % 600000UL) / 1000.0f;
      float nuance = 0.90f + 0.10f * sinf(t * 14.5f);

      // Spectral shape: vowels -> taller rounder mouth, sibilants -> wider
      // tighter slit
      float wShape = 0.88f + 0.34f * bright;
      float hShape = 1.15f - 0.38f * bright;
      float tw = (13.0f + 8.0f * normSpk * nuance) * wShape;
      float th = (4.0f + 8.5f * normSpk) * hShape;
      speakW = approach(speakW, clampf(tw, 9.0f, isSingingMood ? 15.0f : 26.0f),
                        36.0f, dt);
      speakH = approach(speakH, clampf(th, 3.0f, 12.0f), 48.0f, dt);
      int mw = iround(speakW);
      int mh = iround(speakH);
      int myTalk =
          minI(53, myBase + iround(faceNow.mouthY) + maxI(0, (mh - 3) / 4));
      singingWaveActive = isSingingMood && (mh >= 4);

      if (mh <= 3) {
        drawMouthShape(mxMouth, myTalk, mw, 2, faceNow.mouthCurve * 0.85f,
                       MOUTH_NORMAL);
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
  } else if (isSingingMood && rs.showMouth) {
    // Rhythmic melodic singing phrasing (cycles between open "O" notes and
    // happy lyrics)
    float t = (float)(now % 600000UL) / 1000.0f;
    float beat = 0.5f + 0.5f * sinf(t * 4.4f);
    float phrase = 0.5f + 0.5f * sinf(t * 1.35f);
    float wave =
        clampf(beat * (0.45f + 0.55f * phrase) + reactNorm * 0.35f, 0.0f, 1.0f);
    int mwSing = 9 + iround(wave * 5.0f);
    int mhSing = 2 + iround(wave * 7.5f);
    float curveSing = (mhSing >= 6) ? 0.25f : 0.65f;
    int mySing = myBase + iround(faceNow.mouthY);
    singingWaveActive = (mhSing >= 5);
    drawMouthShape(mxMouth, mySing, mwSing, mhSing, curveSing, MOUTH_NORMAL);
  } else if (rs.showMouth && faceNow.mouthW > 3) {
    int mwReact = iround(faceNow.mouthW) +
                  ((reactNorm > 0.78f) ? 3 : iround(reactNorm * 2.5f));
    float curveReact = (reactNorm > 0.78f) ? 0.0f : faceNow.mouthCurve;
    drawMouthShape(mxMouth, myBase + iround(faceNow.mouthY), mwReact,
                   iround(faceNow.mouthH + mouthPulse), curveReact,
                   faceNow.mouthStyle);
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

  if (rs.emotion == EMOTION_THINKING) {
    switch (rs.thinkMood) {
    case THINK_CURIOUS_LEFT:
      if (!eyeBlinking) {
        int qy = 6 + iround(swing(now, 240.0f) * 2.0f);
        drawQuestionMarkGlyph(12, qy);
      }
      break;
    case THINK_DEEP_CALCULATE: {
      int active = (int)((now / 260UL) % 3);
      for (int i = 0; i < 3; i++) {
        display.fillCircle(105 + i * 7, 8, (i == active) ? 2 : 1,
                           SSD1306_WHITE);
      }
      break;
    }
    case THINK_RECALL_SKY: {
      int sy = 6 + iround(swing(now, 280.0f) * 2.0f);
      drawOneFlourishGlyph(FL_SPARKLE, 116, sy, (((now / 300UL) & 1) != 0));
      break;
    }
    case THINK_PUZZLED_TILT:
      if (!eyeBlinking) {
        int qy = 6 + iround(swing(now, 240.0f) * 2.0f);
        drawQuestionMarkGlyph(114, qy);
      }
      break;
    case THINK_AHA_BREW: {
      bool smallSpark = ((now / 260UL) & 1) != 0;
      drawOneFlourishGlyph(smallSpark ? FL_STAR : FL_SPARKLE, 115, 7, false);
      break;
    }
    case THINK_QUIZZICAL_RIGHT:
    default: {
      float p = (float)(now % 1200UL) / 1200.0f;
      if (p > 0.15f)
        display.fillCircle(112, 16, 1, SSD1306_WHITE);
      if (p > 0.45f)
        display.fillCircle(116, 11, 2, SSD1306_WHITE);
      if (p > 0.72f) {
        display.fillCircle(122, 5, 3, SSD1306_WHITE);
        display.drawPixel(121, 4, SSD1306_BLACK);
      }
      break;
    }
    }
  }

  if (rs.emotion == EMOTION_EVIL) {
    display.fillTriangle(cxL - 10, cyL - h / 2 - 1, cxL - 16, cyL - h / 2 - 9,
                         cxL - 4, cyL - h / 2 - 1, SSD1306_WHITE);
    display.fillTriangle(cxR + 4, cyR - h / 2 - 1, cxR + 16, cyR - h / 2 - 9,
                         cxR + 10, cyR - h / 2 - 1, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_CRYING) {
    int tearY = (int)((now / 40) % 18);
    int tearY2 = (tearY + 9) % 18;
    // Tears shrink as they fall so they seem to drip away
    display.fillCircle(cxL - w / 4, cyL + h / 2 + 2 + tearY, tearY > 12 ? 1 : 2,
                       SSD1306_WHITE);
    display.fillCircle(cxR + w / 4, cyR + h / 2 + 2 + tearY2,
                       tearY2 > 12 ? 1 : 2, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_HEARTS) {
    int hYL = 5 + iround(swing(now, 650.0f) * 2.0f);
    int hYR = 5 + iround(swing(now + 325UL, 650.0f) * 2.0f);
    display.drawBitmap(4, hYL, heartBmp, 7, 6, SSD1306_WHITE);
    display.drawBitmap(117, hYR, heartBmp, 7, 6, SSD1306_WHITE);
  }

  if (isSingingMood) {
    // Handheld mic alternates Right <-> Left smoothly, subtly bobbing to the
    // beat
    int micBob = iround(swing(now, 250.0f) * 1.2f);
    int micX = singMicRight ? (mxMouth + 15) : (mxMouth - 27);
    micX = maxI(2, minI(SCREEN_WIDTH - 14, micX));
    int baseMicY = minI(SCREEN_HEIGHT - 17,
                        maxI(46, myBase + iround(faceNow.mouthY) - 4 + micBob));
    int micY = baseMicY + singMicSlideY;
    if (micY < SCREEN_HEIGHT - 1) {
      drawSingingMicSprite(micX, micY, !singMicRight);
    }

    if (singingWaveActive && singMicSlideY <= 2) {
      int phasePx = (int)((now / 180UL) & 1);
      int wy = minI(SCREEN_HEIGHT - 4, micY + 4);
      if (singMicRight) {
        int wx = micX - 4 + phasePx;
        display.drawPixel(wx - 1, wy - 2, SSD1306_WHITE);
        display.drawFastVLine(wx, wy - 1, 3, SSD1306_WHITE);
        display.drawPixel(wx - 1, wy + 2, SSD1306_WHITE);
      } else {
        int wx = micX + 15 - phasePx;
        display.drawPixel(wx + 1, wy - 2, SSD1306_WHITE);
        display.drawFastVLine(wx, wy - 1, 3, SSD1306_WHITE);
        display.drawPixel(wx + 1, wy + 2, SSD1306_WHITE);
      }
    }

    int noteYR = 4 + iround(swing(now, 150.0f) * 2.0f);
    display.fillCircle(118, noteYR + 4, 2, SSD1306_WHITE);
    display.drawFastVLine(120, noteYR, 5, SSD1306_WHITE);
    display.drawFastHLine(120, noteYR, 6, SSD1306_WHITE);
    display.drawFastVLine(125, noteYR + 1, 4, SSD1306_WHITE);
    display.fillCircle(124, noteYR + 5, 1, SSD1306_WHITE);

    int noteYL = 4 + iround(swing(now + 380UL, 160.0f) * 2.0f);
    display.fillCircle(4, noteYL + 4, 2, SSD1306_WHITE);
    display.drawFastVLine(6, noteYL, 5, SSD1306_WHITE);
    display.drawFastHLine(6, noteYL, 3, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_NERVOUS) {
    int swY = 10 + iround(swing(now, 200.0f) * 2.0f);
    display.fillCircle(113, swY + 4, 2, SSD1306_WHITE);
    display.drawFastVLine(113, swY, 3, SSD1306_WHITE);
    display.drawPixel(112, swY + 2, SSD1306_WHITE);
    display.drawPixel(114, swY + 2, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_CONFUSED && !eyeBlinking) {
    int qy = 6 + iround(swing(now, 240.0f) * 2.0f);
    drawQuestionMarkGlyph(114, qy);
  }

  if (rs.emotion == EMOTION_ANGRY) {
    int ax = 113;
    int ay = 9;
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

  if (rs.emotion == EMOTION_SURPRISED &&
      (uint32_t)(now - rs.emotionStartedAt) < 550UL) {
    display.drawLine(6, 6, 11, 11, SSD1306_WHITE);
    display.drawLine(14, 3, 16, 9, SSD1306_WHITE);
    display.drawLine(121, 6, 116, 11, SSD1306_WHITE);
    display.drawLine(113, 3, 111, 9, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_PROUD || rs.emotion == EMOTION_SMUG) {
    int phase = (int)((now / 350UL) % 3);
    int sx = (phase == 0) ? 114 : (phase == 1 ? 111 : 116);
    int sy = (phase == 0) ? 7 : (phase == 1 ? 11 : 9);
    drawOneFlourishGlyph(FL_STAR, sx, sy, phase == 1);
  }

  if (rs.emotion == EMOTION_DIZZY) {
    // Orbiting cartoon dizzy stars above the bridge between spirals
    float p = (float)(now % 900UL) / 900.0f;
    for (int k = 0; k < 2; k++) {
      float ph = p + (float)k * 0.5f;
      int sx = 64 + iround(fastSinNorm(ph + 0.25f) * 11.0f);
      int sy = 7 + iround(fastSinNorm(ph) * 2.5f);
      drawOneFlourishGlyph(FL_STAR, sx, sy - 2, (k & 1) != 0);
    }
  }

  if (rs.emotion == EMOTION_PARTY) {
    if (((now / 150) % 2) == 0) {
      display.fillRect(15, 11, 2, 2, SSD1306_WHITE);
      display.fillRect(111, 13, 2, 2, SSD1306_WHITE);
      display.fillRect(19, 19, 2, 2, SSD1306_WHITE);
      display.fillRect(107, 21, 2, 2, SSD1306_WHITE);
    } else {
      display.fillRect(13, 15, 2, 2, SSD1306_WHITE);
      display.fillRect(113, 9, 2, 2, SSD1306_WHITE);
      display.fillRect(17, 23, 2, 2, SSD1306_WHITE);
      display.fillRect(109, 17, 2, 2, SSD1306_WHITE);
    }
  }

  drawFlourishAt(now, rs);

  float holdProg = getTopTouchHoldProgress();
  if (holdProg > 0.01f) {
    int bw = maxI(4, iround(60.0f * clampf(holdProg, 0.0f, 1.0f)));
    display.drawRoundRect(33, 60, 62, 4, 1, SSD1306_WHITE);
    display.fillRect(34, 61, bw, 2, SSD1306_WHITE);
  }

  presentDisplay(false);
}