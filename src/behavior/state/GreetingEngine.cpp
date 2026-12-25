#include "behavior/state/GreetingEngine.h"
#include "behavior/state/FestivalCalendar.h"
#include "core/KiwiLog.h"
#include "games/GamesMenu.h"
#include "behavior/state/CircadianEngine.h"
#include "face/emotions/MoodState.h"
#include "behavior/state/HungerEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/FaceEngine.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "ai/tts/AiTtsService.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiTextTools.h"
#include "integrations/WeatherService.h"
#include "integrations/AqiService.h"
#include "memory/MemoryService.h"
#include "face/core/FaceDisplay.h"
#include "web/server/WebPortal.h"
#include <WiFi.h>
#include <esp_system.h>
#include <time.h>

enum GreetingRtcStage : uint32_t {
  GREET_STAGE_IDLE = 0,
  GREET_STAGE_LLM = 1,
  GREET_STAGE_TTS = 2,
  GREET_STAGE_DONE = 3,
};

static constexpr uint32_t kGreetingRtcMagic = 0x4B574731UL; // "KWG1"
RTC_NOINIT_ATTR static uint32_t s_rtcGreetingMagic;
RTC_NOINIT_ATTR static uint32_t s_rtcGreetingStage;

static const char *s_prevGreetStageName = "none";
static bool s_prevGreetInFlight = false;

static void setGreetingRtcStage(GreetingRtcStage st) {
  s_rtcGreetingMagic = kGreetingRtcMagic;
  s_rtcGreetingStage = (uint32_t)st;
}

static void logGreetingStage(const char *stage) {
  uint32_t stackFreeBytes =
      (uint32_t)uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t);
  Serial.printf("[BOOT] Greeting stage=%s heap=%lu maxblk=%lu stack_free=%lu\n",
                stage, (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap(),
                (unsigned long)stackFreeBytes);
}

void greetingCaptureBootRtcStage() {
  if (s_rtcGreetingMagic != kGreetingRtcMagic ||
      s_rtcGreetingStage > GREET_STAGE_DONE) {
    s_prevGreetStageName = "none";
    s_prevGreetInFlight = false;
  } else {
    switch (s_rtcGreetingStage) {
    case GREET_STAGE_IDLE:
      s_prevGreetStageName = "idle";
      break;
    case GREET_STAGE_LLM:
      s_prevGreetStageName = "llm";
      break;
    case GREET_STAGE_TTS:
      s_prevGreetStageName = "tts";
      break;
    case GREET_STAGE_DONE:
      s_prevGreetStageName = "done";
      break;
    default:
      s_prevGreetStageName = "none";
      break;
    }
    s_prevGreetInFlight = (s_rtcGreetingStage == GREET_STAGE_LLM ||
                           s_rtcGreetingStage == GREET_STAGE_TTS);
  }
  setGreetingRtcStage(GREET_STAGE_IDLE);
}

const char *greetingGetPreviousRtcStageName() { return s_prevGreetStageName; }

static bool greetingShouldSkipLlmAfterCrash() {
  esp_reset_reason_t r = esp_reset_reason();
  bool crashOrBrownout = (r == ESP_RST_PANIC || r == ESP_RST_INT_WDT ||
                          r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
                          r == ESP_RST_BROWNOUT);
  return crashOrBrownout && s_prevGreetInFlight;
}

static const char *const PERIOD_NAMES[] = {"morning", "afternoon", "evening",
                                           "night"};

static const char *const GREETINGS_MORNING[] = {
    "Good morning{n}! Aaj ka din zabardast jaaye.",
    "Good morning{n}! Fresh start, ready ho aaj ke liye?",
    "Rise and shine{n}! Naya din, naya vibe!"};

static const char *const GREETINGS_AFTERNOON[] = {
    "Good afternoon{n}! Lunch ho gaya kya?",
    "Good afternoon{n}! Kaise chal raha hai din?",
    "Hey{n}, dopahar ho gayi! Kaam smoothly chal raha hai?"};

static const char *const GREETINGS_EVENING[] = {
    "Good evening{n}! Aaj ka din kaisa raha?",
    "Good evening{n}! Thoda relax karo ab.",
    "Evening{n}! Shaam ho gayi, kya plan hai aaj?"};

static const char *const GREETINGS_NIGHT[] = {
    "Good night{n}! So jao, kal milte hain.",
    "Late night{n}! Sone ka time ho gaya hai.",
    "Hey night owl{n}! Ab rest karo, good night!"};

static const char *const GREETINGS_MORNING_HI[] = {
    "सुप्रभात{n}! आज का दिन ज़बरदस्त जाए।",
    "गुड मॉर्निंग{n}! नई शुरुआत, आज के लिए तैयार हो?",
    "उठ जाओ{n}! नया दिन, नई एनर्जी!"};

static const char *const GREETINGS_AFTERNOON_HI[] = {
    "गुड आफ्टरनून{n}! लंच हो गया क्या?",
    "नमस्ते{n}! कैसा चल रहा है दिन?",
    "अरे{n}, दोपहर हो गई! काम बढ़िया चल रहा है?"};

static const char *const GREETINGS_EVENING_HI[] = {
    "गुड इवनिंग{n}! आज का दिन कैसा रहा?",
    "शुभ संध्या{n}! अब थोड़ा आराम करो।",
    "अरे{n}, शाम हो गई! आज का क्या प्लान है?"};

static const char *const GREETINGS_NIGHT_HI[] = {
    "शुभ रात्रि{n}! सो जाओ, कल मिलते हैं।",
    "काफी रात हो गई{n}! अब सोने का टाइम है।",
    "अरे नाइट आउल{n}! अब आराम करो, गुड नाइट!"};

static constexpr int MAX_RECENT_GREETINGS = 4;
static String s_recentGreetings[MAX_RECENT_GREETINGS];
static int s_recentGreetWrite = 0;
static int s_recentGreetCount = 0;

static int lastGreetPeriod = -1;
static int lastGreetLogicalDay = -1;
static int s_lastFestGreetDayKey = -1;

static const char *festivalWishHi(FestivalId id) {
  switch (id) {
  case FEST_CHRISTMAS:        return "मेरी क्रिसमस!";
  case FEST_DIWALI:           return "शुभ दीपावली!";
  case FEST_HOLI:             return "होली मुबारक!";
  case FEST_NEW_YEAR:         return "नया साल मुबारक!";
  case FEST_NEW_YEARS_EVE:    return "नए साल की शुभकामनाएँ!";
  case FEST_BIRTHDAY:         return "जन्मदिन मुबारक!";
  case FEST_EID_FITR:
  case FEST_EID_ADHA:         return "ईद मुबारक!";
  case FEST_RAKSHA_BANDHAN:   return "रक्षाबंधन मुबारक!";
  case FEST_JANMASHTAMI:      return "शुभ जन्माष्टमी!";
  case FEST_DUSSEHRA:         return "शुभ दशहरा!";
  case FEST_INDEPENDENCE_DAY: return "स्वतंत्रता दिवस की शुभकामनाएँ!";
  case FEST_REPUBLIC_DAY:     return "गणतंत्र दिवस की शुभकामनाएँ!";
  default:                    return festivalInfo(id)->greeting;
  }
}

static bool getTodayFestivalPair(FestivalId &f1, FestivalId &f2, int &dayKey) {
  f1 = FEST_NONE;
  f2 = FEST_NONE;
  dayKey = -1;
  struct tm ti;
  if (!timeSynced || !getLocalTime(&ti, 5) || ti.tm_year <= (2016 - 1900))
    return false;
  uint8_t bm = birthdayMonth.load();
  uint8_t bd = birthdayDay.load();
  f1 = festivalOnDate(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday, bm, bd);
  f2 = festivalSecondOnDate(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday, bm, bd);
  dayKey = ti.tm_year * 400 + ti.tm_yday;
  return (f1 != FEST_NONE);
}

static inline int getGreetPeriod(int hour) {
  return (int)getKiwiDayPeriod(hour);
}

// Shifts clock back by 5h so 21:00..04:59 shares one continuous night key across midnight.
static int getLogicalGreetDayKey() {
  time_t shifted = time(nullptr) - 5L * 3600L;
  struct tm adj;
  localtime_r(&shifted, &adj);
  return adj.tm_year * 400 + adj.tm_yday;
}

static String buildPeriodicGreeting(int period, const String &ownerName) {
  const bool useHi = isGnaniTtsSelected();
  const char *const *pool = nullptr;
  int count = 0;
  switch (period) {
  case 0:
    pool = useHi ? GREETINGS_MORNING_HI : GREETINGS_MORNING;
    count = useHi ? (sizeof(GREETINGS_MORNING_HI) / sizeof(GREETINGS_MORNING_HI[0]))
                  : (sizeof(GREETINGS_MORNING) / sizeof(GREETINGS_MORNING[0]));
    break;
  case 1:
    pool = useHi ? GREETINGS_AFTERNOON_HI : GREETINGS_AFTERNOON;
    count = useHi ? (sizeof(GREETINGS_AFTERNOON_HI) / sizeof(GREETINGS_AFTERNOON_HI[0]))
                  : (sizeof(GREETINGS_AFTERNOON) / sizeof(GREETINGS_AFTERNOON[0]));
    break;
  case 2:
    pool = useHi ? GREETINGS_EVENING_HI : GREETINGS_EVENING;
    count = useHi ? (sizeof(GREETINGS_EVENING_HI) / sizeof(GREETINGS_EVENING_HI[0]))
                  : (sizeof(GREETINGS_EVENING) / sizeof(GREETINGS_EVENING[0]));
    break;
  case 3:
  default:
    pool = useHi ? GREETINGS_NIGHT_HI : GREETINGS_NIGHT;
    count = useHi ? (sizeof(GREETINGS_NIGHT_HI) / sizeof(GREETINGS_NIGHT_HI[0]))
                  : (sizeof(GREETINGS_NIGHT) / sizeof(GREETINGS_NIGHT[0]));
    break;
  }
  int idx = random(count);
  String tpl = pool[idx];
  String nameTok = ownerName.length() > 0 ? (", " + ownerName) : "";
  tpl.replace("{n}", nameTok);
  return tpl;
}

static bool hasActiveLlmKey() {
  if (llmProvider == "gnani") {
    return gnaniApiKey.length() > 0;
  }
  if (llmProvider == "openrouter") {
    return openrouterKey.length() > 0;
  }
  if (llmProvider == "groq") {
    return groqKey.length() > 0;
  }
  return llmKey.length() > 0;
}

static bool hasActiveTtsKey() {
  return isTtsKeyConfigured(false);
}

static bool containsWordOrPhrase(const String &hayLower, const char *needle) {
  size_t nLen = strlen(needle);
  if (nLen == 0)
    return false;
  int from = 0;
  while (true) {
    int pos = hayLower.indexOf(needle, from);
    if (pos < 0)
      return false;
    bool leftOk = (pos == 0) || !isAlphaNumeric((unsigned char)hayLower[pos - 1]);
    int after = pos + (int)nLen;
    bool rightOk = (after >= (int)hayLower.length()) ||
                   !isAlphaNumeric((unsigned char)hayLower[after]);
    if (leftOk && rightOk)
      return true;
    from = pos + 1;
  }
}

bool isGreetingMismatchForHour(const String &text, int hour) {
  String low = text;
  low.toLowerCase();

  bool hasMorning = containsWordOrPhrase(low, "good morning") ||
                    containsWordOrPhrase(low, "morning") ||
                    containsWordOrPhrase(low, "subah") ||
                    containsWordOrPhrase(low, "suprabhat") ||
                    containsWordOrPhrase(low, "rise and shine");
  bool hasAfternoon = containsWordOrPhrase(low, "good afternoon") ||
                      containsWordOrPhrase(low, "dopahar");
  bool hasEvening = containsWordOrPhrase(low, "good evening");
  bool hasNight = containsWordOrPhrase(low, "good night") ||
                  containsWordOrPhrase(low, "goodnight");

  if (hour < 0) {
    return hasMorning || hasAfternoon || hasEvening || hasNight;
  }
  if (hour >= 5 && hour < 12) {
    return hasAfternoon || hasEvening || hasNight;
  }
  if (hour >= 12 && hour < 17) {
    return hasMorning || hasEvening || hasNight;
  }
  if (hour >= 17 && hour < 21) {
    return hasMorning || hasAfternoon || hasNight;
  }
  return hasMorning || hasAfternoon || hasEvening;
}

String generateLlmGreeting(int hour, int minute, int wday, const String &ownerName) {
  if (WiFi.status() != WL_CONNECTED) {
    return "";
  }
  if (!hasActiveLlmKey()) {
    return "";
  }

  const char *DAYS[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
  String dayStr = (wday >= 0 && wday < 7) ? DAYS[wday] : "Today";

  String target = ownerName.length() ? ownerName : "friend";
  const char *timeOfDay = "unknown";
  const char *forbiddenRule = "- Clock time is unknown right now, so give a timeless warm Hi/Hello greeting. NEVER say Good morning, Good afternoon, Good evening, Good night, Subah, Dopahar, or Shaam!";
  String timeLabel = "Unknown time";

  static const char *const MORNING_SEEDS[] = {
    "fresh & energetic morning start",
    "playful morning hype ready to tackle the day",
    "witty companion glad to see you awake and kicking",
    "warm affectionate buddy cheering your morning vibe"
  };
  static const char *const AFTERNOON_SEEDS[] = {
    "sunny midday companion check-in",
    "witty & energetic afternoon break vibe",
    "playful lunch/focus companion cheering its owner on",
    "warm cheerful desk buddy glad to see you"
  };
  static const char *const EVENING_SEEDS[] = {
    "cozy & warm evening unwind vibe",
    "playful evening check-in asking how the day went",
    "affectionate desk buddy thrilled to hang out this evening",
    "witty relaxed vibe after a busy day"
  };
  static const char *const NIGHT_SEEDS[] = {
    "cozy calm night-owl companion vibe",
    "warm affectionate late-night desk check-in",
    "playful soft late-evening companion greeting",
    "chill night-time desk buddy glad you're around"
  };
  static const char *const ANY_SEEDS[] = {
    "warm & cheerful desk companion saying hello",
    "witty & affectionate little buddy thrilled to see you",
    "curious & playful hello ready to hang out",
    "bright energetic desk pet companion greeting"
  };

  const char *mood = nullptr;
  if (hour >= 5 && hour < 12) {
    timeOfDay = "morning";
    forbiddenRule = "- It is MORNING right now. NEVER say Good afternoon, Good evening, or Good night.";
    mood = MORNING_SEEDS[random(sizeof(MORNING_SEEDS) / sizeof(MORNING_SEEDS[0]))];
  } else if (hour >= 12 && hour < 17) {
    timeOfDay = "afternoon";
    forbiddenRule = "- It is AFTERNOON right now. NEVER say Good morning, Morning, Subah, Suprabhat, Good evening, or Good night.";
    mood = AFTERNOON_SEEDS[random(sizeof(AFTERNOON_SEEDS) / sizeof(AFTERNOON_SEEDS[0]))];
  } else if (hour >= 17 && hour < 21) {
    timeOfDay = "evening";
    forbiddenRule = "- It is EVENING right now. NEVER say Good morning, Morning, Subah, Suprabhat, or Good afternoon.";
    mood = EVENING_SEEDS[random(sizeof(EVENING_SEEDS) / sizeof(EVENING_SEEDS[0]))];
  } else if (hour >= 21 || (hour >= 0 && hour < 5)) {
    timeOfDay = "night";
    forbiddenRule = "- It is NIGHT right now. NEVER say Good morning, Morning, Subah, Suprabhat, or Good afternoon.";
    mood = NIGHT_SEEDS[random(sizeof(NIGHT_SEEDS) / sizeof(NIGHT_SEEDS[0]))];
  } else {
    mood = ANY_SEEDS[random(sizeof(ANY_SEEDS) / sizeof(ANY_SEEDS[0]))];
  }

  if (hour >= 0 && hour < 24) {
    int h12 = hour % 12;
    if (h12 == 0) h12 = 12;
    char tb[40];
    snprintf(tb, sizeof(tb), "%02d:%02d %s (%s, %s)", h12, constrain(minute, 0, 59),
             (hour >= 12) ? "PM" : "AM", timeOfDay, dayStr.c_str());
    timeLabel = String(tb);
  }
  uint32_t seed = random(1000, 9999);

  const char *greetLangRule = isGnaniTtsSelected()
      ? "natural, warm, lively conversational Hindi in Devanagari script ONLY (never Roman Hinglish, never Urdu script)."
      : ((replyLang == "en")
             ? "natural, crisp conversational English."
             : "natural, warm, lively conversational Hinglish (Hindi + English) in Roman script.");
  String prompt;
  prompt.reserve(640);
  prompt += F("You are Kiwi, a living boy desktop AI robot pet (he/him).\nYou just noticed your owner (");
  prompt += target;
  prompt += F(") at the desk for a greeting.\n");
  prompt += getPersonalityStyleHint();
  prompt += F("\nMoment inspiration: ");
  prompt += mood;
  prompt += F(" (Seed: ");
  prompt += seed;
  prompt += F(")\nVerified Current Local Time: ");
  prompt += timeLabel;
  {
    uint8_t bm = birthdayMonth.load();
    uint8_t bd = birthdayDay.load();
    if (festivalIsValidMonthDay((int)bm, (int)bd)) {
      char bbuf[96];
      snprintf(bbuf, sizeof(bbuf), "\nOwner Birthday: %u %s (%02u-%02u)",
               (unsigned)bd, festivalMonthName((int)bm), (unsigned)bm, (unsigned)bd);
      prompt += bbuf;
      struct tm ti;
      if (timeSynced && getLocalTime(&ti, 5) && ti.tm_year > (2016 - 1900)) {
        int ny = 0, nm = 0, nd = 0;
        int days = festivalDaysUntilBirthday(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
                                             bm, bd, &ny, &nm, &nd);
        if (days == 0) {
          prompt += F(" (today is the owner's birthday!)");
        } else if (days == 1) {
          prompt += F(" (tomorrow is the owner's birthday — you may mention it naturally)");
        } else if (days > 1 && days <= 7) {
          char db[64];
          snprintf(db, sizeof(db), " (next=%d %s %d, in %d days — may mention briefly if natural)",
                   nd, festivalMonthName(nm), ny, days);
          prompt += db;
        } else if (days > 7) {
          char db[72];
          snprintf(db, sizeof(db), " (next=%d %s %d, in %d days; background only, do not mention)",
                   nd, festivalMonthName(nm), ny, days);
          prompt += db;
        }
      } else {
        prompt += F(" (background fact only, do not force mention)");
      }
      prompt += '.';
    }
  }
  {
    FestivalId f1 = FEST_NONE, f2 = FEST_NONE;
    int festDayKey = -1;
    if (getTodayFestivalPair(f1, f2, festDayKey)) {
      const FestivalInfo *i1 = festivalInfo(f1);
      if (f1 == FEST_BIRTHDAY) {
        prompt += F("\nVerified Festival Today: owner's Birthday (wish: Happy Birthday).");
      } else {
        prompt += F("\nVerified Festival Today: ");
        prompt += i1->name;
        if (i1->expected)
          prompt += F(" (expected date, moon sighting may shift)");
        prompt += F(" (wish: ");
        prompt += i1->greeting;
        prompt += ')';
      }
      if (f2 != FEST_NONE) {
        const FestivalInfo *i2 = festivalInfo(f2);
        prompt += F(" + ");
        prompt += i2->name;
        if (i2->expected)
          prompt += F(" (expected date, moon sighting may shift)");
        prompt += F(" (wish: ");
        prompt += i2->greeting;
        prompt += ')';
      }
      if (s_lastFestGreetDayKey != festDayKey) {
        prompt += F(" This is a calendar fact. Naturally include the festival wish in your one sentence.");
      } else {
        prompt += F(" This is a calendar fact. You may mention it briefly if natural.");
      }
    }
  }
  {
    Mood curM = moodGetCurrent();
    uint16_t streak = moodGetInteractionStreak();
    if (streak >= 2) {
      prompt += F("\nInteraction Streak: ");
      prompt += String(streak);
      prompt += F(" days in a row.");
    }
    if (curM.valence > 0.25f) {
      prompt += F("\nMood Carryover: Happy/warm from recent bonding.");
    } else if (curM.valence < -0.25f) {
      prompt += F("\nMood Carryover: Slightly low/missed your company.");
    }
  }
  if (s_recentGreetCount > 0) {
    prompt += F("\nDO NOT REPEAT THESE RECENT GREETINGS:\n");
    for (int i = 0; i < s_recentGreetCount; i++) {
      int idx = (s_recentGreetWrite - 1 - i + MAX_RECENT_GREETINGS) % MAX_RECENT_GREETINGS;
      prompt += F("- ");
      prompt += s_recentGreetings[idx];
      prompt += '\n';
    }
  }
  prompt += F("\nStrict Rules:\n- Match your Active Personality tone and speak in ");
  prompt += greetLangRule;
  prompt += F("\n- Be natural, witty/warm, and fresh every time! NEVER repeat the same greeting phrasing.\n");
  prompt += forbiddenRule;
  prompt += F("\n- BANNED CLICHES: NEVER mention chai, coffee, water, paani, clock numbers, temperature, or weather forecasts.\n"
              "- Length: STRICTLY 1 single COMPLETE sentence (8-14 words max). Keep it short, punchy, and quick to speak!\n"
              "- Output ONLY the spoken words. No quotes, no asterisks, no emojis, no explanations.");

  KLOG_DEBUG("[GREETING] Requesting dynamic LLM greeting..." "\n");
  String res = askLLM(prompt, nullptr, false, false, false); // single attempt, no history/actions/failover
  // F59: strip robot/action tags without executing unexpected sound/cameo during greeting
  res = stripRobotTags(res);
  res.replace("\"", "");
  res.replace("*", "");
  res.trim();

  trimToFirstSentence(res, 15);

  if (res.length() > 0 && isGreetingMismatchForHour(res, hour)) {
    Serial.printf("[GREETING] Rejected mismatched LLM greeting for hour=%d: \"%s\" -> fallback\n",
                  hour, res.c_str());
    return "";
  }

  KLOG_DEBUG("[GREETING] Dynamic LLM greeting generated: \"%s\"\n", res.c_str());
  return res;
}

static void recordSpokenGreeting(const String &res) {
  if (res.length() == 0)
    return;
  s_recentGreetings[s_recentGreetWrite] = res;
  s_recentGreetWrite = (s_recentGreetWrite + 1) % MAX_RECENT_GREETINGS;
  if (s_recentGreetCount < MAX_RECENT_GREETINGS) {
    s_recentGreetCount++;
  }
}

bool deliverGreeting(int hour, int minute, int wday, const String &ownerName,
                     const String &fallbackText, const char *logTag) {
  static constexpr uint32_t kGreetingDeadlineMs = 25000UL;
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  bool canSpeak = wifiOk && (speakerVolume > 0) && hasActiveTtsKey();
  bool canLlm = canSpeak && hasActiveLlmKey();

  bool skipLlmForCrash = false;
  if (logTag && strcmp(logTag, "[BOOT]") == 0 &&
      greetingShouldSkipLlmAfterCrash()) {
    skipLlmForCrash = true;
    Serial.printf("[BOOT] WARN: previous crash/brownout during greeting stage=%s; skipping LLM greeting\n",
                  s_prevGreetStageName);
  }

  uint32_t freeHeapG = ESP.getFreeHeap();
  uint32_t maxBlkG = ESP.getMaxAllocHeap();
  bool allowLlm = canLlm && !skipLlmForCrash;
  bool allowTts = canSpeak;
  if (allowTts &&
      (maxBlkG < KIWI_VOICE_MIN_MAXBLK || freeHeapG < KIWI_KEEP_WARM_MIN_FREE)) {
    allowTts = false;
    allowLlm = false;
    Serial.printf("[BOOT] Greeting speech skipped (maxblk=%lu < %lu or free=%lu < %lu)\n",
                  (unsigned long)maxBlkG, (unsigned long)KIWI_VOICE_MIN_MAXBLK,
                  (unsigned long)freeHeapG, (unsigned long)KIWI_KEEP_WARM_MIN_FREE);
  } else if (allowLlm && !isGeminiTlsWarm() &&
             (maxBlkG < KIWI_VOICE_MIN_MAXBLK || freeHeapG < 28000UL)) {
    allowLlm = false;
  }
  const char *greetMode = allowLlm ? "llm" : (allowTts ? "template" : "banner");
  Serial.printf("[BOOT] Greeting heap guard: free=%lu maxblk=%lu mode=%s\n",
                (unsigned long)freeHeapG, (unsigned long)maxBlkG, greetMode);

  String greeting = "";
  bool spoken = false;
  bool cancelled = false;
  bool deadlineHit = false;

  if (allowTts) {
    // F59: atomically claim busyProcessing — never clear another turn's busy flag
    bool expectedBusy = false;
    if (!busyProcessing.compare_exchange_strong(expectedBusy, true,
                                                std::memory_order_acq_rel)) {
      Serial.printf("%s Skipped greeting: another turn is active\n", logTag);
      return false;
    }
    uint32_t greetStartAt = millis();
    lastProgressAt = greetStartAt;
    cancelRequest = false;
    robotStateDesc = "Greeting...";
    // Stay in EMOTION_IDLE while LLM + TTS prepare; AiTtsService flips
    // IDLE -> SPEAKING the moment audio actually starts playing.
    if (currentEmotion != EMOTION_IDLE) {
      setEmotion(EMOTION_IDLE);
    }

    if (allowLlm) {
      setGreetingRtcStage(GREET_STAGE_LLM);
      Serial.printf("[BOOT] heap stage=greeting_start free=%lu maxblk=%lu\n",
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());
  logGreetingStage("llm");
      feedLoopWDT();
      greeting = generateLlmGreeting(hour, minute, wday, ownerName);
      feedLoopWDT();
      lastProgressAt = millis();
      if ((uint32_t)(millis() - greetStartAt) >= kGreetingDeadlineMs) {
        Serial.printf("[BOOT] WARN: greeting deadline exceeded (%lums) after llm -> banner fallback\n",
                      (unsigned long)(millis() - greetStartAt));
        deadlineHit = true;
      }
    }

    cancelled = cancelRequest || startRecording || inCircadianSleep || manualSleep;
    if (!cancelled && !deadlineHit) {
      FestivalId f1 = FEST_NONE, f2 = FEST_NONE;
      int festDayKey = -1;
      bool hasFestToday = getTodayFestivalPair(f1, f2, festDayKey);
      bool firstFestGreet = hasFestToday && (s_lastFestGreetDayKey != festDayKey);
      if (greeting.length() == 0) {
        greeting = fallbackText;
        if (firstFestGreet) {
          String wish = isGnaniTtsSelected()
                            ? String(festivalWishHi(f1))
                            : (String(festivalInfo(f1)->greeting) + "!");
          if (f2 != FEST_NONE) {
            wish += " ";
            wish += isGnaniTtsSelected()
                        ? String(festivalWishHi(f2))
                        : (String(festivalInfo(f2)->greeting) + "!");
          }
          greeting = wish + " " + greeting;
        }
      }
      if (firstFestGreet) {
        s_lastFestGreetDayKey = festDayKey;
      }
      setGreetingRtcStage(GREET_STAGE_TTS);
      logGreetingStage("tts");
      feedLoopWDT();
      Serial.printf("%s Firing spoken greeting: %s\n", logTag, greeting.c_str());
      spoken = speakText(greeting);
      feedLoopWDT();
      cancelled = cancelRequest || startRecording;
    }

    resyncTouch();
    if (cancelled || cancelRequest) {
      cancelRequest = false;
      if (startRecording) {
        toneStop();
        setEmotion(EMOTION_LISTENING);
        robotStateDesc = "Listening...";
      } else {
        spkEndSpeech();
        setEmotion(EMOTION_IDLE);
        robotStateDesc = "Ready";
        returnIdleAt = 0;
      }
      setGreetingRtcStage(GREET_STAGE_IDLE);
      busyProcessing.store(false, std::memory_order_release);
      return false;
    }

    busyProcessing.store(false, std::memory_order_release);
    robotStateDesc = "Ready";
    if (!deadlineHit && spoken) {
      setGreetingRtcStage(GREET_STAGE_DONE);
      logGreetingStage("done");
  Serial.printf("[BOOT] heap stage=greeting_done free=%lu maxblk=%lu\n",
                (unsigned long)ESP.getFreeHeap(),
                (unsigned long)ESP.getMaxAllocHeap());
      setGreetingRtcStage(GREET_STAGE_IDLE);
      // F59: record in anti-repeat ring ONLY after TTS actually succeeded
      recordSpokenGreeting(greeting);
      maybeSpeakMorningAqiLine(hour);
      setEmotion(EMOTION_HAPPY);
      setFlourish(FL_STAR);
      returnIdleAt = millis() + 1200;
      emotionAutoReturnAt = returnIdleAt.load();
      return true;
    }
    setGreetingRtcStage(GREET_STAGE_IDLE);
    if (!deadlineHit) {
      Serial.printf("%s TTS failed -> falling back to OLED banner\n", logTag);
    }
  }

  // Offline / Muted / Missing TTS key / TTS failure -> clean ASCII banner + sparkle fallback
  if (bannerActive) {
    // F59: do not overwrite an already-active banner
    return false;
  }
  String visualText = fallbackText;
  visualText.trim();
  if (visualText.length() == 0) {
    visualText = greeting;
  }
  Serial.printf("%s Firing banner greeting: %s\n", logTag, visualText.c_str());
  setEmotion(EMOTION_HAPPY);
  setFlourish(FL_STAR);
  if (visualText.length() > 0) {
    DisplayLockGuard lock(150);
    if (lock.locked()) {
      bannerText = visualText;
      bannerScrollX = SCREEN_WIDTH + 10;
      bannerLoops = 0;
      bannerActive = true;
    } else {
      returnIdleAt = millis() + 1200;
      emotionAutoReturnAt = returnIdleAt.load();
    }
  } else {
    returnIdleAt = millis() + 1200;
    emotionAutoReturnAt = returnIdleAt.load();
  }
  if (speakerVolume > 0) {
    soundGreeting();
  }
  return true;
}

void checkGreetings() {
  if (!timeSynced || gamesIsActive())
    return;

  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 10))
    return;

  int curHour = timeinfo.tm_hour;
  int curPeriod = getGreetPeriod(curHour);
  int curLogicalDay = getLogicalGreetDayKey();

  // Do NOT greet at boot: on first valid time sync, record current period & logical day
  if (lastGreetPeriod == -1) {
    lastGreetPeriod = curPeriod;
    lastGreetLogicalDay = curLogicalDay;
    KLOG_DEBUG("[GREETINGS] Initialized at boot: period=%d (%s), day=%d. No "
                  "boot greeting.\n",
                  curPeriod, PERIOD_NAMES[curPeriod], curLogicalDay);
    return;
  }

  // Fire at most ONCE per period per logical day
  if (curPeriod == lastGreetPeriod && curLogicalDay == lastGreetLogicalDay)
    return;

  // Record period silently when greetings are disabled or past the opening 90-min window.
  // For morning (05:00..11:59), anchor the 90-min window to quiet-end / wake time (default 07:00)
  // so 05:00..06:30 quiet hours don't swallow the morning greeting.
  bool pastOpeningWindow = false;
  if (curPeriod == DAY_PERIOD_MORNING) {
    int wakeH = circadianSleepEnabled ? circadianSleepEnd : 7;
    int wakeM = circadianSleepEnabled ? circadianSleepEndMin : 0;
    int morningStartMin = wakeH * 60 + wakeM;
    if (morningStartMin < 5 * 60) morningStartMin = 5 * 60;
    if (morningStartMin > 11 * 60 + 30) morningStartMin = 11 * 60 + 30;
    int curMinOfDay = curHour * 60 + timeinfo.tm_min;
    if (curMinOfDay < morningStartMin) {
      return;
    }
    pastOpeningWindow = (curMinOfDay - morningStartMin) >= 90;
  } else {
    pastOpeningWindow = getKiwiDayPeriodMinutesIn(curHour, timeinfo.tm_min) >= 90;
  }

  if (!greetingsEnabled || pastOpeningWindow) {
    lastGreetPeriod = curPeriod;
    lastGreetLogicalDay = curLogicalDay;
    return;
  }
  if (otaInProgress)
    return;
  if (isNightQuietTime())
    return;
  if (busyProcessing || startRecording || isRobotTimerActive() || isRobotTimerRinging())
    return;
  if (inCircadianSleep || manualSleep || sleepyWakeIsActive() || sleepyFallAsleepIsActive())
    return;
  if (bannerActive || showClockScreen || showWeatherScreen ||
      isKiwiHungry() || isKiwiAngry())
    return;
  if (currentEmotion == EMOTION_SPEAKING || isSpeechPlaying() || isTonePlaying())
    return;

  // Record period & logical day before firing so cancelled/completed greetings don't re-trigger in the same slot
  lastGreetPeriod = curPeriod;
  lastGreetLogicalDay = curLogicalDay;

  String owner = getOwnerName();
  owner.trim();
  String fallback = buildPeriodicGreeting(curPeriod, owner);

  KLOG_DEBUG("[GREETINGS] Triggering %s greeting (hour=%02d:%02d, day=%d)\n",
                PERIOD_NAMES[curPeriod], curHour, timeinfo.tm_min, curLogicalDay);
  deliverGreeting(curHour, timeinfo.tm_min, timeinfo.tm_wday, owner, fallback, "[GREETINGS]");
}
