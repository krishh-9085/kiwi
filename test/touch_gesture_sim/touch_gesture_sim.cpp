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

  // Hold past SLEEP_HOLD_MS (5000 ms) -> GESTURE_HOLD_SLEEP_TOGGLE
  touchGestureStep(st, makeInput(true, 1370 + 5000), out);
  CHECK(out.event == GESTURE_HOLD_SLEEP_TOGGLE);
  std::printf("[PASS] testHoldToSleepArmAfterSingleTap\n");
}

int main() {
  testDebounceGlitchRejection();
  testSingleTapAndReleaseAfterWindow();
  testDoubleTap();
  testTripleTap();
  testQuadTapRapid();
  testHoldToListen();
  testHoldToSleepArmAfterSingleTap();
  std::printf("ALL TOUCH_GESTURE_SIM TESTS PASSED!\n");
  return 0;
}
