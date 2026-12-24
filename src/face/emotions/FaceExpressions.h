#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>

struct FaceRenderState {
  FaceState tgt;
  Emotion emotion;
  PetMood petMood;
  ThinkMood thinkMood;
  Flourish flourish;
  uint32_t emotionStartedAt;
  uint32_t petMoodT0;
  uint32_t flourishT0;
  float gazeTgtX;
  float gazeTgtY;
  EyeSkin skin;
  bool showMouth;
  int tweenMs;
};

extern FaceState faceNow, faceTgt;
extern std::atomic<uint32_t> emotionStartedAt;

bool faceStateLock();
void faceStateUnlock();
bool faceStateSnapshot(FaceRenderState &out);

// Shared EMOTION_IDLE baseline geometry (pre-SH1106 scaling)
static constexpr float IDLE_EYE_RAW_W = 34.0f;
static constexpr float IDLE_EYE_RAW_H = 32.0f;
static constexpr float IDLE_EYE_RAW_GAP = 30.0f;
static constexpr float IDLE_EYE_RAW_Y = 29.0f;
static constexpr float IDLE_EYE_RAW_R = 6.0f;

inline void getIdleEyeScaledGeometry(bool sh1106, float &w, float &h,
                                     float &gap, float &y, float &r) {
  w = IDLE_EYE_RAW_W;
  h = IDLE_EYE_RAW_H;
  gap = IDLE_EYE_RAW_GAP;
  y = IDLE_EYE_RAW_Y;
  r = IDLE_EYE_RAW_R;
  if (sh1106) {
    w = fminf(40.0f, w * 1.11f);
    h = fminf(40.0f, h * 1.10f);
    gap = fminf(34.0f, gap + 2.0f);
    y = fmaxf(23.0f, y - 2.0f);
    r = fminf(9.0f, r * 1.12f);
  }
}

class FaceStateGuard {
public:
  FaceStateGuard() : m_locked(faceStateLock()) {}
  ~FaceStateGuard() {
    if (m_locked)
      faceStateUnlock();
  }
  bool locked() const { return m_locked; }
  FaceStateGuard(const FaceStateGuard &) = delete;
  FaceStateGuard &operator=(const FaceStateGuard &) = delete;

private:
  bool m_locked;
};

enum EmotionPriority : uint8_t {
  EMO_PRIO_IDLE_MOOD = 0,
  EMO_PRIO_LLM = 1,
  EMO_PRIO_TOUCH = 2,
  EMO_PRIO_SYSTEM = 3,
};

enum EmotionSource : uint8_t {
  EMO_SRC_SYSTEM = 0,
  EMO_SRC_IDLE_MOOD = 1,
  EMO_SRC_LLM = 2,
  EMO_SRC_TOUCH = 3,
};

struct EmotionRequest {
  Emotion emotion = EMOTION_IDLE;
  float intensity = 1.0f;
  uint32_t durationMs = 0; // 0 = persistent until changed
  EmotionPriority priority = EMO_PRIO_SYSTEM;
  EmotionSource source = EMO_SRC_SYSTEM;
};

struct EmotionHistoryEntry {
  Emotion emotion;
  EmotionSource source;
  uint32_t atMs;
};

void setFace(float w, float h, float gap, float y, float r, float lidIn = 0,
             float lidOut = 0, float cheek = 0, float blush = 0);
bool requestEmotion(const EmotionRequest &req);
void setEmotion(Emotion e);
void setEmotionWithIntensity(Emotion e, float intensity);
void setFlourish(Flourish fl, uint32_t t0 = 0);
void faceTargetsForEmotion(Emotion e, PetMood pm);
void maybeChangeEmotion();
void holdFace(uint32_t ms);
void holdFaceBlocking(uint32_t ms);
void checkHoldFaceExpiry(uint32_t now);
void showEmotionFor(Emotion e, uint32_t ms = 4000);
void showPetMood(PetMood m, uint32_t ms = 4000);
using EmotionSoundFn = void (*)();
EmotionSoundFn emotionSoundFn(Emotion e);
bool triggerEmotionByName(const String &nameIn, uint32_t holdMs,
                          bool withSound);
size_t getEmotionHistory(EmotionHistoryEntry *out, size_t maxEntries);
const char *thinkMoodName(ThinkMood m);
void maybeMorphThinkMood(uint32_t now);