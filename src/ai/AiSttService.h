#pragma once
#include <Arduino.h>
#include "core/CoreTypes.h"

SttCfg resolveStt();
String recordAndTranscribe(uint32_t recordSeconds,
                           uint32_t initialSilenceMs = 3000,
                           bool silentEntry = false);
