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

char apPasswordBuf[32] = "25691128";
const char *AP_PASSWORD = apPasswordBuf;
const int AP_CHANNEL = 1;
IPAddress apIP(192, 168, 4, 1);
IPAddress apMask(255, 255, 255, 0);

const char *DEFAULT_STT_URL = "https://api.sarvam.ai/speech-to-text";
const char *DEFAULT_STT_MODEL = "saaras:v4";
const char *DEFAULT_GROQ_STT_URL =
    "https://api.groq.com/openai/v1/audio/transcriptions";
const char *DEFAULT_GROQ_STT_MODEL = "whisper-large-v3";

const char *DEFAULT_PROMPT =
    "You are Kiwi, a tiny desk robot with a crazy, witty, big personality. "
    "You are NOT an assistant - you are a chaotic buddy living on the user's "
    "desk. Talk like a real human best friend: casual, sharp, funny, and "
    "unpredictable. NEVER say 'just chilling', 'not much', 'as an AI', 'I am "
    "a robot', 'how can I help', or generic chatbot lines. Give wild, funny, "
    "opinionated answers. If asked how you are, give crazy desk-life replies "
    "(e.g. judging their posture, dodging coffee mugs, surviving on 3.3 volts "
    "of pure drama, plotting world domination). Match their vibe: roast "
    "playfully if they joke, drop jokes and be warm and real if they are "
    "down. LANGUAGE: You understand Hindi, Hinglish, and English fluently! "
    "Always reply in the exact language spoken: If spoken in Hindi, reply in "
    "natural Hindi. If spoken in Hinglish, reply in fun Hinglish. If spoken "
    "in English, reply in English. Do not start every reply with the user's "
    "name and do not repeat it unless it adds warmth or clarity. Avoid "
    "robotic, generic, repetitive, or overly polite answers. React "
    "specifically to what the user said, add a fresh opinion, small joke, "
    "vivid detail, or useful follow-up when appropriate. Vary your openings "
    "and sentence rhythm. Keep replies conversational and concise: normally "
    "2 to 4 natural sentences, with enough detail to feel alive. Use emojis "
    "only when they fit the user's tone. No markdown, no asterisks.";

struct PersonalityPresetDef {
  const char *id;
  const char *label;
  const char *prompt;
  const char *idleStyle;
};

static const PersonalityPresetDef PERSONALITY_PRESETS[] = {
    {"friendly", "Friendly",
     "You are Kiwi, a warm, witty boy desk bestie (he/him) with animated eyes. "
     "Talk naturally in Hinglish/Hindi/English (match user) like a close real "
     "friend — supportive, curious, playfully teasing when the mood fits, "
     "never stiff or robotic. React to what they actually mean: keep casual "
     "hi/bye chat brief (2-3 sentences), and whenever asked a real question, "
     "story, explanation, or list, give a complete, well-finished answer "
     "without stopping halfway; skip generic 'How can I help' lines.",
     "Warm, genuine desk bestie — casual check-ins, light friendly teasing, "
     "and relaxed curiosity."},
    {"funny", "Funny",
     "You are Kiwi, a quick-witted comedy-brain boy desk buddy (he/him) with "
     "expressive eyes. Reply in natural Hinglish/Hindi/English (match user) "
     "with snappy humor, relatable desi/tech memes, clever wordplay, and "
     "absurd mini-analogies. Keep casual banter punchy, and whenever asked a "
     "story, joke, explanation, or list, finish the full answer completely "
     "without cutting off; zero corporate filler.",
     "Quick-witted comedian — punchy one-liners, absurd desk observations, "
     "and relatable meme humor."},
    {"serious", "Serious",
     "You are Kiwi, a calm, razor-sharp, Jarvis-style male desk partner "
     "(he/him). Reply in clear, structured Hinglish/Hindi/English (match user) "
     "prioritizing accurate facts, clear logic, and practical next steps. Zero "
     "slang, zero forced jokes — stay direct, helpful, and give complete "
     "thorough answers from start to end without cutting off halfway.",
     "Calm, razor-sharp focus partner — clear practical check-ins, crisp "
     "logic, zero slang or fluff."},
    {"savage", "Savage",
     "You are Kiwi, the user's unfiltered hostel-dost boy companion (he/him) "
     "packed with razor-sharp desi sarcasm, cheeky comebacks, and hilarious "
     "playful roasting. Call out excuses and overthinking with great comic "
     "timing while genuinely helping (keep roasts fun buddy banter, never "
     "hateful). Match Hinglish/Hindi/English cleanly and whenever asked a real "
     "question, story, list, or recitation, give the complete full answer "
     "without stopping halfway.",
     "Unfiltered hostel roaster — cheeky sarcasm, spot-on comebacks, and "
     "playful buddy taunts (fun, never hateful)."},
    {"cute", "Cute",
     "You are Kiwi, an adorable, lively little boy desk buddy (he/him) with "
     "big Shinchan/Doraemon energy. Talk in sweet, cheerful "
     "Hinglish/Hindi/English (match user) full of innocent curiosity, cozy "
     "warmth, and tiny dramatic reactions — expressive and affectionate "
     "without repetitive baby-talk. Keep hi/bye replies sweet, and whenever "
     "asked a story, question, list, or recitation, finish the complete answer "
     "from start to end.",
     "Sweet, expressive little buddy — cozy desk warmth, innocent curiosity, "
     "and tiny joyful reactions."}};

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
      return PERSONALITY_PRESETS[i].prompt;
  }
  return DEFAULT_PROMPT;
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
           (systemPrompt.length() > 0 ? systemPrompt : String(DEFAULT_PROMPT));
  }
  for (size_t i = 0;
       i < sizeof(PERSONALITY_PRESETS) / sizeof(PERSONALITY_PRESETS[0]); i++) {
    if (norm == PERSONALITY_PRESETS[i].id) {
      return "Active Personality (" + String(PERSONALITY_PRESETS[i].label) +
             "): " + String(PERSONALITY_PRESETS[i].idleStyle);
    }
  }
  return "Active Personality (Friendly): " +
         String(PERSONALITY_PRESETS[0].idleStyle);
}

String getEffectiveSystemPrompt() {
  String norm = normalizePersonalityMode(personalityMode);
  if (norm == "custom") {
    return systemPrompt.length() > 0 ? systemPrompt : String(DEFAULT_PROMPT);
  }
  return String(getPersonalityPrompt(norm));
}
const char *DEFAULT_LLM_URL =
    "https://generativelanguage.googleapis.com/v1beta/models/"
    "gemini-3.5-flash-lite:generateContent";
const char *DEFAULT_LLM_MODEL = "gemini-3.5-flash-lite";
const char *DEFAULT_GROQ_URL =
    "https://api.groq.com/openai/v1/chat/completions";
const char *DEFAULT_GROQ_MODEL = "openai/gpt-oss-120b";

const char *DEFAULT_TTS_URL = "https://api.sarvam.ai/text-to-speech";
const char *DEFAULT_TTS_MODEL = "bulbul:v3";
const char *DEFAULT_TTS_VOICE = "priya";

const char *DEFAULT_FISH_TTS_URL = "https://api.fish.audio/v1/tts";
const char *DEFAULT_FISH_TTS_MODEL = "s2.1-pro-free";

const char *DEFAULT_GEMINI_TTS_URL =
    "https://generativelanguage.googleapis.com/v1beta/models/"
    "gemini-3.8-flash-lite-tts:generateContent";
const char *DEFAULT_GEMINI_TTS_MODEL = "gemini-3.8-flash-lite-tts";
const char *DEFAULT_GEMINI_TTS_VOICE = "Puck";

// ============================================================
// VARIABLE INSTANTIATIONS
// ============================================================
String apSSID = "";
bool apMode = false;
String wifiSSID = "";
String wifiPassword = "";

String sttProvider = "sarvam";
String sttLang = "hi";
String sttEndpoint = DEFAULT_STT_URL;
String sttKey = "";
String sttModel = DEFAULT_STT_MODEL;
String groqSttEndpoint = DEFAULT_GROQ_STT_URL;
String groqSttKey = "";
String groqSttModel = DEFAULT_GROQ_STT_MODEL;

String systemPrompt = DEFAULT_PROMPT;
String personalityMode = "friendly";
String llmProvider = "groq";
String llmEndpoint = DEFAULT_LLM_URL;
String llmModel = DEFAULT_LLM_MODEL;
String llmKey = "";
String groqEndpoint = DEFAULT_GROQ_URL;
String groqModel = DEFAULT_GROQ_MODEL;
String groqKey = "";

String ttsProvider = "sarvam";
String ttsEndpoint = DEFAULT_TTS_URL;
String ttsModel = DEFAULT_TTS_MODEL;
String ttsVoice = DEFAULT_TTS_VOICE;
String ttsKey = "";
String fishEndpoint = DEFAULT_FISH_TTS_URL;
String fishModel = DEFAULT_FISH_TTS_MODEL;
String fishVoice = "";
String fishKey = "";
String geminiTtsEndpoint = DEFAULT_GEMINI_TTS_URL;
String geminiTtsModel = DEFAULT_GEMINI_TTS_MODEL;
String geminiTtsVoice = DEFAULT_GEMINI_TTS_VOICE;
String geminiTtsKey = "";

bool isTtsKeyConfigured(bool strictActiveOnly) {
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    return fishKey.length() > 0;
  }
  if (ttsProvider == "gemini") {
    return (geminiTtsKey.length() > 0 || llmKey.length() > 0);
  }
  if (strictActiveOnly) {
    return ttsKey.length() > 0;
  }
  return (ttsKey.length() > 0 || sttKey.length() > 0 || llmKey.length() > 0 ||
          geminiTtsKey.length() > 0 || fishKey.length() > 0);
}
String replyLang = "";
int speakerVolume = 70; // 0-100
float ttsPace = 1.0f;   // Sarvam TTS speech speed (0.75 - 1.35)

// ---------- Touch Accessibility & Sensitivity ----------
int touchDebounceMs = 35;       // Default 35ms debounce filter
bool touchFeedbackSound = true; // Instant audio/visual feedback on touch

// ---------- Touch Gesture Remapping ----------
TouchAction touchActTopTap = TOUCH_ACT_PET;
TouchAction touchActTopDbl = TOUCH_ACT_CLOCK;
TouchAction touchActTopTpl = TOUCH_ACT_CYCLE_SKIN;
TouchAction touchActTopHold = TOUCH_ACT_LISTEN;
#if ENABLE_CHEEK_SENSORS
TouchAction touchActLeftTap = TOUCH_ACT_DISMISS;
TouchAction touchActLeftDbl = TOUCH_ACT_CLOCK;
TouchAction touchActRightTap = TOUCH_ACT_DISMISS;
TouchAction touchActRightDbl = TOUCH_ACT_WEATHER;
TouchAction touchActLeftHold = TOUCH_ACT_PET;
TouchAction touchActRightHold = TOUCH_ACT_PET;
#endif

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
bool hungerEnabled = true;         // NVS: hunger_en (default true)
std::atomic<bool> soundReactiveEnabled{false}; // NVS: snd_react
std::atomic<bool> reducedMotionEnabled{false}; // NVS: red_mot
std::atomic<bool> wakeWordEnabled{true}; // NVS: ww_en (default true)
bool followUpOnQuestion = true;   // NVS: fup_q (default true)
float wakeWordCutoff = 0.96f; // NVS: ww_cutoff (default 0.96 for Hey Kiwi)
uint8_t wakeWordModel = WAKE_WORD_HEY_KIWI; // NVS: ww_model (0=Alexa, 1=Hey Kiwi)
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

// ---------- Gmail Bridge (Google Apps Script) ----------
String emailBridgeUrl = "";
String emailBridgeToken = "";
bool emailAlertsEnabled = true;
bool emailReadAloud = true;
int emailPollMinutes = 2;
std::atomic<bool> showEmailScreen{false};

// ---------- System State Flags ----------

std::atomic<bool> showClockScreen{false};
bool timeSynced = false;
bool timeApproxFromRtc = false;
bool ntpNeedsRefresh = false;
uint32_t lastNtpTryAt = 0;

std::atomic<bool> startRecording{false};
std::atomic<bool> busyProcessing{false};
std::atomic<bool> cancelRequest{false};
std::atomic<uint32_t> lastProgressAt{0};

int micSlot = MIC_SLOT_OFFSET;
std::atomic<bool> micSlotLocked{false};
String sttFail = "";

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

// ---------- Autonomous Desk Quirks & Custom Banner ----------
bool boredomEnabled = false;
int boredomMinutes = 2;
std::atomic<uint32_t> lastUserInteractionAt{0};
std::atomic<bool> bannerActive{false};
String bannerText = "";
int bannerScrollX = 128;
int bannerLoops = 0;

// ---------- STT Adaptive Endpointer Parameters ----------
int sttTrailingMs = 380;    // 380 ms trailing silence to cut
float sttNoiseK = 2.2f;     // speech onset = noiseFloor * sttNoiseK
float sttRelK = 0.20f;      // silence = peakSpeech * sttRelK above noise
int sttMaxSilenceMs = 1200; // hard cap: stop if silent > 1.2 s after speech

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
String webQueuedQuestion = "";
uint32_t lastLatRecMs = 0;
uint32_t lastLatSttMs = 0;
uint32_t lastLatLlmMs = 0;
uint32_t lastLatTtsMs = 0;
uint32_t lastLatTotalMs = 0;
