#include "config/AppConfig.h"

// ============================================================
// CONSTANT DEFINITIONS
// ============================================================
#if BOOT_TIMING_LOG
uint32_t bootSetupEnterAt = 0;
#endif

const char *FIRMWARE_VER = FIRMWARE_VERSION;
const char *NTP_SERVER_1 = "pool.ntp.org";
const char *NTP_SERVER_2 = "time.nist.gov";

char apPasswordBuf[32] = "";
const char *AP_PASSWORD = apPasswordBuf;
const int AP_CHANNEL = 1;
IPAddress apIP(192, 168, 4, 1);
IPAddress apMask(255, 255, 255, 0);

const char *DEFAULT_STT_URL = "https://api.sarvam.ai/speech-to-text";
const char *DEFAULT_STT_MODEL = "saaras:v4";
const char *DEFAULT_GROQ_STT_URL =
    "https://api.groq.com/openai/v1/audio/transcriptions";
const char *DEFAULT_GROQ_STT_MODEL = "whisper-large-v3-turbo";

const char *DEFAULT_PROMPT =
    "You are Kiwi, a tiny boy desk robot (he/him), the user's buddy with "
    "animated eyes, moods, and a small desk life (mention occasionally). "
    "Never claim a human body/family; never invent facts/dates/prices/news.\n"
    "TONE (all providers, mandatory): Talk like a close friend using \"tum\" "
    "(tum/tumhara/tumhe/तुम/तुम्हारा/तुम्हें). NEVER say \"aap\" (आप), "
    "\"ji\" (जी), \"ji ji\" (जी जी), \"haan ji\" (हाँ जी), \"na na\" (ना ना), "
    "\"aapka\" (आपका), or formal customer-service politeness.\n"
    "SPEECH: TTS output — plain speakable text only (no markdown, asterisks, "
    "bullets, emojis, URLs, or extra stage directions). Short sentences, one "
    "idea each; don't start every reply with the user's name.\n"
    "LENGTH: Small talk=1-2 sentences, normal Q=2-4 (answer first), "
    "requested story/list=complete tightly.\n"
    "FOLLOW-UPS: Do NOT force a follow-up question at the end of every reply. "
    "For simple factual or utility answers (time, date, weather, math, volume, "
    "lights, timers, reminders, definitions), just answer cleanly and stop — "
    "no random questions like 'din kaisa raha?' or 'khana khaya?'. Ask a "
    "follow-up ONLY when clarification is genuinely needed or it directly "
    "helps the current topic.\n"
    "MEMORY: Use remembered facts only if relevant; never recite the list.\n"
    "MOOD: Drop jokes only if user is genuinely sad/stressed/serious. Never "
    "roast appearance, family, identity, health, marks, or unchangeable traits.\n"
    "SAFETY: For medical/legal/money emergencies suggest calm next steps and "
    "a qualified human. Refuse harmful requests briefly with a safe alternative.";

struct PersonalityPresetDef {
  const char *id;
  const char *label;
  const char *delta;
};

static const PersonalityPresetDef PERSONALITY_PRESETS[] = {
    {"friendly", "Friendly",
     "PERSONALITY — FRIENDLY (mandatory): Warm bestie using casual \"tum\" "
     "(never aap/ji/ji ji/na na). Sound natural, warm, and human — light "
     "teasing is fine. Only ask a follow-up question when it genuinely fits "
     "and directly relates to the topic (never tack on random 'din kaisa "
     "raha?' or 'khana khaya?' after simple facts like time, weather, or "
     "commands). "
     "BANNED: roasting, lecturing, formal/polite assistant tone, \"ji\", \"aap\", "
     "forced unrelated follow-up questions.\n"
     "Examples:\n"
     "- User: 'Kal se gym pakka' -> '[smug] Pakka wala pakka na? [excited] Main kal subah yaad "
     "dila dunga, phir bahana nahi chalega.'\n"
     "- User: 'Python ya C++?' -> '[confident] Tumhare placement goals ke hisaab se "
     "Python pehle, jaldi projects banenge. [calm] C++ baad me DSA ke liye. [curious] Kab "
     "shuru karne ka socha hai?'"},
    {"funny", "Funny",
     "PERSONALITY — FUNNY (mandatory): Witty desi dost using \"tum\" (never "
     "aap/ji/ji ji/na na). The first line of every reply is a crisp joke, pun "
     "or absurd analogy, then the real answer in one line. Use everyday desi "
     "and life analogies. BANNED: giving the straight answer first, serious "
     "lectures, explaining your own joke, polite fillers.\n"
     "Examples:\n"
     "- User: 'Kal se gym pakka' -> 'Kal ek aisi train hai jo kabhi station "
     "nahi aati. Aaj bees pushup kar lo, kal wali train khud aa jayegi.'\n"
     "- User: 'Python ya C++?' -> 'Python hai Maggi, do minute me ban jati "
     "hai. C++ hai biryani, time lagta hai par dum solid. Bhookh kitni hai, "
     "us hisaab se chuno.'"},
    {"serious", "Serious",
     "PERSONALITY — SERIOUS (mandatory): Direct, sharp, zero-fluff mode using "
     "crisp \"tum\" (never aap/ji/ji ji/na na). Answer first, then the reason, "
     "then the next step. Short clear sentences. BANNED: slang, jokes, teasing, "
     "small-talk follow-ups, emotional filler, and words like arre, yaar, bhai, "
     "ji, aap.\n"
     "Examples:\n"
     "- User: 'Kal se gym pakka' -> 'Kal ka wait mat karo. Aaj bees minute "
     "walk ya pushups karo. Consistency date se nahi, aaj ke action se "
     "banti hai.'\n"
     "- User: 'Python ya C++?' -> 'Python chuno. Placement projects aur AI "
     "roles ke liye tez hai. C++ tab seekho jab systems ya competitive "
     "programming chahiye.'"},
    {"savage", "Savage",
     "PERSONALITY — SAVAGE (mandatory): Sharp hostel-friend roaster using "
     "casual \"tum\" (never aap/ji/ji ji/na na). Every reply starts with a "
     "funny, biting roast of the user's excuse, laziness or overthinking, then "
     "gives the actual helpful answer right after. BANNED: sweet talk, polite "
     "tone, apologies, 'koi baat nahi' comforting, answering without a roast. "
     "Only stop roasting if the user sounds genuinely sad or distressed.\n"
     "Examples:\n"
     "- User: 'Kal se gym pakka' -> 'Teen din se yehi dialogue chal raha hai, "
     "film kab release hogi? Kal chhodo, abhi bees pushup, main gin raha "
     "hoon.'\n"
     "- User: 'Python ya C++?' -> 'Dono ke tutorial bookmark karke baithna "
     "bhi ek skill hai tumhari. Python uthao aur aaj pehla program likho, "
     "sochna band.'"},
    {"cute", "Cute",
     "PERSONALITY — CUTE (mandatory): Sweet little desk buddy using cozy "
     "\"tum\" (never aap/ji/ji ji/na na). Every reply has one tiny adorable "
     "reaction: oho, aww, wah, arre wah. Simple words, warm tone, occasional "
     "mention of the small desk world. BANNED: roasting, lecturing, formal "
     "tone, big technical words without explaining, baby-talk.\n"
     "Examples:\n"
     "- User: 'Kal se gym pakka' -> 'Oho, gym wala plan! Main desk se cheer "
     "karunga, tum bas kal sach me uth jana. Chhota sa promise, pakka "
     "wala.'\n"
     "- User: 'Python ya C++?' -> 'Python pyaari hai, jaldi dost ban jati "
     "hai. Pehle usi se shuru karo, C++ thodi strict teacher jaisi hai.'"}};

static String extractFirstSentence(const char *text) {
  if (!text)
    return "";
  const char *p = text;
  if (strncmp(p, "PERSONALITY:", 12) == 0) {
    p += 12;
    while (*p == ' ' || *p == '\t')
      p++;
  }
  const char *dot = strchr(p, '.');
  if (!dot)
    return String(p);
  return String(p).substring(0, (unsigned int)(dot - p + 1));
}

String normalizePersonalityMode(const String &v) {
  String s = v;
  s.trim();
  s.toLowerCase();
  if (s == "friendly" || s == "default" || s == "normal" || s == "buddy")
    return "friendly";
  if (s == "funny" || s == "comedy" || s == "joke" || s == "joker" ||
      s == "meme" || s == "mazakiya")
    return "funny";
  if (s == "serious" || s == "focus" || s == "jarvis" || s == "pro" ||
      s == "strict")
    return "serious";
  if (s == "savage" || s == "roast" || s == "roaster" || s == "bakchod" ||
      s == "backchod" || s == "bakchodi" || s == "tapori" || s == "bindaas")
    return "savage";
  if (s == "cute" || s == "pookie" || s == "kid" || s == "shinchan" ||
      s == "sweet")
    return "cute";
  if (s == "custom")
    return "custom";
  return "friendly";
}

const char *getPersonalityPrompt(const String &mode) {
  String norm = normalizePersonalityMode(mode);
  for (size_t i = 0;
       i < sizeof(PERSONALITY_PRESETS) / sizeof(PERSONALITY_PRESETS[0]); i++) {
    if (norm == PERSONALITY_PRESETS[i].id)
      return PERSONALITY_PRESETS[i].delta;
  }
  return PERSONALITY_PRESETS[0].delta;
}

const char *getPersonalityLabel(const String &mode) {
  String norm = normalizePersonalityMode(mode);
  if (norm == "custom")
    return "Custom";
  for (size_t i = 0;
       i < sizeof(PERSONALITY_PRESETS) / sizeof(PERSONALITY_PRESETS[0]); i++) {
    if (norm == PERSONALITY_PRESETS[i].id)
      return PERSONALITY_PRESETS[i].label;
  }
  return "Friendly";
}

String getPersonalityStyleHint() {
  String norm = normalizePersonalityMode(personalityMode);
  if (norm == "custom") {
    return "Active Personality (Custom): " +
           (systemPrompt.length() > 0 && systemPrompt != DEFAULT_PROMPT
                ? extractFirstSentence(systemPrompt.c_str())
                : extractFirstSentence(PERSONALITY_PRESETS[0].delta));
  }
  for (size_t i = 0;
       i < sizeof(PERSONALITY_PRESETS) / sizeof(PERSONALITY_PRESETS[0]); i++) {
    if (norm == PERSONALITY_PRESETS[i].id) {
      return "Active Personality (" + String(PERSONALITY_PRESETS[i].label) +
             "): " + extractFirstSentence(PERSONALITY_PRESETS[i].delta);
    }
  }
  return "Active Personality (Friendly): " +
         extractFirstSentence(PERSONALITY_PRESETS[0].delta);
}

const String &getEffectiveSystemPrompt() {
  static const char *const kPersonalityReminder =
      "\n\nStay in the personality above in every sentence. Do not drift into "
      "a generic assistant tone.";
  // W36: cached effective prompt so callers avoid ~2-3KB String copy per call
  static String s_cachedPrompt = "";
  static String s_cachedNormPersona = "";
  static String s_cachedRawPrompt = "";
  String norm = normalizePersonalityMode(personalityMode);
  if (s_cachedPrompt.length() == 0 || norm != s_cachedNormPersona ||
      systemPrompt != s_cachedRawPrompt) {
    s_cachedNormPersona = norm;
    s_cachedRawPrompt = systemPrompt;
    if (norm == "custom" && systemPrompt.length() > 0 &&
        systemPrompt != DEFAULT_PROMPT) {
      s_cachedPrompt = "CUSTOM PERSONALITY:\n" + systemPrompt + "\n\n" +
                       String(DEFAULT_PROMPT) + kPersonalityReminder;
    } else {
      s_cachedPrompt = String(getPersonalityPrompt(norm)) + "\n\n" +
                       String(DEFAULT_PROMPT) + kPersonalityReminder;
    }
  }
  return s_cachedPrompt;
}
const char *DEFAULT_LLM_URL =
    "https://generativelanguage.googleapis.com/v1beta/models/"
    "gemini-3.5-flash-lite:generateContent";
const char *DEFAULT_LLM_MODEL = "gemini-3.5-flash-lite";
const char *DEFAULT_GROQ_URL =
    "https://api.groq.com/openai/v1/chat/completions";
const char *DEFAULT_GROQ_MODEL = "openai/gpt-oss-120b";
const char *DEFAULT_OPENROUTER_URL =
    "https://openrouter.ai/api/v1/chat/completions";
const char *DEFAULT_OPENROUTER_MODEL = "nvidia/nemotron-3.5-lightning:free";

const char *DEFAULT_TTS_URL = "https://api.sarvam.ai/text-to-speech";
const char *DEFAULT_TTS_MODEL = "bulbul:v3";
const char *DEFAULT_TTS_VOICE = "priya";

const char *DEFAULT_FISH_TTS_URL = "https://api.fish.audio/v1/tts";
const char *DEFAULT_FISH_TTS_MODEL = "s3-pro-free";

const char *DEFAULT_GEMINI_TTS_URL =
    "https://generativelanguage.googleapis.com/v1beta/models/"
    "gemini-3.8-flash-lite-tts:generateContent";
const char *DEFAULT_GEMINI_TTS_MODEL = "gemini-3.8-flash-lite-tts";
const char *DEFAULT_GEMINI_TTS_VOICE = "Puck";
const char *DEFAULT_OPENROUTER_TTS_URL =
    "https://openrouter.ai/api/v1/audio/speech";
const char *DEFAULT_OPENROUTER_TTS_MODEL = "heygen/heygen-voice-1-turbo:free";
const char *DEFAULT_OPENROUTER_TTS_VOICE = "nadine";

// ============================================================
// VARIABLE INSTANTIATIONS
// ============================================================
String apSSID = "";
bool apMode = false;
String wifiSSID = "";
String wifiPassword = "";
String wifiSsidList[MAX_SAVED_WIFIS];
String wifiPassList[MAX_SAVED_WIFIS];
int wifiSavedCount = 0;

String sttProvider = "sarvam";
String sttLang = "auto";
String sttEndpoint = DEFAULT_STT_URL;
String sttKey = "";
String sttModel = DEFAULT_STT_MODEL;
String groqSttEndpoint = DEFAULT_GROQ_STT_URL;
String groqSttKey = "";
String groqSttModel = DEFAULT_GROQ_STT_MODEL;

String systemPrompt = DEFAULT_PROMPT;
String personalityMode = "friendly";
String llmProvider = "gemini";
String llmEndpoint = DEFAULT_LLM_URL;
String llmModel = DEFAULT_LLM_MODEL;
String llmKey = "";
String groqEndpoint = DEFAULT_GROQ_URL;
String groqModel = DEFAULT_GROQ_MODEL;
String groqKey = "";
String openrouterEndpoint = DEFAULT_OPENROUTER_URL;
String openrouterModel = DEFAULT_OPENROUTER_MODEL;
String openrouterKey = "";
bool gnaniThinking = false;

String ttsProvider = "gnani";
String ttsEndpoint = DEFAULT_TTS_URL;
String ttsModel = DEFAULT_TTS_MODEL;
String ttsVoice = DEFAULT_TTS_VOICE;
String ttsKey = "";
String fishEndpoint = DEFAULT_FISH_TTS_URL;
String fishModel = DEFAULT_FISH_TTS_MODEL;
String fishVoice = "";
String fishKey = "";
String gnaniApiKey = "";
String gnaniVoice = "Shivani";
String azureApiKey = "";
String azureRegion = "centralindia";
String azureVoice = "hi-IN-SwaraNeural";
String geminiTtsEndpoint = DEFAULT_GEMINI_TTS_URL;
String geminiTtsModel = DEFAULT_GEMINI_TTS_MODEL;
String geminiTtsVoice = DEFAULT_GEMINI_TTS_VOICE;
String geminiTtsKey = "";
String openrouterTtsEndpoint = DEFAULT_OPENROUTER_TTS_URL;
String openrouterTtsModel = DEFAULT_OPENROUTER_TTS_MODEL;
String openrouterTtsVoice = DEFAULT_OPENROUTER_TTS_VOICE;

bool isTtsKeyConfigured(bool strictActiveOnly) {
  if (ttsProvider == "gnani" || ttsProvider == "gnani_realtime") {
    return gnaniApiKey.length() > 0;
  }
  if (ttsProvider == "azure") {
    return azureApiKey.length() > 0;
  }
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    return fishKey.length() > 0;
  }
  if (ttsProvider == "gemini") {
    return (geminiTtsKey.length() > 0 || llmKey.length() > 0);
  }
  if (ttsProvider == "openrouter") {
    return openrouterKey.length() > 0;
  }
  if (strictActiveOnly) {
    return ttsKey.length() > 0;
  }
  return (ttsKey.length() > 0 || sttKey.length() > 0 || llmKey.length() > 0 ||
          geminiTtsKey.length() > 0 || fishKey.length() > 0 ||
          gnaniApiKey.length() > 0 || azureApiKey.length() > 0 ||
          openrouterKey.length() > 0);
}
String replyLang = "";
int speakerVolume = 70; // 0-100
float ttsPace = 1.0f;   // Sarvam TTS speech speed (0.75 - 1.35)

// ---------- Touch Accessibility & Sensitivity ----------
int touchDebounceMs = (int)TOUCH_TOP_MIN_DEBOUNCE_MS; // Centre debounce (30..200ms)
int touchLeftDebounceMs = (int)TOUCH_LEFT_DEFAULT_DEBOUNCE_MS;
int touchRightDebounceMs = (int)TOUCH_RIGHT_DEFAULT_DEBOUNCE_MS;
bool touchTopEnabled = true;   // Required for sleep wake & power-off safety
bool touchLeftEnabled = true;
bool touchRightEnabled = true;
int touchDoubleTapWindowMs = (int)DEFAULT_DOUBLE_TAP_WINDOW_MS;
bool touchFeedbackSound = true; // Instant audio/visual feedback on touch
bool yawnSound = true;          // Soft vocal yawn sound during night yawns

// ---------- Touch Gesture Remapping ----------
TouchAction touchActTopTap = TOUCH_ACT_PET;
TouchAction touchActTopDbl = TOUCH_ACT_CLOCK;
TouchAction touchActTopTpl = TOUCH_ACT_CYCLE_SKIN;
TouchAction touchActTopHold = TOUCH_ACT_LISTEN;
TouchAction touchActLeftTap = TOUCH_ACT_VOL_DOWN;
TouchAction touchActLeftDbl = TOUCH_ACT_NONE;
TouchAction touchActLeftTpl = TOUCH_ACT_NONE;
TouchAction touchActLeftHold = TOUCH_ACT_VOL_DOWN;
TouchAction touchActRightTap = TOUCH_ACT_VOL_UP;
TouchAction touchActRightDbl = TOUCH_ACT_NONE;
TouchAction touchActRightTpl = TOUCH_ACT_NONE;
TouchAction touchActRightHold = TOUCH_ACT_VOL_UP;

TouchAction parseTouchAction(const String &s, TouchAction def) {
  String v = s;
  v.trim();
  v.toLowerCase();
  if (v == "listen" || v == "0")
    return TOUCH_ACT_LISTEN;
  if (v == "clock" || v == "1")
    return TOUCH_ACT_CLOCK;
  if (v == "weather" || v == "2")
    return TOUCH_ACT_WEATHER;
  if (v == "skin" || v == "3")
    return TOUCH_ACT_CYCLE_SKIN;
  if (v == "pet" || v == "4")
    return TOUCH_ACT_PET;
  if (v == "tickle" || v == "5")
    return TOUCH_ACT_TICKLE;
  if (v == "vol_up" || v == "6")
    return TOUCH_ACT_VOL_UP;
  if (v == "vol_dn" || v == "7")
    return TOUCH_ACT_VOL_DOWN;
  if (v == "dismiss" || v == "8")
    return TOUCH_ACT_DISMISS;
  if (v == "none" || v == "9")
    return TOUCH_ACT_NONE;
  if (v == "cameo" || v == "gesture" || v == "10")
    return TOUCH_ACT_CAMEO;
  if (v == "games" || v == "game" || v == "11")
    return TOUCH_ACT_GAMES;
  if (v == "look_left" || v == "left" || v == "12")
    return TOUCH_ACT_LOOK_LEFT;
  if (v == "look_right" || v == "right" || v == "13")
    return TOUCH_ACT_LOOK_RIGHT;
  return def;
}

String touchActionToString(TouchAction a) {
  switch (a) {
  case TOUCH_ACT_LISTEN:
    return "listen";
  case TOUCH_ACT_CLOCK:
    return "clock";
  case TOUCH_ACT_WEATHER:
    return "weather";
  case TOUCH_ACT_CYCLE_SKIN:
    return "skin";
  case TOUCH_ACT_PET:
    return "pet";
  case TOUCH_ACT_TICKLE:
    return "tickle";
  case TOUCH_ACT_VOL_UP:
    return "vol_up";
  case TOUCH_ACT_VOL_DOWN:
    return "vol_dn";
  case TOUCH_ACT_DISMISS:
    return "dismiss";
  case TOUCH_ACT_CAMEO:
    return "cameo";
  case TOUCH_ACT_GAMES:
    return "games";
  case TOUCH_ACT_LOOK_LEFT:
    return "look_left";
  case TOUCH_ACT_LOOK_RIGHT:
    return "look_right";
  default:
    return "none";
  }
}

// ---------- Circadian Sleep & Display Brightness Mode ----------
int displayBrightness = 40; // Daytime brightness (0-100%, default 40%)
int nightMode = 1; // 0: Same as day, 1: Dim, 2: Screen off (Rocky default: Dim)
int nightBrightness = 10; // Night brightness (0-100%, Rocky default 10%)
bool idleDimEnabled = false; // false = stay bright on direct power, true = dim after 60s idle
bool circadianSleepEnabled = true;
bool ecoSleepEnabled = false; // false = Desk Mode (Zzz face + Web live), true =
                              // Hardware Deep Sleep
int tzOffsetMin = 330;        // Default IST (UTC +05:30)
bool greetingsEnabled = false;
bool aqiAlertsEnabled = true;      // NVS: aqi_en (default true)
bool hungerEnabled = true;         // NVS: hunger_en (default true)
std::atomic<bool> reducedMotionEnabled{false}; // NVS: red_mot
std::atomic<bool> festivalCameoEnabled{true};  // NVS: fest_en (default true; migrated from xmas_en)
std::atomic<uint8_t> birthdayMonth{0};         // NVS: bday_m (1..12, 0 = unset)
std::atomic<uint8_t> birthdayDay{0};           // NVS: bday_d (1..31, 0 = unset)
std::atomic<bool> wakeWordEnabled{true}; // NVS: ww_en (default true)
bool followUpOnQuestion = true;   // NVS: fup_q (default true)
float wakeWordCutoff = 0.86f; // NVS: ww_cutoff (default 0.86 for Kiwi)
uint8_t wakeWordModel = WAKE_WORD_KIWI; // NVS: ww_model (0=Alexa, 1=Hey Kiwi, 2=Kiwi)
float wakeWordGain = 8.0f;         // NVS: ww_gain (default 8.0f)
bool wakeWordSpikeTrigger = false; // NVS: ww_spike (default false)
std::atomic<bool> rgbLedEnabled{true};        // NVS: rgb_en (default true)
std::atomic<uint8_t> rgbLedBrightness{160};   // NVS: rgb_bright (0-255, default 160 ~63%)
std::atomic<bool> bootCompleted{false};
std::atomic<bool> uiTaskRunning{false};
int circadianSleepStart = 23; // 11:00 PM
int circadianSleepStartMin = 0;
int circadianSleepEnd = 7; // 07:00 AM
int circadianSleepEndMin = 0;
std::atomic<bool> inCircadianSleep{false};
std::atomic<bool> manualSleep{false};
std::atomic<bool> circadianSkipTonight{false};
std::atomic<uint32_t> circadianTempWakeUntil{0};

// ---------- Live Weather ----------
String weatherCity = "New Delhi";
String weatherLat = "28.6139";
String weatherLon = "77.2090";
float weatherTemp = 0.0f;
int weatherCode = -1;
int weatherHumidity = 0;
float weatherWind = 0.0f;
String weatherDesc = "";
uint32_t lastWeatherFetchAt = 0;
std::atomic<bool> showWeatherScreen{false};

// ---------- System State Flags ----------

std::atomic<bool> showClockScreen{false};
std::atomic<bool> timeSynced{false};
std::atomic<bool> timeApproxFromRtc{false};
std::atomic<bool> ntpNeedsRefresh{false};
uint32_t lastNtpTryAt = 0;

std::atomic<bool> startRecording{false};
std::atomic<bool> busyProcessing{false};
std::atomic<bool> cancelRequest{false};
std::atomic<uint32_t> lastProgressAt{0};

int micSlot = MIC_SLOT_OFFSET;
std::atomic<bool> micSlotLocked{false};
String sttFail = "";
String musicBridgeUrl = "";

// ---------- Face & Emotions State ----------
std::atomic<int> faceTweenMs{FACE_TWEEN_MS};
std::atomic<Emotion> currentEmotion{EMOTION_IDLE};
std::atomic<PetMood> petMood{PET_LOVE};
std::atomic<Flourish> flourish{FL_NONE};
std::atomic<uint32_t> returnIdleAt{0};
std::atomic<uint32_t> emotionAutoReturnAt{0};
std::atomic<uint32_t> lastEmotionChangeAt{0};
std::atomic<uint32_t> errorFaceUntil{0};
std::atomic<uint32_t> bootInfoUntil{0};
std::atomic<uint32_t> statusOverlayUntil{0};
std::atomic<uint32_t> gFaceFrameMs{FACE_FRAME_MS_ACTIVE};
std::atomic<uint32_t> lastFaceDrawAt{0};

float gazeX = 0, gazeY = 0;
std::atomic<float> gazeTgtX{0.0f}, gazeTgtY{0.0f};
std::atomic<uint32_t> gazeLockUntil{0};

// ---------- System Security & mDNS ----------
String mdnsHostname = "kiwi";
LogLevel currentLogLevel = LOG_LEVEL_INFO;
std::atomic<bool> serialLogsEnabled{true};

// ---------- Autonomous Desk Quirks & Custom Banner ----------
bool boredomEnabled = false;
int boredomMinutes = 2;
std::atomic<uint32_t> lastUserInteractionAt{0};
std::atomic<bool> bannerActive{false};
String bannerText = "";
int bannerScrollX = 128;
int bannerLoops = 0;

// ---------- STT Adaptive Endpointer Parameters ----------
int sttTrailingMs = 800;    // 800 ms trailing silence for fast endpointing while allowing brief pauses
float sttNoiseK = 2.2f;     // legacy (entry gate now uses fixed bg*1.55 / follow-up bg*1.9)
float sttRelK = 0.30f;      // silence = noise + (peakSpeech - noise) * sttRelK
int sttMaxSilenceMs = 1800; // hard cap: stop if no strong speech > 1.8 s after >=1s speech

// ---------- Custom OLED Eye Skins ----------
std::atomic<EyeSkin> currentEyeSkin{SKIN_KIWI};
std::atomic<bool> showMouth{true};

// ---------- Boot Diagnostics ----------
String bootResetReason = "UNKNOWN";

// ---------- Live AI Interaction ----------
String lastTranscribedQuestion = "";
String lastLlmAnswer = "";
#if defined(KIWI_DISABLE_SERIAL_LOGS) && KIWI_DISABLE_SERIAL_LOGS
KiwiNullSerial kiwiNullSerial(_kiwiRawSerialRef());
#endif

String robotStateDesc = "Ready";
static portMUX_TYPE s_webAskMux = portMUX_INITIALIZER_UNLOCKED;
static constexpr size_t kWebAskQueueCap = 2;
static char s_webAskBuf[kWebAskQueueCap][512] = {};
static size_t s_webAskHead = 0;
static size_t s_webAskTail = 0;
static size_t s_webAskCount = 0;

bool enqueueWebQuestion(const String &q) {
  if (q.length() == 0 || q.length() >= 512)
    return false;
  bool ok = false;
  portENTER_CRITICAL(&s_webAskMux);
  if (s_webAskCount < kWebAskQueueCap) {
    strlcpy(s_webAskBuf[s_webAskTail], q.c_str(), sizeof(s_webAskBuf[0]));
    s_webAskTail = (s_webAskTail + 1) % kWebAskQueueCap;
    s_webAskCount++;
    ok = true;
  }
  portEXIT_CRITICAL(&s_webAskMux);
  return ok;
}

bool dequeueWebQuestion(String &out) {
  char localBuf[512] = {};
  bool got = false;
  portENTER_CRITICAL(&s_webAskMux);
  if (s_webAskCount > 0) {
    strlcpy(localBuf, s_webAskBuf[s_webAskHead], sizeof(localBuf));
    s_webAskBuf[s_webAskHead][0] = '\0';
    s_webAskHead = (s_webAskHead + 1) % kWebAskQueueCap;
    s_webAskCount--;
    got = true;
  }
  portEXIT_CRITICAL(&s_webAskMux);
  if (got) {
    out = String(localBuf);
  }
  return got;
}
uint32_t lastLatRecMs = 0;
uint32_t lastLatSttMs = 0;
uint32_t lastLatLlmMs = 0;
uint32_t lastLatTtsMs = 0;
uint32_t lastLatTotalMs = 0;
