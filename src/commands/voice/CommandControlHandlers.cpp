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

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  Serial.println("[CMD] Fast-path: sleep mode requested");
  soundPetSleepy();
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
  if (!isFoodQuestion && !hasNegationIntent(q) &&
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

  clearConversationHistory();
  setEmotion(EMOTION_CONFUSED);
  bool preferEn = (replyLang == "en") ||
                  (sttLang == "en" && !containsDevanagari(qIn) &&
                   !hasAny(q, {"naya", "bhool", "jao"}));
  speakText(preferEn ? "Alright, I cleared our recent chat! Ask me anything new."
                     : "Theek hai, purani chat saaf kar di! Naya sawal poocho.");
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

  if (hasNegationIntent(q)) {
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

bool handlePcControlCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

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
