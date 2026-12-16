#include "face/idle/FaceEyeBlinkGaze.h"
#include "face/idle/FaceIdle.h"
#include "face/idle/NightYawnLogic.h"
#include "face/idle/FaceIdle.h"
#include "behavior/state/BoredomBehavior.h"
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
#include "face/idle/NightYawnLogic.h"
#include "face/core/Noise1D.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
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
uint32_t lastBlinkEndAt = 0;
uint32_t lastGazeShiftAt = 0;
static uint8_t blinkLagMs = 10;
static bool blinkLagRight = true;
static uint32_t s_lastEyeAnimAt = 0;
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
// Rapid downward eyelid snap (~45ms), hold at closure (~20ms), smooth organic ease-out (~160ms)
static const uint32_t BLINK_CLOSE = 45;
static const uint32_t BLINK_HOLD = 20;
static const uint32_t BLINK_OPEN = 160;


bool emotionSuppressesBlink(Emotion e) {
  return e == EMOTION_SLEEPING || e == EMOTION_DEAD || e == EMOTION_COOL ||
         e == EMOTION_DIZZY || e == EMOTION_LAUGHING || e == EMOTION_HEARTS || e == EMOTION_WINK ||
         e == EMOTION_CRYING || e == EMOTION_SINGING ||
         (e == EMOTION_PETTED &&
          (petMood == PET_LOVE || petMood == PET_GIGGLE ||
           petMood == PET_KISS || petMood == PET_PLAYFUL));
}


static uint16_t blinkIntervalScalePct(Emotion e) {
  if (idleSleepyDroop > 0.5f || (e == EMOTION_PETTED && petMood == PET_SLEEPY))
    return 167U; // 0.60x blink rate when sleepy/drowsy

  uint32_t pct = 100U;
  if (isSpeechPlaying() || e == EMOTION_SPEAKING) {
    pct = 155U; // Fewer blinks mid-speech (pauses handle natural phrase blinks)
  } else if (e == EMOTION_THINKING || e == EMOTION_LISTENING) {
    pct = 78U;  // More frequent attentive/cognitive blinks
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

  // Modulate blink rate by continuous mood arousal
  Mood m = moodGetCurrent();
  if (m.arousal > 0.65f) {
    pct = (pct * 85U) / 100U; // Slightly faster blink at high arousal
  } else if (m.arousal < 0.20f) {
    pct = (pct * 125U) / 100U; // Slower blink at low arousal
  }
  if (pct < 55U)
    pct = 55U;
  if (pct > 220U)
    pct = 220U;
  return (uint16_t)pct;
}

static float evalBlinkCurve(int32_t t, uint32_t blinkOpenMs) {
  if (t <= 0)
    return 1.0f;
  if (t < (int32_t)BLINK_CLOSE) {
    float p = (float)t / (float)BLINK_CLOSE;
    return 1.0f - p * p * p;
  }
  if (t < (int32_t)(BLINK_CLOSE + BLINK_HOLD)) {
    return 0.0f;
  }
  int32_t openEnd = (int32_t)(BLINK_CLOSE + BLINK_HOLD + blinkOpenMs);
  if (t < openEnd) {
    float p = (float)(t - (int32_t)(BLINK_CLOSE + BLINK_HOLD)) /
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

void startBlinkCycle(uint32_t now) {
  eyeBlinking = true;
  eyeBlinkT0 = now;
  if (reducedMotionEnabled.load()) {
    blinkLagMs = 0;
  } else {
    blinkLagMs = (uint8_t)(8 + random(0, 5)); // 8..12ms bilateral timing lag
    blinkLagRight = (random(0, 2) == 0);
  }
}

static void scheduleNextBlink(uint32_t now) {
  if (eyeDoubleBlinkPending) {
    eyeDoubleBlinkPending = false;
    if (!reducedMotionEnabled.load()) {
      eyeNextBlink = now + 115 + (uint32_t)random(0, 75);
      return;
    }
  }
  uint32_t interval = sampleExpMs(1150UL, 2050UL, 7200UL);
  uint32_t pct = blinkIntervalScalePct(currentEmotion.load());
  interval = (interval * pct) / 100UL;
  if (reducedMotionEnabled.load()) {
    interval = (interval * 220UL) / 100UL;
  }
  if (interval < BLINK_REFRACTORY_MS)
    interval = BLINK_REFRACTORY_MS;
  eyeNextBlink = now + interval;
  // ~1 in 7 blinks is a quick double blink (suppressed in reduced motion)
  if (!reducedMotionEnabled.load() && random(0, 100) < 14)
    eyeDoubleBlinkPending = true;
}

void eyesInit(uint32_t now) {
  gazeX = gazeY = gazeTgtX = gazeTgtY = 0;
  gazeMicroX = gazeMicroY = 0;
  driftX = driftY = 0.0f;
  msCurX = msCurY = msTgtX = msTgtY = 0.0f;
  msState = MS_IDLE;
  msTimerAt = now + 900;
  s_lastEyeAnimAt = now;
  eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
  eyeBlinking = false;
  eyeDoubleBlinkPending = false;
  eyeNextBlink = now + 1500 + random(0, 2500);
  eyeNextGaze = now + 1000 + random(0, 1500);
}

void triggerTouchBlink(uint32_t now) {
  if ((uint32_t)(now - lastBlinkEndAt) < 120UL && lastBlinkEndAt != 0)
    return;
  startBlinkCycle(now);
}

void eyesUpdateAnim(uint32_t now) {
  float dt = (s_lastEyeAnimAt == 0)
                 ? 0.033f
                 : (float)(now - s_lastEyeAnimAt) / 1000.0f;
  s_lastEyeAnimAt = now;
  if (dt < 0.001f) dt = 0.001f;
  if (dt > 0.1f) dt = 0.1f;

  if (emotionSuppressesBlink(currentEmotion)) {
    eyeBlinking = false;
    eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
  } else {
    if (!eyeBlinking && (int32_t)(now - eyeNextBlink) >= 0) {
      bool inRefractory =
          (!eyeDoubleBlinkPending && lastBlinkEndAt != 0 &&
           (uint32_t)(now - lastBlinkEndAt) < BLINK_REFRACTORY_MS);
      bool rightAfterGaze =
          (!eyeDoubleBlinkPending && lastGazeShiftAt != 0 &&
           (uint32_t)(now - lastGazeShiftAt) < BLINK_REFRACTORY_MS);
      static uint32_t s_blinkDeferredSince = 0;
      bool midWordSpeech = (isSpeechPlaying() && getSpeechAmplitude() >= 0.025f);
      bool deferExpired = (s_blinkDeferredSince != 0) &&
                          ((uint32_t)(now - s_blinkDeferredSince) >= 2500UL);
      if (isIdleYawnActive() || inRefractory || rightAfterGaze ||
          (midWordSpeech && !deferExpired)) {
        if (midWordSpeech && s_blinkDeferredSince == 0) {
          s_blinkDeferredSince = now ? now : 1;
        }
        // Yield to active yawn/refractory/word-speaking window instead of colliding
        eyeNextBlink = now + (midWordSpeech ? 120UL : 180UL);
      } else {
        s_blinkDeferredSince = 0;
        startBlinkCycle(now);
      }
    }
    if (eyeBlinking) {
      uint32_t blinkOpenMs = (idleSleepyDroop > 0.5f) ? 230 : BLINK_OPEN;
      int32_t elapsed = (int32_t)(now - eyeBlinkT0);
      int32_t totalEnd = (int32_t)(BLINK_CLOSE + BLINK_HOLD + blinkOpenMs) +
                         (int32_t)blinkLagMs;
      if (elapsed >= totalEnd) {
        eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
        eyeBlinking = false;
        lastBlinkEndAt = now;
        scheduleNextBlink(now);
      } else {
        int32_t tL = blinkLagRight ? elapsed : (elapsed - (int32_t)blinkLagMs);
        int32_t tR = blinkLagRight ? (elapsed - (int32_t)blinkLagMs) : elapsed;
        eyeOpenAmtL = evalBlinkCurve(tL, blinkOpenMs);
        eyeOpenAmtR = evalBlinkCurve(tR, blinkOpenMs);
        eyeOpenAmt = 0.5f * (eyeOpenAmtL + eyeOpenAmtR);
      }
    } else {
      eyeOpenAmt = eyeOpenAmtL = eyeOpenAmtR = 1.0f;
    }
  }

  // Separate Smooth Slow Eye Drift (300-850ms) + Fast Micro-Saccade FSM (IDLE->SNAP->HOLD->RETURN)
  bool redMot = reducedMotionEnabled.load();
  if (redMot) {
    driftX = idleApproach(driftX, 0.0f, 8.0f, dt);
    driftY = idleApproach(driftY, 0.0f, 8.0f, dt);
    msCurX = idleApproach(msCurX, 0.0f, 12.0f, dt);
    msCurY = idleApproach(msCurY, 0.0f, 12.0f, dt);
    msState = MS_IDLE;
  } else {
    // Smooth organic Perlin-style drift (0.25-0.32 Hz) instead of random jumps
    float tSec = (float)(now % 600000UL) * 0.001f;
    driftX = noise1D(tSec * 0.28f + 3.1f) * 0.55f;
    driftY = noise1D(tSec * 0.22f + 17.7f) * 0.32f;

#if FACE_MOVEMENT_POLISH
    const bool allowIdleSaccade =
        (currentEmotion.load() == EMOTION_IDLE) && !isSpeechPlaying() &&
        !busyProcessing;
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
        msTgtX = dirX * (1.00f + (float)random(0, 160) * 0.01f); // 1.0..2.6 px
        msTgtY = dirY * (0.40f + (float)random(0, 100) * 0.01f); // 0.4..1.4 px
        msState = MS_SNAP;
        msTimerAt = now + 30 + (uint32_t)random(0, 25); // 30-55ms snap
#else
        msTgtX = dirX * (0.65f + (float)random(0, 70) * 0.01f);
        msTgtY = dirY * (0.25f + (float)random(0, 45) * 0.01f);
        msState = MS_SNAP;
        msTimerAt = now + 30 + (uint32_t)random(0, 20); // 30-50ms snap
#endif
      }
      break;
    case MS_SNAP:
      msCurX = idleApproach(msCurX, msTgtX, 55.0f, dt);
      msCurY = idleApproach(msCurY, msTgtY, 55.0f, dt);
      if ((int32_t)(now - msTimerAt) >= 0) {
        msState = MS_HOLD;
#if FACE_MOVEMENT_POLISH
        msTimerAt = now + 70 + (uint32_t)random(0, 110); // 70-180ms fixation hold (100-300ms total)
#else
        msTimerAt = now + 55 + (uint32_t)random(0, 65); // 55-120ms fixation hold
#endif
      }
      break;
    case MS_HOLD:
      if ((int32_t)(now - msTimerAt) >= 0) {
        msState = MS_RETURN;
        msTimerAt = now + 55 + (uint32_t)random(0, 35); // 55-90ms return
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

  // Automatic single-eye micro-winks disabled (activeWinkEnd only fires on explicit cheek touch)
  if (activeWinkEnd.load() != 0 && (int32_t)(now - activeWinkEnd.load()) >= 0) {
    activeWinkEnd = 0;
  }

  if ((int32_t)(now - eyeNextGaze) >= 0) {
    if (currentEmotion != EMOTION_IDLE && currentEmotion != EMOTION_SLEEPING) {
      uint32_t lockUntil = gazeLockUntil.load();
      if (lockUntil != 0 && (int32_t)(lockUntil - now) > 0) {
        FaceStateGuard guard;
        gazeTgtX = (gazeTgtX > 0) ? 8.0f : -8.0f;
        gazeTgtY = 0;
        eyeNextGaze = now + 200;
      } else {
        eyeNextGaze = now + sampleExpMs(1200UL, 1800UL, 5500UL);
        float oldX = gazeTgtX;
        float newX = 0.0f;
        float newY = 0.0f;
        int gMode = random(0, 6);
        if (gMode == 1) {
          newX = -6.0f;
        } else if (gMode == 2) {
          newX = 6.0f;
        } else if (gMode == 3) {
          newY = -3.0f;
        } else if (gMode == 4) {
          newX = -4.0f;
          newY = 2.0f;
        } else if (gMode == 5) {
          newX = 4.0f;
          newY = 2.0f;
        }
        {
          FaceStateGuard guard;
          gazeTgtX = newX;
          gazeTgtY = newY;
        }
        lastGazeShiftAt = now;
        // Big gaze shifts are often accompanied by a blink (respecting refractory)
        if (!eyeBlinking && fabsf(newX - oldX) >= 8.0f &&
            (uint32_t)(now - lastBlinkEndAt) >= BLINK_REFRACTORY_MS &&
            random(0, 100) < 30)
          triggerTouchBlink(now);
      }
    }
  }
}
