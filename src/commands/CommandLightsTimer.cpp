#include "commands/CommandHandler.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "config/AppConfig.h"
#include "face/FaceEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/RgbLed.h"
#include "ai/AiService.h"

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

  if (hasAny(q, {"what is a reminder", "how does reminder", "explain"})) {
    return false;
  }

  bool isHi = (sttLang == "hi") || containsDevanagari(qIn) ||
              hasAny(q, {"baje", "yaad", "hatao", "batao", "mujhe", "kaun", "har", "paani"});
  bool isRecurring =
      hasWord(q, {"every", "each", "har", "daily", "roj", "roz", "always"}) ||
      hasAny(q, {"har ", "baar baar", "bar bar", "हर ", "रोज"});

  // 1. Cancel / Stop Reminders
  if (hasWord(q, {"stop", "cancel", "clear", "delete", "remove", "dismiss", "off"}) ||
      hasAny(q, {"band", "hata", "hatao", "mitao", "बंद", "हटाओ", "कैंसिल"})) {
    if (isReminderRinging()) {
      stopReminderAlarm();
      speakText(isHi ? "Reminder band kar diya!" : "Reminder dismissed!");
      return true;
    }
    int nCleared = 0;
    if (hasWord(q, {"water", "paani", "pani"}) || hasAny(q, {"पानी"})) {
      nCleared = cancelRemindersMatching("paani") + cancelRemindersMatching("water");
    } else {
      nCleared = cancelAllReminders();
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

  // 3. Relative duration reminder ("20 minute me paani peene ka reminder")
  if (hasRelUnit && !hasClockHint) {
    uint32_t delaySec = 0;
    for (int i = 0; i < (int)q.length(); i++) {
      if (isdigit((unsigned char)q[i])) {
        uint32_t val = 0;
        while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
          val = val * 10UL + (uint32_t)(q[i] - '0');
          i++;
        }
        if (val > 0) {
          if (hasWord(q, {"hour", "hours", "hr", "hrs"}) ||
              hasAny(q, {"ghanta", "ghante", "घंटा", "घंटे"})) {
            delaySec = val * 3600UL;
          } else if (hasWord(q, {"second", "seconds", "sec", "secs"}) ||
                     hasAny(q, {"सेकंड", "सेकेंड"})) {
            delaySec = val;
          } else {
            delaySec = val * 60UL;
          }
          break;
        }
      }
    }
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
      addReminderInSeconds(delaySec, lbl, repSec, &rh, &rm);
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

  // 4. Wall-clock time reminder ("8 baje gym yaad dilana" / "subah 7:30 medicine")
  int parsedH = -1;
  int parsedM = 0;
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit((unsigned char)q[i])) {
      int v1 = 0;
      while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
        v1 = v1 * 10 + (q[i] - '0');
        i++;
      }
      if (i < (int)q.length() && (q[i] == ':' || q[i] == '.') &&
          i + 1 < (int)q.length() && isdigit((unsigned char)q[i + 1])) {
        i++;
        int v2 = 0;
        while (i < (int)q.length() && isdigit((unsigned char)q[i])) {
          v2 = v2 * 10 + (q[i] - '0');
          i++;
        }
        if (v1 >= 0 && v1 <= 23 && v2 >= 0 && v2 <= 59) {
          parsedH = v1;
          parsedM = v2;
          break;
        }
      } else if (v1 >= 0 && v1 <= 23) {
        parsedH = v1;
        parsedM = 0;
        break;
      }
    }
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
    } else {
      speakText(isHi ? "Abhi clock time sync nahi hai, isliye baje wala reminder set nahi ho paaya."
                     : "Clock time is not synced yet, please check Wi-Fi.");
    }
    return true;
  }

  // 5. Quick Water Reminder preset when no specific duration/time was given
  if (hasWord(q, {"water", "paani", "pani", "hydrate"}) || hasAny(q, {"पानी"})) {
    String lbl = isHi ? "Paani peena" : "Drink water";
    addReminderInSeconds(1800UL, lbl, 1800UL);
    speakText(isHi ? "Har 30 min me 'Paani peena' ka reminder chalu kar diya hai!"
                   : "Water reminder set for every 30 minutes!");
    return true;
  }

  return false;
}

// ============================================================
// COMMAND: TIMER / COUNTDOWN
// ============================================================
bool handleTimerCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  if (!hasWord(q, {"timer", "countdown", "alarm", "alaram"}) &&
      !hasAny(q, {"टाइमर", "अलार्म", "काउन्टडाउन", "काउंटडाउन"})) {
    return false;
  }

  // Negative filter: Do not hijack explanatory / educational questions about timers
  if (hasAny(q, {"how does", "what is", "explain", "ic ", "555 timer",
                 "kya hota", "kaam kaise"})) {
    return false;
  }

  // 1. Cancel / Stop Timer or Alarm
  if (hasWord(q, {"stop", "cancel", "off", "dismiss"}) ||
      hasAny(q,
             {"band", "hatao", "rok", "बंद", "रोको", "हटाओ", "कैंसिल", "स्टॉप"})) {
    bool prevCancel = cancelRequest;
    if (isRobotTimerRinging()) {
      stopRobotTimerAlarm();
      if (!prevCancel)
        cancelRequest = false;
      speakText((sttLang == "hi") ? "Alarm band kar diya!" : "Alarm stopped!");
      return true;
    }
    if (isRobotTimerActive()) {
      cancelRobotTimer();
      if (!prevCancel)
        cancelRequest = false;
      speakText((sttLang == "hi") ? "Timer cancel kar diya!"
                                  : "Timer cancelled!");
      return true;
    }
    speakText((sttLang == "hi") ? "Koi timer ya alarm chal nahi raha hai."
                                : "No timer or alarm is active.");
    return true;
  }

  // 2. Parse duration (compute in uint64_t and clamp <= 86400s to avoid 32-bit ms overflow)
  uint32_t totalSec = 0;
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
        uint64_t scaledSec = val;
        if (hasWord(q, {"hour", "hours", "hr", "hrs"}) ||
            hasAny(q, {"ghanta", "ghante", "घंटा", "घंटे"})) {
          scaledSec = (uint64_t)val * 3600ULL;
        } else if (hasWord(q, {"minute", "minutes", "min", "mins"}) ||
                   hasAny(q, {"minto", "minut", "minuite", "मिनट", "मिन्ट"})) {
          scaledSec = (uint64_t)val * 60ULL;
        } else if (hasWord(q, {"second", "seconds", "sec", "secs"}) ||
                   hasAny(q, {"सेकंड", "सेकेंड"})) {
          scaledSec = (uint64_t)val;
        } else {
          // If no unit specified: <= 10 assume minutes, > 10 assume seconds
          scaledSec = (val <= 10UL) ? ((uint64_t)val * 60ULL) : (uint64_t)val;
        }
        if (scaledSec > 86400ULL)
          scaledSec = 86400ULL;
        totalSec = (uint32_t)scaledSec;
        break;
      }
    }
  }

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

    startRobotTimer(totalSec, label);

    String durationDesc;
    if (totalSec >= 60) {
      uint32_t m = totalSec / 60;
      uint32_t s = totalSec % 60;
      if (s > 0) {
        durationDesc = String(m) + (sttLang == "hi" ? " minute " : " minute ") +
                       String(s) + (sttLang == "hi" ? " second" : " seconds");
      } else {
        durationDesc =
            String(m) +
            (sttLang == "hi" ? " minute" : (m == 1 ? " minute" : " minutes"));
      }
    } else {
      durationDesc =
          String(totalSec) + (sttLang == "hi"
                                  ? " second"
                                  : (totalSec == 1 ? " second" : " seconds"));
    }

    String reply = (sttLang == "hi")
                       ? durationDesc + " ka timer shuru kar diya hai!"
                       : "Timer started for " + durationDesc + "!";
    speakText(reply);
    return true;
  }
  return false;
}

// ============================================================
// COMMAND: ONBOARD RGB LED LIGHTS
// ============================================================
bool handleLightCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Prevent science/optics questions from hijacking light
  // control
  if (hasAny(q, {"speed of light", "traffic light", "traffic lights",
                 "light year", "light years", "sunlight", "tubelight",
                 "what is light", "quantum", "optics"})) {
    return false;
  }

  bool hasLightTrigger =
      hasWord(q, {"light", "lights", "led", "leds", "rgb", "bulb", "lamp",
                  "brightness", "torch", "color", "colour"}) ||
      hasAny(q, {"batti", "roshni", "बत्ती", "रोशनी", "लाइट", "एलईडी", "color",
                 "colour", "onboard"});
  if (!hasLightTrigger) {
    return false;
  }

  // Onboard RGB LED specific controls (must run before generic on/off/color)
  if (hasAny(q, {"onboard", "choti light", "chhoti light", "robot light",
                 "robot ki light", "torch", "flashlight"})) {
    if (hasWord(q, {"off", "close"}) || hasAny(q, {"band", "bujha"})) {
      rgbLedClearOverride();
      rgbLedShow(0, 0, 0);
      soundPetSparkle();
      speakText("Onboard light band kar di!");
      return true;
    } else {
      rgbLedSetOverride(255, 255, 255);
      soundPetSparkle();
      speakText("Onboard light on kar di!");
      return true;
    }
  }

  bool hasExplicitColorWord = hasWord(
      q, {"red", "laal", "green", "hara", "haree", "blue", "neela", "neeli",
          "yellow", "peela", "peeli", "pink", "gulabi", "purple", "violet",
          "baingani", "orange", "narangi", "cyan", "aqua", "firozi", "white",
          "safed", "warm", "cool"});

  // 1. Turn OFF
  if (hasWord(q, {"off", "close"}) ||
      hasAny(q, {"band", "bujha", "turn off", "switch off", "close light",
                 "बंद"})) {
    rgbLedClearOverride();
    rgbLedShow(0, 0, 0);
    setEmotion(EMOTION_IDLE);
    soundPetSparkle();
    speakText((sttLang == "hi" || hasAny(q, {"band", "bujha", "बंद"}))
                  ? "Light band kar di!"
                  : "Lights turned off!");
    return true;
  }

  // 2. Turn ON (skip if caller asked for a specific color like "turn on red light")
  if (!hasExplicitColorWord &&
      (hasWord(q, {"on", "open"}) ||
       hasAny(q, {"chalu", "turn on", "switch on", "jalao", "on kar",
                  "open light", "चालू", "जलाओ"}))) {
    rgbLedSetOverride(255, 240, 220);
    setEmotion(EMOTION_IDLE);
    soundPetSparkle();
    speakText((sttLang == "hi" || hasAny(q, {"chalu", "jalao", "चालू", "जलाओ"}))
                  ? "Light on kar di!"
                  : "Lights turned on!");
    return true;
  }

  // 3. Brightness presets
  if (hasWord(q, {"dim", "low", "night", "slight"}) ||
      hasAny(q, {"kam", "dheemi", "kam karo", "कम"})) {
    rgbLedSetOverride(60, 40, 20);
    setEmotion(EMOTION_IDLE);
    soundPetSparkle();
    speakText((sttLang == "hi") ? "Light dim kar di!" : "Light dimmed!");
    return true;
  }
  if (hasWord(q, {"bright", "full", "max", "increase"}) ||
      hasAny(q, {"tez", "badhao", "poori", "puri", "तेज़"})) {
    rgbLedSetOverride(255, 255, 255);
    setEmotion(EMOTION_IDLE);
    soundPetSparkle();
    speakText((sttLang == "hi") ? "Light full bright kar di!"
                                : "Lights set to full brightness!");
    return true;
  }
  if (hasWord(q, {"medium", "half"}) || hasAny(q, {"aadhi", "adha", "आधी"})) {
    rgbLedSetOverride(160, 140, 100);
    setEmotion(EMOTION_IDLE);
    soundPetSparkle();
    speakText((sttLang == "hi") ? "Light 50 percent brightness kar di!"
                                : "Light set to 50 percent brightness!");
    return true;
  }

  // 4. Colors
  struct ColorMatch {
    const char *names[5];
    uint8_t r, g, b;
    const char *hiReply;
    const char *enReply;
  } colors[] = {{{"red", "laal", nullptr},
                 255,
                 0,
                 0,
                 "Light red kar di!",
                 "Light set to red!"},
                {{"green", "hara", "haree", nullptr},
                 0,
                 255,
                 0,
                 "Light green kar di!",
                 "Light set to green!"},
                {{"blue", "neela", "neeli", nullptr},
                 0,
                 100,
                 255,
                 "Light blue kar di!",
                 "Light set to blue!"},
                {{"yellow", "peela", "peeli", nullptr},
                 255,
                 200,
                 0,
                 "Light yellow kar di!",
                 "Light set to yellow!"},
                {{"pink", "gulabi", nullptr},
                 255,
                 50,
                 150,
                 "Light pink kar di!",
                 "Light set to pink!"},
                {{"purple", "violet", "baingani", nullptr},
                 160,
                 0,
                 255,
                 "Light purple kar di!",
                 "Light set to purple!"},
                {{"orange", "narangi", nullptr},
                 255,
                 100,
                 0,
                 "Light orange kar di!",
                 "Light set to orange!"},
                {{"cyan", "aqua", "firozi", nullptr},
                 0,
                 255,
                 255,
                 "Light cyan kar di!",
                 "Light set to cyan!"},
                {{"white", "safed", nullptr},
                 255,
                 255,
                 255,
                 "Light white kar di!",
                 "Light set to white!"},
                {{"warm", "night", nullptr},
                 255,
                 180,
                 80,
                 "Warm light on kar di!",
                 "Warm light activated!"},
                {{"cool", nullptr},
                 200,
                 220,
                 255,
                 "Cool white light on kar di!",
                 "Cool white light activated!"},
                {{nullptr}, 0, 0, 0, nullptr, nullptr}};

  for (int i = 0; colors[i].hiReply != nullptr; i++) {
    for (int k = 0; colors[i].names[k] != nullptr; k++) {
      if (matchWord(q, colors[i].names[k])) {
        rgbLedSetOverride(colors[i].r, colors[i].g, colors[i].b);
        setEmotion(EMOTION_IDLE);
        soundPetSparkle();
        speakText((sttLang == "hi") ? colors[i].hiReply : colors[i].enReply);
        return true;
      }
    }
  }

  return false;
}
