#pragma once
#include <Arduino.h>
#include "core/CoreTypes.h"

extern TouchSensor touchT;

void initTouch();
bool armTouchDeepSleepWakeup();
void resyncTouch();
void updateTouch();
bool isTickleActive();
float getTopTouchHoldProgress();
extern uint32_t lastTickleTriggeredAt;
