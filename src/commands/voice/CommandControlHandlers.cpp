#include "commands/voice/CommandHandler.h"
#include "commands/actions/ActionExecutor.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "face/core/FaceDisplay.h"
#include "face/idle/FaceIdle.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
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


bool handleBrightnessCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  // Defer RGB LED brightness requests ("light brightness", "led", "rgb", "batti", "roshni")
  if (hasWord(q, {"light", "led", "rgb", "batti", "roshni", "lamp", "bulb",
                  "red", "green", "blue", "yellow", "pink", "purple", "orange",
                  "cyan", "white"}) ||
      hasAny(q, {"लाइट", "बत्ती", "रोशनी", "एलईडी"})) {
    return false;
  }

  bool hasBrightWord =
      hasWord(q, {"brightness", "bright", "dim"}) ||
      hasAny(q, {"brightness", "screen tez", "screen dim", "screen bright",
                 "screen kam", "screen badha", "display bright", "display dim",
                 "ब्राइटनेस", "स्क्रीन तेज", "स्क्रीन डिम", "स्क्रीन कम"});
  if (!hasBrightWord)
    return false;

  int explicitNum = -1;
  bool isRelativeDelta =
      hasAny(q, {"se kam", "aur kam", "se badha", "aur badha", "se zyada",
                 "aur zyada", "se ghata", "by "});
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit(q[i])) {
      int val = 0;
      while (i < (int)q.length() && isdigit(q[i])) {
        val = val * 10 + (q[i] - '0');
        i++;
      }
      if (val >= 0 && val <= 100) {
        explicitNum = val;
        break;
      }
    }
  }

  int target = -1;
  if (hasWord(q, {"max", "full", "maximum"}) ||
      hasAny(q, {"poori brightness", "puri brightness", "full kar", "100%",
                 "100 percent", "पूरी ब्राइटनेस", "फुल"})) {
    target = 100;
  } else if (hasWord(q, {"min", "minimum", "lowest"}) ||
             hasAny(q, {"sabse kam", "bilkul kam", "सबसे कम", "मिनिमम"})) {
    target = 10;
  } else if (explicitNum >= 0 && !isRelativeDelta) {
    target = explicitNum;
  } else if (hasWord(q, {"up", "increase", "brighter", "high", "higher"}) ||
             hasAny(q, {"badhao", "badha", "badha do", "tez", "zyada",
                        "बढ़ा", "बढ़ाओ", "तेज़", "तेज", "ज्यादा"})) {
    int delta = (explicitNum > 0 && isRelativeDelta) ? explicitNum : 20;
    target = displayBrightness + delta;
  } else if (hasWord(q, {"down", "decrease", "dim", "dimmer", "low", "lower"}) ||
             hasAny(q, {"kam", "ghatao", "ghata", "कम", "घटा", "घटाओ", "डिम"})) {
    int delta = (explicitNum > 0 && isRelativeDelta) ? explicitNum : 20;
    target = displayBrightness - delta;
  }

  if (target < 0)
    return false;

  // Never allow 0 (black screen); clamp safely to 5..100
  if (target < 5)
    target = 5;
  if (target > 100)
    target = 100;

  displayBrightness = target;
  // Apply immediately even if currently in night mode (daytime value saved to NVS)
  setDisplayBrightness((uint8_t)target);
  saveConfig();

  Serial.printf("[CMD] Display brightness set to %d percent\n", target);
  soundTouchBlip();

  String msg = isGnaniTtsSelected()
                   ? ("ब्राइटनेस " + String(target) + " प्रतिशत कर दी!")
                   : ((replyLang == "en")
                          ? ("Brightness set to " + String(target) + " percent!")
                          : ("Brightness " + String(target) + " percent kar di!"));
  speakText(msg);
  return true;
}

bool handleVolumeCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Prevent science/acoustics questions from triggering volume
  if (hasAny(q, {"speed of sound", "sound wave", "sound waves", "ultrasound",
                 "infrasound", "sound of music", "sound quality",
                 "how does sound", "what is sound"})) {
    return false;
  }

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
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

  // F72: check explicit numeric target BEFORE up/down/kam/badhao so
  // "volume 20 kam karo" / "volume 20 kar do" sets 20 instead of doing -20.
  int explicitNum = -1;
  bool isRelativeDelta =
      hasAny(q, {"se kam", "aur kam", "se badha", "aur badha", "se zyada",
                 "aur zyada", "by "});
  for (int i = 0; i < (int)q.length(); i++) {
    if (isdigit(q[i])) {
      int val = 0;
      while (i < (int)q.length() && isdigit(q[i])) {
        val = val * 10 + (q[i] - '0');
        i++;
      }
      if (val >= 0 && val <= 100) {
        explicitNum = val;
        break;
      }
    }
  }

  if (hasWord(q, {"mute", "silent"}) ||
      hasAny(q, {"chup", "shant", "म्यूट", "शांत", "aawaz band", "sound off"})) {
    targetVol = 0;
  } else if (explicitNum >= 0 && !isRelativeDelta) {
    targetVol = explicitNum;
    isUp = (targetVol > speakerVolume);
    isDown = (targetVol < speakerVolume);
  } else if (hasWord(q, {"up", "high", "increase", "louder"}) ||
             hasAny(q, {"badhao", "badha", "badha do", "tez", "zor se", "unche",
                        "बढ़ाओ", "तेज़", "ज्यादा"})) {
    int delta = (explicitNum > 0 && isRelativeDelta) ? explicitNum : 20;
    targetVol = min(100, speakerVolume + delta);
    isUp = true;
  } else if (hasWord(q, {"down", "low", "decrease", "softer"}) ||
             hasAny(q, {"kam", "ghatao", "dheere", "dheemi", "dheema", "कम",
                        "घटाओ", "धीमे"})) {
    int delta = (explicitNum > 0 && isRelativeDelta) ? explicitNum : 20;
    targetVol = max(10, speakerVolume - delta);
    isDown = true;
  } else if (hasWord(q, {"max", "full", "maximum"}) ||
             hasAny(q, {"pura", "poora", "100%", "100 percent", "पूरा", "फुल"})) {
    targetVol = 100;
    isUp = true;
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

  // F71: exclude user self-reports ("neend aa rahi hai", "I am sleepy") from putting Kiwi to sleep
  if (hasAny(q, {"neend aa rahi", "नींद आ रही", "i am sleepy", "feeling sleepy",
                 "mujhe neend", "good night", "goodnight", "gud night",
                 "gudnight", "shubh ratri", "shubhratri", "शुभ रात्रि",
                 "गुड नाईट", "गुड नाइट"})) {
    return false;
  }

  bool isSleep = hasAny(
      q, {// Hindi Devanagari
          "सोने जाओ", "सोने जा", "सोने चलो", "सोने चल", "सो जाओ", "सो जा",
          "सो जाना", "अब सो जाओ", "अब सो जा", "तुम सो जाओ", "चलो सो जाओ",
          "जाके सो जाओ", "जाओ सो जाओ", "सो जाओ ना",
          // Roman / Hinglish
          "so jao", "so ja", "sone jao", "sone ja", "sone chalo", "sone chal",
          "soja", "so jaao", "so jana", "so jane", "ab so jao", "ab so ja",
          "tum so jao", "chalo so jao", "kuch der so",
          "sleep mode", "go to sleep", "go to bed", "sleep now",
          "time to sleep", "fall asleep", "take a nap", "night mode"});

  if (!isSleep && q.length() <= 25) {
    isSleep = hasWord(q, {"sleep", "sleeping"}) &&
              (hasWord(q, {"mode", "now", "go", "please", "bed"}) ||
               hasAny(q, {"so ja", "jao", "sone"}));
  }

  if (!isSleep)
    return false;

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  Serial.println("[CMD] Fast-path: sleep mode requested");
  String reply = (sttLang == "hi" || containsDevanagari(qIn) ||
                  hasAny(q, {"so ja", "jao", "sone", "ratri"}))
                     ? "Theek hai, shubh ratri! Main sone ja raha hoon."
                     : "Alright, going to sleep. Good night!";
  speakText(reply);
  if (!cancelRequest) {
    triggerPendingSleepAction(false);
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
  // F71: do not mark meal on statements like "khana khaya maine" / "khana achha tha"
  bool isFoodStatement =
      hasAny(q, {"khaya maine", "khaya tha", "khana achha", "khana acha",
                 "khana banaya", "khana kha raha", "khana kha rahi",
                 "khane me", "मैंने खाया", "अच्छा था", "बनाया"});
  if (!isFoodQuestion && !isFoodStatement && !hasNegationIntent(q) &&
      (hasAny(q,
              {"khana khao", "khana kha lo", "kuch khao", "feed kiwi",
               "khana khila", "pet bhar lo", "kuch khale", "khana de do",
               "khana kha liya", "खाना खाओ", "खाना खिला", "कुछ खा लो"}) ||
       hasWord(q, {"feed", "खिलाओ"}))) {
    if (isKiwiHungry()) {
      feedKiwi(false);
      return true;
    } else if (isKiwiAngry()) {
      handleAngryFeedAttempt(false);
      return true;
    } else {
      markCurrentMealFed();
      lastLlmAnswer = "*munching a tasty cookie!*";
      wakeWordSuppressUntil(millis() + 400UL);
      triggerIdleCameo(CAMEO_COOKIE, true);
      return true;
    }
  }

  // 4. Apology / Reconciliation (Roman Hinglish + Devanagari Hindi)
  if (hasAny(q, {"maaf kardo", "maaf kar do", "sorry kiwi", "maan jao",
                 "man jao", "gussa mat ho", "gussa thook do",
                 "माफ कर दो", "माफ़ कर दो", "माफ करो", "माफ़ करो",
                 "सॉरी कीवी", "सॉरी", "मान जाओ", "गुस्सा मत हो",
                 "नाराज मत हो", "नाराज़ मत हो"})) {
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

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  // Never hijack jokes, stories, face expression commands, or general questions
  if (hasWord(q, {"joke", "jokes", "story", "kahani", "chutkula", "meaning",
                  "matlab", "why", "explain", "face", "expression"}) ||
      hasAny(q, {"sunao", "batao", "tell me a", "kya kar raha",
                 "चेहरा", "फेस", "एक्सप्रेशन"})) {
    return false;
  }

  bool hasModeNoun =
      hasWord(q, {"mode", "personality", "persona", "vibe", "avatar", "avtar",
                  "style"}) ||
      hasAny(q, {"मूड", "मोड", "पर्सनैलिटी"});
  bool hasSwitchIntent =
      hasModeNoun ||
      hasWord(q, {"switch", "activate", "reset", "change"}) ||
      hasAny(q, {"ban jao", "ban ja", "bano", "ho jao", "ho ja", "ho jaa",
                 "on karo", "on kar", "on kr", "chalu karo", "chalu kr",
                 "lagao", "kar do", "kardo", "kar de", "karde", "me aao",
                 "mein aao", "aa ja", "aaja", "mode me", "badal do", "badlo",
                 "turn on", "pehle jaisa"});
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

  // F70/F63: block negated or question forms ("bhool jao mat", "new topic kya hai")
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  bool askedMemory = hasAny(q, {"clear memory", "memory clear"});
  clearConversationHistory();
  setEmotion(EMOTION_CONFUSED);
  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"naya", "bhool", "jao"}));
  if (askedMemory) {
    // Never delete saved memory/diary without explicit confirmation; clarify what cleared
    speakText(preferEn
                  ? "I cleared only our recent chat history. Saved memories are safe."
                  : "Maine sirf abhi ki chat saaf ki hai. Saved memories surakshit hain.");
  } else {
    speakText(preferEn ? "Alright, I cleared our recent chat! Ask me anything new."
                       : "Theek hai, purani chat saaf kar di! Naya sawal poocho.");
  }
  setEmotion(EMOTION_CONFUSED);
  returnIdleAt = millis() + 2000UL;
  emotionAutoReturnAt = 0;
  return true;
}

// ============================================================
// COMMAND: MUSIC STREAMING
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

  // Negative filter for informational questions or negations about songs/music
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q) ||
      hasAny(q, {"who sang", "who wrote", "lyrics", "meaning", "what is",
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
  // F72: bare "play" without a song title must fall through to play/pause toggle,
  // never start a random "trending hindi lofi" search.
  String song = extractSongQuery(qIn);
  if (song.length() < 2) {
    return false;
  }

  if (!isMusicBridgeConfigured()) {
    setEmotion(EMOTION_CONFUSED);
    speakText("Laptop music bridge URL set nahi hai — Settings me URL daalo!");
    setEmotion(EMOTION_IDLE);
    return true;
  }

  Serial.printf("[CMD] Streaming song on Kiwi speaker: '%s' (%s)\n",
                song.c_str(), musicBridgeUrl.c_str());
  uint32_t musicStartAt = millis();
  bool ok = streamMusicFromBridge(song);
  uint32_t musicElapsedMs = millis() - musicStartAt;
  int st = getLastMusicStreamStatus();
  bool shouldRetry =
      (!ok && !cancelRequest && !startRecording &&
       (st == 502 || st == 504 || st == 200 || st == -2 ||
        (st == -11 && musicElapsedMs < 10000UL)));
  if (shouldRetry) {
    Serial.printf("[MUSIC] q=%s status=%d played=0 ping=skip (retrying once)\n",
                  song.c_str(), st);
    ok = streamMusicFromBridge(song);
    st = getLastMusicStreamStatus();
  }

  if (!ok && !cancelRequest && !startRecording) {
    bool pingOk = (st > 0 || st == -2) ? true : pingMusicBridge();
    Serial.printf("[MUSIC] q=%s status=%d played=0 ping=%s\n", song.c_str(),
                  st, pingOk ? "ok" : "fail");
    setEmotion(EMOTION_CONFUSED);
    if (st == 404) {
      speakText("Ye gaana nahi mila, doosra naam try karo");
    } else if (st == 500) {
      speakText("Laptop music bridge par ffmpeg missing hai — setup check karo!");
    } else if (st == 502 || st == 504 || st == 200 || st == -2 || pingOk) {
      speakText("Gaana mila lekin stream fail ho gaya, ek baar phir try karo");
    } else {
      speakText("PC server connect nahi ho raha, script chal raha hai kya check karo");
    }
  } else if (ok) {
    Serial.printf("[MUSIC] q=%s status=%d played=1 ping=ok\n", song.c_str(),
                  st);
  }
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
  return true;
}
