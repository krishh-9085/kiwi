#pragma once
#include "config/CoreConfig.h"

// ============================================================
// CIRCADIAN SLEEP, BEHAVIOR & AUTONOMOUS ENGINE FLAGS
// ============================================================
extern bool circadianSleepEnabled;
extern bool ecoSleepEnabled;
extern bool greetingsEnabled;
extern bool hungerEnabled;
extern std::atomic<bool> reducedMotionEnabled;

extern int circadianSleepStart;
extern int circadianSleepStartMin;
extern int circadianSleepEnd;
extern int circadianSleepEndMin;
extern std::atomic<bool> inCircadianSleep;
extern std::atomic<bool> manualSleep;
extern std::atomic<bool> circadianSkipTonight;
extern std::atomic<uint32_t> circadianTempWakeUntil;

// ============================================================
// FACE, EMOTIONS, GAZE & BANNER STATE
// ============================================================
extern std::atomic<Emotion> currentEmotion;
extern std::atomic<PetMood> petMood;
extern std::atomic<Flourish> flourish;
extern std::atomic<uint32_t> returnIdleAt;
extern std::atomic<uint32_t> emotionAutoReturnAt;
extern std::atomic<uint32_t> lastEmotionChangeAt;
extern std::atomic<uint32_t> errorFaceUntil;
extern std::atomic<uint32_t> bootInfoUntil;
extern std::atomic<uint32_t> statusOverlayUntil;
extern std::atomic<uint32_t> gFaceFrameMs;
extern std::atomic<uint32_t> lastFaceDrawAt;

extern float gazeX, gazeY;
extern std::atomic<float> gazeTgtX, gazeTgtY;
extern std::atomic<uint32_t> gazeLockUntil;

extern bool boredomEnabled;
extern int boredomMinutes;
void resetBoredomInterval();
extern std::atomic<uint32_t> lastUserInteractionAt;
extern std::atomic<bool> bannerActive;
extern String bannerText;
extern int bannerScrollX;
extern int bannerLoops;
