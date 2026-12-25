#pragma once
#include "config/CoreConfig.h"

// ============================================================
// CIRCADIAN SLEEP, BEHAVIOR & AUTONOMOUS ENGINE FLAGS
// ============================================================
extern bool circadianSleepEnabled;
extern bool ecoSleepEnabled;
extern bool greetingsEnabled;
extern bool aqiAlertsEnabled;
extern bool hungerEnabled;
extern std::atomic<bool> reducedMotionEnabled;
extern std::atomic<bool> festivalCameoEnabled;
extern std::atomic<uint8_t> birthdayMonth; // 1..12, 0 = unset
extern std::atomic<uint8_t> birthdayDay;   // 1..31, 0 = unset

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

#ifndef FACE_SKIP_IDENTICAL_FRAMES
#define FACE_SKIP_IDENTICAL_FRAMES 1
#endif

#ifndef FACE_MOVEMENT_POLISH
#define FACE_MOVEMENT_POLISH 1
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

// ============================================================
// TOUCH GESTURE TIMING CONSTANTS
// ============================================================
static constexpr uint32_t DEFAULT_DOUBLE_TAP_WINDOW_MS = 430UL; // Default multi-tap window
static constexpr uint32_t TOUCH_DOUBLE_TAP_MIN_MS = 250UL;      // Minimum tunable double-tap window
static constexpr uint32_t TOUCH_DOUBLE_TAP_MAX_MS = 500UL;      // Maximum tunable double-tap window
static constexpr uint32_t TOUCH_HOLD_CUE_START_MS = 350UL;      // Hold progress bar deadzone
static constexpr uint32_t TOUCH_TAP_COUNT_RESET_MS = 400UL;     // Reset multi-tap count once held >= 400 ms
static constexpr uint32_t TOUCH_LISTEN_BOUNCE_MS = 600UL;       // Debounce cancel after starting listen
static constexpr uint32_t TOUCH_HUNGER_HOLD_MS = 950UL;         // Hold duration to feed/reconcile
static constexpr uint32_t TOUCH_HUNGER_BAR_START_MS = 200UL;    // Hunger hold bar deadzone
static constexpr uint32_t TOUCH_SLEEP_WAKE_HOLD_MS = 2000UL;    // Hold duration to wake from sleep
static constexpr uint32_t TOUCH_BOOT_FALLBACK_MS = 3500UL;      // Fallback boot guard timeout

// ============================================================
// NIGHT-TIME YAWN CONSTANTS
// ============================================================
#ifndef FACE_NIGHT_YAWN
#define FACE_NIGHT_YAWN 1
#endif

static constexpr int NIGHT_YAWN_START_HOUR = 21;                // Active from 21:00 local time
static constexpr int NIGHT_YAWN_END_HOUR = 6;                   // Through 05:59 local time
static constexpr uint32_t NIGHT_YAWN_MIN_GAP_MS = 2UL * 60UL * 1000UL;   // 2 min minimum
static constexpr uint32_t NIGHT_YAWN_MEAN_GAP_MS = 4UL * 60UL * 1000UL;  // 4 min mean
static constexpr uint32_t NIGHT_YAWN_MAX_GAP_MS = 8UL * 60UL * 1000UL;   // 8 min maximum
static constexpr uint32_t NIGHT_YAWN_RETRY_MS = 60UL * 1000UL;           // 60 s retry if blocked
static constexpr uint32_t NIGHT_YAWN_DURATION_MS = 2600UL;               // 2.6 s 4-phase yawn
static constexpr uint32_t NIGHT_YAWN_SOUND_DELAY_MS = 350UL;             // Start of peak-open phase
static constexpr float NIGHT_YAWN_LID_BASE = 9.5f;                       // Base lid droop (px) at peak
static constexpr float NIGHT_YAWN_ASYM_OUT_RATIO = 0.25f;                // Extra outer-corner drop ratio
static constexpr float NIGHT_YAWN_HEIGHT_SHRINK_RATIO = 0.45f;           // Eye height shrink (px per lid px)
