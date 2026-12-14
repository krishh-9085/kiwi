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

// ============================================================
// CONTINUOUS MOOD VECTOR & SPRING ANIMATION CONFIG
// ============================================================
#ifndef USE_SPRING_FACE_ANIM
#define USE_SPRING_FACE_ANIM 1
#endif

#ifndef LLM_MOOD_JSON_TAG_ENABLED
#define LLM_MOOD_JSON_TAG_ENABLED 0
#endif

// Neutral resting mood & inactivity decay
static constexpr float MOOD_NEUTRAL_VALENCE = 0.0f;
static constexpr float MOOD_NEUTRAL_AROUSAL = 0.30f;
static constexpr uint32_t MOOD_DECAY_DELAY_MS = 15000UL;
static constexpr float MOOD_VALENCE_DECAY_RATE = 0.06f; // /sec toward neutral
static constexpr float MOOD_AROUSAL_DECAY_RATE = 0.08f; // /sec toward neutral
static constexpr float MOOD_SPRING_OMEGA = 2.8f;
static constexpr float MOOD_SPRING_ZETA = 0.92f;

// Bucket hysteresis thresholds
static constexpr float MOOD_BUCKET_ENTER_THRESH = 0.60f;
static constexpr float MOOD_BUCKET_EXIT_THRESH = 0.45f;

// Sensor & context input weights
static constexpr float MOOD_TOUCH_VALENCE_DELTA = 0.08f;
static constexpr float MOOD_TOUCH_AROUSAL_DELTA = 0.12f;
static constexpr float MOOD_PET_VALENCE_DELTA = 0.25f;
static constexpr float MOOD_PET_AROUSAL_DELTA = 0.18f;
static constexpr float MOOD_CIRCADIAN_DAY_AROUSAL = 0.08f;
static constexpr float MOOD_CIRCADIAN_NIGHT_AROUSAL = -0.15f;
static constexpr float MOOD_WEATHER_VALENCE_WEIGHT = 0.06f;
static constexpr float MOOD_WEATHER_AROUSAL_WEIGHT = 0.05f;

// Spring-damper defaults per face parameter (natural freq omega rad/s, damping zeta)
static constexpr float SPRING_EYELID_OMEGA = 10.0f;
static constexpr float SPRING_EYELID_ZETA = 0.85f;
static constexpr float SPRING_EYE_SIZE_OMEGA = 15.5f;
static constexpr float SPRING_EYE_SIZE_ZETA = 0.90f;
static constexpr float SPRING_GAZE_OMEGA = 28.0f;
static constexpr float SPRING_GAZE_ZETA = 0.72f;
static constexpr float SPRING_CHEEK_OMEGA = 6.5f;
static constexpr float SPRING_CHEEK_ZETA = 0.90f;
static constexpr float SPRING_BLUSH_OMEGA = 4.2f;
static constexpr float SPRING_BLUSH_ZETA = 0.95f;
static constexpr float SPRING_MOUTH_OMEGA = 9.0f;
static constexpr float SPRING_MOUTH_ZETA = 0.88f;
static constexpr float SPRING_TILT_OMEGA = 7.5f;
static constexpr float SPRING_TILT_ZETA = 0.86f;
static constexpr float SPRING_PUPIL_OMEGA = 8.0f;
static constexpr float SPRING_PUPIL_ZETA = 0.90f;
