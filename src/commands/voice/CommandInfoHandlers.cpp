#include "commands/voice/CommandHandler.h"
#include "games/GamesMenu.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "behavior/state/FestivalCalendar.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "face/emotions/MoodState.h"
#include "memory/MemoryService.h"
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

static String mapHindiCityToEnglish(const String &raw) {
  static const struct {
    const char *hi;
    const char *en;
  } kMap[] = {
      {"मुंबई", "Mumbai"},         {"बॉम्बे", "Mumbai"},
      {"दिल्ली", "Delhi"},         {"नई दिल्ली", "New Delhi"},
      {"कोलकाता", "Kolkata"},      {"चेन्नई", "Chennai"},
      {"बेंगलुरु", "Bengaluru"},   {"बैंगलोर", "Bengaluru"},
      {"बंगलौर", "Bengaluru"},     {"हैदराबाद", "Hyderabad"},
      {"पुणे", "Pune"},            {"जयपुर", "Jaipur"},
      {"अहमदाबाद", "Ahmedabad"},   {"लखनऊ", "Lucknow"},
      {"नोएडा", "Noida"},          {"गुड़गांव", "Gurgaon"},
      {"गुरुग्राम", "Gurugram"},    {"चंडीगढ़", "Chandigarh"},
      {"भोपाल", "Bhopal"},         {"इंदौर", "Indore"},
      {"पटना", "Patna"},           {"गोवा", "Goa"},
      {"आगरा", "Agra"},            {"वाराणसी", "Varanasi"},
      {"बनारस", "Varanasi"},       {"सूरत", "Surat"},
      {"कानपुर", "Kanpur"},        {"नागपुर", "Nagpur"},
      {"शिमला", "Shimla"},         {"मनाली", "Manali"},
      {"देहरादून", "Dehradun"},    {"लंदन", "London"},
      {"दुबई", "Dubai"},           {"टोक्यो", "Tokyo"},
      {"न्यूयॉर्क", "New York"},    {"पेरिस", "Paris"},
      {"सिंगापुर", "Singapore"},   {"बैंकॉक", "Bangkok"},
  };
  for (size_t i = 0; i < sizeof(kMap) / sizeof(kMap[0]); i++) {
    if (raw == kMap[i].hi)
      return String(kMap[i].en);
  }
  return raw;
}

static String extractRequestedCity(const String &q) {
  String city = "";
  auto cleanCity = [](String s) -> String {
    s.trim();
    // Strip trailing punctuation / helper words
    while (s.endsWith("?") || s.endsWith("!") || s.endsWith(".") ||
           s.endsWith(",") || s.endsWith("।")) {
      s.remove(s.length() - 1);
      s.trim();
    }
    static const char *const kStripPrefixes[] = {
        "bhai ", "yaar ", "are ", "hey kiwi ", "kiwi ", "batao ", "tell me ",
        "what is ", "whats ", "what's ", "how is ", "aaj ", "abhi ", "currently ",
        " भाई ", "भाई ", "यार ", "अरे ", "आज ", "अभी "};
    bool changed = true;
    while (changed) {
      changed = false;
      for (const char *p : kStripPrefixes) {
        if (s.startsWith(p)) {
          s = s.substring(strlen(p));
          s.trim();
          changed = true;
        }
      }
    }
    static const char *const kStripSuffixes[] = {
        " today", " now", " right now", " currently", " aaj", " abhi",
        " kya hai", " kaisa hai", " kitna hai", " batao", " mein", " me"};
    changed = true;
    while (changed) {
      changed = false;
      for (const char *sfx : kStripSuffixes) {
        if (s.endsWith(sfx)) {
          s = s.substring(0, s.length() - strlen(sfx));
          s.trim();
          changed = true;
        }
      }
    }
    if (s.length() < 2 || s.length() > 36)
      return "";
    // Ignore generic non-city words
    if (s == "bahar" || s == "outside" || s == "here" || s == "aaj" ||
        s == "today" || s == "abhi" || s == "now" || s == "city" ||
        s == "mera" || s == "mere" || s == "yaha" || s == "yahan" ||
        s == "wahan" || s == "ghar" || s == "room" || s == "kamre" ||
        s == "बाहर" || s == "आज" || s == "अभी" || s == "यहाँ" || s == "शहर") {
      return "";
    }
    return mapHindiCityToEnglish(s);
  };

  // Pattern 1: English "weather/temp/temperature in/of <city>"
  static const char *const kInMarkers[] = {
      "weather in ", "temperature in ", "temp in ", "mausam in ",
      "weather of ", "temperature of ", "temp of ", "weather at ",
      "temperature at ", "temp at "};
  for (const char *m : kInMarkers) {
    int idx = q.indexOf(m);
    if (idx >= 0) {
      city = cleanCity(q.substring(idx + (int)strlen(m)));
      if (city.length())
        return city;
    }
  }

  // Pattern 2: Hinglish/Hindi "<city> ka/me/mein मौसम/temperature/..."
  static const char *const kKaMarkers[] = {
      " ka mausam", " ka mosam", " ka weather", " ka temperature", " ka temp",
      " ka taapmaan", " me mausam", " mein mausam", " me temperature",
      " mein temperature", " me temp", " mein temp", " me weather",
      " mein weather", " का मौसम", " का वेदर", " का तापमान",
      " का टेंपरेचर", " का टेंप्रेचर", " का टेम्परेचर",
      " का weather", " का temp", " का temperature",
      " में मौसम", " में तापमान", " में टेंपरेचर", " में वेदर",
      " में weather", " में temp", " में temperature"};
  for (const char *m : kKaMarkers) {
    int idx = q.indexOf(m);
    if (idx > 0) {
      city = cleanCity(q.substring(0, idx));
      if (city.length())
        return city;
    }
  }
  return "";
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

  String requestedCity = extractRequestedCity(q);

  // Strong weather triggers
  bool isWeather = (requestedCity.length() > 0) || hasAny(
      q, {"weather", "mausam", "mosam", "मौसम", "forecast", "aaj ka mausam",
          "how is the weather", "current weather", "outside weather",
          "weather update", "weather report", "weather forecast", "वेदर",
          "आज का वेदर", "वेदर क्या", "मौसम कैसा", "weather kya", "kya mausam"});

  // Conditional triggers: temp, temperature, barish, rain, garmi, thand
  if (!isWeather) {
    if (hasWord(q, {"temp", "temperature", "taapmaan", "barish", "rain",
                    "garmi", "thand"}) ||
        hasAny(q, {"तापमान", "बारिश", "गर्मी", "ठंड", "ठंडी", "टेंपरेचर",
                   "टेंप्रेचर", "टेम्परेचर"})) {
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

  bool isHindi = (sttLang == "hi" || containsDevanagari(qIn) ||
                  hasAny(q, {"mausam", "mosam", "मौसम", "वेदर", "ka ", "kya"}));

  // If user asked about a specific city other than the home city, fetch it live
  if (requestedCity.length() > 0) {
    String homeLower = weatherCity;
    homeLower.toLowerCase();
    String reqLower = requestedCity;
    reqLower.toLowerCase();
    if (homeLower.length() == 0 || homeLower.indexOf(reqLower) < 0) {
      Serial.printf("[CMD] live weather requested for city: '%s'\n",
                    requestedCity.c_str());
      setEmotion(EMOTION_THINKING);
      String foundCity, foundDesc;
      float foundTemp = 0.0f;
      if (fetchWeatherForCity(requestedCity, foundCity, foundTemp, foundDesc)) {
        String voiceReply = isHindi
            ? (foundCity + " mein mausam " + foundDesc + " hai, aur taapmaan " +
               String((int)round(foundTemp)) + " degree Celsius hai.")
            : ("The weather in " + foundCity + " is " + foundDesc + " and " +
               String((int)round(foundTemp)) + " degrees Celsius.");
        setEmotion(EMOTION_SPEAKING);
        speakText(voiceReply);
        setEmotion(EMOTION_IDLE);
        returnIdleAt = 0;
        return true;
      }
      // City lookup failed -> give an honest helpful message instead of wrong city
      String failReply = (WiFi.status() != WL_CONNECTED)
          ? (isHindi ? "Abhi Wi-Fi connected nahi hai, isliye weather nahi dekh paa raha."
                     : "Wi-Fi is offline, so I cannot fetch that city's weather right now.")
          : (isHindi ? (requestedCity + " ka live mausam abhi nahi mil paya.")
                     : ("I could not fetch the live weather for " + requestedCity + " right now."));
      setEmotion(EMOTION_CONFUSED);
      speakText(failReply);
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      return true;
    }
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
// COMMAND: ZERO-LLM INSTANT LOCAL ANSWERS (<50ms, works offline)
// ============================================================
bool handleLocalInfoCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)
  bool useDev = (ttsProvider == "gnani" || ttsProvider == "gnani_realtime" ||
                 ttsProvider == "azure");
  bool isHi = containsDevanagari(qIn) || sttLang == "hi" ||
              hasAny(q, {"mera", "meri", "mere", "tumhara", "kya hai", "kitne",
                         "kaunsa", "kab hai", "agla", "naam", "मूड", "रिमाइंडर",
                         "त्योहार", "नाम"});

  String reply = "";

  // 1. Owner name
  if (hasAny(q, {"mera naam kya", "what is my name", "whats my name",
                 "who am i", "मेरा नाम क्या", "मेरा नाम बताओ"})) {
    String owner = getOwnerName();
    owner.trim();
    if (owner.length() > 0) {
      reply = useDev ? ("तुम्हारा नाम " + owner + " है!")
                     : (isHi ? ("Tumhara naam " + owner + " hai!")
                             : ("Your name is " + owner + "!"));
    } else {
      reply = useDev ? "मुझे अभी तुम्हारा नाम पता नहीं है, बता दो!"
                     : (isHi ? "Mujhe abhi tumhara naam nahi pata, bata do!"
                             : "I do not know your name yet. Tell me!");
    }
  }
  // 1b. Who built / created Kiwi -> always credit ownerName (never LLM vendor)
  else if (hasAny(q, {"kisne banaya", "kisne build", "kisne create",
                      "who made you", "who built you", "who created you",
                      "your creator", "your maker", "तुम्हे किसने",
                      "तुम्हें किसने", "किसने बनाया", "किसने बिल्ड"})) {
    String owner = getOwnerName();
    owner.trim();
    if (owner.length() > 0) {
      reply = useDev ? ("मुझे " + owner + " ने बनाया है!")
                     : (isHi ? ("Mujhe " + owner + " ne banaya hai!")
                             : (owner + " built and created me!"));
    } else {
      reply = useDev ? "मुझे मेरे मालिक ने बनाया है!"
                     : (isHi ? "Mujhe mere owner ne banaya hai!"
                             : "My owner built and created me!");
    }
  }
  // 2. Active mood
  else if (hasAny(q, {"mera mood", "tumhara mood", "how are you feeling",
                      "what is your mood", "whats your mood", "your mood",
                      "मूड कैसा", "कैसा महसूस"})) {
    MoodBucket b = moodGetBucket();
    const char *mName = moodBucketName(b);
    reply = useDev ? ("अभी मेरा मूड " + String(mName) + " है।")
                   : (isHi ? ("Abhi mera mood " + String(mName) + " hai.")
                           : ("Right now my mood is " + String(mName) + "."));
  }
  // 3. Active reminders count / summary
  else if (hasAny(q, {"kitne reminder", "how many reminder", "my reminders",
                      "list reminder", "reminders batao", "कितने रिमाइंडर",
                      "कौन से रिमाइंडर"})) {
    int cnt = getActiveReminderCount();
    if (cnt <= 0) {
      reply = useDev ? "अभी कोई रिमाइंडर सेट नहीं है।"
                     : (isHi ? "Abhi koi reminder set nahi hai."
                             : "You have no active reminders right now.");
    } else {
      String summary = getRemindersSummary(isHi);
      reply = useDev
                  ? ("अभी " + String(cnt) + " रिमाइंडर सेट हैं। " + summary)
                  : (isHi ? ("Abhi " + String(cnt) + " reminder set hain. " + summary)
                          : ("You have " + String(cnt) + " active reminders. " + summary));
    }
  }
  // 4. Next festival
  else if (hasAny(q, {"next festival", "agla festival", "agla tyohar",
                      "agle tyohar", "अगला त्योहार", "त्योहार कब है",
                      "festival kab hai"})) {
    struct tm ti;
    if (timeSynced && getLocalTime(&ti, 10)) {
      int daysAway = -1;
      FestivalId f = festivalNextAfter(ti.tm_year + 1900, ti.tm_mon + 1,
                                       ti.tm_mday, 0, 0, 365, &daysAway);
      if (f != FEST_NONE && daysAway >= 0) {
        const FestivalInfo *info = festivalInfo(f);
        String fname = info ? String(info->name) : String("Festival");
        reply = useDev
                    ? ("अगला त्योहार " + fname + " है, " + String(daysAway) +
                       " दिन बाद।")
                    : (isHi ? ("Agla tyohar " + fname + " hai, " +
                               String(daysAway) + " din baad.")
                            : ("The next festival is " + fname + ", in " +
                               String(daysAway) + " days."));
      }
    }
    if (reply.length() == 0) {
      reply = useDev ? "अभी समय सिंक नहीं है, त्योहार नहीं देख पा रहा।"
                     : (isHi ? "Abhi time sync nahi hai, festival nahi dekh paa raha."
                             : "Time is not synced yet, so I cannot check the next festival.");
    }
  }
  // 5. Active AI stack / provider status
  else if (hasAny(q, {"kaunsa llm", "kaunsa tts", "kaunsa model", "which llm",
                      "which tts", "which model", "provider status",
                      "कौन सा मॉडल", "कौन सा प्रोवाइडर"})) {
    reply = useDev
                ? ("अभी एलएलएम " + llmProvider + ", एसटीटी " + sttProvider +
                   ", और टीटीएस " + ttsProvider + " चल रहा है।")
                : (isHi ? ("Abhi LLM " + llmProvider + ", STT " + sttProvider +
                           ", aur TTS " + ttsProvider + " chal raha hai.")
                        : ("I am using " + llmProvider + " for LLM, " +
                           sttProvider + " for STT, and " + ttsProvider +
                           " for TTS."));
  }

  if (reply.length() == 0)
    return false;

  Serial.printf("[CMD] local_info instant reply len=%u\n", (unsigned)reply.length());
  if (speakerVolume > 0 && !audioIsMuted()) {
    setEmotion(EMOTION_HAPPY);
    speakText(reply);
    setEmotion(EMOTION_IDLE);
  }
  returnIdleAt = 0;
  return true;
}

// ============================================================
// COMMAND: VOLUME FAST-PATH (<50ms)
// ============================================================
