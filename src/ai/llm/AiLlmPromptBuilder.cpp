#include "ai/llm/AiLlmService.h"
#include "behavior/state/FestivalCalendar.h"
#include "config/BehaviorConfig.h"
#include "face/emotions/MoodState.h"

#include "ai/shared/AiTransport.h"

#include "ai/llm/AiChatHistory.h"

#include "core/Timing.h"

#include "ai/shared/AiTextTools.h"

#include "memory/MemoryService.h"

#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"

#include "behavior/interaction/InteractionManager.h"

#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"

#include "integrations/WeatherService.h"
#include "integrations/AqiService.h"
#include "net/WifiManager.h"

#include "core/PsramUtils.h"
#include "web/server/WebPortal.h"

#include <WiFi.h>

#include <HTTPClient.h>

#include <WiFiClientSecure.h>
#include <time.h>


static String getLlmTimeContextPrompt() {
  struct tm ti;
  if (timeSynced && getLocalTime(&ti, 5) && ti.tm_year > (2016 - 1900)) {
    const char *DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const char *MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const char *dayStr = (ti.tm_wday >= 0 && ti.tm_wday < 7) ? DAYS[ti.tm_wday] : "";
    const char *monStr = (ti.tm_mon >= 0 && ti.tm_mon < 12) ? MONTHS[ti.tm_mon] : "";
    const char *period = "Night";
    if (ti.tm_hour >= 5 && ti.tm_hour < 12) period = "Morning";
    else if (ti.tm_hour >= 12 && ti.tm_hour < 17) period = "Afternoon";
    else if (ti.tm_hour >= 17 && ti.tm_hour < 21) period = "Evening";
    int h12 = ti.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    char buf[192];
    snprintf(buf, sizeof(buf),
             " %02d:%02d IST (%d:%02d %s, %s, %s) DATE:%d %s %d. "
             "When asked the time, reply with THIS EXACT time in natural Hindi/English words (no poetry, no guessing, never off by an hour).",
             ti.tm_hour, ti.tm_min, h12, ti.tm_min,
             (ti.tm_hour >= 12) ? "PM" : "AM",
             period, dayStr, ti.tm_mday, monStr, ti.tm_year + 1900);
    return String(" [CLOCK:") + buf + "]";
  }
  return " [CLOCK:unknown. If asked the current time, honestly say you do not know the time yet; never guess or invent a time.]";
}

static String getLlmBirthdayContextPrompt() {
  uint8_t bm = birthdayMonth.load();
  uint8_t bd = birthdayDay.load();
  if (!festivalIsValidMonthDay((int)bm, (int)bd)) {
    return " [OWNER BIRTHDAY: not set. If asked when the owner's birthday is, honestly say it is not set yet and ask to set it in the portal. Never guess or invent a date.]";
  }
  char head[96];
  snprintf(head, sizeof(head), " [OWNER BIRTHDAY: %u %s (%02u-%02u); authoritative fact.",
           (unsigned)bd, festivalMonthName((int)bm), (unsigned)bm, (unsigned)bd);
  String out = head;
  struct tm ti;
  if (timeSynced && getLocalTime(&ti, 5) && ti.tm_year > (2016 - 1900)) {
    int ny = 0, nm = 0, nd = 0;
    int days = festivalDaysUntilBirthday(ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
                                         bm, bd, &ny, &nm, &nd);
    if (days == 0) {
      out += " today is the owner's birthday;";
    } else if (days == 1) {
      char nb[72];
      snprintf(nb, sizeof(nb), " tomorrow is the owner's birthday; next=%d %s %d, in 1 day;",
               nd, festivalMonthName(nm), ny);
      out += nb;
    } else if (days > 1) {
      char nb[72];
      snprintf(nb, sizeof(nb), " next=%d %s %d, in %d days;",
               nd, festivalMonthName(nm), ny, days);
      out += nb;
    }
  }
  out += " If asked when the owner's birthday is, answer this exact date. Never say you do not know it, never guess a different date.]";
  return out;
}

static String getLlmFestivalContextPrompt() {
  struct tm ti;
  if (!timeSynced || !getLocalTime(&ti, 5) || ti.tm_year <= (2016 - 1900))
    return "";
  int y = ti.tm_year + 1900;
  int m = ti.tm_mon + 1;
  int d = ti.tm_mday;
  uint8_t bm = birthdayMonth.load();
  uint8_t bd = birthdayDay.load();
  FestivalId f1 = festivalOnDate(y, m, d, bm, bd);
  FestivalId f2 = festivalSecondOnDate(y, m, d, bm, bd);
  String out = " [FESTIVAL:";
  if (f1 != FEST_NONE) {
    const FestivalInfo *i1 = festivalInfo(f1);
    out += "today=";
    out += i1->name;
    if (i1->expected)
      out += " (expected, moon sighting may shift by a day)";
    if (f2 != FEST_NONE) {
      const FestivalInfo *i2 = festivalInfo(f2);
      out += " + ";
      out += i2->name;
      if (i2->expected)
        out += " (expected)";
    }
    out += "; wish=\"";
    out += i1->greeting;
    if (f2 != FEST_NONE) {
      out += " + ";
      out += festivalInfo(f2)->greeting;
    }
    out += "\"";
  } else {
    out += "today=none";
    int nextDays = -1;
    FestivalId nextF = festivalNextAfter(y, m, d, bm, bd, 45, &nextDays);
    if (nextF != FEST_NONE && nextDays == 1) {
      out += "; tomorrow=";
      out += festivalInfo(nextF)->name;
      int next2Days = -1;
      int d2 = d + 1, m2 = m, y2 = y;
      static const uint8_t kDim[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
      int maxD = kDim[m2 - 1] + ((m2 == 2 && ((y2 % 4 == 0 && y2 % 100 != 0) || y2 % 400 == 0)) ? 1 : 0);
      if (d2 > maxD) { d2 = 1; m2++; if (m2 > 12) { m2 = 1; y2++; } }
      FestivalId next2 = festivalNextAfter(y2, m2, d2, bm, bd, 44, &next2Days);
      if (next2 != FEST_NONE && next2Days > 0) {
        out += "; next=";
        out += festivalInfo(next2)->name;
        out += " in ";
        out += String(next2Days + 1);
        out += " days";
      }
    } else if (nextF != FEST_NONE && nextDays > 0) {
      out += "; next=";
      out += festivalInfo(nextF)->name;
      out += " in ";
      out += String(nextDays);
      out += " days";
    }
  }
  if (!festivalTableCoversYear(y)) {
    out += "; moving-date festival table ended 2036, do not guess lunar/Hijri dates";
  }
  out += "; authoritative calendar fact]";
  return out;
}

static String sanitizePromptField(const String &raw, size_t maxLen) {
  String cleaned;
  cleaned.reserve(raw.length());
  for (size_t i = 0; i < raw.length(); i++) {
    uint8_t c = (uint8_t)raw[i];
    if (c < 0x20 || c == 0x7F || c == '[' || c == ']' || c == '<' || c == '>')
      continue;
    cleaned += (char)c;
  }
  cleaned.trim();
  String out = utf8Truncate(cleaned, maxLen);
  out.trim();
  return out;
}

static String getLlmWeatherContextPrompt() {
  if (!hasValidWeatherData())
    return "";
  // F23: copy weather globals ONLY inside displayLock (never unlocked fallback copy)
  String city;
  String desc;
  int tempC = 0;
  if (!displayLock(30)) {
    static uint32_t s_lastWeatherLockWarnAt = 0;
    uint32_t now = millis();
    if ((uint32_t)(now - s_lastWeatherLockWarnAt) >= 5000UL) {
      s_lastWeatherLockWarnAt = now;
      Serial.println("[LLM] WARN: weather lock timeout; omitting weather context");
    }
    return "";
  }
  city = weatherCity;
  desc = weatherDesc;
  tempC = (int)roundf(weatherTemp);
  displayUnlock();
  if (!desc.length())
    return "";
  String out = " [WEATHER:";
  if (city.length() > 0) {
    out += sanitizePromptField(city, 40);
    out += ",";
  }
  out += String(tempC) + "C," + sanitizePromptField(desc, 60) + "]";
  if (hasValidAqiData()) {
    int aqi = getAqiValue();
    out += " [AQI:" + String(aqi) + " " + String(getAqiCategoryName(aqi)) + "]";
  }
  return out;
}

static String getLlmRemindersContextPrompt() {
  if (getActiveReminderCount() <= 0) {
    return " [REMINDERS:None]";
  }
  return String(" [REMINDERS:") + sanitizePromptField(getRemindersSummary(false), 300) + "]";
}

bool isGnaniTtsSelected() {
  return ttsProvider == "gnani" || ttsProvider == "gnani_realtime";
}

static bool isDevanagariTtsSelected() {
  return isGnaniTtsSelected() || ttsProvider == "azure";
}

const char *getGnaniScriptRule() {
  return " SCRIPT RULE (highest priority, overrides personality, history, and reply-language setting): "
         "The selected voice is Gnani. If the user speaks Hindi, Hinglish, or Urdu in any script, "
         "reply ONLY in Devanagari Hindi, never Roman Hinglish or Urdu script. "
         "Address the user like a close dost using \"tum\" (तुम/तुम्हारा/तुम्हें), NEVER \"aap\" (आप), NEVER \"ji\"/\"ji ji\"/\"haan ji\"/\"na na\" (जी/जी जी/हाँ जी/ना ना). "
         "If the user speaks pure English, reply in English. Mixed Hindi/Hinglish counts as Hindi. "
         "Keep [emotion cues] and [ACTION:...] tags in English format. Names and technical words may stay natural. "
         "Ex HI: \"[curious] अरे, क्या कर रहे हो?\" Ex EN: \"[happy] Just chilling on your desk!\"";
}

static String getReplyLangInstruction() {
  if (isDevanagariTtsSelected()) {
    return " Start directly (no filler). Boy (ladka: मैं हूँ/कर रहा हूँ/मेरा).";
  }
  const char *tail =
      (replyLang == "en")
          ? " Start directly (no filler). Boy (he/him)."
          : " Start directly (no filler). Boy (ladka: hoon/raha/mera/gaya/karunga).";
  if (replyLang == "en") {
    return String(" LANG:English.") + tail;
  }
  if (replyLang == "hi") {
    return String(" LANG:Hinglish/Hindi.") + tail;
  }
  return String(" LANG:Mirror user's lang/script.") + tail;
}

static String getSmartActionInstruction() {
  return " ACTIONS (add [ACTION: emotion X] when mood is clear): "
         "[ACTION: emotion excited/sad/angry/cool/surprised/sleepy/wink/laughing/"
         "happy/curious/confused/proud/smug/scared/nervous/cute/crying/hearts/"
         "dizzy/singing/party/evil/whisper/calm/tired/shy/caring/bored/suspicious/shiver] "
         "(opt ':0.0-1.0') "
#if LLM_MOOD_JSON_TAG_ENABLED
         "[MOOD:{\"valence\":-1..1,\"arousal\":0..1}] "
#endif
         "[ACTION: skin kiwi/emo] "
         "[ACTION: light on/off/auto/red/green/blue/yellow/pink/purple/orange/cyan/white/warm/cool/dim/bright/0-100] "
         "[ACTION: volume 0-100] [ACTION: timer SECS] "
         "[ACTION: reminder HH:MM/+SECS/*SECS LABEL] "
         "[ACTION: personality friendly/funny/serious/savage/cute] "
         "[ACTION: weather] (PC only if laptop/computer asked) "
         "[ACTION: music SONG_NAME] (ONLY if asked to play music; NEVER for story/joke/poem/prayer!) "
         "[ACTION: dance] [ACTION: sleep] (Kiwi only).";
}

static String getVoiceExpressionInstruction() {
  static const char *const kVarietyGuide =
      " Vary cues; do not repeat [happy]/[curious] by default. "
      "Guide: joke=[laughing], secret=[whispering], wow=[excited], sad/sorry=[sad], "
      "scared=[scared], shy/praise=[shy], tired=[tired], teasing=[smug], caring=[caring], "
      "angry=[angry] ([shouting] only if asked).";
  if (isGnaniTtsSelected()) {
    return String(" VOCAL (Gnani): [ACTION: sound laugh]/[ACTION: dance] only if asked, never instead of replies. ") +
           "MANDATORY: Start the VERY FIRST word of your reply AND every sentence with 1 bracket cue (never omit, max 2, last drives face; never spoken)." +
           kVarietyGuide + " " +
           "Cues: [happy] [cheerful] [delighted] [excited] [surprised] [laughing] [giggling] "
           "[amused] [sad] [crying] [sigh] [scared] [nervous] [mysterious] [angry] "
           "[shouting] [confused] [curious] [proud] [smug] [sarcastic] [cool] "
           "[confident] [calm] [gentle] [caring] [warm] [shy] [embarrassed] [tired] "
           "[sleepy] [whispering] [soft] [cough] [yawn] [clears throat] [pause] "
           "[exhale] [sniffle] [slow] [cute] [wink] [bored] [singing] [party] [evil] "
           "[dizzy] [hearts] [suspicious] [shiver]. "
           "No Gnani angle tags, no Fish scoped tags, no unlisted tags.";
  }
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    return String(" VOCAL (Fish): [ACTION: sound laugh]/[ACTION: dance] only if asked, never instead of replies. ") +
           "Start EVERY sentence with 1 bracket cue (max 2, last drives face; never spoken)." +
           kVarietyGuide + " " +
           "Cues: " + getFishDocumentedCuesPromptList() + ". " +
           "Whisper/quiet: start with [whispering]/[soft tone]; scoped <whisper>/<emphasis>/<stress>/<fast>/<slow>/<forceful> only for 1-2 words. " +
           "[sarcastic]=teasing, [laughing]/[chuckling]+laugh text, [break]=short pause. No face-only tags like [cute]/[shy].";
  }
  return String(" VOICE: [ACTION: sound laugh]/[ACTION: dance] only if asked. ") +
         "Start each sentence with a face tag (not spoken): "
         "[excited] [laughing] [smug] [proud] [surprised] [wink] [cute] "
         "[confused] [sad] [angry] [shy] [cool] [scared] [happy] [curious]." +
         kVarietyGuide;
}

static PsramString s_promptCacheKey;
static PsramString s_promptCachedHead;
static PsramString s_promptCachedTail;
static PsramString s_promptBuiltSys;
static bool s_promptCacheValid = false;

void invalidateLlmPromptCache() {
  s_promptCacheValid = false;
  s_promptCacheKey.clear();
  s_promptCachedHead.clear();
  s_promptCachedTail.clear();
  s_promptBuiltSys.clear();
}

const PsramString &buildLlmSystemPromptPsram() {
  // Single PSRAM copy read by const-ref; invalidated on config save.
  bool longMode = isLlmLongMode();
  bool storyMode = isLlmStoryMode();
  String key = personalityMode + "\x01" + replyLang + "\x01" + ttsProvider +
               "\x01" + llmProvider + "\x01" + (gnaniThinking ? "1" : "0") +
               "\x01" + (longMode ? "1" : "0") + "\x01" +
               (storyMode ? "1" : "0") + "\x01" + systemPrompt;
  if (!s_promptCacheValid || key != s_promptCacheKey) {
    String head = "Answer completely: N points=exact N numbered; finish stories/lists/recitations fully (summary only if asked); simple Q=short; never stop mid-sentence/list; follow-up only after done. ";
    head += "ADDRESSING RULE (all LLMs, mandatory): Always address the user as \"tum\" (तुम/तुम्हारा/तुम्हें). "
            "NEVER say \"aap\" (आप), \"aapka\" (आपका), \"ji\" (जी), \"ji ji\" (जी जी), \"haan ji\" (हाँ जी), or \"na na\" (ना ना). ";
    if (llmProvider == "gnani") {
      head += "GNANI STYLE (mandatory): Start EVERY sentence with 1 bracket cue, e.g. [happy] [curious] [excited] [caring] [smug] [calm] [laughing] [surprised] (never spoken). "
              "Ex: \"[happy] अरे वाह, तुम्हारा नाम कृष्णा है! [excited] चलो आज कुछ मज़ेदार करते हैं।\" "
              "Never end with \"...\" or mid-sentence; finish fully. ";
    }
    head += getEffectiveSystemPrompt();
    head += getReplyLangInstruction();
    String tail = getSmartActionInstruction();
    tail += getVoiceExpressionInstruction();
    if (storyMode) {
      tail += " STORY MODE (mandatory): Start directly with the story itself—NO intro/teaser line (never say 'ready for a story' or 'let me tell you a story'). "
              "Tell ONE complete story from start to finish in a single reply: "
              "beginning (who and where), middle (trouble or twist), climax, and a clear satisfying ending. Stopping without an ending is forbidden. "
              "Length: 6-8 crisp sentences, about 300-480 Devanagari characters total (500-800 characters if English); keep it short, punchy, and complete—longer than that is wrong, not better. "
              "Zero questions anywhere (middle or end), no teaser lines, no follow-up prompts, never end with '...'. "
              "Make it vivid and fun: named character, specific fresh setting (never repeat the same desk-robot story or prior story setting/character), short natural dialogue, one twist, and sound words (धड़ाम, सरसर, टप-टप) where they fit. "
              "Match the requested genre: horror = spooky suspense with no gore; funny = laugh-out-loud twist; moral = at most one short closing line, never a lecture. "
              "Start EVERY sentence with 1 varied emotion cue matching the scene (horror: [mysterious] [scared] [whispering] [surprised]; funny: [excited] [laughing] [smug] [happy]); never repeat one cue back-to-back. ";
      if (isDevanagariTtsSelected()) {
        tail += "If requested in Hindi/Hinglish/Urdu, write the entire story in Devanagari Hindi with dost \"tum\" style (never \"aap\" or \"ji\"); if requested in pure English, tell it in English.";
      } else {
        tail += "Match the language requested by the user.";
      }
    } else if (longMode) {
      tail += " Complete recitation/story from start to end, no summary/filler/follow-up. One cue per verse/paragraph.";
    } else {
      tail += " Simple chat: 1st sentence 6-8 words for fast speech (ignore for lists/steps).";
    }
    if (!s_promptCacheKey.setStrict(key, "prompt_key") ||
        !s_promptCachedHead.setStrict(head, "prompt_head") ||
        !s_promptCachedTail.setStrict(tail, "prompt_tail")) {
      s_promptCacheValid = false;
      s_promptBuiltSys.clear();
      return s_promptBuiltSys;
    }
    s_promptCacheValid = true;
  }
  s_promptBuiltSys.setStrict(s_promptCachedHead.c_str(),
                             s_promptCachedHead.length(), "prompt_sys");
  if (!s_promptBuiltSys.lastAssignOk()) {
    return s_promptBuiltSys;
  }
  String dyn = " [CONTEXT: background only; mention time/weather/AQI/reminders only if asked; FESTIVAL and OWNER BIRTHDAY are authoritative: if asked about today's date/festival or owner's birthday, answer from them exactly, never deny a listed festival or birthday, never invent one not listed; on a festival day you may wish once naturally, do not force it into every reply.]";
  dyn += getFormattedMemoryPrompt();
  {
    String creator = getOwnerName();
    creator.trim();
    if (creator.length() > 0) {
      String cleanCreator = sanitizePromptField(creator, 40);
      dyn += " [CREATOR: You were built and created by ";
      dyn += cleanCreator;
      dyn += ". If asked who made/built/created you, ALWAYS credit ";
      dyn += cleanCreator;
      dyn += "; never claim Gnani, Google, OpenAI, or any company built you.]";
    }
  }
  dyn += getLlmTimeContextPrompt();
  dyn += getLlmBirthdayContextPrompt();
  dyn += getLlmFestivalContextPrompt();
  dyn += getLlmWeatherContextPrompt();
  dyn += getLlmRemindersContextPrompt();
  {
    MoodBucket mb = moodGetBucket();
    char reason[48] = {0};
    moodGetLastReason(reason, sizeof(reason));
    if (mb != MOOD_CALM || (reason[0] && strcmp(reason, "init") != 0 &&
                            strcmp(reason, "neutral") != 0)) {
      dyn += " CURRENT MOOD: ";
      dyn += moodBucketName(mb);
      if (reason[0]) {
        dyn += " (reason: ";
        dyn += reason;
        dyn += ")";
      }
      dyn += ".";
    }
  }
  if (!s_promptBuiltSys.appendStrict(dyn.c_str(), dyn.length(), "prompt_dyn") ||
      !s_promptBuiltSys.appendStrict(s_promptCachedTail.c_str(),
                                     s_promptCachedTail.length(), "prompt_tail_cat")) {
    s_promptBuiltSys.clear();
  } else if (isDevanagariTtsSelected()) {
    // Append SCRIPT RULE last so it overrides personality, context, actions, and voice tail
    const char *rule = getGnaniScriptRule();
    if (!s_promptBuiltSys.appendStrict(rule, strlen(rule), "prompt_gnani_rule")) {
      s_promptBuiltSys.clear();
    }
  }
  Serial.printf("[LLM] prompt_chars=%u\n", (unsigned)s_promptBuiltSys.length());
  return s_promptBuiltSys;
}

String buildLlmSystemPrompt() {
  const PsramString &ps = buildLlmSystemPromptPsram();
  return ps.toString();
}

// ============================================================

// STREAMING TOKEN EXTRACTION & SENTENCE PIPELINING

// ============================================================

