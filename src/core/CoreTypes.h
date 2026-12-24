#pragma once
#include <Arduino.h>

// ============================================================
// STRUCTS
// ============================================================
struct SttCfg {
  String url;
  String key;
  String model;
  String provider; // "sarvam", "groq", "gnani"
  bool sarvam = false;
  bool isGnani() const { return provider == "gnani"; }
};

enum ToneShape : uint8_t {
  SHAPE_SINE = 0,       // Pure sine wave (clean tone)
  SHAPE_WARM_VOCAL = 1, // Warm organic harmonics (voice / vowel formant style)
  SHAPE_PURR = 2,       // Low purring motor with warm tremolo & flutter
  SHAPE_CHIRP = 3,      // Bright expressive robot chirp (harmonic overtones)
  SHAPE_WARBLE = 4,     // Wall-E / R2-D2 expressive FM warble & robotic vocal
  SHAPE_BELL = 5,       // Acoustic bell / marimba / chime with natural percussive decay
  SHAPE_BREATH = 6      // Filtered breathy air/noise burst (realistic sneeze, sigh, page turn)
};

struct Tone {
  float freq = 0.0f; // Start frequency in Hz (0 = rest/pause)
  int ms = 0;        // Duration in milliseconds
  float endFreq =
      0.0f; // Target frequency (0 = keep constant; > 0 = smooth pitch glide)
  uint8_t shape = 0; // ToneShape timbre (SHAPE_SINE, SHAPE_WARM_VOCAL, etc.)
  float vibDepth = 0.0f; // Vibrato / FM modulation depth in Hz
  float vibRate =
      0.0f; // Vibrato / FM modulation rate in Hz (e.g. 15.0f - 35.0f)
  float gain = 1.0f; // Per-note volume (0..1)
  uint8_t env = 0;   // Envelope: 0=flat (default), 1=exp decay, 2=swell
};

enum MouthStyle : uint8_t {
  MOUTH_NORMAL = 0,
  MOUTH_WAVY = 1,
  MOUTH_CAT = 2,
  MOUTH_SMIRK = 3,
  MOUTH_KISS = 4,
  MOUTH_TONGUE = 5,
  MOUTH_WHISTLE = 6
};

struct FaceState {
  float w = 40, h = 36, gap = 33, y = 27, r = 7;
  float lidIn = 0, lidOut = 0;
  float lidInR = 0, lidOutR = 0;
  float cheek = 0, cheekR = 0;
  float hR = 1.0f;
  float wR = 1.0f;
  float headTilt = 0.0f;
  float glint = 0;
  float blush = 0;
  bool gazeLock = false;
  float lockX = 0, lockY = 0;
  float mouthW = 20;
  float mouthH = 2;
  float mouthCurve = 0.4f;
  float mouthY = 0;
  uint8_t mouthStyle = MOUTH_NORMAL;
  float pupilScale = 1.0f;
};

struct TouchSensor {
  uint8_t pin;
  bool state;
  bool lastRaw;
  uint32_t changedAt;
  uint32_t startedAt;
  bool holdHandled;
  bool armed;
  bool sleepHandled;
  uint32_t lastReleaseAt;
  uint8_t tapCount;
};

// ============================================================
// ENUMS
// ============================================================
enum TouchAction {
  TOUCH_ACT_LISTEN = 0,
  TOUCH_ACT_CLOCK,
  TOUCH_ACT_WEATHER,
  TOUCH_ACT_CYCLE_SKIN,
  TOUCH_ACT_PET,
  TOUCH_ACT_TICKLE,
  TOUCH_ACT_VOL_UP,
  TOUCH_ACT_VOL_DOWN,
  TOUCH_ACT_DISMISS,
  TOUCH_ACT_NONE,
  TOUCH_ACT_CAMEO,
  TOUCH_ACT_GAMES,
  TOUCH_ACT_LOOK_LEFT,
  TOUCH_ACT_LOOK_RIGHT
};
#define TOUCH_ACTION_COUNT 14
static_assert((int)TOUCH_ACT_LOOK_RIGHT + 1 == TOUCH_ACTION_COUNT,
              "TOUCH_ACTION_COUNT mismatch");

enum Emotion {
  EMOTION_IDLE,
  EMOTION_LISTENING,
  EMOTION_THINKING,
  EMOTION_SPEAKING,
  EMOTION_HAPPY,
  EMOTION_EXCITED,
  EMOTION_SAD,
  EMOTION_CONFUSED,
  EMOTION_ANGRY,
  EMOTION_SLEEPING,
  EMOTION_ERROR,
  EMOTION_SURPRISED,
  EMOTION_WINK,
  EMOTION_SMUG,
  EMOTION_CURIOUS,
  EMOTION_BORED,
  EMOTION_LAUGHING,
  EMOTION_SCARED,
  EMOTION_SUSPICIOUS,
  EMOTION_PROUD,
  EMOTION_DIZZY,
  // New expressive emotions
  EMOTION_EVIL,
  EMOTION_CRYING,
  EMOTION_HEARTS,
  EMOTION_DEAD,
  EMOTION_COOL,
  EMOTION_SINGING,
  EMOTION_PARTY,
  EMOTION_NERVOUS,
  EMOTION_CUTE,
  EMOTION_WHISPER,
  EMOTION_CALM,
  EMOTION_TIRED,
  EMOTION_SHY,
  EMOTION_CARING,
  EMOTION_SHIVER
};
#define EMOTION_COUNT 36
static_assert((int)EMOTION_SHIVER + 1 == EMOTION_COUNT,
              "EMOTION_COUNT mismatch");

enum PetMood {
  PET_LOVE,
  PET_GIGGLE,
  PET_SHY,
  PET_SPARKLE,
  PET_KISS,
  PET_CUDDLE,
  PET_PLAYFUL,
  PET_SLEEPY,
  PET_PROUD,
  PET_SURPRISED
};
#define PET_MOOD_COUNT 10
static_assert((int)PET_SURPRISED + 1 == PET_MOOD_COUNT,
              "PET_MOOD_COUNT mismatch");

enum ThinkMood : uint8_t {
  THINK_RECALL = 0,     // Left ~78%, right ~38%, gaze up-left, mouth left, slight left tilt
  THINK_IMAGINE,        // Left ~38%, right ~78%, gaze up-right, soft smile, slight right tilt
  THINK_CALCULATE,      // Left ~52%, right ~42%, gaze up L-R scan, flat tight mouth
  THINK_DEEP_SQUEEZE,   // Left ~34%, right ~46%, gaze up-center, small 'o' mouth, squeeze pulse
  THINK_HMM,            // Left ~88%, right ~28% slit, gaze up-left, lip-bite, strong left tilt
  THINK_HMM_MIRROR,     // Left ~28% slit, right ~88%, gaze up-right, mouth right, strong right tilt
  THINK_SMUG_IDEA,      // Left ~62%, right ~45%, gaze side-up right, smirk, slight right tilt
  THINK_PUZZLED         // Left ~45%, right ~82%, gaze up-left -> center, wavy mouth, strongest tilt
};
#define THINK_MOOD_COUNT 8
static_assert((int)THINK_PUZZLED + 1 == THINK_MOOD_COUNT,
              "THINK_MOOD_COUNT mismatch");

enum Flourish { FL_NONE, FL_HEART, FL_SPARKLE, FL_NOTE, FL_MOON, FL_STAR };

enum EyeSkin : uint8_t {
  SKIN_KIWI = 0, // Kiwi (Flagship Cute Desk Buddy) - Default #1
  SKIN_EMO = 1   // EMO-style (#2, Large rounded-rectangular eyes, no pupils)
};
#define SKIN_COUNT 2
static_assert((int)SKIN_EMO + 1 == SKIN_COUNT, "SKIN_COUNT mismatch");

inline EyeSkin nextEyeSkin(EyeSkin s) {
  switch (s) {
  case SKIN_KIWI:
    return SKIN_EMO;
  case SKIN_EMO:
    return SKIN_KIWI;
  default:
    return SKIN_KIWI;
  }
}

inline const char *eyeSkinId(EyeSkin s) {
  switch (s) {
  case SKIN_KIWI:
    return "kiwi";
  case SKIN_EMO:
    return "emo";
  default:
    return "kiwi";
  }
}

inline const char *eyeSkinLabel(EyeSkin s) {
  switch (s) {
  case SKIN_KIWI:
    return "Kiwi";
  case SKIN_EMO:
    return "EMO Style";
  default:
    return "Kiwi";
  }
}
