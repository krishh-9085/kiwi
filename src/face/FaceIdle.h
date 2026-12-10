#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>


extern std::atomic<uint32_t> nextIdleLookAt;
extern std::atomic<uint32_t> petMoodT0;
extern std::atomic<uint32_t> flourishT0;
extern int eyeOpenPct;   // 0..100 (kept for compatibility)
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
extern float idleSleepyDroop; // Gentle late-night heavy eyelid droop

void eyesInit(uint32_t now);
void eyesUpdateAnim(uint32_t now);
bool isTriggeringIdleMood();
void resetIdleMoodTimer();
void updateIdleVariety();
void triggerTouchBlink(uint32_t now);