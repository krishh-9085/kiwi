#include "hardware/touch/TouchGestureLogic.h"

static inline void emitGestureEvent(TouchGestureOutput &out,
                                    TouchGestureEvent ev) {
  if (out.event == GESTURE_NONE) {
    out.event = ev;
  }
  out.eventMask |= (1UL << (uint8_t)ev);
}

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
      // Use raw press edge timestamp so debounce doesn't eat hold duration
      uint32_t pressEdgeAt = st.changedAt;
      st.state = true;
      st.hasStarted = true;
      st.startedAt = pressEdgeAt;
      st.lastRepeatAt = pressEdgeAt;
      st.holdHandled = false;
      st.sleepHandled = false;
      st.holdCuePlayed = false;
      st.sleepHoldArmed =
          (!in.isAsleep && st.tapCount == 1 &&
           (uint32_t)(pressEdgeAt - st.lastReleaseAt) <=
               (in.doubleTapWindowMs + 120UL));
      emitGestureEvent(out, GESTURE_PRESS);
      out.sleepHoldArmed = st.sleepHoldArmed;
      out.tapCount = st.tapCount;
      return;
    } else {
      uint32_t releaseEdgeAt = st.changedAt;
      st.state = false;
      uint32_t held =
          st.hasStarted ? (uint32_t)(releaseEdgeAt - st.startedAt) : 0;
      st.hasStarted = false;
      bool wasSleepHoldArmed = st.sleepHoldArmed;
      st.sleepHoldArmed = false;
      out.heldMs = held;

      uint32_t tapMax = in.isAsleep ? in.sleepWakeHoldMs : in.holdTopMs;
      if (!st.holdHandled && !st.sleepHandled && held < tapMax) {
        if (in.isAsleep) {
          st.tapCount = 0;
          emitGestureEvent(out, GESTURE_ASLEEP_TAP);
          return;
        }
        if (in.isBusyOrOutputting) {
          st.tapCount = 0;
          emitGestureEvent(out, GESTURE_BARGE_IN_OR_BUSY_TAP);
          return;
        }
        if (st.tapCount < 4)
          st.tapCount++;
        st.lastReleaseAt = releaseEdgeAt;
        if (st.tapCount >= 4) {
          st.tapCount = 0;
          out.tapCount = 4;
          emitGestureEvent(out, GESTURE_QUAD_TAP);
          return;
        }
        out.tapCount = st.tapCount;
        emitGestureEvent(out, GESTURE_RELEASE);
        return;
      } else if (!wasSleepHoldArmed && !st.holdHandled && !st.sleepHandled &&
                 in.bootReady && held >= in.holdTopMs &&
                 !in.isBusyOrOutputting && !in.isAsleep) {
        st.tapCount = 0;
        st.holdHandled = true;
        emitGestureEvent(out, GESTURE_HOLD_LISTEN);
        return;
      } else {
        if (wasSleepHoldArmed && !st.sleepHandled && !st.holdHandled &&
            held >= tapMax) {
          out.sleepHoldCancelled = true;
        }
        st.tapCount = 0;
        emitGestureEvent(out, GESTURE_RELEASE);
        return;
      }
    }
  }

  if (st.state) {
    uint32_t held = st.hasStarted ? (uint32_t)(in.nowMs - st.startedAt) : 0;
    out.heldMs = held;
    if (held >= in.tapCountResetMs) {
      st.tapCount = 0;
    }

    // One hold -> one action: feed marks both holdHandled & sleepHandled
    if (in.isHungryOrAngry && held >= in.hungerHoldMs && !st.holdHandled &&
        !st.sleepHandled && !in.isBusyOrOutputting && !in.isAsleep) {
      st.holdHandled = true;
      st.sleepHandled = true;
      emitGestureEvent(out, GESTURE_HOLD_FEED);
      return;
    }

    if (!st.sleepHoldArmed && !in.isHungryOrAngry && held >= in.holdTopMs &&
        !st.holdHandled && !st.sleepHandled && !st.holdCuePlayed &&
        !in.isBusyOrOutputting && !in.isAsleep) {
      st.holdCuePlayed = true;
      st.lastRepeatAt = in.nowMs;
      emitGestureEvent(out, GESTURE_HOLD_CUE);
      return;
    }

    // Waking from sleep via hold is never blocked by isBusyOrOutputting
    uint32_t sleepHoldRequired =
        in.isAsleep ? in.sleepWakeHoldMs : in.sleepHoldMs;
    bool sleepGestureAllowed = in.isAsleep || st.sleepHoldArmed;
    if (sleepGestureAllowed && held >= sleepHoldRequired && !st.sleepHandled &&
        !st.holdHandled && (!in.isBusyOrOutputting || in.isAsleep)) {
      st.sleepHandled = true;
      st.holdHandled = true;
      emitGestureEvent(out, GESTURE_HOLD_SLEEP_TOGGLE);
      return;
    }

    // Optional hold-repeat event (e.g. for volume step)
    if (in.holdRepeatMs > 0 && st.holdCuePlayed && !st.sleepHoldArmed &&
        !st.sleepHandled && !in.isAsleep && !in.isBusyOrOutputting &&
        (uint32_t)(in.nowMs - st.lastRepeatAt) >= in.holdRepeatMs) {
      st.lastRepeatAt = in.nowMs;
      emitGestureEvent(out, GESTURE_HOLD_REPEAT);
      return;
    }
  }

  // Pending multi-tap window expiration: require stable LOW for >= debounceMs
  if (st.tapCount > 0 && !st.state && !st.lastRaw &&
      (uint32_t)(in.nowMs - st.changedAt) >= in.debounceMs &&
      (uint32_t)(in.nowMs - st.lastReleaseAt) > in.doubleTapWindowMs) {
    uint8_t taps = st.tapCount;
    st.tapCount = 0;
    out.tapCount = taps;
    if (taps >= 4)
      emitGestureEvent(out, GESTURE_QUAD_TAP);
    else if (taps == 3)
      emitGestureEvent(out, GESTURE_TRIPLE_TAP);
    else if (taps == 2)
      emitGestureEvent(out, GESTURE_DOUBLE_TAP);
    else
      emitGestureEvent(out, GESTURE_SINGLE_TAP);
  }
}
