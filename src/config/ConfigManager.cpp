#include "config/ConfigManager.h"
#include "ai/AiChatHistory.h"
#include "config/AppConfig.h"
#include "hardware/AudioEngine.h"
#include "hardware/RgbLed.h"
#include "web/WebPortal.h"
#include <Preferences.h>
#include <WiFi.h>
#include <esp_rom_crc.h>

static Preferences prefs;
static bool configDirty = false;
static uint32_t configDirtyAt = 0;
static const uint32_t CONFIG_DEBOUNCE_MS = 2500; // 2.5 seconds of idle debounce

static uint32_t crcFeedStr(uint32_t crc, const String &s) {
  uint32_t len = (uint32_t)s.length();
  crc = esp_rom_crc32_le(crc, (const uint8_t *)&len, sizeof(len));
  if (len > 0)
    crc = esp_rom_crc32_le(crc, (const uint8_t *)s.c_str(), len);
  return crc;
}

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
  crc = crcFeedStr(crc, ttsProvider);
  crc = crcFeedStr(crc, ttsEndpoint);
  crc = crcFeedStr(crc, ttsModel);
  crc = crcFeedStr(crc, ttsVoice);
  crc = crcFeedStr(crc, ttsKey);
  crc = crcFeedStr(crc, fishEndpoint);
  crc = crcFeedStr(crc, fishModel);
  crc = crcFeedStr(crc, fishVoice);
  crc = crcFeedStr(crc, fishKey);
  crc = crcFeedStr(crc, geminiTtsEndpoint);
  crc = crcFeedStr(crc, geminiTtsModel);
  crc = crcFeedStr(crc, geminiTtsVoice);
  crc = crcFeedStr(crc, geminiTtsKey);
  crc = crcFeedStr(crc, replyLang);
  crc = crcFeedStr(crc, weatherCity);
  crc = crcFeedStr(crc, weatherLat);
  crc = crcFeedStr(crc, weatherLon);
  crc = crcFeedStr(crc, mdnsHostname);
  crc = crcFeedStr(crc, String(apPasswordBuf));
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
      (int32_t)currentEyeSkin.load(),
      touchDebounceMs,
      (int32_t)touchActTopTap,
      (int32_t)touchActTopDbl,
      (int32_t)touchActTopTpl,
      (int32_t)touchActTopHold,
      faceTweenMs.load(),
      maxChatHistory,
      sttTrailingMs,
      sttMaxSilenceMs};
  crc = esp_rom_crc32_le(crc, (const uint8_t *)ints, sizeof(ints));
  uint8_t flags[] = {(uint8_t)circadianSleepEnabled,
                     (uint8_t)idleDimEnabled,
                     (uint8_t)ecoSleepEnabled,
                     (uint8_t)greetingsEnabled,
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
                     (uint8_t)reducedMotionEnabled.load()};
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

  if (s == "groq" || s == "sarvam")

    return s;

  return "sarvam";
}

String normalizeTtsProvider(const String &v) {

  String s = v;

  s.trim();

  s.toLowerCase();

  if (s == "sarvam" || s == "fish" || s == "fishaudio" || s == "gemini" ||
      s == "google") {
    if (s == "fishaudio")
      return "fish";
    if (s == "google")
      return "gemini";
    return s;
  }

  return "sarvam";
}

String sanitizeUrl(const String &val, const char *defaultUrl) {

  String s = val;

  s.trim();

  if (s.length() == 0 || s.startsWith("%") ||
      (!s.startsWith("http://") && !s.startsWith("https://"))) {

    return String(defaultUrl);
  }

  return s;
}

// Gemini model sanitizer � rejects clearly hallucinated/empty model names
// Accepts any model starting with "gemini-" or known aliases (learnlm, gemma,
// etc.)
static String sanitizeGeminiModel(const String &val, const char *defaultVal) {
  String s = val;
  s.trim();
  if (s.length() == 0)
    return String(defaultVal);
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

void loadConfig() {

  prefs.begin("myrobot", true);

  wifiSSID = sanitizeField(prefs.getString("ssid", ""));

  wifiPassword = sanitizeField(prefs.getString("pass", ""));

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
    String s = sanitizeField(prefs.getString(kS, ""));
    String p = sanitizeField(prefs.getString(kP, ""));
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
      normalizeSttLang(sanitizeField(prefs.getString("sttlang", "hi"), "auto"));

  sttEndpoint =
      sanitizeUrl(prefs.getString("stturl", DEFAULT_STT_URL), DEFAULT_STT_URL);

  sttKey = sanitizeField(prefs.getString("sttkey", ""));

  sttModel = sanitizeField(prefs.getString("sttmodel", DEFAULT_STT_MODEL),
                           DEFAULT_STT_MODEL);

  groqSttEndpoint =
      sanitizeUrl(prefs.getString("groqstturl", DEFAULT_GROQ_STT_URL),
                  DEFAULT_GROQ_STT_URL);

  groqSttKey = sanitizeField(prefs.getString("groqsttkey", ""));

  groqSttModel =
      sanitizeField(prefs.getString("groqsttmodel", DEFAULT_GROQ_STT_MODEL),
                    DEFAULT_GROQ_STT_MODEL);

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

  llmProvider = sanitizeField(prefs.getString("llmprov", "groq"), "groq");

  llmEndpoint =
      sanitizeUrl(prefs.getString("llmurl", DEFAULT_LLM_URL), DEFAULT_LLM_URL);

  {
    String rawModel = prefs.getString("llmmodel", DEFAULT_LLM_MODEL);
    llmModel = sanitizeGeminiModel(rawModel, DEFAULT_LLM_MODEL);
    // If the saved model was invalid, rewrite NVS so the bad value is gone
    if (llmModel != rawModel && rawModel.length() > 0) {
      prefs.end();
      prefs.begin("myrobot", false);
      prefs.putString("llmmodel", llmModel);
      prefs.end();
      prefs.begin("myrobot", true);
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
                             DEFAULT_GROQ_URL);

  groqModel = sanitizeField(prefs.getString("groqmodel", DEFAULT_GROQ_MODEL),
                            DEFAULT_GROQ_MODEL);

  if (groqModel.length() == 0) {

    groqModel = DEFAULT_GROQ_MODEL;
  }

  groqKey = sanitizeField(prefs.getString("groqkey", ""));

  ttsProvider = normalizeTtsProvider(
      sanitizeField(prefs.getString("ttsprov", "sarvam"), "sarvam"));

  ttsEndpoint =
      sanitizeUrl(prefs.getString("ttsurl", DEFAULT_TTS_URL), DEFAULT_TTS_URL);

  ttsModel = sanitizeField(prefs.getString("ttsmodel", DEFAULT_TTS_MODEL),
                           DEFAULT_TTS_MODEL);

  ttsVoice = sanitizeField(prefs.getString("ttsvoice", DEFAULT_TTS_VOICE),
                           DEFAULT_TTS_VOICE);

  ttsPace = constrain(prefs.getFloat("tts_pace", 1.0f), 0.75f, 1.35f);

  ttsKey = sanitizeField(prefs.getString("ttskey", ""));

  fishEndpoint = sanitizeUrl(prefs.getString("fishurl", DEFAULT_FISH_TTS_URL),
                             DEFAULT_FISH_TTS_URL);

  fishModel =
      sanitizeField(prefs.getString("fishmodel", DEFAULT_FISH_TTS_MODEL),
                    DEFAULT_FISH_TTS_MODEL);

  fishVoice = sanitizeField(prefs.getString("fishvoice", ""));

  fishKey = sanitizeField(prefs.getString("fishkey", fishKey));

  geminiTtsEndpoint = sanitizeUrl(
      prefs.getString("gemttsurl", DEFAULT_GEMINI_TTS_URL),
      DEFAULT_GEMINI_TTS_URL);

  geminiTtsModel = sanitizeField(
      prefs.getString("gemttsmodel", DEFAULT_GEMINI_TTS_MODEL),
      DEFAULT_GEMINI_TTS_MODEL);

  geminiTtsVoice = sanitizeField(
      prefs.getString("gemttsvoice", DEFAULT_GEMINI_TTS_VOICE),
      DEFAULT_GEMINI_TTS_VOICE);

  geminiTtsKey = sanitizeField(prefs.getString("gemttskey", ""));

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
  hungerEnabled = prefs.getBool("hunger_en", true);
  reducedMotionEnabled = prefs.getBool("red_mot", false);
  wakeWordEnabled = prefs.getBool("ww_en", true);
  followUpOnQuestion = prefs.getBool("fup_q", true);
  wakeWordModel = prefs.getUChar("ww_model", WAKE_WORD_HEY_KIWI);
  if (wakeWordModel > WAKE_WORD_HEY_KIWI)
    wakeWordModel = WAKE_WORD_HEY_KIWI;

  wakeWordCutoff = prefs.getFloat("ww_cutoff", 0.85f);
  if (!prefs.getBool("ww_kiwi_v8", false)) {
    // One-time upgrade to balanced anti-FP Kiwi wake-word tuning (cutoff=0.85, window=5)
    wakeWordModel = WAKE_WORD_HEY_KIWI;
    wakeWordCutoff = 0.85f;
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putUChar("ww_model", wakeWordModel);
      prefs.putFloat("ww_cutoff", wakeWordCutoff);
      prefs.putBool("ww_kiwi_v4", true);
      prefs.putBool("ww_kiwi_v5", true);
      prefs.putBool("ww_kiwi_v6", true);
      prefs.putBool("ww_kiwi_v7", true);
      prefs.putBool("ww_kiwi_v8", true);
      prefs.end();
    }
    prefs.begin("myrobot", true);
    Serial.printf("[CONFIG] Wake word upgraded to Kiwi (cutoff=%.2f)\n",
                  wakeWordCutoff);
  }

  rgbLedEnabled = prefs.getBool("rgb_en", true);
  rgbLedBrightness = prefs.getUChar("rgb_bright", 160);
  rgbLedSetBrightness(rgbLedBrightness);

  wakeWordGain = prefs.getFloat("ww_gain", 8.0f);
  wakeWordSpikeTrigger = prefs.getBool("ww_spike", false);

  circadianSleepStart = constrain(prefs.getInt("circ_start", 23), 0, 23);
  circadianSleepStartMin = constrain(prefs.getInt("circ_smin", 0), 0, 59);

  circadianSleepEnd = constrain(prefs.getInt("circ_end", 7), 0, 23);
  circadianSleepEndMin = constrain(prefs.getInt("circ_emin", 0), 0, 59);

  boredomEnabled = prefs.getBool("boredom", false);

  boredomMinutes = prefs.getInt("boredom_mins", 2);

  if (boredomMinutes < 1)
    boredomMinutes = 1;

  if (boredomMinutes > 60)
    boredomMinutes = 60;

  int savedSkin = prefs.getInt("eyeskin", (int)SKIN_KIWI);
  if (savedSkin == 4) {
    savedSkin = (int)SKIN_EMO; // Migrate legacy SKIN_EMO index 4 -> 1
  } else if (savedSkin < 0 || savedSkin >= SKIN_COUNT) {
    savedSkin = (int)SKIN_KIWI;
  }
  currentEyeSkin = (EyeSkin)savedSkin;

  showMouth = prefs.getBool("showmouth", true);

  weatherCity =
      sanitizeField(prefs.getString("wthr_city", "New Delhi"), "New Delhi");

  weatherLat = sanitizeField(prefs.getString("wthr_lat", "28.6139"), "28.6139");

  weatherLon = sanitizeField(prefs.getString("wthr_lon", "77.2090"), "77.2090");

  emailBridgeUrl = sanitizeField(prefs.getString("mail_url", ""));
  emailBridgeToken = sanitizeField(prefs.getString("mail_tok", ""));
  emailAlertsEnabled = prefs.getBool("mail_alrt", true);
  emailReadAloud = prefs.getBool("mail_spk", true);
  emailPollMinutes = constrain(prefs.getInt("mail_mins", 2), 1, 30);
  musicBridgeUrl = sanitizeField(prefs.getString("music_url", ""));

  touchDebounceMs = prefs.getInt("tch_deb", 35);

  if (touchDebounceMs < 10)
    touchDebounceMs = 10;

  if (touchDebounceMs > 200)
    touchDebounceMs = 200;

  touchFeedbackSound = prefs.getBool("tch_snd", true);

  touchActTopTap = (TouchAction)prefs.getInt("act_top_tap", (int)TOUCH_ACT_PET);
  if ((int)touchActTopTap < 0 || (int)touchActTopTap > (int)TOUCH_ACT_CAMEO) {
    touchActTopTap = TOUCH_ACT_PET;
  }
  touchActTopDbl =
      (TouchAction)prefs.getInt("act_top_dbl", (int)TOUCH_ACT_CLOCK);
  if ((int)touchActTopDbl < 0 || (int)touchActTopDbl > (int)TOUCH_ACT_CAMEO) {
    touchActTopDbl = TOUCH_ACT_CLOCK;
  }
  touchActTopTpl =
      (TouchAction)prefs.getInt("act_top_tpl", (int)TOUCH_ACT_CYCLE_SKIN);
  if ((int)touchActTopTpl < 0 || (int)touchActTopTpl > (int)TOUCH_ACT_CAMEO) {
    touchActTopTpl = TOUCH_ACT_CYCLE_SKIN;
  }
  touchActTopHold =
      (TouchAction)prefs.getInt("act_top_hld", (int)TOUCH_ACT_LISTEN);
  if ((int)touchActTopHold < 0 || (int)touchActTopHold > (int)TOUCH_ACT_CAMEO) {
    touchActTopHold = TOUCH_ACT_LISTEN;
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

  // AP password (default: 25691128)
  String savedApPass = prefs.getString("ap_pass", "25691128");
  if (savedApPass.length() < 8 || savedApPass.startsWith("kiwi-")) {
    savedApPass = "25691128";
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putString("ap_pass", savedApPass);
      prefs.end();
    }
    prefs.begin("myrobot", true);
  }
  strncpy(apPasswordBuf, savedApPass.c_str(), sizeof(apPasswordBuf) - 1);
  apPasswordBuf[sizeof(apPasswordBuf) - 1] = 0;
  Serial.println("[AP] AP Password loaded from NVS");

  mdnsHostname = sanitizeHostname(prefs.getString("hostname", "kiwi"));
  int defaultHist = psramFound() ? 8 : 4;
  maxChatHistory = prefs.getInt("chat_hist", defaultHist);
  if (maxChatHistory < 1 || maxChatHistory > MAX_CHAT_HISTORY)
    maxChatHistory = defaultHist;

  faceTweenMs = prefs.getInt("face_tween", FACE_TWEEN_MS);
  if (faceTweenMs < 0 || faceTweenMs > 1000)
    faceTweenMs = FACE_TWEEN_MS;

  // STT Adaptive Endpointer Parameters
  sttTrailingMs = prefs.getInt("stt_trail_ms", 1400);
  if (sttTrailingMs < 100 || sttTrailingMs > 4000)
    sttTrailingMs = 1400;
  sttNoiseK = prefs.getFloat("stt_noise_k", 2.2f);
  if (sttNoiseK < 1.1f || sttNoiseK > 10.0f)
    sttNoiseK = 2.2f;
  sttRelK = prefs.getFloat("stt_rel_k", 0.20f);
  if (sttRelK < 0.0f || sttRelK > 1.0f)
    sttRelK = 0.20f;
  sttMaxSilenceMs = prefs.getInt("stt_max_sil", 2600);
  if (sttMaxSilenceMs < 300 || sttMaxSilenceMs > 6000)
    sttMaxSilenceMs = 2600;

  if (!prefs.getBool("stt_vad_v2", false)) {
    if (sttTrailingMs < 1000)
      sttTrailingMs = 1400;
    if (sttMaxSilenceMs < 2000)
      sttMaxSilenceMs = 2600;
    prefs.end();
    if (prefs.begin("myrobot", false)) {
      prefs.putInt("stt_trail_ms", sttTrailingMs);
      prefs.putInt("stt_max_sil", sttMaxSilenceMs);
      prefs.putBool("stt_vad_v2", true);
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
      Serial.printf(
          "[CONFIG] Warning: NVS CRC mismatch (stored=0x%08lX actual=0x%08lX); re-syncing CRC\n",
          (unsigned long)storedCrc, (unsigned long)actualCrc);
      saveConfig();
    }
  }

  prefs.end();
}

bool isConfigDirty() { return configDirty; }

void saveConfig() {
  configDirty = true;
  configDirtyAt = millis();
}

void savePersonalityNvsOnly() {
  if (!prefs.begin("myrobot", false)) {
    saveConfig();
    return;
  }
  bool ok = (prefs.putString("persona", personalityMode) ==
             personalityMode.length());
  if (ok) {
    uint32_t crc = calcConfigCrc();
    if (prefs.putUInt("cfg_crc", crc) != sizeof(uint32_t))
      ok = false;
  }
  prefs.end();
  if (!ok) {
    saveConfig();
  }
}

void saveVolumeNvsOnly() {
  if (!prefs.begin("myrobot", false)) {
    saveConfig();
    return;
  }
  bool ok = (prefs.putInt("volume", speakerVolume) == 4);
  if (ok) {
    uint32_t crc = calcConfigCrc();
    if (prefs.putUInt("cfg_crc", crc) != sizeof(uint32_t))
      ok = false;
  }
  prefs.end();
  if (!ok) {
    saveConfig();
  }
}

bool saveConfigImmediate() {
  if (!prefs.begin("myrobot", false)) {
    Serial.println("[CONFIG] ERROR: Failed to open NVS namespace for write!");
    configDirty = true;
    configDirtyAt = millis();
    return false;
  }

  bool ok = true;
  bool wroteAny = false;
  auto putStr = [&](const char *k, const String &v) {
    if (!prefs.isKey(k) || prefs.getString(k, "") != v) {
      if (prefs.putString(k, v) != v.length()) {
        ok = false;
      }
      wroteAny = true;
    }
  };
  auto putInt = [&](const char *k, int32_t v) {
    if (!prefs.isKey(k) || prefs.getInt(k, INT32_MIN) != v) {
      if (prefs.putInt(k, v) != 4) {
        ok = false;
      }
      wroteAny = true;
    }
  };
  auto putBool = [&](const char *k, bool v) {
    if (!prefs.isKey(k) || prefs.getBool(k, !v) != v) {
      if (prefs.putBool(k, v) != 1) {
        ok = false;
      }
      wroteAny = true;
    }
  };
  auto putUChar = [&](const char *k, uint8_t v) {
    if (!prefs.isKey(k) || prefs.getUChar(k, (uint8_t)(v ^ 0xFF)) != v) {
      if (prefs.putUChar(k, v) != 1) {
        ok = false;
      }
      wroteAny = true;
    }
  };
  auto putFlt = [&](const char *k, float v) {
    float cur = prefs.isKey(k) ? prefs.getFloat(k, NAN) : NAN;
    if (!prefs.isKey(k) || isnan(cur) || cur != v) {
      if (prefs.putFloat(k, v) != sizeof(float)) {
        ok = false;
      }
      wroteAny = true;
    }
  };

  putInt("cfg_ver", 2);
  putStr("ssid", wifiSSID);
  putStr("pass", wifiPassword);
  putStr("ssid_1", (wifiSavedCount > 1) ? wifiSsidList[1] : String(""));
  putStr("pass_1", (wifiSavedCount > 1) ? wifiPassList[1] : String(""));
  putStr("ssid_2", (wifiSavedCount > 2) ? wifiSsidList[2] : String(""));
  putStr("pass_2", (wifiSavedCount > 2) ? wifiPassList[2] : String(""));
  putStr("sttprov", sttProvider);
  putStr("sttlang", sttLang);
  putStr("stturl", sttEndpoint);
  putStr("sttkey", sttKey);
  putStr("sttmodel", sttModel);
  putStr("groqstturl", groqSttEndpoint);
  putStr("groqsttkey", groqSttKey);
  putStr("groqsttmodel", groqSttModel);
  if (prefs.isKey("prompt")) {
    prefs.remove("prompt");
    wroteAny = true;
  }
  if (prefs.isKey("top_hold_v2")) {
    prefs.remove("top_hold_v2");
    wroteAny = true;
  }
  if (personalityMode == "custom" || systemPrompt != DEFAULT_PROMPT) {
    putStr("custom_prompt", systemPrompt);
  } else if (prefs.isKey("custom_prompt")) {
    prefs.remove("custom_prompt");
    wroteAny = true;
  }
  putStr("persona", personalityMode);
  putStr("llmprov", llmProvider);
  putStr("llmurl", llmEndpoint);
  putStr("llmmodel", llmModel);
  putStr("llmkey", llmKey);
  putStr("groqurl", groqEndpoint);
  putStr("groqmodel", groqModel);
  putStr("groqkey", groqKey);
  putStr("ttsprov", ttsProvider);
  putStr("ttsurl", ttsEndpoint);
  putStr("ttsmodel", ttsModel);
  putStr("ttsvoice", ttsVoice);
  putFlt("tts_pace", ttsPace);
  putStr("ttskey", ttsKey);
  putStr("fishurl", fishEndpoint);
  putStr("fishmodel", fishModel);
  putStr("fishvoice", fishVoice);
  putStr("fishkey", fishKey);
  putStr("gemttsurl", geminiTtsEndpoint);
  putStr("gemttsmodel", geminiTtsModel);
  putStr("gemttsvoice", geminiTtsVoice);
  putStr("gemttskey", geminiTtsKey);
  putStr("replang", replyLang);
  putInt("volume", speakerVolume);
  putInt("disp_bright", displayBrightness);
  putInt("night_mode", nightMode);
  putInt("night_bright", nightBrightness);
  putBool("idle_dim", idleDimEnabled);
  putBool("circ_en", circadianSleepEnabled);
  putBool("eco_slp", ecoSleepEnabled);
  putInt("tz_min", tzOffsetMin);
  putBool("greet_en", greetingsEnabled);
  putBool("hunger_en", hungerEnabled);
  putBool("red_mot", reducedMotionEnabled);
  putBool("ww_en", wakeWordEnabled);
  putBool("fup_q", followUpOnQuestion);
  putFlt("ww_cutoff", wakeWordCutoff);
  putUChar("ww_model", wakeWordModel);
  putFlt("ww_gain", wakeWordGain);
  putBool("ww_spike", wakeWordSpikeTrigger);
  putBool("rgb_en", rgbLedEnabled);
  putUChar("rgb_bright", rgbLedBrightness);
  putInt("circ_start", circadianSleepStart);
  putInt("circ_smin", circadianSleepStartMin);
  putInt("circ_end", circadianSleepEnd);
  putInt("circ_emin", circadianSleepEndMin);
  putBool("boredom", boredomEnabled);
  putInt("boredom_mins", boredomMinutes);
  putStr("mail_url", emailBridgeUrl);
  putStr("mail_tok", emailBridgeToken);
  putBool("mail_alrt", emailAlertsEnabled);
  putBool("mail_spk", emailReadAloud);
  putInt("mail_mins", emailPollMinutes);
  putStr("music_url", musicBridgeUrl);
  putInt("eyeskin", (int)currentEyeSkin);
  putBool("showmouth", showMouth);
  putStr("wthr_city", weatherCity);
  putStr("wthr_lat", weatherLat);
  putStr("wthr_lon", weatherLon);
  putInt("tch_deb", touchDebounceMs);
  putBool("tch_snd", touchFeedbackSound);
  putInt("act_top_tap", (int)touchActTopTap);
  putInt("act_top_dbl", (int)touchActTopDbl);
  putInt("act_top_tpl", (int)touchActTopTpl);
  putInt("act_top_hld", (int)touchActTopHold);

  if (micSlotLocked) {
    putInt("micslot", micSlot);
    putBool("micslot_lock", true);
  } else {
    if (prefs.isKey("micslot")) {
      prefs.remove("micslot");
      wroteAny = true;
    }
    putBool("micslot_lock", false);
  }

  putStr("hostname", mdnsHostname);
  putInt("face_tween", faceTweenMs);
  putInt("chat_hist", maxChatHistory);
  putStr("ap_pass", String(apPasswordBuf));

  // STT Adaptive Endpointer Parameters
  putInt("stt_trail_ms", sttTrailingMs);
  putFlt("stt_noise_k", sttNoiseK);
  putFlt("stt_rel_k", sttRelK);
  putInt("stt_max_sil", sttMaxSilenceMs);

  uint32_t crc = calcConfigCrc();
  if (wroteAny || !prefs.isKey("cfg_crc") || prefs.getUInt("cfg_crc", 0) != crc) {
    if (prefs.putUInt("cfg_crc", crc) != sizeof(uint32_t)) {
      ok = false;
    }
    wroteAny = true;
  }

  prefs.end();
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

void clearConfig() {
  prefs.begin("myrobot", false);
  prefs.clear();
  prefs.end();
  configDirty = false;
  configDirtyAt = 0;
}

void addOrUpdateSavedWifi(const String &ssidIn, const String &passIn) {
  String s = ssidIn;
  String p = passIn;
  s.trim();
  p.trim();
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
    String keepPass = p.length() > 0 ? p : wifiPassList[existing];
    for (int i = existing; i > 0; i--) {
      wifiSsidList[i] = wifiSsidList[i - 1];
      wifiPassList[i] = wifiPassList[i - 1];
    }
    wifiSsidList[0] = s;
    wifiPassList[0] = keepPass;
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
