#include "face/idle/NightYawnLogic.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>

static void testNightHourGate() {
  // Unsynced clock must never allow night yawn
  assert(!isNightYawnHour(false, 21, 21, 6));
  assert(!isNightYawnHour(false, 0, 21, 6));
  assert(!isNightYawnHour(false, 23, 21, 6));

  // allowNow=false must suppress yawn (e.g. speech / focus mode)
  assert(!isNightYawnHour(true, 23, 21, 6, false));

  // Synced clock: active 21..23 and 0..5, inactive 6..20
  assert(!isNightYawnHour(true, 20, 21, 6));
  assert(isNightYawnHour(true, 21, 21, 6));
  assert(isNightYawnHour(true, 23, 21, 6));
  assert(isNightYawnHour(true, 0, 21, 6));
  assert(isNightYawnHour(true, 5, 21, 6));
  assert(!isNightYawnHour(true, 6, 21, 6));
  assert(!isNightYawnHour(true, 7, 21, 6));

  // startHour == endHour always returns false
  assert(!isNightYawnHour(true, 22, 22, 22));

  // Invalid hours / bounds
  assert(!isNightYawnHour(true, -1, 21, 6));
  assert(!isNightYawnHour(true, 24, 21, 6));
  assert(!isNightYawnHour(true, 22, -1, 6));
  assert(!isNightYawnHour(true, 22, 25, 6));
  assert(!isNightYawnHour(true, 22, 21, 24));

  // Probability ramp: 0 outside window, peaks around midnight-2am
  assert(nightYawnProbability01(14, 0, 21, 6) == 0.0f);
  float pStart = nightYawnProbability01(21, 0, 21, 6);
  float pPeak = nightYawnProbability01(1, 30, 21, 6);
  float pEnd = nightYawnProbability01(5, 45, 21, 6);
  assert(pStart > 0.1f && pStart < pPeak);
  assert(pPeak <= 1.0f && pPeak > pEnd);
  assert(pEnd > 0.1f);
  std::printf("[PASS] testNightHourGate\n");
}

static void testSchedulerMinScaleMaxClamp() {
  const uint32_t minMs = 2UL * 60UL * 1000UL;
  const uint32_t scaleMs = 4UL * 60UL * 1000UL;
  const uint32_t maxMs = 8UL * 60UL * 1000UL;

  uint32_t prevGap = maxMs + 1;
  for (uint8_t idx = 0; idx < 64; idx++) {
    uint32_t gap = nightYawnSampleGapMs(minMs, scaleMs, maxMs, idx);
    assert(gap >= minMs);
    assert(gap <= maxMs);
    assert(gap <= prevGap); // Monotonic non-increasing
    prevGap = gap;
  }

  // Max clamp check on highest LUT entry (idx=0 -> 1242/256 = 4.85x extra)
  uint32_t high = nightYawnSampleGapMs(minMs, scaleMs, maxMs, 0);
  assert(high == maxMs);

  // Degenerate min >= max returns max
  assert(nightYawnSampleGapMs(maxMs, scaleMs, minMs, 10) == minMs);
  std::printf("[PASS] testSchedulerMinScaleMaxClamp\n");
}

static void testPhaseTimingCurve() {
  const uint32_t dur = 2600UL;

  // At t=0: active, starts from 0
  NightYawnFrame f0 = evaluateNightYawnPhase(0, dur, 1.0f);
  assert(f0.active);
  assert(std::fabs(f0.mouthOpen) < 1e-4f);
  assert(std::fabs(f0.lidSquint) < 1e-4f);
  assert(std::fabs(f0.tiltDeg) < 1e-4f);

  // Property checks across every 1ms: strict bounds + C0 continuity
  float minPeakMouth = 1.0f;
  float maxPeakMouth = 0.0f;
  NightYawnFrame prev = f0;
  for (uint32_t ms = 1; ms < dur; ms++) {
    NightYawnFrame f = evaluateNightYawnPhase(ms, dur, 1.0f);
    assert(f.active);
    assert(f.mouthOpen >= 0.0f && f.mouthOpen <= 1.0f);
    assert(f.lidSquint >= 0.0f && f.lidSquint <= 1.0f);
    assert(f.cheekSquint >= 0.0f && f.cheekSquint <= 1.0f);
    assert(f.tearAmt >= 0.0f && f.tearAmt <= 1.0f);
    assert(f.tiltDeg >= -4.0f && f.tiltDeg <= 4.0f);

    // Continuity at every 1ms step (including phase boundaries 400, 1350, 2200)
    assert(std::fabs(f.mouthOpen - prev.mouthOpen) < 0.02f);
    assert(std::fabs(f.lidSquint - prev.lidSquint) < 0.02f);
    assert(std::fabs(f.cheekSquint - prev.cheekSquint) < 0.02f);
    assert(std::fabs(f.tearAmt - prev.tearAmt) < 0.02f);
    assert(std::fabs(f.tiltDeg - prev.tiltDeg) < 0.05f);
    assert(std::fabs(f.headLiftY - prev.headLiftY) < 0.05f);

    if (ms >= 750 && ms <= 1300) {
      if (f.mouthOpen < minPeakMouth)
        minPeakMouth = f.mouthOpen;
      if (f.mouthOpen > maxPeakMouth)
        maxPeakMouth = f.mouthOpen;
    }
    prev = f;
  }

  // Peak jaw quiver must oscillate unclipped (both < 0.96 and > 0.96)
  assert(minPeakMouth < 0.95f && maxPeakMouth > 0.97f && maxPeakMouth <= 1.0f);

  // tiltDir == 0 and tiltAmt == 0 must produce zero tilt
  for (uint32_t ms = 0; ms < dur; ms += 50) {
    NightYawnFrame fZeroDir = evaluateNightYawnPhase(ms, dur, 0.0f, 1.0f, 1.0f);
    NightYawnFrame fZeroAmt = evaluateNightYawnPhase(ms, dur, -1.0f, 0.0f, 1.0f);
    assert(fZeroDir.tiltDeg == 0.0f);
    assert(fZeroAmt.tiltDeg == 0.0f);
  }

  // Intensity scaling (0.5): gentler mouth, zero tear
  NightYawnFrame fHalf = evaluateNightYawnPhase(900, dur, 1.0f, 1.0f, 0.5f);
  assert(fHalf.mouthOpen > 0.3f && fHalf.mouthOpen < 0.55f);
  assert(fHalf.tearAmt == 0.0f);

  // At and after end: inactive and all zeros
  NightYawnFrame fEnd = evaluateNightYawnPhase(dur, dur, 1.0f);
  assert(!fEnd.active);
  assert(fEnd.mouthOpen == 0.0f);
  assert(fEnd.lidSquint == 0.0f);
  assert(fEnd.tiltDeg == 0.0f);

  NightYawnFrame fAfter = evaluateNightYawnPhase(dur + 500, dur, 1.0f);
  assert(!fAfter.active);
  assert(fAfter.mouthOpen == 0.0f);
  assert(fAfter.lidSquint == 0.0f);
  assert(fAfter.tiltDeg == 0.0f);

  std::printf("[PASS] testPhaseTimingCurve\n");
}

int main() {
  testNightHourGate();
  testSchedulerMinScaleMaxClamp();
  testPhaseTimingCurve();
  std::printf("ALL NIGHT_YAWN_SIM TESTS PASSED!\n");
  return 0;
}
