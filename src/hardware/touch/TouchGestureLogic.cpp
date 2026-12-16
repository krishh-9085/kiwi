#include "hardware/touch/TouchGestureLogic.h"

void touchGestureStep(TouchGestureState &st, const TouchGestureInput &in,
                      TouchGestureOutput &out) {
  out = TouchGestureOutput{};

  if (in.raw != st.lastRaw) {
    st.lastRaw = in.raw;
    st.changedAt = in.nowMs;
  }

  if ((uint32_t)(in.nowMs - st.changedAt) >= in.debounceMs &&
      in.raw != st.state) {
    if (in.raw) {
      st.state = true;
      st.startedAt = in.nowMs;
      st.holdHandled = false;
      st.sleepHandled = false;
      st.holdCuePlayed = false;
      st.sleepHoldArmed =
          (!in.isAsleep && st.tapCount == 1 &&
           (uint32_t)(in.nowMs - st.lastReleaseAt) <=
               (in.doubleTapWindowMs + 120UL));
      out.event = GESTURE_PRESS;
      out.sleepHoldArmed = st.sleepHoldArmed;
      out.tapCount = st.tapCount;
      return;
    } else {
      st.state = false;
      uint32_t held = (st.startedAt > 0 && in.nowMs >= st.startedAt)
                          ? (in.nowMs - st.startedAt)
                          : 0;
      bool wasSleepHoldArmed = st.sleepHoldArmed;
      st.sleepHoldArmed = false;
      out.heldMs = held;

      uint32_t tapMax = in.isAsleep ? in.sleepWakeHoldMs : in.holdTopMs;
      if (!st.holdHandled && !st.sleepHandled && held < tapMax) {
        if (in.isAsleep) {
          st.tapCount = 0;
          out.event = GESTURE_ASLEEP_TAP;
          return;
        }
        if (in.isBusyOrOutputting) {
          st.tapCount = 0;
          out.event = GESTURE_BARGE_IN_OR_BUSY_TAP;
          return;
        }
        if (st.tapCount < 4)
          st.tapCount++;
        st.lastReleaseAt = in.nowMs;
        if (st.tapCount >= 4) {
          st.tapCount = 0;
          out.tapCount = 4;
          out.event = GESTURE_QUAD_TAP;
          return;
        }
        out.tapCount = st.tapCount;
        out.event = GESTURE_RELEASE;
        return;
      } else if (!wasSleepHoldArmed && !st.holdHandled && !st.sleepHandled &&
                 in.bootReady && held >= in.holdTopMs &&
                 !in.isBusyOrOutputting && !in.isAsleep) {
        st.tapCount = 0;
        st.holdHandled = true;
        out.event = GESTURE_HOLD_LISTEN;
        return;
      } else {
        st.tapCount = 0;
        out.event = GESTURE_RELEASE;
        return;
      }
    }
  }

  if (st.state) {
    uint32_t held = (st.startedAt > 0 && in.nowMs >= st.startedAt)
                        ? (in.nowMs - st.startedAt)
                        : 0;
    out.heldMs = held;
    if (held >= in.tapCountResetMs) {
      st.tapCount = 0;
    }

    if (in.isHungryOrAngry && held >= in.hungerHoldMs && !st.holdHandled &&
        !in.isBusyOrOutputting && !in.isAsleep) {
      st.holdHandled = true;
      out.event = GESTURE_HOLD_FEED;
      return;
    }

    if (!st.sleepHoldArmed && !in.isHungryOrAngry && held >= in.holdTopMs &&
        !st.holdHandled && !st.sleepHandled && !st.holdCuePlayed &&
        !in.isBusyOrOutputting && !in.isAsleep) {
      st.holdCuePlayed = true;
      out.event = GESTURE_HOLD_CUE;
      return;
    }

    uint32_t sleepHoldRequired =
        in.isAsleep ? in.sleepWakeHoldMs : in.sleepHoldMs;
    bool sleepGestureAllowed = in.isAsleep || st.sleepHoldArmed;
    if (sleepGestureAllowed && held >= sleepHoldRequired && !st.sleepHandled &&
        !in.isBusyOrOutputting) {
      st.sleepHandled = true;
      out.event = GESTURE_HOLD_SLEEP_TOGGLE;
      return;
    }
  }

  // Pending multi-tap window expiration when released and raw is stable LOW
  if (st.tapCount > 0 && !st.state && !st.lastRaw &&
      (uint32_t)(in.nowMs - st.lastReleaseAt) > in.doubleTapWindowMs) {
    uint8_t taps = st.tapCount;
    st.tapCount = 0;
    out.tapCount = taps;
    if (taps >= 4)
      out.event = GESTURE_QUAD_TAP;
    else if (taps == 3)
      out.event = GESTURE_TRIPLE_TAP;
    else if (taps == 2)
      out.event = GESTURE_DOUBLE_TAP;
    else
      out.event = GESTURE_SINGLE_TAP;
  }
}
