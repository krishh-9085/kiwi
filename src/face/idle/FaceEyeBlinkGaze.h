#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>
#include <stdint.h>

extern float eyeOpenAmt;
extern float eyeOpenAmtL;
extern float eyeOpenAmtR;
extern bool eyeBlinking;
extern uint32_t lastBlinkEndAt;
extern uint32_t lastGazeShiftAt;
constexpr uint32_t BLINK_REFRACTORY_MS = 350UL;
extern std::atomic<uint32_t> activeWinkEnd;
extern std::atomic<bool> activeWinkLeft;
extern float gazeMicroX;
extern float gazeMicroY;
extern std::atomic<uint32_t> nextIdleLookAt;

void startBlinkCycle(uint32_t now);
bool emotionSuppressesBlink(Emotion e);
void eyesInit(uint32_t now);
void eyesUpdateAnim(uint32_t now);
void triggerTouchBlink(uint32_t now);
void triggerTransitionBlink(uint32_t now);
