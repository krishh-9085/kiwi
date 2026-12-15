#pragma once

#include <math.h>
#include <stdint.h>

// Pure host-testable logic for night-time yawn gating, exponential gap
// scheduling, and 4-phase animation curves (no Arduino dependencies).

struct NightYawnFrame {
  float mouthOpen; // 0.0 .. 1.0
  float lidSquint; // 0.0 .. 1.0
  float tiltDeg;   // -4.0 .. +4.0 degrees
  bool active;
};

// Gate: requires synced clock and local hour inside [startHour, 24) U [0, endHour)
// when startHour > endHour (e.g., 21:00..05:59).
inline bool isNightYawnHour(bool timeSynced, int hour, int startHour = 21,
                            int endHour = 6) {
  if (!timeSynced || hour < 0 || hour > 23)
    return false;
  if (startHour == endHour)
    return false;
  if (startHour > endHour)
    return (hour >= startHour || hour < endHour);
  return (hour >= startHour && hour < endHour);
}

// 64-entry Q8 lookup table of -ln((i + 0.5) / 64) * 256 (mean ~255)
inline uint32_t nightYawnSampleGapMs(uint32_t minMs, uint32_t meanMs,
                                     uint32_t maxMs, uint8_t randIdx0to63) {
  static const uint16_t kExpQ8Lut[64] = {
      1242, 961, 830, 744, 680, 628, 585, 549, 517, 488, 463, 439, 418,
      398,  380, 363, 347, 332, 318, 304, 291, 279, 268, 256, 246, 236,
      226,  216, 207, 198, 190, 181, 173, 166, 158, 151, 144, 137, 130,
      124,  117, 111, 105, 99,  93,  87,  82,  76,  71,  66,  61,  56,
      51,   46,  41,  36,  32,  27,  23,  19,  14,  10,  6,   2};
  if (minMs >= maxMs)
    return maxMs;
  uint32_t meanExtra = (meanMs > minMs) ? (meanMs - minMs) : 0UL;
  uint16_t q8 = kExpQ8Lut[randIdx0to63 & 63U];
  uint64_t total = (uint64_t)minMs + (((uint64_t)meanExtra * (uint64_t)q8) >> 8);
  if (total > (uint64_t)maxMs)
    return maxMs;
  if (total < (uint64_t)minMs)
    return minMs;
  return (uint32_t)total;
}

inline float nightYawnSmooth01(float t) {
  if (t <= 0.0f)
    return 0.0f;
  if (t >= 1.0f)
    return 1.0f;
  return 0.5f - 0.5f * cosf(t * 3.14159265f);
}

// Evaluates the 4-phase human-like night yawn curve:
//   a. Inhale/lift (0..350 ms): lids narrow slightly, small tilt (<3 deg)
//   b. Peak open (350..1250 ms): mouth max open, almond squint, ~4 deg tilt held
//   c. Close (1250..2200 ms): mouth closes slowly, lids partly relax, tilt returns
//   d. Settle (2200..2600 ms): lids and tilt return cleanly to 0
inline NightYawnFrame evaluateNightYawnPhase(uint32_t elapsedMs,
                                             uint32_t durationMs = 2600UL,
                                             float tiltDir = 1.0f) {
  NightYawnFrame out = {0.0f, 0.0f, 0.0f, false};
  if (durationMs == 0 || elapsedMs >= durationMs)
    return out;

  const float dir = (tiltDir < 0.0f) ? -1.0f : 1.0f;
  const float tMs = ((float)elapsedMs * 2600.0f) / (float)durationMs;
  out.active = true;

  if (tMs < 350.0f) {
    float s = nightYawnSmooth01(tMs / 350.0f);
    out.mouthOpen = 0.25f * s;
    out.lidSquint = 0.45f * s;
    out.tiltDeg = dir * (2.2f * s);
  } else if (tMs < 1250.0f) {
    float u = (tMs - 350.0f) / 900.0f;
    float rampMouth = nightYawnSmooth01(u / 0.28f);
    float rampTilt = nightYawnSmooth01(u / 0.30f);
    out.mouthOpen = 0.25f + 0.75f * rampMouth;
    out.lidSquint = 0.45f + 0.55f * rampMouth;
    out.tiltDeg = dir * (2.2f + 1.8f * rampTilt);
  } else if (tMs < 2200.0f) {
    float s = nightYawnSmooth01((tMs - 1250.0f) / 950.0f);
    out.mouthOpen = 1.0f - s;
    out.lidSquint = 1.0f - 0.72f * s;
    out.tiltDeg = dir * (4.0f - 3.2f * s);
  } else {
    float s = nightYawnSmooth01((tMs - 2200.0f) / 400.0f);
    out.mouthOpen = 0.0f;
    out.lidSquint = 0.28f * (1.0f - s);
    out.tiltDeg = dir * (0.8f * (1.0f - s));
  }

  if (out.mouthOpen < 0.0f)
    out.mouthOpen = 0.0f;
  else if (out.mouthOpen > 1.0f)
    out.mouthOpen = 1.0f;

  if (out.lidSquint < 0.0f)
    out.lidSquint = 0.0f;
  else if (out.lidSquint > 1.0f)
    out.lidSquint = 1.0f;

  if (out.tiltDeg < -4.0f)
    out.tiltDeg = -4.0f;
  else if (out.tiltDeg > 4.0f)
    out.tiltDeg = 4.0f;

  return out;
}
