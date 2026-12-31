#include "ai/shared/AiService.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "behavior/state/FestivalCalendar.h"
#include "ai/llm/AiChatHistory.h"
#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "face/core/FaceDisplay.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/AqiService.h"
#include "integrations/WeatherService.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include "web/server/WebPortalApiInternal.h"
#include <Preferences.h>
#include <WebServer.h>
#include <WiFi.h>
#include <vector>

namespace {
struct SaveKv {
  String key;
  String val;
};

static bool isValidUtf8(const String &s) {
  const size_t n = s.length();
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) {
      if (c < 0x20 || c == 0x7F)
        return false;
      i++;
    } else if ((c & 0xE0) == 0xC0) {
      if (i + 1 >= n)
        return false;
      unsigned char c1 = (unsigned char)s[i + 1];
      if ((c1 & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(c1 & 0x3F);
      if (cp < 0x80)
        return false;
      i += 2;
    } else if ((c & 0xF0) == 0xE0) {
      if (i + 2 >= n)
        return false;
      unsigned char c1 = (unsigned char)s[i + 1];
      unsigned char c2 = (unsigned char)s[i + 2];
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x0F) << 12) |
                    ((uint32_t)(c1 & 0x3F) << 6) | (uint32_t)(c2 & 0x3F);
      if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
        return false;
      i += 3;
    } else if ((c & 0xF8) == 0xF0) {
      if (i + 3 >= n)
        return false;
      unsigned char c1 = (unsigned char)s[i + 1];
      unsigned char c2 = (unsigned char)s[i + 2];
      unsigned char c3 = (unsigned char)s[i + 3];
      if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (c3 & 0xC0) != 0x80)
        return false;
      uint32_t cp = ((uint32_t)(c & 0x07) << 18) |
                    ((uint32_t)(c1 & 0x3F) << 12) |
                    ((uint32_t)(c2 & 0x3F) << 6) | (uint32_t)(c3 & 0x3F);
      if (cp < 0x10000 || cp > 0x10FFFF)
        return false;
      i += 4;
    } else {
      return false;
    }
  }
  return true;
}

static bool isSafeMemoryString(const String &s, size_t maxBytes) {
  if (s.length() > maxBytes)
    return false;
  if (!isValidUtf8(s))
    return false;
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

static void skipJsonWs(const String &s, size_t &i) {
  while (i < s.length()) {
    char c = s[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
      i++;
    else
      break;
  }
}

static bool parseHex4(const String &s, size_t pos, uint16_t &out) {
  if (pos + 4 > s.length())
    return false;
  uint16_t v = 0;
  for (size_t k = 0; k < 4; k++) {
    char h = s[pos + k];
    v <<= 4;
    if (h >= '0' && h <= '9')
      v |= (uint16_t)(h - '0');
    else if (h >= 'a' && h <= 'f')
      v |= (uint16_t)(h - 'a' + 10);
    else if (h >= 'A' && h <= 'F')
      v |= (uint16_t)(h - 'A' + 10);
    else
      return false;
  }
  out = v;
  return true;
}

static void appendUtf8(String &out, uint32_t cp) {
  if (cp <= 0x7F) {
    out += (char)cp;
  } else if (cp <= 0x7FF) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp <= 0xFFFF) {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  } else if (cp <= 0x10FFFF) {
    out += (char)(0xF0 | (cp >> 18));
    out += (char)(0x80 | ((cp >> 12) & 0x3F));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

static bool parseJsonString(const String &s, size_t &i, String &out) {
  if (i >= s.length() || s[i] != '"')
    return false;
  i++;
  out = "";
  while (i < s.length()) {
    char c = s[i++];
    if (c == '"')
      return true;
    if (c == '\\') {
      if (i >= s.length())
        return false;
      char esc = s[i++];
      if (esc == '"' || esc == '\\' || esc == '/')
        out += esc;
      else if (esc == 'b')
        out += '\b';
      else if (esc == 'f')
        out += '\f';
      else if (esc == 'n')
        out += '\n';
      else if (esc == 'r')
        out += '\r';
      else if (esc == 't')
        out += '\t';
      else if (esc == 'u') {
        uint16_t u1 = 0;
        if (!parseHex4(s, i, u1))
          return false;
        i += 4;
        if (u1 >= 0xD800 && u1 <= 0xDBFF) {
          // UTF-16 surrogate pair
          if (i + 6 > s.length() || s[i] != '\\' || s[i + 1] != 'u')
            return false;
          uint16_t u2 = 0;
          if (!parseHex4(s, i + 2, u2) || u2 < 0xDC00 || u2 > 0xDFFF)
            return false;
          i += 6;
          uint32_t cp = 0x10000UL + (((uint32_t)(u1 - 0xD800) << 10) |
                                     (uint32_t)(u2 - 0xDC00));
          appendUtf8(out, cp);
        } else if (u1 >= 0xDC00 && u1 <= 0xDFFF) {
          return false; // lone low surrogate
        } else {
          appendUtf8(out, u1);
        }
      } else
        return false;
    } else if ((unsigned char)c < 0x20) {
      return false;
    } else {
      out += c;
    }
  }
  return false;
}

static void putJsonKvLastWins(std::vector<SaveKv> &kvs, const String &key,
                              const String &val) {
  for (size_t k = 0; k < kvs.size(); k++) {
    if (kvs[k].key == key) {
      kvs[k].val = val;
      return;
    }
  }
  kvs.push_back({key, val});
}

static bool parseJsonSaveBody(const String &body, std::vector<SaveKv> &kvs,
                              std::vector<String> &factsOut, bool &hasFacts) {
  size_t i = 0;
  hasFacts = false;
  skipJsonWs(body, i);
  if (i >= body.length() || body[i] != '{')
    return false;
  i++;
  skipJsonWs(body, i);
  if (i < body.length() && body[i] == '}') {
    i++;
    skipJsonWs(body, i);
    return i == body.length();
  }
  while (i < body.length()) {
    String key;
    if (!parseJsonString(body, i, key))
      return false;
    skipJsonWs(body, i);
    if (i >= body.length() || body[i] != ':')
      return false;
    i++;
    skipJsonWs(body, i);
    if (i >= body.length())
      return false;

    if (body[i] == '"') {
      String val;
      if (!parseJsonString(body, i, val))
        return false;
      putJsonKvLastWins(kvs, key, val);
    } else if (body[i] == '[') {
      i++;
      skipJsonWs(body, i);
      if (key == "facts") {
        hasFacts = true;
        factsOut.clear();
      }
      if (i < body.length() && body[i] == ']') {
        i++;
      } else {
        while (true) {
          String item;
          if (!parseJsonString(body, i, item))
            return false;
          if (key == "facts" && (int)factsOut.size() < MAX_PERSISTENT_MEMORIES) {
            factsOut.push_back(item);
          }
          skipJsonWs(body, i);
          if (i >= body.length())
            return false;
          if (body[i] == ']') {
            i++;
            break;
          }
          if (body[i] != ',')
            return false;
          i++;
          skipJsonWs(body, i);
        }
      }
    } else if (body[i] == 't' && body.substring(i, i + 4) == "true") {
      i += 4;
      putJsonKvLastWins(kvs, key, "1");
    } else if (body[i] == 'f' && body.substring(i, i + 5) == "false") {
      i += 5;
      putJsonKvLastWins(kvs, key, "0");
    } else if (body[i] == 'n' && body.substring(i, i + 4) == "null") {
      i += 4;
      putJsonKvLastWins(kvs, key, "");
    } else {
      size_t start = i;
      if (body[i] == '-')
        i++;
      bool sawDigit = false;
      while (i < body.length() && isdigit((unsigned char)body[i])) {
        sawDigit = true;
        i++;
      }
      if (i < body.length() && body[i] == '.') {
        i++;
        while (i < body.length() && isdigit((unsigned char)body[i])) {
          sawDigit = true;
          i++;
        }
      }
      if (sawDigit && i < body.length() && (body[i] == 'e' || body[i] == 'E')) {
        i++;
        if (i < body.length() && (body[i] == '+' || body[i] == '-'))
          i++;
        bool sawExpDigit = false;
        while (i < body.length() && isdigit((unsigned char)body[i])) {
          sawExpDigit = true;
          i++;
        }
        if (!sawExpDigit)
          return false;
      }
      if (!sawDigit)
        return false;
      putJsonKvLastWins(kvs, key, body.substring(start, i));
    }

    skipJsonWs(body, i);
    if (i >= body.length())
      return false;
    if (body[i] == '}') {
      i++;
      skipJsonWs(body, i);
      return i == body.length();
    }
    if (body[i] != ',')
      return false;
    i++;
    skipJsonWs(body, i);
  }
  return false;
}

class SaveInputReader {
public:
  bool jsonMode = false;
  std::vector<SaveKv> jsonKvs;
  std::vector<String> jsonFacts;
  bool jsonHasFacts = false;

  bool has(const char *name) const {
    if (!jsonMode)
      return server.hasArg(name);
    for (size_t i = 0; i < jsonKvs.size(); i++) {
      if (jsonKvs[i].key == name)
        return true;
    }
    return false;
  }

  String arg(const char *name) const {
    if (!jsonMode)
      return server.arg(name);
    for (size_t i = 0; i < jsonKvs.size(); i++) {
      if (jsonKvs[i].key == name)
        return jsonKvs[i].val;
    }
    return "";
  }
};
} // namespace

void handleSave() {
  if (!verifyPortalWriteRequest()) {
    return;
  }
  if (checkPortalRateLimit(3, 250)) {
    return;
  }
  if (server.hasHeader("Content-Length") &&
      server.header("Content-Length").toInt() > 8192) {
    server.send(413, "application/json",
                "{\"ok\":false,\"error\":\"Payload exceeds 8192 byte limit\"}");
    return;
  }

  const uint32_t crcBeforeSave = getCurrentConfigCrc();
  SaveInputReader in;
  if (server.hasArg("plain")) {
    String rawBody = server.arg("plain");
    if (rawBody.length() > 8192) {
      server.send(413, "application/json",
                  "{\"ok\":false,\"error\":\"Payload exceeds 8192 byte limit\"}");
      return;
    }
    rawBody.trim();
    if (rawBody.startsWith("{")) {
      in.jsonMode = true;
      if (!parseJsonSaveBody(rawBody, in.jsonKvs, in.jsonFacts,
                             in.jsonHasFacts)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"Malformed JSON body\"}");
        return;
      }
    }
  }

  if (!in.jsonMode && !in.has("ssid") &&
      (in.has("pass") || in.has("pass_clear")) && wifiSSID.length() == 0) {
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"SSID required for Wi-Fi configuration\"}");
    return;
  }

  if (in.has("skin")) {
    EyeSkin checkSkin = SKIN_KIWI;
    if (!tryParseEyeSkinArg(in.arg("skin"), checkSkin)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid eye skin name\"}");
      return;
    }
  }
  if (in.has("ww_cutoff")) {
    float c = 0.0f;
    if (!parseStrictFloat(in.arg("ww_cutoff"), c) || c < 0.10f || c > 0.99f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid ww_cutoff (expected 0.10..0.99)\"}");
      return;
    }
  }
  if (in.has("ww_gain")) {
    float g = 0.0f;
    if (!parseStrictFloat(in.arg("ww_gain"), g) || g < 0.5f || g > 20.0f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid ww_gain (expected 0.5..20.0)\"}");
      return;
    }
  }

  // ---- W6: Complete pre-mutation validation (zero RAM changes on any error) ----
  if (in.has("ssid")) {
    String incomingSsid = in.arg("ssid");
    if (incomingSsid.length() > 32) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"SSID exceeds 32 bytes\"}");
      return;
    }
  }
  if (!(in.has("pass_clear") && in.arg("pass_clear") == "1") && in.has("pass")) {
    String incomingPass = in.arg("pass");
    if (incomingPass.length() > 63) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Wi-Fi password exceeds 63 characters\"}");
      return;
    }
  }

  // Pre-validate all endpoint URLs (W24: cloud=https required, music_url=local http allowed)
  struct UrlCheckItem {
    const char *field;
    const char *label;
    bool allowLocalHttp;
  };
  static const UrlCheckItem kUrlChecks[] = {
      {"stturl", "STT endpoint URL", false},
      {"groqstturl", "Groq STT endpoint URL", false},
      {"llmurl", "LLM endpoint URL", false},
      {"groqurl", "Groq LLM endpoint URL", false},
      {"orurl", "OpenRouter LLM endpoint URL", false},
      {"ttsurl", "TTS endpoint URL", false},
      {"fishurl", "Fish Audio endpoint URL", false},
      {"geminittsurl", "Gemini TTS endpoint URL", false},
      {"orttsurl", "OpenRouter TTS endpoint URL", false},
      {"music_url", "Music bridge URL", true},
  };
  for (size_t i = 0; i < sizeof(kUrlChecks) / sizeof(kUrlChecks[0]); i++) {
    if (!in.has(kUrlChecks[i].field))
      continue;
    String rawU = in.arg(kUrlChecks[i].field);
    rawU.trim();
    if (rawU.length() == 0)
      continue;
    if (!isValidEndpointUrl(rawU, true, kUrlChecks[i].allowLocalHttp)) {
      String errMsg = String("{\"ok\":false,\"error\":\"Invalid ") +
                      kUrlChecks[i].label +
                      (kUrlChecks[i].allowLocalHttp
                           ? " (must be https:// or local/private http:// without credentials)\"}"
                           : " (must be https:// without spaces, control chars, or credentials)\"}");
      server.send(400, "application/json", errMsg);
      return;
    }
  }

  if (in.has("ap_pass")) {
    String nextApPass = in.arg("ap_pass");
    nextApPass.trim();
    if (nextApPass.length() > 0 && !isMaskedSecret(nextApPass)) {
      bool validChars = (nextApPass.length() >= 8 && nextApPass.length() <= 31);
      for (size_t i = 0; validChars && i < nextApPass.length(); i++) {
        unsigned char ch = (unsigned char)nextApPass[i];
        if (ch < 0x20 || ch > 0x7E)
          validChars = false;
      }
      if (!validChars) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"AP password must be 8..31 printable ASCII characters\"}");
        return;
      }
    }
  }

  if (in.has("ww_model")) {
    uint8_t checkModel = wakeWordGetModel();
    if (!wakeWordParseModelIndex(in.arg("ww_model"), checkModel)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid wake-word model\"}");
      return;
    }
  }

  // ---- W6: RAM snapshot for rollback if wake-word switch or NVS write fails ----
  struct ConfigSaveSnapshot {
    String wifiSSID, wifiPassword;
    String wifiSsidList[MAX_SAVED_WIFIS], wifiPassList[MAX_SAVED_WIFIS];
    int wifiSavedCount;
    char apPasswordBuf[32];
    String mdnsHostname, replyLang, personalityMode, systemPrompt;
    String sttProvider, sttLang, sttEndpoint, sttKey, sttModel;
    String groqSttEndpoint, groqSttKey, groqSttModel;
    String llmProvider, llmEndpoint, llmKey, llmModel;
    String groqEndpoint, groqKey, groqModel;
    String openrouterEndpoint, openrouterKey, openrouterModel;
    String ttsProvider, ttsEndpoint, ttsKey, ttsModel, ttsVoice;
    float ttsPace;
    String fishEndpoint, fishKey, fishModel, fishVoice;
    String gnaniApiKey, gnaniVoice;
    String azureApiKey, azureRegion, azureVoice;
  bool gnaniThinking;
    String geminiTtsEndpoint, geminiTtsKey, geminiTtsModel, geminiTtsVoice;
    String openrouterTtsEndpoint, openrouterTtsModel, openrouterTtsVoice;
    String weatherCity, weatherLat, weatherLon;
    String musicBridgeUrl;
    int speakerVolume, displayBrightness, nightMode, nightBrightness;
    bool idleDimEnabled, reducedMotionEnabled;
    bool circadianSleepEnabled, ecoSleepEnabled;
    int circadianSleepStart, circadianSleepStartMin;
    int circadianSleepEnd, circadianSleepEndMin, tzOffsetMin;
    bool greetingsEnabled, aqiAlertsEnabled, hungerEnabled;
    bool festivalCameoEnabled;
    uint8_t birthdayMonth, birthdayDay;
    bool boredomEnabled;
    int boredomMinutes;
    bool wakeWordEnabled, wakeWordSpikeTrigger, followUpOnQuestion;
    uint8_t wakeWordModel;
    float wakeWordCutoff, wakeWordGain;
    int maxChatHistory, faceTweenMs;
    bool rgbLedEnabled;
    uint8_t rgbLedBrightness;
    int sttTrailingMs, sttMaxSilenceMs;
    float sttNoiseK, sttRelK;
    int touchDebounceMs, touchLeftDebounceMs, touchRightDebounceMs, touchDoubleTapWindowMs;
    bool touchTopEnabled, touchLeftEnabled, touchRightEnabled;
    bool touchFeedbackSound;
    TouchAction touchActTopTap, touchActTopDbl, touchActTopTpl, touchActTopHold;
    TouchAction touchActLeftTap, touchActLeftDbl, touchActLeftTpl, touchActLeftHold;
    TouchAction touchActRightTap, touchActRightDbl, touchActRightTpl, touchActRightHold;
    EyeSkin currentEyeSkin;
  };
  ConfigSaveSnapshot snap;
  snap.wifiSSID = wifiSSID;
  snap.wifiPassword = wifiPassword;
  snap.wifiSavedCount = wifiSavedCount;
  for (int i = 0; i < MAX_SAVED_WIFIS; i++) {
    snap.wifiSsidList[i] = wifiSsidList[i];
    snap.wifiPassList[i] = wifiPassList[i];
  }
  memcpy(snap.apPasswordBuf, apPasswordBuf, sizeof(snap.apPasswordBuf));
  snap.mdnsHostname = mdnsHostname;
  snap.replyLang = replyLang;
  snap.personalityMode = personalityMode;
  snap.systemPrompt = systemPrompt;
  snap.sttProvider = sttProvider;
  snap.sttLang = sttLang;
  snap.sttEndpoint = sttEndpoint;
  snap.sttKey = sttKey;
  snap.sttModel = sttModel;
  snap.groqSttEndpoint = groqSttEndpoint;
  snap.groqSttKey = groqSttKey;
  snap.groqSttModel = groqSttModel;
  snap.llmProvider = llmProvider;
  snap.llmEndpoint = llmEndpoint;
  snap.llmKey = llmKey;
  snap.llmModel = llmModel;
  snap.groqEndpoint = groqEndpoint;
  snap.groqKey = groqKey;
  snap.groqModel = groqModel;
  snap.openrouterEndpoint = openrouterEndpoint;
  snap.openrouterKey = openrouterKey;
  snap.openrouterModel = openrouterModel;
  snap.ttsProvider = ttsProvider;
  snap.ttsEndpoint = ttsEndpoint;
  snap.ttsKey = ttsKey;
  snap.ttsModel = ttsModel;
  snap.ttsVoice = ttsVoice;
  snap.ttsPace = ttsPace;
  snap.fishEndpoint = fishEndpoint;
  snap.fishKey = fishKey;
  snap.gnaniApiKey = gnaniApiKey;
  snap.gnaniVoice = gnaniVoice;
  snap.azureApiKey = azureApiKey;
  snap.azureRegion = azureRegion;
  snap.azureVoice = azureVoice;
  snap.gnaniThinking = gnaniThinking;
  snap.fishModel = fishModel;
  snap.fishVoice = fishVoice;
  snap.geminiTtsEndpoint = geminiTtsEndpoint;
  snap.geminiTtsKey = geminiTtsKey;
  snap.geminiTtsModel = geminiTtsModel;
  snap.geminiTtsVoice = geminiTtsVoice;
  snap.openrouterTtsEndpoint = openrouterTtsEndpoint;
  snap.openrouterTtsModel = openrouterTtsModel;
  snap.openrouterTtsVoice = openrouterTtsVoice;
  snap.weatherCity = weatherCity;
  snap.weatherLat = weatherLat;
  snap.weatherLon = weatherLon;
  snap.musicBridgeUrl = musicBridgeUrl;
  snap.speakerVolume = speakerVolume;
  snap.displayBrightness = displayBrightness;
  snap.nightMode = nightMode;
  snap.nightBrightness = nightBrightness;
  snap.idleDimEnabled = idleDimEnabled;
  snap.reducedMotionEnabled = reducedMotionEnabled;
  snap.circadianSleepEnabled = circadianSleepEnabled;
  snap.ecoSleepEnabled = ecoSleepEnabled;
  snap.circadianSleepStart = circadianSleepStart;
  snap.circadianSleepStartMin = circadianSleepStartMin;
  snap.circadianSleepEnd = circadianSleepEnd;
  snap.circadianSleepEndMin = circadianSleepEndMin;
  snap.tzOffsetMin = tzOffsetMin;
  snap.greetingsEnabled = greetingsEnabled;
  snap.festivalCameoEnabled = festivalCameoEnabled.load();
  snap.birthdayMonth = birthdayMonth.load();
  snap.birthdayDay = birthdayDay.load();
  snap.aqiAlertsEnabled = aqiAlertsEnabled;
  snap.hungerEnabled = hungerEnabled;
  snap.boredomEnabled = boredomEnabled;
  snap.boredomMinutes = boredomMinutes;
  snap.wakeWordEnabled = wakeWordEnabled;
  snap.wakeWordSpikeTrigger = wakeWordSpikeTrigger;
  snap.followUpOnQuestion = followUpOnQuestion;
  snap.wakeWordModel = wakeWordModel;
  snap.wakeWordCutoff = wakeWordCutoff;
  snap.wakeWordGain = wakeWordGain;
  snap.maxChatHistory = maxChatHistory;
  snap.faceTweenMs = faceTweenMs.load();
  snap.rgbLedEnabled = rgbLedEnabled;
  snap.rgbLedBrightness = rgbLedBrightness;
  snap.sttTrailingMs = sttTrailingMs;
  snap.sttMaxSilenceMs = sttMaxSilenceMs;
  snap.sttNoiseK = sttNoiseK;
  snap.sttRelK = sttRelK;
  snap.touchDebounceMs = touchDebounceMs;
  snap.touchLeftDebounceMs = touchLeftDebounceMs;
  snap.touchRightDebounceMs = touchRightDebounceMs;
  snap.touchTopEnabled = touchTopEnabled;
  snap.touchLeftEnabled = touchLeftEnabled;
  snap.touchRightEnabled = touchRightEnabled;
  snap.touchDoubleTapWindowMs = touchDoubleTapWindowMs;
  snap.touchFeedbackSound = touchFeedbackSound;
  snap.touchActTopTap = touchActTopTap;
  snap.touchActTopDbl = touchActTopDbl;
  snap.touchActTopTpl = touchActTopTpl;
  snap.touchActTopHold = touchActTopHold;
  snap.touchActLeftTap = touchActLeftTap;
  snap.touchActLeftDbl = touchActLeftDbl;
  snap.touchActLeftTpl = touchActLeftTpl;
  snap.touchActLeftHold = touchActLeftHold;
  snap.touchActRightTap = touchActRightTap;
  snap.touchActRightDbl = touchActRightDbl;
  snap.touchActRightTpl = touchActRightTpl;
  snap.touchActRightHold = touchActRightHold;
  snap.currentEyeSkin = currentEyeSkin.load();

  auto rollbackConfig = [&]() {
    wifiSSID = snap.wifiSSID;
    wifiPassword = snap.wifiPassword;
    wifiSavedCount = snap.wifiSavedCount;
    for (int i = 0; i < MAX_SAVED_WIFIS; i++) {
      wifiSsidList[i] = snap.wifiSsidList[i];
      wifiPassList[i] = snap.wifiPassList[i];
    }
    memcpy(apPasswordBuf, snap.apPasswordBuf, sizeof(apPasswordBuf));
    mdnsHostname = snap.mdnsHostname;
    replyLang = snap.replyLang;
    personalityMode = snap.personalityMode;
    systemPrompt = snap.systemPrompt;
    sttProvider = snap.sttProvider;
    sttLang = snap.sttLang;
    sttEndpoint = snap.sttEndpoint;
    sttKey = snap.sttKey;
    sttModel = snap.sttModel;
    groqSttEndpoint = snap.groqSttEndpoint;
    groqSttKey = snap.groqSttKey;
    groqSttModel = snap.groqSttModel;
    llmProvider = snap.llmProvider;
    llmEndpoint = snap.llmEndpoint;
    llmKey = snap.llmKey;
    llmModel = snap.llmModel;
    groqEndpoint = snap.groqEndpoint;
    groqKey = snap.groqKey;
    groqModel = snap.groqModel;
    openrouterEndpoint = snap.openrouterEndpoint;
    openrouterKey = snap.openrouterKey;
    openrouterModel = snap.openrouterModel;
    ttsProvider = snap.ttsProvider;
    ttsEndpoint = snap.ttsEndpoint;
    ttsKey = snap.ttsKey;
    ttsModel = snap.ttsModel;
    ttsVoice = snap.ttsVoice;
    ttsPace = snap.ttsPace;
    fishEndpoint = snap.fishEndpoint;
    fishKey = snap.fishKey;
    gnaniApiKey = snap.gnaniApiKey;
    gnaniVoice = snap.gnaniVoice;
    azureApiKey = snap.azureApiKey;
    azureRegion = snap.azureRegion;
    azureVoice = snap.azureVoice;
    gnaniThinking = snap.gnaniThinking;
    fishModel = snap.fishModel;
    fishVoice = snap.fishVoice;
    geminiTtsEndpoint = snap.geminiTtsEndpoint;
    geminiTtsKey = snap.geminiTtsKey;
    geminiTtsModel = snap.geminiTtsModel;
    geminiTtsVoice = snap.geminiTtsVoice;
    openrouterTtsEndpoint = snap.openrouterTtsEndpoint;
    openrouterTtsModel = snap.openrouterTtsModel;
    openrouterTtsVoice = snap.openrouterTtsVoice;
    weatherCity = snap.weatherCity;
    weatherLat = snap.weatherLat;
    weatherLon = snap.weatherLon;
    musicBridgeUrl = snap.musicBridgeUrl;
    speakerVolume = snap.speakerVolume;
    displayBrightness = snap.displayBrightness;
    nightMode = snap.nightMode;
    nightBrightness = snap.nightBrightness;
    idleDimEnabled = snap.idleDimEnabled;
    reducedMotionEnabled = snap.reducedMotionEnabled;
    circadianSleepEnabled = snap.circadianSleepEnabled;
    ecoSleepEnabled = snap.ecoSleepEnabled;
    circadianSleepStart = snap.circadianSleepStart;
    circadianSleepStartMin = snap.circadianSleepStartMin;
    circadianSleepEnd = snap.circadianSleepEnd;
    circadianSleepEndMin = snap.circadianSleepEndMin;
    tzOffsetMin = snap.tzOffsetMin;
    greetingsEnabled = snap.greetingsEnabled;
    festivalCameoEnabled = snap.festivalCameoEnabled;
    birthdayMonth = snap.birthdayMonth;
    birthdayDay = snap.birthdayDay;
    aqiAlertsEnabled = snap.aqiAlertsEnabled;
    hungerEnabled = snap.hungerEnabled;
    boredomEnabled = snap.boredomEnabled;
    boredomMinutes = snap.boredomMinutes;
    wakeWordEnabled = snap.wakeWordEnabled;
    wakeWordSetEnabled(snap.wakeWordEnabled);
    wakeWordSpikeTrigger = snap.wakeWordSpikeTrigger;
    wakeWordSetSpikeTrigger(snap.wakeWordSpikeTrigger);
    followUpOnQuestion = snap.followUpOnQuestion;
    wakeWordModel = snap.wakeWordModel;
    wakeWordCutoff = snap.wakeWordCutoff;
    wakeWordSetSensitivity(snap.wakeWordCutoff);
    wakeWordGain = snap.wakeWordGain;
    wakeWordSetGain(snap.wakeWordGain);
    maxChatHistory = snap.maxChatHistory;
    faceTweenMs = snap.faceTweenMs;
    rgbLedEnabled = snap.rgbLedEnabled;
    rgbLedSetEnabled(snap.rgbLedEnabled);
    rgbLedBrightness = snap.rgbLedBrightness;
    rgbLedSetBrightness(snap.rgbLedBrightness);
    sttTrailingMs = snap.sttTrailingMs;
    sttMaxSilenceMs = snap.sttMaxSilenceMs;
    sttNoiseK = snap.sttNoiseK;
    sttRelK = snap.sttRelK;
    touchDebounceMs = snap.touchDebounceMs;
    touchLeftDebounceMs = snap.touchLeftDebounceMs;
    touchRightDebounceMs = snap.touchRightDebounceMs;
    touchTopEnabled = snap.touchTopEnabled;
    touchLeftEnabled = snap.touchLeftEnabled;
    touchRightEnabled = snap.touchRightEnabled;
    touchDoubleTapWindowMs = snap.touchDoubleTapWindowMs;
    touchFeedbackSound = snap.touchFeedbackSound;
    touchActTopTap = snap.touchActTopTap;
    touchActTopDbl = snap.touchActTopDbl;
    touchActTopTpl = snap.touchActTopTpl;
    touchActTopHold = snap.touchActTopHold;
    touchActLeftTap = snap.touchActLeftTap;
    touchActLeftDbl = snap.touchActLeftDbl;
    touchActLeftTpl = snap.touchActLeftTpl;
    touchActLeftHold = snap.touchActLeftHold;
    touchActRightTap = snap.touchActRightTap;
    touchActRightDbl = snap.touchActRightDbl;
    touchActRightTpl = snap.touchActRightTpl;
    touchActRightHold = snap.touchActRightHold;
    currentEyeSkin = snap.currentEyeSkin;
    invalidateLlmPromptCache();
  };

  // ---- Apply mutations now that pre-validation has passed ----
  bool wifiChanged = false;
  if (in.has("ssid")) {
    // W19: preserve leading/trailing spaces in SSID
    String incomingSsid = in.arg("ssid");
    if (incomingSsid.length() > 0 && incomingSsid != "%SSID%" &&
        incomingSsid != wifiSSID) {
      wifiSSID = incomingSsid;
      wifiChanged = true;
    }
  }
  if (in.has("pass_clear") && in.arg("pass_clear") == "1") {
    if (wifiPassword.length() > 0) {
      wifiPassword = "";
      wifiChanged = true;
    }
  } else if (in.has("pass")) {
    // W19: preserve leading/trailing spaces (and space-only passwords)
    String incomingPass = in.arg("pass");
    if (incomingPass.length() > 0 && incomingPass != "%PASS%" &&
        !isMaskedSecret(incomingPass) && incomingPass != wifiPassword) {
      wifiPassword = incomingPass;
      wifiChanged = true;
    }
  }

  if (in.has("ap_pass")) {
    String nextApPass = in.arg("ap_pass");
    nextApPass.trim();
    if (nextApPass.length() > 0 && !isMaskedSecret(nextApPass)) {
      if (strcmp(apPasswordBuf, nextApPass.c_str()) != 0) {
        strncpy(apPasswordBuf, nextApPass.c_str(), sizeof(apPasswordBuf) - 1);
        apPasswordBuf[sizeof(apPasswordBuf) - 1] = 0;
        if (apMode)
          wifiChanged = true;
      }
    }
  }

  if (in.has("sttprovider"))
    sttProvider = normalizeSttProvider(in.arg("sttprovider"));
  if (in.has("sttlang"))
    sttLang = normalizeSttLang(in.arg("sttlang"));

  if (in.has("stturl"))
    sttEndpoint = sanitizeUrl(in.arg("stturl"), DEFAULT_STT_URL);
  if (in.has("sttkey_clear") && in.arg("sttkey_clear") == "1") {
    sttKey = "";
  } else if (in.has("sttkey") && in.arg("sttkey").length() > 0 &&
             !isMaskedSecret(in.arg("sttkey"))) {
    sttKey = sanitizeField(in.arg("sttkey"));
  }
  if (in.has("sttmodel")) {
    sttModel = sanitizeField(in.arg("sttmodel"), DEFAULT_STT_MODEL);
    if (sttModel == "saaras:v3") {
      Serial.printf("[MODEL] migrated %s -> %s\n", sttModel.c_str(),
                    DEFAULT_STT_MODEL);
      sttModel = DEFAULT_STT_MODEL;
    }
  }

  if (in.has("groqstturl"))
    groqSttEndpoint = sanitizeUrl(in.arg("groqstturl"), DEFAULT_GROQ_STT_URL);
  if (in.has("groqsttkey_clear") && in.arg("groqsttkey_clear") == "1") {
    groqSttKey = "";
  } else if (in.has("groqsttkey") && in.arg("groqsttkey").length() > 0 &&
             !isMaskedSecret(in.arg("groqsttkey"))) {
    groqSttKey = sanitizeField(in.arg("groqsttkey"));
  }
  if (in.has("groqsttmodel")) {
    groqSttModel =
        sanitizeField(in.arg("groqsttmodel"), DEFAULT_GROQ_STT_MODEL);
    if (groqSttModel == "distil-whisper-large-v3-en") {
      Serial.printf("[MODEL] migrated %s -> %s\n", groqSttModel.c_str(),
                    DEFAULT_GROQ_STT_MODEL);
      groqSttModel = DEFAULT_GROQ_STT_MODEL;
    }
  }

  if (in.has("replang")) {
    replyLang = sanitizeField(in.arg("replang"));
  }
  if (in.has("personality")) {
    String nextPersona = normalizePersonalityMode(in.arg("personality"));
    if (personalityMode != nextPersona) {
      clearConversationHistory();
    }
    personalityMode = nextPersona;
  }
  // W21: track any field that could not be applied or was auto-adjusted
  std::vector<String> saveWarnings;

  if (in.has("prompt")) {
    String p = in.arg("prompt");
    p.trim();
    if (p.length() > 1500)
      p = p.substring(0, 1500);
    if (personalityMode == "custom") {
      systemPrompt = (p.length() > 0) ? p : String(DEFAULT_PROMPT);
    } else {
      saveWarnings.push_back("System prompt ignored (only saved in custom personality mode)");
      Serial.println("[PORTAL] WARN: prompt ignored because personality is not custom");
    }
  }

  if (in.has("llmprovider")) {
    llmProvider = in.arg("llmprovider");
    llmProvider.trim();
    llmProvider.toLowerCase();
    if (llmProvider == "evon")
      llmProvider = "gnani";
    if (llmProvider != "gemini" && llmProvider != "groq" &&
        llmProvider != "openrouter" && llmProvider != "gnani")
      llmProvider = "gemini";
  }
  if (in.has("gnanithinking")) {
    String gt = in.arg("gnanithinking");
    gt.trim();
    gt.toLowerCase();
    gnaniThinking = (gt == "1" || gt == "true" || gt == "on");
  } else if (in.has("gnaniThinking")) {
    String gt = in.arg("gnaniThinking");
    gt.trim();
    gt.toLowerCase();
    gnaniThinking = (gt == "1" || gt == "true" || gt == "on");
  }
  if (in.has("llmurl"))
    llmEndpoint = sanitizeUrl(in.arg("llmurl"), DEFAULT_LLM_URL);
  if (in.has("llmkey_clear") && in.arg("llmkey_clear") == "1") {
    llmKey = "";
  } else if (in.has("llmkey") && in.arg("llmkey").length() > 0 &&
             !isMaskedSecret(in.arg("llmkey"))) {
    llmKey = sanitizeField(in.arg("llmkey"));
  }
  if (in.has("llmmodel")) {
    llmModel = sanitizeField(in.arg("llmmodel"), DEFAULT_LLM_MODEL);
    if (llmModel.startsWith("gemini-2.5-")) {
      Serial.printf("[GEMINI] migrated retired model %s -> %s\n",
                    llmModel.c_str(), DEFAULT_LLM_MODEL);
      llmModel = DEFAULT_LLM_MODEL;
    }
  }
  if (llmProvider == "gemini" &&
      llmEndpoint.indexOf("generativelanguage.googleapis.com") >= 0) {
    llmEndpoint = "https://generativelanguage.googleapis.com/v1beta/models/" +
                  llmModel + ":generateContent";
  }
  if (in.has("groqurl"))
    groqEndpoint = sanitizeUrl(in.arg("groqurl"), DEFAULT_GROQ_URL);
  if (in.has("groqkey_clear") && in.arg("groqkey_clear") == "1") {
    groqKey = "";
  } else if (in.has("groqkey") && in.arg("groqkey").length() > 0 &&
             !isMaskedSecret(in.arg("groqkey"))) {
    groqKey = sanitizeField(in.arg("groqkey"));
  }
  if (in.has("groqmodel"))
    groqModel = sanitizeField(in.arg("groqmodel"), DEFAULT_GROQ_MODEL);

  if (in.has("orurl"))
    openrouterEndpoint =
        sanitizeUrl(in.arg("orurl"), DEFAULT_OPENROUTER_URL);
  if (in.has("orkey_clear") && in.arg("orkey_clear") == "1") {
    openrouterKey = "";
  } else if (in.has("orkey") && in.arg("orkey").length() > 0 &&
             !isMaskedSecret(in.arg("orkey"))) {
    openrouterKey = sanitizeField(in.arg("orkey"));
  }
  if (in.has("ormodel")) {
    openrouterModel =
        sanitizeField(in.arg("ormodel"), DEFAULT_OPENROUTER_MODEL);
    if (openrouterModel == "meta/muse-ember-1.1:free") {
      Serial.printf("[MODEL] migrated %s -> %s\n", openrouterModel.c_str(),
                    DEFAULT_OPENROUTER_MODEL);
      openrouterModel = DEFAULT_OPENROUTER_MODEL;
    }
  }

  if (in.has("ttsprovider"))
    ttsProvider = normalizeTtsProvider(in.arg("ttsprovider"));
  if (in.has("ttsurl"))
    ttsEndpoint = sanitizeUrl(in.arg("ttsurl"), DEFAULT_TTS_URL);
  if (in.has("ttskey_clear") && in.arg("ttskey_clear") == "1") {
    ttsKey = "";
  } else if (in.has("ttskey") && in.arg("ttskey").length() > 0 &&
             !isMaskedSecret(in.arg("ttskey"))) {
    ttsKey = sanitizeField(in.arg("ttskey"));
  }
  if (in.has("ttsmodel"))
    ttsModel = sanitizeField(in.arg("ttsmodel"), DEFAULT_TTS_MODEL);
  if (in.has("ttsvoice"))
    ttsVoice = sanitizeField(in.arg("ttsvoice"), DEFAULT_TTS_VOICE);
  // W21: only adjust TTS voice when the user actually changed the TTS model
  if (ttsModel != snap.ttsModel) {
    if (ttsModel == "bulbul:v4-flash" && ttsVoice.indexOf('_') < 0) {
      Serial.printf("[MODEL] migrated %s voice %s -> shubh_enhi_ads\n",
                    ttsModel.c_str(), ttsVoice.c_str());
      ttsVoice = "shubh_enhi_ads";
      saveWarnings.push_back("TTS voice adjusted to shubh_enhi_ads for bulbul:v4-flash");
    } else if (ttsModel == "bulbul:v3" && ttsVoice.indexOf('_') >= 0) {
      Serial.printf("[MODEL] migrated %s voice %s -> priya\n",
                    ttsModel.c_str(), ttsVoice.c_str());
      ttsVoice = "priya";
      saveWarnings.push_back("TTS voice adjusted to priya for bulbul:v3");
    }
  }
  if (in.has("tts_pace")) {
    float sp = 0.0f;
    if (!parseStrictFloat(in.arg("tts_pace"), sp)) {
      saveWarnings.push_back("tts_pace invalid; kept current value");
      Serial.printf("[PORTAL] WARN: tts_pace invalid ('%s'), kept %.2f\n",
                    in.arg("tts_pace").c_str(), ttsPace);
    } else {
      float clamped = constrain(sp, 0.75f, 1.35f);
      if (clamped != sp) {
        saveWarnings.push_back("tts_pace clamped to " + String(clamped, 2));
        Serial.printf("[PORTAL] WARN: tts_pace %.2f clamped to %.2f\n", sp, clamped);
      }
      ttsPace = clamped;
    }
  }
  if (in.has("fishurl"))
    fishEndpoint = sanitizeUrl(in.arg("fishurl"), DEFAULT_FISH_TTS_URL);
  if (in.has("fishkey_clear") && in.arg("fishkey_clear") == "1") {
    fishKey = "";
  } else if (in.has("fishkey") && in.arg("fishkey").length() > 0 &&
             !isMaskedSecret(in.arg("fishkey"))) {
    fishKey = sanitizeField(in.arg("fishkey"));
  }
  if (in.has("gnaniApiKey_clear") && in.arg("gnaniApiKey_clear") == "1") {
    gnaniApiKey = "";
  } else if (in.has("gnaniApiKey") && in.arg("gnaniApiKey").length() > 0 &&
             !isMaskedSecret(in.arg("gnaniApiKey"))) {
    gnaniApiKey = sanitizeField(in.arg("gnaniApiKey"));
  }
  if (in.has("gnanivoice")) {
    String gv = sanitizeField(in.arg("gnanivoice"));
    gv.trim();
    if (!isValidGnaniVoice(gv)) {
      rollbackConfig();
      Serial.printf("[PORTAL] WARN: rejected invalid gnanivoice '%s'\n", gv.c_str());
      server.sendHeader("Connection", "close");
      server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
      server.send(400, "application/json",
                  "{\"ok\":false,\"reboot\":false,\"error\":\"Invalid Gnani voice\"}");
      return;
    }
    gnaniVoice = gv;
  }
  if (in.has("azureApiKey_clear") && in.arg("azureApiKey_clear") == "1") {
    azureApiKey = "";
  } else if (in.has("azureApiKey") && in.arg("azureApiKey").length() > 0 &&
             !isMaskedSecret(in.arg("azureApiKey"))) {
    azureApiKey = sanitizeField(in.arg("azureApiKey"));
  }
  if (in.has("azureregion")) {
    String ar = sanitizeField(in.arg("azureregion"));
    ar.trim();
    ar.toLowerCase();
    azureRegion = (ar.length() > 0) ? ar : String("centralindia");
  }
  if (in.has("azurevoice")) {
    String av = sanitizeField(in.arg("azurevoice"));
    av.trim();
    if (azureIsValidVoice(av)) {
      azureVoice = av;
    } else {
      saveWarnings.push_back("Invalid azurevoice; kept current value");
      Serial.printf("[PORTAL] WARN: rejected invalid azurevoice '%s'\n", av.c_str());
    }
  }
  if (in.has("fishmodel")) {
    fishModel = sanitizeField(in.arg("fishmodel"), DEFAULT_FISH_TTS_MODEL);
    if (fishModel == "s2.1-pro-free" || fishModel == "s1" ||
        fishModel == "speech-1.5") {
      Serial.printf("[MODEL] migrated %s -> %s\n", fishModel.c_str(),
                    DEFAULT_FISH_TTS_MODEL);
      fishModel = DEFAULT_FISH_TTS_MODEL;
    }
  }
  if (in.has("fishvoice")) {
    fishVoice = sanitizeField(in.arg("fishvoice"));
    if (fishVoice.equalsIgnoreCase("default")) {
      fishVoice = "";
    } else {
      int q = fishVoice.indexOf('?');
      if (q >= 0)
        fishVoice = fishVoice.substring(0, q);
      int sl = fishVoice.lastIndexOf('/');
      if (sl >= 0)
        fishVoice = fishVoice.substring(sl + 1);
      fishVoice.trim();
    }
  }
  if (in.has("geminittsurl"))
    geminiTtsEndpoint =
        sanitizeUrl(in.arg("geminittsurl"), DEFAULT_GEMINI_TTS_URL);
  if (in.has("geminittskey_clear") && in.arg("geminittskey_clear") == "1") {
    geminiTtsKey = "";
  } else if (in.has("geminittskey") && in.arg("geminittskey").length() > 0 &&
             !isMaskedSecret(in.arg("geminittskey"))) {
    geminiTtsKey = sanitizeField(in.arg("geminittskey"));
  }
  if (in.has("geminittsmodel"))
    geminiTtsModel =
        sanitizeField(in.arg("geminittsmodel"), DEFAULT_GEMINI_TTS_MODEL);
  if (in.has("geminittsvoice"))
    geminiTtsVoice =
        sanitizeField(in.arg("geminittsvoice"), DEFAULT_GEMINI_TTS_VOICE);
  if (in.has("orttsurl"))
    openrouterTtsEndpoint =
        sanitizeUrl(in.arg("orttsurl"), DEFAULT_OPENROUTER_TTS_URL);
  if (in.has("orttsmod")) {
    openrouterTtsModel =
        sanitizeField(in.arg("orttsmod"), DEFAULT_OPENROUTER_TTS_MODEL);
    if (openrouterTtsModel == "fish-audio/s2.1-pro-free:free") {
      Serial.printf("[MODEL] migrated %s -> fish-audio/s3-pro:free\n",
                    openrouterTtsModel.c_str());
      openrouterTtsModel = "fish-audio/s3-pro:free";
    }
  }
  if (in.has("orttsvox"))
    openrouterTtsVoice =
        sanitizeField(in.arg("orttsvox"), DEFAULT_OPENROUTER_TTS_VOICE);
  if (geminiTtsEndpoint.indexOf("generativelanguage.googleapis.com") >= 0 &&
      geminiTtsModel.length() > 0) {
    geminiTtsEndpoint =
        "https://generativelanguage.googleapis.com/v1beta/models/" +
        geminiTtsModel + ":generateContent";
  }

  // mDNS Hostname
  bool hostChanged = false;
  if (in.has("hostname")) {
    String newHost = sanitizeHostname(in.arg("hostname"));
    if (newHost.length() > 0 && newHost != mdnsHostname) {
      mdnsHostname = newHost;
      initMdns(WiFi.status() == WL_CONNECTED ? "STA" : "AP");
      hostChanged = true;
    }
  }

  // Chat History Turns Limit
  if (in.has("chat_hist")) {
    int ch = 0;
    if (parseStrictInt(in.arg("chat_hist"), ch) && ch >= 1 &&
        ch <= MAX_CHAT_HISTORY) {
      maxChatHistory = ch;
    }
  }

  // Face Tween Duration Ms
  if (in.has("face_tween")) {
    int ft = 0;
    if (!parseStrictInt(in.arg("face_tween"), ft)) {
      saveWarnings.push_back("face_tween invalid; kept current value");
      Serial.printf("[PORTAL] WARN: face_tween invalid ('%s'), kept %d\n",
                    in.arg("face_tween").c_str(), faceTweenMs.load());
    } else {
      int clamped = constrain(ft, 0, 1000);
      if (clamped != ft) {
        saveWarnings.push_back("face_tween clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: face_tween %d clamped to %d\n", ft, clamped);
      }
      faceTweenMs = clamped;
    }
  }

  if (in.has("vol")) {
    int v = 0;
    if (parseStrictInt(in.arg("vol"), v)) {
      speakerVolume = constrain(v, 0, 100);
    }
  }

  if (in.has("disp_bright")) {
    int b = 0;
    if (parseStrictInt(in.arg("disp_bright"), b)) {
      displayBrightness = constrain(b, 0, 100);
    }
  }
  if (in.has("idle_dim")) {
    idleDimEnabled = parsePortalBool(in.arg("idle_dim"));
    if (!idleDimEnabled) {
      setOledDim(false);
    }
  }
  if (in.has("reduced_motion")) {
    reducedMotionEnabled = parsePortalBool(in.arg("reduced_motion"));
  }
  if (in.has("night_mode")) {
    int nm = 0;
    if (parseStrictInt(in.arg("night_mode"), nm) && nm >= 0 && nm <= 2)
      nightMode = nm;
  }
  if (in.has("night_bright")) {
    int nb = 0;
    if (parseStrictInt(in.arg("night_bright"), nb)) {
      nightBrightness = constrain(nb, 0, 100);
    }
  }
  bool schedOrTzChanged = false;
  if (in.has("circ_en")) {
    circadianSleepEnabled = parsePortalBool(in.arg("circ_en"));
    schedOrTzChanged = true;
  }
  if (in.has("eco_sleep")) {
    ecoSleepEnabled = parsePortalBool(in.arg("eco_sleep"));
  }
  if (in.has("tz_min")) {
    int tz = 0;
    if (parseStrictInt(in.arg("tz_min"), tz) && tz >= -720 && tz <= 840 &&
        tz != tzOffsetMin) {
      tzOffsetMin = tz;
      // W31: apply timezone immediately without restarting SNTP if already synced
      applyConfiguredTimezone();
      if (!timeSynced.load(std::memory_order_acquire)) {
        startNtpAsync();
      }
      schedOrTzChanged = true;
    }
  }
  if (in.has("greet_en")) {
    greetingsEnabled = parsePortalBool(in.arg("greet_en"));
  }
  if (in.has("fest_en")) {
    festivalCameoEnabled = parsePortalBool(in.arg("fest_en"));
  } else if (in.has("xmas_en")) {
    festivalCameoEnabled = parsePortalBool(in.arg("xmas_en"));
  }
  if (in.has("bday")) {
    String raw = in.arg("bday");
    raw.trim();
    if (raw.length() == 0 || raw == "0") {
      birthdayMonth = 0;
      birthdayDay = 0;
      Serial.println("[CONFIG] Birthday cleared");
    } else {
      int dash = raw.indexOf('-');
      int bm = (dash > 0) ? raw.substring(0, dash).toInt() : 0;
      int bd = (dash > 0) ? raw.substring(dash + 1).toInt() : 0;
      if (festivalIsValidMonthDay(bm, bd)) {
        birthdayMonth = (uint8_t)bm;
        birthdayDay = (uint8_t)bd;
        Serial.printf("[CONFIG] Birthday saved %02d-%02d\n", bm, bd);
      }
    }
  } else if (in.has("bday_m") && in.has("bday_d")) {
    int bm = in.arg("bday_m").toInt();
    int bd = in.arg("bday_d").toInt();
    if (bm == 0 && bd == 0) {
      birthdayMonth = 0;
      birthdayDay = 0;
      Serial.println("[CONFIG] Birthday cleared");
    } else if (festivalIsValidMonthDay(bm, bd)) {
      birthdayMonth = (uint8_t)bm;
      birthdayDay = (uint8_t)bd;
      Serial.printf("[CONFIG] Birthday saved %02d-%02d\n", bm, bd);
    }
  }
  if (in.has("aqi_en")) {
    aqiAlertsEnabled = parsePortalBool(in.arg("aqi_en"));
  }
  if (in.has("hunger_en")) {
    hungerEnabled = parsePortalBool(in.arg("hunger_en"));
    if (!hungerEnabled && (isKiwiHungry() || isKiwiAngry())) {
      clearHungerState(true);
    }
  }
  if (in.has("ww_en")) {
    wakeWordEnabled = parsePortalBool(in.arg("ww_en"));
    wakeWordSetEnabled(wakeWordEnabled);
  }
  // P3: Apply ww_model BEFORE ww_cutoff; never preset global before switch succeeds
  bool wwModelChanged = false;
  if (in.has("ww_model")) {
    uint8_t prevModel = wakeWordGetModel();
    uint8_t mIdx = prevModel;
    if (wakeWordParseModelIndex(in.arg("ww_model"), mIdx)) {
      if (mIdx != prevModel) {
        if (!wakeWordSetModel(mIdx)) {
          rollbackConfig();
          wakeWordModel = wakeWordGetModel();
          Serial.printf("[PORTAL] Wake-word model switch to %u failed; rolled back and keeping %u\n",
                        (unsigned)mIdx, (unsigned)wakeWordModel);
          server.send(500, "application/json",
                      "{\"ok\":false,\"error\":\"Wake-word model switch failed\"}");
          return;
        }
        wwModelChanged = true;
        wakeWordModel = mIdx;
      } else {
        wakeWordModel = prevModel;
      }
    }
  }
  if (in.has("ww_cutoff")) {
    float c = 0.0f;
    if (!parseStrictFloat(in.arg("ww_cutoff"), c) || c < 0.10f || c > 0.99f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid ww_cutoff (expected 0.10..0.99)\"}");
      return;
    }
    bool explicitCutoff = (in.has("ww_cutoff_explicit") &&
                           in.arg("ww_cutoff_explicit") == "1");
    if (wwModelChanged && !explicitCutoff) {
      Serial.printf(
          "[PORTAL] Ignoring stale ww_cutoff=%.2f on model switch (keeping %.2f)\n",
          c, wakeWordCutoff);
    } else {
      wakeWordCutoff = c;
      wakeWordSetSensitivity(wakeWordCutoff);
      wakeWordPersistCutoff(wakeWordGetModel(), wakeWordCutoff);
    }
  }
  if (in.has("ww_gain")) {
    float g = 0.0f;
    if (!parseStrictFloat(in.arg("ww_gain"), g) || g < 0.5f || g > 20.0f) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid ww_gain (expected 0.5..20.0)\"}");
      return;
    }
    wakeWordGain = g;
    wakeWordSetGain(wakeWordGain);
  }
  if (in.has("ww_spike")) {
    wakeWordSpikeTrigger = parsePortalBool(in.arg("ww_spike"));
    wakeWordSetSpikeTrigger(wakeWordSpikeTrigger);
  }
  if (in.has("fup_q")) {
    followUpOnQuestion = parsePortalBool(in.arg("fup_q"));
  }
  // STT Adaptive Endpointer Parameters
  if (in.has("stt_trail_ms")) {
    int v = 0;
    if (!parseStrictInt(in.arg("stt_trail_ms"), v)) {
      saveWarnings.push_back("stt_trail_ms invalid; kept current value");
      Serial.printf("[PORTAL] WARN: stt_trail_ms invalid ('%s'), kept %d\n",
                    in.arg("stt_trail_ms").c_str(), sttTrailingMs);
    } else {
      int clamped = constrain(v, 100, 4000);
      if (clamped != v) {
        saveWarnings.push_back("stt_trail_ms clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: stt_trail_ms %d clamped to %d\n", v, clamped);
      }
      sttTrailingMs = clamped;
    }
  }
  if (in.has("stt_noise_k")) {
    float v = 0.0f;
    if (!parseStrictFloat(in.arg("stt_noise_k"), v)) {
      saveWarnings.push_back("stt_noise_k invalid; kept current value");
      Serial.printf("[PORTAL] WARN: stt_noise_k invalid ('%s'), kept %.2f\n",
                    in.arg("stt_noise_k").c_str(), sttNoiseK);
    } else {
      float clamped = constrain(v, 1.1f, 10.0f);
      if (clamped != v) {
        saveWarnings.push_back("stt_noise_k clamped to " + String(clamped, 2));
        Serial.printf("[PORTAL] WARN: stt_noise_k %.2f clamped to %.2f\n", v, clamped);
      }
      sttNoiseK = clamped;
    }
  }
  if (in.has("stt_rel_k")) {
    float v = 0.0f;
    if (!parseStrictFloat(in.arg("stt_rel_k"), v)) {
      saveWarnings.push_back("stt_rel_k invalid; kept current value");
      Serial.printf("[PORTAL] WARN: stt_rel_k invalid ('%s'), kept %.2f\n",
                    in.arg("stt_rel_k").c_str(), sttRelK);
    } else {
      float clamped = constrain(v, 0.0f, 1.0f);
      if (clamped != v) {
        saveWarnings.push_back("stt_rel_k clamped to " + String(clamped, 2));
        Serial.printf("[PORTAL] WARN: stt_rel_k %.2f clamped to %.2f\n", v, clamped);
      }
      sttRelK = clamped;
    }
  }
  if (in.has("stt_max_sil")) {
    int v = 0;
    if (!parseStrictInt(in.arg("stt_max_sil"), v)) {
      saveWarnings.push_back("stt_max_sil invalid; kept current value");
      Serial.printf("[PORTAL] WARN: stt_max_sil invalid ('%s'), kept %d\n",
                    in.arg("stt_max_sil").c_str(), sttMaxSilenceMs);
    } else {
      int clamped = constrain(v, 300, 6000);
      if (clamped != v) {
        saveWarnings.push_back("stt_max_sil clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: stt_max_sil %d clamped to %d\n", v, clamped);
      }
      sttMaxSilenceMs = clamped;
    }
  }
  if (in.has("micslot")) {
    int s = -1;
    parseStrictInt(in.arg("micslot"), s);
    if (s == 0 || s == 1) {
      setMicSlot(s, false, true);
      if (!in.has("micslot_lock"))
        setMicSlotLocked(true);
    } else if (!in.has("micslot_lock")) {
      setMicSlotLocked(false);
    }
  }
  if (in.has("micslot_lock")) {
    setMicSlotLocked(parsePortalBool(in.arg("micslot_lock")));
  }
  if (in.has("rgb_en")) {
    rgbLedEnabled = parsePortalBool(in.arg("rgb_en"));
    rgbLedSetEnabled(rgbLedEnabled);
  }
  if (in.has("rgb_bright")) {
    int bPct = 0;
    if (parseStrictInt(in.arg("rgb_bright"), bPct)) {
      bPct = constrain(bPct, 0, 100);
      rgbLedBrightness = (uint8_t)((bPct * 255) / 100);
      rgbLedSetBrightness(rgbLedBrightness);
    }
  }
  if (in.has("circ_start")) {
    int h = circadianSleepStart;
    int m = circadianSleepStartMin;
    if (parseScheduleTimeString(in.arg("circ_start"), h, m)) {
      circadianSleepStart = h;
      circadianSleepStartMin = m;
      schedOrTzChanged = true;
    }
  }
  if (in.has("circ_smin")) {
    int sm = 0;
    if (parseStrictInt(in.arg("circ_smin"), sm) && sm >= 0 && sm <= 59) {
      circadianSleepStartMin = sm;
      schedOrTzChanged = true;
    }
  }
  if (in.has("circ_end")) {
    int h = circadianSleepEnd;
    int m = circadianSleepEndMin;
    if (parseScheduleTimeString(in.arg("circ_end"), h, m)) {
      circadianSleepEnd = h;
      circadianSleepEndMin = m;
      schedOrTzChanged = true;
    }
  }
  if (in.has("circ_emin")) {
    int em = 0;
    if (parseStrictInt(in.arg("circ_emin"), em) && em >= 0 && em <= 59) {
      circadianSleepEndMin = em;
      schedOrTzChanged = true;
    }
  }
  if (in.has("boredom")) {
    boredomEnabled = parsePortalBool(in.arg("boredom"));
  }
  if (in.has("ser_logs")) {
    bool en = parsePortalBool(in.arg("ser_logs"));
    serialLogsEnabled.store(en, std::memory_order_relaxed);
    Preferences p;
    if (p.begin("myrobot", false)) {
      p.putBool("ser_logs", en);
      p.end();
    }
    if (en) {
      Serial.println("[PORTAL] Serial logs ENABLED via save");
    }
  }
  if (in.has("boredom_mins")) {
    int bm = 0;
    if (!parseStrictInt(in.arg("boredom_mins"), bm)) {
      saveWarnings.push_back("boredom_mins invalid; kept current value");
      Serial.printf("[PORTAL] WARN: boredom_mins invalid ('%s'), kept %d\n",
                    in.arg("boredom_mins").c_str(), boredomMinutes);
    } else {
      int clamped = constrain(bm, 1, 60);
      if (clamped != bm) {
        saveWarnings.push_back("boredom_mins clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: boredom_mins %d clamped to %d\n", bm, clamped);
      }
      boredomMinutes = clamped;
      resetBoredomInterval();
    }
  }

  if (in.has("tch_deb")) {
    int td = 0;
    if (!parseStrictInt(in.arg("tch_deb"), td)) {
      saveWarnings.push_back("tch_deb invalid; kept current value");
      Serial.printf("[PORTAL] WARN: tch_deb invalid ('%s'), kept %d\n",
                    in.arg("tch_deb").c_str(), touchDebounceMs);
    } else {
      int clamped = constrain(td, (int)TOUCH_DEBOUNCE,
                              (int)TOUCH_DEBOUNCE_MAX_MS);
      if (clamped != td) {
        saveWarnings.push_back("tch_deb clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: tch_deb %d clamped to %d\n", td, clamped);
      }
      touchDebounceMs = clamped;
    }
  }
  if (in.has("tch_deb_l")) {
    int td = 0;
    if (!parseStrictInt(in.arg("tch_deb_l"), td)) {
      saveWarnings.push_back("tch_deb_l invalid; kept current value");
      Serial.printf("[PORTAL] WARN: tch_deb_l invalid ('%s'), kept %d\n",
                    in.arg("tch_deb_l").c_str(), touchLeftDebounceMs);
    } else {
      int clamped = constrain(td, (int)TOUCH_DEBOUNCE,
                              (int)TOUCH_DEBOUNCE_MAX_MS);
      if (clamped != td) {
        saveWarnings.push_back("tch_deb_l clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: tch_deb_l %d clamped to %d\n", td, clamped);
      }
      touchLeftDebounceMs = clamped;
    }
  }
  if (in.has("tch_deb_r")) {
    int td = 0;
    if (!parseStrictInt(in.arg("tch_deb_r"), td)) {
      saveWarnings.push_back("tch_deb_r invalid; kept current value");
      Serial.printf("[PORTAL] WARN: tch_deb_r invalid ('%s'), kept %d\n",
                    in.arg("tch_deb_r").c_str(), touchRightDebounceMs);
    } else {
      int clamped = constrain(td, (int)TOUCH_DEBOUNCE,
                              (int)TOUCH_DEBOUNCE_MAX_MS);
      if (clamped != td) {
        saveWarnings.push_back("tch_deb_r clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: tch_deb_r %d clamped to %d\n", td, clamped);
      }
      touchRightDebounceMs = clamped;
    }
  }
  if (in.has("tch_en_l")) {
    touchLeftEnabled = parsePortalBool(in.arg("tch_en_l"));
  }
  if (in.has("tch_en_r")) {
    touchRightEnabled = parsePortalBool(in.arg("tch_en_r"));
  }
  if (in.has("tch_en_c") && !parsePortalBool(in.arg("tch_en_c"))) {
    saveWarnings.push_back("Centre sensor cannot be disabled (required for wake/power-off)");
    Serial.println("[PORTAL] WARN: Refused disabling centre touch sensor (wake safety)");
    touchTopEnabled = true;
  }
  if (in.has("tap_win")) {
    int tw = 0;
    if (!parseStrictInt(in.arg("tap_win"), tw)) {
      saveWarnings.push_back("tap_win invalid; kept current value");
      Serial.printf("[PORTAL] WARN: tap_win invalid ('%s'), kept %d\n",
                    in.arg("tap_win").c_str(), touchDoubleTapWindowMs);
    } else {
      int clamped = constrain(tw, (int)TOUCH_DOUBLE_TAP_MIN_MS,
                              (int)TOUCH_DOUBLE_TAP_MAX_MS);
      if (clamped != tw) {
        saveWarnings.push_back("tap_win clamped to " + String(clamped));
        Serial.printf("[PORTAL] WARN: tap_win %d clamped to %d\n", tw, clamped);
      }
      touchDoubleTapWindowMs = clamped;
    }
  }
  if (in.has("tch_snd")) {
    touchFeedbackSound = parsePortalBool(in.arg("tch_snd"));
  }

  if (in.has("act_top_tap"))
    touchActTopTap =
        parseTouchAction(in.arg("act_top_tap"), TOUCH_ACT_PET);
  if (in.has("act_top_dbl"))
    touchActTopDbl =
        parseTouchAction(in.arg("act_top_dbl"), TOUCH_ACT_CLOCK);
  if (in.has("act_top_tpl"))
    touchActTopTpl =
        parseTouchAction(in.arg("act_top_tpl"), TOUCH_ACT_CYCLE_SKIN);
  if (in.has("act_top_hld"))
    touchActTopHold =
        parseTouchAction(in.arg("act_top_hld"), TOUCH_ACT_LISTEN);
  if (in.has("act_left_tap"))
    touchActLeftTap =
        parseTouchAction(in.arg("act_left_tap"), TOUCH_ACT_VOL_DOWN);
  if (in.has("act_left_dbl"))
    touchActLeftDbl =
        parseTouchAction(in.arg("act_left_dbl"), TOUCH_ACT_NONE);
  if (in.has("act_left_tpl"))
    touchActLeftTpl =
        parseTouchAction(in.arg("act_left_tpl"), TOUCH_ACT_NONE);
  if (in.has("act_left_hld"))
    touchActLeftHold =
        parseTouchAction(in.arg("act_left_hld"), TOUCH_ACT_VOL_DOWN);
  if (in.has("act_right_tap"))
    touchActRightTap =
        parseTouchAction(in.arg("act_right_tap"), TOUCH_ACT_VOL_UP);
  if (in.has("act_right_dbl"))
    touchActRightDbl =
        parseTouchAction(in.arg("act_right_dbl"), TOUCH_ACT_NONE);
  if (in.has("act_right_tpl"))
    touchActRightTpl =
        parseTouchAction(in.arg("act_right_tpl"), TOUCH_ACT_NONE);
  if (in.has("act_right_hld"))
    touchActRightHold =
        parseTouchAction(in.arg("act_right_hld"), TOUCH_ACT_VOL_UP);

  if (in.has("skin")) {
    EyeSkin nextSkin = SKIN_KIWI;
    if (!tryParseEyeSkinArg(in.arg("skin"), nextSkin)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid eye skin name\"}");
      return;
    }
    currentEyeSkin = nextSkin;
  }

  bool memoryTouched = false;
  bool memoryOk = true;
  if (in.has("mem_name")) {
    String nm = in.arg("mem_name");
    nm.trim();
    if (isSafeMemoryString(nm, 40)) {
      setOwnerNameNoSave(nm);
      memoryTouched = true;
    } else {
      saveWarnings.push_back("Owner name ignored (invalid or exceeds 40 bytes)");
      Serial.printf("[SAVE] WARN: mem_name rejected (len=%u)\n", (unsigned)nm.length());
    }
  }
  if (in.has("mem_friends")) {
    String fr = in.arg("mem_friends");
    fr.trim();
    if (isSafeMemoryString(fr, 300)) {
      setFriendsFamilyNoSave(fr);
      memoryTouched = true;
    } else {
      saveWarnings.push_back("Friends/family ignored (invalid or exceeds 300 bytes)");
      Serial.printf("[SAVE] WARN: mem_friends rejected (len=%u)\n", (unsigned)fr.length());
    }
  }

  int factCount = kiwiMemory.memoryCount;
  bool factsPresent = (!in.jsonMode && in.has("facts_present")) ||
                      (in.jsonMode && in.jsonHasFacts);
  if (factsPresent) {
    String parsedFacts[MAX_PERSISTENT_MEMORIES];
    factCount = 0;
    int droppedFacts = 0;
    if (in.jsonMode) {
      for (size_t i = 0;
           i < in.jsonFacts.size() && factCount < MAX_PERSISTENT_MEMORIES;
           i++) {
        String f = in.jsonFacts[i];
        f.trim();
        if (f.length() > 0) {
          if (isSafeMemoryString(f, 160))
            parsedFacts[factCount++] = f;
          else
            droppedFacts++;
        }
      }
    } else {
      for (int i = 0; i < server.args() && factCount < MAX_PERSISTENT_MEMORIES;
           i++) {
        if (server.argName(i) == "facts[]") {
          String f = server.arg(i);
          f.trim();
          if (f.length() > 0) {
            if (isSafeMemoryString(f, 160))
              parsedFacts[factCount++] = f;
            else
              droppedFacts++;
          }
        }
      }
    }
    if (droppedFacts > 0) {
      saveWarnings.push_back("Ignored " + String(droppedFacts) + " invalid memory fact(s)");
      Serial.printf("[SAVE] WARN: dropped %d invalid memory fact(s)\n", droppedFacts);
    }
    if (!syncMemoryFacts(parsedFacts, factCount))
      memoryOk = false;
    memoryTouched = false; // already saved via syncMemoryFacts
  } else if (memoryTouched) {
    if (!saveMemory())
      memoryOk = false;
  }

  if (in.has("new_mem")) {
    String nmFact = in.arg("new_mem");
    nmFact.trim();
    if (nmFact.length() > 0) {
      if (isSafeMemoryString(nmFact, 160)) {
        if (!factsPresent || factCount < MAX_PERSISTENT_MEMORIES) {
          if (addMemoryFactNoSave(nmFact, true)) {
            if (!saveMemory())
              memoryOk = false;
          }
        } else {
          saveWarnings.push_back("New memory fact skipped (16-fact limit reached)");
          Serial.println("[SAVE] Skipped new_mem append: 16-fact capacity already filled by facts[]");
        }
      } else {
        saveWarnings.push_back("New memory fact ignored (invalid or exceeds 160 bytes)");
        Serial.printf("[SAVE] WARN: new_mem rejected (len=%u)\n", (unsigned)nmFact.length());
      }
    }
  }

  if (in.has("wthr_city") || in.has("wthr_lat") || in.has("wthr_lon")) {
    if (weatherStateLock(150)) {
      bool coordsChanged = false;
      if (in.has("wthr_city"))
        weatherCity = in.arg("wthr_city");
      if (in.has("wthr_lat")) {
        String nl = in.arg("wthr_lat");
        nl.trim();
        if (nl != weatherLat) {
          weatherLat = nl;
          coordsChanged = true;
        }
      }
      if (in.has("wthr_lon")) {
        String nlon = in.arg("wthr_lon");
        nlon.trim();
        if (nlon != weatherLon) {
          weatherLon = nlon;
          coordsChanged = true;
        }
      }
      weatherCity.trim();
      weatherStateUnlock();
      if (coordsChanged) {
        invalidateWeatherCache();
        invalidateAqiCache();
      }
    } else {
      saveWarnings.push_back("Weather settings ignored (display lock busy)");
      Serial.println("[PORTAL] WARN: weather settings ignored (lock timeout)");
    }
  }

  if (in.has("music_url")) {
    String mu = in.arg("music_url");
    mu.trim();
    if (mu.length() == 0) {
      musicBridgeUrl = "";
    } else if (isValidEndpointUrl(mu, true, true)) {
      musicBridgeUrl = mu;
    } else {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid music bridge URL (https:// or local/private http:// only)\"}");
      return;
    }
  }

  // W19: do NOT trim Wi-Fi SSID or password so leading/trailing spaces are preserved
  if (wifiChanged && wifiSSID.length() > 0) {
    addOrUpdateSavedWifi(wifiSSID, wifiPassword);
  }
  replyLang.trim();
  sttEndpoint.trim();
  sttKey.trim();
  sttModel.trim();
  groqSttEndpoint.trim();
  groqSttKey.trim();
  groqSttModel.trim();
  llmEndpoint.trim();
  llmKey.trim();
  llmModel.trim();
  groqEndpoint.trim();
  groqKey.trim();
  groqModel.trim();
  openrouterEndpoint.trim();
  openrouterKey.trim();
  openrouterModel.trim();
  ttsEndpoint.trim();
  ttsKey.trim();
  ttsModel.trim();
  ttsVoice.trim();
  fishEndpoint.trim();
  fishKey.trim();
  gnaniApiKey.trim();
  gnaniVoice.trim();
  azureApiKey.trim();
  azureRegion.trim();
  azureVoice.trim();
  fishModel.trim();
  fishVoice.trim();
  geminiTtsEndpoint.trim();
  geminiTtsKey.trim();
  geminiTtsModel.trim();
  geminiTtsVoice.trim();
  openrouterTtsEndpoint.trim();
  openrouterTtsModel.trim();
  openrouterTtsVoice.trim();

  const uint32_t crcAfterSave = getCurrentConfigCrc();
  bool cfgOk = true;
  if (crcAfterSave == crcBeforeSave && !wifiChanged && !hostChanged &&
      !schedOrTzChanged) {
    Serial.println("[PORTAL] Save skipped, no changes");
  } else {
    cfgOk = saveConfigImmediate();
  }
  if (schedOrTzChanged) {
    onCircadianScheduleChanged();
  } else {
    updateDisplayBrightnessMode();
  }
  invalidateStatusCache();

  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Pragma", "no-cache");
  server.sendHeader("Expires", "0");

  if (!cfgOk || !memoryOk) {
    if (!cfgOk) {
      rollbackConfig();
      Serial.println("[PORTAL] NVS save failed; rolled back RAM configuration");
    }
    server.send(507, "application/json",
                "{\"ok\":false,\"reboot\":false,\"error\":\"NVS storage full or write failed\"}");
    return;
  }

  clearDeadLlmModels();
  clearDeadTtsModels();
  clearTtsProviderCooldowns();
  String warningsJson = "";
  if (!saveWarnings.empty()) {
    warningsJson = ",\"warnings\":[";
    for (size_t wi = 0; wi < saveWarnings.size(); wi++) {
      if (wi > 0)
        warningsJson += ",";
      warningsJson += "\"" + escJson(saveWarnings[wi]) + "\"";
    }
    warningsJson += "]";
  }
  if (wifiChanged || hostChanged) {
    server.send(
        200, "application/json",
        "{\"ok\":true,\"reboot\":true,\"message\":\"Network configuration "
        "updated! Kiwi is restarting to apply changes...\"" +
            warningsJson + "}");
    Serial.println("[PORTAL] Network credentials changed. Restarting Kiwi to "
                   "apply changes...");
    delay(1000);
    ESP.restart();
  } else {
    if (llmProvider != snap.llmProvider) {
      invalidateLlmPromptCache();
      closeIdleGeminiTls();
      prewarmVoiceTlsSequentialAsync();
    }
    if (ttsProvider != snap.ttsProvider) {
      closeIdleTtsTls();
      prewarmSelectedTtsTlsAsync();
    }
    if (sttProvider != snap.sttProvider) {
      closeIdleSttTls();
      if (sttProvider == "gnani") {
        prewarmSttTlsAsync();
      }
    }
    String msg = saveWarnings.empty()
                     ? "Settings saved and applied live!"
                     : "Saved with warnings — some fields were skipped or adjusted.";
    server.send(200, "application/json",
                "{\"ok\":true,\"reboot\":false,\"message\":\"" + msg + "\"" +
                    warningsJson + "}");
  }
}

void handleRemoveSavedWifi() {
  if (!verifyPortalWriteRequest()) {
    return;
  }
  int idx = server.hasArg("idx") ? server.arg("idx").toInt() : -1;
  bool removedActive = (idx == 0);
  if (idx >= 0 && idx < wifiSavedCount && wifiSsidList[idx] == wifiSSID) {
    removedActive = true;
  }
  bool ok = removeSavedWifi(idx);
  invalidateStatusCache();
  String j = "{\"ok\":";
  j += ok ? "true" : "false";
  if (ok && removedActive) {
    j += ",\"reconnectNeeded\":true,\"warning\":\"";
    j += (wifiSavedCount > 0)
             ? "Active Wi-Fi removed; restart Kiwi to connect to the next saved network."
             : "Active Wi-Fi removed; restart Kiwi to start AP setup fallback.";
    j += "\"";
  }
  j += ",\"saved\":[";
  for (int i = 0; i < wifiSavedCount; i++) {
    if (i > 0) j += ",";
    j += "\"" + escJson(wifiSsidList[i]) + "\"";
  }
  j += "]}";
  server.send(ok ? 200 : 400, "application/json", j);
}
