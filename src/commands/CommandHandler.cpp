#include "commands/CommandHandler.h"
#include "commands/ActionExecutor.h"
#include "behavior/HungerEngine.h"
#include "behavior/InteractionManager.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "face/FaceIdle.h"
#include "hardware/AudioEngine.h"
#include "hardware/KiwiUsbHid.h"
#include "hardware/TouchController.h"
#include "hardware/WakeWordEngine.h"
#include "ai/AiService.h"
#include "ai/AiTextTools.h"
#include "integrations/EmailService.h"
#include "integrations/MusicStreamService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/WebPortal.h"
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
bool handleVolumeCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Prevent science/acoustics questions from triggering volume
  if (hasAny(q, {"speed of sound", "sound wave", "sound waves", "ultrasound",
                 "infrasound", "sound of music", "sound quality",
                 "how does sound", "what is sound"})) {
    return false;
  }

  bool hasVolWord = hasWord(q, {"volume", "vol", "aawaz", "awaz", "sound",
                                "loudness", "mute", "audio"}) ||
                    hasAny(q, {"volume", "aawaz", "awaz", "awaaz",
                               "avaz", "आवाज़", "आवाज", "वॉल्यूम", "म्यूट"});

  // Also support direct "tez bolo", "dheere bolo", "chup ho jao", "shant ho
  // jao"
  bool directIntent = hasAny(q, {"tez bolo", "zor se", "dheere bolo",
                                 "chup ho jao", "shant ho jao", "mute karo",
                                 "mute kar", "sound badhao", "sound kam"});

  if (!hasVolWord && !directIntent)
    return false;

  int targetVol = -1;
  bool isUp = false;
  bool isDown = false;

  if (hasWord(q, {"mute", "silent"}) ||
      hasAny(q, {"chup", "shant", "म्यूट", "शांत", "aawaz band", "sound off"})) {
    targetVol = 0;
  } else if (hasWord(q, {"up", "high", "increase", "louder"}) ||
             hasAny(q, {"badhao", "badha", "badha do", "tez", "zor se", "unche",
                        "बढ़ाओ", "तेज़", "ज्यादा"})) {
    targetVol = min(100, speakerVolume + 20);
    isUp = true;
  } else if (hasWord(q, {"down", "low", "decrease", "softer"}) ||
             hasAny(q, {"kam", "ghatao", "dheere", "dheemi", "dheema", "कम",
                        "घटाओ", "धीमे"})) {
    targetVol = max(10, speakerVolume - 20);
    isDown = true;
  } else if (hasWord(q, {"max", "full", "maximum"}) ||
             hasAny(q, {"pura", "poora", "100%", "100 percent", "पूरा", "फुल"})) {
    targetVol = 100;
    isUp = true;
  } else {
    // Scan for direct number in string (e.g. 80, 50, 75)
    for (int i = 0; i < (int)q.length(); i++) {
      if (isdigit(q[i])) {
        int val = 0;
        while (i < (int)q.length() && isdigit(q[i])) {
          val = val * 10 + (q[i] - '0');
          i++;
        }
        if (val >= 0 && val <= 100) {
          targetVol = val;
          break;
        }
      }
    }
  }

  if (targetVol >= 0) {
    speakerVolume = targetVol;
    saveVolumeNvsOnly();

    // Instant acoustic feedback in new volume
    if (targetVol == 0) {
      soundTouchBlip();
    } else if (isUp) {
      soundVolUp();
    } else if (isDown) {
      soundVolDown();
    } else {
      soundPetSparkle();
    }

    String reply;
    if (targetVol == 0) {
      reply = (sttLang == "hi" || containsDevanagari(qIn) ||
               hasAny(q, {"chup", "aawaz", "awaz"}))
                  ? "Kiwi mute ho gaya hai!"
                  : "Muted!";
    } else {
      reply = (sttLang == "hi" || q.indexOf("aawaz") >= 0 ||
               q.indexOf("awaz") >= 0 || q.indexOf("awaaz") >= 0 ||
               containsDevanagari(qIn) ||
               hasAny(q, {"kar", "karo", "badha", "kam", "tez", "dheere"}))
                  ? "Aawaz " + String(speakerVolume) + " percent kar di!"
                  : "Volume set to " + String(speakerVolume) + " percent!";
    }

    setEmotion(EMOTION_SPEAKING);
    speakText(reply);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    return true;
  }
  return false;
}

// ============================================================
// COMMAND: SLEEP MODE FAST-PATH (<50ms)
// ============================================================
bool handleSleepCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Reject questions about sleep OR host PC/laptop commands
  if (hasWord(q, {"laptop", "laptops", "labtop", "lappy", "computer", "pc",
                  "desktop", "windows"}) ||
      hasAny(q, {"why do", "how much", "what is", "explain", "story",
                 "sleeping beauty", "sleepless", "meaning of", "kyun sote",
                 "kyu sote", "mat so", "don't sleep", "लैपटॉप", "कंप्यूटर"})) {
    return false;
  }

  bool isSleep = hasAny(
      q, {// Hindi Devanagari
          "सोने जाओ", "सोने जा", "सोने चलो", "सोने चल", "सो जाओ", "सो जा",
          "सो जाना", "अब सो जाओ", "अब सो जा", "तुम सो जाओ", "चलो सो जाओ",
          "नींद आ रही", "शुभ रात्रि", "गुड नाईट", "गुड नाइट", "जाके सो जाओ",
          "जाओ सो जाओ", "सो जाओ ना",
          // Roman / Hinglish
          "so jao", "so ja", "sone jao", "sone ja", "sone chalo", "sone chal",
          "soja", "so jaao", "so jana", "so jane", "ab so jao", "ab so ja",
          "tum so jao", "chalo so jao", "kuch der so", "neend aa rahi",
          "shubh ratri", "shubhratri", "good night", "goodnight", "gud night",
          "gudnight", "sleep mode", "go to sleep", "go to bed", "sleep now",
          "time to sleep", "fall asleep", "take a nap", "night mode"});

  if (!isSleep && q.length() <= 25) {
    isSleep = hasWord(q, {"sleep", "sleeping"}) &&
              (hasWord(q, {"mode", "now", "go", "please", "bed"}) ||
               hasAny(q, {"so ja", "jao", "sone"}));
  }

  if (!isSleep)
    return false;

  Serial.println("[CMD] Fast-path: sleep mode requested");
  soundPetSleepy();
  String reply = (sttLang == "hi" || containsDevanagari(qIn) ||
                  hasAny(q, {"so ja", "jao", "sone", "ratri"}))
                     ? "Theek hai, shubh ratri! Main sone ja raha hoon."
                     : "Alright, going to sleep. Good night!";
  speakText(reply);
  if (!cancelRequest) {
    triggerPendingSleepAction();
  }
  return true;
}

// ============================================================
// COMMAND: HUNGER & PET FEEDING / APOLOGY
// ============================================================
bool handleHungerCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // 1. Toggle / Disable Hunger Routine
  if (hasAny(q, {"bhook band", "bhookh band", "hunger band", "disable hunger",
                 "stop hunger", "bhook mat mango", "bhook mat maango",
                 "khana mat mango", "khana mat maango"})) {
    hungerEnabled = false;
    saveConfig();
    clearHungerState(false);
    speakText("Theek hai! Ab main khane ke liye pareshaan nahi karunga.");
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    emotionAutoReturnAt = 0;
    return true;
  }

  // 2. Enable Hunger Routine
  if (hasAny(q, {"bhook chalu", "bhookh chalu", "hunger chalu", "enable hunger",
                 "start hunger", "khana maango", "khana mango"})) {
    hungerEnabled = true;
    saveConfig();
    speakText("Yay! Ab main time par apna khana maangunga!");
    setEmotion(EMOTION_IDLE);
    return true;
  }

  // 3. Feeding Kiwi (always celebrates with Cookie Munch gesture; skip info questions!)
  bool isFoodQuestion =
      q.indexOf('?') >= 0 ||
      hasWord(q, {"why", "what", "how", "recipe", "calories", "fayde", "fayede",
                  "nuksan", "kya", "kyu", "kyun", "kaise", "kaisa", "kab",
                  "kahan", "kaun", "konsa", "btao", "batao", "bataiye",
                  "banate", "banau", "samjhao", "suggest", "recommend"}) ||
      hasAny(q, {"फायदे", "क्या", "कैसे", "बताओ", "रेसिपी"});
  if (!isFoodQuestion &&
      (hasAny(q,
              {"khana khao", "khana kha lo", "kuch khao", "feed kiwi",
               "khana khila", "pet bhar lo", "kuch khale", "खाना खाओ",
               "खाना खिला", "कुछ खा लो"}) ||
       hasWord(q, {"khana", "feed", "खाना", "खिलाओ"}))) {
    if (isKiwiHungry()) {
      feedKiwi(false);
      return true;
    } else if (isKiwiAngry()) {
      handleAngryFeedAttempt(false);
      return true;
    } else {
      markCurrentMealFed();
      lastLlmAnswer = "*munching a tasty cookie!*";
      wakeWordSuppressUntil(millis() + 1800UL);
      triggerIdleCameo(CAMEO_COOKIE, true);
      return true;
    }
  }

  // 4. Apology / Reconciliation
  if (hasAny(q, {"maaf kardo", "maaf kar do", "sorry kiwi", "maan jao",
                 "man jao", "gussa mat ho", "gussa thook do"})) {
    if (isKiwiAngry()) {
      reconcileKiwi(false);
      return true;
    } else {
      speakText("Arey main to gussa hoon hi nahi!");
      setEmotion(EMOTION_IDLE);
      return true;
    }
  }

  return false;
}

// ============================================================
// COMMAND: PERSONALITY MODE SWITCH (<50ms FAST-PATH)
// ============================================================
bool handlePersonalityCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Never hijack jokes, stories, face expression commands, or general questions
  if (hasWord(q, {"joke", "jokes", "story", "kahani", "chutkula", "meaning",
                  "matlab", "why", "explain", "face", "expression"}) ||
      hasAny(q, {"sunao", "batao", "tell me a", "kya kar raha",
                 "चेहरा", "फेस", "एक्सप्रेशन"})) {
    return false;
  }

  bool hasSwitchIntent =
      hasWord(q, {"mode", "personality", "persona", "vibe", "avatar", "avtar",
                  "style", "switch", "activate", "reset", "normal", "change",
                  "set", "be", "talk", "speak"}) ||
      hasAny(q, {"ban jao", "ban ja", "bano", "ho jao", "ho ja", "ho jaa",
                 "on karo", "on kar", "on kr", "chalu karo", "chalu kr",
                 "lagao", "kar do", "kardo", "kar de", "karde", "me aao",
                 "mein aao", "aa ja", "aaja", "mode me", "badal do", "badlo",
                 "turn on", "pehle jaisa", "मूड", "मोड", "पर्सनैलिटी"});
  if (!hasSwitchIntent)
    return false;

  struct ModeEntry {
    const char *id;
    const char *hiReply;
    const char *enReply;
  };
  static const ModeEntry MODES[] = {
      {"savage",
       "Savage mode on! Ab dekh bhai, seedha unfiltered roast aur banter chalega!",
       "Savage roast mode activated! Watch out, no mercy now!"},
      {"funny",
       "Haha comedy mode on! Ab har baat pe hasne ko taiyaar raho!",
       "Funny mode on! Ready with jokes and punchlines!"},
      {"serious",
       "Serious mode activated. Crisp aur to-the-point jawab dunga.",
       "Serious focus mode activated. Ready for work."},
      {"cute",
       "Yayy! Cute mode on ho gaya, main sabse pyaara Kiwi hoon!",
       "Yayy! Cute mode is on!"},
      {"friendly",
       "Normal friendly mode wapas aa gaya! Batao kya haal hai?",
       "Friendly mode restored! How can I help?"}};

  String target = "";
  if (hasWord(q, {"savage", "roast", "roaster", "bakchod", "backchod",
                  "bakchodi", "bakchodh", "bachod", "bhakchod", "tapori",
                  "dank", "bindaas"}) ||
      hasAny(q, {"सैवेज", "रोस्ट", "बकचोद"})) {
    target = "savage";
  } else if (hasWord(q, {"funny", "comedy", "comedian", "meme", "mazakiya", "hasao"}) ||
             hasAny(q, {"फनी", "कॉमेडी", "मजाकिया"})) {
    target = "funny";
  } else if (hasWord(q, {"serious", "focus", "jarvis", "strict", "work", "study", "professional"}) ||
             hasAny(q, {"सीरियस", "फोकस"})) {
    target = "serious";
  } else if (hasWord(q, {"cute", "pookie", "shinchan", "doraemon", "sweet", "pyara"}) ||
             hasAny(q, {"क्यूट", "प्यारा"})) {
    target = "cute";
  } else if (hasWord(q, {"friendly", "normal", "default", "reset", "original"}) ||
             hasAny(q, {"pehle jaisa", "नॉर्मल", "फ्रेंडली", "पहले जैसा"})) {
    target = "friendly";
  }

  if (target.length() == 0)
    return false;

  applyPersonalityMode(target, true, true, false);
  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"karo", "kardo", "bano", "jao", "lagao", "aao",
                               "kar", "kr", "ja"}));
  for (size_t i = 0; i < sizeof(MODES) / sizeof(MODES[0]); i++) {
    if (target == MODES[i].id) {
      speakText(preferEn ? MODES[i].enReply : MODES[i].hiReply);
      break;
    }
  }
  setEmotion(getPersonalityEmotion(target));
  returnIdleAt = millis() + 1800UL;
  emotionAutoReturnAt = 0;
  return true;
}

// ============================================================
// COMMAND: NEW TOPIC / RESET CONVERSATION HISTORY
// ============================================================
bool handleNewTopicCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  if (!hasAny(q, {"new topic", "naya topic", "naya sawal", "reset chat",
                  "clear chat", "forget chat", "clear conversation",
                  "clear memory", "bhool jao", "forget that",
                  "forget everything"})) {
    return false;
  }

  clearConversationHistory();
  setEmotion(EMOTION_CONFUSED);
  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"naya", "bhool", "jao"}));
  speakText(preferEn ? "Alright, starting fresh! Ask me anything new."
                     : "Theek hai, sab bhool gaya. Naya sawal poocho!");
  setEmotion(EMOTION_CONFUSED);
  returnIdleAt = millis() + 2000UL;
  emotionAutoReturnAt = 0;
  return true;
}

// ============================================================
// COMMAND: 0MS REPEAT LAST REPLY FROM PSRAM
// ============================================================
bool handleRepeatCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  if (!hasAny(q, {"repeat", "repeat that", "say that again", "say again",
                  "firse bolo", "phirse bolo", "fir se bolo", "phir se bolo",
                  "dobara bolo", "ek baar aur", "kya bola", "kya kaha",
                  "फिर से बोलो", "दोबारा बोलो", "रिपीट"})) {
    return false;
  }

  if (playLastTtsReplay()) {
    return true;
  }
  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"firse", "phirse", "dobara", "bolo", "kya"}));
  speakText(preferEn ? "Nothing recent to repeat yet."
                     : "Abhi repeat karne ke liye koi pichhla jawab nahi hai.");
  return true;
}

// ============================================================
// COMMAND: HOST PC / LAPTOP CONTROL OVER USB HID
// ============================================================
static String extractSongQuery(String s) {
  s.toLowerCase();
  s.replace(",", " ");
  s.replace(".", " ");
  s.replace("?", " ");
  s.replace("!", " ");
  const char *dropWords[] = {
      "kiwi", "please", "pls", "bhai", "yaar", "ek", "koi", "accha", "acha",
      "play", "song", "songs", "music", "track", "gaana", "gana", "chalao",
      "chala", "bajao", "bajaao", "baja", "sunao", "suna", "lagao", "laga",
      "karo", "kardo", "kar", "do", "wala", "mera", "apne", "apna", "speaker",
      "me", "mein", "par", "pe", "the", "a", "some", "ye", "yeh", "यह", "ये",
      "गाना", "गाने", "प्ले", "चलाओ", "चला", "सुनाओ", "सुना", "बजाओ", "बजा",
      "लगाओ", "लगा", "करो", "कर", "दो"};
  // Tokenize and rebuild keeping meaningful song title words
  String out = "";
  int start = 0;
  int len = (int)s.length();
  while (start < len) {
    while (start < len && s[start] == ' ')
      start++;
    if (start >= len)
      break;
    int end = start;
    while (end < len && s[end] != ' ')
      end++;
    String tok = s.substring(start, end);
    bool drop = false;
    for (const char *w : dropWords) {
      if (tok == w) {
        drop = true;
        break;
      }
    }
    if (!drop) {
      if (out.length() > 0)
        out += ' ';
      out += tok;
    }
    start = end + 1;
  }
  out.trim();
  return out;
}

bool hasExplicitMusicKeyword(const String &qLower) {
  return hasWord(qLower, {"song", "songs", "music", "track", "gaana", "gana",
                          "bgm", "lofi"}) ||
         hasAny(qLower, {"गाना", "गाने", "सॉन्ग", "म्यूजिक", "ट्रैक"});
}

bool isSpokenRecitationOrStoryQuery(const String &qLower) {
  return hasWord(qLower, {"padh", "padho", "parh", "parho", "padiye", "read",
                          "recite", "batao", "bata", "tell", "kahani",
                          "kahaani", "khani", "story", "stories", "chalisa",
                          "chalisaa", "chalisha", "mantra", "aarti", "arti",
                          "bhajan", "stotra", "stotram", "shlok", "shloka",
                          "sloka", "katha", "paath", "path", "kavita", "poem",
                          "shayari", "joke", "jokes", "chutkula", "chutkule",
                          "paheli", "riddle", "pahada", "ginti", "news",
                          "khabar", "summary"}) ||
         hasAny(qLower, {"पढ़ो", "पढो", "पढ़", "पढ", "पढ़िए", "बताओ",
                         "बता", "कहानी", "चालीसा", "मंत्र", "आरती", "भजन",
                         "स्तोत्र", "श्लोक", "कथा", "पाठ", "कविता", "शायरी",
                         "चुटकुला", "पहेली", "पहाड़ा", "गिनती"});
}

bool handleMusicStreamCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Never hijack explicit laptop/PC HID media commands
  if (hasWord(q, {"laptop", "laptops", "labtop", "lappy", "computer", "pc",
                  "desktop", "windows", "next", "previous", "prev", "pause"}) ||
      hasAny(q, {"लैपटॉप", "कंप्यूटर", "अगला गाना", "पिछला गाना"})) {
    return false;
  }

  // Negative filter for informational questions about songs/music
  if (hasAny(q, {"who sang", "who wrote", "lyrics", "meaning", "what is",
                 "kisne gaya", "kaise", "kyu", "kyun"})) {
    return false;
  }

  bool hasSongWord = hasExplicitMusicKeyword(q);

  // Never treat stories, jokes, poems, or prayers/chalisas/mantras ("hanuman
  // chalisa padho", "ek chhoti si kahani sunao") as YouTube music requests
  // unless an explicit song/music keyword was spoken.
  if (!hasSongWord && isSpokenRecitationOrStoryQuery(q)) {
    return false;
  }

  bool hasDirectPlayVerb =
      hasWord(q, {"play", "chalao", "chala", "bajao", "bajaao", "baja",
                  "lagao", "laga"}) ||
      hasAny(q, {"chala do", "baja do", "laga do", "प्ले", "चलाओ", "चला दो",
                 "बजाओ", "बजा दो", "लगाओ", "लगा दो"});
  bool hasListenVerb =
      hasWord(q, {"sunao", "suna"}) ||
      hasAny(q, {"suna do", "सुनाओ", "सुना", "सुना दो"});

  // "sunao" is commonly used for stories/prayers/jokes, so require an explicit
  // music/song keyword when matching "sunao".
  bool hasPlayVerb = hasDirectPlayVerb || (hasSongWord && hasListenVerb);

  if (!hasPlayVerb)
    return false;
  // Require either a song/music word OR a specific song title after stripping verbs
  String song = extractSongQuery(qIn);
  if (!hasSongWord && song.length() < 2)
    return false;
  if (song.length() < 2) {
    if (!isMusicBridgeConfigured())
      return false; // Let USB HID toggle play/pause if no song title & no bridge
    song = "trending hindi lofi";
  }

  if (!isMusicBridgeConfigured()) {
    setEmotion(EMOTION_CONFUSED);
    speakText("Laptop music bridge URL set nahi hai — Settings me URL daalo!");
    setEmotion(EMOTION_IDLE);
    return true;
  }

  Serial.printf("[CMD] Streaming song on Kiwi speaker: '%s' (%s)\n",
                song.c_str(), musicBridgeUrl.c_str());
  bool ok = streamMusicFromBridge(song);
  if (!ok && !cancelRequest && !startRecording) {
    int st = getLastMusicStreamStatus();
    setEmotion(EMOTION_CONFUSED);
    if (st == 404) {
      speakText("Yeh gaana YouTube par nahi mila — koi aur song bol ke dekho!");
    } else if (st == 500) {
      speakText("Laptop music bridge par ffmpeg missing hai — setup check karo!");
    } else if (st == -11) {
      speakText("Laptop music server se gaana load hone me zyada time lag gaya — phir try karo!");
    } else {
      speakText("Laptop music server se connect nahi ho paya — check karo script chal raha hai ya IP sahi hai!");
    }
  }
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
  return true;
}

bool handlePcControlCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  bool hasPcTarget =
      hasWord(q, {"laptop", "laptops", "labtop", "lappy", "computer", "pc",
                  "desktop", "windows"}) ||
      hasAny(q, {"लैपटॉप", "कंप्यूटर"});

  String action = "";
  String hiOk = "";
  String enOk = "";
  Emotion emo = EMOTION_COOL;

  if (hasPcTarget) {
    if (hasWord(q, {"sleep", "standby", "sula", "sulado"}) ||
        hasAny(q, {"sleep mode", "sula do", "so jaye", "सो जा", "स्लीप"})) {
      action = "sleep";
      hiOk = "Laptop ko sleep mode me daal diya!";
      enOk = "Putting your laptop to sleep!";
      emo = EMOTION_COOL; // Keep Kiwi awake; never show Kiwi's sleeping face
    } else if (hasWord(q, {"wake", "wakeup", "on", "open", "start", "chalu",
                           "jaga", "jagado"}) ||
               hasAny(q, {"wake up", "jaga do", "on kar", "on kr", "wapis on",
                          "wapas on", "ऑन कर", "जगा"})) {
      action = "wake";
      hiOk = "Laptop wapas on kar diya!";
      enOk = "Waking up your laptop!";
      emo = EMOTION_EXCITED;
    } else if (hasWord(q, {"lock"}) || hasAny(q, {"लॉक"})) {
      action = "lock";
      hiOk = "Laptop screen lock kar di!";
      enOk = "Locked your laptop screen!";
      emo = EMOTION_COOL;
    } else if (hasWord(q, {"mute", "unmute"}) || hasAny(q, {"म्यूट"})) {
      action = "mute";
      hiOk = "Laptop audio mute toggle kar diya!";
      enOk = "Toggled laptop mute!";
      emo = EMOTION_WINK;
    } else if (hasWord(q, {"volume", "awaz", "aawaz", "sound"}) ||
               hasAny(q, {"आवाज", "वॉल्यूम"})) {
      if (hasWord(q, {"down", "kam", "low", "decrease", "slow", "dheeme",
                      "ghata"}) ||
          hasAny(q, {"कम", "धीम"})) {
        action = "vol_dn";
        hiOk = "Laptop ki volume kam kar di!";
        enOk = "Lowered laptop volume!";
      } else if (hasWord(q, {"up", "badha", "badhao", "high", "increase", "tez",
                             "zyada", "jyada"}) ||
                 hasAny(q, {"बढ़ा", "तेज", "ज्यादा"})) {
        action = "vol_up";
        hiOk = "Laptop ki volume badha di!";
        enOk = "Turned up laptop volume!";
      }
    }
  }

  if (action.length() == 0) {
    if (hasAny(q, {"pause song", "pause music", "play song", "play music",
                   "resume music", "gaana roko", "gaana chalao", "gana roko",
                   "gana chalao", "गाना रोको", "गाना चलाओ"})) {
      action = "play";
      hiOk = "Music play pause toggle kar diya!";
      enOk = "Toggled media playback!";
      emo = EMOTION_HAPPY;
    } else if (hasAny(q, {"next song", "next track", "agla gaana", "agla gana",
                          "अगला गाना"})) {
      action = "next";
      hiOk = "Next song laga diya!";
      enOk = "Skipped to next track!";
      emo = EMOTION_EXCITED;
    } else if (hasAny(q, {"previous song", "prev song", "pichla gaana",
                          "pichhla gaana", "पिछला गाना"})) {
      action = "prev";
      hiOk = "Pichhla song laga diya!";
      enOk = "Went back to previous track!";
      emo = EMOTION_HAPPY;
    } else if (hasAny(q, {"screen lock", "lock screen", "स्क्रीन लॉक"})) {
      action = "lock";
      hiOk = "Laptop screen lock kar di!";
      enOk = "Locked your laptop screen!";
      emo = EMOTION_COOL;
    }
  }

  if (action.length() == 0)
    return false;

  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"karo", "kardo", "kar", "kr", "dalo", "daal",
                               "chalu", "jaga", "kam", "badha", "wapis",
                               "wapas", "sula", "gaana", "gana"}));

  if (!isUsbHidReady()) {
    setEmotion(EMOTION_CONFUSED);
    speakText(preferEn ? "USB host is not connected right now."
                       : "Laptop USB se connected nahi lag raha hai!");
    setEmotion(EMOTION_CONFUSED);
    returnIdleAt = millis() + 2000UL;
    emotionAutoReturnAt = 0;
    return true;
  }

  bool ok = executeUsbPcAction(action);
  Emotion postEmo = ok ? emo : EMOTION_CONFUSED;
  setEmotion(postEmo);
  speakText(ok ? (preferEn ? enOk : hiOk)
               : (preferEn ? "Could not send that USB command to your laptop."
                           : "Laptop ko USB command bhejne me dikkat aayi."));
  setEmotion(postEmo);
  returnIdleAt = millis() + 2200UL;
  emotionAutoReturnAt = 0;
  return true;
}
