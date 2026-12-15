#include "face/FaceIdle.h"
#include "behavior/BoredomBehavior.h"
#include "behavior/HungerEngine.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "face/FaceSkins.h"
#include "face/MoodState.h"
#include "face/NightYawnLogic.h"
#include "face/Noise1D.h"
#include "face/SleepyWakeAnim.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include <math.h>
#include <time.h>

#ifdef IDLE_DEBUG
#define IDLE_LOG(...) Serial.printf(__VA_ARGS__)
#else
#define IDLE_LOG(...) do {} while (0)
#endif

// 64-entry Q8 lookup table of -ln((i + 0.5) / 64) * 256 (mean ~255, zero libm logf)
static const uint16_t EXP_Q8_LUT[64] PROGMEM = {
    1242, 961, 830, 744, 680, 628, 585, 549, 517, 488, 463, 439, 418,
    398,  380, 363, 347, 332, 318, 304, 291, 279, 268, 256, 246, 236,
    226,  216, 207, 198, 190, 181, 173, 166, 158, 151, 144, 137, 130,
    124,  117, 111, 105, 99,  93,  87,  82,  76,  71,  66,  61,  56,
    51,   46,  41,  36,  32,  27,  23,  19,  14,  10,  6,   2};

static uint32_t sampleExpMs(uint32_t minMs, uint32_t meanExtraMs,
                            uint32_t maxMs) {
  uint8_t idx = (uint8_t)random(0, 64);
  uint16_t q8 = pgm_read_word(&EXP_Q8_LUT[idx]);
  uint32_t ms = minMs + (((uint32_t)meanExtraMs * (uint32_t)q8) >> 8);
  return (ms > maxMs) ? maxMs : ms;
}

static inline float idleApproach(float cur, float tgt, float rate, float dt) {
  if (fabsf(tgt - cur) < 1e-4f)
    return tgt;
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
}

static inline bool getCachedLocalTm(struct tm &outTm) {
  static time_t s_lastSec = 0;
  static struct tm s_cachedTm = {};
  static bool s_hasCached = false;
  time_t nowT = time(nullptr);
  if (nowT <= 0)
    return false;
  if (!s_hasCached || nowT != s_lastSec) {
    localtime_r(&nowT, &s_cachedTm);
    if (s_cachedTm.tm_year <= (2016 - 1900))
      return false;
    s_lastSec = nowT;
    s_hasCached = true;
  }
  outTm = s_cachedTm;
  return true;
}


float eyeOpenAmt = 1.0f;
float eyeOpenAmtL = 1.0f;
float eyeOpenAmtR = 1.0f;
bool eyeBlinking = false;
static uint32_t eyeBlinkT0 = 0;
static uint32_t eyeNextBlink = 0;
static uint32_t eyeNextGaze = 0;
static bool eyeDoubleBlinkPending = false;
static uint32_t lastBlinkEndAt = 0;
static uint32_t lastGazeShiftAt = 0;
static uint8_t blinkLagMs = 10;
static bool blinkLagRight = true;
static uint32_t s_lastEyeAnimAt = 0;
static const uint32_t BLINK_REFRACTORY_MS = 350UL;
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

float idleSighY = 0.0f;
float idleSighLid = 0.0f;
static uint32_t nextDeskSighAt = 0;
static uint32_t deskSighStartAt = 0;
static const uint32_t SIGH_DURATION = 2600; // 2.6s complete sigh cycle

float idleYawnMouth = 0.0f;
float idleYawnLid = 0.0f;
float idleSleepyDroop = 0.0f;
static uint32_t nextIdleYawnAt = 0;
static uint32_t idleYawnStartAt = 0;
static const uint32_t YAWN_DURATION = 2400; // 2.4s cute idle yawn
#if FACE_NIGHT_YAWN
static uint32_t nextNightYawnAt = 0;
static uint32_t nightYawnStartAt = 0;
static bool s_nightYawnSoundPlayed = false;
static bool s_nightYawnBlinkTriggered = false;
static float s_nightYawnTiltDir = 1.0f;
#endif

std::atomic<uint8_t> idleCameoType{CAMEO_NONE};
std::atomic<uint32_t> idleCameoStartAt{0};
float idleCameoWeight = 0.0f;
static float s_rawCameoWeight = 0.0f;
static uint32_t nextIdleCameoAt = 0;
static uint8_t s_lastAutonomousCameo = CAMEO_NONE;

uint32_t getIdleCameoDurationMs(IdleCameoType t) {
  switch (t) {
  case CAMEO_CHAI:
    return 7500UL;
  case CAMEO_COOKIE:
    return 7200UL;
  case CAMEO_SNEEZE:
    return 4200UL;
  case CAMEO_BUBBLE:
    return 6400UL;
  case CAMEO_BOOK:
    return 8000UL;
  case CAMEO_LOFI:
    return 8500UL;
  case CAMEO_STRETCH:
    return 4500UL;
  case CAMEO_WHISTLE:
    return 4800UL;
  default:
    return 0;
  }
}

static bool emotionSuppressesBlink(Emotion e) {
  return e == EMOTION_SLEEPING || e == EMOTION_DEAD || e == EMOTION_COOL ||
         e == EMOTION_DIZZY || e == EMOTION_LAUGHING || e == EMOTION_HEARTS || e == EMOTION_WINK ||
         e == EMOTION_CRYING || e == EMOTION_SINGING ||
         (e == EMOTION_PETTED &&
          (petMood == PET_LOVE || petMood == PET_GIGGLE ||
           petMood == PET_KISS || petMood == PET_PLAYFUL));
}

static float rawSighY = 0.0f;
static float rawSighLid = 0.0f;
static float rawYawnMouth = 0.0f;
static float rawYawnLid = 0.0f;
static float rawSleepyDroop = 0.0f;
static float rawSleepyGate = 0.0f;
static float s_idleEffectWeight = 0.0f;
static uint32_t s_lastVarietyAt = 0;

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

static void startBlinkCycle(uint32_t now) {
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
      bool midWordSpeech = (isSpeechPlaying() && getSpeechAmplitude() >= 0.025f);
#if FACE_NIGHT_YAWN
      bool nightYawnBusy = (nightYawnStartAt != 0);
#else
      bool nightYawnBusy = false;
#endif
      if (idleYawnStartAt != 0 || nightYawnBusy || inRefractory ||
          rightAfterGaze || midWordSpeech) {
        // Yield to active yawn/refractory/word-speaking window instead of colliding
        eyeNextBlink = now + (midWordSpeech ? 120UL : 180UL);
      } else {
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

struct IdleMoodEntry {
  Emotion emotion;
  const char *name;
  uint8_t baseWeight;
};

static const IdleMoodEntry IDLE_MOOD_POOL[] = {
    {EMOTION_CURIOUS, "curious", 20},
    {EMOTION_HAPPY, "happy", 20},
    {EMOTION_CUTE, "cute", 18},
    {EMOTION_PROUD, "proud", 14},
    {EMOTION_SMUG, "smug", 12},
    {EMOTION_SUSPICIOUS, "suspicious", 10},
    {EMOTION_BORED, "bored", 10},
};
static const int IDLE_MOOD_POOL_COUNT =
    (int)(sizeof(IDLE_MOOD_POOL) / sizeof(IDLE_MOOD_POOL[0]));

static uint32_t idleSqueezeEnd = 0;
static uint32_t nextIdleSqueezeAt = 0;
static uint32_t nextIdleMoodAt = 0;
static Emotion s_recentMoodRing[3] = {(Emotion)-1, (Emotion)-1, (Emotion)-1};
static uint8_t s_recentMoodHead = 0;
static bool s_triggeringIdleMood = false;

static bool isRecentIdleMood(Emotion e) {
  return s_recentMoodRing[0] == e || s_recentMoodRing[1] == e ||
         s_recentMoodRing[2] == e;
}

static int pickWeightedIdleMood() {
  bool isDay = false;
  bool isNight = false;
  if (timeSynced) {
    struct tm ti;
    if (getCachedLocalTm(ti)) {
      int h = ti.tm_hour;
      isDay = (h >= 7 && h < 19);
      isNight = (h >= 20 || h < 6);
    }
  }
  float boredom = getBoredomNormalized();
  uint16_t weights[IDLE_MOOD_POOL_COUNT];
  uint32_t totalW = 0;

  for (int i = 0; i < IDLE_MOOD_POOL_COUNT; i++) {
    Emotion em = IDLE_MOOD_POOL[i].emotion;
    if (isRecentIdleMood(em)) {
      weights[i] = 0;
      continue;
    }
    uint32_t w = IDLE_MOOD_POOL[i].baseWeight;
    if (isDay) {
      if (em == EMOTION_CURIOUS || em == EMOTION_PROUD || em == EMOTION_HAPPY)
        w = (w * 3U) / 2U;
      else if (em == EMOTION_BORED)
        w = w / 2U;
    } else if (isNight) {
      if (em == EMOTION_BORED || em == EMOTION_CUTE)
        w = (w * 8U) / 5U;
      else if (em == EMOTION_PROUD)
        w = w / 2U;
    }
    if (em == EMOTION_BORED && boredom > 0.35f) {
      w += 6U;
    }
    if (w == 0)
      w = 1;
    weights[i] = (uint16_t)w;
    totalW += w;
  }

  if (totalW == 0)
    return (int)random(0, IDLE_MOOD_POOL_COUNT);

  uint32_t pick = (uint32_t)random(0, (long)totalW);
  uint32_t acc = 0;
  for (int i = 0; i < IDLE_MOOD_POOL_COUNT; i++) {
    acc += weights[i];
    if (pick < acc)
      return i;
  }
  return IDLE_MOOD_POOL_COUNT - 1;
}

bool isTriggeringIdleMood() { return s_triggeringIdleMood; }

void resetIdleMoodTimer() { nextIdleMoodAt = 0; }

bool triggerIdleCameo(IdleCameoType type, bool withSound) {
  if (type <= CAMEO_NONE || type >= CAMEO_COUNT)
    return false;
  if (manualSleep || inCircadianSleep || isKiwiAngry())
    return false;
  uint32_t now = millis();
  if (now == 0)
    now = 1;
  showClockScreen = false;
  showWeatherScreen = false;
  showEmailScreen = false;
  idleSqueezeEnd = 0;
  deskSighStartAt = 0;
  idleYawnStartAt = 0;
  returnIdleAt = 0;
  emotionAutoReturnAt = 0;
  setEmotion(EMOTION_IDLE);
  {
    FaceStateGuard g;
    faceTgt.lidIn = 0;
    faceTgt.lidOut = 0;
    faceTgt.lidInR = 0;
    faceTgt.lidOutR = 0;
    faceTgt.hR = 1.0f;
    faceTgt.headTilt = 0.0f;
    if (type == CAMEO_CHAI || type == CAMEO_COOKIE) {
      gazeTgtX = 4.2f;
      gazeTgtY = 2.6f;
    } else if (type == CAMEO_BOOK || type == CAMEO_BUBBLE) {
      gazeTgtX = 0.0f;
      gazeTgtY = 3.2f;
    } else {
      gazeTgtX = 0.0f;
      gazeTgtY = 0.0f;
    }
  }
  idleCameoType.store((uint8_t)type);
  idleCameoStartAt.store(now);
  s_rawCameoWeight = 1.0f;
  s_idleEffectWeight = fmaxf(s_idleEffectWeight, 0.65f);
  idleCameoWeight = fmaxf(idleCameoWeight, 0.65f);
  nextIdleCameoAt = now + sampleExpMs(65000UL, 50000UL, 160000UL);
  if (withSound) {
    switch (type) {
    case CAMEO_CHAI:
      soundChaiSip();
      break;
    case CAMEO_COOKIE:
      soundCookieMunch();
      break;
    case CAMEO_SNEEZE:
      soundSneeze();
      break;
    case CAMEO_BUBBLE:
      soundBubblePop();
      break;
    case CAMEO_BOOK:
      soundBookPage();
      break;
    case CAMEO_LOFI:
      soundLofiVibe();
      break;
    case CAMEO_STRETCH:
      soundStretch();
      break;
    case CAMEO_WHISTLE:
      soundWhistle();
      break;
    default:
      break;
    }
  }
  return true;
}

bool triggerChaiSipScene(bool withSound) {
  return triggerIdleCameo(CAMEO_CHAI, withSound);
}

bool tryTriggerCameoByName(const String &name, bool withSound) {
  String s = name;
  s.trim();
  s.toLowerCase();
  if (s == "chai" || s == "tea" || s == "coffee" || s == "sip")
    return triggerIdleCameo(CAMEO_CHAI, withSound);
  if (s == "cookie" || s == "biscuit" || s == "snack" || s == "munch")
    return triggerIdleCameo(CAMEO_COOKIE, withSound);
  if (s == "sneeze" || s == "achoo" || s == "chhink")
    return triggerIdleCameo(CAMEO_SNEEZE, withSound);
  if (s == "bubble" || s == "bubblegum" || s == "pop")
    return triggerIdleCameo(CAMEO_BUBBLE, withSound);
  if (s == "book" || s == "read" || s == "study" || s == "coding")
    return triggerIdleCameo(CAMEO_BOOK, withSound);
  if (s == "lofi" || s == "lo-fi" || s == "headphone" || s == "headphones" ||
      s == "chill")
    return triggerIdleCameo(CAMEO_LOFI, withSound);
  if (s == "stretch" || s == "angdai" || s == "yoga")
    return triggerIdleCameo(CAMEO_STRETCH, withSound);
  if (s == "whistle" || s == "wisil" || s == "siti" || s == "seeti")
    return triggerIdleCameo(CAMEO_WHISTLE, withSound);
  return false;
}

void updateIdleVariety() {
  uint32_t now = millis();
  float dt = (s_lastVarietyAt == 0) ? 0.033f
                                    : (float)(now - s_lastVarietyAt) / 1000.0f;
  s_lastVarietyAt = now;
  if (dt < 0.001f) dt = 0.001f;
  if (dt > 0.1f) dt = 0.1f;

  uint32_t infoUntil = bootInfoUntil.load();
  bool bootBlocking = (infoUntil != 0 && (int32_t)(now - infoUntil) < 0);
  uint32_t cameoStarted = idleCameoStartAt.load();
  bool toneOkDuringCameo = (cameoStarted != 0) || !isTonePlaying();
  bool cameoDuringBusy =
      (cameoStarted != 0) && (idleCameoType.load() == CAMEO_COOKIE);
  bool allowIdle = (currentEmotion == EMOTION_IDLE) &&
                   (!busyProcessing || cameoDuringBusy) &&
                   !manualSleep && !inCircadianSleep && !showWeatherScreen &&
                   !showClockScreen && !showEmailScreen &&
                   !showReminderScreen && !isSpeechPlaying() &&
                   toneOkDuringCameo && !bootBlocking;

  if (!allowIdle) {
    // Smooth 0.2s blend-out when speech, interaction, or screen interrupts idle
    s_idleEffectWeight = idleApproach(s_idleEffectWeight, 0.0f, 15.0f, dt);
    if (s_idleEffectWeight < 0.02f) {
      s_idleEffectWeight = 0.0f;
      idleSqueezeEnd = 0;
      deskSighStartAt = 0;
      idleYawnStartAt = 0;
#if FACE_NIGHT_YAWN
      nightYawnStartAt = 0;
      s_nightYawnSoundPlayed = false;
      s_nightYawnBlinkTriggered = false;
#endif
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
      rawSighY = rawSighLid = 0.0f;
      rawYawnMouth = rawYawnLid = 0.0f;
      rawSleepyDroop = 0.0f;
      s_rawCameoWeight = 0.0f;
    }
    idleSighY = rawSighY * s_idleEffectWeight;
    idleSighLid = rawSighLid * s_idleEffectWeight;
    idleYawnMouth = rawYawnMouth * s_idleEffectWeight;
    idleYawnLid = rawYawnLid * s_idleEffectWeight;
    idleSleepyDroop = rawSleepyDroop * s_idleEffectWeight;
    idleCameoWeight = s_rawCameoWeight * s_idleEffectWeight;
    return;
  }

  s_idleEffectWeight = idleApproach(s_idleEffectWeight, 1.0f, 8.0f, dt);
  bool redMot = reducedMotionEnabled.load();

  // Gradual 30-min (1800s) night droop ramp + 10-min active-user suppression
  float timeRamp = 0.0f;
  if (timeSynced) {
    struct tm ti;
    if (getCachedLocalTm(ti)) {
      int32_t secOfDay = (int32_t)ti.tm_hour * 3600 +
                         (int32_t)ti.tm_min * 60 + (int32_t)ti.tm_sec;
      // Ramp in 20:30..21:00 (1800s), hold overnight, ease out 06:00..06:30
      if (secOfDay >= 73800 && secOfDay < 75600) {
        timeRamp = (float)(secOfDay - 73800) / 1800.0f;
      } else if (secOfDay >= 75600 || secOfDay < 21600) {
        timeRamp = 1.0f;
      } else if (secOfDay >= 21600 && secOfDay < 23400) {
        timeRamp = 1.0f - (float)(secOfDay - 21600) / 1800.0f;
      }
      if (circadianSleepEnabled) {
        int32_t bedSec = (int32_t)circadianSleepStart * 3600 +
                         (int32_t)circadianSleepStartMin * 60;
        int32_t preStart = bedSec - 1800;
        if (preStart < 0)
          preStart += 86400;
        int32_t intoPre = (secOfDay - preStart + 86400) % 86400;
        if (intoPre >= 0 && intoPre < 1800) {
          float circRamp = (float)intoPre / 1800.0f;
          if (circRamp > timeRamp)
            timeRamp = circRamp;
        }
      }
    }
  }
  uint32_t quietMs = (uint32_t)(now - lastUserInteractionAt);
  float gateTarget = (quietMs >= 600000UL) ? 1.0f : 0.0f; // Wait >= 10 min after last interaction
  rawSleepyGate = idleApproach(rawSleepyGate, gateTarget,
                               (gateTarget > 0.5f) ? 0.15f : 6.0f, dt);
  rawSleepyDroop = 2.5f * timeRamp * rawSleepyGate;

  // 1. Natural eye squeeze / squint (soft organic eyelid contraction)
  if (idleSqueezeEnd > 0 && (int32_t)(now - idleSqueezeEnd) >= 0) {
    {
      FaceStateGuard g;
      faceTgt.lidIn = 0;
      faceTgt.lidOut = 0;
      faceTgt.lidInR = 0;
      faceTgt.lidOutR = 0;
      faceTgt.hR = 1.0f;
      faceTgt.headTilt = 0.0f;
    }
    idleSqueezeEnd = 0;
    nextIdleSqueezeAt = now + sampleExpMs(3500UL, 4000UL, 12000UL);
  }

  if (nextIdleSqueezeAt == 0) {
    nextIdleSqueezeAt = now + sampleExpMs(2500UL, 3000UL, 9000UL);
  } else if ((int32_t)(now - nextIdleSqueezeAt) >= 0 && idleSqueezeEnd == 0 &&
             idleYawnStartAt == 0 && deskSighStartAt == 0 &&
             idleCameoStartAt.load() == 0) {
    int sqType = redMot ? 0 : random(0, 4);
    float tiltRand = (random(0, 2) == 0) ? -2.0f : 2.0f;
    {
      FaceStateGuard g;
      if (sqType == 0) {
        faceTgt.lidIn = 5.0f;
        faceTgt.lidOut = 5.0f;
        faceTgt.lidInR = 5.0f;
        faceTgt.lidOutR = 5.0f;
      } else if (sqType == 1) {
        faceTgt.lidIn = 3.5f;
        faceTgt.lidOut = 3.5f;
        faceTgt.lidInR = 3.5f;
        faceTgt.lidOutR = 3.5f;
        faceTgt.headTilt = -1.5f;
      } else if (sqType == 2) {
        faceTgt.lidIn = 3.0f;
        faceTgt.lidOut = 3.0f;
        faceTgt.lidInR = 3.0f;
        faceTgt.lidOutR = 3.0f;
        faceTgt.headTilt = 1.5f;
      } else {
        faceTgt.headTilt = tiltRand;
      }
    }
    uint32_t dur = 450 + random(0, 450);
    idleSqueezeEnd = now + dur;
    if (idleSqueezeEnd == 0)
      idleSqueezeEnd = 1;
    nextIdleSqueezeAt = idleSqueezeEnd + sampleExpMs(4000UL, 5000UL, 14000UL);
    if (nextIdleSqueezeAt == 0)
      nextIdleSqueezeAt = 1;
  }

  // 2. Smart Weighted Idle Mood Rotation (with 3-slot ring cooldown + Day/Night bias)
  if (nextIdleMoodAt == 0) {
    nextIdleMoodAt = now + sampleExpMs(16000UL, 14000UL, 40000UL);
  } else if ((int32_t)(now - nextIdleMoodAt) >= 0 && !eyeBlinking &&
             idleSqueezeEnd == 0 && deskSighStartAt == 0 &&
             idleYawnStartAt == 0 && idleCameoStartAt.load() == 0) {
    int idx = pickWeightedIdleMood();
    s_recentMoodRing[s_recentMoodHead] = IDLE_MOOD_POOL[idx].emotion;
    s_recentMoodHead = (s_recentMoodHead + 1) % 3;

    uint32_t dur = (uint32_t)random(3000, 5001);
    nextIdleMoodAt = now + sampleExpMs(18000UL, 18000UL, 50000UL);

    float intensity = 0.70f + (float)random(0, 31) * 0.01f;
    s_triggeringIdleMood = true;
    setEmotionWithIntensity(IDLE_MOOD_POOL[idx].emotion, intensity);
    s_triggeringIdleMood = false;
    emotionAutoReturnAt = now + dur;

    IDLE_LOG("[IDLE] mood=%s dur=%lu boredom=%.2f\n",
             IDLE_MOOD_POOL[idx].name, (unsigned long)dur,
             getBoredomNormalized());
    return;
  }

  // 3. Natural eye gaze shifts
  if ((int32_t)(now - nextIdleLookAt) >= 0 && idleCameoStartAt.load() == 0) {
    float oldX = gazeTgtX;
    float newX = 0.0f;
    float newY = 0.0f;
    int gRoll = random(0, 100);
    if (gRoll < 42) {
      newX = 0.0f;
      newY = 0.0f;
      nextIdleLookAt = now + sampleExpMs(1200UL, 1600UL, 4800UL);
    } else if (gRoll < 62) {
      newX = -7.0f;
      newY = (random(0, 3) == 0) ? -2.0f : 0.0f;
      nextIdleLookAt = now + sampleExpMs(1000UL, 1200UL, 3800UL);
    } else if (gRoll < 82) {
      newX = 7.0f;
      newY = (random(0, 3) == 0) ? -2.0f : 0.0f;
      nextIdleLookAt = now + sampleExpMs(1000UL, 1200UL, 3800UL);
    } else if (gRoll < 91) {
      newX = (float)random(-4, 5);
      newY = -4.5f;
      nextIdleLookAt = now + sampleExpMs(900UL, 1100UL, 3200UL);
    } else {
      newX = (float)random(-2, 3);
      newY = 3.5f;
      nextIdleLookAt = now + sampleExpMs(900UL, 1100UL, 3200UL);
    }
    {
      FaceStateGuard g;
      gazeTgtX = newX;
      gazeTgtY = newY;
    }
    lastGazeShiftAt = now;
    // Large gaze jumps are often masked by a quick blink (respecting refractory)
    if (!eyeBlinking && fabsf(newX - oldX) >= 9.0f &&
        (uint32_t)(now - lastBlinkEndAt) >= BLINK_REFRACTORY_MS &&
        random(0, 100) < 35)
      triggerTouchBlink(now);
  }

  // 4. Organic Desk Sigh Cycle (disabled in Reduced Motion)
  if (redMot) {
    deskSighStartAt = 0;
    rawSighY = 0.0f;
    rawSighLid = 0.0f;
  } else {
    if (nextDeskSighAt == 0) {
      nextDeskSighAt = now + sampleExpMs(12000UL, 10000UL, 30000UL);
    }
    if (deskSighStartAt == 0 && (int32_t)(now - nextDeskSighAt) >= 0 &&
        !eyeBlinking && idleSqueezeEnd == 0 && idleYawnStartAt == 0 &&
        idleCameoStartAt.load() == 0
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0
#endif
    ) {
      deskSighStartAt = now ? now : 1;
      uint32_t sighMean = (getBoredomNormalized() > 0.35f) ? 8000UL : 12000UL;
      nextDeskSighAt = now + sampleExpMs(14000UL, sighMean, 34000UL);
      if (nextDeskSighAt == 0)
        nextDeskSighAt = 1;
    }

    if (deskSighStartAt > 0) {
      uint32_t st = now - deskSighStartAt;
      if (st < SIGH_DURATION) {
        float sp = (float)st / (float)SIGH_DURATION;
        if (sp < 0.38f) {
          float inP = sp / 0.38f;
          float easeIn = sinf(inP * 1.5707963f);
          rawSighY = -1.2f * easeIn;
          rawSighLid = -1.0f * easeIn;
        } else if (sp < 0.82f) {
          float exP = (sp - 0.38f) / 0.44f;
          float easeEx = 0.5f - 0.5f * cosf(exP * 3.1415927f);
          rawSighY = -1.2f + 2.6f * easeEx;
          rawSighLid = -1.0f + 3.8f * easeEx;
        } else {
          float retP = (sp - 0.82f) / 0.18f;
          rawSighY = 1.4f * (1.0f - retP);
          rawSighLid = 2.8f * (1.0f - retP);
        }
      } else {
        deskSighStartAt = 0;
        rawSighY = 0.0f;
        rawSighLid = 0.0f;
      }
    } else {
      rawSighY = 0.0f;
      rawSighLid = 0.0f;
    }
  }

  // 5. Cute Idle Yawn Cycle (disabled in Reduced Motion)
  if (redMot) {
    idleYawnStartAt = 0;
    rawYawnMouth = 0.0f;
    rawYawnLid = 0.0f;
  } else {
    if (nextIdleYawnAt == 0) {
      nextIdleYawnAt = now + sampleExpMs(28000UL, 22000UL, 70000UL);
      if (nextIdleYawnAt == 0)
        nextIdleYawnAt = 1;
    }
    if (idleYawnStartAt == 0 && (int32_t)(now - nextIdleYawnAt) >= 0 &&
        !eyeBlinking && idleSqueezeEnd == 0 && deskSighStartAt == 0 &&
        idleCameoStartAt.load() == 0
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0
#endif
    ) {
      idleYawnStartAt = now ? now : 1;
      nextIdleYawnAt = now + sampleExpMs(36000UL, 25000UL, 80000UL);
      if (nextIdleYawnAt == 0)
        nextIdleYawnAt = 1;
      FaceStateGuard g;
      gazeTgtX = 0.0f;
      gazeTgtY = -1.5f;
    }
    if (idleYawnStartAt > 0) {
      uint32_t yt = now - idleYawnStartAt;
      if (yt < YAWN_DURATION) {
        float yp = (float)yt / (float)YAWN_DURATION;
        if (yp < 0.30f) {
          float k = sinf((yp / 0.30f) * 1.5707963f);
          rawYawnMouth = k;
          rawYawnLid = 10.0f * k;
        } else if (yp < 0.68f) {
          rawYawnMouth = 1.0f;
          rawYawnLid = 10.0f;
        } else {
          float k = 1.0f - (yp - 0.68f) / 0.32f;
          rawYawnMouth = k;
          rawYawnLid = 10.0f * k;
        }
      } else {
        idleYawnStartAt = 0;
        rawYawnMouth = 0.0f;
        rawYawnLid = 0.0f;
      }
    } else {
      rawYawnMouth = 0.0f;
      rawYawnLid = 0.0f;
    }
  }

#if FACE_NIGHT_YAWN
  // 5b. Night-time Human-like Yawn (21:00..05:59 local time when synced)
  if (nightYawnStartAt > 0) {
    uint32_t yt = now - nightYawnStartAt;
    NightYawnFrame ny = evaluateNightYawnPhase(yt, NIGHT_YAWN_DURATION_MS,
                                               s_nightYawnTiltDir);
    if (ny.active) {
      if (!s_nightYawnSoundPlayed && yt >= NIGHT_YAWN_SOUND_DELAY_MS) {
        s_nightYawnSoundPlayed = true;
        if (yawnSound && !isSpeechPlaying() && !busyProcessing &&
            !startRecording) {
          soundYawn();
        }
      }
      if (!redMot) {
        rawYawnMouth = ny.mouthOpen;
        rawYawnLid = ny.lidSquint * NIGHT_YAWN_LID_BASE;
        {
          FaceStateGuard g;
          faceTgt.headTilt = ny.tiltDeg * 0.5f;
        }
        if (!s_nightYawnBlinkTriggered && yt >= 2200UL) {
          s_nightYawnBlinkTriggered = true;
          if (!eyeBlinking && !emotionSuppressesBlink(currentEmotion)) {
            startBlinkCycle(now);
          }
        }
      }
    } else {
      nightYawnStartAt = 0;
      s_nightYawnSoundPlayed = false;
      s_nightYawnBlinkTriggered = false;
      rawYawnMouth = 0.0f;
      rawYawnLid = 0.0f;
      if (!redMot && idleSqueezeEnd == 0) {
        FaceStateGuard g;
        faceTgt.headTilt = 0.0f;
      }
    }
  } else {
    struct tm ti;
    bool isNight = timeSynced && getCachedLocalTm(ti) &&
                   isNightYawnHour(true, ti.tm_hour, NIGHT_YAWN_START_HOUR,
                                   NIGHT_YAWN_END_HOUR);
    if (!isNight) {
      nextNightYawnAt = 0;
    } else {
      if (nextNightYawnAt == 0) {
        nextNightYawnAt =
            now + nightYawnSampleGapMs(NIGHT_YAWN_MIN_GAP_MS,
                                       NIGHT_YAWN_MEAN_GAP_MS,
                                       NIGHT_YAWN_MAX_GAP_MS,
                                       (uint8_t)random(0, 64));
        if (nextNightYawnAt == 0)
          nextNightYawnAt = 1;
      }
      if ((int32_t)(now - nextNightYawnAt) >= 0) {
        bool blocked = eyeBlinking || (deskSighStartAt != 0) ||
                       (idleYawnStartAt != 0) ||
                       (idleCameoStartAt.load() != 0) ||
                       (idleSqueezeEnd != 0) || sleepyWakeIsActive() ||
                       sleepyFallAsleepIsActive() || inCircadianSleep ||
                       manualSleep || busyProcessing || isSpeechPlaying() ||
                       startRecording || isRobotTimerRinging() ||
                       isReminderRinging();
        if (blocked) {
          nextNightYawnAt = now + NIGHT_YAWN_RETRY_MS;
          if (nextNightYawnAt == 0)
            nextNightYawnAt = 1;
        } else {
          nightYawnStartAt = now ? now : 1;
          s_nightYawnSoundPlayed = false;
          s_nightYawnBlinkTriggered = false;
          s_nightYawnTiltDir = (random(0, 2) == 0) ? -1.0f : 1.0f;
          nextNightYawnAt =
              now + nightYawnSampleGapMs(NIGHT_YAWN_MIN_GAP_MS,
                                         NIGHT_YAWN_MEAN_GAP_MS,
                                         NIGHT_YAWN_MAX_GAP_MS,
                                         (uint8_t)random(0, 64));
          if (nextNightYawnAt == 0)
            nextNightYawnAt = 1;
        }
      }
    }
  }
#endif

  // 6. Living-Pet Idle Cameo Rotation (Chai, Cookie, Sneeze, Bubble, Book, Lo-Fi, Stretch)
  if (redMot || isKiwiAngry() || isKiwiHungry()) {
    idleCameoStartAt.store(0);
    idleCameoType.store(CAMEO_NONE);
    s_rawCameoWeight = 0.0f;
  } else {
    if (nextIdleCameoAt == 0) {
      nextIdleCameoAt = now + sampleExpMs(38000UL, 32000UL, 90000UL);
      if (nextIdleCameoAt == 0)
        nextIdleCameoAt = 1;
    }
    uint32_t cameoT0 = idleCameoStartAt.load();
    if (cameoT0 == 0 && (int32_t)(now - nextIdleCameoAt) >= 0 && !eyeBlinking &&
        idleSqueezeEnd == 0 && deskSighStartAt == 0 && idleYawnStartAt == 0
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0
#endif
    ) {
      uint8_t nextT = (uint8_t)random((int)CAMEO_CHAI, (int)CAMEO_COUNT);
      if ((CAMEO_COUNT - 1) > 1 && nextT == s_lastAutonomousCameo) {
        nextT = (uint8_t)(CAMEO_CHAI +
                          ((nextT - CAMEO_CHAI + 1 +
                            random(0, (int)CAMEO_COUNT - 2)) %
                           ((int)CAMEO_COUNT - 1)));
      }
      s_lastAutonomousCameo = nextT;
      idleCameoType.store(nextT);
      idleCameoStartAt.store(now ? now : 1);
      nextIdleCameoAt = now + sampleExpMs(55000UL, 45000UL, 140000UL);
      if (nextIdleCameoAt == 0)
        nextIdleCameoAt = 1;
    }
    cameoT0 = idleCameoStartAt.load();
    IdleCameoType curType = (IdleCameoType)idleCameoType.load();
    uint32_t dur = getIdleCameoDurationMs(curType);
    if (cameoT0 != 0 && dur > 0) {
      uint32_t elapsed = (uint32_t)(now - cameoT0);
      if (elapsed < dur) {
        s_rawCameoWeight = 1.0f;
      } else {
        idleCameoStartAt.store(0);
        idleCameoType.store(CAMEO_NONE);
        s_rawCameoWeight = 0.0f;
        FaceStateGuard g;
        gazeTgtX = 0.0f;
        gazeTgtY = 0.0f;
      }
    } else {
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
      s_rawCameoWeight = 0.0f;
    }
  }

  idleSighY = rawSighY * s_idleEffectWeight;
  idleSighLid = rawSighLid * s_idleEffectWeight;
  idleYawnMouth = rawYawnMouth * s_idleEffectWeight;
  idleYawnLid = rawYawnLid * s_idleEffectWeight;
  idleSleepyDroop = rawSleepyDroop * s_idleEffectWeight;
  idleCameoWeight = s_rawCameoWeight * s_idleEffectWeight;
}