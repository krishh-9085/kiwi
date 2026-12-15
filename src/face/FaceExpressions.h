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

void faceStateLock();
void faceStateUnlock();
void faceStateSnapshot(FaceRenderState &out);

class FaceStateGuard {
public:
  FaceStateGuard() { faceStateLock(); }
  ~FaceStateGuard() { faceStateUnlock(); }
  FaceStateGuard(const FaceStateGuard &) = delete;
  FaceStateGuard &operator=(const FaceStateGuard &) = delete;
};

void setFace(float w, float h, float gap, float y, float r, float lidIn = 0,
             float lidOut = 0, float cheek = 0, float blush = 0);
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
bool triggerEmotionByName(const String &nameIn, uint32_t holdMs,
                          bool withSound);