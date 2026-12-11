#pragma once
#include <Arduino.h>

// ============================================================
// STRUCTS
// ============================================================
struct SttCfg {
  String url;
  String key;
  String model;
  bool sarvam;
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
};

enum MouthStyle : uint8_t {
  MOUTH_NORMAL = 0,
  MOUTH_WAVY = 1,
  MOUTH_CAT = 2,
  MOUTH_SMIRK = 3,
  MOUTH_KISS = 4,
  MOUTH_TONGUE = 5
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
  TOUCH_ACT_CAMEO
};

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
  EMOTION_PETTED,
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
  EMOTION_CUTE
};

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

enum ThinkMood : uint8_t {
  THINK_QUIZZICAL_RIGHT = 0, // Wide left, squinted right, upward-right thought bubbles
  THINK_CURIOUS_LEFT,        // Mirrored squint left, wide right, top-left '?' spark
  THINK_DEEP_CALCULATE,      // Focused half-lids scanning left-right, flat mouth, '...' dots
  THINK_RECALL_SKY,          // Wide eyes looking up recalling memory, cat mouth, star recall
  THINK_PUZZLED_TILT,        // Head tilted wonder, asymmetric lids, wavy mouth, '?' badge
  THINK_AHA_BREW             // Sly focused half-lids, cheeky smirk, twinkling idea star
};
#define THINK_MOOD_COUNT 6

enum Flourish { FL_NONE, FL_HEART, FL_SPARKLE, FL_NOTE, FL_MOON, FL_STAR };

enum EyeSkin : uint8_t {
  SKIN_KIWI = 0,          // Kiwi (Flagship Cute Desk Buddy) - Default #1
  SKIN_PIXEL = 1,         // Pixel 8-Bit (#2, arcade retro)
  SKIN_LUMINA_SPARK = 2,  // Lumina Spark (#3, dual glint)
  SKIN_MECHA = 3,         // Mecha (#4, Cirrectangle Solid with floating rounded pupil & glint)
  SKIN_EMO = 4,           // EMO-style (#5, Large rounded-rectangular eyes, no pupils, expressive procedural eyelids)
  SKIN_KIWI_PLUS = 5      // Kiwi+ (#6, Soft-shouldered plush Kiwi eye, upper lash-rim, deep rounded iris & dual anime glints)
};
#define SKIN_COUNT 6

// Compatibility aliases
#define SKIN_DEFAULT SKIN_KIWI
#define SKIN_VECTOR SKIN_KIWI
#define SKIN_SQUIRCLE_BOLD SKIN_KIWI
#define SKIN_RETRO8BIT SKIN_PIXEL
#define SKIN_SQUIRCLE_SOLID SKIN_KIWI
#define SKIN_CAPSULE SKIN_KIWI
#define SKIN_NEON_FRAME SKIN_KIWI
#define SKIN_SQUIRCLE_OUTLINE SKIN_KIWI
#define SKIN_SQUIRCLE_GLINT SKIN_LUMINA_SPARK
#define SKIN_EMO_STYLE SKIN_EMO
