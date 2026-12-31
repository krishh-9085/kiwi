#include "face/idle/FaceEyeBlinkGaze.h"
#include "face/idle/FaceIdle.h"
#include "face/idle/NightYawnLogic.h"
#include "behavior/state/BoredomBehavior.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceSkins.h"
#include "face/emotions/MoodState.h"
#include "face/core/Noise1D.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include <math.h>
#include <time.h>

#ifdef IDLE_DEBUG
#define IDLE_LOG(...) Serial.printf(__VA_ARGS__)
#else
#define IDLE_LOG(...) do {} while (0)
#endif

extern uint32_t sampleExpMs(uint32_t minMs, uint32_t meanExtraMs, uint32_t maxMs);

static inline float idleApproach(float cur, float tgt, float rate, float dt) {
  if (fabsf(tgt - cur) < 1e-4f)
    return tgt;
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
}

float eyeOpenAmt = 1.0f;
float eyeOpenAmtL = 1.0f;
float eyeOpenAmtR = 1.0f;
bool eyeBlinking = false;
static uint32_t eyeBlinkT0 = 0;
static uint32_t eyeNextBlink = 0;
static uint32_t eyeNextGaze = 0;
static bool eyeDoubleBlinkPending = false;
static bool s_isDoubleSecondBlink = false;
static bool s_isSlowLoveBlink = false;
static uint32_t s_blinkDeferredSince = 0;
uint32_t lastBlinkEndAt = 0;
uint32_t lastGazeShiftAt = 0;
static uint8_t blinkLagMs = 10;
static bool blinkLagRight = true;
static uint32_t s_lastEyeAnimAt = 0;
static float s_driftPhaseX = 3.1f;
static float s_driftPhaseY = 17.7f;
std::atomic<uint32_t> petMoodT0{0};
std::atomic<uint32_t> flourishT0{0};
std::atomic<uint32_t> nextIdleLookAt{0};

float gazeMicroX = 0.0f;
float gazeMicroY = 0.0f;
static float driftX = 0.0f, driftY = 0.0f;

enum MicroSaccadeState : uint8_t { MS_IDLE = 0, MS_SNAP, MS_HOLD, MS_RETURN };
static MicroSaccadeState msState = MS_IDLE;
static uint32_t msTimerAt = 0;
static float msCurX = 0.0f, msCurY = 0.0f;
static float msTgtX = 0.0f, msTgtY = 0.0f;

std::atomic<uint32_t> activeWinkEnd{0};
std::atomic<bool> activeWinkLeft{false};

// Asymmetric biological snap-blink timings (ms)
static const uint32_t BLINK_CLOSE = 45;
static const uint32_t BLINK_HOLD = 20;
static const uint32_t BLINK_OPEN = 160;

bool emotionSuppressesBlink(Emotion e) {
  return e == EMOTION_SLEEPING || e == EMOTION_DEAD || e == EMOTION_COOL ||
         e == EMOTION_DIZZY || e == EMOTION_LAUGHING || e == EMOTION_HEARTS ||
         e == EMOTION_WINK || e == EMOTION_CRYING || e == EMOTION_SINGING;
}

static bool isNightFatigueActive() {
  if (!timeSynced) return false;
  time_t nowT = time(nullptr);
  if (nowT <= 1500000000LL) return false;
  struct tm ti;
  localtime_r(&nowT, &ti);
  return (ti.tm_hour >= 22 || ti.tm_hour < 6);
}

static uint16_t blinkIntervalScalePct(Emotion e) {
  if (idleSleepyDroop > 0.5f)
    return 167U;

  uint32_t pct = 100U;
  if (isSpeechPlaying() || e == EMOTION_SPEAKING) {
    pct = 155U;
  } else if (e == EMOTION_THINKING) {
    // Humans blink less while concentrating (longer interval)
    pct = 155U;
  } else if (e == EMOTION_LISTENING) {
    pct = 78U;
  } else {
    switch (e) {
    case EMOTION_CURIOUS:
    case EMOTION_SUSPICIOUS:
    case EMOTION_NERVOUS:
      pct = 77U;
      break;
    case EMOTION_BORED:
      pct = 143U;
      break;
    default:
      pct = 100U;
      break;
    }
  }

  Mood m = moodGetCurrent();
  if (m.arousal > 0.65f) {
    pct = (pct * 85U) / 100U;
  } else if (m.arousal < 0.20f) {
    pct = (pct * 125U) / 100U;
  }
  if (isNightFatigueActive()) {
    pct = (pct * 115U) / 100U;
  }
  if (pct < 55U) pct = 55U;
  if (pct > 220U) pct = 220U;
  return (uint16_t)pct;
}

// Rapid snap close: (1 - p)^3 drops ~49% in first 20% of close window
static float evalBlinkCurve(int32_t t, uint32_t blinkCloseMs,
                            uint32_t blinkHoldMs, uint32_t blinkOpenMs) {
  if (t <= 0)
    return 1.0f;
  if (t < (int32_t)blinkCloseMs) {
    float q = 1.0f - (float)t / (float)blinkCloseMs;
    return q * q * q;
  }
  if (t < (int32_t)(blinkCloseMs + blinkHoldMs)) {
    return 0.0f;
  }
  int32_t openEnd = (int32_t)(blinkCloseMs + blinkHoldMs + blinkOpenMs);
  if (t < openEnd) {
    float p = (float)(t - (int32_t)(blinkCloseMs + blinkHoldMs)) /
              (float)blinkOpenMs;
    float q = 1.0f - p;
    float a = 1.0f - q * q * q;
    if (p > 0.75f && p < 0.96f) {
      a += 0.025f * sinf((p - 0.75f) / 0.21f * 3.14159f);
    }
    return (a > 1.0f) ? 1.0f : a;
  }
  return 1.0f;
}

static void scheduleNextBlink(uint32_t now) {
  if (eyeDoubleBlinkPending) {
    eyeDoubleBlinkPending = false;
    s_isDoubleSecondBlink = true;
    if (!reducedMotionEnabled.load()) {
      eyeNextBlink = now + 115 + (uint32_t)random(0, 75);
      return;
    }
  }
  bool wasSecond = s_isDoubleSecondBlink;
  s_isDoubleSecondBlink = false;

  uint32_t interval = sampleExpMs(1150UL, 2050UL, 7200UL);
  uint32_t pct = blinkIntervalScalePct(currentEmotion.load());
  interval = (interval * pct) / 100UL;
  if (reducedMotionEnabled.load()) {
    interval = (interval * 220UL) / 100UL;
  }
  if (interval < BLINK_REFRACTORY_MS)
    interval = BLINK_REFRACTORY_MS;
  eyeNextBlink = now + interval;

  // Prevent triple/quad blink chains: only queue double-blink after a single blink
  if (!wasSecond && !reducedMotionEnabled.load() && random(0, 100) < 14) {
    eyeDoubleBlinkPending = true;
  }
}

// Unified blink scheduler (handles scheduled, double, touch, slow-love, & gaze blinks)
static bool tryTriggerBlink(uint32_t now, bool allowSlowLove = false,
                            bool bypassRefractory = false) {
  Emotion em = currentEmotion.load();
  if (eyeBlinking || emotionSuppressesBlink(em))
    return false;
  if (!bypassRefractory && lastBlinkEndAt != 0 &&
      (uint32_t)(now - lastBlinkEndAt) < BLINK_REFRACTORY_MS)
    return false;

  eyeBlinking = true;
  eyeBlinkT0 = now;
  s_blinkDeferredSince = 0;

  // Cat-like slow affection blink (~25% chance after petting or positive mood)
  bool recentPet = (petMoodT0.load() != 0) &&
                   ((uint32_t)(now - petMoodT0.load()) < 10000UL);
  s_isSlowLoveBlink = allowSlowLove && !reducedMotionEnabled.load() &&
                      (recentPet || moodGetCurrent().valence > 0.55f) &&
                      (random(0, 100) < 28);

  if (reducedMotionEnabled.load() || s_isSlowLoveBlink) {
    blinkLagMs = 0;
  } else {
    blinkLagMs = (uint8_t)(8 + random(0, 5));
    blinkLagRight = (random(0, 2) == 0);
  }
  return true;
}

void startBlinkCycle(uint32_t now) {
  tryTriggerBlink(now, true, true);
}

void triggerTouchBlink(uint32_t now) {
  tryTriggerBlink(now, false, false);
}

void triggerTransitionBlink(uint32_t now) {
  if (reducedMotionEnabled.load())
    return;
  tryTriggerBlink(now, false, true);
}

void eyesInit(uint32_t now) {
  gazeX = gazeY = gazeTgtX = gazeTgtY = 0;
  gazeMicroX = gazeMicroY = 0;
  driftX = driftY = 0.0f;
  msCurX = msCurY = msTgtX = msTgtY = 0.0f;
  msState = MS_IDLE;
  msTimerAt = now + 900;
  s_lastEyeAnimAt = now;
  s_driftPhaseX = 3.1f;
  s_driftPhaseY = 17.7f;
  eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
  eyeBlinking = false;
  eyeDoubleBlinkPending = false;
  s_isDoubleSecondBlink = false;
  s_isSlowLoveBlink = false;
  s_blinkDeferredSince = 0;
  eyeNextBlink = now + 1500 + random(0, 2500);
  eyeNextGaze = now + 1000 + random(0, 1500);
}

void eyesUpdateAnim(uint32_t now) {
  float dt = (s_lastEyeAnimAt == 0)
                 ? 0.033f
                 : (float)(now - s_lastEyeAnimAt) / 1000.0f;
  s_lastEyeAnimAt = now;
  if (dt < 0.001f) dt = 0.001f;
  if (dt > 0.1f) dt = 0.1f;

  Emotion curEm = currentEmotion.load();
  bool suppressed = emotionSuppressesBlink(curEm);

  // If blink is suppressed mid-blink: snap only for SLEEPING/DEAD, otherwise let open finish gracefully!
  if (suppressed && (!eyeBlinking || curEm == EMOTION_SLEEPING || curEm == EMOTION_DEAD)) {
    eyeBlinking = false;
    eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
    s_blinkDeferredSince = 0;
    if ((int32_t)(now - eyeNextBlink) >= 0) {
      scheduleNextBlink(now);
    }
  } else {
    if (!suppressed && !eyeBlinking && (int32_t)(now - eyeNextBlink) >= 0) {
      bool inRefractory =
          (!eyeDoubleBlinkPending && lastBlinkEndAt != 0 &&
           (uint32_t)(now - lastBlinkEndAt) < BLINK_REFRACTORY_MS);
      bool rightAfterGaze =
          (!eyeDoubleBlinkPending && lastGazeShiftAt != 0 &&
           (uint32_t)(now - lastGazeShiftAt) < BLINK_REFRACTORY_MS);
      bool midWordSpeech = (isSpeechPlaying() && getSpeechAmplitude() >= 0.025f);
      bool deferExpired = (s_blinkDeferredSince != 0) &&
                          ((uint32_t)(now - s_blinkDeferredSince) >= 2500UL);
      if (isIdleYawnActive() || inRefractory || rightAfterGaze ||
          (midWordSpeech && !deferExpired)) {
        if (midWordSpeech && s_blinkDeferredSince == 0) {
          s_blinkDeferredSince = now ? now : 1;
        }
        eyeNextBlink = now + (midWordSpeech ? 120UL : 180UL);
      } else {
        tryTriggerBlink(now, !eyeDoubleBlinkPending, eyeDoubleBlinkPending);
      }
    }

    if (eyeBlinking) {
      extern std::atomic<ThinkMood> thinkMood;
      bool isDeepThinkBlink = (curEm == EMOTION_THINKING &&
                               (thinkMood.load() == THINK_DEEP_SQUEEZE ||
                                ((eyeBlinkT0 % 3UL) == 0UL)));
      uint32_t blinkCloseMs = s_isSlowLoveBlink ? 90UL : (isDeepThinkBlink ? 85UL : BLINK_CLOSE);
      uint32_t blinkHoldMs = s_isSlowLoveBlink ? 65UL : (isDeepThinkBlink ? 200UL : BLINK_HOLD);
      uint32_t blinkOpenMs = s_isSlowLoveBlink
                                 ? 280UL
                                 : ((idleSleepyDroop > 0.5f || isNightFatigueActive() || isDeepThinkBlink)
                                        ? 215UL
                                        : BLINK_OPEN);
      int32_t elapsed = (int32_t)(now - eyeBlinkT0);
      int32_t totalEnd = (int32_t)(blinkCloseMs + blinkHoldMs + blinkOpenMs) +
                         (int32_t)blinkLagMs;
      if (elapsed >= totalEnd) {
        eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
        eyeBlinking = false;
        s_isSlowLoveBlink = false;
        lastBlinkEndAt = now;
        scheduleNextBlink(now);
      } else {
        int32_t tL = blinkLagRight ? elapsed : (elapsed - (int32_t)blinkLagMs);
        int32_t tR = blinkLagRight ? (elapsed - (int32_t)blinkLagMs) : elapsed;
        eyeOpenAmtL = evalBlinkCurve(tL, blinkCloseMs, blinkHoldMs, blinkOpenMs);
        eyeOpenAmtR = evalBlinkCurve(tR, blinkCloseMs, blinkHoldMs, blinkOpenMs);
        eyeOpenAmt = 0.5f * (eyeOpenAmtL + eyeOpenAmtR);
      }
    } else {
      eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
    }
  }

  // Smooth continuous phase-accumulator drift (no 10-min modulo jump)
  bool redMot = reducedMotionEnabled.load();
  if (redMot) {
    driftX = idleApproach(driftX, 0.0f, 8.0f, dt);
    driftY = idleApproach(driftY, 0.0f, 8.0f, dt);
    msCurX = idleApproach(msCurX, 0.0f, 12.0f, dt);
    msCurY = idleApproach(msCurY, 0.0f, 12.0f, dt);
    msState = MS_IDLE;
    msTimerAt = now + 900; // Prevent immediate saccade burst when reduced motion turns off
  } else {
    s_driftPhaseX += dt * 0.28f;
    if (s_driftPhaseX >= 64.0f) s_driftPhaseX -= 64.0f;
    s_driftPhaseY += dt * 0.22f;
    if (s_driftPhaseY >= 64.0f) s_driftPhaseY -= 64.0f;
    driftX = noise1D(s_driftPhaseX) * 0.55f;
    driftY = noise1D(s_driftPhaseY) * 0.32f;

#if FACE_MOVEMENT_POLISH
    const bool allowIdleSaccade =
        (curEm == EMOTION_IDLE) && !isSpeechPlaying() && !busyProcessing;
    if (!allowIdleSaccade) {
      msState = MS_IDLE;
      msCurX = idleApproach(msCurX, 0.0f, 18.0f, dt);
      msCurY = idleApproach(msCurY, 0.0f, 18.0f, dt);
    } else
#endif
    switch (msState) {
    case MS_IDLE:
      msCurX = idleApproach(msCurX, 0.0f, 18.0f, dt);
      msCurY = idleApproach(msCurY, 0.0f, 18.0f, dt);
      if ((int32_t)(now - msTimerAt) >= 0) {
        float dirX = (random(0, 2) == 0) ? -1.0f : 1.0f;
        float dirY = (random(0, 2) == 0) ? -1.0f : 1.0f;
#if FACE_MOVEMENT_POLISH
        msTgtX = dirX * (1.00f + (float)random(0, 160) * 0.01f);
        msTgtY = dirY * (0.40f + (float)random(0, 100) * 0.01f);
        msState = MS_SNAP;
        msTimerAt = now + 40 + (uint32_t)random(0, 25);
#else
        msTgtX = dirX * (0.65f + (float)random(0, 70) * 0.01f);
        msTgtY = dirY * (0.25f + (float)random(0, 45) * 0.01f);
        msState = MS_SNAP;
        msTimerAt = now + 40 + (uint32_t)random(0, 20);
#endif
      }
      break;
    case MS_SNAP:
      // Smooth 2-frame snap (~32.0f) instead of 1-frame teleport
      msCurX = idleApproach(msCurX, msTgtX, 32.0f, dt);
      msCurY = idleApproach(msCurY, msTgtY, 32.0f, dt);
      if ((int32_t)(now - msTimerAt) >= 0) {
        msState = MS_HOLD;
#if FACE_MOVEMENT_POLISH
        msTimerAt = now + 70 + (uint32_t)random(0, 110);
#else
        msTimerAt = now + 55 + (uint32_t)random(0, 65);
#endif
      }
      break;
    case MS_HOLD:
      if ((int32_t)(now - msTimerAt) >= 0) {
        msState = MS_RETURN;
        msTimerAt = now + 55 + (uint32_t)random(0, 35);
      }
      break;
    case MS_RETURN:
      msCurX = idleApproach(msCurX, 0.0f, 28.0f, dt);
      msCurY = idleApproach(msCurY, 0.0f, 28.0f, dt);
      if ((int32_t)(now - msTimerAt) >= 0) {
        msState = MS_IDLE;
        msTimerAt = now + sampleExpMs(650UL, 1100UL, 3400UL);
      }
      break;
    }
  }
  gazeMicroX = driftX + msCurX;
  gazeMicroY = driftY + msCurY;

  if (activeWinkEnd.load() != 0 && (int32_t)(now - activeWinkEnd.load()) >= 0) {
    activeWinkEnd = 0;
  }

  // Loud ambient startle reaction: snap gaze to center + quick blink
  static uint32_t s_lastStartleAt = 0;
  if (!redMot && curEm == EMOTION_IDLE && !isSpeechPlaying() && !busyProcessing &&
      soundLevelGetListening() > 0.72f &&
      (uint32_t)(now - s_lastStartleAt) > 6000UL) {
    s_lastStartleAt = now;
    {
      FaceStateGuard guard;
      if (guard.locked()) {
        gazeTgtX = 0.0f;
        gazeTgtY = 0.0f;
      }
    }
    tryTriggerBlink(now, false, false);
  }

  // Reset stale gaze timer while in IDLE or SLEEPING (FaceIdle owns IDLE gaze)
  if (curEm == EMOTION_IDLE || curEm == EMOTION_SLEEPING) {
    eyeNextGaze = now + sampleExpMs(1200UL, 1800UL, 5500UL);
    return;
  }

  if ((int32_t)(now - eyeNextGaze) >= 0) {
    // Loud-sound / clap surprised micro-reaction while idle (silent, 12s cooldown)
    static uint32_t s_lastSeenLoudAt = 0;
    static uint32_t s_lastLoudReactAt = 0;
    if (!redMot && !busyProcessing && !startRecording &&
        !inCircadianSleep && !manualSleep &&
        currentEmotion.load() == EMOTION_IDLE) {
      uint32_t ambAt = wakeAmbientLastActiveAt();
      if (ambAt != 0 && ambAt != s_lastSeenLoudAt &&
          (uint32_t)(now - ambAt) < 350UL &&
          (s_lastLoudReactAt == 0 ||
           (uint32_t)(now - s_lastLoudReactAt) >= 12000UL)) {
        s_lastSeenLoudAt = ambAt;
        s_lastLoudReactAt = now;
        float glanceDir = (random(0, 2) == 0) ? -5.0f : 5.0f;
        {
          FaceStateGuard guard;
          if (!guard.locked())
            return;
          gazeTgtX = glanceDir;
          gazeTgtY = -2.2f; // Subtle surprised brow-lift glance
        }
        lastGazeShiftAt = now;
        eyeNextGaze = now + 1100UL;
        tryTriggerBlink(now, false, true);
        return;
      }
      if (ambAt != 0) {
        s_lastSeenLoudAt = ambAt;
      }
    }

    uint32_t lockUntil = gazeLockUntil.load();
    if (lockUntil != 0 && (int32_t)(lockUntil - now) > 0) {
      // Hold current gaze position instead of forcing +-8px extreme
      eyeNextGaze = now + 200;
    } else if (redMot) {
      FaceStateGuard guard;
      if (!guard.locked())
        return;
      gazeTgtX = 0.0f;
      gazeTgtY = 0.0f;
      eyeNextGaze = now + 1500;
    } else {
      eyeNextGaze = now + sampleExpMs(1200UL, 1800UL, 5500UL);
      float oldX = gazeTgtX;
      float oldY = gazeTgtY;
      float newX = 0.0f;
      float newY = 0.0f;

      // Context-aware gaze cues (reminders, OTA/power)
      if (isRobotTimerActive() || isReminderRinging()) {
        newX = 4.0f;
        newY = -2.5f;
      } else {
        int gMode = random(0, 6);
        if (gMode == 1) newX = -2.5f;
        else if (gMode == 2) newX = 2.5f;
        else if (gMode == 3) newY = -1.5f;
        else if (gMode == 4) { newX = -2.0f; newY = 1.0f; }
        else if (gMode == 5) { newX = 2.0f; newY = 1.0f; }
      }

      {
        FaceStateGuard guard;
        if (!guard.locked())
          return;
        gazeTgtX = newX;
        gazeTgtY = newY;
      }
      lastGazeShiftAt = now;

      // Blink probability scales with gaze shift magnitude
      float shiftDist = fabsf(newX - oldX) + fabsf(newY - oldY);
      int blinkPct = (shiftDist >= 8.0f) ? 48 : ((shiftDist >= 4.0f) ? 24 : 0);
      if (blinkPct > 0 && random(0, 100) < blinkPct) {
        tryTriggerBlink(now, false, false);
      }
    }
  }
}
