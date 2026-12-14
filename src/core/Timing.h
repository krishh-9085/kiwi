#pragma once
#include <Arduino.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

void pumpUI();

extern std::atomic<uint32_t> lastProgressAt;
extern TaskHandle_t loopTaskHandle;
extern bool loopTaskWDTEnabled;

void serviceUi();
bool waitMs(uint32_t ms, bool (*cond)() = nullptr);
