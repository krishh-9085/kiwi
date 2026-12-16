#include "commands/voice/CommandHandler.h"
#include "commands/actions/ActionExecutor.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "face/idle/FaceIdle.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/KiwiUsbHid.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "integrations/EmailService.h"
#include "integrations/MusicStreamService.h"
#include "integrations/WeatherService.h"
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
// COMMAND: GMAIL / EMAIL READER
// ============================================================
bool handleEmailCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Avoid catching general knowledge, compose, or email-address queries
  if (hasAny(q, {"what is email", "what is an email", "how does email",
                 "email kya hota", "gmail kya", "send email", "send an email",
                 "write email", "write an email", "email bhejo", "mail bhejo",
                 "email id", "email address", "gmail id", "create gmail",
                 "gmail account"})) {
    return false;
  }

  bool hasMailWord =
      hasWord(q, {"email", "emails", "gmail", "mail", "mails", "inbox",
                  "मेल", "मेल्स"}) ||
      hasAny(q, {"ईमेल", "ई-मेल", "इमेल", "जीमेल", "इनबॉक्स", "मेल।",
                 "मेल?", "मेल,"});
  if (!hasMailWord)
    return false;

  bool hasCheckReadIntent =
      hasWord(q, {"latest", "last", "new", "unread", "recent", "check", "read",
                  "open", "show", "tell", "summary", "summarize", "naya",
                  "nayi", "naye", "aakhri", "akhri", "pichla", "pichhla",
                  "padh", "padho", "parh", "parho", "sunao", "batao", "bata",
                  "dikhao", "aaya", "aya", "aayi", "ayi", "aaye", "aye",
                  "koi", "today", "aaj", "kitne", "count", "second", "2nd",
                  "third", "3rd", "fourth", "4th", "fifth", "5th", "doosra",
                  "dusra", "doosri", "dusri", "teesra", "tisra", "chautha",
                  "paanchva", "panchva", "next", "agla", "wala", "wali"}) ||
      hasAny(q, {"पढ़", "पढ", "नया", "नई", "नए", "आया", "आयी", "आई", "आए",
                 "बताओ", "बता", "चेक", "दिखाओ", "सुनाओ", "कोई", "कितने",
                 "ताजा", "ताज़ा", "आखिरी", "लेटेस्ट", "लास्ट", "पिछला",
                 "पिछले", "अंतिम", "रीसेंट", "दूसरा", "दूसरी", "सेकंड",
                 "सेकण्ड", "तीसरा", "तीसरी", "थर्ड", "चौथा", "फोर्थ",
                 "पांचवा", "पाँचवा", "फिफ्थ", "अगला", "वाला", "वाली"}) ||
      q.length() <= 24;
  if (!hasCheckReadIntent)
    return false;

  bool preferEn =
      (replyLang == "en") ||
      (sttLang == "en" && !containsDevanagari(qIn) &&
       !hasAny(q, {"naya", "nayi", "padh", "padho", "batao", "sunao", "aaya",
                   "aya", "koi", "mere", "mera", "kya", "doosra", "dusra",
                   "teesra", "agla"}));

  if (!isEmailBridgeConfigured()) {
    setEmotion(EMOTION_CONFUSED);
    String msg = preferEn
                     ? "Gmail Bridge is not configured yet. Add your Apps Script URL and token in Settings."
                     : "Gmail Bridge abhi set nahi hai. Web Portal Settings me Apps Script URL aur token daal do!";
    lastLlmAnswer = msg;
    speakText(msg);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }

  if (WiFi.status() != WL_CONNECTED) {
    setEmotion(EMOTION_CONFUSED);
    String msg = preferEn ? "Wi-Fi is offline, so I cannot check your emails right now."
                          : "Abhi Wi-Fi connected nahi hai, emails check nahi kar paa raha.";
    lastLlmAnswer = msg;
    speakText(msg);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }

  Serial.println("[CMD] Email check requested");
  setEmotion(EMOTION_THINKING);

  static int s_lastReadEmailIdx = 0;
  static uint32_t s_lastReadEmailAt = 0;
  uint32_t nowMs = millis();

  // Detect specific ordinal target (1-based: 1..5), e.g. "2nd latest", "doosra mail", "next mail"
  int targetOneBased = 0;
  if (hasWord(q, {"2nd", "second", "doosra", "dusra", "doosri", "dusri"}) ||
      hasAny(q, {"दूसरा", "दूसरी", "सेकंड", "सेकण्ड"})) {
    targetOneBased = 2;
  } else if (hasWord(q, {"3rd", "third", "teesra", "tisra", "teesri"}) ||
             hasAny(q, {"तीसरा", "तीसरी", "थर्ड"})) {
    targetOneBased = 3;
  } else if (hasWord(q, {"4th", "fourth", "chautha", "chauthi"}) ||
             hasAny(q, {"चौथा", "चौथी", "फोर्थ"})) {
    targetOneBased = 4;
  } else if (hasWord(q, {"5th", "fifth", "paanchva", "panchva", "paanchvi"}) ||
             hasAny(q, {"पांचवा", "पाँचवा", "पांचवां", "फिफ्थ"})) {
    targetOneBased = 5;
  } else if (hasWord(q, {"next", "agla"}) || hasAny(q, {"अगला", "आगे वाला"})) {
    int nextIdx =
        (s_lastReadEmailAt != 0 && (uint32_t)(nowMs - s_lastReadEmailAt) < 180000UL)
            ? (s_lastReadEmailIdx + 1)
            : 1;
    targetOneBased = constrain(nextIdx + 1, 1, 5);
  }

  // Range count (e.g. "last 3 mails", "top 2 emails", "sab mails") when no single ordinal was asked
  int multiCount = 0;
  if (targetOneBased == 0) {
    if (hasWord(q, {"5", "five", "paanch", "panch"}) || hasAny(q, {"पांच", "पाँच"})) {
      multiCount = 5;
    } else if (hasWord(q, {"4", "four", "chaar", "char"}) || hasAny(q, {"चार"})) {
      multiCount = 4;
    } else if (hasWord(q, {"3", "three", "teen"}) || hasAny(q, {"तीन"})) {
      multiCount = 3;
    } else if (hasWord(q, {"2", "two", "do"}) || hasAny(q, {"दो"})) {
      multiCount = 2;
    } else if (hasWord(q, {"emails", "mails", "all", "sab", "saare", "kitne"}) ||
               hasAny(q, {"मेल्स", "ईमेल्स", "सब", "सारे", "कितने"})) {
      multiCount = 3;
    }
  }

  bool askLatest =
      (targetOneBased >= 2) ||
      hasWord(q, {"latest", "last", "recent", "aakhri", "akhri", "pichla",
                  "pichhla"}) ||
      hasAny(q, {"आखिरी", "ताजा", "ताज़ा", "लेटेस्ट", "लास्ट", "पिछला",
                 "पिछले", "अंतिम", "रीसेंट"});
  bool wantUnreadOnly =
      !askLatest && (targetOneBased == 0) &&
      (hasWord(q, {"unread", "naya", "nayi", "naye", "new", "koi"}) ||
       hasAny(q, {"नया", "नई", "नए", "कोई"}));
  bool forceRefresh = hasWord(q, {"refresh", "dubara", "dobara"}) ||
                      hasAny(q, {"रिफ्रेश", "दोबारा"});

  int neededCount = (targetOneBased > 0) ? targetOneBased
                                         : (multiCount > 0 ? multiCount : 1);
  std::vector<KiwiEmailItem> mails;
  int unreadCount = 0;
  String fetchErr;
  bool ok = false;

  // Fast RAM cache hit (<45s) makes follow-ups like "2nd latest mail" near-instant!
  if (!wantUnreadOnly && !forceRefresh) {
    ok = getCachedLatestEmails(45000UL, neededCount, mails, unreadCount);
  }
  if (!ok) {
    // Always fetch top 5 when mode="latest" so follow-ups (#2..#5) hit cache in 0ms
    int fetchLimit = wantUnreadOnly ? max(neededCount, 3) : 5;
    ok = fetchEmails(wantUnreadOnly ? "unread" : "latest", fetchLimit, mails,
                     unreadCount, &fetchErr);
  }

  if (!ok) {
    setEmotion(EMOTION_CONFUSED);
    String errVoice =
        preferEn
            ? "Sorry, I could not fetch your emails right now. Please check your Gmail Bridge URL and token."
            : "Sorry, abhi Gmail fetch nahi ho paa raha hai. Settings me Bridge URL aur token check kar lo.";
    lastLlmAnswer = fetchErr.length() ? ("Gmail error: " + fetchErr) : errVoice;
    speakText(errVoice);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }

  if (mails.empty()) {
    setEmotion(EMOTION_HAPPY);
    String emptyMsg =
        wantUnreadOnly
            ? (preferEn ? "You have no unread primary emails right now!"
                        : "Abhi aapke Primary inbox me koi naya unread mail nahi hai!")
            : (preferEn ? "Your primary inbox looks empty right now."
                        : "Primary inbox me abhi koi mail nahi mila.");
    lastLlmAnswer = emptyMsg;
    speakText(emptyMsg);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }

  int chosenIdx = (targetOneBased > 0) ? (targetOneBased - 1) : 0;
  if (chosenIdx >= (int)mails.size()) {
    setEmotion(EMOTION_CONFUSED);
    String msg =
        preferEn
            ? ("Only " + String((int)mails.size()) +
               " primary emails are available right now.")
            : ("Primary inbox me abhi sirf " + String((int)mails.size()) +
               " mails hi available hain.");
    lastLlmAnswer = msg;
    speakText(msg);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }

  s_lastReadEmailIdx = chosenIdx;
  s_lastReadEmailAt = millis();

  // Point OLED Gmail card directly at the requested email (e.g. 2nd latest!)
  setEmailAlertCardPreview(mails[chosenIdx].from, mails[chosenIdx].subject);
  showClockScreen = false;
  showWeatherScreen = false;
  showEmailScreen = true;
  emailScreenUntil.store(millis() + 14000UL);
  updateDisplayBrightnessMode();
  soundPetSparkle();

  // Direct crisp formatting in C++ avoids the 3-6s extra askLLM() cloud round-trip!
  String spokenSummary;
  spokenSummary.reserve(512);

  if (multiCount > 1 && targetOneBased == 0) {
    int showN = min(multiCount, (int)mails.size());
    if (preferEn) {
      spokenSummary = "Here are your latest " + String(showN) + " emails";
      if (unreadCount > 0) {
        spokenSummary += " (" + String(unreadCount) + " unread)";
      }
      spokenSummary += ": ";
      for (int i = 0; i < showN; i++) {
        spokenSummary += String(i + 1) + ", from " + mails[i].from +
                         ", subject: " + mails[i].subject + ". ";
      }
    } else {
      spokenSummary = "Latest " + String(showN) + " mails yeh hain";
      if (unreadCount > 0) {
        spokenSummary += ", kul " + String(unreadCount) + " unread hain";
      }
      spokenSummary += ": ";
      for (int i = 0; i < showN; i++) {
        spokenSummary += String(i + 1) + ", " + mails[i].from + " se, " +
                         mails[i].subject + ". ";
      }
    }
  } else {
    const KiwiEmailItem &m = mails[chosenIdx];
    static const char *const kOrdEn[] = {"Latest", "2nd latest", "3rd latest",
                                         "4th latest", "5th latest"};
    static const char *const kOrdHi[] = {"Latest", "Doosra latest",
                                         "Teesra latest", "Chautha latest",
                                         "Paanchva latest"};
    int ordIdx = constrain(chosenIdx, 0, 4);
    String bodyBit = utf8Truncate(m.snippet, 150);
    if (preferEn) {
      spokenSummary = String(kOrdEn[ordIdx]) + " email is from " + m.from +
                      ", subject: " + m.subject + ".";
      if (bodyBit.length() > 0) {
        spokenSummary += " " + bodyBit;
      }
    } else {
      spokenSummary = String(kOrdHi[ordIdx]) + " mail " + m.from +
                      " se aaya hai, subject hai: " + m.subject + ".";
      if (bodyBit.length() > 0) {
        spokenSummary += " Isme likha hai: " + bodyBit;
      }
    }
  }

  lastLlmAnswer = spokenSummary;
  setEmotion(EMOTION_SPEAKING);
  speakText(spokenSummary, true);
  setEmotion(EMOTION_IDLE);
  if (showEmailScreen) {
    emailScreenUntil.store(millis() + 4500UL);
  }
  returnIdleAt = 0;
  return true;
}

// ============================================================
// COMMAND: VOLUME FAST-PATH (<50ms)
// ============================================================
