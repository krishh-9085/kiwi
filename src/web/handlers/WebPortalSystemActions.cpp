#include "commands/actions/ActionExecutor.h"
#include "behavior/state/FestivalCalendar.h"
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
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>


extern bool isValidSafeMemoryText(const String &s, size_t maxBytes, bool allowEmpty);

bool handleWebSystemAndSettingsAction() {
  if (server.hasArg("banner")) {
    String bTxt = server.arg("banner");
    bTxt.trim();
    if (bTxt.length() == 0 || bTxt.length() > 120) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Banner must be 1..120 characters\"}");
      return true;
    }
    {
      DisplayLockGuard lock(150);
      if (!lock.locked()) {
        server.send(503, "application/json", "{\"ok\":false,\"error\":\"display busy\"}");
        return true;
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
    return true;
  }
  if (server.hasArg("stopbanner")) {
    bannerActive = false;
    setEmotion(EMOTION_IDLE);
    server.send(200, "application/json", "{\"ok\":true}");
    return true;
  }

  // Runtime USB Serial Logs Live Toggle
  if (server.hasArg("ser_logs")) {
    bool en = parsePortalBool(server.arg("ser_logs"));
    serialLogsEnabled.store(en, std::memory_order_relaxed);
    Preferences p;
    if (p.begin("myrobot", false)) {
      p.putBool("ser_logs", en);
      p.end();
    }
    if (en) {
      Serial.println("[PORTAL] Serial logs ENABLED via UI");
    }
    server.send(200, "application/json",
                en ? "{\"ok\":true,\"ser_logs\":true}"
                   : "{\"ok\":true,\"ser_logs\":false}");
    return true;
  }

  // Autonomous Boredom Live Toggle
  if (server.hasArg("boredom")) {
    boredomEnabled = parsePortalBool(server.arg("boredom"));
    if (boredomEnabled) {
      resetBoredomInterval();
    }
    saveConfig();
    Serial.printf("[PORTAL] Boredom toggle live set to: %d (interval=%d min)\n",
                  boredomEnabled, boredomMinutes);
    server.send(200, "application/json",
                boredomEnabled ? "{\"ok\":true,\"boredom\":true}"
                               : "{\"ok\":true,\"boredom\":false}");
    return true;
  }

  // Autonomous Boredom Interval Live Action
  if (server.hasArg("boredom_mins")) {
    int m = 0;
    if (!parseStrictInt(server.arg("boredom_mins"), m) || m < 1 || m > 60) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"boredom_mins must be 1..60\"}");
      return true;
    }
    boredomMinutes = m;
    saveConfig();
    resetBoredomInterval();
    Serial.printf("[PORTAL] Boredom interval live set to: %d minutes\n",
                  boredomMinutes);
    server.send(200, "application/json",
                "{\"ok\":true,\"boredom_mins\":" + String(boredomMinutes) +
                    "}");
    return true;
  }

  // Custom OLED Eye Skin Action
  if (server.hasArg("skin")) {
    String s = server.arg("skin");
    EyeSkin nextSkin = SKIN_KIWI;
    if (!tryParseEyeSkinArg(s, nextSkin)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Unknown eye skin\"}");
      return true;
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
    return true;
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
    return true;
  }

  // Live Snooze (temporary wake from scheduled sleep without disabling it)
  if (server.hasArg("snooze")) {
    int mins = 0;
    if (!parseStrictInt(server.arg("snooze"), mins) || mins < 1 || mins > 180) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Snooze must be 1..180 minutes\"}");
      return true;
    }
    wakeKiwiFromSleep(false, (uint32_t)mins * 60000UL, true);
    Serial.printf("[PORTAL] Snooze wake set for %d min\n", mins);
    server.send(200, "application/json",
                "{\"ok\":true,\"sleeping\":false,\"snoozeMin\":" +
                    String(mins) + ",\"tempWakeSec\":" +
                    String(mins * 60) + "}");
    return true;
  }

  // Live Eco Hardware Sleep Toggle (false = Desk Mode, true = Hardware Light/Deep Sleep)
  if (server.hasArg("eco_sleep")) {
    ecoSleepEnabled = parsePortalBool(server.arg("eco_sleep"));
    saveConfig();
    Serial.printf("[PORTAL] Eco Hardware Sleep set to: %d\n", ecoSleepEnabled);
    server.send(200, "application/json",
                "{\"ok\":true,\"eco_sleep\":" +
                    String(ecoSleepEnabled ? "true" : "false") + "}");
    return true;
  }

  // Live Timezone Offset (minutes from UTC, e.g. 330 for IST +5:30)
  if (server.hasArg("tz_min")) {
    int tz = 0;
    if (!parseStrictInt(server.arg("tz_min"), tz) || tz < -720 || tz > 840) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"tz_min must be between -720 and 840\"}");
      return true;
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
    return true;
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
      int sm = 0;
      if (parseStrictInt(server.arg("circ_smin"), sm) && sm >= 0 && sm <= 59) {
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
      int em = 0;
      if (parseStrictInt(server.arg("circ_emin"), em) && em >= 0 && em <= 59) {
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
    return true;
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
    return true;
  }

  // Live Master Festival Cameo Toggle (xmas_en kept as legacy alias)
  if (server.hasArg("fest_en") || server.hasArg("xmas_en")) {
    bool nextVal = server.hasArg("fest_en")
                       ? parsePortalBool(server.arg("fest_en"))
                       : parsePortalBool(server.arg("xmas_en"));
    festivalCameoEnabled = nextVal;
    if (!nextVal) {
      cancelIdleCameoIf(CAMEO_FESTIVAL);
      cancelIdleCameoIf(CAMEO_CHRISTMAS);
    }
    saveConfig();
    Serial.printf("[PORTAL] Festival cameo toggle live set to: %d\n",
                  (int)nextVal);
    String bStr = nextVal ? "true" : "false";
    server.send(200, "application/json",
                "{\"ok\":true,\"fest_en\":" + bStr + ",\"xmas_en\":" + bStr + "}");
    return true;
  }

  // Live Owner Birthday (MM-DD, or empty/"0" to clear)
  if (server.hasArg("bday")) {
    String raw = server.arg("bday");
    raw.trim();
    if (raw.length() == 0 || raw == "0") {
      birthdayMonth = 0;
      birthdayDay = 0;
      saveConfig();
      Serial.println("[PORTAL] Birthday cleared");
      server.send(200, "application/json", "{\"ok\":true,\"birthday\":null}");
      return true;
    }
    int dash = raw.indexOf('-');
    int bm = (dash > 0) ? raw.substring(0, dash).toInt() : 0;
    int bd = (dash > 0) ? raw.substring(dash + 1).toInt() : 0;
    if (!festivalIsValidMonthDay(bm, bd)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"invalid_birthday\"}");
      return true;
    }
    birthdayMonth = (uint8_t)bm;
    birthdayDay = (uint8_t)bd;
    saveConfig();
    char bbuf[8];
    snprintf(bbuf, sizeof(bbuf), "%02d-%02d", bm, bd);
    Serial.printf("[PORTAL] Birthday set to %s\n", bbuf);
    server.send(200, "application/json",
                String("{\"ok\":true,\"birthday\":\"") + bbuf + "\"}");
    return true;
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
    return true;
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
    return true;
  }

  if (server.hasArg("ww_cutoff")) {
    float c = 0.0f;
    if (!parseStrictFloat(server.arg("ww_cutoff"), c) || c < 0.10f || c > 0.99f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"ww_cutoff must be between 0.10 and 0.99\"}");
      return true;
    }
    wakeWordCutoff = c;
    wakeWordSetSensitivity(wakeWordCutoff);
    wakeWordPersistCutoff(wakeWordModel, wakeWordCutoff);
    saveConfig();
    invalidateStatusCache();
    Serial.printf("[PORTAL] Wake-word cutoff set to: %.2f\n", wakeWordCutoff);
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_cutoff\":" + String(wakeWordCutoff, 2) +
                    "}");
    return true;
  }

  // Live Wake-Word Model Switch (0=Alexa, 1=Hey Kiwi)
  if (server.hasArg("ww_model")) {
    uint8_t mIdx = WAKE_WORD_ALEXA;
    if (!wakeWordParseModelIndex(server.arg("ww_model"), mIdx)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid wake-word model\"}");
      return true;
    }
    bool ok = wakeWordSetModel(mIdx);
    if (!ok) {
      server.send(200, "application/json",
                  "{\"ok\":false,\"error\":\"Model switch failed\"}");
      return true;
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
    return true;
  }

  // Live Wake-Word Gain Tuning (0.5 to 20.0, default 8.0)
  if (server.hasArg("ww_gain")) {
    float g = 0.0f;
    if (!parseStrictFloat(server.arg("ww_gain"), g) || g < 0.5f || g > 20.0f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"ww_gain must be between 0.5 and 20.0\"}");
      return true;
    }
    wakeWordSetGain(g);
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"ww_gain\":" + String(wakeWordGain, 1) + "}");
    return true;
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
    return true;
  }

  // Live Smart Follow-Up ("Listen on ?") Toggle (default true)
  if (server.hasArg("fup_q")) {
    followUpOnQuestion = parsePortalBool(server.arg("fup_q"));
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"fup_q\":" +
                    String(followUpOnQuestion ? "true" : "false") + "}");
    return true;
  }

  // Live STT Adaptive Endpointer Parameters Tuning
  if (server.hasArg("stt_trail_ms") || server.hasArg("stt_noise_k") ||
      server.hasArg("stt_rel_k") || server.hasArg("stt_max_sil")) {
    if (server.hasArg("stt_trail_ms")) {
      int v = 0;
      if (!parseStrictInt(server.arg("stt_trail_ms"), v)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Invalid stt_trail_ms\"}");
        return true;
      }
      if (v >= 100 && v <= 3000)
        sttTrailingMs = v;
    }
    if (server.hasArg("stt_noise_k")) {
      float v = 0.0f;
      if (!parseStrictFloat(server.arg("stt_noise_k"), v)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Invalid stt_noise_k\"}");
        return true;
      }
      if (v >= 1.1f && v <= 10.0f)
        sttNoiseK = v;
    }
    if (server.hasArg("stt_rel_k")) {
      float v = 0.0f;
      if (!parseStrictFloat(server.arg("stt_rel_k"), v)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Invalid stt_rel_k\"}");
        return true;
      }
      if (v >= 0.0f && v <= 1.0f)
        sttRelK = v;
    }
    if (server.hasArg("stt_max_sil")) {
      int v = 0;
      if (!parseStrictInt(server.arg("stt_max_sil"), v)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Invalid stt_max_sil\"}");
        return true;
      }
      if (v >= 300 && v <= 5000)
        sttMaxSilenceMs = v;
    }
    saveConfig();
    server.send(200, "application/json", "{\"ok\":true}");
    return true;
  }

  // Live Microphone Slot Selection (0=Left, 1=Right, -1=Auto)
  if (server.hasArg("micslot")) {
    int s = -99;
    if (!parseStrictInt(server.arg("micslot"), s) || (s != -1 && s != 0 && s != 1)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid mic slot (expected -1, 0, or 1)\"}");
      return true;
    }
    if (s == -1) {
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
    return true;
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
    return true;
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
    return true;
  }

  // Live RGB LED (Pin 48) Brightness (0-100%)
  if (server.hasArg("rgb_bright")) {
    int bPct = 0;
    if (!parseStrictInt(server.arg("rgb_bright"), bPct)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid rgb_bright\"}");
      return true;
    }
    if (bPct < 0)
      bPct = 0;
    if (bPct > 100)
      bPct = 100;
    rgbLedBrightness = (uint8_t)((bPct * 255) / 100);
    rgbLedSetBrightness(rgbLedBrightness);
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    // W17: defer NVS dirty mark during slider drag; commit on release
    if (!isDrag) {
      saveConfig();
    }
    Serial.printf("[PORTAL] Pin 48 RGB LED brightness set to: %d%% (%d/255, %s)\n",
                  bPct, (int)rgbLedBrightness.load(),
                  isDrag ? "drag-debounced" : "saved");
    server.send(200, "application/json",
                "{\"ok\":true,\"rgb_bright\":" + String(bPct) + "}");
    return true;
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
      return true;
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
    return true;
  }

  // Live RGB LED (Pin 48) Clear Custom Override (Restore auto mood sync)
  if (server.hasArg("rgb_clear")) {
    rgbLedClearOverride();
    Serial.println(
        "[PORTAL] Pin 48 RGB LED override cleared (auto mood sync restored)");
    server.send(200, "application/json", "{\"ok\":true,\"rgb_clear\":true}");
    return true;
  }

  // Live Toggle Mouth & Lips
  if (server.hasArg("mouth")) {
    showMouth = parsePortalBool(server.arg("mouth"));
    saveConfig();
    invalidateStatusCache();
    server.send(
        200, "application/json",
        "{\"ok\":true,\"mouth\":" + String(showMouth ? "true" : "false") + "}");
    return true;
  }

  // Live Toggle Reduced Motion (calm idle: no sigh/yawn/head tilt, lower blink rate)
  if (server.hasArg("reduced_motion")) {
    reducedMotionEnabled = parsePortalBool(server.arg("reduced_motion"));
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"reducedMotion\":" +
                    String(reducedMotionEnabled ? "true" : "false") + "}");
    return true;
  }

  // Live Display Day Brightness Action
  if (server.hasArg("brightness")) {
    int b = 0;
    if (!parseStrictInt(server.arg("brightness"), b)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid brightness\"}");
      return true;
    }
    if (b < 0)
      b = 0;
    if (b > 100)
      b = 100;
    displayBrightness = b;
    lastUserInteractionAt = millis();
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    // W17: defer NVS dirty mark during slider drag; commit on release
    if (!isDrag) {
      saveConfig();
    }
    updateDisplayBrightnessMode();
    Serial.printf("[PORTAL] Day Brightness live set to: %d%% (%s)\n",
                  displayBrightness, isDrag ? "drag-debounced" : "saved");
    server.send(200, "application/json",
                "{\"ok\":true,\"brightness\":" + String(displayBrightness) +
                    "}");
    return true;
  }

  // Live Display Night Brightness Action
  if (server.hasArg("night_bright")) {
    int nb = 0;
    if (!parseStrictInt(server.arg("night_bright"), nb)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid night_bright\"}");
      return true;
    }
    if (nb < 0)
      nb = 0;
    if (nb > 100)
      nb = 100;
    nightBrightness = nb;
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    // W17: defer NVS dirty mark during slider drag; commit on release
    if (!isDrag) {
      saveConfig();
    }
    updateDisplayBrightnessMode();
    Serial.printf("[PORTAL] Night Brightness live set to: %d%% (%s)\n",
                  nightBrightness, isDrag ? "drag-debounced" : "saved");
    server.send(200, "application/json",
                "{\"ok\":true,\"night_bright\":" + String(nightBrightness) +
                    "}");
    return true;
  }

  // Live Night Mode Action (0: Same as day, 1: Dim, 2: Screen off)
  if (server.hasArg("night_mode")) {
    int nm = -1;
    if (!parseStrictInt(server.arg("night_mode"), nm) || nm < 0 || nm > 2) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid night_mode (expected 0, 1, or 2)\"}");
      return true;
    }
    nightMode = nm;
    saveConfig();
    updateDisplayBrightnessMode();
    Serial.printf("[PORTAL] Night Mode live set to: %d\n", nightMode);
    server.send(200, "application/json",
                "{\"ok\":true,\"night_mode\":" + String(nightMode) + "}");
    return true;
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
    return true;
  }

  // Live Speaker Volume Action
  if (server.hasArg("vol") || server.hasArg("volume")) {
    int v = 0;
    const String &volRaw =
        server.hasArg("vol") ? server.arg("vol") : server.arg("volume");
    if (!parseStrictInt(volRaw, v)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid volume\"}");
      return true;
    }
    if (v < 0)
      v = 0;
    if (v > 100)
      v = 100;
    speakerVolume = v;
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    // Skip NVS dirty flagging mid-drag; UI sends commit=1 on pointer release.
    if (!isDrag) {
      saveVolumeNvsOnly();
    }
    Serial.printf("[PORTAL] Speaker volume live set to: %d%% (%s)\n",
                  speakerVolume, isDrag ? "drag-debounced" : "saved");
    server.send(200, "application/json",
                "{\"ok\":true,\"volume\":" + String(speakerVolume) + "}");
    return true;
  }

  // Live Face Tween Duration (0 to 1000 ms)
  if (server.hasArg("face_tween")) {
    int rawFt = 0;
    if (!parseStrictInt(server.arg("face_tween"), rawFt)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid face_tween\"}");
      return true;
    }
    int ft = constrain(rawFt, 0, 1000);
    faceTweenMs = ft;
    bool isDrag = server.hasArg("drag") && server.arg("drag") == "1";
    // W17: defer NVS dirty mark during slider drag; commit on release
    if (!isDrag) {
      saveConfig();
    }
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"face_tween\":" + String(faceTweenMs.load()) + "}");
    return true;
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
    return true;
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
    return true;
  }

  // Live Sarvam TTS Speech Speed ("pace", 0.75 - 1.35)
  if (server.hasArg("tts_pace")) {
    float sp = 0.0f;
    if (!parseStrictFloat(server.arg("tts_pace"), sp)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid tts_pace\"}");
      return true;
    }
    if (sp < 0.75f)
      sp = 0.75f;
    if (sp > 1.35f)
      sp = 1.35f;
    ttsPace = sp;
    saveConfig();
    invalidateStatusCache();
    server.send(200, "application/json",
                "{\"ok\":true,\"tts_pace\":" + String(ttsPace, 2) + "}");
    return true;
  }

  // Memory & Diary Actions
  if (server.hasArg("clearmem")) {
    bool ok = clearAllMemory();
    invalidateStatusCache();
    if (ok) {
      server.send(200, "application/json", "{\"ok\":true,\"cleared\":true}");
    } else {
      server.send(500, "application/json",
                  "{\"ok\":false,\"cleared\":false,\"error\":\"Failed to clear memory in NVS\"}");
    }
    return true;
  }
  if (server.hasArg("delmem")) {
    int idx = -1;
    if (!parseStrictInt(server.arg("delmem"), idx) || idx < 0 ||
        idx >= kiwiMemory.memoryCount) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid memory index\"}");
      return true;
    }
    bool ok = removeMemoryFact(idx);
    invalidateStatusCache();
    if (!ok) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return true;
    }
    server.send(200, "application/json", "{\"ok\":true,\"deleted\":true}");
    return true;
  }
  if (server.hasArg("addmem")) {
    String fact = server.arg("addmem");
    fact.trim();
    if (!isValidSafeMemoryText(fact, 160, false)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Fact must be 1..160 printable ASCII characters without control tags\"}");
      return true;
    }
    if (!addMemoryFactNoSave(fact, true)) {
      if (kiwiMemory.memoryCount >= MAX_PERSISTENT_MEMORIES) {
        server.send(409, "application/json",
                    "{\"ok\":false,\"full\":true,\"error\":\"Memory is full (max 16 facts)\"}");
      } else {
        server.send(409, "application/json",
                    "{\"ok\":false,\"duplicate\":true,\"error\":\"Memory fact already exists\"}");
      }
      return true;
    }
    bool saved = saveMemory();
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return true;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return true;
  }
  if (server.hasArg("setname")) {
    String nm = server.arg("setname");
    nm.trim();
    if (!isValidSafeMemoryText(nm, 40, true)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Owner name must be <=40 printable ASCII characters\"}");
      return true;
    }
    bool saved = setOwnerName(nm);
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return true;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return true;
  }
  if (server.hasArg("setfriends")) {
    String fr = server.arg("setfriends");
    fr.trim();
    if (!isValidSafeMemoryText(fr, 300, true)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Friends list must be <=300 printable ASCII characters\"}");
      return true;
    }
    bool saved = setFriendsFamily(fr);
    invalidateStatusCache();
    if (!saved) {
      server.send(507, "application/json",
                  "{\"ok\":false,\"error\":\"NVS write failed\"}");
      return true;
    }
    server.send(200, "application/json", "{\"ok\":true}");
    return true;
  }
  if (server.hasArg("clearfollowup")) {
    clearPendingFollowUp();
    invalidateStatusCache();
    server.send(200, "application/json", "{\"ok\":true,\"cleared\":true}");
    return true;
  }

  return false;
}
