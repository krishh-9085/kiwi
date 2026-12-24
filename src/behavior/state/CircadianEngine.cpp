#include "behavior/state/CircadianEngine.h"
#include "ai/stt/AiSttService.h"
#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "games/GamesMenu.h"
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
#include <atomic>

static std::atomic<bool> s_sleepLightActive{false};
static std::atomic<bool> s_pendingSleepSocketClose{false};
static std::atomic<uint32_t> s_sleepLightExitAt{0};

bool isSleepLightActive() {
  return s_sleepLightActive.load(std::memory_order_acquire);
}

uint32_t getSleepLightExitAt() {
  return s_sleepLightExitAt.load(std::memory_order_acquire);
}

static void closeIdleVoiceSocketsForSleep() {
  closeIdleGeminiTls();
  closeIdleTtsTls();
  closeIdleSttTls();
}

void sleepLightModeEnter(const char *reason) {
  bool expected = false;
  if (!s_sleepLightActive.compare_exchange_strong(expected, true,
                                                  std::memory_order_acq_rel)) {
    return;
  }
  Serial.printf("[SLEEP] Light mode on (reason=%s)\n", reason ? reason : "unknown");
  if (!busyProcessing && !isSpeechPlaying() && !ttsIsAsyncActive()) {
    s_pendingSleepSocketClose.store(false, std::memory_order_release);
    closeIdleVoiceSocketsForSleep();
  } else {
    s_pendingSleepSocketClose.store(true, std::memory_order_release);
  }
}

void sleepLightModeExit(const char *reason) {
  bool expected = true;
  if (!s_sleepLightActive.compare_exchange_strong(expected, false,
                                                  std::memory_order_acq_rel)) {
    return;
  }
  s_pendingSleepSocketClose.store(false, std::memory_order_release);
  s_sleepLightExitAt.store(millis(), std::memory_order_release);
  Serial.printf("[SLEEP] Light mode off (reason=%s)\n", reason ? reason : "unknown");
  prewarmVoiceTlsSequentialAsync();
}

void sleepLightServicePendingClose() {
  if (!s_pendingSleepSocketClose.load(std::memory_order_acquire))
    return;
  if (!isSleepLightActive()) {
    s_pendingSleepSocketClose.store(false, std::memory_order_release);
    return;
  }
  if (!busyProcessing && !isSpeechPlaying() && !ttsIsAsyncActive()) {
    s_pendingSleepSocketClose.store(false, std::memory_order_release);
    closeIdleVoiceSocketsForSleep();
  }
}

static bool s_prevInWindow = false;
static bool s_prevInWindowValid = false;
static time_t s_lastScheduleEpoch = 0;
static time_t s_manualWakeEpoch = 0;

// Item 0 (F58 gap): identify the active sleep window by its wake-end epoch
// so skip-tonight stays valid across midnight (23:00 -> 00:30) and expires at
// the morning edge or if the window/schedule changes.
static time_t s_skipTonightWakeEpoch = 0;

static int computeRawSecondsUntilScheduleWake();

static time_t computeCurrentSkipWakeEpoch() {
  if (!timeSynced)
    return 0;
  time_t nowEp = time(nullptr);
  if (nowEp <= 1700000000L)
    return 0;
  int secToWake = computeRawSecondsUntilScheduleWake();
  return (secToWake > 0) ? (nowEp + (time_t)secToWake) : 0;
}

static int startTotalMinutes() {
  // F57: validate schedule bounds inside CircadianEngine (never trust external config blindly)
  int h = circadianSleepStart;
  int m = circadianSleepStartMin;
  if (h < 0 || h > 23 || m < 0 || m > 59) {
    Serial.printf("[CIRCADIAN] WARN: invalid start time %d:%d -> clamping to 23:00\n", h, m);
    h = 23;
    m = 0;
  }
  return h * 60 + m;
}

static int endTotalMinutes() {
  int h = circadianSleepEnd;
  int m = circadianSleepEndMin;
  if (h < 0 || h > 23 || m < 0 || m > 59) {
    Serial.printf("[CIRCADIAN] WARN: invalid end time %d:%d -> clamping to 07:00\n", h, m);
    h = 7;
    m = 0;
  }
  return h * 60 + m;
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
  if (!isReminderRinging()) {
    scheduleSoundAt(millis() + 300UL, soundSleeping, "sleep_enter", 2);
  }
  sleepLightModeEnter("manual");
}

void wakeKiwiFromSleep(bool skipScheduleTonight, uint32_t tempWakeMs,
                       bool playWakeAnim) {
  sleepLightModeExit("wake");
  manualSleep = false;
  inCircadianSleep = false;
  s_manualWakeEpoch = 0;
  if (skipScheduleTonight && isCircadianScheduleActiveNow()) {
    circadianSkipTonight = true;
    s_skipTonightWakeEpoch = computeCurrentSkipWakeEpoch();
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
    // F57: reject empty or overly long digit strings to prevent integer overflow
    if (s.length() == 0 || s.length() > 4) return false;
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

  // Protect active conversation, TTS, games, or ringing alarms BEFORE any morning-wake edge.
  if (busyProcessing || gamesIsActive() || isRobotTimerRinging())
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

  if (circadianSkipTonight && s_skipTonightWakeEpoch > 0 && timeSynced) {
    time_t nowEpCheck = time(nullptr);
    if (nowEpCheck > 1700000000L && nowEpCheck >= s_skipTonightWakeEpoch) {
      circadianSkipTonight = false;
      s_skipTonightWakeEpoch = 0;
      Serial.println("[CIRCADIAN] Expired skip-tonight flag after sleep window ended");
    }
  }
  if (!ntpJumpedBack && s_prevInWindowValid && s_prevInWindow && !isSleepTime) {
    // Exited sleep window (Good morning edge): reset tonight-override and also
    // let an overnight manual sleep wake up cleanly on schedule.
    circadianSkipTonight = false;
    s_skipTonightWakeEpoch = 0;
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
      if (!isReminderRinging()) {
        scheduleSoundAt(millis() + 300UL, soundSleeping, "sleep_circadian", 2);
      }
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 5)) {
        Serial.printf("[CIRCADIAN] Bedtime reached (%02d:%02d). Entering sleep mode.\n",
                      timeinfo.tm_hour, timeinfo.tm_min);
      }
      sleepLightModeEnter("circadian");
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
      sleepLightModeExit("circadian_morning");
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
