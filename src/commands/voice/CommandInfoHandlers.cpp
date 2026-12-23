#include "commands/voice/CommandHandler.h"
#include "games/GamesMenu.h"
#include "commands/actions/ActionExecutor.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "face/idle/FaceIdle.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "integrations/MusicStreamService.h"
#include "integrations/WeatherService.h"
#include "integrations/AqiService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include <Preferences.h>
#include <WiFi.h>

// ============================================================
// LOCAL VOICE COMMAND PARSER - WORD BOUNDARY HELPERS
// ============================================================

static inline bool isBoundaryChar(char c) {
  if (c == '\0' || c == ' ' || c == '\t' || c == '\r' || c == '\n')
    return true;
  unsigned char uc = (unsigned char)c;
  if (uc < 0x20 || (ispunct(uc) != 0))
    return true;
  return false;
}


bool matchWord(const String &s, const char *word) {
  if (!word || !word[0])
    return false;
  const int wlen = (int)strlen(word);
  const int slen = (int)s.length();
  if (wlen > slen)
    return false;

  // Use C-string strstr directly to avoid temporary String(word) heap/SSO allocs
  const char *buf = s.c_str();
  const char *p = buf;
  while ((p = strstr(p, word)) != nullptr) {
    const int idx = (int)(p - buf);
    bool leftBoundary = (idx == 0) || isBoundaryChar(buf[idx - 1]);
    bool rightBoundary = (idx + wlen >= slen) || isBoundaryChar(buf[idx + wlen]);
    if (leftBoundary && rightBoundary) {
      return true;
    }
    p += 1;
  }
  return false;
}

bool hasWord(const String &s, std::initializer_list<const char *> words) {
  for (const char *w : words) {
    if (matchWord(s, w))
      return true;
  }
  return false;
}

bool hasAny(const String &s, std::initializer_list<const char *> words) {
  const char *buf = s.c_str();
  for (const char *w : words) {
    if (w && strstr(buf, w) != nullptr)
      return true;
  }
  return false;
}

// ============================================================
// COMMAND: TIME / CLOCK
// ============================================================
// Helper avoids redundant heap copy + lowercasing when caller already normalized qIn
bool handleTimeCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // If query is about a timer or alarm, do NOT intercept as clock!
  if (hasAny(q, {"timer", "countdown", "alarm", "alaram", "टाइमर", "अलार्म",
                 "काउन्टडाउन", "काउंटडाउन"}))
    return false;

  // Negative filter: Prevent non-clock general questions and conversational
  // queries from being hijacked
  if (hasAny(q,
             {"how much time", "kitna time",    "kitna samay",  "time lagta",
              "time lagega",   "time travel",   "first time",   "all time",
              "every time",    "long time",     "take time",    "waste time",
              "pass time",     "speed of",      "history of",   "meaning of",
              "define",        "explain",       "why do",       "why does",
              "why is",        "tell me about", "watch this",   "watch movie",
              "watch video",   "can you watch", "please watch", "smart watch",
              "wrist watch"})) {
    return false;
  }

  // Positive explicit time query phrases
  bool isTime = hasAny(q, {"what time",
                           "what's the time",
                           "whats the time",
                           "what is the time",
                           "what time is it",
                           "tell me time",
                           "tell the time",
                           "show time",
                           "show clock",
                           "current time",
                           "time now",
                           "time right now",
                           "time kya",
                           "kya time",
                           "time kya hua",
                           "time kya hua hai",
                           "kya time hua",
                           "kya time hua hai",
                           "kitna baja",
                           "kitne baje",
                           "kitne baje hain",
                           "kitna baj raha",
                           "kitna baj raha hai",
                           "abhi kitna",
                           "abhi time",
                           "abhi kya time",
                           "samay kya",
                           "kya samay",
                           "samay batao",
                           "time batao",
                           "time bolo",
                           "ghadi dikhao",
                           "time check",
                           "समय क्या",
                           "क्या समय",
                           "समय बताओ",
                           "टाइम बताओ",
                           "टाइम क्या",
                           "कितना बजा",
                           "कितने बजे",
                           "अभी समय"});

  // Short direct queries (e.g. "time", "clock", "samay", "ghadi")
  if (!isTime && q.length() <= 20) {
    isTime = hasWord(q, {"time", "clock", "samay", "samey", "taim", "ghadi"}) ||
             hasAny(q, {"समय", "टाइम", "घड़ी", "घडी"});
  }

  if (!isTime)
    return false;

  Serial.println("[CMD] Fast-path: time -> show clock & speak");
  if (!timeSynced && WiFi.status() == WL_CONNECTED)
    syncTimeFromNTP();

  showWeatherScreen = false;
  weatherScreenUntil.store(0);
  showClockScreen = true;
  clockScreenUntil.store(millis() + 9000UL);
  updateDisplayBrightnessMode();
  soundClock();

  struct tm timeinfo;
  if (getLocalTime(&timeinfo, 500)) {
    int hour12 = timeinfo.tm_hour % 12;
    if (hour12 == 0)
      hour12 = 12;
    const char *ampm = (timeinfo.tm_hour >= 12) ? "PM" : "AM";
    String timeSpeech;
    if (sttLang == "hi" || containsDevanagari(qIn) ||
        hasAny(q, {"samay", "kya", "baja", "baje", "hua", "समय", "टाइम"})) {
      timeSpeech = "Abhi " + String(hour12) + " bajke " +
                   String(timeinfo.tm_min) + " minute ho rahe hain.";
    } else {
      timeSpeech = "It is " + String(hour12) + ":" +
                   ((timeinfo.tm_min < 10) ? "0" : "") +
                   String(timeinfo.tm_min) + " " + String(ampm) + ".";
    }
    setEmotion(EMOTION_SPEAKING);
    speakText(timeSpeech);
    setEmotion(EMOTION_IDLE);
  } else {
    speakText("Time sync nahi hua hai.");
    setEmotion(EMOTION_IDLE);
  }

  // Non-blocking auto-dismiss after ~4s post-speech (touch cancels early via TouchController)
  if (showClockScreen) {
    clockScreenUntil.store(millis() + 4000UL);
  }
  returnIdleAt = 0;
  return true;
}

// ============================================================
// COMMAND: AQI (Indian CPCB scale, approx via Open-Meteo CAMS)
// ============================================================
bool handleAqiCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // F74: reject essay/causes questions and require local/current intent (never bare "pollution")
  if (hasAny(q, {"aqi kya hota", "what is aqi", "what does aqi",
                 "aqi ka matlab", "definition", "explain", "formula",
                 "how is aqi", "aqi kaise", "kyu hota", "why is aqi",
                 "essay", "paragraph", "speech", "karan", "causes",
                 "effects", "types of", "par essay", "ke karan"})) {
    return false;
  }

  bool hasLocalPollutIntent =
      hasAny(q, {"pollution", "pradushan", "प्रदूषण"}) &&
      (hasWord(q, {"aaj", "abhi", "today", "now", "kitna", "level", "index",
                   "score", "delhi", "mumbai", "yahan", "here"}) ||
       (weatherCity.length() > 0 && q.indexOf(weatherCity) >= 0));
  bool isAqi =
      hasAny(q, {"aqi", "air quality", "hawa kaisi", "hawa ka haal",
                 "hawa kesi", "हवा कैसी", "हवा का हाल", "एक्यूआई",
                 "एयर क्वालिटी"}) ||
      hasLocalPollutIntent;
  if (!isAqi)
    return false;

  Serial.println("[CMD] AQI requested");
  setEmotion(EMOTION_THINKING);
  if (shouldRefreshAqi(15UL * 60UL * 1000UL)) {
    fetchAqiAsync();
  }
  showClockScreen = false;
  clockScreenUntil.store(0);
  showWeatherScreen = true;
  weatherScreenUntil.store(millis() + 10000UL);
  updateDisplayBrightnessMode();
  soundWeather();

  bool hi = (sttLang == "hi" || containsDevanagari(qIn) ||
             hasAny(q, {"hawa", "pradushan", "प्रदूषण", "हवा", "kitna", "kaisi", "kesi"}));
  String voiceReply;
  if (!hasValidAqiData()) {
    if (hi) {
      voiceReply = (WiFi.status() != WL_CONNECTED)
                       ? "Abhi Wi-Fi connected nahi hai, AQI nahi dekh paa raha."
                       : "Abhi AQI ki jankari nahi mil paa rahi hai, thodi der baad poochna.";
    } else {
      voiceReply = (WiFi.status() != WL_CONNECTED)
                       ? "Wi-Fi is offline, so I cannot fetch the AQI right now."
                       : "I could not fetch the live AQI right now. Please try again in a moment.";
    }
  } else {
    int aqi = getAqiValue();
    const char *cat = getAqiCategoryName(aqi);
    triggerAqiLedFlash(aqi, 5000UL);
    if (hi) {
      voiceReply = weatherCity + " ka AQI " + String(aqi) + " hai, " +
                   String(cat) + ". " + getAqiAdvice(aqi, false);
    } else {
      voiceReply = "The AQI in " + weatherCity + " is " + String(aqi) + ", " +
                   String(cat) + ". " + getAqiAdvice(aqi, true);
    }
  }

  setEmotion(EMOTION_SPEAKING);
  speakText(voiceReply);
  setEmotion(EMOTION_IDLE);

  if (showWeatherScreen) {
    weatherScreenUntil.store(millis() + 5000UL);
  }
  returnIdleAt = 0;
  return true;
}

// ============================================================
// COMMAND: WEATHER
// ============================================================
bool handleWeatherCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Prevent science, educational, or biology questions from
  // being hijacked
  if (hasAny(q, {"why does it",
                 "why do",
                 "what causes",
                 "how does",
                 "how do",
                 "boiling",
                 "body temperature",
                 "human body",
                 "fever",
                 "sun",
                 "solar",
                 "water boils",
                 "acid rain",
                 "rainforest",
                 "rain water",
                 "process of",
                 "explain",
                 "definition",
                 "thermodynamics",
                 "difference between",
                 "cpu temp",
                 "gpu temp"})) {
    return false;
  }

  // Strong weather triggers
  bool isWeather = hasAny(
      q, {"weather", "mausam", "mosam", "मौसम", "forecast", "aaj ka mausam",
          "how is the weather", "current weather", "outside weather",
          "weather update", "weather report", "weather forecast", "वेदर",
          "आज का वेदर", "वेदर क्या", "मौसम कैसा", "weather kya", "kya mausam"});

  // Conditional triggers: temp, temperature, barish, rain, garmi, thand
  if (!isWeather) {
    if (hasWord(q, {"temp", "temperature", "taapmaan", "barish", "rain",
                    "garmi", "thand"}) ||
        hasAny(q, {"तापमान", "बारिश", "गर्मी", "ठंड", "ठंडी"})) {
      if (hasWord(q, {"outside", "today", "aaj", "bahar", "current", "now",
                      "city", "forecast", "degree", "here"}) ||
          hasAny(q, {"आज", "अभी", "बाहर", "शहर", "डिग्री"}) ||
          q.length() <= 25) {
        isWeather = true;
      }
    }
  }

  if (!isWeather)
    return false;

  // F74: never report current weather as tomorrow's / future forecast
  if (hasWord(q, {"kal", "tomorrow", "parso"}) ||
      hasAny(q, {"कल का", "परसों का", "tomorrow's"})) {
    bool hi = (sttLang == "hi" || containsDevanagari(qIn) ||
               hasAny(q, {"kal", "parso", "mausam", "मौसम"}));
    speakText(hi ? "Abhi mere paas sirf current mausam ka data hai, kal ka forecast available nahi hai."
                 : "I only have current weather right now; tomorrow's forecast is not available.");
    return true;
  }

  Serial.println("[CMD] weather requested");
  setEmotion(EMOTION_THINKING);
  if (shouldRefreshWeather(15UL * 60UL * 1000UL)) {
    fetchWeather();
  }
  showClockScreen = false;
  clockScreenUntil.store(0);
  showWeatherScreen = true;
  weatherScreenUntil.store(millis() + 10000UL);
  updateDisplayBrightnessMode();
  soundWeather();

  String voiceReply;
  if (!hasValidWeatherData()) {
    if (sttLang == "hi" || containsDevanagari(qIn) ||
        hasAny(q, {"mausam", "मौसम", "वेदर"})) {
      voiceReply = (WiFi.status() != WL_CONNECTED)
                       ? "Abhi Wi-Fi connected nahi hai, mausam nahi dekh paa raha."
                       : "Abhi live mausam ki jankari nahi mil paa rahi hai.";
    } else {
      voiceReply = (WiFi.status() != WL_CONNECTED)
                       ? "Wi-Fi is offline, so I cannot fetch the live weather right now."
                       : "I could not fetch the live weather right now.";
    }
  } else if (sttLang == "hi" || containsDevanagari(qIn) ||
             hasAny(q, {"mausam", "मौसम", "वेदर"})) {
    voiceReply = weatherCity + " mein mausam " + weatherDesc +
                 " hai, aur taapmaan " + String((int)round(weatherTemp)) +
                 " degree Celsius hai.";
  } else {
    voiceReply = "The weather in " + weatherCity + " is " + weatherDesc +
                 " and " + String((int)round(weatherTemp)) +
                 " degrees Celsius.";
  }
  setEmotion(EMOTION_SPEAKING);
  speakText(voiceReply);
  setEmotion(EMOTION_IDLE);

  // Non-blocking auto-dismiss after ~5s post-speech (touch cancels early via TouchController)
  if (showWeatherScreen) {
    weatherScreenUntil.store(millis() + 5000UL);
  }
  returnIdleAt = 0;
  return true;
}

// ============================================================
// ============================================================
bool handleGameCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q))
    return false;
  if (hasAny(q, {"dino game", "dino chalao", "dino khelo", "game khelo",
                 "play dino", "start dino", "games menu", "game menu"})) {
    gamesLaunchDino(false);
    return true;
  }
  return false;
}

// ============================================================
// COMMAND: VOLUME FAST-PATH (<50ms)
// ============================================================
