#pragma once
#include <Arduino.h>

void drawClockScreen();
void drawWeatherScreen();
void drawEmailScreen();
void drawReminderScreen();
void drawTimerRingingScreen();
void drawBannerScreen();
void drawMessage(const char *l1, const char *l2 = "");
void showStatus(const char *l1, const char *l2, uint32_t ms);
void showBootInfo(uint32_t holdMs);
