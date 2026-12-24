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
      st.sleepReadyHandled = false;
      st.powerHandled = false;
      st.holdCuePlayed = false;
      st.pressStartedBusy = in.isBusyOrOutputting;
      st.pressStartedAlarmRinging = in.isAlarmRinging;
      st.busyDismissFired = false;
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
      bool wasBusyPress = st.pressStartedBusy;
      bool wasAlarmPress = st.pressStartedAlarmRinging;
      bool wasBusyDismissFired = st.busyDismissFired;
      st.sleepHoldArmed = false;
      st.pressStartedBusy = false;
      st.pressStartedAlarmRinging = false;
      st.busyDismissFired = false;
      out.heldMs = held;

      // Trailing release after busy 300ms dismiss already fired -> no further event.
      if (wasBusyDismissFired) {
        st.tapCount = 0;
        return;
      }

      // Busy voice-turn short press (< busyDismissMinMs) -> ignore completely (no tap, no dismiss).
      if (wasBusyPress && !wasAlarmPress && !in.isAsleep &&
          !st.holdHandled && !st.sleepHandled && held < in.busyDismissMinMs) {
        st.tapCount = 0;
        out.ignoredBusyShortPress = true;
        return;
      }

      uint32_t tapMax = in.isAsleep ? in.sleepWakeHoldMs : in.holdTopMs;
      if (!st.holdHandled && !st.sleepHandled && held < tapMax) {
        if (in.isAsleep) {
          st.tapCount = 0;
          emitGestureEvent(out, GESTURE_ASLEEP_TAP);
          return;
        }
        if (wasAlarmPress) {
          st.tapCount = 0;
          emitGestureEvent(out, GESTURE_BARGE_IN_OR_BUSY_TAP);
          return;
        }
        if (in.isBusyOrOutputting) {
          st.tapCount = 0;
          emitGestureEvent(out, GESTURE_BARGE_IN_OR_BUSY_TAP);
          return;
        }
        if (st.tapCount < 5)
          st.tapCount++;
        if (st.tapCount == 1) {
          st.tapSeqStartAt = st.startedAt;
          st.pentaSeqValid = in.pentaTapEnabled && (held < 300UL);
        } else {
          uint32_t gap = (uint32_t)(st.startedAt - st.lastReleaseAt);
          if (!in.pentaTapEnabled || held >= 300UL || gap < 80UL ||
              gap > 400UL || (uint32_t)(releaseEdgeAt - st.tapSeqStartAt) > 2200UL) {
            st.pentaSeqValid = false;
          }
        }
        st.lastReleaseAt = releaseEdgeAt;
        if (st.tapCount >= 5) {
          bool firePenta = st.pentaSeqValid;
          st.tapCount = 0;
          st.pentaSeqValid = false;
          if (firePenta) {
            out.tapCount = 5;
            emitGestureEvent(out, GESTURE_PENTA_TAP);
          } else {
            // H21: broken penta-tap fast sequence resets cleanly without quad fallback
            out.tapCount = 0;
            emitGestureEvent(out, GESTURE_RELEASE);
          }
          return;
        }
        if (st.tapCount == 4 && !st.pentaSeqValid) {
          st.tapCount = 0;
          st.pentaSeqValid = false;
          if (in.pentaTapEnabled) {
            // H21: broken fast sequence must not fall back to quad-tap action
            out.tapCount = 0;
            emitGestureEvent(out, GESTURE_RELEASE);
          } else {
            out.tapCount = 4;
            emitGestureEvent(out, GESTURE_QUAD_TAP);
          }
          return;
        }
        out.tapCount = st.tapCount;
        emitGestureEvent(out, GESTURE_RELEASE);
        return;
      } else if (wasSleepHoldArmed && !st.powerHandled && !st.holdHandled &&
                 !st.sleepHandled && !in.isAsleep && !in.isBusyOrOutputting &&
                 held >= in.sleepHoldMs && held < in.powerOffHoldMs) {
        // Tap+hold flow is power-off only; releasing early cancels without sleeping.
        st.tapCount = 0;
        out.sleepHoldCancelled = true;
        emitGestureEvent(out, GESTURE_RELEASE);
        return;
      } else if (wasSleepHoldArmed && !st.powerHandled && !st.holdHandled &&
                 !st.sleepHandled && !in.isAsleep && held >= in.powerOffHoldMs) {
        st.tapCount = 0;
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
            !st.powerHandled && held >= tapMax && held < in.sleepHoldMs) {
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
      st.pentaSeqValid = false;
    }

    // Busy voice-turn dismiss fires once as soon as hold crosses busyDismissMinMs (300ms).
    if (st.pressStartedBusy && !st.pressStartedAlarmRinging && !in.isAsleep &&
        !st.busyDismissFired && !st.holdHandled && !st.sleepHandled &&
        held >= in.busyDismissMinMs) {
      st.busyDismissFired = true;
      st.holdHandled = true;
      st.tapCount = 0;
      emitGestureEvent(out, GESTURE_BARGE_IN_OR_BUSY_TAP);
      return;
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
    if (in.isAsleep && held >= in.sleepWakeHoldMs && !st.sleepHandled &&
        !st.holdHandled) {
      st.sleepHandled = true;
      st.holdHandled = true;
      emitGestureEvent(out, GESTURE_HOLD_SLEEP_TOGGLE);
      return;
    }

    // Awake sleep-armed hold: ready prompt at sleepHoldMs, power off at powerOffHoldMs
    if (st.sleepHoldArmed && !in.isAsleep && !in.isBusyOrOutputting &&
        !st.sleepHandled && !st.holdHandled && !st.powerHandled) {
      if (held >= in.powerOffHoldMs) {
        st.powerHandled = true;
        st.sleepHandled = true;
        st.holdHandled = true;
        emitGestureEvent(out, GESTURE_HOLD_POWER_OFF);
        return;
      }
      if (held >= in.sleepHoldMs && !st.sleepReadyHandled) {
        st.sleepReadyHandled = true;
        emitGestureEvent(out, GESTURE_HOLD_SLEEP_READY);
        return;
      }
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
    bool wasPenta = st.pentaSeqValid;
    st.tapCount = 0;
    st.pentaSeqValid = false;
    out.tapCount = taps;
    if (taps >= 5 && wasPenta)
      emitGestureEvent(out, GESTURE_PENTA_TAP);
    else if (taps >= 5)
      emitGestureEvent(out, GESTURE_RELEASE); // H21: do not fall back to quad on broken penta
    else if (taps == 4)
      emitGestureEvent(out, GESTURE_QUAD_TAP);
    else if (taps == 3)
      emitGestureEvent(out, GESTURE_TRIPLE_TAP);
    else if (taps == 2)
      emitGestureEvent(out, GESTURE_DOUBLE_TAP);
    else
      emitGestureEvent(out, GESTURE_SINGLE_TAP);
  }
}
