/*
 ==============================================================================
  MyRobot (Kiwi) - Modular v1.2
  ESP32-S3 Super Mini / PlatformIO / Arduino Core 3.x
  Tools -> USB CDC On Boot = Enabled

  Architecture & Modules:
  - config/AppConfig.h / .cpp        : Hardware pinouts, constants, shared
 globals
  - core/CoreTypes.h                 : Data structures, emotion & mood enums
  - config/ConfigManager.h / .cpp    : NVS Preferences persistent storage
  - hardware/AudioEngine.h / .cpp    : I2S driver, Tone player, DSP &
 soft-clipping
  - face/FaceEngine.h / .cpp         : OLED procedural vector face, animations &
 screens
  - integrations/WeatherService.h/.cp: Open-Meteo REST API live weather client
  - memory/MemoryService.h / .cpp    : Persistent personal diary & family graph
  - behavior/                        : Circadian, Greeting, Hunger, Boredom,
 OfflineBrain
  - commands/                        : Voice command handlers & [ACTION:]
 executor
  - ai/                              : STT, LLM (Gemini/Groq), streaming TTS
  - net/WifiManager.h / .cpp         : STA/SoftAP Wi-Fi, mDNS, captive DNS & NTP
 sync
  - web/WebPortal.h / .cpp           : Embedded Preact UI server, REST API & Web
 OTA
 ==============================================================================
*/

#include "ai/shared/AiService.h"
#include "core/KiwiLog.h"
#include "behavior/state/BoredomBehavior.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/GreetingEngine.h"
#include "behavior/state/HungerEngine.h"
#include "integrations/AqiService.h"
#include "behavior/interaction/InteractionManager.h"
#include "behavior/interaction/OfflineBrain.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/voice/CommandHandler.h"
#include "commands/actions/ReminderService.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "core/Timing.h"
#include "face/screens/BootWakeAnim.h"
#include "face/FaceEngine.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "games/DinoGame.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/WeatherService.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include <esp_task_wdt.h>

extern "C" bool verifyRollbackLater() { return true; }

static bool s_otaRollbackConfirmed = false;

static const char *resetReasonName(esp_reset_reason_t r) {
  switch (r) {
  case ESP_RST_POWERON:
    return "POWERON";
  case ESP_RST_EXT:
    return "EXT";
  case ESP_RST_SW:
    return "SW";
  case ESP_RST_PANIC:
    return "PANIC";
  case ESP_RST_INT_WDT:
    return "INT_WDT";
  case ESP_RST_TASK_WDT:
    return "TASK_WDT";
  case ESP_RST_WDT:
    return "WDT";
  case ESP_RST_DEEPSLEEP:
    return "DEEPSLEEP";
  case ESP_RST_BROWNOUT:
    return "BROWNOUT";
  case ESP_RST_SDIO:
    return "SDIO";
  default:
    return "UNKNOWN";
  }
}

static void initBootDiagnostics() {
  greetingCaptureBootRtcStage();
  bootResetReason = resetReasonName(esp_reset_reason());
  Serial.printf("[BOOT] Reset reason: %s\n", bootResetReason.c_str());
  if (esp_reset_reason() == ESP_RST_BROWNOUT) {
    audioSetBrownoutGainCap(true);
    Serial.println("[BOOT] Brownout reset: speaker gain capped at 60% for this boot");
  }
  Serial.printf("[BOOT] Previous greeting stage: %s reset=%s\n",
                greetingGetPreviousRtcStageName(), bootResetReason.c_str());
}

static bool isCrashResetReason(esp_reset_reason_t r) {
  return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT ||
         r == ESP_RST_WDT;
}

static void confirmOtaRollbackIfReady() {
  if (s_otaRollbackConfirmed || !isOtaPendingVerify() || !bootCompleted ||
      otaInProgress || isOtaTaskActive()) {
    return;
  }

  const esp_partition_t *running = esp_ota_get_running_partition();
  if (!running) {
    clearOtaPendingVerify();
    s_otaRollbackConfirmed = true;
    return;
  }

  if (isCrashResetReason(esp_reset_reason())) {
    Serial.printf(
        "[OTA] Crash reset (%s) during pending verify on %s; rolling back\n",
        resetReasonName(esp_reset_reason()), running->label);
    clearOtaPendingVerify();
    s_otaRollbackConfirmed = true;
    if (esp_ota_check_rollback_is_possible()) {
      esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    return;
  }

  if (millis() < 30000UL || !isWebServerStarted())
    return;

  // Also ensure Wi-Fi STA or SoftAP portal is healthy before committing OTA
  bool netHealthy =
      (WiFi.status() == WL_CONNECTED) || apMode || (wifiSSID.length() == 0);
  if (!netHealthy && millis() < 60000UL)
    return;

  s_otaRollbackConfirmed = true;
  clearOtaPendingVerify();
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
    Serial.printf("[OTA] App confirmed valid on slot %s after %lus healthy "
                  "soak (net=%d web=1)\n",
                  running->label, (unsigned long)(millis() / 1000UL),
                  netHealthy ? 1 : 0);
  }
}

static void initCore1Watchdog() {
  esp_task_wdt_config_t wdtCfg = {
      .timeout_ms = 20000, .idle_core_mask = (1U << 0), .trigger_panic = true};
  if (esp_task_wdt_reconfigure(&wdtCfg) == ESP_ERR_INVALID_STATE) {
    esp_task_wdt_init(&wdtCfg);
  }
  enableLoopWDT();
  feedLoopWDT();
  Serial.println("[WDT] Core 1 Task Watchdog armed (20s timeout)");
}

// ============================================================
// BOOT WAKE & CONNECTION FLOW STATE
// ============================================================
static uint32_t bootStartAt = 0;
static bool bootWifiFinalizedEarly = false;

// ============================================================
// MAIN SETUP
// ============================================================
void setup() {
#if BOOT_TIMING_LOG
  bootSetupEnterAt = millis();
#endif
  bootStartAt = millis();
  Serial.begin(115200);
#if ARDUINO_USB_CDC_ON_BOOT
  Serial.setTxTimeoutMs(0); // Never block Core 1 when Serial Monitor is closed
#endif
  kiwiLogInit();
  // Early power-off wake gate: returns immediately on normal boot; re-sleeps before init on short tap.
  powerOffWakeGateEarly();
  kiwiLogBootHeader(FIRMWARE_VERSION);
#if ARDUINO_USB_CDC_ON_BOOT
#if BOOT_SERIAL_WAIT_MS > 0
  uint32_t t0 = millis();
  while (!Serial && millis() - t0 < BOOT_SERIAL_WAIT_MS) {
    delay(10);
  }
#endif
#else
  delay(100);
#endif
#if BOOT_TIMING_LOG
  Serial.printf("[BOOT_T] setup_enter t=%lu ms\n",
                (unsigned long)(millis() - bootSetupEnterAt));
#endif
  Serial.println();
  Serial.println("==========================================");
  Serial.println("  MYROBOT (KIWI) - MODULAR ARCHITECTURE   ");
  Serial.println("==========================================");
  initBootDiagnostics();
  if (psramFound()) {
    Serial.printf(
        "[PSRAM] Hardware 2MB PSRAM Initialized! Total: %u KB, Free: %u KB\n",
        (unsigned)(ESP.getPsramSize() / 1024),
        (unsigned)(ESP.getFreePsram() / 1024));
    initMbedTlsPsram();
    initTtsBuffers();
  initTtsTlsMutex();
  initLlmService();
  } else {
    Serial.println("[PSRAM] Not initialized or not enabled.");
  }

  randomSeed(esp_random());
  initBase64Lookup();
  initOtaPendingCache();
  loadConfig();
  loadWeatherCacheFromNvs();
  loadAqiCacheFromNvs();
  powerInit();

  if (!initDisplay()) {
    Serial.println("[OLED] FAILED to initialize");
    bootCompleted = true;
    bootWakeForceDone();
  } else {
    Serial.println("[OLED] Display ready");
  }
#if BOOT_TIMING_LOG
  Serial.printf("[BOOT_T] after_display_init t=%lu ms\n",
                (unsigned long)(millis() - bootSetupEnterAt));
#endif

  if (oledOK && !bootCompleted && !skipBootWakeAnim) {
    bootStartAt = millis();
    bootWakeStart();
  }

  initTouch();
  resetBoredomInterval();
  initMemory();
  initHungerEngine();
  initReminders();

  Serial.printf("[LLM] %s / %s\n", llmProvider.c_str(),
                llmProvider == "groq" ? groqModel.c_str() : llmModel.c_str());
  Serial.printf("[STT] %s / %s\n", sttProvider.c_str(), sttLang.c_str());
  Serial.printf("[TTS] %s\n", ttsProvider.c_str());
  Serial.printf("[VOL] %d%%\n", speakerVolume);

  rgbLedInit();
  eyesInit(millis());
  moodInit(millis());
  moodLoadPersistent();
  setEmotion(EMOTION_IDLE);

  if (wifiSSID.length()) {
    startConnectHomeAsync();
  } else {
    startAP();
    initOfflineBrain();
  }
#if BOOT_TIMING_LOG
  Serial.printf("[BOOT_T] after_startAP_or_connect t=%lu ms\n",
                (unsigned long)(millis() - bootSetupEnterAt));
#endif

  startWeb();
  Serial.printf("[NET] Heap: %u\n", (unsigned)ESP.getFreeHeap());

  if (!startAudio()) {
    setEmotion(EMOTION_ERROR);
    Serial.println("[I2S] Audio initialization FAILED");
  } else {
    detectMicSlot();
    Serial.printf("[I2S] Audio OK, heap=%u\n", (unsigned)ESP.getFreeHeap());
    // P2: Always initialize wake word engine at boot so it can be
    // enabled/disabled at runtime
    if (!wakeWordInit()) {
      Serial.println("[WAKEWORD] Engine initialization FAILED at boot; retrying in 2s...");
      delay(2000);
      if (!wakeWordInit()) {
        Serial.println("[WAKEWORD] ERROR: Engine initialization retry FAILED!");
      }
    }
  }
#if BOOT_TIMING_LOG
  Serial.printf("[BOOT_T] after_startAudio t=%lu ms\n",
                (unsigned long)(millis() - bootSetupEnterAt));
#endif

  lastUserInteractionAt = millis();
  initCore1Watchdog();
  xTaskCreatePinnedToCore(
      [](void *) {
        for (;;) {
          vTaskDelay(pdMS_TO_TICKS(1000));
          if (busyProcessing && !otaInProgress &&
              (uint32_t)(millis() - lastProgressAt) >= 45000UL) {
            Serial.println("[WATCHDOG] No progress for 45s; cancelling stuck turn");
            cancelRequest = true;
            lastProgressAt = millis();
          }
        }
      },
      "turn_wdt_mon", 3072, nullptr, 1, nullptr, 1);
#if BOOT_TIMING_LOG
  Serial.printf("[BOOT_T] setup_exit t=%lu ms\n",
                (unsigned long)(millis() - bootSetupEnterAt));
#endif
}

// ============================================================
// BOOT FLOW TICK (NON-BLOCKING WAKE ANIMATION + WIFI GUARD)
// ============================================================
static void updateBootFlow() {
  if (bootCompleted)
    return;

  uint32_t now = millis();
  if (skipBootWakeAnim) {
    if (WiFi.status() == WL_CONNECTED && !bootWifiFinalizedEarly) {
      bootWifiFinalizedEarly = true;
      finalizeWifiConnected();
    }
    bootCompleted = true;
    bootWakeForceDone();
    eyesInit(now);
    setEmotion(EMOTION_IDLE);
    markDisplayDirty();
    return;
  }

  uint32_t elapsed = now - bootStartAt;

  // Watchdog guard: reach normal face within 5000 ms of wake start
  if (elapsed >= 5000UL) {
    Serial.println("[BOOT] Watchdog reached -> transition to normal face");
    if (WiFi.status() == WL_CONNECTED && !bootWifiFinalizedEarly) {
      bootWifiFinalizedEarly = true;
      finalizeWifiConnected();
    } else if (WiFi.status() != WL_CONNECTED && !isWifiConnecting()) {
      finalizeWifiOffline();
    }
    bootCompleted = true;
    bootWakeForceDone();
    eyesInit(now);
    setEmotion(EMOTION_IDLE);
    markDisplayDirty();
    return;
  }

  // Stage 1: Wake animation is ticking (0 to 3600 ms)
  if (bootWakeTick()) {
    if (WiFi.status() == WL_CONNECTED && !bootWifiFinalizedEarly) {
      bootWifiFinalizedEarly = true;
      finalizeWifiConnected();
    }
    bootAnimPump();
    return;
  }

  // Stage 2: Animation finished smoothly! Seamlessly hand off to normal face
  if (WiFi.status() == WL_CONNECTED && !bootWifiFinalizedEarly) {
    bootWifiFinalizedEarly = true;
    finalizeWifiConnected();
  } else if (WiFi.status() != WL_CONNECTED && !isWifiConnecting()) {
    finalizeWifiOffline();
  }

  bootCompleted = true;
  eyesInit(now);
  setEmotion(EMOTION_IDLE);
  markDisplayDirty();
  kiwiLogBootReady("Hey Kiwi");
}

// ============================================================
// VARIED BOOT GREETING (time-of-day aware, no immediate repeats)
// ============================================================
static const char *GREET_MORNING[] = {
    "Good morning{n}! Aaj ka din zabardast jaaye.",
    "Subah subah{n}! Aaj ka din kaisa rahega?",
    "Morning{n}! Aaj kuch naya karein?",
    "Rise and shine{n}! Ready for the day?",
    "Good morning{n}! Main already ready hoon, tum?",
};
static const char *GREET_AFTERNOON[] = {
    "Good afternoon{n}! Lunch ho gaya?",
    "Hey{n}, dopahar ho gayi! Kaisa chal raha hai?",
    "Afternoon{n}! Thodi energy chahiye? Main hoon na.",
    "Good afternoon{n}! Aaj kuch interesting hua?",
};
static const char *GREET_EVENING[] = {
    "Good evening{n}! Din kaisa gaya?",
    "Shaam ho gayi{n}! Aaj ka din kaisa raha?",
    "Evening{n}! Thaka hua lag raha hai kya?",
    "Good evening{n}! Chalo, kuch fun karte hain.",
};
static const char *GREET_NIGHT[] = {
    "Itni raat ko{n}? Sab theek hai?",
    "Hey night owl{n}! Abhi tak jaag rahe ho?",
    "Late night{n}! Sone ka time ho gaya hai, kya?",
    "Shh, raat ho gayi{n}. Kya chal raha hai?",
};
static const char *GREET_ANY[] = {
    "Hi{n}! Kaise ho?",
    "Hello{n}! Kya chal raha hai?",
    "Hey{n}! Main ready hoon, batao.",
};

// Picks one template from a pool, never the same index twice in a row.
static String pickGreetingTemplate(const char *const *pool, int count,
                                   int &lastIdx) {
  int idx = random(count);
  if (count > 1 && idx == lastIdx) {
    idx = (idx + 1 + random(count - 1)) % count;
  }
  lastIdx = idx;
  return String(pool[idx]);
}

// hour: 0-23, or -1 if unknown. ownerName: trimmed, may be empty.
static String buildBootGreeting(int hour, const String &ownerName) {
  static int lastMorning = -1, lastAfternoon = -1, lastEvening = -1,
             lastNight = -1, lastAny = -1;
  String tpl;
  if (hour >= 5 && hour < 12) {
    tpl = pickGreetingTemplate(GREET_MORNING,
                               sizeof(GREET_MORNING) / sizeof(GREET_MORNING[0]),
                               lastMorning);
  } else if (hour >= 12 && hour < 17) {
    tpl = pickGreetingTemplate(
        GREET_AFTERNOON, sizeof(GREET_AFTERNOON) / sizeof(GREET_AFTERNOON[0]),
        lastAfternoon);
  } else if (hour >= 17 && hour < 21) {
    tpl = pickGreetingTemplate(GREET_EVENING,
                               sizeof(GREET_EVENING) / sizeof(GREET_EVENING[0]),
                               lastEvening);
  } else if (hour >= 21 || (hour >= 0 && hour < 5)) {
    tpl = pickGreetingTemplate(
        GREET_NIGHT, sizeof(GREET_NIGHT) / sizeof(GREET_NIGHT[0]), lastNight);
  } else {
    tpl = pickGreetingTemplate(
        GREET_ANY, sizeof(GREET_ANY) / sizeof(GREET_ANY[0]), lastAny);
  }
  // {n} becomes ", Name" if a name is known, otherwise nothing.
  String nameTok = ownerName.length() > 0 ? ", " + ownerName : String("");
  tpl.replace("{n}", nameTok);
  return tpl;
}

// ============================================================
// BOOT GREETING
// ============================================================
static std::atomic<bool> s_bootGreetingPending{true};
bool isBootGreetingPending() {
  return greetingsEnabled && s_bootGreetingPending.load(std::memory_order_acquire) &&
         !isNightQuietTime() && (millis() - bootStartAt) < 25000UL;
}

static void checkBootGreeting() {
  static bool greetingTriggered = false;
  static bool s_bootSuppressed = false;
  static int s_suppressedDayKey = -1;
  static int s_greetedDayKey = -1;
  if (suppressBootGreeting) {
    s_bootSuppressed = true;
    s_bootGreetingPending.store(false, std::memory_order_release);
    suppressBootGreeting = false;
  }
  if (!bootCompleted)
    return;
  // Item 0: allow next-day greeting without reboot even if previous day was suppressed
  int hour = -1, minute = 0, wday = -1, dayKey = -1;
  if (timeSynced) {
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 50)) {
      hour = timeinfo.tm_hour;
      minute = timeinfo.tm_min;
      wday = timeinfo.tm_wday;
      dayKey = (timeinfo.tm_year * 366) + timeinfo.tm_yday;
    }
  }
  if (s_bootSuppressed && dayKey >= 0) {
    if (s_suppressedDayKey < 0) {
      s_suppressedDayKey = dayKey;
    } else if (dayKey != s_suppressedDayKey) {
      s_bootSuppressed = false;
      s_suppressedDayKey = -1;
    }
  }
  if (dayKey >= 0 && s_greetedDayKey >= 0 && dayKey != s_greetedDayKey) {
    greetingTriggered = false;
  }
  if (s_bootSuppressed || greetingTriggered)
    return;
  // F81: do not permanently consume greeting when disabled or during night quiet hours
  if (!greetingsEnabled)
    return;
  if (busyProcessing || startRecording || inCircadianSleep || manualSleep ||
      sleepyWakeIsActive() || sleepyFallAsleepIsActive() || showClockScreen ||
      showWeatherScreen || bannerActive || isRobotTimerActive() ||
      isRobotTimerRinging())
    return;

  // Let the boot chime or any active audio finish playing first
  if (isTonePlaying() || isSpeechPlaying())
    return;

  // Wait while Wi-Fi is still connecting (e.g. Slot 1 -> Slot 2 auto-switch)
  // so Kiwi doesn't show the offline marquee prematurely before Wi-Fi joins.
  uint32_t waitMs = (millis() - bootStartAt);
  if (isWifiConnecting() && waitMs < 15000UL)
    return;
  if (!timeSynced && WiFi.status() == WL_CONNECTED && waitMs < 5500UL)
    return;

  if (isNightQuietTime()) {
    static int s_lastNightSkipHour = -2;
    if (s_lastNightSkipHour != hour) {
      s_lastNightSkipHour = hour;
      Serial.printf("[BOOT] Skipping boot greeting during night quiet hours (hour=%d)\n", hour);
    }
    return;
  }
  if (dayKey >= 0 && s_greetedDayKey == dayKey) {
    greetingTriggered = true;
    return;
  }

  greetingTriggered = true;
  s_bootGreetingPending.store(false, std::memory_order_release);
  if (dayKey >= 0) {
    s_greetedDayKey = dayKey;
  }

  String owner = getOwnerName();
  owner.trim();
  String fallback = buildBootGreeting(hour, owner);

  Serial.printf("[BOOT] Triggering greeting (hour=%d)\n", hour);
  deliverGreeting(hour, minute, wday, owner, fallback, "[BOOT]");
}

// ============================================================
// MAIN EVENT LOOP
// ============================================================
void loop() {
  if (!uiTaskRunning) {
    rgbLedUpdate();
  }
  serviceConfigManager();
  dinoGameFlushHiScoreIfPending();
  servicePendingOta();
  pumpWeb();
  maintainWiFi();

  if (!bootCompleted) {
    powerUpdate();
    updateBootFlow();
    updateTonePlayer();
    yield();
    return;
  }

  // Once boot is complete, confirm any pending OTA image & offload Display/LED
  // to Core 0
  confirmOtaRollbackIfReady();
  if (!uiTaskRunning) {
    startUiDisplayTask();
  }

  checkBootGreeting();

  checkCircadianSleep();
  sleepLightServicePendingClose();
  powerUpdate();
  if (!isSleepLightActive()) {
    checkGreetings();
    checkAqiAlert();
  }
  tickAqiLedRestore();
  updateTouch();
  checkRobotTimer();
  checkReminders();
  updateOfflineBrain();
  if (!isSleepLightActive()) {
    checkAutonomousBoredom();
  }
  checkHungerBehavior();
  if (!uiTaskRunning) {
    updateIdleVariety();
  }
  if (!uiTaskRunning) {
    tickFace();
  }
  maybeChangeEmotion();
  updateTonePlayer();
  processPendingSound();
  if (!busyProcessing && !kiwiIsOutputting() && !startRecording) {
    flushPendingMemorySave();
  }

  if (pendingSleepAction && !busyProcessing && !kiwiIsOutputting()) {
    triggerPendingSleepAction();
  }

  if (!busyProcessing) {
    String rawWebQ;
    if (dequeueWebQuestion(rawWebQ)) {
      powerNotifyActivity();
      extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
      String q = cleanTranscribedQuestion(rawWebQ);
      if (q.length() == 0) {
        setEmotion(EMOTION_IDLE);
        robotStateDesc = "Ready";
      } else {
        busyProcessing = true;
        lastLatRecMs = 0;
        lastLatSttMs = 0;
        lastProgressAt = millis();
        cancelRequest = false;
        lastTranscribedQuestion = q;
      addTerminalLog("[WEB] Prompt received: \"" + q + "\"");
      setEmotion(EMOTION_THINKING);
      handleQuestion(q);
      bool wasCancelled = cancelRequest;
      bool bargeInListen = startRecording;
      cancelRequest = false;
      if (wasCancelled) {
        pendingSleepAction = false;
        returnIdleAt = 0;
        if (bargeInListen) {
          toneStop();
          setEmotion(EMOTION_LISTENING);
          robotStateDesc = "Listening...";
          Serial.println("[ROBOT] Web TTS barge-in -> Immediate listening");
        } else {
          setEmotion(EMOTION_IDLE);
          robotStateDesc = "Ready";
          Serial.println("[ROBOT] Web request cancelled");
        }
      } else if (pendingSleepAction) {
        triggerPendingSleepAction();
      } else if (returnIdleAt == 0 && emotionAutoReturnAt == 0 &&
                 !manualSleep && !inCircadianSleep &&
                 !sleepyFallAsleepIsActive() && !isKiwiHungry() &&
                 !isKiwiAngry()) {
        setEmotion(EMOTION_IDLE);
      }
      if (!bargeInListen) {
        if (!ttsIsAsyncActive()) {
          spkEndSpeech();
        }
        wakeWordSuppressUntil(millis() + 400UL);
      }
      resyncTouch();
      busyProcessing = false;
      }
    }
  }

  // Safety clear if sttConnecting was set on detect and startRecording wasn't consumed within 4s
  if (!busyProcessing && sttConnecting.load(std::memory_order_relaxed)) {
    uint32_t wDet = wakeLastDetectAt.load(std::memory_order_relaxed);
    if (wDet != 0 && (uint32_t)(millis() - wDet) > 4000UL) {
      sttConnecting.store(false);
    }
  }

  if (startRecording && !busyProcessing) {
    uint32_t wDet = wakeLastDetectAt.load();
    if (wDet != 0) {
      KLOG_DEBUG("[WAKE] detect->loop=%lums\n",
                    (unsigned long)(millis() - wDet));
    }
    if (showClockScreen || showWeatherScreen) {
      showClockScreen = false;
      showWeatherScreen = false;
      returnIdleAt = 0;
    }
    powerNotifyActivity();
    powerSetCpuFreq(240);
    extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
    Serial.printf("[HEAP] Turn start: free=%lu maxblk=%lu\n",
                  (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)ESP.getMaxAllocHeap());
    startRecording = false;
    busyProcessing = true;
    lastProgressAt = millis();
    cancelRequest = false;
    robotStateDesc = "Listening...";
    addTerminalLog("[REC] Listening for up to " + String(RECORD_SECONDS) +
                   " seconds; stops after speech ends...");

    setEmotion(EMOTION_LISTENING);
    pumpUI();
    prewarmSelectedLlmOnWakeAsync();
    gnaniRtPrewarmOnWakeAsync();

    if (cancelRequest) {
      Serial.println("[ROBOT] Cancelled before recording");
      wakeLastDetectAt.store(0);
      sttConnecting.store(false);
      preWakeReset();
      setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      resyncTouch();
      busyProcessing = false;
    } else if (WiFi.status() != WL_CONNECTED) {
      wakeLastDetectAt.store(0);
      sttConnecting.store(false);
      preWakeReset();
      handleOfflineBuddyTap();
    } else {
      SttCfg cfg = resolveStt();
      bool hasAltStt = (cfg.sarvam ? groqSttKey.length() : sttKey.length()) > 0;
      if (!cfg.key.length() && !hasAltStt) {
        wakeLastDetectAt.store(0);
        sttConnecting.store(false);
        robotStateDesc = "No STT API Key";
        addTerminalLog("[REC] Error: No STT API Key configured");
        Serial.println("[ROBOT] Top tap: No STT API Key configured!");
        preWakeReset();
        setEmotion(EMOTION_CONFUSED);
        showStatus("No STT API Key", "Add in Web Portal", 2500);
        setEmotion(EMOTION_IDLE);
        resyncTouch();
        busyProcessing.store(false, std::memory_order_release);
      } else {
        // F49: cap consecutive auto follow-up turns so reminders/boredom/greeting run
        static constexpr int kMaxFollowUpTurns = 5;
        int followUpTurns = 0;
        bool isFollowUpTurn = false;
        do {
          if (isFollowUpTurn) {
            returnIdleAt = 0;
            emotionAutoReturnAt = 0;
            lastProgressAt = millis();
            lastUserInteractionAt = millis();
            powerNotifyActivity();
            extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
            if (!ttsIsAsyncActive()) {
              spkEndSpeech();
            }
            preWakeReset();
            audioDrainRxDmaOnly();
            uint32_t settleAt = millis();
            while ((uint32_t)(millis() - settleAt) < 400UL && !cancelRequest) {
              pumpUI();
              delay(10);
            }
            audioDrainRxDmaOnly();
            if (cancelRequest) {
              break;
            }
            robotStateDesc = "Follow-up listening...";
            addTerminalLog("[STT] Follow-up listening (4s window)...");
          } else {
            robotStateDesc = "Listening...";
            addTerminalLog("[STT] Listening with " + sttProvider + " (" +
                           cfg.model + ")...");
          }

          String question = recordAndTranscribe(
              RECORD_SECONDS, isFollowUpTurn ? 4000UL : 3000UL, isFollowUpTurn);
          bool openFollowUp = false;
          if (!cancelRequest && question.length()) {
            String rawTranscript = question;
            question = cleanTranscribedQuestion(question);
            if (question.length() == 0) {
              Serial.printf("[STT] Ignored wake-word/empty transcript: '%s'\n",
                            rawTranscript.c_str());
              addTerminalLog("[STT] Ignored wake-word only: \"" +
                             rawTranscript + "\"");
              setEmotion(EMOTION_IDLE);
              robotStateDesc = "Ready";
            } else {
              lastTranscribedQuestion = question;
              addTerminalLog("[STT] User: \"" + question + "\"");
              handleQuestion(question);
              if (followUpOnQuestion && didLastTurnEndWithQuestion() &&
                  !cancelRequest && !startRecording && !pendingSleepAction &&
                  !manualSleep && !inCircadianSleep &&
                  !sleepyFallAsleepIsActive() && !showClockScreen &&
                  !showWeatherScreen && !showReminderScreen &&
                  !isRobotTimerRinging() && !isReminderRinging() &&
                  WiFi.status() == WL_CONNECTED) {
                if (followUpTurns < kMaxFollowUpTurns) {
                  followUpTurns++;
                  openFollowUp = true;
                  Serial.printf("[ROBOT] Reply ended with '?' -> opening 4s soft follow-up (%d/%d)\n",
                                followUpTurns, kMaxFollowUpTurns);
                } else {
                  Serial.println("[TURN] Follow-up cap reached, returning to idle");
                }
              }
            }
          } else if (!cancelRequest) {
            robotStateDesc = "STT: " + sttFail;
            addTerminalLog("[STT] Speech not recognized: " + sttFail);
            Serial.printf("[ROBOT] STT failed: %s\n", sttFail.c_str());
            if (isFollowUpTurn && (sttFail == "quiet" || sttFail == "empty" ||
                                   sttFail.length() == 0)) {
              // Silent exit when user skips answering the follow-up question
              wakeWordSuppressUntil(millis() + 400UL);
              setEmotion(EMOTION_IDLE);
              robotStateDesc = "Ready";
            } else if (sttFail == "quiet" || sttFail == "empty") {
              // Siri / Alexa style: background noise or no meaningful words ->
              // silently cancel, return to idle, and cool off briefly
              wakeWordSuppressUntil(millis() + 400UL);
              setEmotion(EMOTION_IDLE);
              robotStateDesc = "Ready";
            } else if (sttFail == "no API key") {
              setEmotion(EMOTION_CONFUSED);
              speakText("Voice API key set nahi hai, settings check karo!");
              returnIdleAt = millis() + 2500;
            } else if (sttFail.startsWith("HTTP 429")) {
              setEmotion(EMOTION_CONFUSED);
              speakText("Awaaz service abhi busy hai, thodi der baad poocho!");
              returnIdleAt = millis() + 2500;
            } else if (sttFail == "no Wi-Fi" || sttFail == "Wi-Fi dropped" ||
                       sttFail == "connect failed") {
              setEmotion(EMOTION_CONFUSED);
              speakText(
                  "Internet connect nahi ho pa raha, network check karo!");
              returnIdleAt = millis() + 2500;
            } else if (sttFail.startsWith("HTTP 401") ||
                       sttFail.startsWith("HTTP 403")) {
              setEmotion(EMOTION_CONFUSED);
              speakText(
                  "Voice API key invalid lag rahi hai, settings check karo!");
              returnIdleAt = millis() + 2500;
            } else if (sttFail == "low memory") {
              setEmotion(EMOTION_CONFUSED);
              speakText("Memory thodi kam hai, ek second baad firse bolo!");
              returnIdleAt = millis() + 2000;
            } else if (sttFail == "no reply" || sttFail == "upload failed") {
              setEmotion(EMOTION_CONFUSED);
              speakText("Voice server se jawab nahi aaya, network check karke firse try karo!");
              returnIdleAt = millis() + 2500;
            } else {
              setEmotion(EMOTION_CONFUSED);
              speakText("Awaaz theek se nahi aayi, ek baar firse try karo!");
              returnIdleAt = millis() + 2000;
            }
          }
          isFollowUpTurn = openFollowUp;
        } while (isFollowUpTurn && !cancelRequest);
        auto endTurnCleanup = [&](bool wasCancelled, bool bargeInListen) {
          cancelRequest = false;
          if (wasCancelled) {
            pendingSleepAction = false;
            returnIdleAt = 0;
            wakeWordReset();
            if (bargeInListen) {
              toneStop();
              setEmotion(EMOTION_LISTENING);
              robotStateDesc = "Listening...";
              Serial.println(
                  "[ROBOT] Barge-in during speech -> Immediate listening");
            } else {
              setEmotion(EMOTION_IDLE);
              robotStateDesc = "Ready";
              toneStop();
              if (!ttsIsAsyncActive()) {
                spkEndSpeech();
              }
              Serial.println("[ROBOT] Cancelled - returning to Ready");
            }
          } else if (pendingSleepAction) {
            triggerPendingSleepAction();
          } else if (returnIdleAt == 0 && emotionAutoReturnAt == 0 &&
                     !manualSleep && !inCircadianSleep &&
                     !sleepyFallAsleepIsActive() && !isKiwiHungry() &&
                     !isKiwiAngry()) {
            if (didLastTurnEndWithQuestion()) {
              setEmotion(EMOTION_CURIOUS);
              returnIdleAt = millis() + 1600UL;
            } else {
              setEmotion(EMOTION_IDLE);
            }
          }
          bool shouldPrewarmAfterTurn = false;
          if (!bargeInListen) {
            uint32_t spkWaitStart = millis();
            while ((ttsIsAsyncActive() || !spkIsOwnerNone()) &&
                   (uint32_t)(millis() - spkWaitStart) < 2000UL) {
              serviceUi();
              delay(5);
            }
            if (!ttsIsAsyncActive() && !spkIsOwnerNone()) {
              spkEndSpeech();
            }
            uint32_t endFree = ESP.getFreeHeap();
            uint32_t endMaxBlk = ESP.getMaxAllocHeap();
            resetSttPrewarmSkipLog();
            if (endMaxBlk < KIWI_VOICE_MIN_MAXBLK) {
              // Eviction order: other-provider idle sockets first, shared Gnani socket last
              closeIdleTtsTls();
              releaseLlmTurnBuffers();
              bool closedGem = false;
              if (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
                closedGem = closeIdleGeminiTls();
              }
              bool closedStt = false;
              if (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
                closedStt = closeIdleSttTls();
              } else if (isSttTlsWarm()) {
                Serial.println("[HEAP] Recovery kept warm shared/STT TLS");
              }
              uint32_t postMaxBlk = ESP.getMaxAllocHeap();
              Serial.printf("[HEAP] Recovery ran (closedStt=%d closedGemini=%d free=%lu->%lu maxblk=%lu->%lu)\n",
                            closedStt ? 1 : 0, closedGem ? 1 : 0,
                            (unsigned long)endFree, (unsigned long)ESP.getFreeHeap(),
                            (unsigned long)endMaxBlk, (unsigned long)postMaxBlk);
              if (!isSleepLightActive()) {
                if (postMaxBlk >= KIWI_VOICE_MIN_MAXBLK) {
                  shouldPrewarmAfterTurn = true;
                } else {
                  Serial.printf("[HEAP] Post-recovery prewarm skipped (maxblk=%lu < %lu)\n",
                                (unsigned long)postMaxBlk,
                                (unsigned long)KIWI_VOICE_MIN_MAXBLK);
                }
              }
            } else if (!isSleepLightActive()) {
              shouldPrewarmAfterTurn = true;
            }
            wakeWordSuppressUntil(millis() + 400UL);
          }
          powerMarkVoiceTurnEnded();
          Serial.printf("[HEAP] Turn end: free=%lu maxblk=%lu\n",
                        (unsigned long)ESP.getFreeHeap(),
                        (unsigned long)ESP.getMaxAllocHeap());
          {
            if (sttProvider == "gnani" && ttsProvider == "gnani") {
              int wShared = isSttTlsWarm() ? 1 : 0;
              int wLlm = isGeminiTlsWarm() ? 1 : 0;
              int wTotal = wShared + wLlm;
              Serial.printf("[HEAP] Resting: free=%lu maxblk=%lu warm_shared=%d warm_llm=%d (~%dKB TLS)\n",
                            (unsigned long)ESP.getFreeHeap(),
                            (unsigned long)ESP.getMaxAllocHeap(),
                            wShared, wLlm, wTotal * 6);
            } else {
              int wStt = isSttTlsWarm() ? 1 : 0;
              int wTts = isSelectedTtsTlsWarm() ? 1 : 0;
              int wGem = isGeminiTlsWarm() ? 1 : 0;
              int wTotal = wStt + wTts + wGem;
              Serial.printf("[HEAP] Resting: free=%lu maxblk=%lu warm_stt=%d warm_tts=%d warm_gem=%d (~%dKB TLS)\n",
                            (unsigned long)ESP.getFreeHeap(),
                            (unsigned long)ESP.getMaxAllocHeap(),
                            wStt, wTts, wGem, wTotal * 6);
            }
          }
          {
            static bool s_loopStackLogged = false;
            if (!s_loopStackLogged) {
              s_loopStackLogged = true;
              Serial.printf("[STACK] loop free=%u of %u\n",
                            (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)),
                            (unsigned)ARDUINO_LOOP_STACK_SIZE);
            }
          }
          resyncTouch();
          busyProcessing.store(false, std::memory_order_release);
          if (shouldPrewarmAfterTurn) {
            prewarmVoiceTlsSequentialAsync();
          }
        };
        endTurnCleanup(cancelRequest, startRecording);
      }
    }
  }

  // 30s Inactivity Watchdog (never interrupt an active firmware flash)
  if (busyProcessing && !otaInProgress) {
    if (millis() - lastProgressAt > 30000UL) {
      Serial.println(
          "[WATCHDOG] Inactive for >30s! Force recovering Kiwi to Ready.");
      addTerminalLog("[WATCHDOG] Request timed out (>30s inactivity). "
                     "Recovering to Ready.");
      cancelRequest = true;
      if (!ttsIsAsyncActive()) {
        spkFlush();
        spkEndSpeech();
      }
      busyProcessing = false;
      lastProgressAt = millis();
      robotStateDesc = "Ready";
      setEmotion(EMOTION_IDLE);
      resyncTouch();
    }
  }

  if (returnIdleAt != 0 && (int32_t)(millis() - returnIdleAt) >= 0 &&
      !busyProcessing) {
    returnIdleAt = 0;
    robotStateDesc = "Ready";
    if (!showClockScreen && !showWeatherScreen)
      setEmotion(EMOTION_IDLE);
  }

  // Heap monitor & gentle recovery (runs even when serial logs are disabled)
  static uint32_t lastHeapCheck = 0;
  static bool lowMemWarned = false;
  if (millis() - lastHeapCheck > 10000UL) {
    lastHeapCheck = millis();
    moodSavePersistent(false);
    uint32_t freeH = ESP.getFreeHeap();
    uint32_t maxAlloc = ESP.getMaxAllocHeap();
#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
    if (currentLogLevel >= LOG_LEVEL_DEBUG) {
      Serial.printf("[HEAP] Free: %u, MaxAlloc: %u\n", (unsigned)freeH,
                    (unsigned)maxAlloc);
    }
#endif
    if (maxAlloc < KIWI_VOICE_MIN_MAXBLK) {
      static uint32_t s_lastHeapRecoverAt = 0;
      uint32_t hNow = millis();
#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
      if (!lowMemWarned) {
        Serial.printf("[HEAP] WARNING: Low memory! MaxAlloc below 12KB (%u "
                      "bytes, free %u bytes)\n",
                      (unsigned)maxAlloc, (unsigned)freeH);
        lowMemWarned = true;
      }
#endif
      // F81: gentle recovery when idle (cooldown 30s, never interrupt active voice)
      if (!busyProcessing && !startRecording && !isSpeechPlaying() &&
          !ttsIsAsyncActive() && !isLlmStreamActive() &&
          (s_lastHeapRecoverAt == 0 || (uint32_t)(hNow - s_lastHeapRecoverAt) >= 30000UL)) {
        s_lastHeapRecoverAt = hNow;
        uint32_t beforeFree = freeH;
        uint32_t beforeMaxBlk = maxAlloc;
        closeIdleTtsTls();
        releaseLlmTurnBuffers();
        bool closedGem = false;
        if (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
          closedGem = closeIdleGeminiTls();
        }
#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
        Serial.printf("[HEAP] Recovery ran (closedGemini=%d free=%u->%u maxblk=%u->%u)\n",
                      closedGem ? 1 : 0,
                      (unsigned)beforeFree, (unsigned)ESP.getFreeHeap(),
                      (unsigned)beforeMaxBlk, (unsigned)ESP.getMaxAllocHeap());
#else
        (void)closedGem;
        (void)beforeFree;
        (void)beforeMaxBlk;
#endif
      }
    } else {
      lowMemWarned = false;
    }
  }

  // Serial console commands for live wake word tuning & diagnostics (zero-heap
  // fixed buffer)
  while (Serial.available()) {
    static char s_serialCmdBuf[129];
    static size_t s_serialCmdLen = 0;
    static bool s_serialCmdTruncated = false;
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (s_serialCmdTruncated) {
        Serial.println("[SERIAL] WARN: command exceeded 128 bytes and was truncated");
        s_serialCmdTruncated = false;
      }
      if (s_serialCmdLen > 0) {
        s_serialCmdBuf[s_serialCmdLen] = '\0';
        String cmd(s_serialCmdBuf);
        cmd.trim();
        if (cmd.length() > 0) {
          if (!kiwiLogProcessSerialCommand(cmd)) {
            wakeWordProcessSerialCommand(cmd);
          }
        }
        s_serialCmdLen = 0;
      }
    } else if (s_serialCmdLen < sizeof(s_serialCmdBuf) - 1) {
      s_serialCmdBuf[s_serialCmdLen++] = c;
    } else {
      s_serialCmdTruncated = true;
    }
  }

  powerApplyPendingCpuFreq();
  oledServiceDeferredRecovery();

  if (!busyProcessing && !startRecording && !isSpeechPlaying() &&
      !isTonePlaying() && !otaInProgress) {
    vTaskDelay(pdMS_TO_TICKS((inCircadianSleep || manualSleep) ? 15 : 6));
  } else {
    yield();
  }
}
