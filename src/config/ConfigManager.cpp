#include "config/ConfigManager.h"
#include "ai/llm/AiChatHistory.h"
#include "ai/tts/AiTtsService.h"
#include "behavior/state/FestivalCalendar.h"
#include "config/AppConfig.h"
#include "core/NvsHelpers.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/AqiService.h"
#include "integrations/WeatherService.h"
#include "web/server/WebPortal.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_rom_crc.h>
#include <esp_system.h>
#include <mbedtls/sha256.h>

static Preferences prefs;
static bool configDirty = false;
static uint32_t configDirtyAt = 0;
static const uint32_t CONFIG_DEBOUNCE_MS = 2500; // 2.5 seconds of idle debounce

static uint32_t calcConfigCrc() {
  uint32_t crc = 0;
  crc = crcFeedStr(crc, wifiSSID);
  crc = crcFeedStr(crc, wifiPassword);
  crc = crcFeedStr(crc, sttProvider);
  crc = crcFeedStr(crc, sttLang);
  crc = crcFeedStr(crc, sttEndpoint);
  crc = crcFeedStr(crc, sttKey);
  crc = crcFeedStr(crc, sttModel);
  crc = crcFeedStr(crc, groqSttEndpoint);
  crc = crcFeedStr(crc, groqSttKey);
  crc = crcFeedStr(crc, groqSttModel);
  crc = crcFeedStr(crc, systemPrompt);
  crc = crcFeedStr(crc, personalityMode);
  crc = crcFeedStr(crc, llmProvider);
  crc = crcFeedStr(crc, llmEndpoint);
  crc = crcFeedStr(crc, llmModel);
  crc = crcFeedStr(crc, llmKey);
  crc = crcFeedStr(crc, groqEndpoint);
  crc = crcFeedStr(crc, groqModel);
  crc = crcFeedStr(crc, groqKey);
  crc = crcFeedStr(crc, openrouterEndpoint);
  crc = crcFeedStr(crc, openrouterModel);
  crc = crcFeedStr(crc, openrouterKey);
  crc = crcFeedStr(crc, ttsProvider);
  crc = crcFeedStr(crc, ttsEndpoint);
  crc = crcFeedStr(crc, ttsModel);
  crc = crcFeedStr(crc, ttsVoice);
  crc = crcFeedStr(crc, ttsKey);
  crc = crcFeedStr(crc, fishEndpoint);
  crc = crcFeedStr(crc, fishModel);
  crc = crcFeedStr(crc, fishVoice);
  crc = crcFeedStr(crc, fishKey);
  crc = crcFeedStr(crc, gnaniApiKey);
  crc = crcFeedStr(crc, gnaniVoice);
  crc = crcFeedStr(crc, azureApiKey);
  crc = crcFeedStr(crc, azureRegion);
  crc = crcFeedStr(crc, azureVoice);
  crc = crcFeedStr(crc, geminiTtsEndpoint);
  crc = crcFeedStr(crc, geminiTtsModel);
  crc = crcFeedStr(crc, geminiTtsVoice);
  crc = crcFeedStr(crc, geminiTtsKey);
  crc = crcFeedStr(crc, openrouterTtsEndpoint);
  crc = crcFeedStr(crc, openrouterTtsModel);
  crc = crcFeedStr(crc, openrouterTtsVoice);
  crc = crcFeedStr(crc, replyLang);
  crc = crcFeedStr(crc, weatherCity);
  crc = crcFeedStr(crc, weatherLat);
  crc = crcFeedStr(crc, weatherLon);
  crc = crcFeedStr(crc, mdnsHostname);
  crc = crcFeedStr(crc, String(apPasswordBuf));
  crc = crcFeedStr(crc, musicBridgeUrl);
  for (int i = 1; i < MAX_SAVED_WIFIS; i++) {
    crc = crcFeedStr(crc, wifiSsidList[i]);
    crc = crcFeedStr(crc, wifiPassList[i]);
  }
  int32_t ints[] = {
      speakerVolume,
      displayBrightness,
      nightMode,
      nightBrightness,
      tzOffsetMin,
      circadianSleepStart,
      circadianSleepStartMin,
      circadianSleepEnd,
      circadianSleepEndMin,
      boredomMinutes,
      micSlot,
      (int32_t)currentEyeSkin.load(),
      touchDebounceMs,
      touchLeftDebounceMs,
      touchRightDebounceMs,
      touchDoubleTapWindowMs,
      (int32_t)touchActTopTap,
      (int32_t)touchActTopDbl,
      (int32_t)touchActTopTpl,
      (int32_t)touchActTopHold,
      (int32_t)touchActLeftTap,
      (int32_t)touchActLeftDbl,
      (int32_t)touchActLeftTpl,
      (int32_t)touchActLeftHold,
      (int32_t)touchActRightTap,
      (int32_t)touchActRightDbl,
      (int32_t)touchActRightTpl,
      (int32_t)touchActRightHold,
      faceTweenMs.load(),
      maxChatHistory,
      sttTrailingMs,
      sttMaxSilenceMs};
  crc = esp_rom_crc32_le(crc, (const uint8_t *)ints, sizeof(ints));
  uint8_t flags[] = {(uint8_t)circadianSleepEnabled,
                     (uint8_t)idleDimEnabled,
                     (uint8_t)ecoSleepEnabled,
                     (uint8_t)greetingsEnabled,
                     (uint8_t)aqiAlertsEnabled,
                     (uint8_t)hungerEnabled,
                     (uint8_t)wakeWordEnabled.load(),
                     (uint8_t)followUpOnQuestion,
                     wakeWordModel,
                     (uint8_t)wakeWordSpikeTrigger,
                     (uint8_t)rgbLedEnabled.load(),
                     rgbLedBrightness.load(),
                     (uint8_t)boredomEnabled,
                     (uint8_t)showMouth.load(),
                     (uint8_t)touchFeedbackSound,
                     (uint8_t)yawnSound,
                     (uint8_t)reducedMotionEnabled.load(),
                     (uint8_t)festivalCameoEnabled.load(),
                     birthdayMonth.load(),
                     birthdayDay.load(),
                     (uint8_t)micSlotLocked,
                     (uint8_t)gnaniThinking};
  crc = esp_rom_crc32_le(crc, flags, sizeof(flags));
  float flts[] = {ttsPace, wakeWordCutoff, wakeWordGain, sttNoiseK, sttRelK};
  crc = esp_rom_crc32_le(crc, (const uint8_t *)flts, sizeof(flts));
  return crc;
}

String sanitizeHostname(const String &raw) {
  String out = "";
  out.reserve(32);
  for (size_t i = 0; i < raw.length() && out.length() < 31; i++) {
    char c = raw[i];
    if (c >= 'A' && c <= 'Z')
      c = c + 32;
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
      out += c;
    }
  }
  while (out.startsWith("-"))
    out.remove(0, 1);
  while (out.endsWith("-"))
    out.remove(out.length() - 1);
  if (out.length() == 0)
    out = "kiwi";
  return out;
}

String normalizeSttLang(const String &v) {

  String s = v;

  s.trim();

  s.toLowerCase();

  if (s == "hi" || s == "en" || s == "auto")

    return s;

  if (s.startsWith("hi"))

    return "hi";

  if (s.startsWith("en"))

    return "en";

  return "auto";
}

String normalizeSttProvider(const String &v) {

  String s = v;

  s.trim();

  s.toLowerCase();

  if (s == "groq" || s == "sarvam" || s == "gnani")

    return s;

  return "sarvam";
}

String normalizeTtsProvider(const String &v) {

  String s = v;

  s.trim();

  s.toLowerCase();

  if (s == "sarvam" || s == "gnani" || s == "gnani_realtime" || s == "azure" ||
      s == "fish" || s == "fishaudio" || s == "gemini" || s == "google" ||
      s == "openrouter" || s == "or") {
    if (s == "fishaudio")
      return "fish";
    if (s == "google")
      return "gemini";
    if (s == "or")
      return "openrouter";
    return s;
  }

  return "gnani";
}

// Must match Gnani voices in react_ui/src/components/settings/providers.js
static const char *const kGnaniVoices[] = {
    "Anitasingh", "Arko",       "Avinash",    "Chetana",   "Devansh",
    "Harshad",    "Kalpana",    "Lakshmi",    "Lakshmidevi", "Mahendra",
    "Manjunath",  "Neelam",     "Nitin",      "Prakash",   "Priyasharm",
    "Rahulmehta", "Rajeev",     "Rajni",      "Rakesh",    "Rekha",
    "Riyaa",      "Santosh",    "Shivani",    "Shruthi",   "Shubham",
    "Sneha",      "Sohini",     "Sunaina",    "Swathi",    "Tarika",
    "Vasudha",    "Vikramdasu", "Vinod",      "Yashraj"};
static constexpr size_t kGnaniVoiceCount =
    sizeof(kGnaniVoices) / sizeof(kGnaniVoices[0]);

bool isValidGnaniVoice(const String &v) {
  for (size_t i = 0; i < kGnaniVoiceCount; i++) {
    if (v == kGnaniVoices[i])
      return true;
  }
  return false;
}

String normalizeLlmProvider(const String &v) {
  String s = v;
  s.trim();
  s.toLowerCase();
  if (s == "gemini" || s == "google")
    return "gemini";
  if (s == "openrouter" || s == "or")
    return "openrouter";
  if (s == "groq")
    return "groq";
  if (s == "gnani" || s == "evon")
    return "gnani";
  return "gemini";
}

static bool isPrivateOrLocalHost(const String &hostLower) {
  if (hostLower == "localhost" || hostLower.endsWith(".local"))
    return true;
  int a = -1, b = -1, c = -1, d = -1;
  char extra = 0;
  if (sscanf(hostLower.c_str(), "%d.%d.%d.%d%c", &a, &b, &c, &d, &extra) == 4) {
    if (a < 0 || a > 255 || b < 0 || b > 255 || c < 0 || c > 255 || d < 0 ||
        d > 255) {
      return false;
    }
    if (a == 127)
      return true;
    if (a == 10)
      return true;
    if (a == 192 && b == 168)
      return true;
    if (a == 172 && b >= 16 && b <= 31)
      return true;
  }
  return false;
}

bool isValidEndpointUrl(const String &val, bool requireHttps,
                        bool allowLocalHttp) {
  String s = val;
  s.trim();
  if (s.length() < 10 || s.length() > 512)
    return false;
  if (s.startsWith("%"))
    return false;
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char ch = (unsigned char)s[i];
    if (ch <= 0x20 || ch >= 0x7F)
      return false;
  }
  String low = s;
  low.toLowerCase();
  size_t prefixLen = 0;
  bool isHttp = false;
  if (low.startsWith("https://")) {
    prefixLen = 8;
  } else if (low.startsWith("http://")) {
    if (requireHttps && !allowLocalHttp)
      return false;
    prefixLen = 7;
    isHttp = true;
  } else {
    return false;
  }

  size_t authEnd = s.length();
  for (size_t i = prefixLen; i < s.length(); i++) {
    char ch = s[i];
    if (ch == '/' || ch == '?' || ch == '#') {
      authEnd = i;
      break;
    }
  }
  if (authEnd <= prefixLen)
    return false;
  String authority = s.substring(prefixLen, authEnd);
  if (authority.indexOf('@') >= 0 || authority.indexOf('\\') >= 0 ||
      authority.indexOf(' ') >= 0) {
    return false;
  }
  String host = authority;
  if (host.startsWith("[")) {
    return false;
  }
  int colon = authority.indexOf(':');
  if (colon >= 0) {
    String portStr = authority.substring(colon + 1);
    if (portStr.length() == 0 || portStr.length() > 5)
      return false;
    for (size_t i = 0; i < portStr.length(); i++) {
      if (!isdigit((unsigned char)portStr[i]))
        return false;
    }
    long port = portStr.toInt();
    if (port < 1 || port > 65535)
      return false;
    host = authority.substring(0, colon);
  }
  host.toLowerCase();
  if (host.length() == 0 || host.endsWith("."))
    return false;
  if (isHttp && allowLocalHttp && !isPrivateOrLocalHost(host)) {
    return false;
  }
  return true;
}

String sanitizeUrl(const String &val, const char *defaultUrl,
                   bool requireHttps, bool allowLocalHttp,
                   const char *fieldName) {
  String s = val;
  s.trim();
  if (!isValidEndpointUrl(s, requireHttps, allowLocalHttp)) {
    if (s.length() > 0 && fieldName) {
      Serial.printf("[CONFIG] WARN: invalid URL for '%s' (len=%u); resetting to default\n",
                    fieldName, (unsigned)s.length());
    }
    return String(defaultUrl ? defaultUrl : "");
  }
  return s;
}

static bool isLegacyDefaultApPassword(const String &pw) {
  static const uint8_t kLegacyDefaultApPassHash[32] = {
      0x1c, 0x9f, 0x6c, 0xbc, 0x51, 0xd2, 0x33, 0x40,
      0x5f, 0x1c, 0x04, 0x49, 0x99, 0x85, 0x54, 0x61,
      0x0e, 0x71, 0xef, 0xa9, 0x64, 0x4b, 0x32, 0x64,
      0xf6, 0x15, 0x1e, 0xfd, 0xd3, 0x9d, 0xd5, 0x93};
  uint8_t digest[32];
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
  mbedtls_sha256_starts(&ctx, 0);
  mbedtls_sha256_update(&ctx, (const unsigned char *)pw.c_str(), pw.length());
  mbedtls_sha256_finish(&ctx, digest);
  mbedtls_sha256_free(&ctx);
  uint8_t diff = 0;
  for (size_t i = 0; i < 32; i++) {
    diff |= (uint8_t)(digest[i] ^ kLegacyDefaultApPassHash[i]);
  }
  return diff == 0;
}

static bool isValidApPassword(const String &pw) {
  if (pw.length() < 8 || pw.length() > 31)
    return false;
  for (size_t i = 0; i < pw.length(); i++) {
    unsigned char ch = (unsigned char)pw[i];
    if (ch < 0x20 || ch > 0x7E)
      return false;
  }
  return true;
}

static void generateRandomApPassword(char out[32], size_t len) {
  static const char kAlphabet[] = "0123456789";
  constexpr size_t kAlphaLen = sizeof(kAlphabet) - 1;
  if (len < 8)
    len = 8;
  if (len > 31)
    len = 31;
  for (size_t i = 0; i < len; i++) {
    out[i] = kAlphabet[esp_random() % kAlphaLen];
  }
  out[len] = '\0';
}

// Gemini model sanitizer � rejects clearly hallucinated/empty model names
// Accepts any model starting with "gemini-" or known aliases (learnlm, gemma,
// etc.)
static String sanitizeGeminiModel(const String &val, const char *defaultVal) {
  String s = val;
  s.trim();
  if (s.length() == 0)
    return String(defaultVal);
  // Migrate retired Gemini 2.5 models to current default (3.5-flash-lite)
  if (s.startsWith("gemini-2.5-") || s == "gemini-2.5-flash" ||
      s == "gemini-2.5-flash-lite") {
    Serial.printf("[GEMINI] migrated retired model %s -> %s\n", s.c_str(),
                  defaultVal);
    return String(defaultVal);
  }
  // Accept anything that starts with a known Gemini family prefix
  if (s.startsWith("gemini-") || s.startsWith("learnlm") ||
      s.startsWith("gemma")) {
    return s;
  }
  Serial.printf(
      "[CONFIG] Unrecognized Gemini model '%s', resetting to default '%s'\n",
      s.c_str(), defaultVal);
  return String(defaultVal);
}

String sanitizeField(const String &val, const char *defaultVal) {

  String s = val;

  s.trim();

  if (s.startsWith("%")) {

    return String(defaultVal);
  }

  return s;
}

static void persistMigratedNvsField(const char *key, const String &val) {
  prefs.end();
  prefs.begin("myrobot", false);
  prefs.putString(key, val);
  prefs.end();
  prefs.begin("myrobot", true);
}

static String sanitizeKeepSpaces(const String &val, const char *defaultVal = "") {
  if (val.startsWith("%")) {
    return String(defaultVal);
  }
  return val;
}

void loadConfig() {

  if (!prefs.begin("myrobot", true)) {
    Serial.println("[CONFIG] ERROR: failed to open NVS namespace 'myrobot'; using defaults");
    return;
  }

  wifiSSID = sanitizeKeepSpaces(prefs.getString("ssid", ""));

  wifiPassword = sanitizeKeepSpaces(prefs.getString("pass", ""));

  // Load up to MAX_SAVED_WIFIS (3) saved Wi-Fi networks for auto-switch
  wifiSavedCount = 0;
  for (int i = 0; i < MAX_SAVED_WIFIS; i++) {
    wifiSsidList[i] = "";
    wifiPassList[i] = "";
  }
  if (wifiSSID.length() > 0) {
    wifiSsidList[0] = wifiSSID;
    wifiPassList[0] = wifiPassword;
    wifiSavedCount = 1;
  }
  for (int slot = 1; slot < MAX_SAVED_WIFIS; slot++) {
    char kS[10], kP[10];
    snprintf(kS, sizeof(kS), "ssid_%d", slot);
    snprintf(kP, sizeof(kP), "pass_%d", slot);
    String s = sanitizeKeepSpaces(prefs.getString(kS, ""));
    String p = sanitizeKeepSpaces(prefs.getString(kP, ""));
    if (s.length() > 0) {
      bool dup = false;
      for (int j = 0; j < wifiSavedCount; j++) {
        if (wifiSsidList[j] == s) {
          dup = true;
          break;
        }
      }
      if (!dup && wifiSavedCount < MAX_SAVED_WIFIS) {
        wifiSsidList[wifiSavedCount] = s;
        wifiPassList[wifiSavedCount] = p;
        wifiSavedCount++;
      }
    }
  }

  sttProvider = normalizeSttProvider(
      sanitizeField(prefs.getString("sttprov", "sarvam"), "sarvam"));

  sttLang =
      normalizeSttLang(sanitizeField(prefs.getString("sttlang", "auto"), "auto"));

  sttEndpoint = sanitizeUrl(prefs.getString("stturl", DEFAULT_STT_URL),
                            DEFAULT_STT_URL, true, false, "stturl");

  sttKey = sanitizeField(prefs.getString("sttkey", ""));

  sttModel = sanitizeField(prefs.getString("sttmodel", DEFAULT_STT_MODEL),
                           DEFAULT_STT_MODEL);
  if (sttModel.length() == 0) {
    sttModel = DEFAULT_STT_MODEL;
  } else if (sttModel == "saaras:v3") {
    Serial.printf("[MODEL] migrated %s -> %s\n", sttModel.c_str(),
                  DEFAULT_STT_MODEL);
    sttModel = DEFAULT_STT_MODEL;
    persistMigratedNvsField("sttmodel", sttModel);
  }

  groqSttEndpoint = sanitizeUrl(
      prefs.getString("groqstturl", DEFAULT_GROQ_STT_URL), DEFAULT_GROQ_STT_URL,
      true, false, "groqstturl");

  groqSttKey = sanitizeField(prefs.getString("groqsttkey", ""));

  groqSttModel =
      sanitizeField(prefs.getString("groqsttmodel", DEFAULT_GROQ_STT_MODEL),
                    DEFAULT_GROQ_STT_MODEL);
  if (groqSttModel.length() == 0) {
    groqSttModel = DEFAULT_GROQ_STT_MODEL;
  } else if (groqSttModel == "distil-whisper-large-v3-en") {
    Serial.printf("[MODEL] migrated %s -> %s\n", groqSttModel.c_str(),
                  DEFAULT_GROQ_STT_MODEL);
    groqSttModel = DEFAULT_GROQ_STT_MODEL;
    persistMigratedNvsField("groqsttmodel", groqSttModel);
  }

  String legacyPrompt =
      sanitizeField(prefs.getString("prompt", DEFAULT_PROMPT), DEFAULT_PROMPT);
  if (prefs.isKey("custom_prompt")) {
    systemPrompt = sanitizeField(prefs.getString("custom_prompt", legacyPrompt),
                                 legacyPrompt.c_str());
  } else {
    systemPrompt = legacyPrompt;
  }
  // Upgrade old boilerplate friendly default to the restored original Custom prompt
  if (systemPrompt.length() == 0 ||
      systemPrompt.startsWith("You are Kiwi, a witty, caring boy desk buddy (he/him) with animated eyes.")) {
    systemPrompt = DEFAULT_PROMPT;
  }
  if (prefs.isKey("persona")) {
    personalityMode = normalizePersonalityMode(
        sanitizeField(prefs.getString("persona", "friendly"), "friendly"));
  } else {
    personalityMode = (systemPrompt != DEFAULT_PROMPT) ? "custom" : "friendly";
  }

  llmProvider = normalizeLlmProvider(
      sanitizeField(prefs.getString("llmprov", "gemini"), "gemini"));

  llmEndpoint = sanitizeUrl(prefs.getString("llmurl", DEFAULT_LLM_URL),
                            DEFAULT_LLM_URL, true, false, "llmurl");

  {
    String rawModel = prefs.getString("llmmodel", DEFAULT_LLM_MODEL);
    llmModel = sanitizeGeminiModel(rawModel, DEFAULT_LLM_MODEL);
    // If the saved model was invalid, rewrite NVS so the bad value is gone
    if (llmModel != rawModel && rawModel.length() > 0) {
      persistMigratedNvsField("llmmodel", llmModel);
      if (llmEndpoint.indexOf(rawModel) >= 0) {
        llmEndpoint.replace(rawModel, llmModel);
        persistMigratedNvsField("llmurl", llmEndpoint);
      }
    }
  }

  // Auto-sync standard Google Gemini endpoint with the loaded llmModel
  if (llmEndpoint.indexOf("generativelanguage.googleapis.com") >= 0) {
    String expectedEp =
        "https://generativelanguage.googleapis.com/v1beta/models/" + llmModel +
        ":generateContent";
    if (llmEndpoint != expectedEp) {
      llmEndpoint = expectedEp;
    }
  }

  llmKey = sanitizeField(prefs.getString("llmkey", ""));

  groqEndpoint = sanitizeUrl(prefs.getString("groqurl", DEFAULT_GROQ_URL),
                             DEFAULT_GROQ_URL, true, false, "groqurl");

  groqModel = sanitizeField(prefs.getString("groqmodel", DEFAULT_GROQ_MODEL),
                            DEFAULT_GROQ_MODEL);

  if (groqModel.length() == 0) {

    groqModel = DEFAULT_GROQ_MODEL;
  }

  groqKey = sanitizeField(prefs.getString("groqkey", ""));

  openrouterEndpoint =
      sanitizeUrl(prefs.getString("orurl", DEFAULT_OPENROUTER_URL),
                  DEFAULT_OPENROUTER_URL, true, false, "orurl");
  openrouterModel =
      sanitizeField(prefs.getString("ormodel", DEFAULT_OPENROUTER_MODEL),
                    DEFAULT_OPENROUTER_MODEL);
  if (openrouterModel.length() == 0) {
    openrouterModel = DEFAULT_OPENROUTER_MODEL;
  } else if (openrouterModel == "meta/muse-ember-1.1:free") {
    Serial.printf("[MODEL] migrated %s -> %s\n", openrouterModel.c_str(),
                  DEFAULT_OPENROUTER_MODEL);
    openrouterModel = DEFAULT_OPENROUTER_MODEL;
    persistMigratedNvsField("ormodel", openrouterModel);
  }
  openrouterKey = sanitizeField(prefs.getString("orkey", ""));

  ttsProvider = normalizeTtsProvider(
      sanitizeField(prefs.getString("ttsprov", "gnani"), "gnani"));

  ttsEndpoint = sanitizeUrl(prefs.getString("ttsurl", DEFAULT_TTS_URL),
                            DEFAULT_TTS_URL, true, false, "ttsurl");

  ttsModel = sanitizeField(prefs.getString("ttsmodel", DEFAULT_TTS_MODEL),
                           DEFAULT_TTS_MODEL);
  if (ttsModel.length() == 0) {
    ttsModel = DEFAULT_TTS_MODEL;
  }

  ttsVoice = sanitizeField(prefs.getString("ttsvoice", DEFAULT_TTS_VOICE),
                           DEFAULT_TTS_VOICE);
  if (ttsModel == "bulbul:v4-flash" && ttsVoice.indexOf('_') < 0) {
    Serial.printf("[MODEL] migrated %s voice %s -> shubh_enhi_ads\n",
                  ttsModel.c_str(), ttsVoice.c_str());
    ttsVoice = "shubh_enhi_ads";
    persistMigratedNvsField("ttsvoice", ttsVoice);
  } else if (ttsModel == "bulbul:v3" && ttsVoice.indexOf('_') >= 0) {
    Serial.printf("[MODEL] migrated %s voice %s -> priya\n",
                  ttsModel.c_str(), ttsVoice.c_str());
    ttsVoice = "priya";
    persistMigratedNvsField("ttsvoice", ttsVoice);
  }

  {
    float rawPace = prefs.getFloat("tts_pace", 1.0f);
    ttsPace = isfinite(rawPace) ? constrain(rawPace, 0.75f, 1.35f) : 1.0f;
  }

  ttsKey = sanitizeField(prefs.getString("ttskey", ""));

  fishEndpoint = sanitizeUrl(prefs.getString("fishurl", DEFAULT_FISH_TTS_URL),
                             DEFAULT_FISH_TTS_URL, true, false, "fishurl");

  fishModel =
      sanitizeField(prefs.getString("fishmodel", DEFAULT_FISH_TTS_MODEL),
                    DEFAULT_FISH_TTS_MODEL);
  if (fishModel.length() == 0) {
    fishModel = DEFAULT_FISH_TTS_MODEL;
  } else if (fishModel == "s2.1-pro-free" || fishModel == "s1" ||
      fishModel == "speech-1.5") {
    Serial.printf("[MODEL] migrated %s -> %s\n", fishModel.c_str(),
                  DEFAULT_FISH_TTS_MODEL);
    fishModel = DEFAULT_FISH_TTS_MODEL;
    persistMigratedNvsField("fishmodel", fishModel);
  }

  fishVoice = sanitizeField(prefs.getString("fishvoice", ""));

  fishKey = sanitizeField(prefs.getString("fishkey", fishKey));
  gnaniApiKey = sanitizeField(prefs.getString("gnanikey", gnaniApiKey));
  gnaniVoice = sanitizeField(prefs.getString("gnanivoice", "Shivani"));
  if (gnaniVoice.length() == 0 || !isValidGnaniVoice(gnaniVoice)) {
    gnaniVoice = "Shivani";
  }
  azureApiKey = sanitizeField(prefs.getString("azurekey", azureApiKey));
  azureRegion = sanitizeField(prefs.getString("azurereg", "centralindia"));
  azureRegion.trim();
  azureRegion.toLowerCase();
  if (azureRegion.length() == 0) {
    azureRegion = "centralindia";
  }
  azureVoice = sanitizeField(prefs.getString("azurevox", "hi-IN-SwaraNeural"));
  if (!azureIsValidVoice(azureVoice)) {
    azureVoice = "hi-IN-SwaraNeural";
  }

  geminiTtsEndpoint = sanitizeUrl(
      prefs.getString("gemttsurl", DEFAULT_GEMINI_TTS_URL),
      DEFAULT_GEMINI_TTS_URL, true, false, "gemttsurl");

  geminiTtsModel = sanitizeField(
      prefs.getString("gemttsmodel", DEFAULT_GEMINI_TTS_MODEL),
      DEFAULT_GEMINI_TTS_MODEL);

  geminiTtsVoice = sanitizeField(
      prefs.getString("gemttsvoice", DEFAULT_GEMINI_TTS_VOICE),
      DEFAULT_GEMINI_TTS_VOICE);

  geminiTtsKey = sanitizeField(prefs.getString("gemttskey", ""));

  openrouterTtsEndpoint = sanitizeUrl(
      prefs.getString("orttsurl", DEFAULT_OPENROUTER_TTS_URL),
      DEFAULT_OPENROUTER_TTS_URL, true, false, "orttsurl");
  openrouterTtsModel = sanitizeField(
      prefs.getString("orttsmod", DEFAULT_OPENROUTER_TTS_MODEL),
      DEFAULT_OPENROUTER_TTS_MODEL);
  if (openrouterTtsModel.length() == 0) {
    openrouterTtsModel = DEFAULT_OPENROUTER_TTS_MODEL;
  } else if (openrouterTtsModel == "fish-audio/s2.1-pro-free:free") {
    Serial.printf("[MODEL] migrated %s -> fish-audio/s3-pro:free\n",
                  openrouterTtsModel.c_str());
    openrouterTtsModel = "fish-audio/s3-pro:free";
    persistMigratedNvsField("orttsmod", openrouterTtsModel);
  }
  openrouterTtsVoice = sanitizeField(
      prefs.getString("orttsvox", DEFAULT_OPENROUTER_TTS_VOICE),
      DEFAULT_OPENROUTER_TTS_VOICE);
  if (openrouterTtsVoice.length() == 0) {
    openrouterTtsVoice = DEFAULT_OPENROUTER_TTS_VOICE;
  }

  if (geminiTtsEndpoint.indexOf("generativelanguage.googleapis.com") >= 0 &&
      geminiTtsModel.length() > 0) {
    geminiTtsEndpoint =
        "https://generativelanguage.googleapis.com/v1beta/models/" +
        geminiTtsModel + ":generateContent";
  }

  replyLang = sanitizeField(prefs.getString("replang", ""));

  speakerVolume = prefs.getInt("volume", 70);

  if (speakerVolume < 0)

    speakerVolume = 0;

  if (speakerVolume > 100)

    speakerVolume = 100;

  displayBrightness = prefs.getInt("disp_bright", 40);

  if (displayBrightness < 0)
    displayBrightness = 0;

  if (displayBrightness > 100)
    displayBrightness = 100;

  nightMode = prefs.getInt("night_mode", 1);

  if (nightMode < 0 || nightMode > 2)
    nightMode = 1;

  nightBrightness = prefs.getInt("night_bright", 10);

  if (nightBrightness < 0)
    nightBrightness = 0;

  if (nightBrightness > 100)
    nightBrightness = 100;

  idleDimEnabled = prefs.getBool("idle_dim", false);
  circadianSleepEnabled = prefs.getBool("circ_en", true);
  ecoSleepEnabled = prefs.getBool("eco_slp", false);
  tzOffsetMin = prefs.getInt("tz_min", 330);
  if (tzOffsetMin < -720 || tzOffsetMin > 840)
    tzOffsetMin = 330;
  greetingsEnabled = prefs.getBool("greet_en", false);
  aqiAlertsEnabled = prefs.getBool("aqi_en", true);
  hungerEnabled = prefs.getBool("hunger_en", true);
  reducedMotionEnabled = prefs.getBool("red_mot", false);
  // Migrate legacy xmas_en choice into master fest_en on first boot after update.
  festivalCameoEnabled = prefs.getBool("fest_en", prefs.getBool("xmas_en", true));
  uint8_t bm = prefs.getUChar("bday_m", 0);
  uint8_t bd = prefs.getUChar("bday_d", 0);
  if (!festivalIsValidMonthDay((int)bm, (int)bd)) {
    bm = 0;
    bd = 0;
  }
  birthdayMonth = bm;
  birthdayDay = bd;
  if (bm > 0 && bd > 0) {
    Serial.printf("[CONFIG] Birthday loaded %02u-%02u\n", (unsigned)bm, (unsigned)bd);
  } else {
    Serial.println("[CONFIG] Birthday not set");
  }
  wakeWordEnabled = prefs.getBool("ww_en", true);
  followUpOnQuestion = prefs.getBool("fup_q", true);
  gnaniThinking = prefs.getBool("gn_think", false);
  wakeWordModel = prefs.getUChar("ww_model", WAKE_WORD_KIWI);
  if (wakeWordModel > WAKE_WORD_HEY_KIWI_V6)
    wakeWordModel = WAKE_WORD_KIWI;

  wakeWordCutoff = prefs.getFloat("ww_cutoff", 0.86f);
  if (!isfinite(wakeWordCutoff) || wakeWordCutoff < 0.10f || wakeWordCutoff > 0.99f) {
    wakeWordCutoff = 0.86f;
  }
  if (!prefs.getBool("ww_kiwi_v9", false)) {
    // Only apply legacy Kiwi v9 tuning if user hasn't explicitly selected Alexa / Hey Kiwi
    if (wakeWordModel == WAKE_WORD_KIWI) {
      wakeWordCutoff = 0.86f;
    }
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putUChar("ww_model", wakeWordModel);
      prefs.putFloat("ww_cutoff", wakeWordCutoff);
      prefs.putBool("ww_kiwi_v8", true);
      prefs.putBool("ww_kiwi_v9", true);
      prefs.end();
    }
    prefs.begin("myrobot", true);
  }
  {
    const char *bootCutSource = "manifest-default";
    char cutKey[12];
    snprintf(cutKey, sizeof(cutKey), "ww_cut_%u", (unsigned)wakeWordModel);
    if (prefs.isKey(cutKey)) {
      float c = prefs.getFloat(cutKey, wakeWordCutoff);
      if (isfinite(c) && c >= 0.10f && c <= 0.99f) {
        wakeWordCutoff = c;
        bootCutSource = "per-model";
      } else {
        wakeWordCutoff = wakeWordGetDefaultCutoff(wakeWordModel);
      }
    } else if (prefs.isKey("ww_cutoff")) {
      bootCutSource = "legacy-seed";
      prefs.end();
      if (prefs.begin("myrobot", false)) {
        prefs.putFloat(cutKey, wakeWordCutoff);
        prefs.end();
      }
      prefs.begin("myrobot", true);
    } else {
      wakeWordCutoff = wakeWordGetDefaultCutoff(wakeWordModel);
    }

    if (!prefs.getBool("ww_cut_fix2", false)) {
      prefs.end();
      if (prefs.begin("myrobot", false)) {
        for (uint8_t idx = 0; idx <= WAKE_WORD_HEY_KIWI_V6; idx++) {
          char k[12];
          snprintf(k, sizeof(k), "ww_cut_%u", (unsigned)idx);
          float defC = wakeWordGetDefaultCutoff(idx);
          // Per-model repair target: Hey Kiwi (idx 1) repairs to user's 0.90;
          // Alexa (0), Kiwi (2), Hey Kiwi 4.0 (3), Hey Kiwi 6.0 (4) repair to manifest default.
          float repairTarget =
              (idx == WAKE_WORD_HEY_KIWI) ? 0.90f : defC;
          if (prefs.isKey(k)) {
            float v = prefs.getFloat(k, defC);
            if (fabsf(v - 0.55f) < 0.001f && fabsf(repairTarget - 0.55f) > 0.01f) {
              prefs.putFloat(k, repairTarget);
              Serial.printf(
                  "[WAKEWORD] Repaired poisoned cutoff ww_cut_%u: 0.55 -> %.2f\n",
                  (unsigned)idx, repairTarget);
              if (idx == wakeWordModel) {
                wakeWordCutoff = repairTarget;
                prefs.putFloat("ww_cutoff", repairTarget);
                bootCutSource = "repaired";
              }
            }
          }
        }
        if (fabsf(wakeWordCutoff - 0.55f) < 0.001f) {
          float defC = wakeWordGetDefaultCutoff(wakeWordModel);
          float repairTarget =
              (wakeWordModel == WAKE_WORD_HEY_KIWI) ? 0.90f : defC;
          wakeWordCutoff = repairTarget;
          prefs.putFloat("ww_cutoff", repairTarget);
          prefs.putFloat(cutKey, repairTarget);
          bootCutSource = "repaired";
          Serial.printf(
              "[WAKEWORD] Repaired poisoned active cutoff: 0.55 -> %.2f\n",
              repairTarget);
        }
        prefs.putBool("ww_cut_fix2", true);
        prefs.end();
      }
      prefs.begin("myrobot", true);
    }

    wakeWordSeedModelIndex(wakeWordModel);
    Serial.printf(
        "[WAKEWORD] Boot config: model=%u (%s), cutoff=%.2f (source=%s)\n",
        (unsigned)wakeWordModel, wakeWordGetModelNameFor(wakeWordModel),
        wakeWordCutoff, bootCutSource);
  }

  rgbLedEnabled = prefs.getBool("rgb_en", true);
  rgbLedBrightness = prefs.getUChar("rgb_bright", 160);
  rgbLedSetBrightness(rgbLedBrightness);

  wakeWordGain = prefs.getFloat("ww_gain", 8.0f);
  if (!isfinite(wakeWordGain) || wakeWordGain < 0.5f || wakeWordGain > 20.0f) {
    wakeWordGain = 8.0f;
  }
  wakeWordSpikeTrigger = prefs.getBool("ww_spike", false);

  circadianSleepStart = constrain(prefs.getInt("circ_start", 23), 0, 23);
  circadianSleepStartMin = constrain(prefs.getInt("circ_smin", 0), 0, 59);

  circadianSleepEnd = constrain(prefs.getInt("circ_end", 7), 0, 23);
  circadianSleepEndMin = constrain(prefs.getInt("circ_emin", 0), 0, 59);

  boredomEnabled = prefs.getBool("boredom", false);
  serialLogsEnabled.store(prefs.getBool("ser_logs", true),
                          std::memory_order_relaxed);

  boredomMinutes = prefs.getInt("boredom_mins", 2);

  if (boredomMinutes < 1)
    boredomMinutes = 1;

  if (boredomMinutes > 60)
    boredomMinutes = 60;

  int savedSkin = prefs.getInt("eyeskin", (int)SKIN_KIWI);
  if (savedSkin == 4) {
    Serial.println("[CONFIG] Migrated legacy eyeskin 4 -> SKIN_EMO (1)");
    savedSkin = (int)SKIN_EMO; // Migrate legacy SKIN_EMO index 4 -> 1
  } else if (savedSkin == 2) {
    Serial.println("[FACE] skin migrated round->kiwi");
    savedSkin = (int)SKIN_KIWI;
  } else if (savedSkin != (int)SKIN_KIWI && savedSkin != (int)SKIN_EMO) {
    Serial.printf("[CONFIG] Legacy/invalid eyeskin %d -> SKIN_KIWI (0)\n",
                  savedSkin);
    savedSkin = (int)SKIN_KIWI;
  }
  currentEyeSkin = (EyeSkin)savedSkin;

  showMouth = prefs.getBool("showmouth", true);

  weatherCity =
      sanitizeField(prefs.getString("wthr_city", "New Delhi"), "New Delhi");

  weatherLat = sanitizeField(prefs.getString("wthr_lat", "28.6139"), "28.6139");

  weatherLon = sanitizeField(prefs.getString("wthr_lon", "77.2090"), "77.2090");

  musicBridgeUrl =
      sanitizeUrl(prefs.getString("music_url", ""), "", true, true, "music_url");

  touchDebounceMs = prefs.getInt("tch_deb", (int)TOUCH_TOP_MIN_DEBOUNCE_MS);
  if (touchDebounceMs < (int)TOUCH_DEBOUNCE)
    touchDebounceMs = (int)TOUCH_DEBOUNCE;
  if (touchDebounceMs > (int)TOUCH_DEBOUNCE_MAX_MS)
    touchDebounceMs = (int)TOUCH_DEBOUNCE_MAX_MS;

  touchLeftDebounceMs =
      prefs.getInt("tch_deb_l", (int)TOUCH_LEFT_DEFAULT_DEBOUNCE_MS);
  if (touchLeftDebounceMs < (int)TOUCH_DEBOUNCE)
    touchLeftDebounceMs = (int)TOUCH_DEBOUNCE;
  if (touchLeftDebounceMs > (int)TOUCH_DEBOUNCE_MAX_MS)
    touchLeftDebounceMs = (int)TOUCH_DEBOUNCE_MAX_MS;

  touchRightDebounceMs =
      prefs.getInt("tch_deb_r", (int)TOUCH_RIGHT_DEFAULT_DEBOUNCE_MS);
  if (touchRightDebounceMs < (int)TOUCH_DEBOUNCE)
    touchRightDebounceMs = (int)TOUCH_DEBOUNCE;
  if (touchRightDebounceMs > (int)TOUCH_DEBOUNCE_MAX_MS)
    touchRightDebounceMs = (int)TOUCH_DEBOUNCE_MAX_MS;

  touchTopEnabled = true; // Safety: centre is always enabled for wake/power-off
  touchLeftEnabled = prefs.getBool("tch_en_l", true);
  touchRightEnabled = prefs.getBool("tch_en_r", true);

  touchDoubleTapWindowMs =
      prefs.getInt("tap_win", (int)DEFAULT_DOUBLE_TAP_WINDOW_MS);
  if (touchDoubleTapWindowMs < (int)TOUCH_DOUBLE_TAP_MIN_MS)
    touchDoubleTapWindowMs = (int)TOUCH_DOUBLE_TAP_MIN_MS;
  if (touchDoubleTapWindowMs > (int)TOUCH_DOUBLE_TAP_MAX_MS)
    touchDoubleTapWindowMs = (int)TOUCH_DOUBLE_TAP_MAX_MS;

  touchFeedbackSound = prefs.getBool("tch_snd", true);
  yawnSound = prefs.getBool("yawn_snd", true);

  touchActTopTap = (TouchAction)prefs.getInt("act_top_tap", (int)TOUCH_ACT_PET);
  if ((int)touchActTopTap < 0 || (int)touchActTopTap >= TOUCH_ACTION_COUNT) {
    touchActTopTap = TOUCH_ACT_PET;
  }
  touchActTopDbl =
      (TouchAction)prefs.getInt("act_top_dbl", (int)TOUCH_ACT_CLOCK);
  if ((int)touchActTopDbl < 0 || (int)touchActTopDbl >= TOUCH_ACTION_COUNT) {
    touchActTopDbl = TOUCH_ACT_CLOCK;
  }
  touchActTopTpl =
      (TouchAction)prefs.getInt("act_top_tpl", (int)TOUCH_ACT_CYCLE_SKIN);
  if ((int)touchActTopTpl < 0 || (int)touchActTopTpl >= TOUCH_ACTION_COUNT) {
    touchActTopTpl = TOUCH_ACT_CYCLE_SKIN;
  }
  touchActTopHold =
      (TouchAction)prefs.getInt("act_top_hld", (int)TOUCH_ACT_LISTEN);
  if ((int)touchActTopHold < 0 || (int)touchActTopHold >= TOUCH_ACTION_COUNT) {
    touchActTopHold = TOUCH_ACT_LISTEN;
  }
  touchActLeftTap =
      (TouchAction)prefs.getInt("act_left_tap", (int)TOUCH_ACT_VOL_DOWN);
  if ((int)touchActLeftTap < 0 || (int)touchActLeftTap >= TOUCH_ACTION_COUNT) {
    touchDebounceMs = (int)TOUCH_TOP_MIN_DEBOUNCE_MS;
  touchLeftDebounceMs = (int)TOUCH_LEFT_DEFAULT_DEBOUNCE_MS;
  touchRightDebounceMs = (int)TOUCH_RIGHT_DEFAULT_DEBOUNCE_MS;
  touchTopEnabled = true;
  touchLeftEnabled = true;
  touchRightEnabled = true;
  touchActLeftTap = TOUCH_ACT_VOL_DOWN;
  }
  touchActLeftDbl =
      (TouchAction)prefs.getInt("act_left_dbl", (int)TOUCH_ACT_NONE);
  if ((int)touchActLeftDbl < 0 || (int)touchActLeftDbl >= TOUCH_ACTION_COUNT) {
    touchActLeftDbl = TOUCH_ACT_NONE;
  }
  touchActLeftTpl =
      (TouchAction)prefs.getInt("act_left_tpl", (int)TOUCH_ACT_NONE);
  if ((int)touchActLeftTpl < 0 || (int)touchActLeftTpl >= TOUCH_ACTION_COUNT) {
    touchActLeftTpl = TOUCH_ACT_NONE;
  }
  touchActLeftHold =
      (TouchAction)prefs.getInt("act_left_hld", (int)TOUCH_ACT_VOL_DOWN);
  if ((int)touchActLeftHold < 0 || (int)touchActLeftHold >= TOUCH_ACTION_COUNT) {
    touchActLeftHold = TOUCH_ACT_VOL_DOWN;
  }
  touchActRightTap =
      (TouchAction)prefs.getInt("act_right_tap", (int)TOUCH_ACT_VOL_UP);
  if ((int)touchActRightTap < 0 || (int)touchActRightTap >= TOUCH_ACTION_COUNT) {
    touchActRightTap = TOUCH_ACT_VOL_UP;
  }
  touchActRightDbl =
      (TouchAction)prefs.getInt("act_right_dbl", (int)TOUCH_ACT_NONE);
  if ((int)touchActRightDbl < 0 || (int)touchActRightDbl >= TOUCH_ACTION_COUNT) {
    touchActRightDbl = TOUCH_ACT_NONE;
  }
  touchActRightTpl =
      (TouchAction)prefs.getInt("act_right_tpl", (int)TOUCH_ACT_NONE);
  if ((int)touchActRightTpl < 0 || (int)touchActRightTpl >= TOUCH_ACTION_COUNT) {
    touchActRightTpl = TOUCH_ACT_NONE;
  }
  touchActRightHold =
      (TouchAction)prefs.getInt("act_right_hld", (int)TOUCH_ACT_VOL_UP);
  if ((int)touchActRightHold < 0 || (int)touchActRightHold >= TOUCH_ACTION_COUNT) {
    touchActRightHold = TOUCH_ACT_VOL_UP;
  }

  int savedMic = prefs.getInt("micslot", -1);
  if (savedMic == 0 || savedMic == 1) {
    bool lockMic = prefs.isKey("micslot_lock")
                       ? prefs.getBool("micslot_lock", true)
                       : true;
    setMicSlot(savedMic, false, true);
    setMicSlotLocked(lockMic);
    Serial.printf("[MIC] Slot %d cached from NVS (%s)\n", micSlot,
                  lockMic ? "locked" : "unlocked");
  } else {
    setMicSlot(0, false, true);
    setMicSlotLocked(false);
  }

  // AP password: per-device random password when unset, invalid, >31 chars, or legacy default
  String savedApPass = prefs.getString("ap_pass", "");
  if (savedApPass.length() > 31) {
    Serial.printf("[AP] WARN: saved AP password length %u exceeds 31; regenerating\n",
                  (unsigned)savedApPass.length());
  }
  if (!isValidApPassword(savedApPass) || isLegacyDefaultApPassword(savedApPass)) {
    generateRandomApPassword(apPasswordBuf, 8);
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putString("ap_pass", apPasswordBuf);
      prefs.end();
    }
    prefs.begin("myrobot", true);
    Serial.println("[AP] AP password regenerated");
  } else {
    strncpy(apPasswordBuf, savedApPass.c_str(), sizeof(apPasswordBuf) - 1);
    apPasswordBuf[sizeof(apPasswordBuf) - 1] = 0;
    Serial.println("[AP] AP password loaded from NVS");
  }

  mdnsHostname = sanitizeHostname(prefs.getString("hostname", "kiwi"));
  int defaultHist = psramFound() ? 8 : 4;
  maxChatHistory = prefs.getInt("chat_hist", defaultHist);
  if (maxChatHistory < 1 || maxChatHistory > MAX_CHAT_HISTORY)
    maxChatHistory = defaultHist;

  faceTweenMs = prefs.getInt("face_tween", FACE_TWEEN_MS);
  if (faceTweenMs < 0 || faceTweenMs > 1000)
    faceTweenMs = FACE_TWEEN_MS;

  // STT Adaptive Endpointer Parameters (default 800ms; adaptive 800ms confident / 1200ms weak)
  sttTrailingMs = prefs.getInt("stt_trail_ms", 800);
  if (sttTrailingMs < 100 || sttTrailingMs > 4000)
    sttTrailingMs = 800;
  sttNoiseK = prefs.getFloat("stt_noise_k", 2.2f);
  if (!isfinite(sttNoiseK) || sttNoiseK < 1.1f || sttNoiseK > 10.0f)
    sttNoiseK = 2.2f;
  sttRelK = prefs.getFloat("stt_rel_k", 0.30f);
  if (!isfinite(sttRelK) || sttRelK < 0.0f || sttRelK > 1.0f)
    sttRelK = 0.30f;
  sttMaxSilenceMs = prefs.getInt("stt_max_sil", 1800);
  if (sttMaxSilenceMs < 300 || sttMaxSilenceMs > 6000)
    sttMaxSilenceMs = 1800;

  if (!prefs.getBool("stt_vad_v5", false)) {
    if (sttTrailingMs > 1200 || sttTrailingMs < 800) {
      Serial.printf("[CONFIG] Migrated legacy stt_trail_ms %d -> 800\n",
                    sttTrailingMs);
      sttTrailingMs = 800;
    }
    if (sttMaxSilenceMs < 2000)
      sttMaxSilenceMs = 2600;
    if (sttRelK <= 0.22f)
      sttRelK = 0.30f;
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putInt("stt_trail_ms", sttTrailingMs);
      prefs.putInt("stt_max_sil", sttMaxSilenceMs);
      prefs.putFloat("stt_rel_k", sttRelK);
      prefs.putBool("stt_vad_v2", true);
      prefs.putBool("stt_vad_v3", true);
      prefs.putBool("stt_vad_v4", true);
      prefs.putBool("stt_vad_v5", true);
      prefs.end();
    }
    prefs.begin("myrobot", true);
  }

  if (!prefs.getBool("stt_vad_v6", false)) {
    sttMaxSilenceMs = 1800;
    sttTrailingMs = 800;
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putInt("stt_max_sil", sttMaxSilenceMs);
      prefs.putInt("stt_trail_ms", sttTrailingMs);
      prefs.putBool("stt_vad_v6", true);
      prefs.end();
    }
    prefs.begin("myrobot", true);
  }

  // Schema-versioned one-time migration to Single-Sensor Hold-to-Listen layout
  int cfgVer = prefs.getInt("cfg_ver", prefs.getBool("top_hold_v2", false) ? 2 : 1);
  if (cfgVer < 2) {
    touchActTopTap = TOUCH_ACT_PET;
    touchActTopDbl = TOUCH_ACT_CLOCK;
    touchActTopTpl = TOUCH_ACT_CYCLE_SKIN;
    touchActTopHold = TOUCH_ACT_LISTEN;
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putInt("act_top_tap", (int)touchActTopTap);
      prefs.putInt("act_top_dbl", (int)touchActTopDbl);
      prefs.putInt("act_top_tpl", (int)touchActTopTpl);
      prefs.putInt("act_top_hld", (int)touchActTopHold);
      prefs.putInt("cfg_ver", 2);
      prefs.end();
    }
    Serial.println("[CONFIG] Migrated Top Head to Single-Sensor Hold-to-Listen "
                   "profile (cfg_ver=2)");
    prefs.begin("myrobot", true);
  }

  if (prefs.isKey("cfg_crc")) {
    uint32_t storedCrc = prefs.getUInt("cfg_crc", 0);
    uint32_t actualCrc = calcConfigCrc();
    if (storedCrc != actualCrc) {
      // W33: keep all valid user settings/keys; validate & reset only corrupt fields,
      // and do NOT silently overwrite cfg_crc here so mismatch stays visible across boots.
      int repaired = 0;
      if (speakerVolume < 0 || speakerVolume > 100) {
        speakerVolume = 70;
        repaired++;
        Serial.println("[CONFIG] WARN: corrupt field 'volume' reset to default");
      }
      if (displayBrightness < 0 || displayBrightness > 100) {
        displayBrightness = 40;
        repaired++;
        Serial.println("[CONFIG] WARN: corrupt field 'disp_bright' reset to default");
      }
      if (nightBrightness < 0 || nightBrightness > 100) {
        nightBrightness = 10;
        repaired++;
        Serial.println("[CONFIG] WARN: corrupt field 'night_bright' reset to default");
      }
      if (nightMode < 0 || nightMode > 2) {
        nightMode = 1;
        repaired++;
        Serial.println("[CONFIG] WARN: corrupt field 'night_mode' reset to default");
      }
      if (tzOffsetMin < -720 || tzOffsetMin > 840) {
        tzOffsetMin = 330;
        repaired++;
        Serial.println("[CONFIG] WARN: corrupt field 'tz_min' reset to default");
      }
      Serial.printf(
          "[CONFIG] WARN: NVS CRC mismatch (stored=0x%08lX actual=0x%08lX repaired=%d); keeping valid fields\n",
          (unsigned long)storedCrc, (unsigned long)actualCrc, repaired);
    }
  }

  prefs.end();
}

bool isConfigDirty() { return configDirty; }
uint32_t getCurrentConfigCrc() { return calcConfigCrc(); }

#include "ai/llm/AiLlmService.h"
void saveConfig() {
  invalidateLlmPromptCache();
  configDirty = true;
  configDirtyAt = millis();
}

void savePersonalityNvsOnly() {
  nvs_handle_t h = 0;
  if (!nvsOpenRw("myrobot", h)) {
    saveConfig();
    return;
  }
  bool ok = true;
  bool wroteAny = false;
  nvsSyncStr(h, "persona", personalityMode.c_str(), ok, wroteAny);
  if (wroteAny) {
    if (ok) {
      nvsSyncU32(h, "cfg_crc", calcConfigCrc(), ok, wroteAny);
    }
    if (ok && nvs_commit(h) != ESP_OK) {
      ok = false;
    }
  }
  nvs_close(h);
  if (!ok) {
    saveConfig();
  }
}

void saveVolumeNvsOnly() {
  nvs_handle_t h = 0;
  if (!nvsOpenRw("myrobot", h)) {
    saveConfig();
    return;
  }
  bool ok = true;
  bool wroteAny = false;
  nvsSyncI32(h, "volume", speakerVolume, ok, wroteAny);
  if (wroteAny) {
    if (ok) {
      nvsSyncU32(h, "cfg_crc", calcConfigCrc(), ok, wroteAny);
    }
    if (ok && nvs_commit(h) != ESP_OK) {
      ok = false;
    }
  }
  nvs_close(h);
  if (!ok) {
    saveConfig();
  }
}

bool saveConfigImmediate() {
  nvs_handle_t h = 0;
  if (!nvsOpenRw("myrobot", h)) {
    Serial.println("[CONFIG] ERROR: Failed to open NVS namespace for write!");
    configDirty = true;
    configDirtyAt = millis();
    return false;
  }

  bool ok = true;
  bool wroteAny = false;

  struct NvsStrItem {
    const char *key;
    const String *val;
  };
  static const NvsStrItem kStrFields[] = {
      {"ssid", &wifiSSID},
      {"pass", &wifiPassword},
      {"sttprov", &sttProvider},
      {"sttlang", &sttLang},
      {"stturl", &sttEndpoint},
      {"sttkey", &sttKey},
      {"sttmodel", &sttModel},
      {"groqstturl", &groqSttEndpoint},
      {"groqsttkey", &groqSttKey},
      {"groqsttmodel", &groqSttModel},
      {"persona", &personalityMode},
      {"llmprov", &llmProvider},
      {"llmurl", &llmEndpoint},
      {"llmmodel", &llmModel},
      {"llmkey", &llmKey},
      {"groqurl", &groqEndpoint},
      {"groqmodel", &groqModel},
      {"groqkey", &groqKey},
      {"orurl", &openrouterEndpoint},
      {"ormodel", &openrouterModel},
      {"orkey", &openrouterKey},
      {"ttsprov", &ttsProvider},
      {"ttsurl", &ttsEndpoint},
      {"ttsmodel", &ttsModel},
      {"ttsvoice", &ttsVoice},
      {"ttskey", &ttsKey},
      {"fishurl", &fishEndpoint},
      {"fishmodel", &fishModel},
      {"fishvoice", &fishVoice},
      {"fishkey", &fishKey},
      {"gnanikey", &gnaniApiKey},
      {"gnanivoice", &gnaniVoice},
      {"azurekey", &azureApiKey},
      {"azurereg", &azureRegion},
      {"azurevox", &azureVoice},
      {"gemttsurl", &geminiTtsEndpoint},
      {"gemttsmodel", &geminiTtsModel},
      {"gemttsvoice", &geminiTtsVoice},
      {"gemttskey", &geminiTtsKey},
      {"orttsurl", &openrouterTtsEndpoint},
      {"orttsmod", &openrouterTtsModel},
      {"orttsvox", &openrouterTtsVoice},
      {"replang", &replyLang},
      {"music_url", &musicBridgeUrl},
      {"wthr_city", &weatherCity},
      {"wthr_lat", &weatherLat},
      {"wthr_lon", &weatherLon},
      {"hostname", &mdnsHostname},
  };
  for (size_t i = 0; i < sizeof(kStrFields) / sizeof(kStrFields[0]); i++) {
    nvsSyncStr(h, kStrFields[i].key, kStrFields[i].val->c_str(), ok, wroteAny);
  }

  struct NvsIntItem {
    const char *key;
    const int *val;
  };
  static const NvsIntItem kIntFields[] = {
      {"volume", &speakerVolume},
      {"disp_bright", &displayBrightness},
      {"night_mode", &nightMode},
      {"night_bright", &nightBrightness},
      {"tz_min", &tzOffsetMin},
      {"circ_start", &circadianSleepStart},
      {"circ_smin", &circadianSleepStartMin},
      {"circ_end", &circadianSleepEnd},
      {"circ_emin", &circadianSleepEndMin},
      {"boredom_mins", &boredomMinutes},
      {"tch_deb", &touchDebounceMs},
      {"tch_deb_l", &touchLeftDebounceMs},
      {"tch_deb_r", &touchRightDebounceMs},
      {"tap_win", &touchDoubleTapWindowMs},
      {"chat_hist", &maxChatHistory},
      {"stt_trail_ms", &sttTrailingMs},
      {"stt_max_sil", &sttMaxSilenceMs},
  };
  for (size_t i = 0; i < sizeof(kIntFields) / sizeof(kIntFields[0]); i++) {
    nvsSyncI32(h, kIntFields[i].key, (int32_t)(*kIntFields[i].val), ok,
               wroteAny);
  }

  struct NvsBoolItem {
    const char *key;
    const bool *val;
  };
  static const NvsBoolItem kBoolFields[] = {
      {"idle_dim", &idleDimEnabled},
      {"circ_en", &circadianSleepEnabled},
      {"eco_slp", &ecoSleepEnabled},
      {"greet_en", &greetingsEnabled},
      {"aqi_en", &aqiAlertsEnabled},
      {"hunger_en", &hungerEnabled},
      {"fup_q", &followUpOnQuestion},
      {"ww_spike", &wakeWordSpikeTrigger},
      {"boredom", &boredomEnabled},
      {"tch_snd", &touchFeedbackSound},
      {"yawn_snd", &yawnSound},
      {"gn_think", &gnaniThinking},
  };
  for (size_t i = 0; i < sizeof(kBoolFields) / sizeof(kBoolFields[0]); i++) {
    nvsSyncU8(h, kBoolFields[i].key, (*kBoolFields[i].val) ? 1 : 0, ok,
              wroteAny);
  }

  struct NvsFloatItem {
    const char *key;
    const float *val;
  };
  static const NvsFloatItem kFloatFields[] = {
      {"tts_pace", &ttsPace},
      {"ww_cutoff", &wakeWordCutoff},
      {"ww_gain", &wakeWordGain},
      {"stt_noise_k", &sttNoiseK},
      {"stt_rel_k", &sttRelK},
  };
  for (size_t i = 0; i < sizeof(kFloatFields) / sizeof(kFloatFields[0]); i++) {
    nvsSyncFloat(h, kFloatFields[i].key, *kFloatFields[i].val, ok, wroteAny);
  }

  // Remaining computed/atomic/array fields & legacy key cleanups
  nvsSyncI32(h, "cfg_ver", 2, ok, wroteAny);
  nvsSyncStr(h, "ssid_1", (wifiSavedCount > 1) ? wifiSsidList[1].c_str() : "",
             ok, wroteAny);
  nvsSyncStr(h, "pass_1", (wifiSavedCount > 1) ? wifiPassList[1].c_str() : "",
             ok, wroteAny);
  nvsSyncStr(h, "ssid_2", (wifiSavedCount > 2) ? wifiSsidList[2].c_str() : "",
             ok, wroteAny);
  nvsSyncStr(h, "pass_2", (wifiSavedCount > 2) ? wifiPassList[2].c_str() : "",
             ok, wroteAny);

  nvsEraseIfExists(h, "prompt", wroteAny);
  nvsEraseIfExists(h, "top_hold_v2", wroteAny);
  if (personalityMode == "custom" || systemPrompt != DEFAULT_PROMPT) {
    nvsSyncStr(h, "custom_prompt", systemPrompt.c_str(), ok, wroteAny);
  } else {
    nvsEraseIfExists(h, "custom_prompt", wroteAny);
  }

  nvsSyncU8(h, "red_mot", reducedMotionEnabled.load() ? 1 : 0, ok, wroteAny);
  uint8_t festEn = festivalCameoEnabled.load() ? 1 : 0;
  nvsSyncU8(h, "fest_en", festEn, ok, wroteAny);
  nvsSyncU8(h, "xmas_en", festEn, ok, wroteAny); // mirror for one-release rollback safety
  nvsSyncU8(h, "bday_m", birthdayMonth.load(), ok, wroteAny);
  nvsSyncU8(h, "bday_d", birthdayDay.load(), ok, wroteAny);
  nvsSyncU8(h, "ww_en", wakeWordEnabled.load() ? 1 : 0, ok, wroteAny);
  uint8_t activeWw = wakeWordIsInitialized() ? wakeWordGetModel() : wakeWordModel;
  nvsSyncU8(h, "ww_model", activeWw, ok, wroteAny);
  {
    char cutKey[12];
    snprintf(cutKey, sizeof(cutKey), "ww_cut_%u", (unsigned)activeWw);
    nvsSyncFloat(h, cutKey, wakeWordCutoff, ok, wroteAny);
  }
  nvsSyncU8(h, "rgb_en", rgbLedEnabled.load() ? 1 : 0, ok, wroteAny);
  nvsSyncU8(h, "rgb_bright", rgbLedBrightness.load(), ok, wroteAny);
  nvsSyncU8(h, "showmouth", showMouth.load() ? 1 : 0, ok, wroteAny);
  nvsSyncI32(h, "eyeskin", (int32_t)currentEyeSkin.load(), ok, wroteAny);
  nvsSyncI32(h, "act_top_tap", (int32_t)touchActTopTap, ok, wroteAny);
  nvsSyncI32(h, "act_top_dbl", (int32_t)touchActTopDbl, ok, wroteAny);
  nvsSyncI32(h, "act_top_tpl", (int32_t)touchActTopTpl, ok, wroteAny);
  nvsSyncI32(h, "act_top_hld", (int32_t)touchActTopHold, ok, wroteAny);
  nvsSyncU8(h, "tch_en_l", touchLeftEnabled ? 1 : 0, ok, wroteAny);
  nvsSyncU8(h, "tch_en_r", touchRightEnabled ? 1 : 0, ok, wroteAny);
  nvsSyncI32(h, "act_left_tap", (int32_t)touchActLeftTap, ok, wroteAny);
  nvsSyncI32(h, "act_left_dbl", (int32_t)touchActLeftDbl, ok, wroteAny);
  nvsSyncI32(h, "act_left_tpl", (int32_t)touchActLeftTpl, ok, wroteAny);
  nvsSyncI32(h, "act_left_hld", (int32_t)touchActLeftHold, ok, wroteAny);
  nvsSyncI32(h, "act_right_tap", (int32_t)touchActRightTap, ok, wroteAny);
  nvsSyncI32(h, "act_right_dbl", (int32_t)touchActRightDbl, ok, wroteAny);
  nvsSyncI32(h, "act_right_tpl", (int32_t)touchActRightTpl, ok, wroteAny);
  nvsSyncI32(h, "act_right_hld", (int32_t)touchActRightHold, ok, wroteAny);
  nvsSyncI32(h, "face_tween", (int32_t)faceTweenMs.load(), ok, wroteAny);
  nvsSyncStr(h, "ap_pass", apPasswordBuf, ok, wroteAny);

  if (micSlotLocked) {
    nvsSyncI32(h, "micslot", micSlot, ok, wroteAny);
    nvsSyncU8(h, "micslot_lock", 1, ok, wroteAny);
  } else {
    nvsEraseIfExists(h, "micslot", wroteAny);
    nvsSyncU8(h, "micslot_lock", 0, ok, wroteAny);
  }

  uint32_t crc = calcConfigCrc();
  nvsSyncU32(h, "cfg_crc", crc, ok, wroteAny);

  if (wroteAny && nvs_commit(h) != ESP_OK) {
    ok = false;
  }
  nvs_close(h);

  if (ok) {
    configDirty = false;
    configDirtyAt = 0;
    if (wroteAny) {
      Serial.println("[CONFIG] NVS flash write completed.");
    }
  } else {
    configDirty = true;
    configDirtyAt = millis();
    Serial.println("[CONFIG] ERROR: NVS flash write failed!");
  }
  return ok;
}

void serviceConfigManager() {
  if (!configDirty)
    return;

  uint32_t now = millis();
  if (now - configDirtyAt < CONFIG_DEBOUNCE_MS)
    return;

  // Defer if audio or AI speech is outputting or processing to prevent SPI bus
  // latency clicks
  if (kiwiIsOutputting() || busyProcessing || isTonePlaying() ||
      otaInProgress) {
    return;
  }

  Serial.println("[CONFIG] Debounce timeout elapsed: committing dirty settings "
                 "to NVS flash...");
  saveConfigImmediate();
}

// Full factory reset of the "myrobot" NVS namespace.
// Resets ALL matching RAM globals to defaults (never leaves stale secrets/endpoints/prompt)
// and regenerates a per-device random AP password (never a known default).
void clearConfig() {
  prefs.begin("myrobot", false);
  prefs.clear();
  prefs.end();
  configDirty = false;
  configDirtyAt = 0;

  // Wi-Fi & AP
  wifiSSID = "";
  wifiPassword = "";
  wifiSavedCount = 0;
  for (int i = 0; i < MAX_SAVED_WIFIS; i++) {
    wifiSsidList[i] = "";
    wifiPassList[i] = "";
  }
  generateRandomApPassword(apPasswordBuf, 8);
  mdnsHostname = "kiwi";

  // Providers, endpoints, models, voices & keys
  sttProvider = "sarvam";
  sttLang = "auto";
  sttEndpoint = DEFAULT_STT_URL;
  sttModel = DEFAULT_STT_MODEL;
  sttKey = "";
  groqSttEndpoint = DEFAULT_GROQ_STT_URL;
  groqSttModel = DEFAULT_GROQ_STT_MODEL;
  groqSttKey = "";

  llmProvider = "gemini";
  llmEndpoint = DEFAULT_LLM_URL;
  llmModel = DEFAULT_LLM_MODEL;
  llmKey = "";
  groqEndpoint = DEFAULT_GROQ_URL;
  groqModel = DEFAULT_GROQ_MODEL;
  groqKey = "";
  openrouterEndpoint = DEFAULT_OPENROUTER_URL;
  openrouterModel = DEFAULT_OPENROUTER_MODEL;
  openrouterKey = "";

  ttsProvider = "gnani";
  ttsEndpoint = DEFAULT_TTS_URL;
  ttsModel = DEFAULT_TTS_MODEL;
  ttsVoice = DEFAULT_TTS_VOICE;
  ttsPace = 1.0f;
  ttsKey = "";
  fishEndpoint = DEFAULT_FISH_TTS_URL;
  fishModel = DEFAULT_FISH_TTS_MODEL;
  fishVoice = "";
  fishKey = "";
  gnaniApiKey = "";
  gnaniVoice = "Shivani";
  gnaniThinking = false;
  azureApiKey = "";
  azureRegion = "centralindia";
  azureVoice = "hi-IN-SwaraNeural";
  geminiTtsEndpoint = DEFAULT_GEMINI_TTS_URL;
  geminiTtsModel = DEFAULT_GEMINI_TTS_MODEL;
  geminiTtsVoice = DEFAULT_GEMINI_TTS_VOICE;
  geminiTtsKey = "";
  openrouterTtsEndpoint = DEFAULT_OPENROUTER_TTS_URL;
  openrouterTtsModel = DEFAULT_OPENROUTER_TTS_MODEL;
  openrouterTtsVoice = DEFAULT_OPENROUTER_TTS_VOICE;

  // Persona, prompt, weather & bridges
  personalityMode = "friendly";
  systemPrompt = DEFAULT_PROMPT;
  replyLang = "";
  weatherCity = "New Delhi";
  weatherLat = "28.6139";
  weatherLon = "77.2090";
  musicBridgeUrl = "";

  touchDebounceMs = (int)TOUCH_TOP_MIN_DEBOUNCE_MS;
  touchLeftDebounceMs = (int)TOUCH_LEFT_DEFAULT_DEBOUNCE_MS;
  touchRightDebounceMs = (int)TOUCH_RIGHT_DEFAULT_DEBOUNCE_MS;
  touchTopEnabled = true;
  touchLeftEnabled = true;
  touchRightEnabled = true;
  touchActLeftTap = TOUCH_ACT_VOL_DOWN;
  touchActLeftDbl = TOUCH_ACT_NONE;
  touchActLeftTpl = TOUCH_ACT_NONE;
  touchActLeftHold = TOUCH_ACT_VOL_DOWN;
  touchActRightTap = TOUCH_ACT_VOL_UP;
  touchActRightDbl = TOUCH_ACT_NONE;
  touchActRightTpl = TOUCH_ACT_NONE;
  touchActRightHold = TOUCH_ACT_VOL_UP;

  invalidateWeatherCache();
  invalidateAqiCache();
  invalidateLlmPromptCache();
}

void addOrUpdateSavedWifi(const String &ssidIn, const String &passIn) {
  String s = ssidIn;
  const String &p = passIn;
  if (!s.length())
    return;

  int existing = -1;
  for (int i = 0; i < wifiSavedCount; i++) {
    if (wifiSsidList[i] == s) {
      existing = i;
      break;
    }
  }

  if (existing >= 0) {
    // W26: honor empty password explicitly so switching to an open network clears old password
    for (int i = existing; i > 0; i--) {
      wifiSsidList[i] = wifiSsidList[i - 1];
      wifiPassList[i] = wifiPassList[i - 1];
    }
    wifiSsidList[0] = s;
    wifiPassList[0] = p;
  } else {
    int limit = (wifiSavedCount < MAX_SAVED_WIFIS) ? wifiSavedCount
                                                   : (MAX_SAVED_WIFIS - 1);
    for (int i = limit; i > 0; i--) {
      wifiSsidList[i] = wifiSsidList[i - 1];
      wifiPassList[i] = wifiPassList[i - 1];
    }
    wifiSsidList[0] = s;
    wifiPassList[0] = p;
    if (wifiSavedCount < MAX_SAVED_WIFIS) {
      wifiSavedCount++;
    }
  }
  wifiSSID = wifiSsidList[0];
  wifiPassword = wifiPassList[0];
}

bool removeSavedWifi(int idx) {
  if (idx < 0 || idx >= wifiSavedCount)
    return false;
  for (int i = idx; i < wifiSavedCount - 1; i++) {
    wifiSsidList[i] = wifiSsidList[i + 1];
    wifiPassList[i] = wifiPassList[i + 1];
  }
  wifiSavedCount--;
  wifiSsidList[wifiSavedCount] = "";
  wifiPassList[wifiSavedCount] = "";
  wifiSSID = (wifiSavedCount > 0) ? wifiSsidList[0] : "";
  wifiPassword = (wifiSavedCount > 0) ? wifiPassList[0] : "";
  return saveConfigImmediate();
}
