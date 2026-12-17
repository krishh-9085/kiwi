#pragma once
#include <math.h>
#include <stdint.h>

// Lightweight 1D Perlin-style gradient noise using a 64-entry Flash table.
// Zero heap allocation, float-only, safe for Core 0 40 FPS render loop.
static inline float noise1D(float x) {
  static constexpr int8_t kGrad64[64] = {
      11,  -7,  5,   -12, 9,   -3,  14,  -8,  2,   -11, 13,  -5,  7,   -14,
      4,   -9,  12,  -2,  8,   -13, 6,   -10, 15,  -4,  1,   -6,  10,  -15,
      3,   -1,  14,  -11, -9,  7,   -4,  13,  -8,  10,  -2,  6,   -14, 12,
      -5,  9,   -12, 3,   -7,  15,  -1,  4,   -10, 11,  -6,  8,   -13, 2,
      -15, 5,   -3,  12,  -11, 7,   -8,  1};

  if (!isfinite(x))
    return 0.0f;

  // Wrap x periodically over 64 units BEFORE int cast to prevent overflow/precision loss
  float xw = fmodf(x, 64.0f);
  if (xw < 0.0f)
    xw += 64.0f;
  float xi = floorf(xw);
  float f = xw - xi;
  int i0 = ((int)xi) & 63;
  int i1 = (i0 + 1) & 63;

  float g0 = (float)kGrad64[i0] * (1.0f / 15.0f);
  float g1 = (float)kGrad64[i1] * (1.0f / 15.0f);

  // Quintic fade curve: 6t^5 - 15t^4 + 10t^3
  float u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
  float v0 = g0 * f;
  float v1 = g1 * (f - 1.0f);
  float res = v0 + (v1 - v0) * u;

  // Scale gradient-noise peak (~0.5) toward [-1, 1] without clipping peaks flat
  res *= 1.45f;
  if (res < -1.0f)
    return -1.0f;
  if (res > 1.0f)
    return 1.0f;
  return res;
}
