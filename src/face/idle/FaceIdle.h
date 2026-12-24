#pragma once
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
  CAMEO_COUNT
};

extern std::atomic<uint8_t> idleCameoType;
extern std::atomic<uint32_t> idleCameoStartAt;
extern float idleCameoWeight; // 0..1 smooth blend weight

uint32_t getIdleCameoDurationMs(IdleCameoType t);
bool triggerIdleCameo(IdleCameoType t, bool withSound = true, bool force = false);
bool tryTriggerCameoByName(const String &name, bool withSound = true);
bool triggerChaiSipScene(bool withSound = true);
void eyesInit(uint32_t now);
void eyesUpdateAnim(uint32_t now);
bool isTriggeringIdleMood();
void resetIdleMoodTimer();
void updateIdleVariety();
void triggerTouchBlink(uint32_t now);
bool isIdleYawnActive();
