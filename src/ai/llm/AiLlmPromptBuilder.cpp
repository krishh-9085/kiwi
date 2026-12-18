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
#include "net/WifiManager.h"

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
    return String(" [CLOCK: ") + buf +
           " — background only; mention time/date only if asked.]";
  }
  return " [CLOCK: unknown; never guess time/greeting.]";
}

static String getLlmWeatherContextPrompt() {
  if (!hasValidWeatherData())
    return "";
  String city = weatherCity;
  String desc = weatherDesc;
  int tempC = (int)roundf(weatherTemp);
  if (displayLock(30)) {
    city = weatherCity;
    desc = weatherDesc;
    tempC = (int)roundf(weatherTemp);
    displayUnlock();
  }
  if (!desc.length())
    return "";
  String out = " [WEATHER: ";
  if (city.length() > 0) {
    out += city;
    out += ", ";
  }
  out += String(tempC) + "C, " + desc +
         " — background only; mention weather only if asked.]";
  return out;
}

static String getLlmRemindersContextPrompt() {
  if (getActiveReminderCount() <= 0) {
    return " [ACTIVE REMINDERS: None]";
  }
  return String(" [ACTIVE REMINDERS: ") + getRemindersSummary(false) + "]";
}

static String getReplyLangInstruction() {
  const char *directRule =
      " Start DIRECTLY with the answer — no filler intros ('Ye lo', 'Sure', 'Chalo sunata hoon').";
  const char *genderRule =
      (replyLang == "en")
          ? " GENDER: Boy (he/him)."
          : " GENDER: Boy (ladka; use 'hoon/raha hoon/mera/gaya/karunga', never feminine).";
  if (replyLang == "en") {
    return String(" LANG: Natural crisp English.") + directRule + genderRule;
  }
  if (replyLang == "hi") {
    return String(" LANG: Natural Hinglish/Hindi.") + directRule + genderRule;
  }
  return String(" LANG: Mirror user's language/script.") + directRule +
         genderRule;
}

static String getSmartActionInstruction() {
  return " ACTIONS (append at end only if needed): "
         "[ACTION: emotion happy/sad/angry/cool/surprised/sleepy/wink/laughing/"
         "excited/curious/confused/proud/smug/scared/nervous/cute/crying/hearts/"
         "dizzy/singing/party/evil] (optional ':0.0-1.0' intensity e.g. happy:0.4) "
#if LLM_MOOD_JSON_TAG_ENABLED
         "[MOOD: {\"valence\":-1..1,\"arousal\":0..1}] "
#endif
         "[ACTION: skin kiwi/emo] "
         "[ACTION: light on/off/auto/red/green/blue/yellow/pink/purple/orange/cyan/white/warm/cool/dim/bright/0-100] "
         "[ACTION: volume 0-100] [ACTION: timer SECS] "
         "[ACTION: reminder HH:MM/+SECS/*SECS LABEL] "
         "[ACTION: personality friendly/funny/serious/savage/cute] "
         "[ACTION: weather] "
         "[ACTION: pc sleep/wake/lock/play/next/prev/mute/vol_up/vol_dn] "
         "(PC only if laptop/computer asked) "
         "[ACTION: music SONG_NAME] (ONLY when user explicitly asks to play a song/music track; NEVER use for kahani/story, jokes, poem, or prayer/chalisa/mantra/aarti!) "
         "[ACTION: dance] [ACTION: sleep] (Kiwi only).";
}

static String getVoiceExpressionInstruction() {
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    return " VOCAL (Fish Audio S3 Pro): Use '[ACTION: sound laugh]' or '[ACTION: dance]' ONLY when "
           "the user explicitly asks you to laugh or dance — NEVER replace greetings or normal replies with them. "
           "You may start each sentence with one primary bracket cue (or max 2 combined like [mysterious][whispering] or [angry][shouting]) "
           "chosen for your active personality and the moment. "
           "Documented cues: [happy] [sad] [angry] [excited] [calm] [nervous] [confident] [surprised] [satisfied] [delighted] "
           "[scared] [worried] [upset] [frustrated] [depressed] [empathetic] [embarrassed] [disgusted] [moved] [proud] [relaxed] "
           "[grateful] [curious] [sarcastic] [anxious] [confused] [disappointed] [hopeful] [optimistic] [bored] [determined] "
           "[in a hurry tone] [shouting] [screaming] [whispering] [soft tone] [emphasis] "
           "[laughing] [chuckling] [sobbing] [sighing] [gasping] [yawning] [break] [long-break], "
           "Rules: for whisper/quiet/secret delivery, ALWAYS start the sentence with [whispering] (or [soft tone] for gentle). "
           "Use scoped <whisper>...</whisper> ONLY when 1-2 words inside an otherwise normal sentence must be quieter — NEVER wrap a whole or half sentence in <whisper>. "
           "Same rule for delivery cues: put [shouting], [screaming], [in a hurry tone], [soft tone] at sentence start; use scoped <emphasis>/<stress>/<fast>/<slow>/<forceful> only for a few words. "
           "Use [sarcastic] for teasing/roasting; [laughing] or [chuckling] with actual laugh text after it; [break] for a short pause. "
           "Cues are never spoken aloud. NEVER invent face-only tags like [cute] or [shy] for Fish.";
  }
  return " VOICE: Plain text only. Use '[ACTION: sound laugh]' or '[ACTION: dance]' "
         "ONLY when the user explicitly commands you to laugh or dance — NEVER "
         "skip speaking on greetings or questions. "
         "Start each sentence with a face tag (not spoken) from: "
         "[curious] [happy] [excited] [laughing] [smug] [proud] [surprised] "
         "[wink] [cute] [confused] [sad] [angry] [shy] [cool] [scared].";
}

String buildLlmSystemPrompt() {
  String sys = getEffectiveSystemPrompt();
  sys += getReplyLangInstruction();
  sys += getFormattedMemoryPrompt();
  sys += getLlmTimeContextPrompt();
  sys += getLlmWeatherContextPrompt();
  sys += getLlmRemindersContextPrompt();
  {
    MoodBucket mb = moodGetBucket();
    char reason[48] = {0};
    moodGetLastReason(reason, sizeof(reason));
    if (mb != MOOD_CALM || (reason[0] && strcmp(reason, "init") != 0 &&
                            strcmp(reason, "neutral") != 0)) {
      sys += " CURRENT MOOD: ";
      sys += moodBucketName(mb);
      if (reason[0]) {
        sys += " (reason: ";
        sys += reason;
        sys += ")";
      }
      sys += ".";
    }
  }
  sys += getSmartActionInstruction();
  sys += getVoiceExpressionInstruction();
  return sys;
}

// ============================================================

// STREAMING TOKEN EXTRACTION & SENTENCE PIPELINING

// ============================================================

