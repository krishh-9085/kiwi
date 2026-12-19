#include "face/emotions/MoodState.h"
#include "config/BehaviorConfig.h"
#include "face/core/SpringValue.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ARDUINO
#include <Arduino.h>
#include <Preferences.h>
#include <time.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
static portMUX_TYPE s_moodMux = portMUX_INITIALIZER_UNLOCKED;
#define MOOD_LOCK() portENTER_CRITICAL(&s_moodMux)
#define MOOD_UNLOCK() portEXIT_CRITICAL(&s_moodMux)
#else
#define MOOD_LOCK() ((void)0)
#define MOOD_UNLOCK() ((void)0)
#endif

static inline float clampfLocal(float v, float lo, float hi) {
  if (!isfinite(v))
    return (lo < 0.0f && hi > 0.0f) ? 0.0f : lo;
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline float clampfFallback(float v, float lo, float hi,
                                   float fallback) {
  if (!isfinite(v))
    return fallback;
  return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static inline float clamp01(float v) { return clampfLocal(v, 0.0f, 1.0f); }

static float s_baselineValence = MOOD_NEUTRAL_VALENCE;

void Mood::clamp() {
  valence = clampfFallback(valence, -1.0f, 1.0f, s_baselineValence);
  arousal = clampfFallback(arousal, 0.0f, 1.0f, MOOD_NEUTRAL_AROUSAL);
}

const char *moodBucketName(MoodBucket b) {
  switch (b) {
  case MOOD_CALM:
    return "calm";
  case MOOD_HAPPY:
    return "happy";
  case MOOD_EXCITED:
    return "excited";
  case MOOD_SAD:
    return "sad";
  case MOOD_ANGRY:
    return "angry";
  default:
    return "calm";
  }
}

Mood moodForEmotion(Emotion e, float intensity) {
  float k = clamp01(intensity);
  Mood base{MOOD_NEUTRAL_VALENCE, MOOD_NEUTRAL_AROUSAL};

  switch (e) {
  case EMOTION_IDLE:
  case EMOTION_LISTENING:
    base = {0.05f, 0.35f};
    break;
  case EMOTION_THINKING:
    base = {0.0f, 0.45f};
    break;
  case EMOTION_SPEAKING:
    base = {0.15f, 0.50f};
    break;
  case EMOTION_HAPPY:
    base = {0.70f, 0.55f};
    break;
  case EMOTION_EXCITED:
    base = {0.85f, 0.88f};
    break;
  case EMOTION_LAUGHING:
    base = {0.90f, 0.82f};
    break;
  case EMOTION_PARTY:
    base = {0.95f, 0.95f};
    break;
  case EMOTION_CUTE:
    base = {0.75f, 0.48f};
    break;
  case EMOTION_WHISPER:
    base = {0.25f, 0.22f};
    break;
  case EMOTION_CALM:
    base = {0.52f, 0.12f};
    break;
  case EMOTION_TIRED:
    base = {-0.28f, 0.08f};
    break;
  case EMOTION_SHY:
    base = {0.42f, 0.36f};
    break;
  case EMOTION_CARING:
    base = {0.80f, 0.35f};
    break;
  case EMOTION_HEARTS:
  case EMOTION_PETTED:
    base = {0.88f, 0.62f};
    break;
  case EMOTION_WINK:
  case EMOTION_SMUG:
  case EMOTION_PROUD:
  case EMOTION_COOL:
    base = {0.55f, 0.52f};
    break;
  case EMOTION_SINGING:
    base = {0.72f, 0.68f};
    break;
  case EMOTION_CURIOUS:
    base = {0.30f, 0.60f};
    break;
  case EMOTION_SURPRISED:
    base = {0.20f, 0.90f};
    break;
  case EMOTION_CONFUSED:
    base = {-0.18f, 0.48f};
    break;
  case EMOTION_BORED:
    base = {-0.22f, 0.15f};
    break;
  case EMOTION_SLEEPING:
    base = {0.05f, 0.05f};
    break;
  case EMOTION_SAD:
    base = {-0.72f, 0.22f};
    break;
  case EMOTION_CRYING:
    base = {-0.92f, 0.35f};
    break;
  case EMOTION_NERVOUS:
    base = {-0.40f, 0.68f};
    break;
  case EMOTION_SCARED:
    base = {-0.65f, 0.88f};
    break;
  case EMOTION_SUSPICIOUS:
    base = {-0.35f, 0.52f};
    break;
  case EMOTION_ANGRY:
    base = {-0.85f, 0.82f};
    break;
  case EMOTION_EVIL:
    base = {-0.60f, 0.72f};
    break;
  case EMOTION_ERROR:
  case EMOTION_DIZZY:
  case EMOTION_DEAD:
    base = {-0.55f, 0.40f};
    break;
  default:
    base = {MOOD_NEUTRAL_VALENCE, MOOD_NEUTRAL_AROUSAL};
    break;
  }

  Mood out;
  out.valence = MOOD_NEUTRAL_VALENCE + (base.valence - MOOD_NEUTRAL_VALENCE) * k;
  out.arousal = MOOD_NEUTRAL_AROUSAL + (base.arousal - MOOD_NEUTRAL_AROUSAL) * k;
  out.clamp();
  return out;
}

float computeMoodBucketScore(MoodBucket bucket, const Mood &m) {
  Mood clamped = m;
  clamped.clamp();
  float v = clamped.valence;
  float a = clamped.arousal;

  switch (bucket) {
  case MOOD_EXCITED:
    if (v <= 0.0f)
      return 0.0f;
    return clamp01(0.45f * clamp01(v / 0.85f) +
                   0.55f * clamp01((a - 0.35f) / 0.55f));
  case MOOD_HAPPY:
    if (v <= 0.0f)
      return 0.0f;
    return clamp01(clamp01(v / 0.75f) * (1.0f - 0.35f * clamp01((a - 0.75f) / 0.25f)));
  case MOOD_ANGRY:
    if (v >= 0.0f)
      return 0.0f;
    return clamp01(0.50f * clamp01(-v / 0.80f) +
                   0.50f * clamp01((a - 0.35f) / 0.55f));
  case MOOD_SAD:
    if (v >= 0.0f)
      return 0.0f;
    return clamp01(0.55f * clamp01(-v / 0.75f) +
                   0.45f * clamp01((0.60f - a) / 0.50f));
  case MOOD_CALM:
  default: {
    float vNear = 1.0f - clamp01(fabsf(v) / 0.55f);
    float aCalm = 1.0f - clamp01((a - 0.45f) / 0.45f);
    return clamp01(vNear * aCalm);
  }
  }
}

MoodBucket updateMoodBucketHysteresis(MoodBucket current, const Mood &m,
                                      float enterThresh, float exitThresh) {
  if (exitThresh > enterThresh) {
    exitThresh = enterThresh;
  }
  float curScore = computeMoodBucketScore(current, m);

  if (current != MOOD_CALM) {
    // Stay in current non-calm bucket unless it drops below exit threshold,
    // or a competing non-calm bucket is clearly stronger above enter threshold.
    MoodBucket bestOther = current;
    float bestOtherScore = curScore;
    for (uint8_t i = 1; i < (uint8_t)MOOD_BUCKET_COUNT; i++) {
      MoodBucket cand = (MoodBucket)i;
      if (cand == current)
        continue;
      float s = computeMoodBucketScore(cand, m);
      if (s >= enterThresh && s > bestOtherScore + 0.10f) {
        bestOther = cand;
        bestOtherScore = s;
      }
    }
    if (bestOther != current)
      return bestOther;
    if (curScore >= exitThresh)
      return current;
  }

  // Either we are currently CALM or exited previous non-calm bucket:
  // only enter a non-calm bucket if its score >= enterThresh.
  MoodBucket best = MOOD_CALM;
  float bestScore = enterThresh;
  for (uint8_t i = 1; i < (uint8_t)MOOD_BUCKET_COUNT; i++) {
    MoodBucket cand = (MoodBucket)i;
    float s = computeMoodBucketScore(cand, m);
    if (s >= bestScore) {
      bestScore = s;
      best = cand;
    }
  }
  return best;
}

Emotion emotionForMood(const Mood &m, MoodBucket bucket, Emotion prevEmotion) {
  Mood clamped = m;
  clamped.clamp();
  float v = clamped.valence;
  float a = clamped.arousal;
  constexpr float kHyst = 0.04f;

  switch (bucket) {
  case MOOD_EXCITED: {
    bool partyHold = (prevEmotion == EMOTION_PARTY);
    if (v > (partyHold ? 0.85f - kHyst : 0.85f + kHyst) &&
        a > (partyHold ? 0.88f - kHyst : 0.88f + kHyst))
      return EMOTION_PARTY;
    bool excHold = (prevEmotion == EMOTION_EXCITED);
    if (a > (excHold ? 0.72f - kHyst : 0.72f + kHyst))
      return EMOTION_EXCITED;
    return EMOTION_LAUGHING;
  }
  case MOOD_HAPPY: {
    bool cuteHold = (prevEmotion == EMOTION_CUTE);
    if (v > (cuteHold ? 0.78f - kHyst : 0.78f + kHyst) &&
        a < (cuteHold ? 0.55f + kHyst : 0.55f - kHyst))
      return EMOTION_CUTE;
    bool happyHold = (prevEmotion == EMOTION_HAPPY);
    if (v > (happyHold ? 0.55f - kHyst : 0.55f + kHyst))
      return EMOTION_HAPPY;
    return EMOTION_PROUD;
  }
  case MOOD_ANGRY: {
    bool angryHold = (prevEmotion == EMOTION_ANGRY);
    if (v < (angryHold ? -0.70f + kHyst : -0.70f - kHyst) &&
        a > (angryHold ? 0.70f - kHyst : 0.70f + kHyst))
      return EMOTION_ANGRY;
    bool scaredHold = (prevEmotion == EMOTION_SCARED);
    if (a > (scaredHold ? 0.78f - kHyst : 0.78f + kHyst))
      return EMOTION_SCARED;
    bool evilHold = (prevEmotion == EMOTION_EVIL);
    if (v < (evilHold ? -0.45f + kHyst : -0.45f - kHyst))
      return EMOTION_EVIL;
    return EMOTION_SUSPICIOUS;
  }
  case MOOD_SAD: {
    bool cryHold = (prevEmotion == EMOTION_CRYING);
    if (v < (cryHold ? -0.82f + kHyst : -0.82f - kHyst))
      return EMOTION_CRYING;
    bool boredHold = (prevEmotion == EMOTION_BORED);
    if (a < (boredHold ? 0.18f + kHyst : 0.18f - kHyst))
      return EMOTION_BORED;
    return EMOTION_SAD;
  }
  case MOOD_CALM:
  default: {
    bool sleepHold = (prevEmotion == EMOTION_SLEEPING);
    if (a < (sleepHold ? 0.12f + kHyst : 0.12f - kHyst))
      return EMOTION_SLEEPING;
    bool boredHold = (prevEmotion == EMOTION_BORED);
    if (a < (boredHold ? 0.22f + kHyst : 0.22f - kHyst) &&
        v < (boredHold ? -0.10f + kHyst : -0.10f - kHyst))
      return EMOTION_BORED;
    bool curHold = (prevEmotion == EMOTION_CURIOUS);
    if (a > (curHold ? 0.52f - kHyst : 0.52f + kHyst) &&
        v >= (curHold ? -kHyst : kHyst))
      return EMOTION_CURIOUS;
    bool happyHold = (prevEmotion == EMOTION_HAPPY);
    if (v > (happyHold ? 0.25f - kHyst : 0.25f + kHyst))
      return EMOTION_HAPPY;
    bool confHold = (prevEmotion == EMOTION_CONFUSED);
    if (v < (confHold ? -0.25f + kHyst : -0.25f - kHyst))
      return EMOTION_CONFUSED;
    return EMOTION_IDLE;
  }
  }
}

bool parseEmotionIntensityToken(const char *raw, char *outName,
                                size_t outNameCap, float &outIntensity) {
  outIntensity = 1.0f;
  if (!raw || !outName || outNameCap == 0)
    return false;

  while (*raw == ' ' || *raw == '\t')
    raw++;
  size_t len = strlen(raw);
  while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t'))
    len--;
  if (len == 0) {
    outName[0] = '\0';
    return false;
  }

  const char *colon = nullptr;
  for (size_t i = 0; i < len; i++) {
    if (raw[i] == ':') {
      colon = raw + i;
      break;
    }
  }

  size_t nameLen = colon ? (size_t)(colon - raw) : len;
  while (nameLen > 0 && (raw[nameLen - 1] == ' ' || raw[nameLen - 1] == '\t'))
    nameLen--;
  if (nameLen == 0 || nameLen >= outNameCap) {
    outName[0] = '\0';
    return false;
  }

  for (size_t i = 0; i < nameLen; i++) {
    char c = raw[i];
    if (c >= 'A' && c <= 'Z')
      c = (char)(c - 'A' + 'a');
    outName[i] = c;
  }
  outName[nameLen] = '\0';

  if (colon) {
    const char *numStart = colon + 1;
    while (*numStart == ' ' || *numStart == '\t')
      numStart++;
    char *endPtr = nullptr;
    float val = strtof(numStart, &endPtr);
    if (endPtr != numStart && isfinite(val)) {
      while (*endPtr == ' ' || *endPtr == '\t')
        endPtr++;
      if ((size_t)(endPtr - raw) == len) {
        if (val > 1.0f && val <= 100.0f) {
          val *= 0.01f;
        }
        outIntensity = clamp01(val);
      }
    }
  }
  return true;
}

static bool extractJsonFloatLocal(const char *json, const char *key,
                                  float &outVal) {
  if (!json || !key)
    return false;
  size_t klen = strlen(key);
  const char *p = json;
  while ((p = strstr(p, key)) != nullptr) {
    bool quoted = (p > json && p[-1] == '"' && p[klen] == '"');
    if (quoted) {
      const char *before = p - 2;
      while (before >= json && (*before == ' ' || *before == '\t'))
        before--;
      bool validPrefix = (before < json || *before == '{' || *before == ',');
      if (validPrefix) {
        const char *q = p + klen + 1;
        while (*q == ' ' || *q == '\t')
          q++;
        if (*q == ':') {
          q++;
          while (*q == ' ' || *q == '\t')
            q++;
          char *endPtr = nullptr;
          float v = strtof(q, &endPtr);
          if (endPtr != q && isfinite(v)) {
            outVal = v;
            return true;
          }
        }
      }
    }
    p += klen;
  }
  return false;
}

bool parseMoodJsonTag(const char *raw, float &outValence, float &outArousal) {
  if (!raw)
    return false;
  float v = s_baselineValence;
  float a = MOOD_NEUTRAL_AROUSAL;
  bool gotV = extractJsonFloatLocal(raw, "valence", v);
  bool gotA = extractJsonFloatLocal(raw, "arousal", a);
  if (!gotV && !gotA)
    return false;
  outValence = clampfFallback(v, -1.0f, 1.0f, s_baselineValence);
  outArousal = clampfFallback(a, 0.0f, 1.0f, MOOD_NEUTRAL_AROUSAL);
  return true;
}

// ---------------------------------------------------------------------------
// Global Thread-Safe Mood Runtime
// ---------------------------------------------------------------------------
static Mood s_curMood{MOOD_NEUTRAL_VALENCE, MOOD_NEUTRAL_AROUSAL};
static Mood s_tgtMood{MOOD_NEUTRAL_VALENCE, MOOD_NEUTRAL_AROUSAL};
static SpringValue s_springValence;
static SpringValue s_springArousal;
static MoodBucket s_bucket = MOOD_CALM;
static Emotion s_mappedEmotion = EMOTION_IDLE;
static uint32_t s_lastStepAt = 0;

static float s_circadianArousalBias = 0.0f;
static float s_weatherValenceBias = 0.0f;
static float s_weatherArousalBias = 0.0f;

static char s_lastMoodReason[48] = "neutral";
static constexpr size_t kMoodDiaryCap = 24;
static MoodDiarySample s_diary[kMoodDiaryCap] = {};
static size_t s_diaryHead = 0;
static size_t s_diaryCount = 0;
static uint32_t s_lastDiaryAt = 0;

static inline void setLastMoodReasonUnlocked(const char *reason) {
  if (!reason || !reason[0])
    return;
  strncpy(s_lastMoodReason, reason, sizeof(s_lastMoodReason) - 1);
  s_lastMoodReason[sizeof(s_lastMoodReason) - 1] = '\0';
}

void moodSetBaselineValence(float v) {
  MOOD_LOCK();
  s_baselineValence = clampfFallback(v, -0.6f, 0.6f, MOOD_NEUTRAL_VALENCE);
  MOOD_UNLOCK();
}

float moodGetBaselineValence() {
  MOOD_LOCK();
  float v = s_baselineValence;
  MOOD_UNLOCK();
  return v;
}

void moodGetLastReason(char *outBuf, size_t cap) {
  if (!outBuf || cap == 0)
    return;
  MOOD_LOCK();
  strncpy(outBuf, s_lastMoodReason, cap - 1);
  outBuf[cap - 1] = '\0';
  MOOD_UNLOCK();
}

size_t moodGetDiary(MoodDiarySample *out, size_t maxSamples) {
  if (!out || maxSamples == 0)
    return 0;
  MOOD_LOCK();
  size_t count = (s_diaryCount < maxSamples) ? s_diaryCount : maxSamples;
  for (size_t i = 0; i < count; i++) {
    size_t idx = (s_diaryHead + kMoodDiaryCap - count + i) % kMoodDiaryCap;
    out[i] = s_diary[idx];
  }
  MOOD_UNLOCK();
  return count;
}

void moodInit(uint32_t nowMs) {
  MOOD_LOCK();
  s_curMood = {s_baselineValence, MOOD_NEUTRAL_AROUSAL};
  s_tgtMood = {s_baselineValence, MOOD_NEUTRAL_AROUSAL};
  s_springValence.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
  s_springArousal.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
  s_springValence.snap(s_curMood.valence);
  s_springArousal.snap(s_curMood.arousal);
  s_bucket = MOOD_CALM;
  s_mappedEmotion = EMOTION_IDLE;
  s_lastStepAt = nowMs;
  setLastMoodReasonUnlocked("init");
  MOOD_UNLOCK();
}

void moodStep(uint32_t nowMs, uint32_t lastInteractionAtMs,
              float circadianArousalShift, float weatherValenceBias,
              float weatherArousalBias) {
  SpringValue spV;
  SpringValue spA;
  Mood tgt;
  MoodBucket curB;
  Emotion prevE;
  float dt = 0.033f;

  MOOD_LOCK();
  dt = (s_lastStepAt == 0)
           ? 0.033f
           : (float)(uint32_t)(nowMs - s_lastStepAt) / 1000.0f;
  s_lastStepAt = nowMs;
  dt = clampfFallback(dt, 0.001f, 0.5f, 0.033f);

  // Single source of truth fallback if caller passes 0/NaN
  float effCircA = isfinite(circadianArousalShift) && circadianArousalShift != 0.0f
                       ? circadianArousalShift
                       : s_circadianArousalBias;
  float effWVal = isfinite(weatherValenceBias) && weatherValenceBias != 0.0f
                      ? weatherValenceBias
                      : s_weatherValenceBias;
  float effWAro = isfinite(weatherArousalBias) && weatherArousalBias != 0.0f
                      ? weatherArousalBias
                      : s_weatherArousalBias;

  uint32_t quietMs =
      (nowMs >= lastInteractionAtMs) ? (nowMs - lastInteractionAtMs) : 0;

  if (quietMs > MOOD_DECAY_DELAY_MS) {
    float neutralV = clampfFallback(s_baselineValence + effWVal, -1.0f, 1.0f,
                                    s_baselineValence);
    float neutralA = clampfFallback(
        MOOD_NEUTRAL_AROUSAL + effCircA + effWAro, 0.05f, 1.0f,
        MOOD_NEUTRAL_AROUSAL);

    float kv = 1.0f - expf(-MOOD_VALENCE_DECAY_RATE * dt);
    float ka = 1.0f - expf(-MOOD_AROUSAL_DECAY_RATE * dt);
    s_tgtMood.valence += (neutralV - s_tgtMood.valence) * kv;
    s_tgtMood.arousal += (neutralA - s_tgtMood.arousal) * ka;
    s_tgtMood.clamp();
  }

  if (s_springValence.k <= 0.1f) {
    s_springValence.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
    s_springArousal.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
    s_springValence.snap(s_curMood.valence);
    s_springArousal.snap(s_curMood.arousal);
  }
  spV = s_springValence;
  spA = s_springArousal;
  tgt = s_tgtMood;
  curB = s_bucket;
  prevE = s_mappedEmotion;
  MOOD_UNLOCK();

  // Compute spring integration, hysteresis, and sub-emotion mapping outside MOOD_LOCK
  spV.target = tgt.valence;
  spA.target = tgt.arousal;
  spV.stepClamped(dt, -1.0f, 1.0f);
  spA.stepClamped(dt, 0.0f, 1.0f);

  Mood nextMood{spV.value, spA.value};
  nextMood.clamp();
  MoodBucket nextBucket = updateMoodBucketHysteresis(
      curB, nextMood, MOOD_BUCKET_ENTER_THRESH, MOOD_BUCKET_EXIT_THRESH);
  Emotion nextEmotion = emotionForMood(nextMood, nextBucket, prevE);

  MOOD_LOCK();
  s_springValence = spV;
  s_springArousal = spA;
  s_curMood = nextMood;
  s_bucket = nextBucket;
  s_mappedEmotion = nextEmotion;
  if (s_lastDiaryAt == 0 || (uint32_t)(nowMs - s_lastDiaryAt) >= 900000UL) {
    s_lastDiaryAt = nowMs ? nowMs : 1;
    s_diary[s_diaryHead] = {nowMs, nextMood.valence, nextMood.arousal,
                            nextBucket};
    s_diaryHead = (s_diaryHead + 1) % kMoodDiaryCap;
    if (s_diaryCount < kMoodDiaryCap)
      s_diaryCount++;
  }
  MOOD_UNLOCK();

#if defined(ARDUINO) && (defined(IDLE_DEBUG) || defined(MOOD_DEBUG))
  static uint32_t s_lastMoodLogAt = 0;
  if ((uint32_t)(nowMs - s_lastMoodLogAt) >= 2000UL) {
    s_lastMoodLogAt = nowMs;
    Mood cur = moodGetCurrent();
    Mood tgtLog = moodGetTarget();
    MoodBucket b = moodGetBucket();
    Serial.printf("[MOOD] v=%.2f a=%.2f (tgt %.2f, %.2f) bucket=%s\n",
                  cur.valence, cur.arousal, tgtLog.valence, tgtLog.arousal,
                  moodBucketName(b));
  }
#endif
}

void moodSetTargetForEmotion(Emotion e, float intensity) {
  Mood tgt = moodForEmotion(e, intensity);
  MOOD_LOCK();
  // Impulse/blend model: neutral/functional states nudge arousal without wiping
  // accumulated touch/pet valence; expressive emotions pull strongly toward tgt.
  if (e == EMOTION_IDLE || e == EMOTION_LISTENING || e == EMOTION_THINKING ||
      e == EMOTION_SPEAKING) {
    s_tgtMood.arousal += (tgt.arousal - s_tgtMood.arousal) * 0.30f;
    s_tgtMood.valence += (tgt.valence - s_tgtMood.valence) * 0.10f;
  } else {
    float pull = 0.55f + 0.30f * clamp01(intensity);
    s_tgtMood.valence += (tgt.valence - s_tgtMood.valence) * pull;
    s_tgtMood.arousal += (tgt.arousal - s_tgtMood.arousal) * pull;
    setLastMoodReasonUnlocked(
        (e == EMOTION_PETTED) ? "petted"
                              : (e == EMOTION_HAPPY ? "happy_emotion" : "emotion"));
  }
  s_tgtMood.clamp();
  MOOD_UNLOCK();
}

void moodSetTargetDirect(float valence, float arousal) {
  Mood tgt{valence, arousal};
  tgt.clamp();
  MOOD_LOCK();
  s_tgtMood = tgt;
  setLastMoodReasonUnlocked("llm_mood");
  MOOD_UNLOCK();
}

void moodOnTouch(float weightScale) {
  float s = clampfFallback(weightScale, 0.0f, 3.0f, 1.0f);
  MOOD_LOCK();
  s_tgtMood.valence += MOOD_TOUCH_VALENCE_DELTA * s;
  s_tgtMood.arousal += MOOD_TOUCH_AROUSAL_DELTA * s;
  s_tgtMood.clamp();
  setLastMoodReasonUnlocked("touched");
  MOOD_UNLOCK();
}

void moodOnPet(float weightScale) {
  float s = clampfFallback(weightScale, 0.0f, 3.0f, 1.0f);
  MOOD_LOCK();
  s_tgtMood.valence += MOOD_PET_VALENCE_DELTA * s;
  s_tgtMood.arousal += MOOD_PET_AROUSAL_DELTA * s;
  s_tgtMood.clamp();
  setLastMoodReasonUnlocked("petted");
  MOOD_UNLOCK();
}

Mood moodGetCurrent() {
  MOOD_LOCK();
  Mood out = s_curMood;
  MOOD_UNLOCK();
  return out;
}

Mood moodGetTarget() {
  MOOD_LOCK();
  Mood out = s_tgtMood;
  MOOD_UNLOCK();
  return out;
}

MoodBucket moodGetBucket() {
  MOOD_LOCK();
  MoodBucket b = s_bucket;
  MOOD_UNLOCK();
  return b;
}

Emotion moodGetMappedEmotion() {
  MOOD_LOCK();
  Emotion e = s_mappedEmotion;
  MOOD_UNLOCK();
  return e;
}

void moodUpdateEnvironmentBiases(int weatherCode, bool weatherValid,
                                 int localHour, bool timeValid,
                                 bool inSleepMode) {
  float circA = 0.0f;
  if (inSleepMode) {
    circA = MOOD_CIRCADIAN_NIGHT_AROUSAL * 1.5f;
  } else if (timeValid && localHour >= 0 && localHour <= 23) {
    // Smooth cosine curve peaking at 13:00 and troughing at 01:00
    float c = cosf(((float)localHour - 13.0f) * 0.26179939f);
    circA = (c >= 0.0f) ? (c * MOOD_CIRCADIAN_DAY_AROUSAL)
                        : (-c * MOOD_CIRCADIAN_NIGHT_AROUSAL);
  }

  float wVal = 0.0f;
  float wAro = 0.0f;
  if (weatherValid && weatherCode >= 0) {
    if (weatherCode <= 1) {
      // Clear/Sunny: mild positive uplift
      wVal = MOOD_WEATHER_VALENCE_WEIGHT;
      wAro = MOOD_WEATHER_AROUSAL_WEIGHT;
    } else if (weatherCode >= 51) {
      // Drizzle / Rain / Snow / Thunderstorm: cozy low-arousal bias
      wVal = -MOOD_WEATHER_VALENCE_WEIGHT * 0.65f;
      wAro = -MOOD_WEATHER_AROUSAL_WEIGHT;
    }
  }

  MOOD_LOCK();
  s_circadianArousalBias = circA;
  s_weatherValenceBias = wVal;
  s_weatherArousalBias = wAro;
  MOOD_UNLOCK();
}

void moodGetEnvironmentBiases(float &outCircadianArousal,
                              float &outWeatherValence,
                              float &outWeatherArousal) {
  MOOD_LOCK();
  outCircadianArousal = s_circadianArousalBias;
  outWeatherValence = s_weatherValenceBias;
  outWeatherArousal = s_weatherArousalBias;
  MOOD_UNLOCK();
}

static uint16_t s_interactionStreak = 0;
static uint16_t s_pendingStreakMilestone = 0;
static int32_t s_lastInteractionDayKey = 0;
static float s_lastSavedValence = 0.0f;
static float s_lastSavedArousal = 0.3f;
static uint32_t s_lastMoodSaveMs = 0;

void moodLoadPersistent() {
#ifdef ARDUINO
  Preferences prefs;
  if (!prefs.begin("kiwi_mood", true))
    return;
  float savedV = prefs.getFloat("val", s_baselineValence);
  float savedA = prefs.getFloat("aro", MOOD_NEUTRAL_AROUSAL);
  uint16_t streak = prefs.getUShort("streak", 0);
  int32_t lastDay = prefs.getInt("day", 0);
  int64_t savedAt = prefs.getLong64("savedAt", 0);
  prefs.end();

  if (!isfinite(savedV)) savedV = s_baselineValence;
  if (!isfinite(savedA)) savedA = MOOD_NEUTRAL_AROUSAL;

  // Time-aware carry-over decay (decays smoothly toward neutral over hours/days)
  float timeDecay = 1.0f;
  time_t nowT = time(nullptr);
  if (savedAt > 1500000000LL && nowT > 1500000000LL && nowT >= savedAt) {
    float elapsedH = (float)(nowT - savedAt) / 3600.0f;
    timeDecay = expf(-elapsedH / 18.0f);
  }
  Mood carry;
  carry.valence =
      s_baselineValence + (savedV - s_baselineValence) * 0.50f * timeDecay;
  carry.arousal = MOOD_NEUTRAL_AROUSAL +
                  (savedA - MOOD_NEUTRAL_AROUSAL) * 0.40f * timeDecay;
  carry.clamp();

  MoodBucket loadedBucket = updateMoodBucketHysteresis(
      MOOD_CALM, carry, MOOD_BUCKET_ENTER_THRESH, MOOD_BUCKET_EXIT_THRESH);
  Emotion loadedEmotion = emotionForMood(carry, loadedBucket, EMOTION_IDLE);

  MOOD_LOCK();
  s_curMood = carry;
  s_tgtMood = carry;
  s_springValence.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
  s_springArousal.setOmegaZeta(MOOD_SPRING_OMEGA, MOOD_SPRING_ZETA);
  s_springValence.snap(carry.valence);
  s_springArousal.snap(carry.arousal);
  s_bucket = loadedBucket;
  s_mappedEmotion = loadedEmotion;
  s_interactionStreak = streak;
  s_lastInteractionDayKey = lastDay;
  s_lastSavedValence = carry.valence;
  s_lastSavedArousal = carry.arousal;
  setLastMoodReasonUnlocked("persisted");
  MOOD_UNLOCK();
  Serial.printf("[MOOD] Loaded persistent mood (v=%.2f, a=%.2f, streak=%u, decay=%.2f)\n",
                carry.valence, carry.arousal, (unsigned)streak, timeDecay);
#endif
}

void moodSavePersistent(bool force) {
#ifdef ARDUINO
  uint32_t now = millis();
  if (!force && (uint32_t)(now - s_lastMoodSaveMs) < 60000UL)
    return;
  Mood cur = moodGetCurrent();
  MOOD_LOCK();
  float dv = fabsf(cur.valence - s_lastSavedValence);
  float da = fabsf(cur.arousal - s_lastSavedArousal);
  uint16_t streak = s_interactionStreak;
  int32_t dayKey = s_lastInteractionDayKey;
  MOOD_UNLOCK();

  if (!force && dv < 0.08f && da < 0.08f)
    return;

  Preferences prefs;
  if (!prefs.begin("kiwi_mood", false))
    return;
  prefs.putFloat("val", cur.valence);
  prefs.putFloat("aro", cur.arousal);
  prefs.putUShort("streak", streak);
  prefs.putInt("day", dayKey);
  time_t nowT = time(nullptr);
  if (nowT > 1500000000LL) {
    prefs.putLong64("savedAt", (int64_t)nowT);
  }
  prefs.end();

  MOOD_LOCK();
  s_lastSavedValence = cur.valence;
  s_lastSavedArousal = cur.arousal;
  s_lastMoodSaveMs = now;
  MOOD_UNLOCK();
#else
  (void)force;
#endif
}

void moodRecordInteractionDay() {
#ifdef ARDUINO
  time_t nowT = time(nullptr);
  if (nowT <= 1500000000LL)
    return;
  struct tm ti;
  localtime_r(&nowT, &ti);
  int32_t curYear = (int32_t)(ti.tm_year + 1900);
  int32_t todayKey = curYear * 1000 + (int32_t)ti.tm_yday;

  bool changed = false;
  MOOD_LOCK();
  if (s_lastInteractionDayKey == 0) {
    s_interactionStreak = 1;
    s_lastInteractionDayKey = todayKey;
    changed = true;
  } else if (todayKey != s_lastInteractionDayKey) {
    int32_t prevYear = s_lastInteractionDayKey / 1000;
    int32_t prevYday = s_lastInteractionDayKey % 1000;
    bool prevLeap =
        (prevYear % 4 == 0 && (prevYear % 100 != 0 || prevYear % 400 == 0));
    int32_t prevLastYday = prevLeap ? 365 : 364;
    int32_t diff = todayKey - s_lastInteractionDayKey;
    bool nextDay = (diff == 1) || (ti.tm_yday == 0 && curYear - prevYear == 1 &&
                                   prevYday == prevLastYday);
    s_interactionStreak = nextDay ? (uint16_t)(s_interactionStreak + 1) : 1;
    s_lastInteractionDayKey = todayKey;
    if (s_interactionStreak == 7 || s_interactionStreak == 30) {
      s_pendingStreakMilestone = s_interactionStreak;
    }
    changed = true;
  }
  MOOD_UNLOCK();

  if (changed) {
    moodSavePersistent(true);
  }
#endif
}

uint16_t moodGetInteractionStreak() {
  MOOD_LOCK();
  uint16_t s = s_interactionStreak;
  MOOD_UNLOCK();
  return s;
}

uint16_t moodConsumeStreakMilestone() {
  MOOD_LOCK();
  uint16_t m = s_pendingStreakMilestone;
  s_pendingStreakMilestone = 0;
  MOOD_UNLOCK();
  return m;
}
