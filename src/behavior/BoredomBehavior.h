#pragma once
#include <Arduino.h>
#include "core/CoreTypes.h"

void resetBoredomInterval();
void checkAutonomousBoredom();
float getBoredomNormalized();
