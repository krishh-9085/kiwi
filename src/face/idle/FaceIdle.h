#pragma once
#include "behavior/state/FestivalCalendar.h"
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>


extern std::atomic<uint32_t> nextIdleLookAt;
extern std::atomic<uint32_t> petMoodT0;
extern std::atomic<uint32_t> flourishT0;
extern float eyeOpenAmt; // 0.0..1.0 smooth average eyelid openness
extern float eyeOpenAmtL; // Left eyelid openness (subtle L/R timing asymmetry)
extern float eyeOpenAmtR; // Right eyelid openness
extern bool eyeBlinking;
extern std::atomic<uint32_t> activeWinkEnd;
extern std::atomic<bool> activeWinkLeft;
extern float gazeMicroX; // tiny involuntary eye drift (micro-saccades)
extern float gazeMicroY;
extern float idleSighY;   // Organic desk sigh vertical offset
extern float idleSighLid; // Organic desk sigh eyelid droop
extern float idleYawnMouth; // 0..1 smooth idle yawn mouth opening
extern float idleYawnLid;   // Idle yawn eyelid droop
extern float idleYawnCheek; // Idle yawn lower-cheek squint
extern float idleYawnLiftY; // Idle yawn inhale-lift / exhale-drop Y offset
extern float idleSleepyDroop; // Gentle late-night heavy eyelid droop
extern std::atomic<bool> triggeredYawnActive;

void triggerYawnAnimation(const char *src = "command", bool withSound = false);
void cancelTriggeredYawn();

enum IdleCameoType : uint8_t {
  CAMEO_NONE = 0,
  CAMEO_CHAI,
  CAMEO_COOKIE,
  CAMEO_SNEEZE,
  CAMEO_BUBBLE,
  CAMEO_BOOK,
  CAMEO_LOFI,
  CAMEO_STRETCH,
  CAMEO_WHISTLE,
  CAMEO_CHRISTMAS,
  CAMEO_FESTIVAL,
  CAMEO_COUNT
};

extern std::atomic<uint8_t> idleCameoType;
extern std::atomic<uint32_t> idleCameoStartAt;
extern float idleCameoWeight; // 0..1 smooth blend weight

// Shared sneeze cameo timeline (single clock for face keyframes + audio cues)
static constexpr uint32_t SNEEZE_TOTAL_MS     = 3000UL;
static constexpr uint32_t SNEEZE_INHALE1_MS   = 80UL;
static constexpr uint32_t SNEEZE_INHALE2_MS   = 430UL;
static constexpr uint32_t SNEEZE_CATCH_MS     = 820UL;
static constexpr uint32_t SNEEZE_BURST_MS     = 910UL;
static constexpr uint32_t SNEEZE_PUFF_MS      = 1400UL;
static constexpr uint32_t SNEEZE_SNIFF_MS     = 1750UL;
static constexpr uint32_t SNEEZE_SETTLE_MS    = 2100UL;
static constexpr uint32_t SNEEZE_SPRAY_DUR_MS = 350UL;

// Shared bubble-drop cameo timeline (single clock for face, drop, and sound)
static constexpr uint32_t BUBBLE_TOTAL_MS     = 6400UL;
static constexpr uint32_t BUBBLE_START_MS     = 700UL;
static constexpr uint32_t BUBBLE_GROW_END_MS  = 3400UL;
static constexpr uint32_t BUBBLE_STRAIN_MS    = 3400UL;
static constexpr uint32_t BUBBLE_POP_MS       = 3950UL;
static constexpr uint32_t BUBBLE_POP_DUR_MS   = 350UL;
static constexpr uint32_t BUBBLE_WINK_MS      = 4500UL;

uint32_t getIdleCameoDurationMs(IdleCameoType t);
bool triggerIdleCameo(IdleCameoType t, bool withSound = true, bool force = false);
bool cancelIdleCameoIf(IdleCameoType t);
FestivalId todayFestival();
FestivalId todayFestivalSecond();
int todayYear();
bool festivalCameoActiveToday();
FestivalId previewFestivalId();
bool isChristmasDayActive();
bool tryTriggerCameoByName(const String &name, bool withSound = true);
bool triggerChaiSipScene(bool withSound = true);
void eyesInit(uint32_t now);
void eyesUpdateAnim(uint32_t now);
bool isTriggeringIdleMood();
void resetIdleMoodTimer();
void updateIdleVariety();
void triggerTouchBlink(uint32_t now);
bool isIdleYawnActive();
