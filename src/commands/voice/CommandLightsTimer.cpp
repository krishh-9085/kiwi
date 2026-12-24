#include "commands/voice/CommandHandler.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/HardwareConfig.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/ConfigManager.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "ai/shared/AiService.h"

// ============================================================
// COMMAND: VOICE REMINDERS & TIME ALARMS (NVS SAVED)
// ============================================================
static String extractReminderLabel(String txt) {
  static const char *const kStripWords[] = {
      "hey kiwi",  "kiwi",      "please",    "mujhe",    "mujhko",  "mere",
      "mera",      "meri",      "remind",    "reminder", "reminders",
      "yaad",      "dilana",    "dila",      "dena",     "lagao",   "laga",
      "baja",      "baje",      "baj",       "clock",    "oclock",  "alarm",
      "subah",     "morning",   "dopahar",   "afternoon","shaam",   "sham",
      "evening",   "raat",      "night",     "kal",      "tomorrow","aaj",
      "today",     "hour",      "hours",     "hr",       "hrs",     "ghanta",
      "ghante",    "minute",    "minutes",   "min",      "mins",    "minto",
      "minut",     "second",    "seconds",   "sec",      "secs",    "am",
      "pm",        "baad",      "after",     "in",       "at",      "on",
      "for",       "to",        "ka",        "ki",       "ke",      "ko",
      "me",        "mein",      "pe",        "par",      "se",      "ek",
      "karo",      "karna",     "kar",       "dena",     "do",      "de",
      "set",       "a",         "an",        "the",      "that",    "karne",
      "har",       "every",     "each",      "daily",    "roj",     "roz",
      "baar",      "bar",       "always",    "chalu",    "start"};

  // Remove standalone numeric tokens (times/durations like 8:30, 20, 7.30)
  String noNums;
  noNums.reserve(txt.length());
  for (int i = 0; i < (int)txt.length(); i++) {
    char c = txt[i];
    if (isdigit((unsigned char)c)) {
      while (i < (int)txt.length() &&
             (isdigit((unsigned char)txt[i]) || txt[i] == ':' || txt[i] == '.')) {
        i++;
      }
      i--;
      noNums += ' ';
    } else if (c == ':' || c == ',' || c == '?' || c == '!') {
      noNums += ' ';
    } else {
      noNums += c;
    }
  }

  String out;
  int start = 0;
  int n = (int)noNums.length();
  while (start < n) {
    while (start < n && noNums[start] == ' ')
      start++;
    if (start >= n)
      break;
    int end = noNums.indexOf(' ', start);
    if (end < 0)
      end = n;
    String tok = noNums.substring(start, end);
    start = end + 1;
    bool skip = false;
    for (size_t k = 0; k < sizeof(kStripWords) / sizeof(kStripWords[0]); k++) {
      if (tok == kStripWords[k]) {
        skip = true;
        break;
      }
    }
    if (!skip && tok.length() > 0) {
      if (out.length() > 0)
        out += ' ';
      out += tok;
    }
  }
  out.trim();
  if (out.length() == 0)
    return "Reminder";
  if (out[0] >= 'a' && out[0] <= 'z')
    out.setCharAt(0, (char)(out[0] - 32));
  return out;
}

bool handleReminderCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  bool hasWallAlarm =
      hasWord(q, {"alarm"}) &&
      (hasWord(q, {"baje", "am", "pm", "subah", "shaam", "raat", "morning",
                   "evening", "night"}) ||
       q.indexOf(':') > 0);
  bool hasRemTrigger =
      hasWord(q, {"remind", "reminder", "reminders"}) ||
      hasAny(q, {"yaad dila", "yaad rakh", "याद दिला", "रिमाइंडर"}) ||
      hasWallAlarm;
  if (!hasRemTrigger) {
    return false;
  }

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q) ||
      hasAny(q, {"what is a reminder", "how does reminder", "explain"})) {
    return false;
  }

  bool isHi = (sttLang == "hi") || containsDevanagari(qIn) ||
              hasAny(q, {"baje", "yaad", "hatao", "batao", "mujhe", "kaun", "har", "paani"});
  bool isRecurring =
      hasWord(q, {"every", "each", "har", "daily", "roj", "roz", "always"}) ||
      hasAny(q, {"har ", "baar baar", "bar bar", "हर ", "रोज"});

  // 1. Cancel / Stop Reminders (never trigger on "turn off the lights" inside a reminder!)
  bool hasCancelReminderVerb =
      hasWord(q, {"stop", "cancel", "clear", "delete", "remove", "dismiss"}) ||
      hasAny(q, {"reminder off", "reminders off", "alarm off", "turn off reminder",
                 "turn off all reminder", "band karo", "band kar", "hata", "hatao",
                 "mitao", "बंद", "हटाओ", "कैंसिल"});
  if (hasCancelReminderVerb) {
    if (isReminderRinging()) {
      stopReminderAlarm();
      speakText(isHi ? "Reminder band kar diya!" : "Reminder dismissed!");
      return true;
    }
    int nCleared = 0;
    bool wantAll = hasWord(q, {"all", "saare", "sare", "sab", "sabhi"});
    String targetKw = "";
    if (!wantAll) {
      if (hasWord(q, {"water", "paani", "pani"}) || hasAny(q, {"पानी"})) {
        targetKw = "paani";
      } else {
        // Item 0 (F75 gap): extract target word from both "<target> wala reminder"
        // and "reminder cancel karo <target> wala"
        auto isStopWord = [](const String &w) -> bool {
          return w.length() < 3 || w == "cancel" || w == "stop" ||
                 w == "delete" || w == "remove" || w == "clear" ||
                 w == "karo" || w == "kar" || w == "mera" || w == "mere" ||
                 w == "my" || w == "the" || w == "wala" || w == "wali" ||
                 w == "reminder" || w == "reminders";
        };
        int walaIdx = q.indexOf(" wala");
        if (walaIdx > 0) {
          String preWala = q.substring(0, walaIdx);
          preWala.trim();
          int sp = preWala.lastIndexOf(' ');
          String cand = (sp >= 0) ? preWala.substring(sp + 1) : preWala;
          cand.trim();
          if (!isStopWord(cand)) {
            targetKw = cand;
          }
        }
        if (targetKw.length() == 0) {
          int remIdx = q.indexOf("reminder");
          if (remIdx > 0) {
            String prefix = q.substring(0, remIdx);
            prefix.trim();
            int sp = prefix.lastIndexOf(' ');
            String lastW = (sp >= 0) ? prefix.substring(sp + 1) : prefix;
            lastW.trim();
            if (!isStopWord(lastW)) {
              targetKw = lastW;
            }
          }
        }
      }
    }
    // F75: NEVER silently cancel all reminders when a specific target word wasn't found!
    if (targetKw.length() > 0) {
      nCleared = cancelRemindersMatching(targetKw);
      if (nCleared == 0 && targetKw == "paani") {
        nCleared = cancelRemindersMatching("water");
      }
      if (nCleared == 0) {
        speakText(isHi ? ("'" + targetKw + "' naam ka koi reminder nahi mila.")
                       : ("I could not find any reminder matching '" + targetKw + "'."));
        return true;
      }
    } else if (wantAll) {
      nCleared = cancelAllReminders();
    } else {
      speakText(isHi ? "Kaun sa reminder cancel karna hai? Sab hatane ke liye 'saare reminder cancel karo' bolo."
                     : "Which reminder should I cancel? Say 'cancel all reminders' to remove all.");
      return true;
    }
    if (nCleared > 0) {
      speakText(isHi ? ("Reminder hata diya (" + String(nCleared) + ")!")
                     : ("Cleared " + String(nCleared) + " reminder(s)!"));
    } else {
      speakText(isHi ? "Koi reminder set nahi tha." : "No active reminders to cancel.");
    }
    return true;
  }

  // 2. Check if wall-clock time OR relative duration is present
  bool hasRelUnit =
      hasWord(q, {"minute", "minutes", "min", "mins", "minto", "minut",
                  "second", "seconds", "sec", "secs", "hour", "hours", "hr",
                  "hrs"}) ||
      hasAny(q, {"ghanta", "ghante", "baad", "after", "मिनट", "घंटा", "सेकंड"});
  bool hasClockHint =
      hasWord(q, {"baje", "am", "pm", "oclock", "subah", "morning", "dopahar",
                  "afternoon", "shaam", "sham", "evening", "raat", "night"}) ||
      hasAny(q, {"बजे"}) || q.indexOf(':') > 0;

  // List / recall reminders if user asks without specifying a new time/duration
  if (!hasRelUnit && !hasClockHint &&
      (hasWord(q, {"list", "show", "check", "kya", "kaun", "kaunse", "kitne",
                   "active", "hai", "remember", "tell", "read", "save", "saved"}) ||
       hasAny(q, {"yaad hai", "yaad h", "set hai", "laga hai", "chalu hai",
                  "koi reminder", "any reminder", "what reminder", "batao",
                  "bata", "dikhao", "कौन", "क्या", "बताओ", "याद है"}))) {
    speakText(getRemindersSummary(isHi));
    return true;
  }

  // 3. Relative duration reminder (F75: parse number-unit PAIRS so
  // "take 2 tablets in 10 minute" = 10 min, "1 hour 30 minute" = 90 min)
  if (hasRelUnit && !hasClockHint) {
    uint64_t delayAccum = 0;
    for (int i = 0; i < (int)q.length(); i++) {
      if (isdigit((unsigned char)q[i])) {
        uint32_t val = 0;
        while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
          val = val * 10UL + (uint32_t)(q[i] - '0');
          i++;
        }
        int lookEnd = min((int)q.length(), i + 14);
        String after = q.substring(i, lookEnd);
        after.trim();
        if (val > 0) {
          if (after.startsWith("hour") || after.startsWith("hr") ||
              after.startsWith("ghant") || after.startsWith("घंट")) {
            delayAccum += (uint64_t)val * 3600ULL;
          } else if (after.startsWith("min") || after.startsWith("मिन")) {
            delayAccum += (uint64_t)val * 60ULL;
          } else if (after.startsWith("sec") || after.startsWith("सेक")) {
            delayAccum += (uint64_t)val;
          }
          // Unitless numbers (e.g. "2 tablets") are intentionally ignored
        }
      }
    }
    uint32_t delaySec = (delayAccum > 86400ULL) ? 86400UL : (uint32_t)delayAccum;
    if (delaySec == 0) {
      if (hasAny(q, {"aadha ghanta", "half hour", "half an hour", "आधा घंटा"}))
        delaySec = 1800;
      else if (hasAny(q, {"ek ghanta", "one hour", "1 hour", "एक घंटा"}))
        delaySec = 3600;
      else if (hasAny(q, {"ek minute", "one minute", "a minute"}))
        delaySec = 60;
      else if (hasAny(q, {"paanch minute", "panch minute", "five minute", "five minutes"}))
        delaySec = 300;
      else if (hasAny(q, {"das minute", "ten minute", "ten minutes"}))
        delaySec = 600;
      else if (hasAny(q, {"pandrah minute", "fifteen minute", "fifteen minutes"}))
        delaySec = 900;
      else if (hasAny(q, {"bees minute", "twenty minute", "twenty minutes"}))
        delaySec = 1200;
      else if (hasAny(q, {"tees minute", "thirty minute", "thirty minutes"}))
        delaySec = 1800;
    }
    if (delaySec > 0) {
      String lbl = extractReminderLabel(q);
      uint8_t rh = 0, rm = 0;
      uint32_t repSec = isRecurring ? delaySec : 0;
      if (!addReminderInSeconds(delaySec, lbl, repSec, &rh, &rm)) {
        speakText(isHi ? "Sabhi 6 reminder slots full hain! Naya add karne ke liye pehle koi purana reminder cancel karo."
                       : "All 6 reminder slots are full! Please cancel an old reminder first.");
        return true;
      }
      uint32_t mins = delaySec / 60;
      String dur = (delaySec >= 3600 && delaySec % 3600 == 0)
                       ? (String(delaySec / 3600) + (isHi ? " ghante" : " hour"))
                       : ((mins > 0) ? (String(mins) + " min")
                                     : (String(delaySec) + " sec"));
      if (isRecurring) {
        speakText(isHi ? ("Har " + dur + " me '" + lbl + "' ka reminder laga diya hai!")
                       : ("Got it! I will remind you to " + lbl + " every " + dur + "."));
      } else {
        speakText(isHi ? (dur + " me '" + lbl + "' ka reminder laga diya hai!")
                       : ("Got it! I will remind you to " + lbl + " in " + dur + "."));
      }
      return true;
    }
  }

  // 4. Wall-clock time reminder (F75: prefer number preceded by "at" or followed by "baje"/":"
  // so "remind 2 tablets at 8" picks 8, keeping "2 tablets" in the label)
  int parsedH = -1;
  int parsedM = 0;
  int fallbackH = -1;
  int fallbackM = 0;
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit((unsigned char)q[i])) {
      int numStart = i;
      int v1 = 0;
      while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
        v1 = v1 * 10 + (q[i] - '0');
        i++;
      }
      int v2 = 0;
      bool hasColon = false;
      if (i < (int)q.length() && (q[i] == ':' || q[i] == '.') &&
          i + 1 < (int)q.length() && isdigit((unsigned char)q[i + 1])) {
        hasColon = true;
        i++;
        while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
          v2 = v2 * 10 + (q[i] - '0');
          i++;
        }
      }
      if (v1 >= 0 && v1 <= 23 && v2 >= 0 && v2 <= 59) {
        int preStart = max(0, numStart - 5);
        String pre = q.substring(preStart, numStart);
        int postEnd = min((int)q.length(), i + 8);
        String post = q.substring(i, postEnd);
        post.trim();
        bool isTimeAnchored =
            hasColon || pre.endsWith("at ") || post.startsWith("baje") ||
            post.startsWith("am") || post.startsWith("pm") ||
            post.startsWith("बजे") || post.startsWith("oclock");
        if (isTimeAnchored) {
          parsedH = v1;
          parsedM = v2;
          break;
        }
        if (fallbackH < 0) {
          fallbackH = v1;
          fallbackM = v2;
        }
      }
    }
  }
  if (parsedH < 0 && fallbackH >= 0) {
    parsedH = fallbackH;
    parsedM = fallbackM;
  }

  if (parsedH >= 0) {
    bool isPm = hasWord(q, {"pm", "shaam", "sham", "evening", "raat", "night",
                            "dopahar", "afternoon"});
    bool isAm = hasWord(q, {"am", "subah", "morning"});
    int dayOff = (hasWord(q, {"kal", "tomorrow"})) ? 1 : 0;

    if (parsedH <= 12) {
      if (isPm && parsedH < 12) {
        parsedH += 12;
      } else if (isAm && parsedH == 12) {
        parsedH = 0;
      } else if (!isPm && !isAm && parsedH >= 1 && parsedH <= 12) {
        // Smart upcoming AM/PM inference from current time
        time_t nowT = time(nullptr);
        if (nowT > 1500000000LL) {
          struct tm curTm;
          localtime_r(&nowT, &curTm);
          int nowMin = curTm.tm_hour * 60 + curTm.tm_min;
          if (parsedH == 12) {
            parsedH = (nowMin < 12 * 60) ? 12 : 0;
          } else if (dayOff == 0) {
            int candAm = parsedH * 60 + parsedM;
            int candPm = (parsedH + 12) * 60 + parsedM;
            if (nowMin >= candAm && nowMin < candPm) {
              parsedH += 12;
            }
          }
        }
      }
    }

    String lbl = extractReminderLabel(q);
    uint32_t repSec = isRecurring ? 86400UL : 0;
    if (addReminderAtClockTime((uint8_t)parsedH, (uint8_t)parsedM, lbl, dayOff,
                               repSec)) {
      char tBuf[14];
      uint8_t h12 = (uint8_t)(parsedH % 12);
      if (h12 == 0)
        h12 = 12;
      snprintf(tBuf, sizeof(tBuf), "%u:%02u %s", h12, (unsigned)parsedM,
               (parsedH >= 12) ? "PM" : "AM");
      if (isRecurring) {
        speakText(isHi ? ("Daily " + String(tBuf) + " baje '" + lbl + "' ka reminder set kar diya!")
                       : ("Daily reminder set for " + String(tBuf) + ": " + lbl + "."));
      } else {
        speakText(isHi ? (String(tBuf) + " baje '" + lbl + "' ka reminder set kar diya!")
                       : ("Reminder set for " + String(tBuf) + ": " + lbl + "."));
      }
    } else if (areReminderSlotsFull()) {
      speakText(isHi ? "Sabhi 6 reminder slots full hain! Naya add karne ke liye pehle koi purana reminder cancel karo."
                     : "All 6 reminder slots are full! Please cancel an old reminder first.");
    } else {
      speakText(isHi ? "Abhi clock time sync nahi hai, isliye baje wala reminder set nahi ho paaya."
                     : "Clock time is not synced yet, please check Wi-Fi.");
    }
    return true;
  }

  // 5. Quick Water Reminder preset when no specific duration/time was given
  if (hasWord(q, {"water", "paani", "pani", "hydrate"}) || hasAny(q, {"पानी"})) {
    String lbl = isHi ? "Paani peena" : "Drink water";
    if (!addReminderInSeconds(1800UL, lbl, 1800UL)) {
      speakText(isHi ? "Sabhi 6 reminder slots full hain! Naya add karne ke liye pehle koi purana reminder cancel karo."
                     : "All 6 reminder slots are full! Please cancel an old reminder first.");
      return true;
    }
    speakText(isHi ? "Har 30 min me 'Paani peena' ka reminder chalu kar diya hai!"
                   : "Water reminder set for every 30 minutes!");
    return true;
  }

  return false;
}

// ============================================================
// COMMAND: TIMER / COUNTDOWN
// ============================================================
static bool shouldReplyHindiForTimer(const String &qIn, const String &q) {
  if (replyLang == "hi")
    return true;
  if (replyLang == "en")
    return false;
  if (sttLang == "hi")
    return true;
  // Detect Devanagari UTF-8 (U+0900..U+097F -> E0 A4 / E0 A5)
  if (qIn.indexOf("\xE0\xA4") >= 0 || qIn.indexOf("\xE0\xA5") >= 0)
    return true;
  // Detect common Hinglish timer phrases even when Whisper transcribes in Latin
  if (hasAny(q, {"lagao", "laga do", "laga de", "shuru", "chalu", "karo",
                 "kardo", "kar do", "band", "hata", "roko", "kitna", "batao",
                 "ka timer", "ke liye", "ki timer", "mera timer", "chal raha"}))
    return true;
  return false;
}

bool handleTimerCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)
  bool useHi = shouldReplyHindiForTimer(qIn, q);

  // 0. Snooze ringing reminder or timer via voice
  if ((isReminderRinging() || isRobotTimerRinging()) &&
      (hasWord(q, {"snooze", "later"}) ||
       hasAny(q, {"paanch minute", "5 minute", "thodi der baad", "baad me"}))) {
    if (isReminderRinging()) {
      snoozeReminder(300);
    }
    if (isRobotTimerRinging()) {
      snoozeRobotTimer(300);
    }
    speakText(useHi ? "5 minute ke liye snooze kar diya!" : "Snoozed for 5 minutes!");
    return true;
  }

  if (!hasWord(q, {"timer", "countdown", "alarm", "alaram"}) &&
      !hasAny(q, {"टाइमर", "अलार्म", "काउन्टडाउन", "काउंटडाउन"})) {
    return false;
  }

  // Negative filter: Do not hijack negations or explanatory questions about timers
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q) ||
      hasAny(q, {"how does", "what is", "explain", "ic ", "555 timer",
                 "kya hota", "kaam kaise"})) {
    return false;
  }

  // 1. Cancel / Stop Timer or Alarm
  if (hasWord(q, {"stop", "cancel", "off", "dismiss"}) ||
      hasAny(q,
             {"band", "hatao", "rok", "बंद", "रोको", "हटाओ", "कैंसिल", "स्टॉप"})) {
    bool stopped = false;
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      stopped = true;
    }
    if (isReminderRinging()) {
      stopReminderAlarm();
      stopped = true;
    }
    if (stopped) {
      speakText(useHi ? "Alarm band kar diya!" : "Alarm stopped!");
      return true;
    }
    if (isRobotTimerActive()) {
      String targetLabel = "";
      if (!hasWord(q, {"all", "saare", "sare", "sab", "sabhi"})) {
        int tIdx = q.indexOf("timer");
        if (tIdx > 0) {
          String prefix = q.substring(0, tIdx);
          prefix.trim();
          int sp = prefix.lastIndexOf(' ');
          String lastW = (sp >= 0) ? prefix.substring(sp + 1) : prefix;
          lastW.trim();
          if (lastW.length() >= 3 && lastW != "cancel" && lastW != "stop" &&
              lastW != "mera" && lastW != "mere" && lastW != "my" &&
              lastW != "the" && lastW != "wala" && lastW != "ka") {
            targetLabel = lastW;
          }
        }
      }
      cancelRobotTimer(targetLabel);
      speakText(useHi ? "Timer cancel kar diya!" : "Timer cancelled!");
      return true;
    }
    speakText(useHi ? "Koi timer ya alarm chal nahi raha hai."
                    : "No timer or alarm is active.");
    return true;
  }

  // 2. Parse compound duration (e.g. "1 minute 30 second", compute in uint64_t <= 86400s)
  uint64_t totalAccum = 0;
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit((unsigned char)q[i])) {
      uint32_t val = 0;
      while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
        if (val < 86400UL) {
          val = val * 10UL + (uint32_t)(q[i] - '0');
          if (val > 86400UL)
            val = 86400UL;
        }
        i++;
      }
      if (val > 0) {
        int lookEnd = min((int)q.length(), i + 14);
        String after = q.substring(i, lookEnd);
        after.trim();
        // F75: only add numbers paired with an adjacent time unit
        // ("timer for 2 eggs 5 minute" -> 5 min, ignoring "2 eggs")
        if (after.startsWith("hour") || after.startsWith("hr") ||
            after.startsWith("ghant") || after.startsWith("घंट")) {
          totalAccum += (uint64_t)val * 3600ULL;
        } else if (after.startsWith("min") || after.startsWith("मिन")) {
          totalAccum += (uint64_t)val * 60ULL;
        } else if (after.startsWith("sec") || after.startsWith("सेक")) {
          totalAccum += (uint64_t)val;
        }
      }
    }
  }
  uint32_t totalSec = (totalAccum > 86400ULL) ? 86400UL : (uint32_t)totalAccum;

  // Word-based numbers (Hindi & English, including Devanagari script)
  if (totalSec == 0) {
    if (hasAny(q, {"aadha ghanta", "half an hour", "half hour", "आधा घंटा"}))
      totalSec = 1800;
    else if (hasAny(q, {"ek minute", "one minute", "a minute", "1 minute",
                        "एक मिनट", "1 मिनट"}))
      totalSec = 60;
    else if (hasAny(q, {"do minute", "two minute", "two minutes", "2 minute",
                        "दो मिनट", "2 मिनट"}))
      totalSec = 120;
    else if (hasAny(q, {"teen minute", "three minute", "three minutes",
                        "3 minute", "तीन मिनट", "3 मिनट"}))
      totalSec = 180;
    else if (hasAny(q, {"chaar minute", "char minute", "four minute",
                        "four minutes", "4 minute", "चार मिनट", "4 मिनट"}))
      totalSec = 240;
    else if (hasAny(q, {"paanch minute", "panch minute", "five minute",
                        "five minutes", "5 minute", "पांच मिनट", "पाँच मिनट",
                        "5 मिनट"}))
      totalSec = 300;
    else if (hasAny(q, {"das minute", "ten minute", "ten minutes", "10 minute",
                        "दस मिनट", "10 मिनट"}))
      totalSec = 600;
    else if (hasAny(q, {"pandrah minute", "fifteen minute", "fifteen minutes",
                        "15 minute", "पंद्रह मिनट", "15 मिनट"}))
      totalSec = 900;
    else if (hasAny(q, {"bees minute", "twenty minute", "20 minute", "बीस मिनट",
                        "20 मिनट"}))
      totalSec = 1200;
    else if (hasAny(q, {"tees minute", "thirty minute", "thirty minutes",
                        "30 minute", "तीस मिनट", "30 मिनट"}))
      totalSec = 1800;
    else if (hasAny(q, {"ek ghanta", "one hour", "1 hour", "एक घंटा", "1 घंटा"}))
      totalSec = 3600;
    else if (hasAny(q, {"tees second", "thirty second", "thirty seconds",
                        "30 second", "तीस सेकंड", "30 सेकंड"}))
      totalSec = 30;
    else if (hasAny(q, {"pandrah second", "fifteen second", "fifteen seconds",
                        "15 second", "पंद्रह सेकंड", "15 सेकंड"}))
      totalSec = 15;
    else if (hasAny(q, {"das second", "ten second", "ten seconds", "10 second",
                        "दस सेकंड", "10 सेकंड"}))
      totalSec = 10;
  }

  if (totalSec > 0) {
    String label = "Timer";
    int forIdx = q.indexOf("for ");
    if (forIdx >= 0) {
      label = q.substring(forIdx + 4);
      int endP = label.indexOf(" timer");
      if (endP >= 0)
        label = label.substring(0, endP);
      label.trim();
    }
    if (label == "Timer" || label.length() == 0) {
      int keLiyeIdx = q.indexOf(" ke liye");
      if (keLiyeIdx > 0) {
        label = q.substring(0, keLiyeIdx);
        int sp = label.lastIndexOf(' ');
        if (sp >= 0)
          label = label.substring(sp + 1);
        label.trim();
      }
    }
    if (label.length() == 0 || label.length() > 20)
      label = "Timer";

    if (!startRobotTimer(totalSec, label, useHi)) {
      speakText(useHi ? "Saare 4 timers full hain. Pehle koi timer band karo."
                      : "All 4 timer slots are full. Cancel one first.");
      return true;
    }

    String durationDesc;
    if (totalSec >= 60) {
      uint32_t m = totalSec / 60;
      uint32_t s = totalSec % 60;
      if (s > 0) {
        durationDesc = String(m) + " minute " + String(s) +
                       (useHi ? " second" : " seconds");
      } else {
        durationDesc =
            String(m) +
            (useHi ? " minute" : (m == 1 ? " minute" : " minutes"));
      }
    } else {
      durationDesc =
          String(totalSec) +
          (useHi ? " second" : (totalSec == 1 ? " second" : " seconds"));
    }

    String reply = useHi ? durationDesc + " ka timer shuru kar diya hai!"
                         : "Timer started for " + durationDesc + "!";
    speakText(reply);
    return true;
  }
  return false;
}

struct RgbColorPreset {
  const char *names[6];
  uint8_t r, g, b;
  const char *hiReply;
  const char *enReply;
};

static const RgbColorPreset kRgbColorPresets[] = {
    {{"red", "laal", "लाल", "रेड", nullptr},
     255, 0, 0, "Light red kar di!", "Light set to red!"},
    {{"green", "hara", "haree", "हरा", "हरी", "ग्रीन"},
     0, 255, 0, "Light green kar di!", "Light set to green!"},
    {{"blue", "neela", "neeli", "नीला", "नीली", "ब्लू"},
     0, 100, 255, "Light blue kar di!", "Light set to blue!"},
    {{"yellow", "peela", "peeli", "पीला", "पीली", "येलो"},
     255, 200, 0, "Light yellow kar di!", "Light set to yellow!"},
    {{"pink", "gulabi", "गुलाबी", "पिंक", nullptr},
     255, 50, 150, "Light pink kar di!", "Light set to pink!"},
    {{"purple", "violet", "baingani", "बैंगनी", "पर्पल", nullptr},
     160, 0, 255, "Light purple kar di!", "Light set to purple!"},
    {{"orange", "narangi", "नारंगी", "ऑरेंज", nullptr},
     255, 100, 0, "Light orange kar di!", "Light set to orange!"},
    {{"cyan", "aqua", "firozi", "फ़िरोज़ी", "फिरीजी", "सियान"},
     0, 255, 255, "Light cyan kar di!", "Light set to cyan!"},
    {{"white", "safed", "सफेद", "सफ़ेद", "वाइट", nullptr},
     255, 255, 255, "Light white kar di!", "Light set to white!"},
    {{"warm", "night", "वार्म", "हल्की", nullptr},
     255, 180, 80, "Warm light on kar di!", "Warm light activated!"},
    {{"cool", "कूल", nullptr},
     200, 220, 255, "Cool white light on kar di!", "Cool white light activated!"},
    {{nullptr}, 0, 0, 0, nullptr, nullptr}};

static void setLightOutputs(String *outHi, String *outEn, const String &hi,
                            const String &en) {
  if (outHi)
    *outHi = hi;
  if (outEn)
    *outEn = en;
}

static bool parsePctToken(const String &raw, int &outPct) {
  String s = raw;
  s.trim();
  if (s.endsWith("%")) {
    s.remove(s.length() - 1);
    s.trim();
  }
  if (!s.length())
    return false;
  char *endPtr = nullptr;
  long v = strtol(s.c_str(), &endPtr, 10);
  if (endPtr == s.c_str() || *endPtr != '\0')
    return false;
  if (v < 0)
    v = 0;
  if (v > 100)
    v = 100;
  outPct = (int)v;
  return true;
}

static void applyRgbColorPresetIdx(int i, String *outHi, String *outEn) {
  bool wasOff = !rgbLedIsEnabled();
  rgbLedSetEnabled(true);
  rgbLedSetOverride(kRgbColorPresets[i].r, kRgbColorPresets[i].g,
                    kRgbColorPresets[i].b);
  if (wasOff)
    saveConfig();
  setLightOutputs(outHi, outEn, kRgbColorPresets[i].hiReply,
                  kRgbColorPresets[i].enReply);
}

bool applyRgbLightAction(const String &paramIn, String *outHi, String *outEn) {
  String p = paramIn;
  p.trim();
  p.toLowerCase();
  if (!p.length())
    return false;

  if (p == "off" || p == "0" || p == "0%" || p == "false" || p == "disable" ||
      p == "close" || p == "band" || p == "bujha" || p == "बंद" || p == "ऑफ") {
    bool wasOn = rgbLedIsEnabled();
    rgbLedClearOverride();
    rgbLedSetEnabled(false);
    if (wasOn)
      saveConfig();
    setLightOutputs(outHi, outEn, "Light band kar di!", "Light turned off!");
    return true;
  }

  if (p == "auto" || p == "default" || p == "normal" || p == "mood" ||
      p == "reset" || p == "ऑटो" || p == "नॉर्मल") {
    bool changed = rgbLedGetOverride();
    rgbLedClearOverride();
    if (!rgbLedIsEnabled()) {
      rgbLedSetEnabled(true);
      changed = true;
    }
    if (rgbLedBrightness.load() < 15) {
      rgbLedBrightness = 160;
      rgbLedSetBrightness(160);
      changed = true;
    }
    if (changed)
      saveConfig();
    setLightOutputs(outHi, outEn, "Auto mood light chalu kar di!",
                    "Auto mood light restored!");
    return true;
  }

  if (p == "on" || p == "1" || p == "true" || p == "enable" || p == "open" ||
      p == "chalu" || p == "jalao" || p == "ऑन" || p == "चालू" ||
      p == "जलाओ") {
    bool changed = (!rgbLedIsEnabled() || rgbLedGetOverride());
    rgbLedClearOverride();
    rgbLedSetEnabled(true);
    if (rgbLedBrightness.load() < 15) {
      rgbLedBrightness = 160;
      rgbLedSetBrightness(160);
      changed = true;
    }
    if (changed)
      saveConfig();
    setLightOutputs(outHi, outEn, "Light on kar di!", "Light turned on!");
    return true;
  }

  if (p == "torch" || p == "flashlight") {
    bool wasOff = !rgbLedIsEnabled();
    rgbLedSetEnabled(true);
    rgbLedSetOverride(255, 255, 255);
    if (wasOff)
      saveConfig();
    setLightOutputs(outHi, outEn, "Onboard light on kar di!",
                    "Onboard light turned on!");
    return true;
  }

  int pct = -1;
  if (p == "dim" || p == "low") {
    pct = 20;
  } else if (p == "medium" || p == "half") {
    pct = 55;
  } else if (p == "bright" || p == "full" || p == "max") {
    pct = 100;
  } else {
    parsePctToken(p, pct);
  }
  if (pct >= 0) {
    if (pct == 0) {
      bool wasOn = rgbLedIsEnabled();
      rgbLedClearOverride();
      rgbLedSetEnabled(false);
      if (wasOn)
        saveConfig();
      setLightOutputs(outHi, outEn, "Light band kar di!", "Light turned off!");
      return true;
    }
    uint8_t nextBright = (uint8_t)((pct * 255) / 100);
    bool changed = (!rgbLedIsEnabled() || rgbLedBrightness.load() != nextBright);
    rgbLedSetEnabled(true);
    rgbLedBrightness = nextBright;
    rgbLedSetBrightness(rgbLedBrightness);
    if (changed)
      saveConfig();
    setLightOutputs(outHi, outEn,
                    "Light brightness " + String(pct) + " percent kar di!",
                    "Light brightness set to " + String(pct) + " percent!");
    return true;
  }

  for (int i = 0; kRgbColorPresets[i].hiReply != nullptr; i++) {
    for (int k = 0; k < 6 && kRgbColorPresets[i].names[k] != nullptr; k++) {
      if (p == kRgbColorPresets[i].names[k]) {
        applyRgbColorPresetIdx(i, outHi, outEn);
        return true;
      }
    }
  }
  return false;
}

bool handleLightCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Prevent science/optics questions from hijacking light control
  if (hasAny(q, {"speed of light", "traffic light", "traffic lights",
                 "light year", "light years", "sunlight", "tubelight",
                 "what is light", "quantum", "optics"})) {
    return false;
  }

  bool hasLightTrigger =
      hasWord(q, {"light", "lights", "led", "leds", "rgb", "neopixel", "bulb",
                  "lamp", "brightness", "torch", "flashlight", "color",
                  "colour", "rang"}) ||
      hasAny(q, {"neo pixel", "pixel led", "batti", "roshni", "onboard",
                 "बत्ती", "रोशनी", "लाइट", "एलईडी", "निओपिक्सेल",
                 "नियोपिक्सेल", "नीओपिक्सेल", "नीओ पिक्सेल", "नियो पिक्सेल",
                 "निओ पिक्सेल", "रंग", "कलर"});
  if (!hasLightTrigger) {
    return false;
  }
  if (hasWord(q, {"what", "which", "why", "who", "how", "explain", "meaning",
                  "favorite", "favourite", "story"}) ||
      hasAny(q, {"kya rang", "kaunsa rang", "kaisa color", "kya hoti"})) {
    return false;
  }

  bool isHi = (sttLang == "hi") || containsDevanagari(qIn) ||
              hasAny(q, {"band", "bujha", "chalu", "jalao", "karo", "krdo",
                         "karde", "apni", "kam", "tez", "aadhi", "adha",
                         "बंद", "चालू", "ऑफ", "ऑन", "बुझा"});

  String hiReply, enReply;
  auto respond = [&](const char *token) -> bool {
    if (!applyRgbLightAction(token, &hiReply, &enReply))
      return false;
    soundPetSparkle();
    speakText(isHi ? hiReply : enReply);
    return true;
  };

  // F70/F63: check negated-off ("band mat karo") BEFORE turn-OFF so compound
  // commands like "light band mat karo, red karo" apply color instead of turning off.
  bool negatedOff =
      hasAny(q, {"band mat", "mat band", "off mat", "mat off", "bujhao mat",
                 "mat bujhao", "बंद मत", "मत बंद"});
  if (!negatedOff && (hasNegationIntent(q) || isQuestionFormQuery(qIn, q))) {
    return false;
  }

  // 1. Turn OFF (checked first so "band kar do" / "ऑफ कर दो" works even with "neopixel")
  if (!negatedOff && (hasWord(q, {"off", "close", "disable"}) ||
                      hasAny(q, {"band", "bujha", "turn off", "switch off",
                                 "close light", "बंद", "ऑफ", "बुझा"}))) {
    return respond("off");
  }

  // 2. Auto / Mood Sync restore
  if (hasWord(q, {"auto", "default", "normal", "mood", "reset"}) ||
      hasAny(q, {"ऑटो", "नॉर्मल", "डिफॉल्ट"})) {
    return respond("auto");
  }

  // 3. Explicit numeric brightness percentage (e.g. "light 40% kar do")
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit((unsigned char)q[i])) {
      int val = 0;
      while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
        val = val * 10 + (q[i] - '0');
        i++;
      }
      if (val >= 0 && val <= 100 &&
          (hasWord(q, {"brightness", "percent", "dim", "light", "led", "rgb"}) ||
           hasAny(q, {"रोशनी", "प्रतिशत", "%"}))) {
        return respond(String(val).c_str());
      }
      break;
    }
  }

  // 4. Brightness presets
  if (hasWord(q, {"dim", "low", "slight"}) ||
      hasAny(q, {"kam", "dheemi", "kam karo", "कम", "धीमी"})) {
    return respond("dim");
  }
  if (hasWord(q, {"bright", "full", "max", "increase"}) ||
      hasAny(q, {"tez", "badhao", "poori", "puri", "तेज़", "तेज", "पूरी"})) {
    return respond("bright");
  }
  if (hasWord(q, {"medium", "half"}) || hasAny(q, {"aadhi", "adha", "आधी"})) {
    return respond("medium");
  }

  // 5. Explicit colors (check both exact word and Devanagari substring)
  for (int i = 0; kRgbColorPresets[i].hiReply != nullptr; i++) {
    for (int k = 0; k < 6 && kRgbColorPresets[i].names[k] != nullptr; k++) {
      const char *cname = kRgbColorPresets[i].names[k];
      bool isAsciiWord = ((unsigned char)cname[0] < 0x80);
      bool hit = isAsciiWord ? matchWord(q, cname) : (q.indexOf(cname) >= 0);
      if (hit) {
        applyRgbColorPresetIdx(i, &hiReply, &enReply);
        soundPetSparkle();
        speakText(isHi ? hiReply : enReply);
        return true;
      }
    }
  }

  // 6. Torch / Flashlight white
  if (hasWord(q, {"torch", "flashlight"})) {
    return respond("torch");
  }

  // 7. Turn ON
  if (hasWord(q, {"on", "open", "enable"}) ||
      hasAny(q, {"chalu", "turn on", "switch on", "jalao", "on kar",
                 "open light", "चालू", "जलाओ", "ऑन"})) {
    return respond("on");
  }

  return false;
}
