#pragma once
#include <Arduino.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include "core/CoreTypes.h"

extern std::atomic<bool> sttConnecting;

SemaphoreHandle_t getSttTlsMux();
void prewarmSttTlsAsync();
void resetSttPrewarmSkipLog();
bool closeIdleSttTls();
bool isSttTlsWarm();
SttCfg resolveStt();
String recordAndTranscribe(uint32_t recordSeconds,
                           uint32_t initialSilenceMs = 3000,
                           bool silentEntry = false);
