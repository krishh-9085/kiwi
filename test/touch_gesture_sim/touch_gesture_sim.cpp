/**
 * touch_gesture_sim.cpp — Host-side unit tests for TouchGestureLogic.
 */

#include "hardware/touch/TouchGestureLogic.h"
#include <cstdio>
#include <cstdlib>

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

static TouchGestureInput makeInput(bool raw, uint32_t nowMs) {
  TouchGestureInput in;
  in.raw = raw;
  in.nowMs = nowMs;
  in.debounceMs = 65;
  in.doubleTapWindowMs = 430;
  in.holdTopMs = 1000;
  in.hungerHoldMs = 950;
  in.sleepHoldMs = 5000;
  in.powerOffHoldMs = 8000;
  in.sleepWakeHoldMs = 2000;
  in.tapCountResetMs = 400;
  return in;
}

static TouchGestureEvent stepTap(TouchGestureState &st, uint32_t pressAt,
                                 uint32_t releaseAt) {
  TouchGestureOutput out;
  touchGestureStep(st, makeInput(true, pressAt), out);
  touchGestureStep(st, makeInput(true, pressAt + 70), out);
  CHECK(out.event == GESTURE_PRESS);

  touchGestureStep(st, makeInput(false, releaseAt), out);
  touchGestureStep(st, makeInput(false, releaseAt + 70), out);
  return out.event;
}

static void testDebounceGlitchRejection() {
  TouchGestureState st;
  TouchGestureOutput out;
  // 40 ms HIGH glitch (< 65 ms debounce) -> must NOT press
  touchGestureStep(st, makeInput(true, 1000), out);
  CHECK(out.event == GESTURE_NONE);
  touchGestureStep(st, makeInput(true, 1040), out);
  CHECK(out.event == GESTURE_NONE);
  touchGestureStep(st, makeInput(false, 1045), out);
  CHECK(out.event == GESTURE_NONE);
  CHECK(!st.state);
  std::printf("[PASS] testDebounceGlitchRejection\n");
}

static void testSingleTapAndReleaseAfterWindow() {
  TouchGestureState st;
  TouchGestureOutput out;
  TouchGestureEvent relEv = stepTap(st, 1000, 1150);
  CHECK(relEv == GESTURE_RELEASE);

  // Before window expires (1150 + 70 + 300 < 430) -> no tap yet
  touchGestureStep(st, makeInput(false, 1150 + 300), out);
  CHECK(out.event == GESTURE_NONE);

  // After doubleTapWindowMs (1220 + 435) -> SINGLE_TAP fires
  touchGestureStep(st, makeInput(false, 1220 + 435), out);
  CHECK(out.event == GESTURE_SINGLE_TAP);
  CHECK(out.tapCount == 1);
  std::printf("[PASS] testSingleTapAndReleaseAfterWindow\n");
}

static void testDoubleTap() {
  TouchGestureState st;
  TouchGestureOutput out;
  CHECK(stepTap(st, 1000, 1120) == GESTURE_RELEASE);
  CHECK(stepTap(st, 1300, 1420) == GESTURE_RELEASE);

  touchGestureStep(st, makeInput(false, 1490 + 435), out);
  CHECK(out.event == GESTURE_DOUBLE_TAP);
  CHECK(out.tapCount == 2);
  std::printf("[PASS] testDoubleTap\n");
}

static void testTripleTap() {
  TouchGestureState st;
  TouchGestureOutput out;
  CHECK(stepTap(st, 1000, 1100) == GESTURE_RELEASE);
  CHECK(stepTap(st, 1260, 1360) == GESTURE_RELEASE);
  CHECK(stepTap(st, 1520, 1620) == GESTURE_RELEASE);

  touchGestureStep(st, makeInput(false, 1690 + 435), out);
  CHECK(out.event == GESTURE_TRIPLE_TAP);
  CHECK(out.tapCount == 3);
  std::printf("[PASS] testTripleTap\n");
}

static void testQuadTapRapid() {
  TouchGestureState st;
  CHECK(stepTap(st, 1000, 1100) == GESTURE_RELEASE);
  CHECK(stepTap(st, 1240, 1340) == GESTURE_RELEASE);
  CHECK(stepTap(st, 1480, 1580) == GESTURE_RELEASE);
  // 4th tap fires GESTURE_QUAD_TAP immediately on release
  CHECK(stepTap(st, 1720, 1820) == GESTURE_QUAD_TAP);
  std::printf("[PASS] testQuadTapRapid\n");
}

static void testHoldToListen() {
  TouchGestureState st;
  TouchGestureOutput out;
  touchGestureStep(st, makeInput(true, 1000), out);
  touchGestureStep(st, makeInput(true, 1070), out);
  CHECK(out.event == GESTURE_PRESS);

  // At 1070 + 1000 = 2070 -> GESTURE_HOLD_CUE
  touchGestureStep(st, makeInput(true, 2070), out);
  CHECK(out.event == GESTURE_HOLD_CUE);

  // Release at 2200 -> GESTURE_HOLD_LISTEN
  touchGestureStep(st, makeInput(false, 2200), out);
  touchGestureStep(st, makeInput(false, 2270), out);
  CHECK(out.event == GESTURE_HOLD_LISTEN);
  std::printf("[PASS] testHoldToListen\n");
}

static void testHoldToSleepArmAfterSingleTap() {
  TouchGestureState st;
  TouchGestureOutput out;
  // First tap
  CHECK(stepTap(st, 1000, 1120) == GESTURE_RELEASE);

  // Second press within doubleTapWindowMs + 120 -> arms sleep hold
  touchGestureStep(st, makeInput(true, 1300), out);
  touchGestureStep(st, makeInput(true, 1370), out);
  CHECK(out.event == GESTURE_PRESS);
  CHECK(out.sleepHoldArmed);

  // At 5000 ms -> GESTURE_HOLD_SLEEP_READY (NOT toggle while holding)
  touchGestureStep(st, makeInput(true, 1300 + 5000), out);
  CHECK(out.event == GESTURE_HOLD_SLEEP_READY);

  // Hold to 6000 ms -> still no duplicate event
  touchGestureStep(st, makeInput(true, 1300 + 6000), out);
  CHECK(out.event == GESTURE_NONE);

  // Release at 6000 ms ([5000, 8000)) -> power-off-only flow cancels cleanly
  touchGestureStep(st, makeInput(false, 1300 + 6000), out);
  touchGestureStep(st, makeInput(false, 1300 + 6070), out);
  CHECK(out.event == GESTURE_RELEASE && out.sleepHoldCancelled);
  std::printf("[PASS] testHoldToSleepArmAfterSingleTap\n");
}

static void testHoldToPowerOffAndRelease() {
  TouchGestureState st;
  TouchGestureOutput out;
  // Case b: tap + hold to 8000 -> READY at 5000, POWER_OFF once at 8000, plain RELEASE at 8500
  CHECK(stepTap(st, 1000, 1120) == GESTURE_RELEASE);
  touchGestureStep(st, makeInput(true, 1300), out);
  touchGestureStep(st, makeInput(true, 1370), out);
  CHECK(out.event == GESTURE_PRESS && out.sleepHoldArmed);

  touchGestureStep(st, makeInput(true, 1300 + 5000), out);
  CHECK(out.event == GESTURE_HOLD_SLEEP_READY);

  touchGestureStep(st, makeInput(true, 1300 + 8000), out);
  CHECK(out.event == GESTURE_HOLD_POWER_OFF);

  touchGestureStep(st, makeInput(true, 1300 + 8200), out);
  CHECK(out.event == GESTURE_NONE);

  touchGestureStep(st, makeInput(false, 1300 + 8500), out);
  touchGestureStep(st, makeInput(false, 1300 + 8570), out);
  CHECK(out.event == GESTURE_RELEASE && !out.sleepHoldCancelled);
  std::printf("[PASS] testHoldToPowerOffAndRelease\n");
}

static void testPlainHold8sAndBusyBlocked() {
  TouchGestureState st;
  TouchGestureOutput out;
  // Case d: plain 8000 ms hold (no prior tap) -> HOLD_CUE at 1000, HOLD_LISTEN on release, never POWER_OFF
  touchGestureStep(st, makeInput(true, 1000), out);
  touchGestureStep(st, makeInput(true, 1070), out);
  CHECK(out.event == GESTURE_PRESS && !out.sleepHoldArmed);

  touchGestureStep(st, makeInput(true, 2000), out);
  CHECK(out.event == GESTURE_HOLD_CUE);

  touchGestureStep(st, makeInput(true, 6000), out);
  CHECK(out.event == GESTURE_NONE);

  touchGestureStep(st, makeInput(true, 9000), out);
  CHECK(out.event == GESTURE_NONE);

  touchGestureStep(st, makeInput(false, 9500), out);
  touchGestureStep(st, makeInput(false, 9570), out);
  CHECK(out.event == GESTURE_HOLD_LISTEN);
  std::printf("[PASS] testPlainHold8sListenOnly\n");

  // Case g: busy tap + hold to 8000 -> no READY, no POWER_OFF
  TouchGestureState stBusy;
  CHECK(stepTap(stBusy, 1000, 1120) == GESTURE_RELEASE);
  TouchGestureInput bi = makeInput(true, 1300);
  bi.isBusyOrOutputting = true;
  touchGestureStep(stBusy, bi, out);
  bi.nowMs = 1370;
  touchGestureStep(stBusy, bi, out);
  CHECK(out.event == GESTURE_PRESS && out.sleepHoldArmed);

  bi.nowMs = 1300 + 5000;
  touchGestureStep(stBusy, bi, out);
  CHECK(out.event == GESTURE_NONE);

  bi.nowMs = 1300 + 8000;
  touchGestureStep(stBusy, bi, out);
  CHECK(out.event == GESTURE_NONE);

  bi.raw = false;
  bi.nowMs = 1300 + 8500;
  touchGestureStep(stBusy, bi, out);
  bi.nowMs = 1300 + 8570;
  touchGestureStep(stBusy, bi, out);
  CHECK(out.event == GESTURE_RELEASE && !out.sleepHoldCancelled);
  std::printf("[PASS] testBusyTapHoldNoReadyNoPowerOff\n");
}

struct SeqStep {
  uint32_t nowMs;
  bool raw;
  bool isAsleep;
  bool isHungryOrAngry;
  bool isBusy;
  TouchGestureEvent expected;
};

static void runSequence(const char *name, const SeqStep *steps, size_t n) {
  TouchGestureState st;
  TouchGestureOutput out;
  for (size_t i = 0; i < n; i++) {
    TouchGestureInput in = makeInput(steps[i].raw, steps[i].nowMs);
    in.isAsleep = steps[i].isAsleep;
    in.isHungryOrAngry = steps[i].isHungryOrAngry;
    in.isBusyOrOutputting = steps[i].isBusy;
    touchGestureStep(st, in, out);
    if (out.event != steps[i].expected) {
      std::fprintf(stderr, "SEQ '%s' step %zu failed: got %d expected %d\n",
                   name, i, (int)out.event, (int)steps[i].expected);
      std::exit(1);
    }
  }
  std::printf("[PASS] seq:%s\n", name);
}

static void testTableDrivenEdgeCases() {
  // 1. Feed + sleep mutual exclusion in a single hold
  const SeqStep feedNotSleep[] = {
      {1000, true, false, true, false, GESTURE_NONE},
      {1070, true, false, true, false, GESTURE_PRESS},
      {1120, false, false, true, false, GESTURE_NONE},
      {1190, false, false, true, false, GESTURE_RELEASE},
      {1300, true, false, true, false, GESTURE_NONE},
      {1370, true, false, true, false, GESTURE_PRESS}, // sleepHoldArmed=true
      {2300, true, false, true, false, GESTURE_HOLD_FEED},
      {6400, true, false, true, false, GESTURE_NONE}, // READY must NOT fire
      {9400, true, false, true, false, GESTURE_NONE}, // POWER_OFF must NOT fire
  };
  runSequence("feed_blocks_sleep_same_hold", feedNotSleep,
              sizeof(feedNotSleep) / sizeof(feedNotSleep[0]));

  // 2. Asleep wake hold works even when isBusyOrOutputting is true
  const SeqStep asleepBusyWake[] = {
      {1000, true, true, false, true, GESTURE_NONE},
      {1070, true, true, false, true, GESTURE_PRESS},
      {3050, true, true, false, true, GESTURE_HOLD_SLEEP_TOGGLE},
  };
  runSequence("asleep_busy_wake_hold", asleepBusyWake,
              sizeof(asleepBusyWake) / sizeof(asleepBusyWake[0]));

  // 3. Millis uint32_t wrap-around: 0xFFFFFFF0 -> 0x00000100
  const SeqStep wrapTap[] = {
      {0xFFFFFFF0U, true, false, false, false, GESTURE_NONE},
      {0x00000036U, true, false, false, false, GESTURE_PRESS},
      {0x00000090U, false, false, false, false, GESTURE_NONE},
      {0x000000D6U, false, false, false, false, GESTURE_RELEASE},
      {0x000002B0U, false, false, false, false, GESTURE_SINGLE_TAP},
  };
  runSequence("millis_wrap_tap", wrapTap, sizeof(wrapTap) / sizeof(wrapTap[0]));

  // 4. Early sleep-hold release sets sleepHoldCancelled
  TouchGestureState st;
  TouchGestureOutput out;
  CHECK(stepTap(st, 1000, 1120) == GESTURE_RELEASE);
  touchGestureStep(st, makeInput(true, 1300), out);
  touchGestureStep(st, makeInput(true, 1370), out);
  CHECK(out.event == GESTURE_PRESS && out.sleepHoldArmed);
  touchGestureStep(st, makeInput(false, 3000), out);
  touchGestureStep(st, makeInput(false, 3070), out);
  CHECK(out.event == GESTURE_RELEASE && out.sleepHoldCancelled);
  std::printf("[PASS] early_sleep_hold_cancelled_flag\n");

  // 5. Hold repeat
  TouchGestureState stRep;
  TouchGestureInput repIn = makeInput(true, 1000);
  repIn.holdRepeatMs = 250;
  touchGestureStep(stRep, repIn, out);
  repIn.nowMs = 1070;
  touchGestureStep(stRep, repIn, out);
  CHECK(out.event == GESTURE_PRESS);
  repIn.nowMs = 2000;
  touchGestureStep(stRep, repIn, out);
  CHECK(out.event == GESTURE_HOLD_CUE);
  repIn.nowMs = 2260;
  touchGestureStep(stRep, repIn, out);
  CHECK(out.event == GESTURE_HOLD_REPEAT);
  std::printf("[PASS] hold_repeat\n");
}

static void testBusyShortPressGate() {
  // (a) Busy press 185 ms -> ignored, no dismiss, tap count unchanged
  {
    TouchGestureState st;
    TouchGestureOutput out;
    TouchGestureInput in = makeInput(true, 1000, false, false, true);
    touchGestureStep(st, in, out);
    in.nowMs = 1070;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_PRESS);
    in.raw = false;
    in.nowMs = 1185;
    touchGestureStep(st, in, out);
    in.nowMs = 1255;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE && out.ignoredBusyShortPress);
    CHECK(st.tapCount == 0);
  }
  // (b) Busy press 202 ms -> ignored, no dismiss
  {
    TouchGestureState st;
    TouchGestureOutput out;
    TouchGestureInput in = makeInput(true, 2000, false, false, true);
    touchGestureStep(st, in, out);
    in.nowMs = 2070;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_PRESS);
    in.raw = false;
    in.nowMs = 2202;
    touchGestureStep(st, in, out);
    in.nowMs = 2272;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE && out.ignoredBusyShortPress);
    CHECK(st.tapCount == 0);
  }
  // (c) Busy press held to 300 ms -> dismiss fires once at threshold; release at 500 ms -> no further event
  {
    TouchGestureState st;
    TouchGestureOutput out;
    TouchGestureInput in = makeInput(true, 3000, false, false, true);
    touchGestureStep(st, in, out);
    in.nowMs = 3070;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_PRESS);
    in.nowMs = 3299;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE);
    in.nowMs = 3300;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_BARGE_IN_OR_BUSY_TAP);
    in.raw = false;
    in.nowMs = 3500;
    touchGestureStep(st, in, out);
    in.nowMs = 3570;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE && !out.ignoredBusyShortPress);
  }
  // (d) Idle press 117 ms -> normal tap unchanged
  {
    TouchGestureState st;
    TouchGestureOutput out;
    CHECK(stepTap(st, 4000, 4117) == GESTURE_RELEASE);
    touchGestureStep(st, makeInput(false, 4700), out);
    CHECK(out.event == GESTURE_SINGLE_TAP);
  }
  // (e) Alarm-ringing press 117 ms -> dismiss still fires immediately
  {
    TouchGestureState st;
    TouchGestureOutput out;
    TouchGestureInput in = makeInput(true, 5000, false, false, true);
    in.isAlarmRinging = true;
    touchGestureStep(st, in, out);
    in.nowMs = 5070;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_PRESS);
    in.raw = false;
    in.nowMs = 5117;
    touchGestureStep(st, in, out);
    in.nowMs = 5187;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_BARGE_IN_OR_BUSY_TAP);
  }
  // (f) Busy press starts, turn ends at 150 ms, release at 200 ms -> still ignored (latched), no idle tap
  {
    TouchGestureState st;
    TouchGestureOutput out;
    TouchGestureInput in = makeInput(true, 6000, false, false, true);
    touchGestureStep(st, in, out);
    in.nowMs = 6070;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_PRESS);
    in.isBusyOrOutputting = false;
    in.nowMs = 6150;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE);
    in.raw = false;
    in.nowMs = 6200;
    touchGestureStep(st, in, out);
    in.nowMs = 6270;
    touchGestureStep(st, in, out);
    CHECK(out.event == GESTURE_NONE && out.ignoredBusyShortPress);
    touchGestureStep(st, makeInput(false, 6900), out);
    CHECK(out.event == GESTURE_NONE);
  }
  std::printf("[PASS] testBusyShortPressGate\n");
}

int main() {
  testDebounceGlitchRejection();
  testSingleTapAndReleaseAfterWindow();
  testDoubleTap();
  testTripleTap();
  testQuadTapRapid();
  testHoldToListen();
  testHoldToSleepArmAfterSingleTap();
  testHoldToPowerOffAndRelease();
  testPlainHold8sAndBusyBlocked();
  testTableDrivenEdgeCases();
  testBusyShortPressGate();
  std::printf("ALL TOUCH_GESTURE_SIM TESTS PASSED!\n");
  return 0;
}
