#include "ai/llm/AiLlmService.h"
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
  if (timeSynced && getLocalTime(&ti, 5)) {
    const char *DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const char *dayStr = (ti.tm_wday >= 0 && ti.tm_wday < 7) ? DAYS[ti.tm_wday] : "";
    const char *period = "Night";
    if (ti.tm_hour >= 5 && ti.tm_hour < 12) period = "Morning";
    else if (ti.tm_hour >= 12 && ti.tm_hour < 17) period = "Afternoon";
    else if (ti.tm_hour >= 17 && ti.tm_hour < 21) period = "Evening";
    int h12 = ti.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    char buf[48];
    snprintf(buf, sizeof(buf), "%02d:%02d %s (%s, %s)", h12, ti.tm_min,
             (ti.tm_hour >= 12) ? "PM" : "AM", period, dayStr);
    return String(" [CLOCK:") + buf + "]";
  }
  return " [CLOCK:unknown]";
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
    out += city;
    out += ",";
  }
  out += String(tempC) + "C," + desc + "]";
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
  return String(" [REMINDERS:") + getRemindersSummary(false) + "]";
}

static String getReplyLangInstruction() {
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
  if (ttsProvider == "gnani") {
    return String(" VOCAL (Gnani): [ACTION: sound laugh]/[ACTION: dance] only if asked, never instead of replies. ") +
           "Start EVERY sentence with 1 bracket cue (max 2, last drives face; never spoken)." +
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
  String key = personalityMode + "\x01" + replyLang + "\x01" + ttsProvider +
               "\x01" + (longMode ? "1" : "0") + "\x01" + systemPrompt;
  if (!s_promptCacheValid || key != s_promptCacheKey) {
    String head = "Answer completely: N points=exact N numbered; finish stories/lists/recitations fully (summary only if asked); simple Q=short; never stop mid-sentence/list; follow-up only after done. ";
    head += getEffectiveSystemPrompt();
    head += getReplyLangInstruction();
    String tail = getSmartActionInstruction();
    tail += getVoiceExpressionInstruction();
    if (longMode) {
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
  String dyn = " [CONTEXT: background only; mention time/weather/AQI/reminders only if asked.]";
  dyn += getFormattedMemoryPrompt();
  dyn += getLlmTimeContextPrompt();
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

