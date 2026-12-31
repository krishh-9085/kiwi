#pragma once
#include <Arduino.h>

void drawClockScreen();
void drawWeatherScreen();
void drawReminderScreen();
void drawTimerRingingScreen();
void drawBannerScreen();
void drawMessage(const char *l1, const char *l2 = "");
void showStatus(const char *l1, const char *l2, uint32_t ms);
enum PowerUiMode : uint8_t {
  POWER_UI_SLEEP_READY = 0,
  POWER_UI_POWER_OFF = 1,
  POWER_UI_BLOCKED = 2
};
void showPowerHoldScreen(PowerUiMode mode, const char *subLine, uint32_t ms);
void showBootInfo(uint32_t holdMs);
void showApQrScreen(uint32_t holdMs = 30000UL);
void triggerVolumeOverlay(int volPercent, int delta);
bool isVolumeOverlayActive();
void drawVolumeOverlay();
