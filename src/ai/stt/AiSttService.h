#pragma once
#include <Arduino.h>
#include <atomic>
#include "core/CoreTypes.h"

extern std::atomic<bool> sttConnecting;

void prewarmSttTlsAsync();
SttCfg resolveStt();
String recordAndTranscribe(uint32_t recordSeconds,
                           uint32_t initialSilenceMs = 3000,
                           bool silentEntry = false);
