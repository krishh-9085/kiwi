#include "ai/shared/AiService.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "ai/llm/AiChatHistory.h"
#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "face/core/FaceDisplay.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/EmailService.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include "web/server/WebPortalApiInternal.h"
#include <WebServer.h>
#include <WiFi.h>
#include <vector>

namespace {
struct SaveKv {
  String key;
  String val;
};

static bool isSafeMemoryString(const String &s, size_t maxBytes) {
  if (s.length() > maxBytes)
    return false;
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c >= 0x7F)
      return false;
  }
  String low = s;
  low.toLowerCase();
  return low.indexOf("[mem:") < 0 && low.indexOf("[followup:") < 0 &&
         low.indexOf("[action:") < 0;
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
      else if (esc == 'n')
        out += '\n';
      else if (esc == 'r')
        out += '\r';
      else if (esc == 't')
        out += '\t';
      else
        return false;
    } else if ((unsigned char)c < 0x20) {
      return false;
    } else {
      out += c;
    }
  }
  return false;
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
      kvs.push_back({key, val});
    } else if (body[i] == '[') {
      i++;
      skipJsonWs(body, i);
      if (key == "facts")
        hasFacts = true;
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
      kvs.push_back({key, "1"});
    } else if (body[i] == 'f' && body.substring(i, i + 5) == "false") {
      i += 5;
      kvs.push_back({key, "0"});
    } else if (body[i] == 'n' && body.substring(i, i + 4) == "null") {
      i += 4;
      kvs.push_back({key, ""});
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
      if (!sawDigit)
        return false;
      kvs.push_back({key, body.substring(start, i)});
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
  if (server.hasHeader("Content-Length") &&
      server.header("Content-Length").toInt() > 8192) {
    server.send(413, "application/json",
                "{\"ok\":false,\"error\":\"Payload exceeds 8192 byte limit\"}");
    return;
  }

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

  bool wifiChanged = false;
  if (in.has("ssid")) {
    String incomingSsid = in.arg("ssid");
    incomingSsid.trim();
    if (incomingSsid.length() > 32) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"SSID exceeds 32 bytes\"}");
      return;
    }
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
    String incomingPass = in.arg("pass");
    incomingPass.trim();
    if (incomingPass.length() > 63) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Wi-Fi password exceeds 63 characters\"}");
      return;
    }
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
      if (nextApPass.length() < 8 || nextApPass.length() > 31) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"AP password must be 8..31 characters\"}");
        return;
      }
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
  if (in.has("prompt")) {
    String p = in.arg("prompt");
    p.trim();
    if (p.length() > 1500)
      p = p.substring(0, 1500);
    if (personalityMode == "custom") {
      systemPrompt = (p.length() > 0) ? p : String(DEFAULT_PROMPT);
    }
  }

  if (in.has("llmprovider")) {
    llmProvider = in.arg("llmprovider");
    llmProvider.trim();
    llmProvider.toLowerCase();
    if (llmProvider != "gemini" && llmProvider != "groq" &&
        llmProvider != "openrouter")
      llmProvider = "groq";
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
  if (ttsModel == "bulbul:v4-flash" && ttsVoice.indexOf('_') < 0) {
    Serial.printf("[MODEL] migrated %s voice %s -> shubh_enhi_ads\n",
                  ttsModel.c_str(), ttsVoice.c_str());
    ttsVoice = "shubh_enhi_ads";
  } else if (ttsModel == "bulbul:v3" && ttsVoice.indexOf('_') >= 0) {
    Serial.printf("[MODEL] migrated %s voice %s -> priya\n",
                  ttsModel.c_str(), ttsVoice.c_str());
    ttsVoice = "priya";
  }
  if (in.has("tts_pace")) {
    float sp = in.arg("tts_pace").toFloat();
    if (sp >= 0.50f && sp <= 2.00f) {
      ttsPace = constrain(sp, 0.75f, 1.35f);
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
    if (parseStrictInt(in.arg("face_tween"), ft) && ft >= 0 && ft <= 1000) {
      faceTweenMs = ft;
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
      startNtpAsync();
      ntpNeedsRefresh = true;
      schedOrTzChanged = true;
    }
  }
  if (in.has("greet_en")) {
    greetingsEnabled = parsePortalBool(in.arg("greet_en"));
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
          wakeWordModel = wakeWordGetModel();
          Serial.printf("[PORTAL] Wake-word model switch to %u failed; keeping %u\n",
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
    if (parseStrictInt(in.arg("stt_trail_ms"), v) && v >= 100 && v <= 4000)
      sttTrailingMs = v;
  }
  if (in.has("stt_noise_k")) {
    float v = in.arg("stt_noise_k").toFloat();
    if (v >= 1.1f && v <= 10.0f)
      sttNoiseK = v;
  }
  if (in.has("stt_rel_k")) {
    float v = in.arg("stt_rel_k").toFloat();
    if (v >= 0.0f && v <= 1.0f)
      sttRelK = v;
  }
  if (in.has("stt_max_sil")) {
    int v = 0;
    if (parseStrictInt(in.arg("stt_max_sil"), v) && v >= 300 && v <= 6000)
      sttMaxSilenceMs = v;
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
  if (in.has("boredom_mins")) {
    int bm = 0;
    if (parseStrictInt(in.arg("boredom_mins"), bm) && bm >= 1 && bm <= 60) {
      boredomMinutes = bm;
      resetBoredomInterval();
    }
  }

  if (in.has("tch_deb")) {
    int td = 0;
    if (parseStrictInt(in.arg("tch_deb"), td) &&
        td >= (int)TOUCH_TOP_MIN_DEBOUNCE_MS &&
        td <= (int)TOUCH_DEBOUNCE_MAX_MS) {
      touchDebounceMs = td;
    }
  }
  if (in.has("tap_win")) {
    int tw = 0;
    if (parseStrictInt(in.arg("tap_win"), tw) &&
        tw >= (int)TOUCH_DOUBLE_TAP_MIN_MS &&
        tw <= (int)TOUCH_DOUBLE_TAP_MAX_MS) {
      touchDoubleTapWindowMs = tw;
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
    }
  }
  if (in.has("mem_friends")) {
    String fr = in.arg("mem_friends");
    fr.trim();
    if (isSafeMemoryString(fr, 300)) {
      setFriendsFamilyNoSave(fr);
      memoryTouched = true;
    }
  }

  int factCount = kiwiMemory.memoryCount;
  bool factsPresent = (!in.jsonMode && in.has("facts_present")) ||
                      (in.jsonMode && in.jsonHasFacts);
  if (factsPresent) {
    String parsedFacts[MAX_PERSISTENT_MEMORIES];
    factCount = 0;
    if (in.jsonMode) {
      for (size_t i = 0;
           i < in.jsonFacts.size() && factCount < MAX_PERSISTENT_MEMORIES;
           i++) {
        String f = in.jsonFacts[i];
        f.trim();
        if (f.length() > 0 && isSafeMemoryString(f, 160))
          parsedFacts[factCount++] = f;
      }
    } else {
      for (int i = 0; i < server.args() && factCount < MAX_PERSISTENT_MEMORIES;
           i++) {
        if (server.argName(i) == "facts[]") {
          String f = server.arg(i);
          f.trim();
          if (f.length() > 0 && isSafeMemoryString(f, 160))
            parsedFacts[factCount++] = f;
        }
      }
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
    if (nmFact.length() > 0 && isSafeMemoryString(nmFact, 160)) {
      if (!factsPresent || factCount < MAX_PERSISTENT_MEMORIES) {
        if (addMemoryFactNoSave(nmFact, true)) {
          if (!saveMemory())
            memoryOk = false;
        }
      } else {
        Serial.println("[SAVE] Skipped new_mem append: 16-fact capacity already filled by facts[]");
      }
    }
  }

  if (in.has("wthr_city") || in.has("wthr_lat") || in.has("wthr_lon")) {
    DisplayLockGuard lock(150);
    if (lock.locked()) {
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
      if (coordsChanged) {
        lastWeatherFetchAt = 0;
      }
    }
  }

  bool mailCredsChanged = false;
  if (in.has("mail_url")) {
    String rawUrl = in.arg("mail_url");
    rawUrl.trim();
    String nextUrl = rawUrl.length() ? sanitizeEmailBridgeUrl(rawUrl) : String("");
    if (rawUrl.length() > 0 && nextUrl.length() == 0) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Invalid Gmail Bridge URL (expected https://... or Deployment ID)\"}");
      return;
    }
    if (nextUrl != emailBridgeUrl) {
      emailBridgeUrl = nextUrl;
      mailCredsChanged = true;
    }
  }
  if (in.has("mail_tok")) {
    String tokArg = in.arg("mail_tok");
    tokArg.trim();
    if (tokArg.length() > 0 && !isMaskedSecret(tokArg)) {
      if (tokArg != emailBridgeToken) {
        emailBridgeToken = tokArg;
        mailCredsChanged = true;
      }
    }
  }
  if (in.has("mail_tok_clear") && parsePortalBool(in.arg("mail_tok_clear"))) {
    emailBridgeToken = "";
    mailCredsChanged = true;
  }
  if (in.has("mail_alrt")) {
    emailAlertsEnabled = parsePortalBool(in.arg("mail_alrt"));
  }
  if (in.has("mail_spk")) {
    emailReadAloud = parsePortalBool(in.arg("mail_spk"));
  }
  if (in.has("mail_mins")) {
    int m = 0;
    if (parseStrictInt(in.arg("mail_mins"), m) && m >= 1 && m <= 30) {
      emailPollMinutes = m;
    }
  }
  if (mailCredsChanged) {
    resetEmailPollBaseline();
  }
  if (in.has("music_url")) {
    String mu = in.arg("music_url");
    mu.trim();
    if (mu.length() == 0 || mu.startsWith("http://") || mu.startsWith("https://")) {
      musicBridgeUrl = mu;
    } else {
      musicBridgeUrl = "http://" + mu;
    }
  }

  wifiSSID.trim();
  wifiPassword.trim();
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
  fishModel.trim();
  fishVoice.trim();
  geminiTtsEndpoint.trim();
  geminiTtsKey.trim();
  geminiTtsModel.trim();
  geminiTtsVoice.trim();
  openrouterTtsEndpoint.trim();
  openrouterTtsModel.trim();
  openrouterTtsVoice.trim();

  bool cfgOk = saveConfigImmediate();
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
    server.send(507, "application/json",
                "{\"ok\":false,\"reboot\":false,\"error\":\"NVS storage full or write failed\"}");
    return;
  }

  clearDeadLlmModels();
  clearDeadTtsModels();
  if (wifiChanged || hostChanged) {
    server.send(
        200, "application/json",
        "{\"ok\":true,\"reboot\":true,\"message\":\"Network configuration "
        "updated! Kiwi is restarting to apply changes...\"}");
    Serial.println("[PORTAL] Network credentials changed. Restarting Kiwi to "
                   "apply changes...");
    delay(1000);
    ESP.restart();
  } else {
    server.send(200, "application/json",
                "{\"ok\":true,\"reboot\":false,\"message\":\"Settings saved "
                "and applied live!\"}");
  }
}

void handleRemoveSavedWifi() {
  if (!verifyPortalWriteRequest()) {
    return;
  }
  int idx = server.hasArg("idx") ? server.arg("idx").toInt() : -1;
  bool ok = removeSavedWifi(idx);
  invalidateStatusCache();
  String j = "{\"ok\":";
  j += ok ? "true" : "false";
  j += ",\"saved\":[";
  for (int i = 0; i < wifiSavedCount; i++) {
    if (i > 0) j += ",";
    j += "\"" + escJson(wifiSsidList[i]) + "\"";
  }
  j += "]}";
  server.send(ok ? 200 : 400, "application/json", j);
}
