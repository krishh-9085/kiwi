#include "power/PowerManager.h"
#include "hardware/touch/TouchController.h"
#include "behavior/state/CircadianEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "config/ConfigManager.h"
#include "face/screens/BootWakeAnim.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include <DNSServer.h>
#include <WebServer.h>
#include <WiFi.h>
#include <driver/gpio.h>
#include <esp_ota_ops.h>
#include <esp_private/esp_clk.h>
#include <esp_rtc_time.h>
#include <esp_sleep.h>
#include <sys/time.h>
#include <time.h>

// ============================================================
// RTC PERSISTENT MEMORY (survives deep sleep)
// ============================================================
#define POWER_RTC_MAGIC 0x4B495749 // "KIWI"

RTC_DATA_ATTR uint32_t rtcMagic = 0;
RTC_DATA_ATTR uint8_t rtcSleepMode = 0;        // 0 = none, 1 = circadian deep, 2 = manual deep
RTC_DATA_ATTR uint64_t rtcEpochAtSleepUs = 0;   // epoch time in microseconds, if timeSynced
RTC_DATA_ATTR uint64_t rtcRtcTimeAtSleepUs = 0; // esp_rtc_get_time_us() at sleep start
RTC_DATA_ATTR uint8_t rtcWakeCyclesWithoutNtp = 0;

// ============================================================
// MODULE STATE
// ============================================================
bool suppressBootGreeting = false;
bool skipBootWakeAnim = false;
bool wakeFromDeepSleepWakeAnim = false;

static uint32_t currentCpuFreq = 240;
static uint32_t lastActivityAt = 0;
static uint32_t manualSleepElapsedSec = 0;
static uint64_t s_manualSleepStartRtcUs = 0;
static bool isOledDimmed = false;
static volatile bool s_inHardwareSleep = false;

static bool isOtaPendingCacheInitialized = false;
static bool s_otaPendingVerifyCached = false;

void initOtaPendingCache() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t otaState = ESP_OTA_IMG_UNDEFINED;
  s_otaPendingVerifyCached =
      (running != nullptr &&
       esp_ota_get_state_partition(running, &otaState) == ESP_OK &&
       otaState == ESP_OTA_IMG_PENDING_VERIFY);
  isOtaPendingCacheInitialized = true;
}

bool isOtaPendingVerify() {
  if (!isOtaPendingCacheInitialized) {
    initOtaPendingCache();
  }
  return s_otaPendingVerifyCached;
}

void clearOtaPendingVerify() {
  if (s_otaPendingVerifyCached) {
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err != ESP_OK) {
      Serial.printf("[POWER] WARN: esp_ota_mark_app_valid_cancel_rollback failed: 0x%x\n", err);
      isOtaPendingCacheInitialized = true;
      return;
    }
    Serial.println("[POWER] OTA firmware marked valid (rollback cancelled).");
  }
  isOtaPendingCacheInitialized = true;
  s_otaPendingVerifyCached = false;
}

bool powerIsHardwareSleeping() { return s_inHardwareSleep; }

// ============================================================
// SLEEP REQUEST GATE (Hardware Eco Deep/Light Sleep Only)
// ============================================================
bool powerIsSleepRequested() {
  if (!bootCompleted)
    return false;
  if (!ecoSleepEnabled)
    return false;
  if (!manualSleep && !inCircadianSleep)
    return false;
  if (busyProcessing || startRecording)
    return false;
  if (isRobotTimerActive() || isRobotTimerRinging() || isReminderRinging())
    return false;
  if (otaInProgress || isOtaTaskActive())
    return false;
  if (isWeatherFetchRunning())
    return false;
  if (isOtaPendingVerify()) {
    return false;
  }
  if (kiwiIsOutputting() || isTonePlaying())
    return false;
  if (sleepyFallAsleepIsActive() || sleepyWakeIsActive())
    return false;
  if (showClockScreen || showWeatherScreen || showEmailScreen ||
      showReminderScreen || bannerActive)
    return false;
  if (isCircadianTempWakeActive())
    return false;
  if (digitalRead(PIN_TOUCH_TOP) == HIGH)
    return false;
  uint32_t now = millis();
  if (now - lastWebRequestAt < 10000)
    return false;
  if (now - lastUserInteractionAt < 5000)
    return false;
  return true;
}

// ============================================================
// SLEEP EXECUTION (Light Sleep & Deep Sleep)
// ============================================================
static void enterLightSleep(uint64_t wakeUs, const char *reason) {
  s_inHardwareSleep = true;
  powerSetCpuFreq(160);
  setDisplayPower(false);
  rgbLedShow(0, 0, 0);
  audioSleepPrepare();

  bool apWasActive = apMode;
  if (apWasActive) {
    dnsServer.stop();
  }
  server.stop();
  WiFi.setSleep(true);

  Serial.printf("[POWER] Entering LIGHT sleep, reason=%s, wake_in=%llu s\n",
                reason, (unsigned long long)(wakeUs / 1000000ULL));
  Serial.flush();

  gpio_wakeup_enable((gpio_num_t)PIN_TOUCH_TOP, GPIO_INTR_HIGH_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup(wakeUs);

  bool hadLoopWdt = false;
#if CONFIG_AUTOSTART_ARDUINO
  extern bool loopTaskWDTEnabled;
  hadLoopWdt = loopTaskWDTEnabled;
  if (hadLoopWdt) {
    disableLoopWDT();
  }
#endif
  esp_err_t err = esp_light_sleep_start();
#if CONFIG_AUTOSTART_ARDUINO
  if (hadLoopWdt) {
    enableLoopWDT();
    feedLoopWDT();
  }
#endif
  if (err != ESP_OK) {
    Serial.printf("[POWER] esp_light_sleep_start failed: 0x%x\n", err);
  }

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  Serial.printf("[POWER] Woke from LIGHT sleep, cause=%d\n", (int)cause);

  audioSleepWake();

  if (apWasActive && apMode) {
    dnsServer.start(53, "*", apIP);
  }
  server.begin();

  if (wifiSSID.length() > 0 && WiFi.status() != WL_CONNECTED) {
    Serial.println("[POWER] WiFi disconnected after light sleep, reconnecting...");
    WiFi.reconnect();
  }

  if (cause == ESP_SLEEP_WAKEUP_GPIO) {
    s_inHardwareSleep = false;
    WiFi.setSleep(false);
    Serial.println("[POWER] Touch wake routine (light sleep): waking briefly");
    wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, true);
    resyncTouch();
    powerNotifyActivity();
  } else if (cause == ESP_SLEEP_WAKEUP_TIMER) {
    if (manualSleep && s_manualSleepStartRtcUs > 0) {
      uint64_t nowRtc = esp_rtc_get_time_us();
      manualSleepElapsedSec = (nowRtc > s_manualSleepStartRtcUs)
          ? (uint32_t)((nowRtc - s_manualSleepStartRtcUs) / 1000000ULL)
          : 0;
      Serial.printf("[POWER] Manual light sleep elapsed: %lu s (max=%lu s)\n",
                    (unsigned long)manualSleepElapsedSec,
                    (unsigned long)(MANUAL_LIGHT_SLEEP_MAX_MIN * 60));
    }
    s_inHardwareSleep = false;
    WiFi.setSleep(false);
    // Keep OLED off if still in sleep mode (prevents 1-minute timer wake flash)
    if (!powerIsSleepRequested() || isRobotTimerRinging() ||
        isReminderRinging() || getNextReminderSeconds() == 1) {
      isOledDimmed = false;
      setDisplayPower(true);
      setOledDim(false);
      updateDisplayBrightnessMode();
    }
  } else {
    s_inHardwareSleep = false;
    WiFi.setSleep(false);
    // Keep OLED off if still in sleep mode (prevents 1-minute timer wake flash)
    if (!powerIsSleepRequested() || isRobotTimerRinging() ||
        isReminderRinging() || getNextReminderSeconds() == 1) {
      isOledDimmed = false;
      setDisplayPower(true);
      setOledDim(false);
      updateDisplayBrightnessMode();
    }
  }
}

static uint64_t computeDeepSleepWakeUs(int scheduleSec, bool allowFallbackMax) {
  static constexpr uint32_t kManualDeepMaxSec = 8UL * 3600UL;
  uint32_t remSec = getNextReminderSeconds();
  if (remSec == 1) {
    // Reminder is due right now — do not enter deep sleep
    return 0ULL;
  }
  uint32_t wakeSec = (scheduleSec > 0) ? (uint32_t)scheduleSec
                                       : (allowFallbackMax ? kManualDeepMaxSec : 0);
  if (wakeSec > kManualDeepMaxSec) {
    wakeSec = kManualDeepMaxSec;
  }
  if (remSec > 0 && (wakeSec == 0 || remSec < wakeSec)) {
    wakeSec = remSec;
  }
  if (wakeSec == 0 && allowFallbackMax) {
    wakeSec = kManualDeepMaxSec;
  }
  return (wakeSec > 0) ? ((uint64_t)wakeSec * 1000000ULL) : 0ULL;
}

static void saveDeepSleepRtcState(uint8_t mode) {
  rtcMagic = POWER_RTC_MAGIC;
  rtcSleepMode = mode;
  if (timeSynced) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    rtcEpochAtSleepUs = (uint64_t)tv.tv_sec * 1000000ULL + tv.tv_usec;
    if (!timeApproxFromRtc) {
      rtcWakeCyclesWithoutNtp = 0;
    }
  } else {
    rtcEpochAtSleepUs = 0;
    rtcWakeCyclesWithoutNtp = 0;
  }
  rtcRtcTimeAtSleepUs = esp_rtc_get_time_us();
}

static void reenterDeepSleepFromBoot(uint8_t mode, uint64_t wakeUs, const char *reason) {
  saveDeepSleepRtcState(mode);
  if (wakeUs > 0) {
    Serial.printf("[POWER] Re-entering DEEP sleep (boot fast path), reason=%s, wake_in=%llu s\n",
                  reason, (unsigned long long)(wakeUs / 1000000ULL));
    esp_sleep_enable_timer_wakeup(wakeUs);
  } else {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    Serial.printf("[POWER] Re-entering DEEP sleep (boot fast path), reason=%s, wake_in=none\n", reason);
  }
  Serial.flush();
  armTouchDeepSleepWakeup();
  esp_deep_sleep_start();
}

static void enterDeepSleep(uint8_t mode, uint64_t wakeUs, const char *reason) {
  s_inHardwareSleep = true;
  if (isConfigDirty()) {
    saveConfigImmediate();
  }
  powerSetCpuFreq(160);
  setDisplayPower(false);
  rgbLedShow(0, 0, 0);
  audioSleepPrepare();

  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  dnsServer.stop();
  server.stop();

  saveDeepSleepRtcState(mode);

  if (wakeUs > 0) {
    Serial.printf("[POWER] Entering DEEP sleep, reason=%s, wake_in=%llu s\n",
                  reason, (unsigned long long)(wakeUs / 1000000ULL));
    esp_sleep_enable_timer_wakeup(wakeUs);
  } else {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    Serial.printf("[POWER] Entering DEEP sleep, reason=%s, wake_in=none\n", reason);
  }
  Serial.flush();

  armTouchDeepSleepWakeup();
  esp_deep_sleep_start();
}

// ============================================================
// BOOT INITIALIZATION
// ============================================================
void powerInit() {
  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  Serial.printf("[POWER] Booting, wakeup_cause=%d, rtcMagic=0x%08lX\n",
                (int)cause, (unsigned long)rtcMagic);

  // Restore configured timezone early so localtime() matches user's zone
  applyConfiguredTimezone();

  if (cause != ESP_SLEEP_WAKEUP_UNDEFINED && rtcMagic == POWER_RTC_MAGIC) {
    uint64_t nowRtcUs = esp_rtc_get_time_us();
    uint64_t elapsedUs = (nowRtcUs > rtcRtcTimeAtSleepUs) ? (nowRtcUs - rtcRtcTimeAtSleepUs) : 0;
    if (rtcEpochAtSleepUs > 0) {
      uint64_t newEpochUs = rtcEpochAtSleepUs + elapsedUs;
      struct timeval tv;
      tv.tv_sec = (time_t)(newEpochUs / 1000000ULL);
      tv.tv_usec = (suseconds_t)(newEpochUs % 1000000ULL);
      settimeofday(&tv, nullptr);
      timeSynced = true;
      timeApproxFromRtc = true;
      ntpNeedsRefresh = true;
      if (rtcWakeCyclesWithoutNtp < 255) {
        rtcWakeCyclesWithoutNtp++;
      }
      Serial.printf("[POWER] Wall-clock time restored from RTC: elapsed=%llu s, unverifiedCycles=%u (NTP refresh queued)\n",
                    (unsigned long long)(elapsedUs / 1000000ULL),
                    (unsigned)rtcWakeCyclesWithoutNtp);
    }

    if (rtcSleepMode == 1) {
      inCircadianSleep = true;
      manualSleep = false;
    } else if (rtcSleepMode == 2) {
      manualSleep = true;
      inCircadianSleep = false;
    }

    if (cause == ESP_SLEEP_WAKEUP_TIMER) {
      bool inWindow = isCircadianScheduleActiveNow();
      uint32_t nextRemSec = getNextReminderSeconds();
      bool reminderDueSoon = (nextRemSec > 0 && nextRemSec <= 15);
      if (timeSynced && inWindow && !reminderDueSoon && (rtcSleepMode == 1 || rtcSleepMode == 2)) {
        if (wifiSSID.length() == 0 || rtcWakeCyclesWithoutNtp < 6) {
          Serial.println("[POWER] Timer woke within circadian sleep window. Returning to deep sleep.");
          int secUntilEnd = computeSecondsUntilScheduleWake();
          uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, rtcSleepMode == 2);
          if (wakeUs > 0) {
            reenterDeepSleepFromBoot(rtcSleepMode, wakeUs, "circadian_reenter");
          }
        } else {
          Serial.println("[POWER] 6 RTC sleep cycles elapsed without NTP; staying awake 30s to resync clock.");
          suppressBootGreeting = true;
          skipBootWakeAnim = true;
          bootWakeForceDone();
          wakeFromDeepSleepWakeAnim = false;
          circadianTempWakeUntil = millis() + 30000UL;
          lastActivityAt = millis();
          return;
        }
      }
      Serial.println("[POWER] Scheduled sleep window finished (or time unsynced). Waking up.");
      inCircadianSleep = false;
      manualSleep = false;
      rtcSleepMode = 0;
      rtcMagic = 0;
      suppressBootGreeting = !greetingsEnabled;
      skipBootWakeAnim = true;
      bootWakeForceDone();
      wakeFromDeepSleepWakeAnim = true;
      circadianTempWakeUntil = millis() + CIRCADIAN_TEMP_WAKE_MS;
    } else if (cause == ESP_SLEEP_WAKEUP_GPIO || cause == ESP_SLEEP_WAKEUP_EXT0) {
      Serial.println("[POWER] Deep sleep wake by touch: Waking up with sleepy wake anim.");
      inCircadianSleep = false;
      manualSleep = false;
      rtcSleepMode = 0;
      rtcMagic = 0;
      suppressBootGreeting = true;
      skipBootWakeAnim = true;
      bootWakeForceDone();
      wakeFromDeepSleepWakeAnim = true;
      circadianTempWakeUntil = millis() + CIRCADIAN_TEMP_WAKE_MS;
    }
  } else {
    rtcMagic = 0;
    rtcSleepMode = 0;
    suppressBootGreeting = false;
    skipBootWakeAnim = false;
    circadianTempWakeUntil = millis() + 30000;
  }
  lastActivityAt = millis();
}

// ============================================================
// MAIN LOOP UPDATE
// ============================================================
void powerUpdate() {
  uint32_t now = millis();

  if (wakeFromDeepSleepWakeAnim) {
    wakeFromDeepSleepWakeAnim = false;
    resyncTouch();
    setDisplayPower(true);
    setOledDim(false);
    updateDisplayBrightnessMode();
    sleepyWakeStart(true);
    Serial.println("[POWER] Starting sleepy wake animation after wake from deep sleep!");
  }

  if (!manualSleep) {
    manualSleepElapsedSec = 0;
    s_manualSleepStartRtcUs = 0;
  } else {
    if (s_manualSleepStartRtcUs == 0) {
      s_manualSleepStartRtcUs = esp_rtc_get_time_us();
    } else {
      uint64_t nowRtc = esp_rtc_get_time_us();
      manualSleepElapsedSec = (nowRtc > s_manualSleepStartRtcUs)
          ? (uint32_t)((nowRtc - s_manualSleepStartRtcUs) / 1000000ULL)
          : 0;
    }
  }

  // --- PART A: Eco Hardware Sleep Check & Entry ---
  if (powerIsSleepRequested()) {
    if (manualSleep) {
      if (manualSleepElapsedSec >= (MANUAL_LIGHT_SLEEP_MAX_MIN * 60)) {
        int secUntilEnd = (circadianSleepEnabled && timeSynced)
                              ? computeSecondsUntilScheduleWake()
                              : 0;
        uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, true);
        enterDeepSleep(2, wakeUs, "manual_deep_after_timeout");
      } else {
        uint32_t remSec = getNextReminderSeconds();
        uint64_t lightUs = (remSec > 0 && remSec < 60)
                               ? ((uint64_t)remSec * 1000000ULL)
                               : 60000000ULL;
        enterLightSleep(lightUs, "manual_light");
        return;
      }
    } else if (isCircadianScheduleActiveNow()) {
      int secUntilEnd = computeSecondsUntilScheduleWake();
      uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, false);
      if (wakeUs > 0) {
        enterDeepSleep(1, wakeUs, "circadian_schedule");
      }
    } else if (inCircadianSleep && !timeSynced) {
      uint32_t remSec = getNextReminderSeconds();
      uint64_t lightUs = (remSec > 0 && remSec < 60)
                             ? ((uint64_t)remSec * 1000000ULL)
                             : 60000000ULL;
      enterLightSleep(lightUs, "circadian_nosync");
      return;
    }
  }

  // --- PART B: Idle OLED Dimming (60 s, toggleable via idleDimEnabled) ---
  if (!idleDimEnabled) {
    if (isOledDimmed) {
      isOledDimmed = false;
      setOledDim(false);
      if (currentCpuFreq < 160) {
        powerSetCpuFreq(160);
      }
      Serial.println("[POWER] Idle OLED dim disabled -> setOledDim(false)");
    }
  } else {
    bool faceActivity =
        ((now - lastUserInteractionAt) < 60000) || kiwiIsOutputting() ||
        busyProcessing || startRecording ||
        sleepyWakeIsActive() || sleepyFallAsleepIsActive() ||
        showClockScreen || showWeatherScreen || showEmailScreen ||
        showReminderScreen || isReminderRinging() || isRobotTimerRinging() ||
        bannerActive;

    if (faceActivity) {
      if (isOledDimmed) {
        isOledDimmed = false;
        setOledDim(false);
        if (currentCpuFreq < 160) {
          powerSetCpuFreq(160);
        }
        Serial.println("[POWER] Face activity resumed -> setOledDim(false)");
      }
    } else {
      if (!isOledDimmed && !inCircadianSleep && !manualSleep) {
        isOledDimmed = true;
        setOledDim(true);
        Serial.println("[POWER] Face idle for 60s -> setOledDim(true)");
      }
    }
  }

  // --- PART C: CPU Frequency Scaling (80 MHz / 160 MHz / 240 MHz) ---
  bool needTurbo = busyProcessing || startRecording || isTonePlaying() ||
                   isSpeechPlaying() || otaInProgress;
  bool sleepQuiet = (inCircadianSleep || manualSleep) &&
                    !sleepyFallAsleepIsActive() && !sleepyWakeIsActive() &&
                    !showClockScreen && !showWeatherScreen &&
                    !showEmailScreen && !showReminderScreen;
  bool canDropTo80 = (!displayPowerState || isOledDimmed || sleepQuiet) &&
                     !(wakeWordEnabled && wakeWordIsListening()) &&
                     !kiwiIsOutputting() && !isTonePlaying() &&
                     !busyProcessing && !startRecording &&
                     (now - lastWebRequestAt >= 2000) &&
                     !isRobotTimerRinging() && !isReminderRinging() &&
                     (now - lastActivityAt >= 10000);

  if (needTurbo) {
    if (currentCpuFreq != 240) {
      powerSetCpuFreq(240);
    }
  } else if (canDropTo80) {
    if (currentCpuFreq != 80) {
      powerSetCpuFreq(80);
    }
  } else {
    if (currentCpuFreq != 160) {
      powerSetCpuFreq(160);
    }
  }

  // Enable Wi-Fi modem sleep during quiet Desk Sleep to trim idle RX current
  // without adding latency while awake.
  static bool s_wifiQuietModemSleep = false;
  bool wantQuietWifiPs =
      sleepQuiet && (WiFi.status() == WL_CONNECTED) && !apMode &&
      !busyProcessing && !startRecording && !otaInProgress &&
      (now - lastWebRequestAt >= 3000);
  if (wantQuietWifiPs != s_wifiQuietModemSleep) {
    s_wifiQuietModemSleep = wantQuietWifiPs;
    WiFi.setSleep(wantQuietWifiPs);
  }
}

// ============================================================
// CPU FREQUENCY MANAGEMENT
// ============================================================
void powerNotifyActivity() {
  lastActivityAt = millis();
  if (currentCpuFreq < 160) {
    powerSetCpuFreq(160);
  }
}

void powerSetCpuFreq(uint32_t mhz) {
  if (mhz == currentCpuFreq)
    return;
  if (mhz != 80 && mhz != 160 && mhz != 240)
    return;

  setCpuFrequencyMhz(mhz);
  currentCpuFreq = getCpuFrequencyMhz();
  Serial.printf("[POWER] CPU freq changed to %lu MHz (esp_clk_cpu_freq=%d Hz)\n",
                (unsigned long)currentCpuFreq, esp_clk_cpu_freq());
}

uint32_t powerGetCpuFreq() {
  return currentCpuFreq;
}
