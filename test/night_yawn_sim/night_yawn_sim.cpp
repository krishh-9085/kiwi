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

  // Synced clock: active 21..23 and 0..5, inactive 6..20
  assert(!isNightYawnHour(true, 20, 21, 6));
  assert(isNightYawnHour(true, 21, 21, 6));
  assert(isNightYawnHour(true, 23, 21, 6));
  assert(isNightYawnHour(true, 0, 21, 6));
  assert(isNightYawnHour(true, 5, 21, 6));
  assert(!isNightYawnHour(true, 6, 21, 6));
  assert(!isNightYawnHour(true, 7, 21, 6));

  // Invalid hours
  assert(!isNightYawnHour(true, -1, 21, 6));
  assert(!isNightYawnHour(true, 24, 21, 6));
  std::printf("[PASS] testNightHourGate\n");
}

static void testSchedulerMinMeanMaxClamp() {
  const uint32_t minMs = 2UL * 60UL * 1000UL;
  const uint32_t meanMs = 4UL * 60UL * 1000UL;
  const uint32_t maxMs = 8UL * 60UL * 1000UL;

  uint64_t sum = 0;
  for (uint8_t idx = 0; idx < 64; idx++) {
    uint32_t gap = nightYawnSampleGapMs(minMs, meanMs, maxMs, idx);
    assert(gap >= minMs);
    assert(gap <= maxMs);
    sum += gap;
  }

  double avg = (double)sum / 64.0;
  // Mean of Q8 LUT is ~255/256 (~0.996), so avg should be very close to 25 min
  assert(std::fabs(avg - (double)meanMs) < 90000.0);

  // Max clamp check on highest LUT entry (idx=0 -> 1242/256 = 4.85x extra)
  uint32_t high = nightYawnSampleGapMs(minMs, meanMs, maxMs, 0);
  assert(high == maxMs);

  // Degenerate min >= max returns max
  assert(nightYawnSampleGapMs(maxMs, meanMs, minMs, 10) == minMs);
  std::printf("[PASS] testSchedulerMinMeanMaxClamp\n");
}

static void testPhaseTimingCurve() {
  const uint32_t dur = 2600UL;

  // At t=0: active, starts from 0
  NightYawnFrame f0 = evaluateNightYawnPhase(0, dur, 1.0f);
  assert(f0.active);
  assert(std::fabs(f0.mouthOpen) < 1e-4f);
  assert(std::fabs(f0.lidSquint) < 1e-4f);
  assert(std::fabs(f0.tiltDeg) < 1e-4f);

  // Inhale (0..350 ms): small tilt (< 3 deg) and partial lid narrow
  NightYawnFrame fInhale = evaluateNightYawnPhase(200, dur, 1.0f);
  assert(fInhale.active);
  assert(fInhale.tiltDeg > 0.0f && fInhale.tiltDeg < 3.0f);
  assert(fInhale.lidSquint > 0.0f && fInhale.lidSquint < 0.5f);

  // Peak open (350..1250 ms): mouth reaches 1.0, lidSquint reaches 1.0, tilt ~4 deg
  NightYawnFrame fPeak = evaluateNightYawnPhase(900, dur, -1.0f);
  assert(fPeak.active);
  assert(std::fabs(fPeak.mouthOpen - 1.0f) < 1e-4f);
  assert(std::fabs(fPeak.lidSquint - 1.0f) < 1e-4f);
  assert(std::fabs(fPeak.tiltDeg + 4.0f) < 1e-4f);

  // Close (1250..2200 ms): intermediate values in bounds
  NightYawnFrame fClose = evaluateNightYawnPhase(1725, dur, 1.0f);
  assert(fClose.active);
  assert(fClose.mouthOpen > 0.1f && fClose.mouthOpen < 0.9f);
  assert(fClose.lidSquint > 0.25f && fClose.lidSquint < 0.95f);
  assert(fClose.tiltDeg > 0.5f && fClose.tiltDeg < 3.8f);

  // Settle (2200..2600 ms): mouth closed, squint and tilt returning to 0
  NightYawnFrame fSettle = evaluateNightYawnPhase(2400, dur, 1.0f);
  assert(fSettle.active);
  assert(std::fabs(fSettle.mouthOpen) < 1e-4f);
  assert(fSettle.lidSquint >= 0.0f && fSettle.lidSquint <= 0.28f);
  assert(fSettle.tiltDeg >= 0.0f && fSettle.tiltDeg <= 0.8f);

  // Sweep every 25 ms for strict bounds
  for (uint32_t ms = 0; ms < dur; ms += 25) {
    NightYawnFrame f = evaluateNightYawnPhase(ms, dur, 1.0f);
    assert(f.active);
    assert(f.mouthOpen >= 0.0f && f.mouthOpen <= 1.0f);
    assert(f.lidSquint >= 0.0f && f.lidSquint <= 1.0f);
    assert(f.tiltDeg >= -4.0f && f.tiltDeg <= 4.0f);
  }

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
  testSchedulerMinMeanMaxClamp();
  testPhaseTimingCurve();
  std::printf("ALL NIGHT_YAWN_SIM TESTS PASSED!\n");
  return 0;
}
