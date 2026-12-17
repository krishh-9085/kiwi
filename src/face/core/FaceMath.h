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
  if (k <= 0.0f)
    return cur;
  if (k >= 1.0f)
    return tgt;
  return cur + (tgt - cur) * k;
}

// Frame-rate independent exponential smoothing.
static inline float approach(float cur, float tgt, float rate, float dt) {
  if (!isfinite(tgt))
    return isfinite(cur) ? cur : 0.0f;
  if (!isfinite(cur) || !isfinite(rate) || !isfinite(dt))
    return tgt;
  if (rate <= 0.0f || dt <= 0.0f)
    return cur;
  if (fabsf(tgt - cur) < 1e-4f)
    return tgt;
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
}

// Fast lookup for sqrt(1 - t^2) on |t| in [0..1] (avoids ~28 soft sqrtf/frame)
static inline float semiCircleHeight(float absT) {
  static const uint16_t kQ15[33] = {
      32768, 32752, 32704, 32624, 32511, 32365, 32187, 31975, 31730,
      31451, 31138, 30789, 30404, 29982, 29522, 29021, 28479, 27892,
      27260, 26579, 25846, 25056, 24205, 23285, 22290, 21208, 20025,
      18723, 17274, 15639, 13751, 11466, 0};
  if (!isfinite(absT))
    return 0.0f;
  absT = fabsf(absT);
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

// Precomputed 256-entry Q15 fixed-point sin lookup table in Flash (single copy in FaceMath.cpp)
static constexpr int SIN_LUT_SIZE = 256;
extern const int16_t SIN_Q15_LUT[SIN_LUT_SIZE] PROGMEM;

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
  float clamped = (!isfinite(div) || div < 0.25f)
                      ? 0.25f
                      : (div > 1000000.0f ? 1000000.0f : div);
  uint32_t p = (uint32_t)(clamped * TWO_PI_F + 0.5f);
  return p >= 2 ? p : 2;
}
static inline float swing(uint32_t t, float div) {
  uint32_t p = periodOf(div);
  return fastSinNorm((float)(t % p) / (float)p);
}
static inline float cwing(uint32_t t, float div) {
  uint32_t p = periodOf(div);
  return fastSinNorm((float)(t % p) / (float)p + 0.25f);
}

extern const uint8_t heartBmp[] PROGMEM;

