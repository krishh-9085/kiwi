#include "behavior/state/CircadianEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"

static bool s_prevInWindow = false;
static bool s_prevInWindowValid = false;
static time_t s_lastScheduleEpoch = 0;
static time_t s_manualWakeEpoch = 0;

static int startTotalMinutes() {
  return circadianSleepStart * 60 + circadianSleepStartMin;
}

static int endTotalMinutes() {
  return circadianSleepEnd * 60 + circadianSleepEndMin;
}

bool isCircadianTempWakeActive() {
  if (circadianTempWakeUntil == 0)
    return false;
  return (int32_t)(circadianTempWakeUntil - millis()) > 0;
}

bool isCircadianScheduleActiveNow() {
  if (!circadianSleepEnabled || !timeSynced)
    return false;
  int startM = startTotalMinutes();
  int endM = endTotalMinutes();
  if (startM == endM)
    return false;

  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 10))
    return false;
  int curM = timeinfo.tm_hour * 60 + timeinfo.tm_min;
  if (startM > endM) {
    return (curM >= startM || curM < endM);
  }
  return (curM >= startM && curM < endM);
}

static int computeRawSecondsUntilScheduleWake() {
  if (!circadianSleepEnabled || !timeSynced)
    return 0;
  int startM = startTotalMinutes();
  int endM = endTotalMinutes();
  if (startM == endM)
    return 0;

  struct tm ti;
  if (!getLocalTime(&ti, 50)) {
    return 0;
  }
  int curSec = ti.tm_hour * 3600 + ti.tm_min * 60 + ti.tm_sec;
  int endSec = endM * 60;
  int secUntilEnd = (endSec <= curSec) ? ((24 * 3600 - curSec) + endSec)
                                       : (endSec - curSec);
  if (secUntilEnd <= 0)
    secUntilEnd = 24 * 3600;
  return secUntilEnd;
}

int computeSecondsUntilScheduleWake() {
  if (!circadianSleepEnabled || !timeSynced)
    return 0;
  int startM = startTotalMinutes();
  int endM = endTotalMinutes();
  if (startM == endM)
    return 0;

  int secUntilEnd = computeRawSecondsUntilScheduleWake();
  if (secUntilEnd <= 0)
    return 60;
  if (secUntilEnd < 60)
    secUntilEnd = 60;
  if (secUntilEnd > 24 * 3600)
    secUntilEnd = 24 * 3600;
  return secUntilEnd;
}

void startManualSleep() {
  manualSleep = true;
  inCircadianSleep = false;
  circadianSkipTonight = false;
  circadianTempWakeUntil = 0;
  s_manualWakeEpoch = 0;
  int secToWake = computeRawSecondsUntilScheduleWake();
  time_t nowEp = time(nullptr);
  if (secToWake > 0 && nowEp > 1700000000L) {
    s_manualWakeEpoch = nowEp + (time_t)secToWake;
  }
  showClockScreen = false;
  showWeatherScreen = false;
  bannerActive = false;
  emotionAutoReturnAt = 0;
  returnIdleAt = 0;
  sleepyWakeCancel();
  sleepyFallAsleepStart();
}

void wakeKiwiFromSleep(bool skipScheduleTonight, uint32_t tempWakeMs,
                       bool playWakeAnim) {
  manualSleep = false;
  inCircadianSleep = false;
  s_manualWakeEpoch = 0;
  if (skipScheduleTonight && isCircadianScheduleActiveNow()) {
    circadianSkipTonight = true;
  }
  if (tempWakeMs > 0) {
    uint32_t newUntil = millis() + tempWakeMs;
    if (newUntil == 0)
      newUntil = 1;
    circadianTempWakeUntil = newUntil;
  }
  sleepyFallAsleepCancel();
  setDisplayPower(true);
  setOledDim(false);
  updateDisplayBrightnessMode();
  setEmotion(EMOTION_IDLE);
  emotionAutoReturnAt = 0;
  returnIdleAt = 0;
  if (playWakeAnim) {
    sleepyWakeStart();
  }
}

void extendTempWakeIfActive(uint32_t extraMs) {
  if (circadianTempWakeUntil == 0)
    return;
  uint32_t now = millis();
  if ((int32_t)(circadianTempWakeUntil - now) > 0) {
    uint32_t newUntil = now + extraMs;
    if (newUntil == 0)
      newUntil = 1;
    if ((int32_t)(newUntil - circadianTempWakeUntil) > 0) {
      circadianTempWakeUntil = newUntil;
    }
  }
}

bool parseScheduleTimeString(const String &raw, int &outHour, int &outMin) {
  String v = raw;
  v.trim();
  v.toLowerCase();
  if (v.length() == 0)
    return false;

  bool isPm = false, isAm = false;
  if (v.endsWith("pm")) {
    isPm = true;
    v.remove(v.length() - 2);
    v.trim();
  } else if (v.endsWith("am")) {
    isAm = true;
    v.remove(v.length() - 2);
    v.trim();
  }
  if (v.length() == 0)
    return false;

  auto isAllDigits = [](const String &s) -> bool {
    if (s.length() == 0) return false;
    for (size_t i = 0; i < s.length(); i++) {
      if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
  };

  int colon = v.indexOf(':');
  int h = -1;
  int m = 0;
  if (colon > 0) {
    String hStr = v.substring(0, colon);
    String mStr = v.substring(colon + 1);
    hStr.trim();
    mStr.trim();
    if (!isAllDigits(hStr) || !isAllDigits(mStr))
      return false;
    h = hStr.toInt();
    m = mStr.toInt();
  } else {
    if (!isAllDigits(v))
      return false;
    h = v.toInt();
    m = outMin;
  }

  if (isAm || isPm) {
    if (h < 1 || h > 12) return false;
    if (isAm && h == 12) h = 0;
    else if (isPm && h != 12) h += 12;
  }
  if (h < 0 || h > 23 || m < 0 || m > 59)
    return false;
  outHour = h;
  outMin = m;
  return true;
}

void onCircadianScheduleChanged() {
  circadianSkipTonight = false;
  circadianTempWakeUntil = 0;
  s_prevInWindowValid = false;
  s_lastScheduleEpoch = 0;
  s_manualWakeEpoch = 0;

  if (!circadianSleepEnabled) {
    if (inCircadianSleep && !manualSleep) {
      wakeKiwiFromSleep(false, 0, true);
    } else {
      updateDisplayBrightnessMode();
    }
    return;
  }

  checkCircadianSleep();
  updateDisplayBrightnessMode();
}

void checkCircadianSleep() {
  uint32_t now = millis();
  static uint32_t s_lastMoodEnvSyncAt = 0;
  if (s_lastMoodEnvSyncAt == 0 || (uint32_t)(now - s_lastMoodEnvSyncAt) >= 5000UL) {
    s_lastMoodEnvSyncAt = now;
    int localH = 12;
    bool gotH = false;
    if (timeSynced) {
      struct tm tiEnv;
      if (getLocalTime(&tiEnv, 5)) {
        localH = tiEnv.tm_hour;
        gotH = true;
      }
    }
    bool wValid = (lastWeatherFetchAt != 0 && weatherCode >= 0);
    moodUpdateEnvironmentBiases(weatherCode, wValid, localH, gotH,
                                manualSleep || inCircadianSleep);
  }
  if (circadianTempWakeUntil != 0 &&
      (int32_t)(circadianTempWakeUntil - now) <= 0) {
    circadianTempWakeUntil = 0;
    updateDisplayBrightnessMode();
  }

  // Protect active conversation, TTS, or ringing alarms BEFORE any morning-wake edge.
  if (busyProcessing || isRobotTimerRinging())
    return;

  // Detect backward NTP clock corrections so crossing bedtime backwards doesn't
  // trigger a false morning wake or premature bedtime exit.
  time_t nowEp = time(nullptr);
  bool ntpJumpedBack = (timeSynced && s_lastScheduleEpoch > 1700000000L &&
                        nowEp > 1700000000L &&
                        (nowEp + 30L) < s_lastScheduleEpoch);
  if (ntpJumpedBack) {
    s_prevInWindowValid = false;
    Serial.println("[CIRCADIAN] Backward NTP step detected -> re-baselining schedule window");
  }
  if (timeSynced && nowEp > 1700000000L) {
    s_lastScheduleEpoch = nowEp;
  }

  bool isSleepTime = isCircadianScheduleActiveNow();
  // Bedtime hysteresis: if already in circadian sleep and a backward clock shift
  // put current time <= 15 min before bedtime start, remain asleep until bedtime passes
  // or morning wake arrives instead of oscillating sleep/wake.
  if (!isSleepTime && inCircadianSleep && circadianSleepEnabled && timeSynced) {
    struct tm ti;
    if (getLocalTime(&ti, 5)) {
      int curM = ti.tm_hour * 60 + ti.tm_min;
      int startM = startTotalMinutes();
      int minsBeforeBed = (startM - curM + 1440) % 1440;
      if (minsBeforeBed > 0 && minsBeforeBed <= 15) {
        isSleepTime = true;
      }
    }
  }

  if (!ntpJumpedBack && s_prevInWindowValid && s_prevInWindow && !isSleepTime) {
    // Exited sleep window (Good morning edge): reset tonight-override and also
    // let an overnight manual sleep wake up cleanly on schedule.
    circadianSkipTonight = false;
    if (manualSleep) {
      Serial.println("[CIRCADIAN] Wake At time reached during manual sleep -> Morning wake!");
      wakeKiwiFromSleep(false, 0, true);
      s_prevInWindow = isSleepTime;
      return;
    }
  }
  if (circadianSleepEnabled && timeSynced) {
    s_prevInWindow = isSleepTime;
    s_prevInWindowValid = true;
  }

  if (manualSleep) {
    if (circadianSleepEnabled && timeSynced &&
        startTotalMinutes() != endTotalMinutes() && nowEp > 1700000000L) {
      if (s_manualWakeEpoch == 0) {
        int secToWake = computeRawSecondsUntilScheduleWake();
        if (secToWake > 0) {
          s_manualWakeEpoch = nowEp + (time_t)secToWake;
        }
      } else if (nowEp >= s_manualWakeEpoch) {
        Serial.println("[CIRCADIAN] Scheduled wake epoch reached during manual sleep -> Morning wake!");
        s_prevInWindow = isSleepTime;
        s_prevInWindowValid = true;
        wakeKiwiFromSleep(false, 0, true);
        return;
      }
    }
    if (currentEmotion != EMOTION_SLEEPING && returnIdleAt == 0 &&
        emotionAutoReturnAt == 0 && !showClockScreen && !showWeatherScreen &&
        !showReminderScreen && !isReminderRinging() && !isRobotTimerRinging() &&
        !bannerActive && !sleepyFallAsleepIsActive() && !sleepyWakeIsActive()) {
      setEmotion(EMOTION_SLEEPING);
      updateDisplayBrightnessMode();
    }
    return;
  }

  if (!circadianSleepEnabled || !timeSynced) {
    if (inCircadianSleep) {
      wakeKiwiFromSleep(false, 0, true);
    }
    return;
  }

  if (isCircadianTempWakeActive() || circadianSkipTonight) {
    return;
  }

  if (isSleepTime) {
    if (!inCircadianSleep) {
      if (sleepyWakeIsActive()) {
        return;
      }
      inCircadianSleep = true;
      showClockScreen = false;
      showWeatherScreen = false;
      bannerActive = false;
      sleepyWakeCancel();
      sleepyFallAsleepStart();
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 5)) {
        Serial.printf("[CIRCADIAN] Bedtime reached (%02d:%02d). Entering sleep mode.\n",
                      timeinfo.tm_hour, timeinfo.tm_min);
      }
    } else if (currentEmotion != EMOTION_SLEEPING && returnIdleAt == 0 &&
               emotionAutoReturnAt == 0 && !showClockScreen &&
               !showWeatherScreen && !showReminderScreen &&
               !isReminderRinging() && !isRobotTimerRinging() &&
               !bannerActive && !sleepyFallAsleepIsActive() &&
               !sleepyWakeIsActive()) {
      setEmotion(EMOTION_SLEEPING);
      updateDisplayBrightnessMode();
    }
  } else {
    circadianSkipTonight = false;
    if (inCircadianSleep) {
      inCircadianSleep = false;
      sleepyFallAsleepCancel();
      updateDisplayBrightnessMode();
      sleepyWakeStart();
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 5)) {
        Serial.printf("[CIRCADIAN] Good morning! (%02d:%02d). Waking up.\n",
                      timeinfo.tm_hour, timeinfo.tm_min);
      }
    }
  }
}
