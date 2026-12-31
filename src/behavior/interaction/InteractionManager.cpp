#include "behavior/interaction/InteractionManager.h"
#include "core/KiwiLog.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "commands/voice/CommandHandler.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "face/screens/BootWakeAnim.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/emotions/MoodState.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include "integrations/MusicStreamService.h"
#include "memory/MemoryService.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"

// ============================================================
// UI PUMP (Display + Touch + Tone Update)
// ============================================================
#include "behavior/interaction/InteractionSpeechFlow.h"

void pumpUiWithoutWeb() {
  // F53: only notify power activity during real active work (never idle pump loops),
  // throttled so repeated calls don't spam CPU freq / activity timestamps.
  if (busyProcessing || startRecording || isSpeechPlaying() ||
      isRobotTimerRinging() || isReminderRinging() ||
      gamesIsActive() || isMusicStreaming()) {
    static uint32_t s_lastPumpActivityAt = 0;
    uint32_t now = millis();
    if ((uint32_t)(now - s_lastPumpActivityAt) >= 250UL) {
      s_lastPumpActivityAt = now;
      powerNotifyActivity();
    }
  }
  bootAnimPump();
  if (!uiTaskRunning) {
    rgbLedUpdate();
    tickFace();
  }
  updateTouch();
  updateTonePlayer();
  serviceConfigManager();
}

void pumpUI() {
  pumpUiWithoutWeb();
  if (!busyProcessing) {
    pumpWeb();
  }
}

// ============================================================
// PET PHYSICAL TOUCH REACTIONS
// ============================================================
void triggerPetReaction() {
  if (busyProcessing)
    return;
  // Escalate affection across consecutive pets within a 10-second bonding window.
  static uint8_t s_petStreak = 0;
  static uint32_t s_lastPetAt = 0;
  uint32_t now = millis();
  if (s_lastPetAt != 0 && (uint32_t)(now - s_lastPetAt) <= 10000UL) {
    if (s_petStreak < 3) s_petStreak++;
  } else {
    s_petStreak = 1;
  }
  s_lastPetAt = now;

  static const PetMood kStage1[] = {PET_SPARKLE, PET_PROUD, PET_PLAYFUL};
  static const PetMood kStage2[] = {PET_GIGGLE, PET_SHY, PET_PLAYFUL};
  static const PetMood kStage3[] = {PET_CUDDLE, PET_LOVE, PET_KISS};
  const PetMood *pool = (s_petStreak == 1) ? kStage1
                        : (s_petStreak == 2) ? kStage2
                                             : kStage3;
  PetMood pm = pool[random(0, 3)];
  Flourish fl = FL_SPARKLE;
  switch (pm) {
  case PET_LOVE:
  case PET_SHY:
  case PET_KISS:
    fl = FL_HEART;
    break;
  case PET_GIGGLE:
  case PET_PLAYFUL:
    fl = FL_NOTE;
    break;
  case PET_CUDDLE:
  case PET_SLEEPY:
    fl = FL_MOON;
    break;
  case PET_PROUD:
    fl = FL_STAR;
    break;
  default:
    fl = FL_SPARKLE;
    break;
  }

  {
    FaceStateGuard guard;
    if (!guard.locked())
      return;
    petMood = pm;
    petMoodT0 = now;
    flourishT0 = now;
    flourish = fl;
  }
  setEmotion((pm == PET_LOVE) ? EMOTION_CUTE : EMOTION_HAPPY);
  moodOnPet(1.0f + 0.25f * (float)(s_petStreak - 1));
  emotionAutoReturnAt = millis() + 3500;

  void (*petSnd)() = soundPetSparkle;
  switch (pm) {
  case PET_LOVE:
    petSnd = soundPetLove;
    break;
  case PET_GIGGLE:
    petSnd = soundPetGiggle;
    break;
  case PET_SHY:
    petSnd = soundPetShy;
    break;
  case PET_SPARKLE:
    petSnd = soundPetSparkle;
    break;
  case PET_KISS:
    petSnd = soundPetKiss;
    break;
  case PET_CUDDLE:
    petSnd = soundPetCuddle;
    break;
  case PET_PLAYFUL:
    petSnd = soundPetPlayful;
    break;
  case PET_SLEEPY:
    petSnd = soundPetSleepy;
    break;
  case PET_PROUD:
    petSnd = soundPetProud;
    break;
  case PET_SURPRISED:
  default:
    petSnd = soundPetSparkle;
    break;
  }
  scheduleSoundAt(millis() + 140UL, petSnd, "pet_react", 1);
}

// ============================================================
// QUESTION & AI INTERACTION PIPELINE
// ============================================================
// ============================================================
// FISH AUDIO & LLM VOCAL EMOTION DETECTOR
// Maps Fish Audio tags ([happy], [laugh], [whisper], etc.) to Kiwi emotions
// Zero heap allocation scanner preserving exact priority ranking.
// ============================================================
Emotion detectVocalEmotion(const String &text) {
  struct VocalTagSpec {
    const char *tag;
    Emotion emotion;
  };
  static const VocalTagSpec kVocalTags[] = {
      // Documented Fish S3 Pro basic emotions (24)
      {"happy", EMOTION_HAPPY},
      {"sad", EMOTION_SAD},
      {"angry", EMOTION_ANGRY},
      {"excited", EMOTION_EXCITED},
      {"calm", EMOTION_CALM},
      {"nervous", EMOTION_NERVOUS},
      {"confident", EMOTION_PROUD},
      {"surprised", EMOTION_SURPRISED},
      {"satisfied", EMOTION_CALM},
      {"delighted", EMOTION_EXCITED},
      {"scared", EMOTION_SCARED},
      {"worried", EMOTION_NERVOUS},
      {"upset", EMOTION_SAD},
      {"frustrated", EMOTION_ANGRY},
      {"depressed", EMOTION_SAD},
      {"empathetic", EMOTION_CARING},
      {"embarrassed", EMOTION_SHY},
      {"disgusted", EMOTION_ANGRY},
      {"moved", EMOTION_CARING},
      {"proud", EMOTION_PROUD},
      {"relaxed", EMOTION_CALM},
      {"grateful", EMOTION_CARING},
      {"curious", EMOTION_CURIOUS},
      {"sarcastic", EMOTION_SMUG},
      // Documented Fish S3 Pro advanced emotions (25)
      {"disdainful", EMOTION_SMUG},
      {"unhappy", EMOTION_SAD},
      {"anxious", EMOTION_NERVOUS},
      {"hysterical", EMOTION_LAUGHING},
      {"indifferent", EMOTION_BORED},
      {"uncertain", EMOTION_CONFUSED},
      {"doubtful", EMOTION_SUSPICIOUS},
      {"confused", EMOTION_CONFUSED},
      {"disappointed", EMOTION_SAD},
      {"regretful", EMOTION_SAD},
      {"guilty", EMOTION_SHY},
      {"ashamed", EMOTION_SHY},
      {"jealous", EMOTION_SUSPICIOUS},
      {"envious", EMOTION_SUSPICIOUS},
      {"hopeful", EMOTION_CURIOUS},
      {"optimistic", EMOTION_HAPPY},
      {"pessimistic", EMOTION_SAD},
      {"nostalgic", EMOTION_CUTE},
      {"lonely", EMOTION_SAD},
      {"bored", EMOTION_BORED},
      {"contemptuous", EMOTION_SMUG},
      {"sympathetic", EMOTION_CARING},
      {"compassionate", EMOTION_CARING},
      {"determined", EMOTION_PROUD},
      {"resigned", EMOTION_BORED},
      // Documented Fish S3 Pro tone markers (6)
      {"in a hurry tone", EMOTION_EXCITED},
      {"shouting", EMOTION_ANGRY},
      {"screaming", EMOTION_SCARED},
      {"whispering", EMOTION_WHISPER},
      {"soft tone", EMOTION_WHISPER},
      {"emphasis", EMOTION_PROUD},
      // Documented Fish S3 Pro audio effects (11)
      {"laughing", EMOTION_LAUGHING},
      {"chuckling", EMOTION_LAUGHING},
      {"sobbing", EMOTION_CRYING},
      {"crying loudly", EMOTION_CRYING},
      {"sighing", EMOTION_TIRED},
      {"groaning", EMOTION_BORED},
      {"panting", EMOTION_EXCITED},
      {"gasping", EMOTION_SURPRISED},
      {"yawning", EMOTION_TIRED},
      {"snoring", EMOTION_TIRED},
      {"clear throat", EMOTION_CONFUSED},
      // Documented Fish S3 Pro special effects (3; break/long-break keep current)
      {"audience laughing", EMOTION_LAUGHING},
      {"background laughter", EMOTION_LAUGHING},
      {"crowd laughing", EMOTION_LAUGHING},
      // Intensity & natural-language extras
      {"furious", EMOTION_ANGRY},
      {"terrified", EMOTION_SCARED},
      {"ecstatic", EMOTION_PARTY},
      {"interested", EMOTION_CURIOUS},
      {"mysterious", EMOTION_SUSPICIOUS},
      {"shivering", EMOTION_SHIVER},
      {"shiver", EMOTION_SHIVER},
      {"trembling", EMOTION_SHIVER},
      {"tremble", EMOTION_SHIVER},
      {"chattering", EMOTION_SHIVER},
      // Aliases & Kiwi face-only tags
      {"laugh", EMOTION_LAUGHING},
      {"laughs", EMOTION_LAUGHING},
      {"laughter", EMOTION_LAUGHING},
      {"chuckle", EMOTION_LAUGHING},
      {"chuckles", EMOTION_LAUGHING},
      {"giggle", EMOTION_LAUGHING},
      {"giggles", EMOTION_LAUGHING},
      {"giggling", EMOTION_LAUGHING},
      {"crying", EMOTION_CRYING},
      {"cry", EMOTION_CRYING},
      {"sob", EMOTION_CRYING},
      {"whisper", EMOTION_WHISPER},
      {"whispers", EMOTION_WHISPER},
      {"soft", EMOTION_WHISPER},
      {"breathy", EMOTION_WHISPER},
      {"sigh", EMOTION_TIRED},
      {"sighs", EMOTION_TIRED},
      {"gasp", EMOTION_SURPRISED},
      {"gasps", EMOTION_SURPRISED},
      {"pant", EMOTION_EXCITED},
      {"groan", EMOTION_BORED},
      {"yawn", EMOTION_TIRED},
      {"snore", EMOTION_TIRED},
      {"hurry", EMOTION_EXCITED},
      {"hurried", EMOTION_EXCITED},
      {"shout", EMOTION_ANGRY},
      {"scream", EMOTION_SCARED},
      {"wink", EMOTION_WINK},
      {"winking", EMOTION_WINK},
      {"smug", EMOTION_SMUG},
      {"cool", EMOTION_COOL},
      {"evil", EMOTION_EVIL},
      // Dropped emotion aliases -> mapped to Kiwi emotions
      {"joyful", EMOTION_HAPPY},
      {"cheerful", EMOTION_HAPPY},
      {"glad", EMOTION_HAPPY},
      {"peaceful", EMOTION_CALM},
      {"relieved", EMOTION_CALM},
      {"melancholic", EMOTION_SAD},
      {"heartbroken", EMOTION_SAD},
      {"enthusiastic", EMOTION_EXCITED},
      {"energetic", EMOTION_EXCITED},
      {"amazed", EMOTION_SURPRISED},
      {"astonished", EMOTION_SURPRISED},
      {"fearful", EMOTION_SCARED},
      {"hesitant", EMOTION_NERVOUS},
      {"gentle", EMOTION_CUTE},
      {"assertive", EMOTION_PROUD},
      {"exhausted", EMOTION_TIRED},
      {"puzzled", EMOTION_CONFUSED},
      {"inquisitive", EMOTION_CURIOUS},
      {"dizzy", EMOTION_DIZZY},
      {"party", EMOTION_PARTY},
      {"hearts", EMOTION_HEARTS},
      {"love", EMOTION_HEARTS},
      {"lovestruck", EMOTION_HEARTS},
      {"cute", EMOTION_CUTE},
      {"shy", EMOTION_SHY},
      {"sleepy", EMOTION_TIRED},
      {"caring", EMOTION_CARING},
      {"tired", EMOTION_TIRED},
      {"suspicious", EMOTION_SUSPICIOUS},
      {"singing", EMOTION_SINGING},
      {"dead", EMOTION_DEAD},
      {"warm", EMOTION_CARING},
      {"clears throat", EMOTION_CONFUSED},
      {"clearing throat", EMOTION_CONFUSED},
      {"cough", EMOTION_TIRED},
      {"coughing", EMOTION_TIRED},
      {"yawning", EMOTION_TIRED},
      {"exhale", EMOTION_CALM},
      {"exhales", EMOTION_CALM},
      {"breath out", EMOTION_CALM},
      {"sniffle", EMOTION_CRYING},
      {"sniffles", EMOTION_CRYING},
      {"slow", EMOTION_CALM},
      {"slowly", EMOTION_CALM},
      {"nervous tension", EMOTION_SCARED},
  };

  const char *s = text.c_str();
  char tok[32];

  for (size_t i = 0; s[i] != '\0'; i++) {
    char open = s[i];
    // F84: only treat [tag] as an emotion tag; ordinary (parenthetical) prose never changes face
    if (open != '[')
      continue;
    char close = ']';
    size_t len = 0;
    size_t j = i + 1;
    bool closed = false;
    while (s[j] != '\0' && len < sizeof(tok) - 1) {
      char ch = s[j];
      if (ch == '[') {
        i = j - 1;
        break;
      }
      if (ch == close) {
        closed = true;
        break;
      }
      if (ch == '!' || ch == '?' || ch == '.' || ch == ',') {
        j++;
        continue;
      }
      if (ch == ' ' && len == 0) {
        j++;
        continue;
      }
      if (ch >= 'A' && ch <= 'Z')
        ch = (char)(ch - 'A' + 'a');
      tok[len++] = ch;
      j++;
    }
    if (!closed)
      continue;
    while (len > 0 && tok[len - 1] == ' ')
      len--;
    if (len == 0)
      continue;
    tok[len] = '\0';
    if (strcmp(tok, "break") == 0 || strcmp(tok, "long-break") == 0 ||
        strcmp(tok, "pause") == 0 || strcmp(tok, "long pause") == 0) {
      i = j;
      continue;
    }
    for (size_t k = 0; k < sizeof(kVocalTags) / sizeof(kVocalTags[0]); k++) {
      if (strcmp(tok, kVocalTags[k].tag) == 0) {
        static const char *const kEmoNames[EMOTION_COUNT] = {
            "IDLE",       "LISTENING", "THINKING",  "SPEAKING",  "HAPPY",
            "EXCITED",    "SAD",       "CONFUSED",  "ANGRY",     "SLEEPING",
            "ERROR",      "SURPRISED", "WINK",      "SMUG",      "CURIOUS",
            "BORED",      "LAUGHING",  "SCARED",    "SUSPICIOUS","PROUD",
            "DIZZY",      "EVIL",      "CRYING",    "HEARTS",    "DEAD",
            "COOL",       "SINGING",   "PARTY",     "NERVOUS",   "CUTE",
            "WHISPER",    "CALM",      "TIRED",     "SHY",       "CARING",
            "SHIVER"};
        Emotion em = kVocalTags[k].emotion;
        const char *en = ((int)em >= 0 && (int)em < EMOTION_COUNT)
                             ? kEmoNames[(int)em]
                             : "SPEAKING";
        KLOG_DEBUG("[FACE] tag=[%s] emotion=%s\n", tok, en);
        return em;
      }
    }
    i = j;
  }

  return EMOTION_SPEAKING;
}


void handleQuestion(const String &qIn) {
  s_lastTurnEndedWithQuestion = false;
  String q = cleanTranscribedQuestion(qIn);
  if (q.length() == 0) {
    Serial.println("[ROBOT] WARN: empty cleaned question, skipping LLM call");
    return;
  }
  uint32_t questionStartedAt = millis();
  lastUserInteractionAt = questionStartedAt;
  moodRecordInteractionDay();
  Serial.print("[ROBOT] Q: ");
  Serial.println(q);
  if (cancelRequest)
    return;

  // ============================================================
  // ZERO-LATENCY OFFLINE LOCAL INTENT FAST-PATH (<50ms)
  // Executes locally on ESP32 without touching cloud LLM
  // ============================================================
  String qCmd = q;
  qCmd.toLowerCase();
  qCmd.trim();
  auto isMultiPartInfoQuery = [](const String &s) -> bool {
    int qMarks = 0;
    for (size_t i = 0; i < s.length(); i++) {
      if (s[i] == '?') qMarks++;
    }
    bool hasConj =
        (qMarks >= 2) ||
        s.indexOf(" aur ") >= 0 || s.indexOf(" and ") >= 0 ||
        s.indexOf(" और ") >= 0 || s.indexOf(" तथा ") >= 0 ||
        s.indexOf(" also ") >= 0 || s.indexOf(" bhi bata") >= 0 ||
        s.indexOf(" भी बता") >= 0 || s.indexOf(" saath ") >= 0;
    if (!hasConj) return false;
    int topics = 0;
    if (s.indexOf("time") >= 0 || s.indexOf("samay") >= 0 ||
        s.indexOf("baje") >= 0 || s.indexOf("baja") >= 0 ||
        s.indexOf("clock") >= 0 || s.indexOf("टाइम") >= 0 ||
        s.indexOf("समय") >= 0 || s.indexOf("बजे") >= 0) topics++;
    if (s.indexOf("weather") >= 0 || s.indexOf("mausam") >= 0 ||
        s.indexOf("temperature") >= 0 || s.indexOf("temp") >= 0 ||
        s.indexOf("barish") >= 0 || s.indexOf("rain") >= 0 ||
        s.indexOf("मौसम") >= 0 || s.indexOf("वेदर") >= 0 ||
        s.indexOf("बारिश") >= 0 || s.indexOf("तापमान") >= 0) topics++;
    if (s.indexOf("aqi") >= 0 || s.indexOf("pollution") >= 0 ||
        s.indexOf("air quality") >= 0 || s.indexOf("hawa") >= 0 ||
        s.indexOf("एक्यूआई") >= 0 || s.indexOf("प्रदूषण") >= 0) topics++;
    if (s.indexOf("joke") >= 0 || s.indexOf("kahani") >= 0 ||
        s.indexOf("story") >= 0 || s.indexOf("चुटकुला") >= 0 ||
        s.indexOf("कहानी") >= 0 || s.indexOf("स्टोरी") >= 0 ||
        s.indexOf("festival") >= 0 || s.indexOf("tyohar") >= 0 ||
        s.indexOf("mood") >= 0 || s.indexOf("मूड") >= 0 ||
        s.indexOf("reminder") >= 0 || s.indexOf("रिमाइंडर") >= 0) topics++;
    return (topics >= 2) || (qMarks >= 2 && topics >= 1);
  };
  const bool multiPartInfo = isMultiPartInfoQuery(qCmd);
  if (multiPartInfo) {
    Serial.println("[CMD] Multi-part question detected -> routing to LLM for full answer");
  }
  if (handleReminderCommand(qCmd))
    return;
  if (handleMusicStreamCommand(qCmd))
    return;
  if (handleTimerCommand(qCmd))
    return;
  if (!multiPartInfo && handleTimeCommand(qCmd))
    return;
  if (handleVolumeCommand(qCmd))
    return;
  if (handleBrightnessCommand(qCmd))
    return;
  if (handleLightCommand(qCmd))
    return;
  if (handleSkinCommand(qCmd))
    return;
  if (handleSleepCommand(qCmd))
    return;
  if (!multiPartInfo && handleAqiCommand(qCmd))
    return;
  if (!multiPartInfo && handleWeatherCommand(qCmd))
    return;
  if (handleGameCommand(qCmd))
    return;
  if (!multiPartInfo && handleLocalInfoCommand(qCmd))
    return;
  setActiveMemoryQuery(qCmd);
  if (handlePersonalityCommand(qCmd))
    return;
  if (handleEmotionCommand(qCmd))
    return;
  if (handleHungerCommand(qCmd))
    return;
  if (handleNewTopicCommand(qCmd))
    return;

  setEmotion(EMOTION_THINKING);
  if (cancelRequest)
    return;
  lastTranscribedQuestion = q;
  lastLatLlmMs = 0;
  lastLatTtsMs = 0;
  lastLatTotalMs = 0;
  robotStateDesc = "Thinking...";
  const String &activeModel =
      (llmProvider == "gnani")
          ? String("evon-v3.5")
          : ((llmProvider == "openrouter")
                 ? openrouterModel
                 : (llmProvider == "groq" ? groqModel : llmModel));
  addTerminalLog("[LLM] Sending to " + activeModel + ": \"" + q + "\"");

#if LLM_STREAM_TTS
  streamSpk.reset(questionStartedAt);
  SentenceCallback streamCb = streamSentenceCallback;
#else
  // Single-core ESP32-C3: Complete LLM cleanly first so max heap (~75KB) is
  // available for TLS TTS and no simultaneous TLS collisions or socket stalling
  // occurs.
  SentenceCallback streamCb = nullptr;
#endif

  clearDeferredActionSound();
  // F64: reset per-turn action count so stale actions never look completed on empty LLM reply
  lastActionsExecuted = 0;
  String answer = askLLM(q, streamCb);
  if (lastLatLlmMs == 0) {
    lastLatLlmMs = millis() - questionStartedAt;
  }
#if LLM_STREAM_TTS
  streamSpk.streamActive.store(false, std::memory_order_release);
  finishStreamSpeakerTurn();
#endif
  if (cancelRequest) {
    ttsTurnStreamEnd();
    clearDeferredActionSound();
      return;
  }
  if (!answer.length()) {
#if LLM_STREAM_TTS
    if (!cancelRequest && streamSpk.pendingLength() > 0) {
      String finalBatch = streamSpk.takePending();
      if (finalBatch.length() > 0) {
        streamSpk.ttsInProgress.store(true, std::memory_order_release);
        bool anySegSpoken = false;
        bool ok = speakExpressiveSegments(finalBatch, false, nullptr,
                                          &anySegSpoken);
        streamSpk.ttsInProgress.store(false, std::memory_order_release);
        if (ok || anySegSpoken) {
          streamSpk.anySpoken.store(true, std::memory_order_release);
        }
      }
    }
    ttsTurnStreamEnd();
    if (streamSpk.anySpoken.load(std::memory_order_acquire)) {
      String partial = getTurnStreamAccumulated();
      if (partial.length() > 0) {
        lastLlmAnswer = partial;
      }
          robotStateDesc = "Ready";
      addTerminalLog("[ROBOT] Turn completed. Ready.");
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      emotionAutoReturnAt = 0;
      return;
    }
#else
    ttsTurnStreamEnd();
#endif
      if (lastActionsExecuted > 0) {
      if (!cancelRequest && !startRecording) {
        playDeferredActionSound();
      } else {
        clearDeferredActionSound();
      }
      robotStateDesc = "Ready";
      addTerminalLog("[ROBOT] Action completed.");
      // Preserve timed emotions triggered by [ACTION: emotion/sound ...]
      if (returnIdleAt == 0 && emotionAutoReturnAt == 0) {
        setEmotion(EMOTION_IDLE);
      }
      return;
    }
    robotStateDesc = "LLM Empty / Error";
    addTerminalLog("[LLM] Empty response or error received");
    Serial.println("[ROBOT] LLM empty");
    String llmErr = getLastLlmError();
    lastLlmAnswer = llmErr.length()
                        ? ("Error (" + llmErr + "). Check Wi-Fi, model, or API key.")
                        : String("Error: No response from AI. Please check Wi-Fi, model, or API key.");
    setEmotion(EMOTION_CONFUSED);
        Serial.println("[REPLAY] Skipped capture for apology/error speech");
    speakText("Sorry, abhi answer nahi de pa raha hoon. Ek baar firse poocho!");
    returnIdleAt = millis() + 2000;
    return;
  }

  Serial.print("[ROBOT] A: ");
  Serial.println(answer);
  String displayAns = stripAudioCues(stripRobotTags(answer));
  displayAns.trim();
  lastLlmAnswer = displayAns.length() ? displayAns : answer;
  addTerminalLog("[LLM] Answer: \"" + lastLlmAnswer + "\"");

  {
    uint32_t nowMs = millis();
    bool actionHeldEmotion =
        ((returnIdleAt != 0 && (int32_t)(returnIdleAt - nowMs) > 0) ||
         (emotionAutoReturnAt != 0 &&
          (int32_t)(emotionAutoReturnAt - nowMs) > 0)) &&
        currentEmotion != EMOTION_THINKING &&
        currentEmotion != EMOTION_LISTENING && currentEmotion != EMOTION_IDLE;
#if LLM_STREAM_TTS
    bool alreadySpoken = streamSpk.anySpoken.load(std::memory_order_acquire);
#else
    bool alreadySpoken = false;
#endif
    if (!actionHeldEmotion && !alreadySpoken) {
      if (psramFound() && !ttsIsTurnStreamOpen()) {
        ttsTurnStreamBegin();
      }
      Emotion vocalEmotion = detectVocalEmotion(answer);
      Emotion startEmo =
          (vocalEmotion != EMOTION_SPEAKING) ? vocalEmotion : EMOTION_SPEAKING;
      if (ttsIsTurnStreamOpen()) {
        // Keep THINKING face until pcmRingPlayerTask actually starts audio
        ttsQueueTurnEmotion(startEmo);
      } else {
        robotStateDesc = "Speaking...";
        setEmotion(startEmo);
      }
    } else {
      robotStateDesc = "Speaking...";
    }

    // F51/F63: Bedtime / sleep fallback using shared negation/question helper.
    // Polite trailing "na" ("so jao na") passes; bare "good night" is greeting only (no sleep).
    if (!pendingSleepAction) {
      String qLower = q;
      qLower.toLowerCase();
      String aLower = answer;
      aLower.toLowerCase();
      bool isQuestionOrNeg =
          hasNegationIntent(qLower) || isQuestionFormQuery(q, qLower) ||
          hasAny(qLower, {"ka matlab", "meaning of", "mat so", "so mat",
                          "don't sleep", "do not sleep", "nahi sona"});
      if (!isQuestionOrNeg &&
          (hasAny(qLower,
                  {"so jao", "sone jao", "sone chalo", "soja", "so ja",
                   "sleep mode", "go to sleep",
                   "सोने जाओ", "सोने जा", "सो जाओ", "सो जा", "सोने चलो"}) ||
           (hasAny(aLower, {"so raha hoon", "so ja", "sone ja"}) &&
            hasAny(qLower, {"so jao", "sleep", "sone", "सो"})))) {
        queuePendingSleepAction();
      }
    }

    if (cancelRequest) {
      clearPendingSleepAction();
      clearDeferredActionSound();
      ttsTurnStreamEnd();
          setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      return;
    }

#if LLM_STREAM_TTS
    // Allow LwIP to finalize and free the LLM TCP socket buffers before
    // starting TTS TLS (only needed when no PSRAM)
    if (!psramFound()) {
      yield();
      delay(40);
    }

    // 3. Final flush: after askLLM() returns in handleQuestion():
    if (!cancelRequest && streamSpk.pendingLength() > 0) {
      String finalBatch = streamSpk.takePending();
      if (finalBatch.length() > 0) {
        streamSpk.ttsInProgress.store(true, std::memory_order_release);
        bool anySegSpoken = false;
        bool ok = speakExpressiveSegments(finalBatch, false,
                                          nullptr, &anySegSpoken);
        streamSpk.ttsInProgress.store(false, std::memory_order_release);
        if (ok || anySegSpoken) {
          streamSpk.anySpoken.store(true, std::memory_order_release);
        }
      }
    }

    if (cancelRequest) {
      clearPendingSleepAction();
      ttsTurnStreamEnd();
      clearDeferredActionSound();
          return;
    }

    if (!streamSpk.anySpoken.load(std::memory_order_acquire) && !cancelRequest &&
        answer.length() > 0) {
      uint32_t ttsStartAt = millis();
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(answer, false, nullptr,
                                        &anySegSpoken);
      if ((ok || anySegSpoken) && lastLatTtsMs == 0) {
        lastLatTtsMs = millis() - ttsStartAt;
        // F84: non-double-counted total latency across stages
        lastLatTotalMs = lastLatRecMs + lastLatSttMs + lastLatLlmMs + lastLatTtsMs;
      }
      ttsTurnStreamEnd();
      if (cancelRequest) {
        clearPendingSleepAction();
        clearDeferredActionSound();
              return;
      }
      if (!ok && !anySegSpoken) {
        clearPendingSleepAction();
        clearDeferredActionSound();
              robotStateDesc = "TTS Failed";
        addTerminalLog("[TTS] Playback error or offline");
        Serial.println("[ROBOT] TTS failed");
        setEmotion(EMOTION_CONFUSED);
        returnIdleAt = millis() + 1500;
        return;
      }
    } else {
      ttsTurnStreamEnd();
    }
#else
    cancelRequest = false;
    bool anySegSpoken = false;
    bool ok = speakExpressiveSegments(answer, false, nullptr,
                                      &anySegSpoken);
    if (cancelRequest) {
      clearPendingSleepAction();
      clearDeferredActionSound();
          setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      return;
    }
    if (!ok && !anySegSpoken) {
      clearPendingSleepAction();
      clearDeferredActionSound();
          robotStateDesc = "TTS Failed";
      addTerminalLog("[TTS] Playback error or offline");
      Serial.println("[ROBOT] TTS failed");
      setEmotion(EMOTION_CONFUSED);
      returnIdleAt = millis() + 1500;
      return;
    }
#endif
      s_lastTurnEndedWithQuestion =
        !cancelRequest && !pendingSleepAction && !isLlmLongMode() &&
        lastLlmAnswer.length() <= 600 &&
        answerEndsWithQuestion(lastLlmAnswer);

    if (!pendingSleepAction && !cancelRequest && !startRecording) {
      playDeferredActionSound();
    } else if (pendingSleepAction || cancelRequest || startRecording) {
      clearDeferredActionSound();
    }

    // If sleep action is pending, trigger fall-asleep animation immediately
    // after speech ends!
    if (pendingSleepAction) {
      triggerPendingSleepAction();
      returnIdleAt = 0;
      emotionAutoReturnAt = 0;
      return;
    }

    // Turn completed: linger briefly if an expressive emotion was active, then
    // return to IDLE
    uint32_t endNow = millis();
    if (!actionHeldEmotion && currentEmotion != EMOTION_IDLE &&
        currentEmotion != EMOTION_SPEAKING && returnIdleAt == 0 &&
        emotionAutoReturnAt == 0) {
      returnIdleAt = endNow + 1200;
    } else if ((returnIdleAt == 0 || (int32_t)(endNow - returnIdleAt) >= 0) &&
               (emotionAutoReturnAt == 0 ||
                (int32_t)(endNow - emotionAutoReturnAt) >= 0)) {
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      emotionAutoReturnAt = 0;
    }
  }

  if (lastLlmAnswer.length() > 0) {
    kiwiLogKiwi(lastLlmAnswer);
  }
  kiwiLogTurnDone((uint32_t)(millis() - questionStartedAt));
  robotStateDesc = "Ready";
  addTerminalLog("[ROBOT] Turn completed. Ready.");
}
