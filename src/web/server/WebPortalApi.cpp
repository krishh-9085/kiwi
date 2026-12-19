#include "behavior/state/CircadianEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "behavior/state/HungerEngine.h"
#include "config/AppConfig.h"
#include "face/FaceEngine.h"
#include "face/emotions/MoodState.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "integrations/EmailService.h"
#include "memory/MemoryService.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include "web/server/WebPortalApiInternal.h"
#include <WebServer.h>
#include <WiFi.h>
#include <algorithm>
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

String escJson(String s) {
  return jsonEscape(s);
}

static uint32_t lastStatusGen = 0;
static String cachedStatusJson = "";
static uint32_t lastConfigGen = 0;
static String cachedConfigJson = "";
static uint32_t lastScanAt = 0;
static String cachedScanJson = "[]";
static bool scanRequested = false;

void invalidateStatusCache() {
  cachedStatusJson = "";
  lastStatusGen = 0;
  cachedConfigJson = "";
  lastConfigGen = 0;
}

bool parseStrictInt(const String &raw, int &outVal) {
  String s = raw;
  s.trim();
  if (s.length() == 0)
    return false;
  char *endPtr = nullptr;
  long v = strtol(s.c_str(), &endPtr, 10);
  if (endPtr == s.c_str() || *endPtr != '\0')
    return false;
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

struct PortalRateSlot {
  uint32_t ip = 0;
  uint32_t lastAt = 0;
};

static bool checkPortalRateLimit(PortalRateSlot *slots, size_t count,
                                 uint32_t minGapMs) {
  uint32_t now = millis();
  uint32_t ip = (uint32_t)server.client().remoteIP();
  size_t oldestIdx = 0;
  uint32_t oldestAge = 0;
  for (size_t i = 0; i < count; i++) {
    if (slots[i].ip == ip && ip != 0) {
      if ((uint32_t)(now - slots[i].lastAt) < minGapMs) {
        server.sendHeader("Connection", "close");
        server.sendHeader("Retry-After", "1");
        server.send(429, "application/json",
                    "{\"ok\":false,\"error\":\"Rate limit exceeded\"}");
        return true;
      }
      slots[i].lastAt = now;
      return false;
    }
    uint32_t age = (uint32_t)(now - slots[i].lastAt);
    if (slots[i].ip == 0 || age >= oldestAge) {
      oldestIdx = i;
      oldestAge = age;
    }
  }
  slots[oldestIdx].ip = ip;
  slots[oldestIdx].lastAt = now;
  return false;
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
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  uint32_t now = millis();
  // Fast throttle cache: if multiple tabs/clients poll simultaneously,
  // return cached JSON immediately to eliminate redundant allocations.
  if (now - lastStatusGen < 350 && cachedStatusJson.length() > 0) {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    server.send(200, "application/json", cachedStatusJson);
    return;
  }

  static const char *names[] = {
      "idle",      "listening",  "thinking", "speaking", "happy",   "excited",
      "sad",       "confused",   "angry",    "sleeping", "error",   "petted",
      "surprised", "wink",       "smug",     "curious",  "bored",   "laughing",
      "scared",    "suspicious", "proud",    "dizzy",    "evil",    "crying",
      "hearts",    "dead",       "cool",     "singing",  "party",   "nervous",
      "cute",      "whisper",    "calm",     "tired",    "shy",     "caring"};
  constexpr int kEmotionCount = (int)(sizeof(names) / sizeof(names[0]));
  int idx = startRecording ? (int)EMOTION_LISTENING : (int)currentEmotion;
  if (idx < 0 || idx >= kEmotionCount)
    idx = 0;
  const char *emotionName = names[idx];
  if (idx == (int)EMOTION_PETTED) {
    static const char *const petNames[] = {
        "hearts", "laughing", "shy",    "excited", "kiss",
        "happy",  "wink",     "sleepy", "proud",   "surprised"};
    int pm = (int)petMood.load();
    if (pm >= 0 && pm < PET_MOOD_COUNT) {
      emotionName = petNames[pm];
    }
  }
  String j;
  j.reserve(3072);
  j = "{\"host\":\"" + escJson(mdnsHostname + ".local") + "\",\"emotion\":\"" +
      String(emotionName) + "\",\"busy\":";
  j += (busyProcessing || startRecording) ? "true," : "false,";
  j += "\"sleeping\":";
  j += (inCircadianSleep || manualSleep) ? "true," : "false,";
  j += "\"history\":" + String(getConversationHistoryCount());
  const char *skinNames[SKIN_COUNT] = {"kiwi", "emo"};
  int skIdx = (int)currentEyeSkin;
  if (skIdx < 0 || skIdx >= SKIN_COUNT)
    skIdx = 0;
  j += ",\"boredom\":" + String(boredomEnabled ? "true" : "false");
  j += ",\"boredom_mins\":" + String(boredomMinutes);
  j += ",\"skin\":\"" + String(skinNames[skIdx]) + "\"";
  j += ",\"mouth\":" + String(showMouth ? "true" : "false");
  j += ",\"reducedMotion\":" + String(reducedMotionEnabled ? "true" : "false");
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
  j += ",\"greetings\":{\"enabled\":" +
       String(greetingsEnabled ? "true" : "false") + "}";
  // Contract: wakeWord.cutoff is the active model's mirror;
  // wakeWord.cutoffs[0..3] holds per-model cutoffs [Alexa, Hey Kiwi, Kiwi, Hey Kiwi 2.0].
  auto buildWakeWordCutoffsJson = []() -> String {
    uint8_t activeModel = wakeWordGetModel();
    String arr = "[";
    for (uint8_t i = 0; i <= WAKE_WORD_HEY_KIWI_2; i++) {
      if (i > 0)
        arr += ",";
      float c = (i == activeModel) ? wakeWordCutoff
                                   : wakeWordGetCachedCutoffForModel(i);
      arr += String(c, 2);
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
  j += ",\"email\":{\"configured\":" +
       String(isEmailBridgeConfigured() ? "true" : "false") +
       ",\"alerts\":" + String(emailAlertsEnabled ? "true" : "false") +
       ",\"unread\":" + String(getLastEmailUnreadCount()) +
       ",\"latest\":\"" + escJson(getLastEmailSummaryText()) +
       "\",\"err\":\"" + escJson(getLastEmailError()) + "\"}";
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
  j += ",\"repeatReady\":" + String(hasLastTtsReplay() ? "true" : "false");
  j += ",\"latency\":{\"rec\":" + String(lastLatRecMs) +
       ",\"stt\":" + String(lastLatSttMs) +
       ",\"llm\":" + String(lastLatLlmMs) +
       ",\"tts\":" + String(lastLatTtsMs) +
       ",\"total\":" + String(lastLatTotalMs) + "}";
  j += ",\"version\":\"" + String(FIRMWARE_VER) + "\"";
  bool wifiUp = (WiFi.status() == WL_CONNECTED);
  int wifiRssi = wifiUp ? WiFi.RSSI() : -100;
  int wifiPct = wifiUp ? constrain(2 * (wifiRssi + 100), 0, 100) : 0;
  j += ",\"wifi\":{\"connected\":" + String(wifiUp ? "true" : "false") +
       ",\"rssi\":" + String(wifiRssi) + ",\"pct\":" + String(wifiPct) + "}";

  // Real-time hardware telemetry: Heap RAM & On-chip CPU Temperature
  uint32_t freeHeap = ESP.getFreeHeap();
  uint32_t totalHeap = ESP.getHeapSize();
  uint32_t usedHeap = totalHeap > freeHeap ? totalHeap - freeHeap : 0;
  int heapPct = totalHeap > 0 ? (int)((usedHeap * 100) / totalHeap) : 0;
  static uint32_t s_lastTempReadAt = 0;
  static float s_cachedCpuTemp = 0.0f;
  if (s_lastTempReadAt == 0 || (now - s_lastTempReadAt >= 2000UL)) {
    s_cachedCpuTemp = temperatureRead();
    s_lastTempReadAt = now;
  }
  float cpuTemp = s_cachedCpuTemp;
  j += ",\"heap\":{\"free\":" + String(freeHeap) +
       ",\"total\":" + String(totalHeap) + ",\"used\":" + String(usedHeap) +
       ",\"pct\":" + String(heapPct) + "}";
  j += ",\"temp\":" + String(cpuTemp, 1);
  if (ESP.getPsramSize() > 0) {
    uint32_t freePsram = ESP.getFreePsram();
    uint32_t totalPsram = ESP.getPsramSize();
    uint32_t usedPsram = totalPsram > freePsram ? totalPsram - freePsram : 0;
    int psramPct =
        totalPsram > 0 ? (int)(((uint64_t)usedPsram * 100) / totalPsram) : 0;
    j += ",\"psram\":{\"free\":" + String(freePsram) +
         ",\"total\":" + String(totalPsram) + ",\"used\":" + String(usedPsram) +
         ",\"pct\":" + String(psramPct) + "}";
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
  j += ",\"flash\":{\"used\":" + String(sketchSize) +
       ",\"free\":" + String(freeSketch) + ",\"total\":" + String(totalSketch) +
       ",\"chip\":" + String(flashChip) + ",\"pct\":" + String(flashPct) +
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

  cachedStatusJson = j;
  lastStatusGen = now;

  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
  server.send(200, "application/json", j);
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
    server.send(200, "application/json", cachedConfigJson);
    return;
  }
  static PortalRateSlot s_configRate[4];
  if (checkPortalRateLimit(s_configRate, 4, 250)) {
    return;
  }
  String j;
  j.reserve(3072);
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
       "\",\"openrouterModel\":\"" + escJson(openrouterModel) + "\"},";
  j += "\"tts\":{\"provider\":\"" + escJson(ttsProvider) + "\",\"url\":\"" +
       escJson(ttsEndpoint) + "\",\"key\":\"" + escJson(maskSecret(ttsKey)) +
       "\",\"model\":\"" + escJson(ttsModel) + "\",\"voice\":\"" +
       escJson(ttsVoice) + "\",\"pace\":" + String(ttsPace, 2) + ",";
  j += "\"fishUrl\":\"" + escJson(fishEndpoint) + "\",\"fishKey\":\"" +
       escJson(maskSecret(fishKey)) + "\",\"fishModel\":\"" +
       escJson(fishModel) + "\",\"fishVoice\":\"" + escJson(fishVoice) + "\",";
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
       ",\"nightMode\":" + String(nightMode) +
       ",\"nightBrightness\":" + String(nightBrightness) + ",";
  j += "\"circadian\":" + buildCircadianJson(false) + ",";
  j += "\"tzMin\":" + String(tzOffsetMin) + ",";
  j += "\"greetings\":{\"enabled\":" +
       String(greetingsEnabled ? "true" : "false") + "},";
  j += "\"hunger\":{\"enabled\":" + String(hungerEnabled ? "true" : "false") +
       "},";
  // Contract: wakeWord.cutoff is the active model's mirror;
  // wakeWord.cutoffs[0..3] holds per-model cutoffs [Alexa, Hey Kiwi, Kiwi, Hey Kiwi 2.0].
  uint8_t activeWwModel = wakeWordGetModel();
  String wwCutoffs = "[";
  for (uint8_t i = 0; i <= WAKE_WORD_HEY_KIWI_2; i++) {
    if (i > 0)
      wwCutoffs += ",";
    float c = (i == activeWwModel) ? wakeWordCutoff
                                   : wakeWordGetCachedCutoffForModel(i);
    wwCutoffs += String(c, 2);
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
       escJson(weatherLat) + "\",\"lon\":\"" + escJson(weatherLon) + "\"},";
  j += "\"email\":{\"url\":\"" + escJson(emailBridgeUrl) + "\",\"token\":\"" +
       escJson(maskSecret(emailBridgeToken)) + "\",\"alerts\":" +
       String(emailAlertsEnabled ? "true" : "false") + ",\"speak\":" +
       String(emailReadAloud ? "true" : "false") + ",\"mins\":" +
       String(emailPollMinutes) + ",\"unread\":" +
       String(getLastEmailUnreadCount()) + "},";
  j += "\"musicUrl\":\"" + escJson(musicBridgeUrl) + "\",";
  j += "\"hostname\":\"" + escJson(mdnsHostname) + "\",\"host\":\"" +
       escJson(mdnsHostname + ".local") +
       "\",\"faceTweenMs\":" + String(faceTweenMs.load()) +
       ",\"maxChatHistory\":" + String(maxChatHistory) + ",";
  j += "\"sttVad\":{\"trailingMs\":" + String(sttTrailingMs) +
       ",\"noiseK\":" + String(sttNoiseK, 2) +
       ",\"relK\":" + String(sttRelK, 2) +
       ",\"maxSilenceMs\":" + String(sttMaxSilenceMs) + "},";
  j += "\"apSSID\":\"" + escJson(apSSID) + "\",";
  j += "\"touch\":{\"topTap\":\"" + touchActionToString(touchActTopTap) +
       "\",\"topDbl\":\"" + touchActionToString(touchActTopDbl) +
       "\",\"topTpl\":\"" + touchActionToString(touchActTopTpl) +
       "\",\"topHld\":\"" + touchActionToString(touchActTopHold) +
       "\",\"sound\":" + String(touchFeedbackSound ? "true" : "false") +
       ",\"deb\":" + String(touchDebounceMs) +
       ",\"tapWin\":" + String(touchDoubleTapWindowMs) + "},";
  const char *skinNames[SKIN_COUNT] = {"kiwi", "emo"};
  int skinIndex = (int)currentEyeSkin;
  if (skinIndex < 0 || skinIndex >= SKIN_COUNT)
    skinIndex = 0;
  j += "\"skin\":\"" + String(skinNames[skinIndex]) +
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
  cachedConfigJson = j;
  lastConfigGen = now;
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");
  server.send(200, "application/json", j);
}

void handleScanNetworks() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  lastUserInteractionAt = millis();
  static PortalRateSlot s_scanRate[4];
  if (checkPortalRateLimit(s_scanRate, 4, 250)) {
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
      n = started;
    } else if (now - lastScanAt < 3000) {
      server.sendHeader("Connection", "close");
      server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
      server.send(200, "application/json", cachedScanJson);
      return;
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
      json += String(nets[i].rssi);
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
  case 11:
    playLastTtsReplay();
    break;
  }
}
