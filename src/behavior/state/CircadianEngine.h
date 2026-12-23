#pragma once
#include <Arduino.h>
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"

void checkCircadianSleep();
bool isCircadianScheduleActiveNow();
int computeSecondsUntilScheduleWake();
bool isCircadianTempWakeActive();

void startManualSleep();
void wakeKiwiFromSleep(bool skipScheduleTonight,
                       uint32_t tempWakeMs = CIRCADIAN_TEMP_WAKE_MS,
                       bool playWakeAnim = true);
void extendTempWakeIfActive(uint32_t extraMs = CIRCADIAN_TEMP_WAKE_MS);
void onCircadianScheduleChanged();
bool parseScheduleTimeString(const String &raw, int &outHour, int &outMin);

void sleepLightModeEnter(const char *reason);
void sleepLightModeExit(const char *reason);
bool isSleepLightActive();
void sleepLightServicePendingClose();
uint32_t getSleepLightExitAt();

enum KiwiDayPeriod : uint8_t {
  DAY_PERIOD_MORNING = 0,   // 05:00 .. 11:59
  DAY_PERIOD_AFTERNOON = 1, // 12:00 .. 16:59
  DAY_PERIOD_EVENING = 2,   // 17:00 .. 20:59
  DAY_PERIOD_NIGHT = 3      // 21:00 .. 04:59
};

inline KiwiDayPeriod getKiwiDayPeriod(int hour) {
  if (hour >= 5 && hour < 12)
    return DAY_PERIOD_MORNING;
  if (hour >= 12 && hour < 17)
    return DAY_PERIOD_AFTERNOON;
  if (hour >= 17 && hour < 21)
    return DAY_PERIOD_EVENING;
  return DAY_PERIOD_NIGHT;
}

inline int getKiwiDayPeriodMinutesIn(int hour, int min) {
  KiwiDayPeriod p = getKiwiDayPeriod(hour);
  switch (p) {
  case DAY_PERIOD_MORNING:
    return (hour - 5) * 60 + min;
  case DAY_PERIOD_AFTERNOON:
    return (hour - 12) * 60 + min;
  case DAY_PERIOD_EVENING:
    return (hour - 17) * 60 + min;
  case DAY_PERIOD_NIGHT:
  default:
    return ((hour >= 21) ? (hour - 21) : (hour + 3)) * 60 + min;
  }
}
