#pragma once
#include <Arduino.h>
#include "core/CoreTypes.h"

void pumpUiWithoutWeb();
void pumpUI();
void triggerPetReaction();
void handleQuestion(const String &q);
bool didLastTurnEndWithQuestion();
Emotion detectVocalEmotion(const String &text);
