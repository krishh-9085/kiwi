#pragma once
#include "core/CoreTypes.h"
#include <stdint.h>
#include <stddef.h>

struct Mood {
  float valence = 0.0f; // [-1.0 .. +1.0]
  float arousal = 0.3f; // [ 0.0 ..  1.0]

  void clamp();
};

enum MoodBucket : uint8_t {
  MOOD_CALM = 0,
  MOOD_HAPPY = 1,
  MOOD_EXCITED = 2,
  MOOD_SAD = 3,
  MOOD_ANGRY = 4,
  MOOD_BUCKET_COUNT = 5
};

const char *moodBucketName(MoodBucket b);

// Pure mapping & parsing helpers (host-testable, zero heap)
Mood moodForEmotion(Emotion e, float intensity = 1.0f);
Emotion emotionForMood(const Mood &m, MoodBucket bucket,
                       Emotion prevEmotion = EMOTION_IDLE);
float computeMoodBucketScore(MoodBucket bucket, const Mood &m);
MoodBucket updateMoodBucketHysteresis(MoodBucket current, const Mood &m,
                                      float enterThresh, float exitThresh);

// Parses "happy:0.4" -> ("happy", 0.4f) or "happy" -> ("happy", 1.0f).
// Returns false if input is empty or outNameCap is 0.
bool parseEmotionIntensityToken(const char *raw, char *outName,
                                size_t outNameCap, float &outIntensity);

// Parses {"valence":0.4,"arousal":0.6} from a [MOOD: ...] payload.
bool parseMoodJsonTag(const char *raw, float &outValence, float &outArousal);

// Thread-safe global mood engine (Core 0 / Core 1 safe)
void moodInit(uint32_t nowMs);
void moodStep(uint32_t nowMs, uint32_t lastInteractionAtMs,
              float circadianArousalShift = 0.0f,
              float weatherValenceBias = 0.0f,
              float weatherArousalBias = 0.0f);
void moodSetTargetForEmotion(Emotion e, float intensity = 1.0f);
void moodSetTargetDirect(float valence, float arousal);
void moodOnTouch(float weightScale = 1.0f);
void moodOnPet(float weightScale = 1.0f);

Mood moodGetCurrent();
Mood moodGetTarget();
MoodBucket moodGetBucket();
Emotion moodGetMappedEmotion();

// Personality baseline, last-reason memory, & daily mood diary
void moodSetBaselineValence(float v);
float moodGetBaselineValence();
void moodGetLastReason(char *outBuf, size_t cap);

struct MoodDiarySample {
  uint32_t uptimeMs;
  float valence;
  float arousal;
  MoodBucket bucket;
};
size_t moodGetDiary(MoodDiarySample *out, size_t maxSamples);

// Persistent mood & daily interaction streak (NVS on ESP32; no-op on host)
void moodLoadPersistent();
void moodSavePersistent(bool force = false);
void moodRecordInteractionDay();
uint16_t moodGetInteractionStreak();
uint16_t moodConsumeStreakMilestone(); // returns 7 or 30 once when reached, else 0

// Cached weather & circadian bias helpers (updated safely on Core 1)
void moodUpdateEnvironmentBiases(int weatherCode, bool weatherValid,
                                 int localHour, bool timeValid,
                                 bool inSleepMode);
void moodGetEnvironmentBiases(float &outCircadianArousal,
                              float &outWeatherValence,
                              float &outWeatherArousal);
