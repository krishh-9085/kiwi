#pragma once
#include <Arduino.h>

void soundLevelResetListening();
void soundLevelUpdateListening(float batchMeanAbs, bool speechLocked);
float soundLevelGetListening();
bool soundLevelIsSpeechLocked();

