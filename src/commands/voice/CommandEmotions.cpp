#include "commands/voice/CommandHandler.h"
#include "commands/actions/ActionExecutor.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include <WiFi.h>

// ============================================================
// COMMAND: EMOTIONS
// ============================================================
bool handleEmotionCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Never hijack explicit personality switch requests, informational
  // questions, or stories/poems/dramas meant for the LLM
  if (hasWord(q, {"personality", "persona", "style", "avatar", "avtar",
                  "story", "kahani", "kahaani", "khani", "drama", "poem",
                  "kavita", "shayari", "chalisa", "chalisaa", "chalisha",
                  "mantra", "aarti", "bhajan", "katha", "stotra", "shlok",
                  "shloka", "padho", "padh", "sawal", "question"}) ||
      hasAny(q, {"पर्सनैलिटी", "कहानी", "कविता", "शायरी", "चालीसा",
                 "मंत्र", "आरती", "भजन", "कथा", "श्लोक", "पढ़ो",
                 "सवाल", "ड्रामा", "why do", "why does", "what is",
                 "who is", "explain", "meaning of", "history of", "recipe",
                 "difference between"})) {
    return false;
  }

  // ============================================================
  // SPECIAL HIGH-PRIORITY ACTION COMMANDS: CRY & LAUGH
  // Checked FIRST before any negative filter so "tell me a laugh" or "can you
  // laugh" always trigger the pure laughing action without talking!
  // ============================================================
  auto executeCryAction = [&]() -> bool {
    const uint32_t CRY_TARGET_MS = 4600UL;
    const bool wifiOk = (WiFi.status() == WL_CONNECTED);
    const bool isGnaniSel = (ttsProvider == "gnani" || ttsProvider == "gnani_realtime");
    const bool isFishSel = (ttsProvider == "fish" || ttsProvider == "fishaudio");
    const int activeKeyLen = isGnaniSel ? (int)gnaniApiKey.length()
                             : isFishSel ? (int)fishKey.length()
                                         : 0;
    Serial.printf("[CMD] Crying action requested [tts=%s, %s=%d, wifi=%d]\n",
                  ttsProvider.c_str(),
                  isGnaniSel ? "gnaniKey" : (isFishSel ? "fishKey" : "key"),
                  activeKeyLen, (int)wifiOk);
    wakeWordSuppressUntil(millis() + 400UL);
    cancelRequest = false;
    startRecording = false;

    uint32_t t0 = millis();
    returnIdleAt = t0 + CRY_TARGET_MS + 3000UL;
    emotionAutoReturnAt = returnIdleAt.load();

    bool spoke = false;
    if (isGnaniSel && gnaniApiKey.length() > 0 && wifiOk) {
      setEmotion(EMOTION_CRYING);
      spoke = speakText(
          "<sniffles> Uwaaaah, huhuhu! <sigh> Hmm... <sniffles> Uwaaah!", false);
    } else if (isFishSel && fishKey.length() > 0 && wifiOk) {
      setEmotion(EMOTION_CRYING);
      spoke = speakText(
          "[sobbing] Uwaaaah, huhuhu! [sigh] Hmm... [crying] Uwaaah!", false);
    }

    if (!spoke && !cancelRequest) {
      spkEndSpeech();
      setEmotion(EMOTION_CRYING);
      t0 = millis();
      returnIdleAt = t0 + CRY_TARGET_MS;
      emotionAutoReturnAt = returnIdleAt.load();
      soundCrying();

      while (millis() - t0 < CRY_TARGET_MS) {
        serviceUi();
        if (cancelRequest)
          break;
        yield();
      }
    }

    toneStop();
    spkAbortSpeech();
    spkEndSpeech();

    bool interrupted = cancelRequest;
    bool bargeInListen = interrupted && startRecording;
    cancelRequest = false;
    if (!bargeInListen) {
      startRecording = false;
      setEmotion(EMOTION_IDLE);
    } else {
      setEmotion(EMOTION_LISTENING);
    }
    returnIdleAt = 0;
    emotionAutoReturnAt = 0;

    wakeWordReset();
    preWakeReset();
    wakeWordSuppressUntil(millis() + 400UL);
    return true;
  };

  auto executeLaughAction = [&]() -> bool {
    const uint32_t LAUGH_TARGET_MS = 5000UL; // Strictly 5 seconds
    const bool wifiOk = (WiFi.status() == WL_CONNECTED);
    const bool isGnaniSel = (ttsProvider == "gnani" || ttsProvider == "gnani_realtime");
    const bool isFishSel = (ttsProvider == "fish" || ttsProvider == "fishaudio");
    const int activeKeyLen = isGnaniSel ? (int)gnaniApiKey.length()
                             : isFishSel ? (int)fishKey.length()
                                         : 0;
    Serial.printf("[CMD] Laughing action requested [tts=%s, %s=%d, wifi=%d]\n",
                  ttsProvider.c_str(),
                  isGnaniSel ? "gnaniKey" : (isFishSel ? "fishKey" : "key"),
                  activeKeyLen, (int)wifiOk);

    // Suppress wake word for full laugh + network margin + post-laugh echo guard
    wakeWordSuppressUntil(millis() + 400UL);
    cancelRequest = false;
    startRecording = false;

    uint32_t t0 = millis();
    returnIdleAt = t0 + LAUGH_TARGET_MS + 3000UL;
    emotionAutoReturnAt = returnIdleAt.load();

    bool spoke = false;
    if (isGnaniSel && gnaniApiKey.length() > 0 && wifiOk) {
      setEmotion(EMOTION_LAUGHING);
      spoke = speakText(
          "<laugh> Hahahahaha! Ahahaha! <giggle> Hehehe, hahaha! <laugh> Hahaha!",
          false);
    } else if (isFishSel && fishKey.length() > 0 && wifiOk) {
      setEmotion(EMOTION_LAUGHING);
      spoke = speakText(
          "[laughing] Hahahahaha! Ahahaha, hahahaha! Hehehe, hahaha!", false);
    } else {
      Serial.println("[CMD/Laugh] Selected provider unavailable or missing key -> fallback synth");
    }

    if (!spoke && !cancelRequest) {
      // Fallback high-fidelity robot synthesizer laughter paired with laughing -> happy face
      spkEndSpeech();
      setEmotion(EMOTION_LAUGHING);
      t0 = millis();
      returnIdleAt = t0 + LAUGH_TARGET_MS;
      emotionAutoReturnAt = returnIdleAt.load();
      soundLaughing();

      bool secondGigglePlayed = false;
      bool switchedToHappy = false;
      while (millis() - t0 < LAUGH_TARGET_MS) {
        serviceUi();
        if (cancelRequest)
          break;

        uint32_t elapsed = millis() - t0;
        if (!secondGigglePlayed && elapsed >= 2000UL) {
          soundPetGiggle();
          secondGigglePlayed = true;
        }
        if (!switchedToHappy && elapsed >= 3400UL) {
          setEmotion(EMOTION_HAPPY);
          switchedToHappy = true;
        }

        yield();
      }
    } else {
      // Hold a warm happy smile briefly after Fish Audio laugh finishes
      wakeWordSuppressUntil(millis() + 400UL);
      setEmotion(EMOTION_HAPPY);
      uint32_t settleStart = millis();
      while (millis() - settleStart < 450UL) {
        serviceUi();
        if (cancelRequest)
          break;
        yield();
      }
    }

    // Clean stop and return to neutral idle (or barge-in listening if requested)
    toneStop();
    spkAbortSpeech();
    spkEndSpeech();

    bool interrupted = cancelRequest;
    bool bargeInListen = interrupted && startRecording;
    cancelRequest = false;
    if (!bargeInListen) {
      startRecording = false;
      setEmotion(EMOTION_IDLE);
    } else {
      setEmotion(EMOTION_LISTENING);
    }
    returnIdleAt = 0;
    emotionAutoReturnAt = 0;

    // Reset audio queues and protect against echo
    wakeWordReset();
    preWakeReset();
    wakeWordSuppressUntil(millis() + 400UL);

    Serial.println("[CMD] Laughing action completed cleanly after 5s.");
    return true;
  };

  // F69/F63: run shared negation/question guard BEFORE cry/laugh/dance triggers
  // so "mat ro", "haso mat", "dance mat karo", "why are you laughing" never fire.
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  bool isYawnReq =
      hasAny(q, {"yawn karo", "yawn kar", "do a yawn", "ubasi lo", "ubaasi lo",
                 "ubasi le", "उबासी लो", "उबासी ले", "जम्हाई लो"}) ||
      hasWord(q, {"yawn", "yawning", "ubasi", "ubaasi", "jamhai", "उबासी", "जम्हाई"});
  if (isYawnReq) {
    setEmotion(EMOTION_TIRED);
    triggerYawnAnimation("command", true);
    return true;
  }

  bool isCryReq =
      hasAny(q, {"ro kr",       "ro kar",      "ro ke",      "ro k ",
                 "rokar",       "roke dikha",  "ro ke dikha","ro kar dikha",
                 "rone ki",     "ro do",       "ro lo",      "ro na",      "rona dikha",
                 "rona shuru",  "rone lago",   "ro pad",     "ro pado",
                 "thoda ro",    "zara ro",     "cry karke",  "cry kar",
                 "cry karo",    "cry for me",  "can you cry","please cry",
                 "रो के",        "रो कर",       "रोकर",       "रोके",
                 "रोने की",     "रो दो",       "रो पड़",     "रो पड़ो",
                 "थोड़ा रो",     "ज़रा रो",     "रोना दिखा",
                 "رو کر دکھاؤ", "رو کے دکھاؤ", "رو کر دکھانا", "رونا دکھاؤ",
                 "رو کر", "رو کے", "رونے کی", "رو دو"}) ||
      hasWord(q, {"ro", "rona", "rooo", "cry", "रोओ", "رونا", "روؤ", "رو"});

  if (isCryReq) {
    return executeCryAction();
  }

  bool isLaughReq =
      hasAny(q, {"haske",       "has ke",      "hasske",      "hass ke",
                 "has kr",      "has k ",      "hass kr",     "hass k ",
                 "haskar",      "has kar",     "hasskar",     "hass kar",
                 "has karke",   "hass karke",  "hanske",      "hans ke",
                 "hans kr",     "hans k ",     "hanskar",     "hans kar",
                 "hans karke",
                 "has ke dikhao", "hass ke dikhao", "haske dikhao", "hans ke dikhao", "hanske dikhao",
                 "has ke dikha",  "hass ke dikha",  "haske dikha",  "hans ke dikha",  "hanske dikha",
                 "has kar dikhao","hass kar dikhao","haskar dikhao",
                 "haste hue",   "hanste hue",
                 "haste raho",  "hasne ki",
                 "hansne ki",   "hasne lago",  "hasne wala",
                 "hasna dikhao","hassna dikhao","hansna dikhao",
                 "hasna sunao",
                 "haso na",     "hanso na",    "hasso na",    "thoda haso",
                 "thoda hasso", "thoda hanso", "zara haso",   "zara hasso",
                 "has do",      "hans do",     "hass do",     "has do na",
                 "has lo",      "hans lo",
                 "mujhe hasao", "hasi sunao",
                 "hansi sunao", "hasi dikhao", "hansi dikhao",
                 "thoda has",   "thoda hass",  "thoda hans",
                 "zara has",    "zara hass",   "zara hans",
                 "ek baar has", "ek baar hass","ek baar hans",
                 "laugh for me","can you laugh","please laugh","make me laugh",
                 "हंस के दिखाओ",  "हंस के दिखा",   "हंसकर दिखाओ",  "हंसके दिखाओ",
                 "हस के दिखाओ",   "हस के दिखा",    "हसकर दिखाओ",   "हसके दिखाओ",
                 "हँस के दिखाओ",  "हँस के दिखा",   "हँसकर दिखाओ",  "हँसके दिखाओ",
                 "हंस के",        "हंस कर",
                 "हंसकर",        "हंसके",
                 "हंसने",         "हंसना",
                 "हंसी",         "हंस दो",
                 "हस के",        "हस कर",
                 "हसकर",        "हसके",
                 "हसने",         "हसना",
                 "हसी",         "हस दो",
                 "हँस के",       "हँस कर",
                 "हँसकर",       "हँसके",
                 "हँसने",        "हँसना",
                 "हँसी",        "हँस दो",
                 "ہس کر دکھانا", "ہس کر دکھاؤ", "ہنس کر دکھاؤ", "ہنس کر دکھانا",
                 "ہس کے دکھاؤ", "ہنس کے دکھاؤ", "ہنس کر", "ہس کر",
                 "ہنس کے", "ہس کے", "ہنسنا", "ہسنا", "ہنسی", "ہسی"}) ||
      hasWord(q, {"haso", "hanso", "hasso", "hasao", "hansao", "laugh",
                  "हंसो", "हसो", "हँसो", "ہنسو", "ہسو", "ہنساؤ"});

  if (isLaughReq) {
    return executeLaughAction();
  }

  bool isDanceInfoQuestion =
      hasAny(q, {"what is dance", "how to dance", "why dance", "who dances",
                 "definition of dance", "history of dance", "recipe",
                 "explain dance"});
  bool isDanceReq =
      !isDanceInfoQuestion &&
      (hasAny(q, {"balle balle", "balle-balle", "shava shava", "shava-shava",
                  "shaba shaba", "dance karke", "dance kar ke", "dance dikha",
                  "dance karo", "dance kr", "naach ke", "naach kar",
                  "nach ke", "nach kar", "naach dikha", "naach lo", "nach lo",
                  "naach do", "nach do", "naacho na", "nacho na",
                  "thoda dance", "thoda naach", "thoda nach",
                  "zara dance", "zara naach", "shinchan dance",
                  "डांस कर", "डांस दिखा", "नाच के", "नाच कर", "नाच दिखा",
                  "नाचो", "बल्ले बल्ले", "शावा शावा"}) ||
       (hasWord(q, {"dance", "naach", "nach", "naacho", "nacho", "dancing",
                    "bhangra", "balle", "shava", "डांस", "नाच"}) &&
        !hasWord(q, {"why", "what", "who", "history", "meaning", "explain"})));

  if (isDanceReq) {
    return executeShinchanDanceAction();
  }

  bool isInformationalQuery =
      q.indexOf('?') >= 0 ||
      hasWord(q, {"why", "what", "how", "who", "when", "where", "which",
                  "explain", "define", "definition", "meaning", "difference",
                  "compare", "benefits", "benefit", "side", "effects",
                  "harmful", "healthy", "calories", "ingredients", "recipe",
                  "history", "story", "review", "recommend", "suggest",
                  "fayde", "fayede", "faayde", "fayda", "faida", "nuksan",
                  "nuksaan", "kya", "kyu", "kyun", "kaise", "kaisa", "kaisi",
                  "kab", "kahan", "kaun", "konsa", "konsi", "kaunsa", "kaunsi",
                  "kitna", "kitni", "kitne", "btao", "batao", "bata",
                  "bataiye", "samjhao", "matlab", "kahani", "banate", "banta",
                  "banti", "sunao"}) ||
      hasAny(q, {"tell me", "benefits of", "coffee shop", "chai kaise",
                 "browser cookie", "book a ", "book an ", "book ticket",
                 "book cab", "ticket book", "cab book", "flight book",
                 "hotel book", "bubble sort", "cookie policy",
                 "stretch marks", "mode on", "friendly", "funny", "serious",
                 "savage", "roast", "फायदे", "नुकसान", "क्या", "क्यों",
                 "कैसे", "बताओ", "समझाओ", "कहानी", "रेसिपी"});

  int qWords = 1;
  for (int i = 0; i < (int)q.length(); i++) {
    if (q[i] == ' ')
      qWords++;
  }
  bool isShortOrActionCmd =
      (qWords <= 4) ||
      hasWord(q, {"peelo", "piyo", "khao", "phulao", "padho", "padhai",
                  "lagao", "karo", "kr", "dikhao", "dikha", "bano", "sip",
                  "drink", "munch", "eat", "blow", "read", "chill", "vibe",
                  "stretch", "mode", "time", "break", "maro", "maaro",
                  "bajao", "bajaao"}) ||
      hasAny(q, {"pi lo", "pee lo", "kha lo", "kar do", "पी लो", "खाओ",
                 "पढ़ो", "फुलाओ", "लगाओ", "करो", "दिखाओ", "मारो", "बजाओ"});

  if (!isInformationalQuery && isShortOrActionCmd) {
    IdleCameoType cameoMatch = CAMEO_NONE;
    const char *cameoLog = "";

    bool hasChaiNoun =
        hasWord(q, {"chai", "tea", "coffee", "cup", "mug"}) ||
        hasAny(q, {"चाय", "कॉफी", "कॉफ़ी"});
    bool hasCookieNoun =
        hasWord(q, {"cookie", "cookies", "biscuit", "biscuits", "snack",
                    "snacks", "munch", "biskut"}) ||
        hasAny(q, {"बिस्किट", "कुकी", "कुकीज", "स्नैक"});
    bool hasSneezeNoun =
        hasWord(q, {"sneeze", "sneezing", "achoo", "aachhoo", "chhink",
                    "chink", "chhinko"}) ||
        hasAny(q, {"छींक", "आछू", "छींको"});
    bool hasBubbleNoun =
        hasWord(q, {"bubble", "bubbles", "bubblegum", "gum"}) ||
        hasAny(q, {"बबल", "बबलगम"});
    bool hasBookNoun =
        hasWord(q, {"book", "books", "kitab", "kitaab", "padhai", "study",
                    "studying", "read", "reading", "coding", "novel"}) ||
        hasAny(q, {"किताब", "पढ़ाई", "पढाई", "पढ़ो", "पढो", "पढ़ना",
                   "कोडिंग", "बुक"});
    bool hasLofiNoun =
        hasWord(q, {"lofi", "headphone", "headphones", "chill", "vibe",
                    "vibing", "beats"}) ||
        hasAny(q, {"लोफी", "लो-फी", "हेडफोन", "चिल"});
    bool hasStretchNoun =
        hasWord(q, {"stretch", "stretching", "angdai", "yoga"}) ||
        hasAny(q, {"अंगड़ाई", "अंगडाई", "स्ट्रेच"});
    bool hasWhistleNoun =
        hasWord(q, {"whistle", "whistling", "wisil", "whisle", "siti",
                    "seeti"}) ||
        hasAny(q, {"सीटी", "व्हिसल"});

    // F71: require explicit cameo action verb/phrase (never bare noun mention like "I love coffee")
    bool hasCameoVerb =
        hasWord(q, {"peelo", "piyo", "sip", "drink", "have", "dikhao", "dikha",
                    "karo", "khao", "khila", "padho", "sunao", "show", "blow",
                    "play", "vibe", "break", "time", "do", "lo"}) ||
        hasAny(q, {"पी लो", "पियो", "खाओ", "दिखाओ", "करो", "पढ़ो"});
    if (hasAny(q, {"chai peelo", "chai pi lo", "chai piyo", "chai pee lo",
                   "chai break", "chai time", "coffee peelo", "coffee pi lo",
                   "coffee piyo", "coffee pee lo", "coffee break",
                   "coffee time", "sip coffee", "sip chai", "drink coffee",
                   "drink chai", "have a coffee", "have some coffee",
                   "have some chai", "चाय पी लो", "चाय पियो", "चाय ब्रेक",
                   "कॉफी पी लो", "कॉफी पियो", "कॉफी ब्रेक", "कॉफी टाइम"}) ||
        (hasChaiNoun && hasCameoVerb)) {
      cameoMatch = CAMEO_CHAI;
      cameoLog = "*sipping warm chai/coffee*";
    } else if (hasCookieNoun && hasCameoVerb) {
      cameoMatch = CAMEO_COOKIE;
      cameoLog = "*munching a cookie*";
    } else if (hasSneezeNoun) {
      cameoMatch = CAMEO_SNEEZE;
      cameoLog = "*achoo!*";
    } else if (hasBubbleNoun && hasCameoVerb) {
      cameoMatch = CAMEO_BUBBLE;
      cameoLog = "*blowing a bubblegum pop*";
    } else if (hasBookNoun && hasCameoVerb) {
      cameoMatch = CAMEO_BOOK;
      cameoLog = "*reading a book*";
    } else if (hasAny(q, {"lo-fi"}) || (hasLofiNoun && hasCameoVerb)) {
      cameoMatch = CAMEO_LOFI;
      cameoLog = "*vibing to lo-fi beats*";
    } else if (hasStretchNoun && hasCameoVerb) {
      cameoMatch = CAMEO_STRETCH;
      cameoLog = "*doing a big cozy stretch*";
    } else if (hasWhistleNoun && hasCameoVerb) {
      cameoMatch = CAMEO_WHISTLE;
      cameoLog = "*whistling a cheerful tune*";
    }

    if (cameoMatch != CAMEO_NONE) {
      if (cameoMatch == CAMEO_COOKIE && isKiwiHungry()) {
        feedKiwi(false);
        return true;
      }
      lastLlmAnswer = cameoLog;
      wakeWordSuppressUntil(millis() + 400UL);
      triggerIdleCameo(cameoMatch, true);
      Serial.printf("[CMD] Living-pet cameo triggered: %d\n", (int)cameoMatch);
      return true;
    }
  }

  if (hasWord(q, {"mode", "vibe"}) || hasAny(q, {"मोड", "मूड"})) {
    return false;
  }

  // Negative filter: Reject questions, stories, recipes, informational requests
  // for other emotions
  if (hasAny(q, {"why", "how", "who", "what", "explain", "tell me", "recipe",
                 "make a ", "make an ", "story", "difference"}))
    return false;

  bool isCommand = hasWord(q, {"face", "expression", "bana", "banao", "dikha",
                               "dikhao", "show", "make", "look", "ho ja",
                               "ho jao", "kar do", "karo"}) ||
                   hasAny(q, {"फेस", "चेहरा", "चेहरे", "एक्सप्रेशन", "बना", "दिखा",
                              "हो जा", "हो जाओ", "कर दो", "करो"});

  if (!isCommand)
    return false;

  if (hasWord(q, {"happy", "smile"}) ||
      hasAny(q, {"हैप्पी", "खुश", "khush", "स्माइल"})) {
    showEmotionFor(EMOTION_HAPPY);
    return true;
  }
  if (hasWord(q, {"sad"}) ||
      hasAny(q, {"सैड", "उदास", "udaas", "दुखी", "dukhi"})) {
    showEmotionFor(EMOTION_SAD);
    return true;
  }
  if (hasWord(q, {"angry"}) || hasAny(q, {"एंग्री", "गुस्सा", "gussa", "naraz"})) {
    showEmotionFor(EMOTION_ANGRY);
    return true;
  }
  if (hasWord(q, {"excited"}) || hasAny(q, {"एक्साइटेड", "उत्साहित", "utsahit"})) {
    showEmotionFor(EMOTION_EXCITED);
    return true;
  }
  if (hasWord(q, {"confused", "confuse"}) ||
      hasAny(q, {"confus", "कन्फ्यूज", "उलझ", "ulajh"})) {
    showEmotionFor(EMOTION_CONFUSED);
    return true;
  }
  if (hasWord(q, {"sleep", "sleeping"}) ||
      hasAny(q, {"स्लीप", "सो जा", "so ja", "नींद", "neend"})) {
    showEmotionFor(EMOTION_SLEEPING, 6000);
    return true;
  }
  if (hasWord(q, {"think", "thinking"}) || hasAny(q, {"थिंक", "सोच", "soch"})) {
    showEmotionFor(EMOTION_THINKING);
    return true;
  }
  if (hasWord(q, {"love"}) ||
      hasAny(q, {"लव", "प्यार", "pyar", "pyaar", "dil"})) {
    showPetMood(PET_LOVE);
    return true;
  }
  if (hasWord(q, {"shy"}) || hasAny(q, {"शाई", "शर्मा", "sharma", "sharam"})) {
    showPetMood(PET_SHY);
    return true;
  }
  if (hasWord(q, {"sparkle", "shine"}) ||
      hasAny(q, {"स्पार्कल", "चमक", "chamak"})) {
    showPetMood(PET_SPARKLE);
    return true;
  }
  if (hasWord(q, {"kiss", "wink"}) || hasAny(q, {"किस", "चुम्मा", "chumma"})) {
    showPetMood(PET_KISS);
    return true;
  }
  if (hasWord(q, {"cool", "shades", "sunglass"}) ||
      hasAny(q, {"कूल", "chashma", "चश्मा"})) {
    showEmotionFor(EMOTION_COOL);
    return true;
  }
  if (hasWord(q, {"evil", "devil"}) ||
      hasAny(q, {"शैतान", "shaitan", "rakshas"})) {
    showEmotionFor(EMOTION_EVIL);
    return true;
  }
  if (hasWord(q, {"heart", "hearts"}) || hasAny(q, {"dil", "दिल"})) {
    showEmotionFor(EMOTION_HEARTS);
    return true;
  }
  if (hasWord(q, {"dead"}) || hasAny(q, {"मर", "mar gaya", "khatam"})) {
    showEmotionFor(EMOTION_DEAD);
    return true;
  }
  if (hasWord(q, {"party", "celebrate", "celebrating"}) ||
      hasAny(q, {"पार्टी", "celebrat", "jashn"})) {
    showEmotionFor(EMOTION_PARTY);
    return true;
  }
  if (hasWord(q, {"sing", "singing", "music"}) ||
      hasAny(q, {"गाना", "gana", "गीत"})) {
    showEmotionFor(EMOTION_SINGING);
    return true;
  }
  if (hasWord(q, {"shock", "shocked"}) ||
      hasAny(q, {"शॉक", "hairan", "hairat"})) {
    showEmotionFor(EMOTION_SURPRISED);
    return true;
  }
  if (hasWord(q, {"nervous"}) || hasAny(q, {"नर्वस", "ghabra"})) {
    showEmotionFor(EMOTION_NERVOUS);
    return true;
  }
  if (hasWord(q, {"cute", "puppy"}) || hasAny(q, {"क्यूट", "pyara", "प्यारा"})) {
    showEmotionFor(EMOTION_CUTE);
    return true;
  }
  return false;
}

// ============================================================
// COMMAND: SKINS / THEMES
// ============================================================
bool handleSkinCommand(const String &qIn) {
  KIWI_NORMALIZE_CMD_QUERY(qIn, q)

  // Negative filter: Reject stories, general questions, movie/animal
  // discussions
  if (hasAny(q, {"tell me", "story", "what is", "who is", "why", "explain",
                 "how to", "movie", "video", "breed", "animal"}))
    return false;

  // Strict Negative filter: Never hijack light, LED, volume, or timer commands!
  if (hasWord(q, {"led", "leds", "light", "lights", "bulb", "lamp", "volume",
                  "timer", "alarm"}) ||
      hasAny(q, {"बत्ती", "लाइट", "एलईडी", "आवाज़", "वॉल्यूम"})) {
    return false;
  }

  // F70/F63: require negation/question guard AND an explicit skin-change intent verb
  if (hasNegationIntent(q) || isQuestionFormQuery(qIn, q)) {
    return false;
  }

  bool isThemeIntent = hasWord(q, {"skin", "eyes", "eye skin", "looks", "theme",
                                   "look", "face"}) ||
                       hasAny(q, {"थीम", "स्किन", "आंखें", "चश्मा", "चेहरा"});
  bool isExplicitSkinWord = hasWord(q, {"skin", "eyes", "eye", "eye skin", "theme"}) ||
                            hasAny(q, {"थीम", "स्किन", "आंखें"});
  bool hasSkinIntentVerb =
      hasWord(q, {"change", "badlo", "lagao", "set", "switch", "cycle", "toggle",
                  "karo", "kardo", "rakho", "banao", "use", "apply", "next"}) ||
      hasAny(q, {"बदलो", "लगाओ", "करो", "रखो", "चेंज"});
  if (!hasSkinIntentVerb) {
    return false;
  }

  String name = "";
  EyeSkin targetSkin = currentEyeSkin;

  if (hasWord(q, {"desk buddy", "deskbuddy"}) ||
      hasAny(q, {"kiwi skin", "kiwi eyes", "kiwi theme", "cute skin",
                 "default skin", "default eyes", "normal skin", "normal eyes",
                 "कीवी स्किन", "कीवी थीम"}) ||
      (hasWord(q, {"skin", "theme"}) &&
       (hasWord(q, {"kiwi", "buddy", "cute", "default"}) || hasAny(q, {"कीवी"})))) {
    targetSkin = SKIN_KIWI;
    name = "Kiwi";
  } else if (hasWord(q, {"emo-style", "emostyle"}) ||
             hasAny(q, {"emo style"}) ||
             (isExplicitSkinWord && (hasWord(q, {"emo"}) ||
                                     hasAny(q, {"ईमो", "इमो"})))) {
    targetSkin = SKIN_EMO;
    name = "EMO Style";
  }

  // Check for generic "cycle / next / change" eyes command
  bool isCycleCommand =
      isThemeIntent &&
      (hasWord(q, {"change", "next", "switch", "cycle", "toggle", "badlo"}) ||
       hasAny(q, {"eyes change", "eye change", "change eye", "change eyes",
                  "change skin", "skin change", "next skin", "next eyes",
                  "next eye", "aankhein badlo", "aankh badlo",
                  "aankhein change", "aankh change", "dusri skin",
                  "dusri aankhein", "dusra look", "naya look", "theme badlo"}));

  // If user asked to cycle or change eyes without specifying a theme name:
  if (name.length() == 0 && isCycleCommand) {
    FaceStateGuard guard;
    if (!guard.locked())
      return false;
    targetSkin = nextEyeSkin(currentEyeSkin.load());
    name = eyeSkinLabel(targetSkin);
  }

  if (name.length() == 0)
    return false;

  // Apply new skin immediately (<10ms!)
  Serial.printf("[CMD] Fast-path: eye skin -> %s\n", name.c_str());
  currentEyeSkin = targetSkin;
  saveConfig();
  soundPetSparkle();
  if (sttLang == "hi" || containsDevanagari(qIn) ||
      hasAny(q, {"rakho", "karo", "lagao", "थीम", "बदलो", "रखो", "लगाओ",
                 "kardo", "aankhein", "aankh"})) {
    speakText("Aankhein badal di! Yeh hai " + name + " skin!");
  } else {
    speakText("Theme set to " + name + "!");
  }
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
  return true;
}
