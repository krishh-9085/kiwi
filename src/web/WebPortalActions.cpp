#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "behavior/HungerEngine.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/FaceExpressions.h"
#include "face/FaceIdle.h"
#include "face/SleepyWakeAnim.h"
#include "behavior/CircadianEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/KiwiUsbHid.h"
#include "hardware/RgbLed.h"
#include "hardware/WakeWordEngine.h"
#include "ai/AiService.h"
#include "memory/MemoryService.h"
#include "integrations/EmailService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/WebPortal.h"
#include "web/WebPortalApiInternal.h"
#include <WebServer.h>
#include <WiFi.h>

static bool isValidSafeMemoryText(const String &s, size_t maxBytes, bool allowEmpty) {
  if (s.length() > maxBytes)
    return false;
  if (!allowEmpty && s.length() == 0)
    return false;
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c >= 0x7F)
      return false;
  }
  String low = s;
  low.toLowerCase();
  if (low.indexOf("[mem:") >= 0 || low.indexOf("[followup:") >= 0 ||
      low.indexOf("[action:") >= 0) {
    return false;
  }
  return true;
}

void handleDoAction() {
  if (!verifyPortalWriteRequest()) {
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
    webQueuedQuestion = q;
    if (busyProcessing) {
      cancelRequest = true;
      addTerminalLog("[WEB] Interrupting active task -> Queued prompt: \"" + q + "\"");
      server.send(200, "application/json", "{\"ok\":true,\"queued\":true,\"interrupted\":true}");
      return;
    }
    addTerminalLog("[WEB] Queued prompt: \"" + q + "\"");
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
    startRobotTimer(sec, "Portal Timer");
    server.send(200, "application/json",
                "{\"ok\":true,\"timer\":true,\"sec\":" + String(sec) + "}");
    return;
  }

  // Reminders & Water Reminder Control
  if (server.hasArg("rem")) {
    String rCmd = server.arg("rem");
    rCmd.trim();
    String lbl = server.hasArg("lbl") ? server.arg("lbl") : String("Reminder");
    lbl.trim();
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
      addReminderInSeconds((uint32_t)sec, "Paani peena", (uint32_t)sec);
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
      addReminderInSeconds((uint32_t)sec, lbl, rep ? (uint32_t)sec : 0);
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
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Clock time not synced yet\"}");
        return;
      }
      server.send(200, "application/json", "{\"ok\":true}");
      return;
    }
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"Unknown reminder command\"}");
    return;
  }

  // Host PC / Laptop Control over USB HID (/do?pc=sleep|wake|lock|play|next|prev|mute|vol_up|vol_dn)
  if (server.hasArg("pc")) {
    String pcAct = server.arg("pc");
    pcAct.trim();
    pcAct.toLowerCase();
    bool ready = isUsbHidReady();
    bool ok = ready && executeUsbPcAction(pcAct);
    server.send(ok ? 200 : (ready ? 400 : 503), "application/json",
                "{\"ok\":" + String(ok ? "true" : "false") +
                    ",\"usbReady\":" + String(ready ? "true" : "false") +
                    ",\"action\":\"" + escJson(pcAct) + "\"}");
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
      playBootChime();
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
  if (server.hasArg("repeat")) {
    if (!hasLastTtsReplay()) {
      server.send(200, "application/json",
                  "{\"ok\":false,\"reason\":\"empty\"}");
      return;
    }
    pendingSound = 11;
    server.send(200, "application/json",
                "{\"ok\":true,\"replaying\":true}");
    return;
  }

  // Test & Check Gmail Bridge Now (/do?check_email=1)
  if (server.hasArg("check_email")) {
    if (otaInProgress) {
      server.send(409, "application/json",
                  "{\"ok\":false,\"error\":\"ota_in_progress\"}");
      return;
    }
    if (!isEmailBridgeConfigured()) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Save your Gmail Bridge URL first\"}");
      return;
    }
    if (WiFi.status() != WL_CONNECTED) {
      server.send(503, "application/json",
                  "{\"ok\":false,\"error\":\"Wi-Fi offline\"}");
      return;
    }
    std::vector<KiwiEmailItem> mails;
    int unread = 0;
    String err;
    bool ok = fetchEmails("latest", 1, mails, unread, &err);
    invalidateStatusCache();
    if (!ok) {
      server.send(200, "application/json",
                  "{\"ok\":false,\"error\":\"" + escJson(err) + "\"}");
      return;
    }
    String from = mails.empty() ? "" : mails[0].from;
    String subj = mails.empty() ? "" : mails[0].subject;
    server.send(200, "application/json",
                "{\"ok\":true,\"unread\":" + String(unread) +
                    ",\"from\":\"" + escJson(from) +
                    "\",\"subject\":\"" + escJson(subj) + "\"}");
    return;
  }

  // Custom OLED Marquee Banner
  if (server.hasArg("banner")) {
    String bTxt = server.arg("banner");
    bTxt.trim();
    if (bTxt.length() == 0 || bTxt.length() > 120) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Banner must be 1..120 characters\"}");
      return;
    }
    {
      DisplayLockGuard lock(150);
      if (!lock.locked()) {
        server.send(503, "application/json", "{\"ok\":false,\"error\":\"display busy\"}");
        return;
      }
      bannerText = bTxt;
      bannerActive = true;
      bannerScrollX = SCREEN_WIDTH + 10;
      bannerLoops = 0;
      showClockScreen = false;
      showWeatherScreen = false;
    }
    soundPetSparkle();
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (server.hasArg("stopbanner")) {
    bannerActive = false;
    setEmotion(EMOTION_IDLE);
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }

  // Autonomous Boredom Live Toggle
  if (server.hasArg("boredom")) {
    boredomEnabled = parsePortalBool(server.arg("boredom"));
    saveConfig();
    Serial.printf("[PORTAL] Boredom toggle live set to: %d\n", boredomEnabled);
    server.send(200, "application/json",
                boredomEnabled ? "{\"ok\":true,\"boredom\":true}"
                               : "{\"ok\":true,\"boredom\":false}");
    return;
  }

  // Autonomous Boredom Interval Live Action
  if (server.hasArg("boredom_mins")) {
    int m = 0;
    if (!parseStrictInt(server.arg("boredom_mins"), m) || m < 1 || m > 60) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"boredom_mins must be 1..60\"}");
      return;
    }
    boredomMinutes = m;
    saveConfig();
    resetBoredomInterval();
    Serial.printf("[PORTAL] Boredom interval live set to: %d minutes\n",
                  boredomMinutes);
    server.send(200, "application/json",
                "{\"ok\":true,\"boredom_mins\":" + String(boredomMinutes) +
                    "}");
    return;
  }

  // Custom OLED Eye Skin Action
  if (server.hasArg("skin")) {
    String s = server.arg("skin");
    EyeSkin nextSkin = SKIN_KIWI;
    if (!tryParseEyeSkinArg(s, nextSkin)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Unknown eye skin\"}");
      return;
    }
    currentEyeSkin = nextSkin;
    s.trim();
    s.toLowerCase();

    saveConfig();

    soundPetSparkle();
    Serial.printf("[PORTAL] Eye skin switched to: %d\n",
                  (int)currentEyeSkin.load());
    server.send(200, "application/json",
                "{\"ok\":true,\"skin\":\"" + escJson(s) + "\"}");
    return;
  }

  // Live Toggle / Set Sleep Mode
  if (server.hasArg("sleep")) {
    String slp = server.arg("sleep");
    bool targetSleep = (slp == "toggle") ? !(manualSleep || inCircadianSleep)
                                         : parsePortalBool(slp);
    if (targetSleep) {
      startManualSleep();
    } else {
      wakeKiwiFromSleep(true, CIRCADIAN_TEMP_WAKE_MS, true);
    }
    bool sleepingNow = (manualSleep || inCircadianSleep);
    Serial.printf("[PORTAL] Sleep mode set to: %d (skipTonight=%d)\n",
                  (int)sleepingNow, (int)circadianSkipTonight.load());
    server.send(200, "application/json",
                "{\"ok\":true,\"sleeping\":" +
                    String(sleepingNow ? "true" : "false") +
                    ",\"skip_tonight\":" +
                    String(circadianSkipTonight ? "true" : "false") + "}");
    return;
  }

  // Live Snooze (temporary wake from scheduled sleep without disabling it)
  if (server.hasArg("snooze")) {
    int mins = 0;
    if (!parseStrictInt(server.arg("snooze"), mins) || mins < 1 || mins > 180) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Snooze must be 1..180 minutes\"}");
      return;
    }
    wakeKiwiFromSleep(false, (uint32_t)mins * 60000UL, true);
    Serial.printf("[PORTAL] Snooze wake set for %d min\n", mins);
    server.send(200, "application/json",
                "{\"ok\":true,\"sleeping\":false,\"snoozeMin\":" +
                    String(mins) + ",\"tempWakeSec\":" +
                    String(mins * 60) + "}");
    return;
  }

  // Live Eco Hardware Sleep Toggle (false = Desk Mode, true = Hardware Light/Deep Sleep)
  if (server.hasArg("eco_sleep")) {
    ecoSleepEnabled = parsePortalBool(server.arg("eco_sleep"));
    saveConfig();
    Serial.printf("[PORTAL] Eco Hardware Sleep set to: %d\n", ecoSleepEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"eco_sleep\":" +
                    String(ecoSleepEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Timezone Offset (minutes from UTC, e.g. 330 for IST +5:30)
  if (server.hasArg("tz_min")) {
    int tz = 0;
    if (!parseStrictInt(server.arg("tz_min"), tz) || tz < -720 || tz > 840) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"tz_min must be between -720 and 840\"}");
      return;
    }
    tzOffsetMin = tz;
    saveConfig();
    startNtpAsync();
    ntpNeedsRefresh = true;
    onCircadianScheduleChanged();
    Serial.printf("[PORTAL] Timezone offset set to: %d min\n", tzOffsetMin);
    char localStr[8] = "";
    struct tm ti;
    if (timeSynced && getLocalTime(&ti, 10)) {
      snprintf(localStr, sizeof(localStr), "%02d:%02d", ti.tm_hour, ti.tm_min);
    }
    server.send(200, "application/json",
                "{\"ok\":true,\"tz_min\":" + String(tzOffsetMin) +
                    ",\"localTime\":\"" + String(localStr) + "\"}");
    return;
  }

  // Live Circadian Night Sleep Schedule
  if (server.hasArg("circ_en") || server.hasArg("circ_start") ||
      server.hasArg("circ_smin") || server.hasArg("circ_end") ||
      server.hasArg("circ_emin")) {
    bool changed = false;
    if (server.hasArg("circ_en")) {
      circadianSleepEnabled = parsePortalBool(server.arg("circ_en"));
      changed = true;
    }
    if (server.hasArg("circ_start")) {
      int h = circadianSleepStart;
      int m = circadianSleepStartMin;
      if (parseScheduleTimeString(server.arg("circ_start"), h, m)) {
        circadianSleepStart = h;
        circadianSleepStartMin = m;
        changed = true;
      }
    }
    if (server.hasArg("circ_smin")) {
      int sm = server.arg("circ_smin").toInt();
      if (sm >= 0 && sm <= 59) {
        circadianSleepStartMin = sm;
        changed = true;
      }
    }
    if (server.hasArg("circ_end")) {
      int h = circadianSleepEnd;
      int m = circadianSleepEndMin;
      if (parseScheduleTimeString(server.arg("circ_end"), h, m)) {
        circadianSleepEnd = h;
        circadianSleepEndMin = m;
        changed = true;
      }
    }
    if (server.hasArg("circ_emin")) {
      int em = server.arg("circ_emin").toInt();
      if (em >= 0 && em <= 59) {
        circadianSleepEndMin = em;
        changed = true;
      }
    }
    if (changed) {
      saveConfig();
      onCircadianScheduleChanged();
      Serial.printf("[PORTAL] Circadian schedule updated: en=%d %02d:%02d -> %02d:%02d\n",
                    circadianSleepEnabled, circadianSleepStart,
                    circadianSleepStartMin, circadianSleepEnd,
                    circadianSleepEndMin);
    }
    char startStr[8], endStr[8];
    snprintf(startStr, sizeof(startStr), "%02d:%02d", circadianSleepStart, circadianSleepStartMin);
    snprintf(endStr, sizeof(endStr), "%02d:%02d", circadianSleepEnd, circadianSleepEndMin);
    bool sleepingNow = (manualSleep || inCircadianSleep);
    server.send(200, "application/json",
                "{\"ok\":true,\"circ_en\":" +
                    String(circadianSleepEnabled ? "true" : "false") +
                    ",\"circ_start\":" + String(circadianSleepStart) +
                    ",\"circ_smin\":" + String(circadianSleepStartMin) +
                    ",\"circ_end\":" + String(circadianSleepEnd) +
                    ",\"circ_emin\":" + String(circadianSleepEndMin) +
                    ",\"startStr\":\"" + String(startStr) + "\"" +
                    ",\"endStr\":\"" + String(endStr) + "\"" +
                    ",\"sleeping\":" + String(sleepingNow ? "true" : "false") +
                    ",\"active\":" + String(inCircadianSleep ? "true" : "false") + "}");
    return;
  }

  // Live Greetings Toggle
  if (server.hasArg("greet_en")) {
    greetingsEnabled = parsePortalBool(server.arg("greet_en"));
    saveConfig();
    Serial.printf("[PORTAL] Greetings toggle live set to: %d\n",
                  greetingsEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"greet_en\":" +
                    String(greetingsEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Hunger Routine Toggle
  if (server.hasArg("hunger_en")) {
    hungerEnabled = parsePortalBool(server.arg("hunger_en"));
    saveConfig();
    if (!hungerEnabled && (isKiwiHungry() || isKiwiAngry())) {
      clearHungerState(true);
    }
    Serial.printf("[PORTAL] Hunger toggle live set to: %d\n", hungerEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"hunger_en\":" +
                    String(hungerEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Sound-Reactive Face Toggle
  if (server.hasArg("snd_react")) {
    soundReactiveEnabled = parsePortalBool(server.arg("snd_react"));
    saveConfig();
    Serial.printf("[PORTAL] Sound reactive face live set to: %d\n",
                  (int)soundReactiveEnabled.load());
    server.send(200, "application/json",
                "{\"ok\":true,\"snd_react\":" +
                    String(soundReactiveEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Wake-Word Toggle & Cutoff Tuning
  if (server.hasArg("ww_en")) {
    wakeWordEnabled = parsePortalBool(server.arg("ww_en"));
    wakeWordSetEnabled(wakeWordEnabled);
    saveConfig();
    Serial.printf("[PORTAL] Wake-word live set to: %d\n", (int)(bool)wakeWordEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_en\":" +
                    String(wakeWordEnabled ? "true" : "false") + "}");
    return;
  }

  if (server.hasArg("ww_cutoff")) {
    float c = 0.0f;
    if (!parseStrictFloat(server.arg("ww_cutoff"), c) || c < 0.10f || c > 0.99f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"ww_cutoff must be between 0.10 and 0.99\"}");
      return;
    }
    wakeWordCutoff = c;
    wakeWordSetSensitivity(wakeWordCutoff);
    saveConfig();
    invalidateStatusCache();
    Serial.printf("[PORTAL] Wake-word cutoff set to: %.2f\n", wakeWordCutoff);
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_cutoff\":" + String(wakeWordCutoff, 2) +
                    "}");
    return;
  }

  // Live Wake-Word Model Switch (0=Alexa, 1=Hey Kiwi)
  if (server.hasArg("ww_model")) {
    uint8_t mIdx = WAKE_WORD_ALEXA;
    if (!wakeWordParseModelIndex(server.arg("ww_model"), mIdx)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid wake-word model\"}");
      return;
    }
    bool ok = wakeWordSetModel(mIdx);
    if (!ok) {
      server.send(200, "application/json",
                  "{\"ok\":false,\"error\":\"Model switch failed\"}");
      return;
    }
    saveConfig();
    invalidateStatusCache();
    Serial.printf(
        "[PORTAL] Wake-word model switched to: %d (%s), cutoff: %.2f\n",
        wakeWordModel, wakeWordGetModelName(), wakeWordCutoff);
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_model\":" + String(wakeWordModel) +
                    ",\"name\":\"" + String(wakeWordGetModelName()) +
                    "\",\"cutoff\":" + String(wakeWordCutoff, 2) + "}");
    return;
  }

  // Live Wake-Word Gain Tuning (0.5 to 20.0, default 8.0)
  if (server.hasArg("ww_gain")) {
    float g = 0.0f;
    if (!parseStrictFloat(server.arg("ww_gain"), g) || g < 0.5f || g > 20.0f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"ww_gain must be between 0.5 and 20.0\"}");
      return;
    }
    wakeWordSetGain(g);
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_gain\":" + String(wakeWordGain, 1) + "}");
    return;
  }

  // Live Wake-Word Secondary Spike Clause Toggle (default false)
  if (server.hasArg("ww_spike")) {
    bool sp = parsePortalBool(server.arg("ww_spike"));
    wakeWordSetSpikeTrigger(sp);
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_spike\":" +
                    String(wakeWordSpikeTrigger ? "true" : "false") + "}");
    return;
  }

  // Live Smart Follow-Up ("Listen on ?") Toggle (default true)
  if (server.hasArg("fup_q")) {
    followUpOnQuestion = parsePortalBool(server.arg("fup_q"));
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"fup_q\":" +
                    String(followUpOnQuestion ? "true" : "false") + "}");
    return;
  }

  // Live STT Adaptive Endpointer Parameters Tuning
  if (server.hasArg("stt_trail_ms") || server.hasArg("stt_noise_k") ||
      server.hasArg("stt_rel_k") || server.hasArg("stt_max_sil")) {
    if (server.hasArg("stt_trail_ms")) {
      int v = server.arg("stt_trail_ms").toInt();
      if (v >= 100 && v <= 3000)
        sttTrailingMs = v;
    }
    if (server.hasArg("stt_noise_k")) {
      float v = server.arg("stt_noise_k").toFloat();
      if (v >= 1.1f && v <= 10.0f)
        sttNoiseK = v;
    }
    if (server.hasArg("stt_rel_k")) {
      float v = server.arg("stt_rel_k").toFloat();
      if (v >= 0.0f && v <= 1.0f)
        sttRelK = v;
    }
    if (server.hasArg("stt_max_sil")) {
      int v = server.arg("stt_max_sil").toInt();
      if (v >= 300 && v <= 5000)
        sttMaxSilenceMs = v;
    }
    saveConfig();
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }

  // Live Microphone Slot Selection (0=Left, 1=Right, -1=Auto)
  if (server.hasArg("micslot")) {
    int s = server.arg("micslot").toInt();
    if (s < 0) {
      setMicSlotLocked(false);
    } else {
      setMicSlot(s, false, true);
      setMicSlotLocked(true);
    }
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"micslot\":" + String(getMicSlot()) +
                    ",\"micslot_lock\":" +
                    String(isMicSlotLocked() ? "true" : "false") + "}");
    return;
  }

  // Live Microphone Slot Lock Toggle
  if (server.hasArg("micslot_lock")) {
    bool lk = parsePortalBool(server.arg("micslot_lock"));
    setMicSlotLocked(lk);
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"micslot\":" + String(getMicSlot()) +
                    ",\"micslot_lock\":" +
                    String(isMicSlotLocked() ? "true" : "false") + "}");
    return;
  }

  // Live RGB LED (Pin 48) Toggle
  if (server.hasArg("rgb_en")) {
    rgbLedEnabled = parsePortalBool(server.arg("rgb_en"));
    rgbLedSetEnabled(rgbLedEnabled);
    saveConfig();
    Serial.printf("[PORTAL] Pin 48 RGB LED live set to: %d\n",
                  (int)rgbLedEnabled.load());
    server.send(200, "application/json",
                "{\"ok\":true,\"rgb_en\":" +
                    String(rgbLedEnabled ? "true" : "false") + "}");
    return;
  }

  // Live RGB LED (Pin 48) Brightness (0-100%)
  if (server.hasArg("rgb_bright")) {
    int bPct = server.arg("rgb_bright").toInt();
    if (bPct < 0)
      bPct = 0;
    if (bPct > 100)
      bPct = 100;
    rgbLedBrightness = (uint8_t)((bPct * 255) / 100);
    rgbLedSetBrightness(rgbLedBrightness);
    saveConfig();
    Serial.printf("[PORTAL] Pin 48 RGB LED brightness set to: %d%% (%d/255)\n",
                  bPct, (int)rgbLedBrightness.load());
    server.send(200, "application/json",
                "{\"ok\":true,\"rgb_bright\":" + String(bPct) + "}");
    return;
  }

  // Live RGB LED (Pin 48) Custom Color (Hex "#RRGGBB", "RRGGBB", or
  // "%23RRGGBB")
  if (server.hasArg("rgb_color")) {
    String c = server.arg("rgb_color");
    c.trim();
    if (c.startsWith("%23"))
      c = c.substring(3);
    else if (c.startsWith("#"))
      c = c.substring(1);
    bool validHex = (c.length() == 6);
    for (size_t i = 0; validHex && i < 6; i++) {
      if (!isxdigit((unsigned char)c[i]))
        validHex = false;
    }
    if (!validHex) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid rgb_color (expected 6 hex digits)\"}");
      return;
    }
    c.toUpperCase();
    unsigned long hexVal = strtoul(c.c_str(), NULL, 16);
    uint8_t r = (hexVal >> 16) & 0xFF;
    uint8_t g = (hexVal >> 8) & 0xFF;
    uint8_t b = hexVal & 0xFF;
    rgbLedSetOverride(r, g, b);
    Serial.printf(
        "[PORTAL] Pin 48 RGB LED color set to: #%06X (R:%d, G:%d, B:%d)\n",
        (unsigned int)hexVal, r, g, b);
    server.send(200, "application/json",
                "{\"ok\":true,\"rgb_color\":\"#" + escJson(c) + "\"}");
    return;
  }

  // Live RGB LED (Pin 48) Clear Custom Override (Restore auto mood sync)
  if (server.hasArg("rgb_clear")) {
    rgbLedClearOverride();
    Serial.println(
        "[PORTAL] Pin 48 RGB LED override cleared (auto mood sync restored)");
    server.send(200, "application/json", "{\"ok\":true,\"rgb_clear\":true}");
    return;
  }

  // Live Toggle Mouth & Lips
  if (server.hasArg("mouth")) {
    showMouth = parsePortalBool(server.arg("mouth"));
    saveConfig();
    invalidateStatusCache();
    server.send(
        200, "application/json",
        "{\"ok\":true,\"mouth\":" + String(showMouth ? "true" : "false") + "}");
    return;
  }

  // Live Toggle Reduced Motion (calm idle: no sigh/yawn/head tilt, lower blink rate)
  if (server.hasArg("reduced_motion")) {
    reducedMotionEnabled = parsePortalBool(server.arg("reduced_motion"));
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"reducedMotion\":" +
                    String(reducedMotionEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Display Day Brightness Action
  if (server.hasArg("brightness")) {
    int b = server.arg("brightness").toInt();
    if (b < 0)
      b = 0;
    if (b > 100)
      b = 100;
    displayBrightness = b;
    lastUserInteractionAt = millis();
    saveConfig();
    updateDisplayBrightnessMode();
    Serial.printf("[PORTAL] Day Brightness live set to: %d%%\n",
                  displayBrightness);
    server.send(200, "application/json",
                "{\"ok\":true,\"brightness\":" + String(displayBrightness) +
                    "}");
    return;
  }

  // Live Display Night Brightness Action
  if (server.hasArg("night_bright")) {
    int nb = server.arg("night_bright").toInt();
    if (nb < 0)
      nb = 0;
    if (nb > 100)
      nb = 100;
    nightBrightness = nb;
    saveConfig();
    updateDisplayBrightnessMode();
    Serial.printf("[PORTAL] Night Brightness live set to: %d%%\n",
                  nightBrightness);
    server.send(200, "application/json",
                "{\"ok\":true,\"night_bright\":" + String(nightBrightness) +
                    "}");
    return;
  }

  // Live Night Mode Action (0: Same as day, 1: Dim, 2: Screen off)
  if (server.hasArg("night_mode")) {
    int nm = server.arg("night_mode").toInt();
    if (nm >= 0 && nm <= 2) {
      nightMode = nm;
      saveConfig();
      updateDisplayBrightnessMode();
      Serial.printf("[PORTAL] Night Mode live set to: %d\n", nightMode);
      server.send(200, "application/json",
                  "{\"ok\":true,\"night_mode\":" + String(nightMode) + "}");
      return;
    }
  }

  // Live Idle OLED Auto-Dim Toggle (60s idle dimming)
  if (server.hasArg("idle_dim")) {
    idleDimEnabled = parsePortalBool(server.arg("idle_dim"));
    saveConfig();
    if (!idleDimEnabled) {
      setOledDim(false);
    }
    Serial.printf("[PORTAL] Idle OLED Auto-Dim set to: %d\n", idleDimEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"idle_dim\":" +
                    String(idleDimEnabled ? "true" : "false") + "}");
    return;
  }

  // Live Speaker Volume Action
  if (server.hasArg("vol") || server.hasArg("volume")) {
    int v = server.hasArg("vol") ? server.arg("vol").toInt()
                                 : server.arg("volume").toInt();
    if (v < 0)
      v = 0;
    if (v > 100)
      v = 100;
    speakerVolume = v;
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    if (isDrag) {
      saveConfig();
    } else {
      saveVolumeNvsOnly();
    }
    Serial.printf("[PORTAL] Speaker volume live set to: %d%% (%s)\n",
                  speakerVolume, isDrag ? "drag-debounced" : "saved");
    server.send(200, "application/json",
                "{\"ok\":true,\"volume\":" + String(speakerVolume) + "}");
    return;
  }

  // Live Face Tween Duration (0 to 1000 ms)
  if (server.hasArg("face_tween")) {
    int ft = constrain(server.arg("face_tween").toInt(), 0, 1000);
    faceTweenMs = ft;
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"face_tween\":" + String(faceTweenMs.load()) + "}");
    return;
  }

  // Live Reply Language ("", "hi", "en")
  if (server.hasArg("replang")) {
    String rl = server.arg("replang");
    rl.trim();
    rl.toLowerCase();
    if (rl == "auto")
      rl = "";
    if (rl != "" && rl != "hi" && rl != "en")
      rl = "";
    replyLang = rl;
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"replang\":\"" + escJson(replyLang) + "\"}");
    return;
  }

  // Live Personality Mode Switch ("friendly", "funny", "serious", "savage", "cute", "custom")
  if (server.hasArg("personality")) {
    String p = server.arg("personality");
    bool changed = (personalityMode != normalizePersonalityMode(p));
    applyPersonalityMode(p, true, true, true);
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"personality\":\"" + escJson(personalityMode) +
                    "\",\"label\":\"" +
                    escJson(String(getPersonalityLabel(personalityMode))) +
                    "\",\"historyCleared\":" +
                    String(changed ? "true" : "false") +
                    ",\"prompt\":\"" + escJson(getEffectiveSystemPrompt()) +
                    "\",\"customPrompt\":\"" + escJson(systemPrompt) +
                    "\"}");
    return;
  }

  // Live Sarvam TTS Speech Speed ("pace", 0.75 - 1.35)
  if (server.hasArg("tts_pace")) {
    float sp = server.arg("tts_pace").toFloat();
    if (sp < 0.75f)
      sp = 0.75f;
    if (sp > 1.35f)
      sp = 1.35f;
    ttsPace = sp;
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"tts_pace\":" + String(ttsPace, 2) + "}");
    return;
  }

  // Memory & Diary Actions
  if (server.hasArg("clearmem")) {
    clearAllMemory();
    invalidateStatusCache();
    server.send(200, "application/json", "{\"ok\":true,\"cleared\":true}");
    return;
  }
  if (server.hasArg("delmem")) {
    int idx = -1;
    if (!parseStrictInt(server.arg("delmem"), idx) || idx < 0 ||
        idx >= kiwiMemory.memoryCount) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid memory index\"}");
      return;
    }
    bool ok = removeMemoryFact(idx);
    invalidateStatusCache();
    if (!ok) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return;
    }
    server.send(200, "application/json", "{\"ok\":true,\"deleted\":true}");
    return;
  }
  if (server.hasArg("addmem")) {
    String fact = server.arg("addmem");
    fact.trim();
    if (!isValidSafeMemoryText(fact, 160, false)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Fact must be 1..160 printable ASCII characters without control tags\"}");
      return;
    }
    if (!addMemoryFactNoSave(fact, true)) {
      server.send(200, "application/json", "{\"ok\":false,\"duplicate\":true}");
      return;
    }
    bool saved = saveMemory();
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (server.hasArg("setname")) {
    String nm = server.arg("setname");
    nm.trim();
    if (!isValidSafeMemoryText(nm, 40, true)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Owner name must be <=40 printable ASCII characters\"}");
      return;
    }
    bool saved = setOwnerName(nm);
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (server.hasArg("setfriends")) {
    String fr = server.arg("setfriends");
    fr.trim();
    if (!isValidSafeMemoryText(fr, 300, true)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Friends list must be <=300 printable ASCII characters\"}");
      return;
    }
    bool saved = setFriendsFamily(fr);
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (server.hasArg("clearfollowup")) {
    clearPendingFollowUp();
    invalidateStatusCache();
    server.send(200, "application/json", "{\"ok\":true,\"cleared\":true}");
    return;
  }

  String e = server.hasArg("e") ? server.arg("e") : "";
  uint32_t ms =
      server.hasArg("ms") ? (uint32_t)server.arg("ms").toInt() : 60000;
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
