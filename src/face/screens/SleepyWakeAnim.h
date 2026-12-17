#pragma once
#include <Arduino.h>
#include <Adafruit_SSD1306.h>

void sleepyWakeStart(bool shortUserWake = false);
bool sleepyWakeIsActive();
void sleepyWakeCancel();
bool sleepyWakeTick(uint32_t now);
void sleepyWakeDraw(Adafruit_SSD1306 &d, uint32_t now);

void sleepyFallAsleepStart();
bool sleepyFallAsleepIsActive();
void sleepyFallAsleepCancel();
bool sleepyFallAsleepTick(uint32_t now);
void sleepyFallAsleepDraw(Adafruit_SSD1306 &d, uint32_t now);
