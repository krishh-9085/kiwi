#pragma once
#include <stdint.h>

enum TouchGestureEvent : uint8_t {
  GESTURE_NONE = 0,
  GESTURE_PRESS,
  GESTURE_RELEASE,
  GESTURE_SINGLE_TAP,
  GESTURE_DOUBLE_TAP,
  GESTURE_TRIPLE_TAP,
  GESTURE_QUAD_TAP,
  GESTURE_PENTA_TAP,
  GESTURE_BARGE_IN_OR_BUSY_TAP,
  GESTURE_ASLEEP_TAP,
  GESTURE_HOLD_FEED,
  GESTURE_HOLD_CUE,
  GESTURE_HOLD_LISTEN,
  GESTURE_HOLD_SLEEP_TOGGLE,
  GESTURE_HOLD_SLEEP_READY,
  GESTURE_HOLD_POWER_OFF,
  GESTURE_HOLD_REPEAT
};

struct TouchGestureState {
  bool state = false;
  bool lastRaw = false;
  bool hasStarted = false;
  uint32_t changedAt = 0;
  uint32_t startedAt = 0;
  uint32_t lastReleaseAt = 0;
  uint32_t lastRepeatAt = 0;
  uint32_t tapSeqStartAt = 0;
  uint8_t tapCount = 0;
  bool pentaSeqValid = false;
  bool holdHandled = false;
  bool sleepHandled = false;
  bool sleepReadyHandled = false;
  bool powerHandled = false;
  bool sleepHoldArmed = false;
  bool holdCuePlayed = false;
  bool pressStartedBusy = false;
  bool pressStartedAlarmRinging = false;
  bool busyDismissFired = false;
};

struct TouchGestureInput {
  bool raw = false;
  uint32_t nowMs = 0;
  uint32_t debounceMs = 65;
  uint32_t doubleTapWindowMs = 430;
  uint32_t holdTopMs = 1000;
  uint32_t hungerHoldMs = 950;
  uint32_t sleepHoldMs = 5000;
  uint32_t powerOffHoldMs = 8000;
  uint32_t sleepWakeHoldMs = 2000;
  uint32_t tapCountResetMs = 400;
  uint32_t busyDismissMinMs = 300;
  uint32_t holdRepeatMs = 0; // >0 enables periodic GESTURE_HOLD_REPEAT after hold
  bool isAsleep = false;
  bool isHungryOrAngry = false;
  bool isBusyOrOutputting = false;
  bool isAlarmRinging = false;
  bool bootReady = true;
  bool pentaTapEnabled = false;
};

struct TouchGestureOutput {
  TouchGestureEvent event = GESTURE_NONE;
  uint32_t eventMask = 0; // Bitmask of all events emitted in this step
  uint8_t tapCount = 0;
  uint32_t heldMs = 0;
  bool sleepHoldArmed = false;
  bool sleepHoldCancelled = false;
  bool ignoredBusyShortPress = false;
};

// Pure, heap-free gesture state machine step (no Arduino dependencies).
void touchGestureStep(TouchGestureState &st, const TouchGestureInput &in,
                      TouchGestureOutput &out);
