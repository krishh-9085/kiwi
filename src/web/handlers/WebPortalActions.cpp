#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "behavior/state/HungerEngine.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/SleepyWakeAnim.h"
#include "behavior/state/CircadianEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "memory/MemoryService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include "web/server/WebPortalApiInternal.h"
#include <WebServer.h>
#include <WiFi.h>


extern bool handleWebSystemAndSettingsAction();

bool isValidSafeMemoryText(const String &s, size_t maxBytes, bool allowEmpty) {
  if (s.length() > maxBytes)
    return false;
  if (!allowEmpty && s.length() == 0)
    return false;
  // W20: allow valid UTF-8 (Hindi/Devanagari/emoji), reject ASCII control chars & invalid UTF-8
  const size_t n = s.length();
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
      if (c < 0x20 || c == 0x7F)
        return false;
      i++;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= n || ((unsigned char)s[i + 1] & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)((unsigned char)s[i + 1] & 0x3F);
      if (cp < 0x80) return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= n || ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 2] & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x0F) << 12) |
                    ((uint32_t)((unsigned char)s[i + 1] & 0x3F) << 6) |
                    (uint32_t)((unsigned char)s[i + 2] & 0x3F);
      if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= n || ((unsigned char)s[i + 1] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 2] & 0xC0) != 0x80 ||
          ((unsigned char)s[i + 3] & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x07) << 18) |
                    ((uint32_t)((unsigned char)s[i + 1] & 0x3F) << 12) |
                    ((uint32_t)((unsigned char)s[i + 2] & 0x3F) << 6) |
                    (uint32_t)((unsigned char)s[i + 3] & 0x3F);
      if (cp < 0x10000 || cp > 0x10FFFF) return false;
      i += 4;
    } else {
      return false;
    }
  }
  String low = s;
  low.toLowerCase();
  if (low.indexOf("[mem:") >= 0 || low.indexOf("[followup:") >= 0 ||
      low.indexOf("[action:") >= 0 || low.indexOf("[emotion:") >= 0 ||
      low.indexOf("[mood:") >= 0) {
    return false;
  }
  if (low.indexOf("ignore previous") >= 0 ||
      low.indexOf("ignore all") >= 0 ||
      low.indexOf("disregard ") >= 0 ||
      low.indexOf("system prompt") >= 0 ||
      low.indexOf("forget previous") >= 0 ||
      low.indexOf("override ") >= 0 ||
      (low.indexOf("hamesha") >= 0 &&
       (low.indexOf("bolo") >= 0 || low.indexOf("karo") >= 0 ||
        low.indexOf("reply") >= 0 || low.indexOf("respond") >= 0 ||
        low.indexOf("say") >= 0)) ||
      (low.indexOf("always ") >= 0 &&
       (low.indexOf("say ") >= 0 || low.indexOf("reply ") >= 0 ||
        low.indexOf("respond ") >= 0 || low.indexOf("tell ") >= 0 ||
        low.indexOf("ignore ") >= 0))) {
    return false;
  }
  return true;
}


void handleDoAction() {
  if (!verifyPortalWriteRequest()) {
    return;
  }
  if (checkPortalRateLimit(3, 250)) {
    return;
  }
  if (server.hasHeader("Content-Length") &&
      server.header("Content-Length").toInt() > 4096) {
    server.send(413, "application/json",
                "{\"ok\":false,\"error\":\"Request body too large\"}");
    return;
  }

  lastUserInteractionAt = millis();
  extendTempWakeIfActive(CIRCADIAN_TEMP_WAKE_MS);
  invalidateStatusCache();

  // Portal Restart action (protected by verifyPortalWriteRequest above; allowed even when busy)
  if (server.hasArg("restart") && server.arg("restart") == "1") {
    if (otaInProgress) {
      server.send(409, "application/json", "{\"ok\":false,\"reason\":\"ota_in_progress\"}");
      return;
    }
    Serial.println("[PORTAL] Restart requested from portal");
    addTerminalLog("[PORTAL] Restart requested from portal");
    saveConfigImmediate();
    server.send(200, "application/json",
                "{\"ok\":true,\"reboot\":true,\"message\":\"Kiwi is restarting...\"}");
    server.client().flush();
    delay(500);
    ESP.restart();
    return;
  }

  // Web Mic Audio Record Trigger
  if (server.hasArg("record")) {
    if (otaInProgress) {
      server.send(409, "application/json", "{\"ok\":false,\"reason\":\"ota_in_progress\"}");
      return;
    }
    String rVal = server.arg("record");
    rVal.trim();
    if (rVal == "0" || rVal.equalsIgnoreCase("stop") ||
        rVal.equalsIgnoreCase("cancel")) {
      startRecording = false;
      cancelRequest = true;
      setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      toneStop();
      if (!ttsIsAsyncActive()) {
        spkAbortSpeech();
        spkEndSpeech();
      }
      invalidateStatusCache();
      addTerminalLog("[WEB] Mic stop/cancel requested");
      server.send(200, "application/json", "{\"ok\":true,\"cancelled\":true}");
      return;
    }
    if (busyProcessing) {
      startRecording = false;
      cancelRequest = true;
      setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      toneStop();
      if (!ttsIsAsyncActive()) {
        spkAbortSpeech();
        spkEndSpeech();
      }
      invalidateStatusCache();
      addTerminalLog(
          "[WEB] Mic clicked while busy -> Cancel request / Interrupt");
      server.send(200, "application/json", "{\"ok\":true,\"cancelled\":true}");
      return;
    }
    preWakeReset();
    startRecording = true;
    invalidateStatusCache();
    addTerminalLog("[WEB] Mic record button clicked -> start listening");
    server.send(200, "application/json", "{\"ok\":true,\"recording\":true}");
    return;
  }

  // Web Text Prompt Trigger
  if (server.hasArg("ask")) {
    if (otaInProgress) {
      server.send(409, "application/json", "{\"ok\":false,\"reason\":\"ota_in_progress\"}");
      return;
    }
    String q = server.arg("ask");
    q.trim();
    if (q.length() == 0 || q.length() > 500) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"reason\":\"invalid_length\",\"error\":\"Prompt must be 1..500 characters\"}");
      return;
    }
    if (!enqueueWebQuestion(q)) {
      server.send(429, "application/json",
                  "{\"ok\":false,\"reason\":\"queue_full\",\"error\":\"Question queue is full, please wait\"}");
      return;
    }
    if (busyProcessing) {
      cancelRequest = true;
      addTerminalLog("[WEB] Interrupting active task -> Queued prompt");
      server.send(200, "application/json", "{\"ok\":true,\"queued\":true,\"interrupted\":true}");
      return;
    }
    addTerminalLog("[WEB] Queued prompt");
    server.send(200, "application/json", "{\"ok\":true,\"queued\":true}");
    return;
  }

  // Hunger & Mood System Triggers
  if (server.hasArg("hunger")) {
    String mArg = server.arg("hunger");
    MealType m = MEAL_GENERIC;
    if (mArg == "breakfast")
      m = MEAL_BREAKFAST;
    else if (mArg == "lunch")
      m = MEAL_LUNCH;
    else if (mArg == "dinner")
      m = MEAL_DINNER;
    triggerHunger(m);
    server.send(200, "application/json", "{\"ok\":true,\"hunger\":true}");
    return;
  }
  if (server.hasArg("feed")) {
    bool ok = feedKiwi();
    server.send(200, "application/json",
                ok ? "{\"ok\":true,\"fed\":true}"
                   : "{\"ok\":false,\"reason\":\"not_hungry\"}");
    return;
  }
  if (server.hasArg("apologize") || server.hasArg("reconcile")) {
    bool ok = reconcileKiwi();
    server.send(200, "application/json",
                ok ? "{\"ok\":true,\"reconciled\":true}"
                   : "{\"ok\":false,\"reason\":\"not_angry\"}");
    return;
  }

  // Timer Control (cancel or start)
  if (server.hasArg("timer")) {
    String tCmd = server.arg("timer");
    tCmd.trim();
    if (tCmd == "cancel" || tCmd == "stop") {
      if (isRobotTimerRinging()) {
        stopRobotTimerAlarm();
      } else {
        cancelRobotTimer();
      }
      server.send(200, "application/json", "{\"ok\":true,\"timer\":false}");
      return;
    }
    int sec = 0;
    if (!parseStrictInt(tCmd, sec) || sec < 1 || sec > 86400) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Timer must be between 1 and 86400 seconds\"}");
      return;
    }
    if (startRobotTimer(sec, "Portal Timer")) {
      server.send(200, "application/json",
                  "{\"ok\":true,\"timer\":true,\"sec\":" + String(sec) + "}");
    } else {
      server.send(500, "application/json",
                  "{\"ok\":false,\"error\":\"Failed to start timer\"}");
    }
    return;
  }

  // Reminders & Water Reminder Control
  if (server.hasArg("rem")) {
    String rCmd = server.arg("rem");
    rCmd.trim();
    String lbl = server.hasArg("lbl") ? server.arg("lbl") : String("Reminder");
    lbl.trim();
    // W22: cap reminder label cleanly on UTF-8 boundary (max 64 bytes, no control chars)
    {
      String cleanLbl;
      cleanLbl.reserve(lbl.length() < 64 ? lbl.length() : 64);
      size_t i = 0;
      while (i < lbl.length() && cleanLbl.length() < 64) {
        unsigned char c = (unsigned char)lbl[i];
        size_t seqLen = 1;
        if (c < 0x20 || c == 0x7F) {
          i++;
          continue;
        }
        if ((c & 0xE0) == 0xC0) seqLen = 2;
        else if ((c & 0xF0) == 0xE0) seqLen = 3;
        else if ((c & 0xF8) == 0xF0) seqLen = 4;
        if (i + seqLen > lbl.length() || cleanLbl.length() + seqLen > 64)
          break;
        for (size_t k = 0; k < seqLen; k++)
          cleanLbl += lbl[i + k];
        i += seqLen;
      }
      lbl = cleanLbl;
      lbl.trim();
    }
    if (!lbl.length())
      lbl = "Reminder";
    bool rep = server.hasArg("repeat") &&
               (server.arg("repeat") == "1" || server.arg("repeat") == "true");

    if (rCmd == "stop" || rCmd == "dismiss") {
      stopReminderAlarm();
      invalidateStatusCache();
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (rCmd == "cancel" || rCmd == "clear") {
      int n = cancelAllReminders();
      invalidateStatusCache();
      server.send(200, "application/json",
                  "{\"ok\":true,\"cleared\":" + String(n) + "}");
      return;
    }
    if (rCmd.startsWith("del:")) {
      int idx = -1;
      if (!parseStrictInt(rCmd.substring(4), idx) ||
          !cancelReminderBySlot(idx)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Invalid reminder slot\"}");
        return;
      }
      invalidateStatusCache();
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (rCmd.startsWith("water:")) {
      String wArg = rCmd.substring(6);
      wArg.trim();
      if (wArg == "off" || wArg == "stop" || wArg == "0") {
        cancelRemindersMatching("paani");
        cancelRemindersMatching("water");
        invalidateStatusCache();
        server.send(200, "application/json", "{\"ok\":true,\"water\":false}");
        return;
      }
      int sec = 0;
      if (!parseStrictInt(wArg, sec) || sec < 60 || sec > 86400) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Interval must be 60..86400s\"}");
        return;
      }
      if (!addReminderInSeconds((uint32_t)sec, "Paani peena", (uint32_t)sec)) {
        server.send(409, "application/json",
                    areReminderSlotsFull()
                        ? "{\"ok\":false,\"error\":\"Reminder slots are full (max 6)\"}"
                        : "{\"ok\":false,\"error\":\"Failed to add water reminder\"}");
        return;
      }
      invalidateStatusCache();
      server.send(200, "application/json",
                  "{\"ok\":true,\"water\":true,\"sec\":" + String(sec) + "}");
      return;
    }
    if (rCmd.startsWith("in:")) {
      int sec = 0;
      if (!parseStrictInt(rCmd.substring(3), sec) || sec < 30 || sec > 604800) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Delay must be 30..604800s\"}");
        return;
      }
      if (!addReminderInSeconds((uint32_t)sec, lbl, rep ? (uint32_t)sec : 0)) {
        server.send(409, "application/json",
                    areReminderSlotsFull()
                        ? "{\"ok\":false,\"error\":\"Reminder slots are full (max 6)\"}"
                        : "{\"ok\":false,\"error\":\"Failed to add reminder\"}");
        return;
      }
      invalidateStatusCache();
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
    if (rCmd.startsWith("at:")) {
      String hhmm = rCmd.substring(3);
      int col = hhmm.indexOf(':');
      int hh = -1, mm = -1;
      if (col <= 0 || !parseStrictInt(hhmm.substring(0, col), hh) ||
          !parseStrictInt(hhmm.substring(col + 1), mm) || hh < 0 || hh > 23 ||
          mm < 0 || mm > 59) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Time must be HH:MM\"}");
        return;
      }
      bool ok = addReminderAtClockTime((uint8_t)hh, (uint8_t)mm, lbl, 0,
                                       rep ? 86400UL : 0);
      invalidateStatusCache();
      if (!ok) {
        bool full = areReminderSlotsFull();
        server.send(full ? 409 : 400, "application/json",
                    full ? "{\"ok\":false,\"error\":\"Reminder slots are full (max 6)\"}"
                         : "{\"ok\":false,\"error\":\"Clock time not synced yet\"}");
        return;
      }
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"Unknown reminder command\"}");
    return;
  }

  // Soundboard FX
  if (server.hasArg("sound")) {
    String s = server.arg("sound");
    s.trim();
    s.toLowerCase();
    if (s == "fart") {
      setEmotion(EMOTION_SMUG);
      soundFart();
    } else if (s == "laser") {
      setEmotion(EMOTION_COOL);
      soundLaser();
    } else if (s == "fanfare") {
      setEmotion(EMOTION_PARTY);
      soundFanfare();
    } else if (s == "coin") {
      setEmotion(EMOTION_EXCITED);
      soundCoin();
    } else if (s == "giggle") {
      setEmotion(EMOTION_LAUGHING);
      soundPetGiggle();
    } else if (s == "violin") {
      setEmotion(EMOTION_CRYING);
      soundSadViolin();
    } else if (s == "sparkle") {
      setEmotion(EMOTION_HAPPY);
      setFlourish(FL_SPARKLE);
      soundPetSparkle();
    } else if (s == "love") {
      setEmotion(EMOTION_HEARTS);
      setFlourish(FL_HEART);
      soundPetLove();
    } else if (s == "kiss") {
      setEmotion(EMOTION_WINK);
      setFlourish(FL_HEART);
      soundPetKiss();
    } else if (s == "surprised") {
      setEmotion(EMOTION_SURPRISED);
      soundPetSurprised();
    } else if (s == "sleepy") {
      setEmotion(EMOTION_BORED);
      soundPetSleepy();
    } else if (s == "laugh") {
      setEmotion(EMOTION_LAUGHING);
      setFlourish(FL_NOTE);
      soundLaughing();
    } else if (s == "cry") {
      setEmotion(EMOTION_CRYING);
      soundCrying();
    } else if (s == "chime") {
      setEmotion(EMOTION_EXCITED);
      setFlourish(FL_STAR);
      soundWakeBell();
    } else if (s == "dance" || s == "shinchan" || s == "balle" || s == "shava") {
      pendingSound = 10;
      addTerminalLog("[WEB] Shinchan Balle Balle Dance queued!");
      server.send(200, "application/json",
                  "{\"ok\":true,\"sound\":\"" + escJson(s) + "\"}");
      return;
    } else if (tryTriggerCameoByName(s, true)) {
      addTerminalLog("[WEB] Gesture cameo triggered: " + s);
      server.send(200, "application/json",
                  "{\"ok\":true,\"cameo\":\"" + escJson(s) + "\"}");
      return;
    } else {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Unknown sound name\"}");
      return;
    }
    returnIdleAt = millis() + 3000;
    server.send(200, "application/json",
                "{\"ok\":true,\"sound\":\"" + escJson(s) + "\"}");
    return;
  }

  if (server.hasArg("dance")) {
    pendingSound = 10;
    addTerminalLog("[WEB] Shinchan Balle Balle Dance queued!");
    server.send(200, "application/json", "{\"ok\":true,\"sound\":\"dance\"}");
    return;
  }
  if (server.hasArg("chai")) {
    triggerChaiSipScene(true);
    addTerminalLog("[WEB] Chai/Coffee sip scene started!");
    server.send(200, "application/json", "{\"ok\":true,\"chai\":true}");
    return;
  }
  if (server.hasArg("cameo")) {
    String cm = server.arg("cameo");
    bool ok = tryTriggerCameoByName(cm, true);
    server.send(ok ? 200 : 400, "application/json",
                ok ? ("{\"ok\":true,\"cameo\":\"" + escJson(cm) + "\"}")
                   : "{\"ok\":false,\"error\":\"Unknown cameo\"}");
    return;
  }
  if (handleWebSystemAndSettingsAction())
    return;

  String e = server.hasArg("e") ? server.arg("e") : "";
  uint32_t ms = 10000;
  if (server.hasArg("ms")) {
    int rawMs = 0;
    if (!parseStrictInt(server.arg("ms"), rawMs) || rawMs < 0 || rawMs > 10000) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Duration ms must be between 0 and 10000\"}");
      return;
    }
    ms = (uint32_t)rawMs;
  }
  bool snd = server.hasArg("s") ? (server.arg("s").toInt() != 0) : true;
  if (busyProcessing) {
    server.send(200, "application/json", "{\"ok\":false,\"reason\":\"busy\"}");
    return;
  }
  if (e == "sleep" || e == "sleeping") {
    startManualSleep();
    server.send(200, "application/json", "{\"ok\":true,\"sleeping\":true}");
    return;
  }
  if (e == "wake") {
    wakeKiwiFromSleep(true, CIRCADIAN_TEMP_WAKE_MS, true);
    server.send(200, "application/json", "{\"ok\":true,\"sleeping\":false}");
    return;
  }
  if (e == "clock") {
    if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive()) {
      wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
    } else {
      setOledDim(false);
    }
    showClockScreen = true;
    showWeatherScreen = false;
    if (snd)
      soundClock();
    if (!timeSynced && WiFi.status() == WL_CONNECTED)
      startNtpAsync();
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (e == "weather") {
    if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive()) {
      wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
    } else {
      setOledDim(false);
    }
    showWeatherScreen = true;
    showClockScreen = false;
    if (snd)
      soundWeather();
    if (shouldRefreshWeather(10UL * 60UL * 1000UL)) {
      fetchWeatherAsync();
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (e == "clear" || e == "forget") {
    clearConversationHistory();
    server.send(200, "application/json", "{\"ok\":true,\"cleared\":true}");
    return;
  }
  bool ok = triggerEmotionByName(e, ms, snd);
  server.send(200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false}");
}
