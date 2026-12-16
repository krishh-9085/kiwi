#pragma once
#include <Arduino.h>
#include <math.h>
#include <stdint.h>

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

static const uint8_t PROGMEM heartBmp[] = {0x6C, 0xFE, 0xFE, 0x7C, 0x38, 0x10};

