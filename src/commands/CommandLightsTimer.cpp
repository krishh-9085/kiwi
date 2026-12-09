#include "commands/CommandHandler.h"
#include "commands/ActionExecutor.h"
#include "config/AppConfig.h"
#include "face/FaceEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/RgbLed.h"
#include "ai/AiService.h"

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
