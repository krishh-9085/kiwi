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
  float cheekSquint = 0.0f; // 0.0 .. 1.0 (lower-cheek rise during wide yawn)
  float headLiftY = 0.0f;   // -2.0 .. +1.5 px (inhale lift -> exhale drop)
  float tearAmt = 0.0f;     // 0.0 .. 1.0 (subtle corner tear after deep yawn)
};

// Gate: requires synced clock, allowNow=true (not speaking/focus), valid
// hours [0..23], and local hour inside [startHour, 24) U [0, endHour) when
// startHour > endHour (e.g., 21:00..05:59).
// Note: startHour == endHour always returns false (no 24h yawn mode).
inline bool isNightYawnHour(bool timeSynced, int hour, int startHour = 21,
                            int endHour = 6, bool allowNow = true) {
  if (!timeSynced || !allowNow)
    return false;
  if (hour < 0 || hour > 23 || startHour < 0 || startHour > 23 ||
      endHour < 0 || endHour > 23)
    return false;
  if (startHour == endHour)
    return false;
  if (startHour > endHour)
    return (hour >= startHour || hour < endHour);
  return (hour >= startHour && hour < endHour);
}

// Smooth probability ramp across the night window (0.0 outside window;
// ramps up in the evening, peaks around midnight-3am, tapers before morning).
inline float nightYawnProbability01(int hour, int minute = 0,
                                      int startHour = 21, int endHour = 6) {
  if (!isNightYawnHour(true, hour, startHour, endHour, true))
    return 0.0f;
  int minClamped = (minute < 0) ? 0 : ((minute > 59) ? 59 : minute);
  int totalSpanH = (startHour > endHour) ? (24 - startHour + endHour)
                                         : (endHour - startHour);
  int elapsedH = (hour >= startHour) ? (hour - startHour)
                                     : (24 - startHour + hour);
  float frac = ((float)elapsedH + (float)minClamped / 60.0f) /
               (float)(totalSpanH > 0 ? totalSpanH : 1);
  if (frac < 0.0f)
    frac = 0.0f;
  if (frac > 1.0f)
    frac = 1.0f;
  float bell = sinf(frac * 3.14159265f);
  return 0.22f + 0.78f * bell;
}

// 64-entry Q8 lookup table of -ln((i + 0.5) / 64) * 256 (mean ~255).
// Note: scaleMs controls the exponential scale; clamping to maxMs shifts the
// realized mean slightly below scaleMs.
inline uint32_t nightYawnSampleGapMs(uint32_t minMs, uint32_t scaleMs,
                                     uint32_t maxMs, uint8_t randIdx0to63) {
  static const uint16_t kExpQ8Lut[64] = {
      1242, 961, 830, 744, 680, 628, 585, 549, 517, 488, 463, 439, 418,
      398,  380, 363, 347, 332, 318, 304, 291, 279, 268, 256, 246, 236,
      226,  216, 207, 198, 190, 181, 173, 166, 158, 151, 144, 137, 130,
      124,  117, 111, 105, 99,  93,  87,  82,  76,  71,  66,  61,  56,
      51,   46,  41,  36,  32,  27,  23,  19,  14,  10,  6,   2};
  if (minMs >= maxMs)
    return maxMs;
  uint32_t scaleExtra = (scaleMs > minMs) ? (scaleMs - minMs) : 0UL;
  uint16_t q8 = kExpQ8Lut[randIdx0to63 & 63U];
  uint64_t total =
      (uint64_t)minMs + (((uint64_t)scaleExtra * (uint64_t)q8) >> 8);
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
//   a. Inhale/lift (0..400 ms): lids narrow slightly, small tilt (<2.5 deg)
//   b. Peak open (400..1350 ms): mouth opens wide with unclipped jaw quiver,
//      almond squint, subtle breathing oscillation, ~4 deg tilt held
//   c. Close (1350..2200 ms): mouth closes slowly, lids partly relax, tilt returns
//   d. Settle (2200..2600 ms): lids and tilt return cleanly to 0
inline NightYawnFrame evaluateNightYawnPhase(uint32_t elapsedMs,
                                             uint32_t durationMs = 2600UL,
                                             float tiltDir = 1.0f,
                                             float tiltAmt = 1.0f,
                                             float intensity = 1.0f) {
  NightYawnFrame out = {0.0f, 0.0f, 0.0f, false};
  if (durationMs == 0 || elapsedMs >= durationMs)
    return out;

  if (tiltAmt < 0.0f)
    tiltAmt = 0.0f;
  else if (tiltAmt > 1.0f)
    tiltAmt = 1.0f;

  if (intensity < 0.4f)
    intensity = 0.4f;
  else if (intensity > 1.0f)
    intensity = 1.0f;

  const float rawDir = (tiltDir == 0.0f) ? 0.0f : ((tiltDir < 0.0f) ? -1.0f : 1.0f);
  const float dir = rawDir * tiltAmt * intensity;
  const float tMs = ((float)elapsedMs * 2600.0f) / (float)durationMs;
  out.active = true;

  if (tMs < 400.0f) {
    // a. Deep inhale lift: eyes lift slightly, mouth starts opening
    float s = nightYawnSmooth01(tMs / 400.0f);
    out.mouthOpen = 0.24f * s;
    out.lidSquint = 0.28f * s;
    out.cheekSquint = 0.12f * s;
    out.headLiftY = -1.8f * s;
    out.tiltDeg = dir * (2.4f * s);
  } else if (tMs < 1350.0f) {
    // b. Deep peak open: tall O-mouth with unclipped jaw quiver, subtle breath
    float u = (tMs - 400.0f) / 950.0f;
    float rampMouth = nightYawnSmooth01(u / 0.30f);
    float rampTilt = nightYawnSmooth01(u / 0.35f);
    float quiver = (u > 0.35f)
                       ? (0.03f * sinf(((u - 0.35f) / 0.65f) * 12.5663706f))
                       : 0.0f;
    float breath = (u > 0.30f)
                       ? sinf(((u - 0.30f) / 0.70f) * 6.2831853f)
                       : 0.0f;
    out.mouthOpen = 0.24f + 0.72f * rampMouth + quiver;
    out.lidSquint = 0.28f + 0.72f * rampMouth;
    out.cheekSquint = 0.12f + 0.84f * rampMouth + 0.04f * breath;
    out.headLiftY = -1.8f + 2.6f * rampTilt + 0.15f * breath;
    out.tiltDeg = dir * (2.4f + 1.6f * rampTilt);
  } else if (tMs < 2200.0f) {
    // c. Slow relaxed exhale & jaw close
    float s = nightYawnSmooth01((tMs - 1350.0f) / 850.0f);
    out.mouthOpen = 0.96f * (1.0f - s);
    out.lidSquint = 1.0f - 0.70f * s;
    out.cheekSquint = 0.96f * (1.0f - s);
    out.headLiftY = 0.8f + 0.5f * sinf(s * 1.5707963f);
    out.tiltDeg = dir * (4.0f - 3.2f * s);
    if (intensity >= 0.75f) {
      float tearScale = (intensity - 0.75f) / 0.25f;
      out.tearAmt = tearScale * nightYawnSmooth01(s / 0.45f);
    }
  } else {
    // d. Sleepy settle back to neutral
    float s = nightYawnSmooth01((tMs - 2200.0f) / 400.0f);
    out.mouthOpen = 0.0f;
    out.lidSquint = 0.30f * (1.0f - s);
    out.cheekSquint = 0.0f;
    out.headLiftY = 1.3f * (1.0f - s);
    out.tiltDeg = dir * (0.8f * (1.0f - s));
    if (intensity >= 0.75f) {
      float tearScale = (intensity - 0.75f) / 0.25f;
      out.tearAmt = tearScale * (1.0f - s);
    }
  }

  out.mouthOpen *= intensity;
  out.lidSquint *= intensity;
  out.cheekSquint *= intensity;
  out.headLiftY *= intensity;

  if (out.mouthOpen < 0.0f)
    out.mouthOpen = 0.0f;
  else if (out.mouthOpen > 1.0f)
    out.mouthOpen = 1.0f;

  if (out.lidSquint < 0.0f)
    out.lidSquint = 0.0f;
  else if (out.lidSquint > 1.0f)
    out.lidSquint = 1.0f;

  if (out.cheekSquint < 0.0f)
    out.cheekSquint = 0.0f;
  else if (out.cheekSquint > 1.0f)
    out.cheekSquint = 1.0f;

  if (out.tearAmt < 0.0f)
    out.tearAmt = 0.0f;
  else if (out.tearAmt > 1.0f)
    out.tearAmt = 1.0f;

  if (out.tiltDeg < -4.0f)
    out.tiltDeg = -4.0f;
  else if (out.tiltDeg > 4.0f)
    out.tiltDeg = 4.0f;

  return out;
}
