#include "behavior/state/CircadianEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "behavior/state/HungerEngine.h"
#include "config/AppConfig.h"
#include "core/PsramUtils.h"
#include "face/FaceEngine.h"
#include "face/emotions/MoodState.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "memory/MemoryService.h"
#include "integrations/MusicStreamService.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include "behavior/state/FestivalCalendar.h"
#include "web/server/WebPortalApiInternal.h"
#include <WebServer.h>
#include <WiFi.h>
#include <algorithm>
#include <errno.h>
#include <limits.h>
#include <esp_ota_ops.h>
#include <time.h>
#include <vector>

static String buildCircadianJson(bool includeRuntime) {
  char startStr[8], endStr[8];
  snprintf(startStr, sizeof(startStr), "%02d:%02d", circadianSleepStart,
           circadianSleepStartMin);
  snprintf(endStr, sizeof(endStr), "%02d:%02d", circadianSleepEnd,
           circadianSleepEndMin);
  String c = "{\"enabled\":" +
             String(circadianSleepEnabled ? "true" : "false") +
             ",\"start\":" + String(circadianSleepStart) +
             ",\"startMin\":" + String(circadianSleepStartMin) +
             ",\"end\":" + String(circadianSleepEnd) +
             ",\"endMin\":" + String(circadianSleepEndMin) +
             ",\"startStr\":\"" + String(startStr) + "\"" +
             ",\"endStr\":\"" + String(endStr) + "\"" +
             ",\"ecoSleep\":" + String(ecoSleepEnabled ? "true" : "false");
  if (includeRuntime) {
    int tempSec = 0;
    if (isCircadianTempWakeActive()) {
      int32_t rem = (int32_t)(circadianTempWakeUntil - millis());
      tempSec = (rem > 0) ? (rem + 999) / 1000 : 0;
    }
    c += ",\"active\":" + String(inCircadianSleep ? "true" : "false") +
         ",\"manual\":" + String(manualSleep ? "true" : "false") +
         ",\"skipTonight\":" +
         String(circadianSkipTonight ? "true" : "false") +
         ",\"tempWakeSec\":" + String(tempSec);
  }
  c += "}";
  return c;
}

String escJson(const String &s) {
  return jsonEscape(s);
}

static uint32_t lastStatusGen = 0;
static PsramString cachedStatusJson;
static uint32_t lastConfigGen = 0;
static PsramString cachedConfigJson;
static uint32_t lastScanAt = 0;
static String cachedScanJson = "[]";
static bool scanRequested = false;

void invalidateStatusCache() {
  cachedStatusJson.clear();
  lastStatusGen = 0;
  cachedConfigJson.clear();
  lastConfigGen = 0;
}

bool parseStrictInt(const String &raw, int &outVal) {
  String s = raw;
  s.trim();
  if (s.length() == 0)
    return false;
  errno = 0;
  char *endPtr = nullptr;
  long long v = strtoll(s.c_str(), &endPtr, 10);
  if (errno == ERANGE || endPtr == s.c_str() || *endPtr != '\0' ||
      v < (long long)INT_MIN || v > (long long)INT_MAX) {
    return false;
  }
  outVal = (int)v;
  return true;
}

bool parseStrictFloat(const String &raw, float &outVal) {
  String s = raw;
  s.trim();
  if (s.length() == 0)
    return false;
  char *endPtr = nullptr;
  float v = strtof(s.c_str(), &endPtr);
  if (endPtr == s.c_str() || *endPtr != '\0' || !isfinite(v))
    return false;
  outVal = v;
  return true;
}

bool tryParseEyeSkinArg(const String &raw, EyeSkin &outSkin) {
  String s = raw;
  s.trim();
  s.toLowerCase();
  if (s == "kiwi" || s == "deskbuddy" || s == "buddy" || s == "cute" ||
      s == "relaxed" || s == "bored" || s == "vector" || s == "anki" ||
      s == "squircle_solid" || s == "squircle_bold" || s == "squircle" ||
      s == "kiwi_round" || s == "kiwi-round" || s == "kiwi round" ||
      s == "kiwiround" || s == "round" || s == "2") {
    outSkin = SKIN_KIWI;
    return true;
  }
  if (s == "emo" || s == "emo_style" || s == "emo-style" || s == "emostyle") {
    outSkin = SKIN_EMO;
    return true;
  }
  return false;
}

EyeSkin parseEyeSkinArg(const String &raw) {
  EyeSkin sk = SKIN_KIWI;
  tryParseEyeSkinArg(raw, sk);
  return sk;
}

void handleStatus() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  if (checkPortalRateLimit(0, 250)) {
    return;
  }
  uint32_t now = millis();
  // Fast throttle cache: if multiple tabs/clients poll simultaneously,
  // return cached JSON immediately to eliminate redundant allocations.
  if (now - lastStatusGen < 350 && cachedStatusJson.length() > 0) {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    server.send(200, "application/json", cachedStatusJson.c_str());
    return;
  }

  static const char *names[] = {
      "idle",      "listening",  "thinking", "speaking", "happy",   "excited",
      "sad",       "confused",   "angry",    "sleeping", "error",   "surprised",
      "wink",      "smug",       "curious",  "bored",    "laughing","scared",
      "suspicious","proud",      "dizzy",    "evil",     "crying",  "hearts",
      "dead",      "cool",       "singing",  "party",    "nervous", "cute",
      "whisper",   "calm",       "tired",    "shy",      "caring",  "shiver"};
  constexpr int kEmotionCount = (int)(sizeof(names) / sizeof(names[0]));
  int idx = startRecording ? (int)EMOTION_LISTENING : (int)currentEmotion;
  if (idx < 0 || idx >= kEmotionCount)
    idx = 0;
  const char *emotionName = names[idx];
  String j;
  j.reserve(5120);
  static uint32_t s_bootId = 0;
  if (s_bootId == 0) {
    s_bootId = esp_random();
    if (s_bootId == 0)
      s_bootId = 1;
  }
  j = "{\"host\":\"" + escJson(mdnsHostname + ".local") + "\",\"bootId\":\"" +
      String(s_bootId, HEX) + "\",\"uptimeMs\":" + String((unsigned long)millis()) +
      ",\"emotion\":\"" + String(emotionName) + "\",\"busy\":";
  j += (busyProcessing || startRecording) ? "true," : "false,";
  j += "\"sleeping\":";
  j += (inCircadianSleep || manualSleep) ? "true," : "false,";
  j += "\"history\":" + String(getConversationHistoryCount());
  j += ",\"boredom\":" + String(boredomEnabled ? "true" : "false");
  j += ",\"boredom_mins\":" + String(boredomMinutes);
  j += ",\"skin\":\"" + String(eyeSkinId(currentEyeSkin.load())) + "\"";
  j += ",\"mouth\":" + String(showMouth ? "true" : "false");
  j += ",\"reducedMotion\":" + String(reducedMotionEnabled ? "true" : "false");
  j += ",\"ser_logs\":" + String(serialLogsEnabled.load(std::memory_order_relaxed) ? "true" : "false");
  {
    Mood curM = moodGetCurrent();
    MoodBucket curB = moodGetBucket();
    char mReason[48] = {0};
    moodGetLastReason(mReason, sizeof(mReason));
    j += ",\"mood\":{\"valence\":" + String(curM.valence, 2) +
         ",\"arousal\":" + String(curM.arousal, 2) + ",\"bucket\":\"" +
         String(moodBucketName(curB)) + "\",\"reason\":\"" +
         escJson(String(mReason)) + "\",\"streak\":" +
         String(moodGetInteractionStreak()) + ",\"diary\":[";
    MoodDiarySample diary[24];
    size_t nDiary = moodGetDiary(diary, 24);
    for (size_t di = 0; di < nDiary; di++) {
      if (di > 0)
        j += ",";
      j += "{\"t\":" + String(diary[di].uptimeMs) +
           ",\"v\":" + String(diary[di].valence, 2) +
           ",\"a\":" + String(diary[di].arousal, 2) + "}";
    }
    j += "]}";
  }
  auto buildFestivalJson = []() -> String {
    bool en = festivalCameoEnabled.load();
    uint8_t bm = birthdayMonth.load();
    uint8_t bd = birthdayDay.load();
    String out = "{\"enabled\":";
    out += en ? "true" : "false";
    struct tm ti;
    if (timeSynced && getLocalTime(&ti, 5) && ti.tm_year > (2016 - 1900)) {
      int y = ti.tm_year + 1900;
      int m = ti.tm_mon + 1;
      int d = ti.tm_mday;
      FestivalId f1 = festivalOnDate(y, m, d, bm, bd);
      FestivalId f2 = festivalSecondOnDate(y, m, d, bm, bd);
      int nextDays = -1;
      FestivalId nf = festivalNextAfter(y, m, d, bm, bd, 45, &nextDays);
      out += ",\"today\":";
      out += (f1 != FEST_NONE) ? (String("\"") + festivalInfo(f1)->name + "\"") : "null";
      out += ",\"today_second\":";
      out += (f2 != FEST_NONE) ? (String("\"") + festivalInfo(f2)->name + "\"") : "null";
      out += ",\"tomorrow\":";
      out += (nf != FEST_NONE && nextDays == 1)
                 ? (String("\"") + festivalInfo(nf)->name + "\"")
                 : "null";
      out += ",\"next\":";
      out += (nf != FEST_NONE) ? (String("\"") + festivalInfo(nf)->name + "\"") : "null";
      out += ",\"next_in_days\":";
      out += (nf != FEST_NONE && nextDays > 0) ? String(nextDays) : "null";
    } else {
      out += ",\"today\":null,\"today_second\":null,\"tomorrow\":null,\"next\":null,\"next_in_days\":null";
    }
    out += ",\"birthday\":";
    if (festivalIsValidMonthDay((int)bm, (int)bd)) {
      char bbuf[8];
      snprintf(bbuf, sizeof(bbuf), "%02u-%02u", (unsigned)bm, (unsigned)bd);
      out += String("\"") + bbuf + "\"";
    } else {
      out += "null";
    }
    out += "}";
    return out;
  };
  j += ",\"greetings\":{\"enabled\":" +
       String(greetingsEnabled ? "true" : "false") + "}";
  j += ",\"christmas\":{\"enabled\":" +
       String(festivalCameoEnabled.load() ? "true" : "false") + "}";
  j += ",\"festival\":" + buildFestivalJson();
  // Contract: wakeWord.cutoff is the active model's mirror;
  // wakeWord.cutoffs[0..4] holds per-model cutoffs [Alexa, Hey Kiwi, Kiwi, Hey Kiwi 4.0, Hey Kiwi 6.0].
  auto buildWakeWordCutoffsJson = []() -> String {
    uint8_t activeModel = wakeWordGetModel();
    String arr = "[";
    for (uint8_t i = 0; i <= WAKE_WORD_HEY_KIWI_V6; i++) {
      if (i > 0)
        arr += ",";
      float c = (i == activeModel) ? wakeWordCutoff
                                   : wakeWordGetCachedCutoffForModel(i);
      char cBuf[16];
      snprintf(cBuf, sizeof(cBuf), "%.2f", c);
      arr += cBuf;
    }
    arr += "]";
    return arr;
  };
  j += ",\"wakeWord\":{\"enabled\":" +
       String(wakeWordEnabled ? "true" : "false") +
       ",\"model\":" + String(wakeWordGetModel()) + ",\"name\":\"" +
       String(wakeWordGetModelName()) + "\"" +
       ",\"cutoff\":" + String(wakeWordCutoff, 2) +
       ",\"cutoffs\":" + buildWakeWordCutoffsJson() +
       ",\"gain\":" + String(wakeWordGain, 1) +
       ",\"spike\":" + String(wakeWordSpikeTrigger ? "true" : "false") +
       ",\"listening\":" + String(wakeWordIsListening() ? "true" : "false") +
       "}";
  j += ",\"mic\":{\"slot\":" + String(getMicSlot()) +
       ",\"locked\":" + String(isMicSlotLocked() ? "true" : "false") + "}";
  j += ",\"faceTweenMs\":" + String(faceTweenMs.load()) +
       ",\"replyLang\":\"" + escJson(replyLang) + "\"" +
       ",\"personality\":\"" + escJson(personalityMode) + "\"";
  bool rgbOvr = rgbLedGetOverride();
  uint8_t ovrR = 0, ovrG = 0, ovrB = 0;
  rgbLedGetOverrideColor(ovrR, ovrG, ovrB);
  char rgbHex[8];
  snprintf(rgbHex, sizeof(rgbHex), "#%02X%02X%02X", ovrR, ovrG, ovrB);
  j += ",\"rgbLed\":{\"enabled\":" + String(rgbLedEnabled ? "true" : "false") +
       ",\"brightness\":" + String((int)((rgbLedBrightness * 100 + 127) / 255)) +
       ",\"override\":" + String(rgbOvr ? "true" : "false") +
       ",\"color\":\"" + String(rgbHex) + "\"}";
  j += ",\"volume\":" + String(speakerVolume);
  j += ",\"ttsPace\":" + String(ttsPace, 2);
  j += ",\"brightness\":" + String(displayBrightness);
  j += ",\"idleDim\":" + String(idleDimEnabled ? "true" : "false");
  j += ",\"nightMode\":" + String(nightMode);
  j += ",\"nightBrightness\":" + String(nightBrightness);
  j += ",\"circadian\":" + buildCircadianJson(true);
  char localTimeStr[8] = "";
  if (timeSynced) {
    struct tm ti;
    if (getLocalTime(&ti, 5)) {
      snprintf(localTimeStr, sizeof(localTimeStr), "%02d:%02d", ti.tm_hour,
               ti.tm_min);
    }
  }
  j += ",\"time\":{\"synced\":" + String(timeSynced ? "true" : "false") +
       ",\"localTime\":\"" + String(localTimeStr) + "\"" +
       ",\"tzMin\":" + String(tzOffsetMin) + "}";
  j += ",\"power\":{\"cpuMhz\":" + String(powerGetCpuFreq()) +
       ",\"ecoSleep\":" + String(ecoSleepEnabled ? "true" : "false") + "}";
  j += ",\"timer_active\":" + String(isRobotTimerActive() ? "true" : "false");
  j += ",\"timer_ringing\":" + String(isRobotTimerRinging() ? "true" : "false");
  j += ",\"timer_remaining\":" + String(getRobotTimerRemainingSec());
  j += ",\"rem_ringing\":" + String(isReminderRinging() ? "true" : "false");
  j += ",\"rem_ring_label\":\"" + escJson(getRingingReminderLabel()) + "\"";
  j += ",\"reminders\":" + buildRemindersJson();
  j += ",\"hunger\":\"" +
       String(isKiwiAngry() ? "angry"
                            : (isKiwiHungry() ? "hungry" : "satisfied")) +
       "\"";
  j += ",\"hunger_en\":" + String(hungerEnabled ? "true" : "false");
  j += ",\"hunger_sec\":" + String(getHungerRemainingSec());
  j += ",\"meal\":\"" + String(getCurrentMealName()) + "\"";
  j += ",\"state\":\"" +
       escJson(startRecording ? String("Listening...") : robotStateDesc) + "\"";
  j += ",\"question\":\"" + escJson(lastTranscribedQuestion) + "\"";
  j += ",\"answer\":\"" + escJson(lastLlmAnswer) + "\"";
  bool latMeasured = (lastLatTotalMs > 0 || lastLatSttMs > 0 || lastLatLlmMs > 0 || lastLatTtsMs > 0);
  j += ",\"latency\":{\"rec\":" + String(lastLatRecMs) +
       ",\"stt\":" + String(lastLatSttMs) +
       ",\"llm\":" + String(lastLatLlmMs) +
       ",\"tts\":" + String(lastLatTtsMs) +
       ",\"total\":" + String(lastLatTotalMs) +
       ",\"measured\":" + String(latMeasured ? "true" : "false") + "}";
  j += ",\"version\":\"" + String(FIRMWARE_VER) + "\"";
  bool wifiUp = (WiFi.status() == WL_CONNECTED);
  if (wifiUp) {
    int wifiRssi = WiFi.RSSI();
    int wifiPctApprox = constrain(2 * (wifiRssi + 100), 0, 100);
    j += ",\"wifi\":{\"connected\":true,\"rssi\":" + String(wifiRssi) +
         ",\"pctApprox\":" + String(wifiPctApprox) + "}";
  } else {
    j += ",\"wifi\":{\"connected\":false}";
  }

  // Real-time hardware telemetry: real SRAM (366KB total), internal Heap, PSRAM, and chip temp
  // ESP32-S3 usable internal SRAM (memory.ld DRAM/IRAM pool verified from build map): 374,528 B (366 KB).
  static constexpr uint32_t kSramTotalBytes = 374528U;
  uint32_t heapTotal = heap_caps_get_total_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t heapFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t heapMaxBlock = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t heapMinFree = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t heapUsed = (heapTotal > heapFree) ? (heapTotal - heapFree) : 0;
  int heapPct = (heapTotal > 0) ? (int)(((uint64_t)heapUsed * 100ULL) / heapTotal) : 0;

  uint32_t sramTotal = (kSramTotalBytes > heapTotal) ? kSramTotalBytes : heapTotal;
  uint32_t sramStaticUsed = (sramTotal > heapTotal) ? (sramTotal - heapTotal) : 0;
  uint32_t sramUsed = sramStaticUsed + heapUsed;
  int sramPct = (sramTotal > 0) ? (int)(((uint64_t)sramUsed * 100ULL) / sramTotal) : 0;

  j += ",\"sram\":{\"total\":" + String(sramTotal) +
       ",\"staticUsed\":" + String(sramStaticUsed) +
       ",\"used\":" + String(sramUsed) +
       ",\"pct\":" + String(sramPct) + "}";
  j += ",\"heap\":{\"free\":" + String(heapFree) +
       ",\"total\":" + String(heapTotal) +
       ",\"used\":" + String(heapUsed) +
       ",\"pct\":" + String(heapPct) +
       ",\"maxBlock\":" + String(heapMaxBlock) +
       ",\"minFree\":" + String(heapMinFree) + "}";

  static uint32_t s_lastTempReadAt = 0;
  static float s_cachedCpuTemp = 0.0f;
  if (s_lastTempReadAt == 0 || (now - s_lastTempReadAt >= 2000UL)) {
    s_cachedCpuTemp = temperatureRead();
    s_lastTempReadAt = now;
  }
  if (isfinite(s_cachedCpuTemp) && s_cachedCpuTemp > -40.0f && s_cachedCpuTemp < 150.0f) {
    j += ",\"chipTempC\":" + String(s_cachedCpuTemp, 1);
  }
  uint32_t psramTotal = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
  if (psramTotal > 0) {
    uint32_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    uint32_t psramMaxBlock = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    uint32_t psramUsed = (psramTotal > psramFree) ? (psramTotal - psramFree) : 0;
    int psramPct = (int)(((uint64_t)psramUsed * 100ULL) / psramTotal);
    j += ",\"psram\":{\"free\":" + String(psramFree) +
         ",\"total\":" + String(psramTotal) +
         ",\"used\":" + String(psramUsed) +
         ",\"pct\":" + String(psramPct) +
         ",\"maxBlock\":" + String(psramMaxBlock) + "}";
  }
  // Real-time flash storage telemetry (active OTA app partition slot)
  static uint32_t s_cachedSketchSize = 0;
  if (s_cachedSketchSize == 0)
    s_cachedSketchSize = ESP.getSketchSize();
  uint32_t sketchSize = s_cachedSketchSize;
  const esp_partition_t *runningPart = esp_ota_get_running_partition();
  uint32_t totalSketch =
      runningPart ? runningPart->size : ESP.getFreeSketchSpace();
  if (totalSketch < sketchSize)
    totalSketch = sketchSize;
  uint32_t freeSketch = totalSketch - sketchSize;
  int flashPct =
      totalSketch > 0 ? (int)(((uint64_t)sketchSize * 100) / totalSketch) : 0;
  uint32_t flashChip = ESP.getFlashChipSize();
  const char *slotLabel = runningPart ? runningPart->label : "unknown";
  bool hasOtaSlot = (esp_ota_get_next_update_partition(nullptr) != nullptr);
  bool canRollback = esp_ota_check_rollback_is_possible();
  bool pendingVerify = false;
  esp_ota_img_states_t otaImgState = ESP_OTA_IMG_UNDEFINED;
  if (runningPart &&
      esp_ota_get_state_partition(runningPart, &otaImgState) == ESP_OK) {
    pendingVerify = (otaImgState == ESP_OTA_IMG_PENDING_VERIFY);
  }
  j += ",\"flash\":{\"partitionUsed\":" + String(sketchSize) +
       ",\"partitionTotal\":" + String(totalSketch) +
       ",\"chipTotal\":" + String(flashChip) +
       ",\"used\":" + String(sketchSize) +
       ",\"free\":" + String(freeSketch) +
       ",\"total\":" + String(totalSketch) +
       ",\"chip\":" + String(flashChip) +
       ",\"pct\":" + String(flashPct) +
       ",\"slot\":\"" + escJson(String(slotLabel)) +
       "\",\"hasOtaSlot\":" + String(hasOtaSlot ? "true" : "false") +
       ",\"canRollback\":" + String(canRollback ? "true" : "false") +
       ",\"pendingVerify\":" + String(pendingVerify ? "true" : "false") + "}";
  j += ",\"system\":{\"resetReason\":\"" + escJson(bootResetReason) + "\"}";
  String owner = getOwnerName();
  if (owner.length() > 0) {
    j += ",\"owner\":\"" + escJson(owner) + "\"";
  }
  j += ",\"csrfToken\":\"" + getPortalCsrfToken() + "\"";
  j += "}";

  cachedStatusJson.setStrict(j, "status_json");
  if (!cachedStatusJson.lastAssignOk()) {
    server.send(503, "application/json", "{\"error\":\"psram_alloc_failed\"}");
    return;
  }
  lastStatusGen = now;

  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
  server.send(200, "application/json", cachedStatusJson.c_str());
}

void handleFaceFrame() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  uint32_t clientGen = 0;
  if (server.hasArg("gen")) {
    clientGen = (uint32_t)strtoul(server.arg("gen").c_str(), nullptr, 10);
  }
  uint8_t frame[1024];
  uint32_t curGen = 0;
  bool unchanged = false;
  if (!copyOledMirrorFrame(frame, sizeof(frame), &curGen, clientGen,
                           &unchanged)) {
    server.send(503, "text/plain", "OLED offline");
    return;
  }
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("X-Display-On", displayPowerState.load() ? "1" : "0");
  server.sendHeader("X-Frame-Gen", String(curGen));
  if (unchanged) {
    server.send(204, "text/plain", "");
    return;
  }
  server.send_P(200, "application/octet-stream", (const char *)frame,
                sizeof(frame));
}

void handleConfigApi() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  uint32_t now = millis();
  if (now - lastConfigGen < 250 && cachedConfigJson.length() > 0) {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    server.sendHeader("Pragma", "no-cache");
    server.sendHeader("Expires", "0");
    server.send(200, "application/json", cachedConfigJson.c_str());
    return;
  }
  if (checkPortalRateLimit(1, 250)) {
    return;
  }
  String j;
  j.reserve(4096);
  j = "{";
  j += "\"wifi\":{\"ssid\":\"" + escJson(wifiSSID) + "\",\"password\":\"" +
       escJson(maskSecret(wifiPassword)) + "\",\"saved\":[";
  for (int i = 0; i < wifiSavedCount; i++) {
    if (i > 0) j += ",";
    j += "\"" + escJson(wifiSsidList[i]) + "\"";
  }
  j += "]},";
  j += "\"stt\":{\"provider\":\"" + escJson(sttProvider) + "\",\"lang\":\"" +
       escJson(sttLang) + "\",";
  j += "\"url\":\"" + escJson(sttEndpoint) + "\",\"key\":\"" +
       escJson(maskSecret(sttKey)) + "\",\"model\":\"" + escJson(sttModel) +
       "\",";
  j += "\"groqUrl\":\"" + escJson(groqSttEndpoint) + "\",\"groqKey\":\"" +
       escJson(maskSecret(groqSttKey)) + "\",\"groqModel\":\"" +
       escJson(groqSttModel) + "\"},";
  j += "\"llm\":{\"provider\":\"" + escJson(llmProvider) + "\",\"url\":\"" +
       escJson(llmEndpoint) + "\",\"key\":\"" + escJson(maskSecret(llmKey)) +
       "\",\"model\":\"" + escJson(llmModel) + "\",";
  j += "\"groqUrl\":\"" + escJson(groqEndpoint) + "\",\"groqKey\":\"" +
       escJson(maskSecret(groqKey)) + "\",\"groqModel\":\"" +
       escJson(groqModel) + "\",";
  j += "\"openrouterUrl\":\"" + escJson(openrouterEndpoint) +
       "\",\"openrouterKey\":\"" + escJson(maskSecret(openrouterKey)) +
       "\",\"openrouterModel\":\"" + escJson(openrouterModel) +
       "\",\"gnaniThinking\":" + (gnaniThinking ? "true" : "false") + "},";
  j += "\"tts\":{\"provider\":\"" + escJson(ttsProvider) + "\",\"url\":\"" +
       escJson(ttsEndpoint) + "\",\"key\":\"" + escJson(maskSecret(ttsKey)) +
       "\",\"model\":\"" + escJson(ttsModel) + "\",\"voice\":\"" +
       escJson(ttsVoice) + "\",\"pace\":" + String(ttsPace, 2) + ",";
  j += "\"fishUrl\":\"" + escJson(fishEndpoint) + "\",\"fishKey\":\"" +
       escJson(maskSecret(fishKey)) + "\",\"fishModel\":\"" +
       escJson(fishModel) + "\",\"fishVoice\":\"" + escJson(fishVoice) + "\",";
  j += "\"gnaniApiKey\":\"" + escJson(maskSecret(gnaniApiKey)) + "\",\"gnaniVoice\":\"" +
       escJson(gnaniVoice) + "\",";
  j += "\"azureApiKey\":\"" + escJson(maskSecret(azureApiKey)) + "\",\"azureRegion\":\"" +
       escJson(azureRegion) + "\",\"azureVoice\":\"" + escJson(azureVoice) + "\",";
  j += "\"geminiUrl\":\"" + escJson(geminiTtsEndpoint) + "\",\"geminiKey\":\"" +
       escJson(maskSecret(geminiTtsKey)) + "\",\"geminiModel\":\"" +
       escJson(geminiTtsModel) + "\",\"geminiVoice\":\"" +
       escJson(geminiTtsVoice) + "\",";
  j += "\"openrouterUrl\":\"" + escJson(openrouterTtsEndpoint) +
       "\",\"openrouterModel\":\"" + escJson(openrouterTtsModel) +
       "\",\"openrouterVoice\":\"" + escJson(openrouterTtsVoice) + "\"},";
  j += "\"volume\":" + String(speakerVolume) + ",\"replyLang\":\"" +
       escJson(replyLang) + "\",\"personality\":\"" +
       escJson(personalityMode) + "\",\"prompt\":\"" + escJson(systemPrompt) +
       "\",\"customPrompt\":\"" + escJson(systemPrompt) + "\",";
  j += "\"brightness\":" + String(displayBrightness) +
       ",\"idleDim\":" + String(idleDimEnabled ? "true" : "false") +
       ",\"reducedMotion\":" + String(reducedMotionEnabled ? "true" : "false") +
       ",\"ser_logs\":" + String(serialLogsEnabled.load(std::memory_order_relaxed) ? "true" : "false") +
       ",\"nightMode\":" + String(nightMode) +
       ",\"nightBrightness\":" + String(nightBrightness) + ",";
  j += "\"circadian\":" + buildCircadianJson(false) + ",";
  j += "\"tzMin\":" + String(tzOffsetMin) + ",";
  j += "\"greetings\":{\"enabled\":" +
       String(greetingsEnabled ? "true" : "false") + "},";
  j += "\"christmas\":{\"enabled\":" +
       String(festivalCameoEnabled.load() ? "true" : "false") + "},";
  {
    bool en = festivalCameoEnabled.load();
    uint8_t bm = birthdayMonth.load();
    uint8_t bd = birthdayDay.load();
    j += "\"festival\":{\"enabled\":";
    j += en ? "true" : "false";
    j += ",\"birthday\":";
    if (festivalIsValidMonthDay((int)bm, (int)bd)) {
      char bbuf[8];
      snprintf(bbuf, sizeof(bbuf), "%02u-%02u", (unsigned)bm, (unsigned)bd);
      j += String("\"") + bbuf + "\"";
    } else {
      j += "null";
    }
    j += "},";
  }
  j += "\"hunger\":{\"enabled\":" + String(hungerEnabled ? "true" : "false") +
       "},";
  // Contract: wakeWord.cutoff is the active model's mirror;
  // wakeWord.cutoffs[0..4] holds per-model cutoffs [Alexa, Hey Kiwi, Kiwi, Hey Kiwi 4.0, Hey Kiwi 6.0].
  uint8_t activeWwModel = wakeWordGetModel();
  String wwCutoffs = "[";
  for (uint8_t i = 0; i <= WAKE_WORD_HEY_KIWI_V6; i++) {
    if (i > 0)
      wwCutoffs += ",";
    float c = (i == activeWwModel) ? wakeWordCutoff
                                   : wakeWordGetCachedCutoffForModel(i);
    char cBuf[16];
    snprintf(cBuf, sizeof(cBuf), "%.2f", c);
    wwCutoffs += cBuf;
  }
  wwCutoffs += "]";
  j += "\"wakeWord\":{\"enabled\":" +
       String(wakeWordEnabled ? "true" : "false") +
       ",\"model\":" + String(activeWwModel) + ",\"name\":\"" +
       String(wakeWordGetModelName()) + "\"" +
       ",\"cutoff\":" + String(wakeWordCutoff, 2) +
       ",\"cutoffs\":" + wwCutoffs +
       ",\"gain\":" + String(wakeWordGain, 1) +
       ",\"spike\":" + String(wakeWordSpikeTrigger ? "true" : "false") +
       ",\"listenOnQ\":" + String(followUpOnQuestion ? "true" : "false") + "},";
  j += "\"mic\":{\"slot\":" + String(getMicSlot()) +
       ",\"locked\":" + String(isMicSlotLocked() ? "true" : "false") + "},";
  j += "\"rgbLed\":{\"enabled\":" + String(rgbLedEnabled ? "true" : "false") +
       ",\"brightness\":" + String((int)((rgbLedBrightness * 100 + 127) / 255)) +
       ",\"pin\":48},";
  j += "\"boredom\":{\"enabled\":" + String(boredomEnabled ? "true" : "false") +
       ",\"minutes\":" + String(boredomMinutes) + "},";
  j += "\"weather\":{\"city\":\"" + escJson(weatherCity) + "\",\"lat\":\"" +
       escJson(weatherLat) + "\",\"lon\":\"" + escJson(weatherLon) +
       "\",\"aqiEn\":" + String(aqiAlertsEnabled ? "true" : "false") + "},";
  j += "\"musicUrl\":\"" + escJson(musicBridgeUrl) + "\",";
  j += "\"hostname\":\"" + escJson(mdnsHostname) + "\",\"host\":\"" +
       escJson(mdnsHostname + ".local") +
       "\",\"faceTweenMs\":" + String(faceTweenMs.load()) +
       ",\"maxChatHistory\":" + String(maxChatHistory) + ",";
  j += "\"sttVad\":{\"trailingMs\":" + String(sttTrailingMs) +
       ",\"noiseK\":" + String(sttNoiseK, 2) +
       ",\"relK\":" + String(sttRelK, 2) +
       ",\"maxSilenceMs\":" + String(sttMaxSilenceMs) + "},";
  j += "\"apSSID\":\"" + escJson(apSSID) + "\",\"apPassword\":\"" +
       escJson(maskSecret(String(apPasswordBuf))) + "\",";
  j += "\"touch\":{\"topTap\":\"" + touchActionToString(touchActTopTap) +
       "\",\"topDbl\":\"" + touchActionToString(touchActTopDbl) +
       "\",\"topTpl\":\"" + touchActionToString(touchActTopTpl) +
       "\",\"topHld\":\"" + touchActionToString(touchActTopHold) +
       "\",\"leftTap\":\"" + touchActionToString(touchActLeftTap) +
       "\",\"leftDbl\":\"" + touchActionToString(touchActLeftDbl) +
       "\",\"leftTpl\":\"" + touchActionToString(touchActLeftTpl) +
       "\",\"leftHld\":\"" + touchActionToString(touchActLeftHold) +
       "\",\"rightTap\":\"" + touchActionToString(touchActRightTap) +
       "\",\"rightDbl\":\"" + touchActionToString(touchActRightDbl) +
       "\",\"rightTpl\":\"" + touchActionToString(touchActRightTpl) +
       "\",\"rightHld\":\"" + touchActionToString(touchActRightHold) +
       "\",\"sound\":" + String(touchFeedbackSound ? "true" : "false") +
       ",\"deb\":" + String(touchDebounceMs) +
       ",\"debL\":" + String(touchLeftDebounceMs) +
       ",\"debR\":" + String(touchRightDebounceMs) +
       ",\"enL\":" + String(touchLeftEnabled ? "true" : "false") +
       ",\"enC\":" + String(touchTopEnabled ? "true" : "false") +
       ",\"enR\":" + String(touchRightEnabled ? "true" : "false") +
       ",\"tapWin\":" + String(touchDoubleTapWindowMs) + "},";
  j += "\"skin\":\"" + String(eyeSkinId(currentEyeSkin.load())) +
       "\",\"showMouth\":" + String(showMouth ? "true" : "false") +
       ",\"memory\":{\"name\":\"" + escJson(getOwnerName()) +
       "\",\"friends\":\"" + escJson(getFriendsFamily()) + "\",\"facts\":[";
  for (int i = 0; i < kiwiMemory.memoryCount; i++) {
    if (i)
      j += ",";
    j += "\"" + escJson(kiwiMemory.memories[i]) + "\"";
  }
  j += "],\"followUp\":\"" + escJson(kiwiMemory.pendingFollowUp) +
       "\"},\"csrfToken\":\"" + getPortalCsrfToken() + "\"}";
  cachedConfigJson.setStrict(j, "config_json");
  if (!cachedConfigJson.lastAssignOk()) {
    server.send(503, "application/json", "{\"error\":\"psram_alloc_failed\"}");
    return;
  }
  lastConfigGen = now;
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
  server.send(200, "application/json", cachedConfigJson.c_str());
}

void handleScanNetworks() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  lastUserInteractionAt = millis();
  if (checkPortalRateLimit(2, 250)) {
    return;
  }
  uint32_t now = millis();

  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    server.send(202, "application/json", "{\"scanning\":true}");
    return;
  }

  if (n < 0) {
    // No completed scan ready: rate-limit new async scans to once per 3s
    if (!scanRequested && (now - lastScanAt >= 3000 || cachedScanJson == "[]")) {
      WiFi.scanDelete();
      int started = WiFi.scanNetworks(true, false);
      if (started == WIFI_SCAN_RUNNING) {
        scanRequested = true;
        server.sendHeader("Connection", "close");
        server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
        server.send(202, "application/json", "{\"scanning\":true}");
        return;
      }
      scanRequested = false;
      n = started;
    } else if (now - lastScanAt < 3000) {
      scanRequested = false;
      server.sendHeader("Connection", "close");
      server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
      server.send(200, "application/json", cachedScanJson);
      return;
    } else {
      scanRequested = false;
    }
  }

  scanRequested = false;
  if (n < 0)
    n = 0;
  String json = "[";
  if (n > 0) {
    struct ScannedNet {
      String ssid;
      int32_t rssi;
      bool secure;
    };
    std::vector<ScannedNet> nets;
    nets.reserve(n);

    for (int i = 0; i < n; ++i) {
      String s = WiFi.SSID(i);
      s.trim();
      if (s.length() == 0)
        continue;

      int32_t r = WiFi.RSSI(i);
      bool sec = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);

      bool found = false;
      for (size_t k = 0; k < nets.size(); ++k) {
        if (nets[k].ssid == s) {
          found = true;
          if (r > nets[k].rssi) {
            nets[k].rssi = r;
            nets[k].secure = sec;
          }
          break;
        }
      }
      if (!found) {
        nets.push_back({s, r, sec});
      }
    }

    std::sort(nets.begin(), nets.end(),
              [](const ScannedNet &a, const ScannedNet &b) {
                return a.rssi > b.rssi;
              });

    for (size_t i = 0; i < nets.size(); ++i) {
      if (i > 0)
        json += ",";
      json += "{\"ssid\":\"";
      json += escJson(nets[i].ssid);
      json += "\",\"rssi\":";
      char rssiBuf[16];
      snprintf(rssiBuf, sizeof(rssiBuf), "%d", nets[i].rssi);
      json += rssiBuf;
      json += ",\"secure\":";
      json += (nets[i].secure ? "true" : "false");
      json += "}";
    }
  }
  json += "]";
  WiFi.scanDelete();
  cachedScanJson = json;
  lastScanAt = now;
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(200, "application/json", json);
}

void handleMusicBridgePing() {
  notifyWebRequest();
  bool configured = isMusicBridgeConfigured();
  bool online = false;
  bool busy = (busyProcessing || isMusicStreaming());
  if (configured && !busy) {
    online = pingMusicBridge();
  } else if (configured && isMusicStreaming()) {
    online = true;
  }
  String json = "{\"ok\":true,\"configured\":" +
                String(configured ? "true" : "false") +
                ",\"online\":" + String(online ? "true" : "false") +
                ",\"busy\":" + String(busy ? "true" : "false") + "}";
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(200, "application/json", json);
}

void processPendingSound() {
  if (pendingSound < 0)
    return;
  if (!txHandle) {
    pendingSound = -1;
    return;
  }
  if (busyProcessing)
    return;
  int8_t s = pendingSound;
  pendingSound = -1;
  switch (s) {
  case 0:
    soundPetLove();
    break;
  case 1:
    soundPetGiggle();
    break;
  case 2:
    soundPetShy();
    break;
  case 3:
    soundPetSparkle();
    break;
  case 4:
    soundPetKiss();
    break;
  case 5:
    soundPetCuddle();
    break;
  case 6:
    soundPetPlayful();
    break;
  case 7:
    soundPetSleepy();
    break;
  case 8:
    soundPetProud();
    break;
  case 9:
    soundPetSurprised();
    break;
  case 10:
    executeShinchanDanceAction();
    break;
  }
}
