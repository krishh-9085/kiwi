#include "power/PowerManager.h"
#include "games/GamesMenu.h"
#include "core/KiwiLog.h"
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
#include "face/screens/FaceScreens.h"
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

static constexpr uint8_t kRtcModePowerOff = 3;

RTC_DATA_ATTR uint32_t rtcMagic = 0;
RTC_DATA_ATTR uint8_t rtcSleepMode = 0;        // 0 = none, 1 = circadian deep, 2 = manual deep, 3 = power off
RTC_DATA_ATTR uint64_t rtcEpochAtSleepUs = 0;   // epoch time in microseconds, if timeSynced
RTC_DATA_ATTR uint64_t rtcRtcTimeAtSleepUs = 0; // esp_rtc_get_time_us() at sleep start
RTC_DATA_ATTR uint8_t rtcWakeCyclesWithoutNtp = 0;

static bool s_powerOnGatePassed = false;

// ============================================================
// MODULE STATE
// ============================================================
bool suppressBootGreeting = false;
bool skipBootWakeAnim = false;
bool wakeFromDeepSleepWakeAnim = false;

static std::atomic<uint32_t> currentCpuFreq{240};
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

static std::atomic<uint32_t> s_lastVoiceTurnEndedAt{0};
static std::atomic<bool> s_bgDeferLogged{false};

void powerMarkVoiceTurnEnded() {
  uint32_t now = millis();
  s_lastVoiceTurnEndedAt.store(now == 0 ? 1 : now, std::memory_order_release);
  s_bgDeferLogged.store(false, std::memory_order_relaxed);
}

bool shouldDeferBgFetch() {
  uint32_t lastEnd = s_lastVoiceTurnEndedAt.load(std::memory_order_acquire);
  bool inCooldown = (lastEnd != 0 && (uint32_t)(millis() - lastEnd) < 3000UL);
  if (busyProcessing || startRecording || kiwiIsOutputting() ||
      gamesIsActive() || inCooldown) {
    bool expected = false;
    if (s_bgDeferLogged.compare_exchange_strong(expected, true,
                                                std::memory_order_acq_rel)) {
      Serial.println("[BG] deferred during voice turn");
    }
    return true;
  }
  return false;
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
  if (showClockScreen || showWeatherScreen ||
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
static bool confirmTouchSleepWakeHold() {
  pinMode(PIN_TOUCH_TOP, INPUT_PULLDOWN);
  pinMode(PIN_RGB_LED, OUTPUT);
  uint32_t startMs = millis();
  uint32_t lowSinceMs = 0;
  for (;;) {
    uint32_t now = millis();
    if (digitalRead(PIN_TOUCH_TOP) == HIGH) {
      lowSinceMs = 0;
      uint32_t heldMs = (uint32_t)(now - startMs);
      uint32_t prog = (heldMs >= TOUCH_SLEEP_WAKE_HOLD_MS)
                          ? 100UL
                          : (heldMs * 100UL) / TOUCH_SLEEP_WAKE_HOLD_MS;
      uint8_t lv = (uint8_t)(24U + (prog * 48U) / 100U);
      rgbLedWrite(PIN_RGB_LED, lv, lv, lv);
      if (heldMs >= TOUCH_SLEEP_WAKE_HOLD_MS) {
        rgbLedWrite(PIN_RGB_LED, 0, 40, 0);
        delay(120);
        rgbLedWrite(PIN_RGB_LED, 0, 0, 0);
        return true;
      }
    } else {
      if (lowSinceMs == 0) {
        lowSinceMs = now;
      } else if ((uint32_t)(now - lowSinceMs) > POWER_ON_RELEASE_GRACE_MS) {
        rgbLedWrite(PIN_RGB_LED, 0, 0, 0);
        return false;
      }
    }
    delay(10);
  }
}

static void enterLightSleep(uint64_t wakeUs, const char *reason) {
  s_inHardwareSleep = true;
  powerSetCpuFreq(160);
  setDisplayPower(false);
  rgbLedShow(0, 0, 0);
  if (!audioSleepPrepare()) {
    audioSleepWake();
    updateDisplayBrightnessMode();
    s_inHardwareSleep = false;
    Serial.println("[POWER] Light sleep aborted, audio prepare failed");
    return;
  }

  bool apWasActive = apMode;
  if (apWasActive) {
    dnsServer.stop();
  }
  server.stop();
  WiFi.setSleep(true);

  Serial.printf("[POWER] Entering LIGHT sleep, reason=%s, wake_in=%llu s\n",
                reason, (unsigned long long)(wakeUs / 1000000ULL));
  Serial.flush();

  esp_sleep_wakeup_cause_t cause = ESP_SLEEP_WAKEUP_UNDEFINED;
  for (;;) {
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

    cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_GPIO) {
      if (!confirmTouchSleepWakeHold()) {
        Serial.println("[POWER] Light sleep short tap ignored; returning to light sleep");
        Serial.flush();
        continue;
      }
    }
    break;
  }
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
    uint32_t wakeRemSec = getNextReminderSeconds();
    if (!powerIsSleepRequested() || isRobotTimerRinging() ||
        isReminderRinging() || (wakeRemSec > 0 && wakeRemSec <= 75UL)) {
      isOledDimmed = false;
      setDisplayPower(true);
      setOledDim(false);
      updateDisplayBrightnessMode();
    }
  } else {
    s_inHardwareSleep = false;
    WiFi.setSleep(false);
    // Keep OLED off if still in sleep mode (prevents 1-minute timer wake flash)
    uint32_t wakeRemSec = getNextReminderSeconds();
    if (!powerIsSleepRequested() || isRobotTimerRinging() ||
        isReminderRinging() || (wakeRemSec > 0 && wakeRemSec <= 75UL)) {
      isOledDimmed = false;
      setDisplayPower(true);
      setOledDim(false);
      updateDisplayBrightnessMode();
    }
  }
}

// H54: Wake 75s before a reminder so boot + WiFi + NTP complete before it rings.
static constexpr uint32_t kReminderWakeMarginSec = 75UL;

static uint64_t computeDeepSleepWakeUs(int scheduleSec, bool allowFallbackMax) {
  static constexpr uint32_t kManualDeepMaxSec = 8UL * 3600UL;
  uint32_t remSec = getNextReminderSeconds();
  if (remSec > 0 && remSec <= kReminderWakeMarginSec) {
    // Reminder due within boot/setup margin — stay awake instead of deep sleeping
    return 0ULL;
  }
  uint32_t wakeSec = (scheduleSec > 0) ? (uint32_t)scheduleSec
                                       : (allowFallbackMax ? kManualDeepMaxSec : 0);
  if (wakeSec > kManualDeepMaxSec) {
    wakeSec = kManualDeepMaxSec;
  }
  if (remSec > kReminderWakeMarginSec) {
    uint32_t remWakeSec = remSec - kReminderWakeMarginSec;
    if (wakeSec == 0 || remWakeSec < wakeSec) {
      wakeSec = remWakeSec;
    }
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
  if (!audioSleepPrepare()) {
    delay(50);
    if (!audioSleepPrepare()) {
      Serial.println("[POWER] Deep sleep continuing despite audio prepare failure");
    }
  }

  // HI18: explicitly pass eraseap=false so stored STA credentials are never erased
  WiFi.disconnect(true, false);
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

  if (mode == kRtcModePowerOff) {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
    if (!armTouchDeepSleepWakeup()) {
      esp_sleep_enable_timer_wakeup(300ULL * 1000000ULL);
      Serial.println("[POWER] WARN: touch pin stuck HIGH, arming 300 s checkpoint");
    }
  } else {
    armTouchDeepSleepWakeup();
  }
  esp_deep_sleep_start();
}

bool powerOffNow() {
  const char *blockReason = nullptr;
  if (busyProcessing)
    blockReason = "busy";
  else if (startRecording)
    blockReason = "recording";
  else if (isSpeechPlaying())
    blockReason = "speech";
  else if (isReminderRinging())
    blockReason = "reminder_ringing";
  else if (isRobotTimerRinging())
    blockReason = "timer_ringing";
  else if (isRobotTimerActive())
    blockReason = "timer_active";
  else if (otaInProgress || isOtaTaskActive())
    blockReason = "ota";
  else if (gamesIsActive())
    blockReason = "game_active";
  else if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive() ||
           sleepyWakeIsActive())
    blockReason = "sleep_transition";

  if (blockReason) {
    Serial.printf("[POWER] Power off blocked: %s\n", blockReason);
    return false;
  }

  Serial.println("[POWER] Power off requested (touch hold)");
  toneStop();
  cancelScheduledSounds();
  showClockScreen = false;
  showWeatherScreen = false;

  bool hasRem = (getNextReminderSeconds() > 0);
  const char *subLine = hasRem ? "Alarms paused!" : "Release touch";
  showPowerHoldScreen(POWER_UI_POWER_OFF, subLine, 1400);
  soundDismiss();
  rgbLedShow(60, 0, 0);

  uint32_t waitStart = millis();
  uint32_t lastRefresh = waitStart;
  bool timedOut = false;
  while (digitalRead(PIN_TOUCH_TOP) == HIGH) {
    uint32_t now = millis();
    if ((uint32_t)(now - waitStart) >= POWER_OFF_RELEASE_WAIT_MAX_MS) {
      timedOut = true;
      break;
    }
    if ((uint32_t)(now - lastRefresh) >= 1000UL) {
      lastRefresh = now;
      showPowerHoldScreen(POWER_UI_POWER_OFF, subLine, 1400);
    }
    updateTonePlayer();
    delay(10);
  }

  if (!timedOut) {
    showPowerHoldScreen(POWER_UI_POWER_OFF, "Shutting down...", 600);
    uint32_t offMsgStart = millis();
    while ((uint32_t)(millis() - offMsgStart) < 600UL) {
      updateTonePlayer();
      delay(10);
    }
  }

  enterDeepSleep(kRtcModePowerOff, 0, "touch_power_off");
  return true;
}

void powerOffWakeGateEarly() {
  if (rtcMagic != POWER_RTC_MAGIC || rtcSleepMode != kRtcModePowerOff) {
    return;
  }

  auto reenterPowerOffFromBoot = [&](uint64_t wakeUs, const char *reason) {
    uint64_t nowRtcUs = esp_rtc_get_time_us();
    if (rtcEpochAtSleepUs > 0 && nowRtcUs > rtcRtcTimeAtSleepUs) {
      rtcEpochAtSleepUs += (nowRtcUs - rtcRtcTimeAtSleepUs);
    }
    rtcRtcTimeAtSleepUs = nowRtcUs;
    rtcMagic = POWER_RTC_MAGIC;
    rtcSleepMode = kRtcModePowerOff;
    if (wakeUs > 0) {
      esp_sleep_enable_timer_wakeup(wakeUs);
    } else {
      esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    }
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_EXT1);
    if (!armTouchDeepSleepWakeup()) {
      esp_sleep_enable_timer_wakeup(300ULL * 1000000ULL);
      Serial.println("[POWER] WARN: touch pin stuck HIGH, arming 300 s checkpoint");
    }
    Serial.printf("[POWER] Returning to power off (%s)\n", reason);
    Serial.flush();
    esp_deep_sleep_start();
  };

  esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (cause == ESP_SLEEP_WAKEUP_TIMER) {
    pinMode(PIN_TOUCH_TOP, INPUT_PULLDOWN);
    if (digitalRead(PIN_TOUCH_TOP) == HIGH) {
      pinMode(PIN_RGB_LED, OUTPUT);
      rgbLedWrite(PIN_RGB_LED, 24, 0, 0);
      uint32_t waitStart = millis();
      while (digitalRead(PIN_TOUCH_TOP) == HIGH &&
             (uint32_t)(millis() - waitStart) < POWER_OFF_RELEASE_WAIT_MAX_MS) {
        delay(10);
      }
      rgbLedWrite(PIN_RGB_LED, 0, 0, 0);
    }
    reenterPowerOffFromBoot(0, "timer_checkpoint");
    return;
  }

  if (cause == ESP_SLEEP_WAKEUP_GPIO || cause == ESP_SLEEP_WAKEUP_EXT0) {
    pinMode(PIN_TOUCH_TOP, INPUT_PULLDOWN);
    pinMode(PIN_RGB_LED, OUTPUT);
    uint32_t startMs = millis();
    uint32_t lowSinceMs = 0;
    for (;;) {
      uint32_t now = millis();
      if (digitalRead(PIN_TOUCH_TOP) == HIGH) {
        lowSinceMs = 0;
        uint32_t heldMs = (uint32_t)(now - startMs);
        uint32_t prog = (heldMs >= POWER_ON_HOLD_MS)
                            ? 100UL
                            : (heldMs * 100UL) / POWER_ON_HOLD_MS;
        uint8_t lv = (uint8_t)(24U + (prog * 48U) / 100U);
        rgbLedWrite(PIN_RGB_LED, lv, lv, lv);
        if (heldMs >= POWER_ON_HOLD_MS) {
          s_powerOnGatePassed = true;
          rgbLedWrite(PIN_RGB_LED, 0, 40, 0);
          delay(120);
          rgbLedWrite(PIN_RGB_LED, 0, 0, 0);
          Serial.println("[POWER] Power on confirmed (touch hold)");
          return;
        }
      } else {
        if (lowSinceMs == 0) {
          lowSinceMs = now;
        } else if ((uint32_t)(now - lowSinceMs) > POWER_ON_RELEASE_GRACE_MS) {
          rgbLedWrite(PIN_RGB_LED, 0, 0, 0);
          Serial.println("[POWER] Power-on hold too short, returning to power off");
          reenterPowerOffFromBoot(0, "short_tap");
          return;
        }
      }
      delay(10);
    }
  }

  rtcSleepMode = 0;
  rtcMagic = 0;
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

    if (rtcSleepMode == kRtcModePowerOff) {
      if (!s_powerOnGatePassed) {
        Serial.println("[POWER] WARN: mode 3 reached powerInit without gate pass; booting normally");
      }
      inCircadianSleep = false;
      manualSleep = false;
      sleepLightModeExit("rtc_power_on");
      rtcSleepMode = 0;
      rtcMagic = 0;
      suppressBootGreeting = false;
      skipBootWakeAnim = false;
      lastActivityAt = millis();
      return;
    }

    if (rtcSleepMode == 1) {
      inCircadianSleep = true;
      manualSleep = false;
      sleepLightModeEnter("rtc_circadian");
    } else if (rtcSleepMode == 2) {
      manualSleep = true;
      inCircadianSleep = false;
      sleepLightModeEnter("rtc_manual");
    }

    if (cause == ESP_SLEEP_WAKEUP_TIMER) {
      bool inWindow = isCircadianScheduleActiveNow();
      uint32_t nextRemSec = getNextReminderSeconds();
      bool reminderDueSoon = (nextRemSec > 0 && nextRemSec <= kReminderWakeMarginSec);
      // H56: Manual deep sleep 8h timer is only a checkpoint — stay asleep until
      // user wake or due reminder/timer, never clear manualSleep on timeout alone.
      if (rtcSleepMode == 2 && !reminderDueSoon) {
        Serial.println("[POWER] Manual deep sleep checkpoint reached; returning to deep sleep.");
        int secUntilEnd = (inWindow && timeSynced) ? computeSecondsUntilScheduleWake() : 0;
        uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, true);
        if (wakeUs > 0) {
          reenterDeepSleepFromBoot(2, wakeUs, "manual_checkpoint_reenter");
        }
      }
      if (timeSynced && inWindow && !reminderDueSoon && rtcSleepMode == 1) {
        if (wifiSSID.length() == 0 || rtcWakeCyclesWithoutNtp < 6) {
          Serial.println("[POWER] Timer woke within circadian sleep window. Returning to deep sleep.");
          int secUntilEnd = computeSecondsUntilScheduleWake();
          uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, false);
          if (wakeUs > 0) {
            reenterDeepSleepFromBoot(1, wakeUs, "circadian_reenter");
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
      Serial.println("[POWER] Scheduled sleep window finished (or reminder due). Waking up.");
      inCircadianSleep = false;
      manualSleep = false;
      sleepLightModeExit("rtc_timer");
      rtcSleepMode = 0;
      rtcMagic = 0;
      suppressBootGreeting = !greetingsEnabled;
      skipBootWakeAnim = true;
      bootWakeForceDone();
      wakeFromDeepSleepWakeAnim = true;
      circadianTempWakeUntil = millis() + CIRCADIAN_TEMP_WAKE_MS;
    } else if (cause == ESP_SLEEP_WAKEUP_GPIO || cause == ESP_SLEEP_WAKEUP_EXT0) {
      if (!confirmTouchSleepWakeHold()) {
        Serial.println("[POWER] Deep sleep short tap ignored; returning to deep sleep.");
        bool inWindow = isCircadianScheduleActiveNow();
        int secUntilEnd = (inWindow && timeSynced) ? computeSecondsUntilScheduleWake() : 0;
        uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, rtcSleepMode == 2);
        if (wakeUs == 0) {
          wakeUs = 3600ULL * 1000000ULL;
        }
        reenterDeepSleepFromBoot(rtcSleepMode, wakeUs, "short_tap_reenter");
        return;
      }
      Serial.println("[POWER] Deep sleep wake by touch hold: Waking up with sleepy wake anim.");
      inCircadianSleep = false;
      manualSleep = false;
      sleepLightModeExit("rtc_touch");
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
        uint64_t lightUs = 60000000ULL;
        if (remSec > 0 && remSec < 60 + kReminderWakeMarginSec) {
          uint32_t waitSec = (remSec > 2) ? (remSec - 1) : 1;
          lightUs = (waitSec < 60) ? ((uint64_t)waitSec * 1000000ULL) : 60000000ULL;
        }
        enterLightSleep(lightUs, "manual_light");
        return;
      }
    } else if (isCircadianScheduleActiveNow()) {
      int secUntilEnd = computeSecondsUntilScheduleWake();
      uint64_t wakeUs = computeDeepSleepWakeUs(secUntilEnd, false);
      if (wakeUs > 0) {
        enterDeepSleep(1, wakeUs, "circadian_schedule");
      } else {
        // H55: avoid staying awake at 160MHz when deep sleep wakeUs is 0
        uint32_t remSec = getNextReminderSeconds();
        if (remSec > 0 && remSec <= kReminderWakeMarginSec) {
          Serial.println("[POWER] WARN: circadian deep sleep skipped (reminder due soon), entering light sleep");
          uint32_t waitSec = (remSec > 2) ? (remSec - 1) : 1;
          uint64_t lightUs = (waitSec < 60) ? ((uint64_t)waitSec * 1000000ULL) : 60000000ULL;
          enterLightSleep(lightUs, "circadian_rem_wait");
          return;
        }
        // Bounded 1h fallback wake when schedule seconds <= 0 so Kiwi still sleeps
        Serial.println("[POWER] WARN: circadian schedule wakeUs=0, using bounded 1h fallback deep sleep");
        enterDeepSleep(1, 3600ULL * 1000000ULL, "circadian_fallback");
      }
    } else if (inCircadianSleep && !timeSynced) {
      uint32_t remSec = getNextReminderSeconds();
      uint64_t lightUs = 60000000ULL;
      if (remSec > 0 && remSec < 60 + kReminderWakeMarginSec) {
        uint32_t waitSec = (remSec > 2) ? (remSec - 1) : 1;
        lightUs = (waitSec < 60) ? ((uint64_t)waitSec * 1000000ULL) : 60000000ULL;
      }
      enterLightSleep(lightUs, "circadian_nosync");
      return;
    }
  }

  // H58: throttle heavy Part B/C service queries to 250ms; Part A sleep/wake checks run every loop
  static uint32_t s_lastHeavyPowerTickAt = 0;
  if (s_lastHeavyPowerTickAt != 0 && (uint32_t)(now - s_lastHeavyPowerTickAt) < 250UL) {
    return;
  }
  s_lastHeavyPowerTickAt = now;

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
        showClockScreen || showWeatherScreen ||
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
  Emotion curEmo = currentEmotion.load(std::memory_order_relaxed);
  bool activeFaceState = displayPowerState.load() &&
                         (curEmo == EMOTION_LISTENING ||
                          curEmo == EMOTION_SPEAKING ||
                          curEmo == EMOTION_THINKING ||
                          isScreenTransitionActive());
  bool needTurbo = busyProcessing || startRecording || isTonePlaying() ||
                   isSpeechPlaying() || otaInProgress || activeFaceState ||
                   gamesIsActive();
  bool sleepQuiet = (inCircadianSleep || manualSleep) &&
                    !sleepyFallAsleepIsActive() && !sleepyWakeIsActive() &&
                    !showClockScreen && !showWeatherScreen &&
                    !showReminderScreen;
  bool canDropTo80 = (sleepQuiet ||
                      ((!displayPowerState.load() || powerIsHardwareSleeping()) &&
                       !(wakeWordEnabled && wakeWordIsListening()))) &&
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

static std::atomic<uint32_t> s_pendingCpuFreqMhz{0};

void powerRequestCpuFreq(uint32_t mhz) {
  if (mhz != 80 && mhz != 160 && mhz != 240)
    return;
  if (uiTaskRunning.load(std::memory_order_relaxed)) {
    // Max-wins so a lower request never overwrites a pending turbo request
    uint32_t cur = s_pendingCpuFreqMhz.load(std::memory_order_relaxed);
    while (mhz > cur &&
           !s_pendingCpuFreqMhz.compare_exchange_weak(
               cur, mhz, std::memory_order_release, std::memory_order_relaxed)) {
    }
  } else {
    powerSetCpuFreq(mhz);
  }
}

void powerApplyPendingCpuFreq() {
  uint32_t mhz = s_pendingCpuFreqMhz.exchange(0, std::memory_order_acq_rel);
  if (mhz != 0) {
    powerSetCpuFreq(mhz);
  }
}

void powerSetCpuFreq(uint32_t mhz) {
  if (mhz == currentCpuFreq.load(std::memory_order_acquire))
    return;
  if (mhz != 80 && mhz != 160 && mhz != 240)
    return;

  setCpuFrequencyMhz(mhz);
  uint32_t actual = getCpuFrequencyMhz();
  currentCpuFreq.store(actual, std::memory_order_release);
  KLOG_DEBUG("[POWER] CPU freq changed to %lu MHz (esp_clk_cpu_freq=%d Hz)\n",
             (unsigned long)actual, esp_clk_cpu_freq());
}

uint32_t powerGetCpuFreq() {
  return currentCpuFreq.load(std::memory_order_acquire);
}
