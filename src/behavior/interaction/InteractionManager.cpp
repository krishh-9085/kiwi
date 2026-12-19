#include "behavior/interaction/InteractionManager.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/voice/CommandHandler.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "face/screens/BootWakeAnim.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/emotions/MoodState.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"

// ============================================================
// UI PUMP (Display + Touch + Tone Update)
// ============================================================
#include "behavior/interaction/InteractionSpeechFlow.h"

void pumpUiWithoutWeb() {
  powerNotifyActivity();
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
  pumpWeb();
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
    petMood = pm;
    petMoodT0 = now;
    flourishT0 = now;
    flourish = fl;
  }
  setEmotion((pm == PET_LOVE) ? EMOTION_CUTE : EMOTION_HAPPY);
  moodOnPet(1.0f + 0.25f * (float)(s_petStreak - 1));
  emotionAutoReturnAt = millis() + 3500;

  switch (pm) {
  case PET_LOVE:
    soundPetLove();
    break;
  case PET_GIGGLE:
    soundPetGiggle();
    break;
  case PET_SHY:
    soundPetShy();
    break;
  case PET_SPARKLE:
    soundPetSparkle();
    break;
  case PET_KISS:
    soundPetKiss();
    break;
  case PET_CUDDLE:
    soundPetCuddle();
    break;
  case PET_PLAYFUL:
    soundPetPlayful();
    break;
  case PET_SLEEPY:
    soundPetSleepy();
    break;
  case PET_PROUD:
    soundPetProud();
    break;
  case PET_SURPRISED:
  default:
    soundPetSparkle();
    break;
  }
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
  };

  const char *s = text.c_str();
  char tok[32];

  for (size_t i = 0; s[i] != '\0'; i++) {
    char open = s[i];
    if (open != '[' && open != '(')
      continue;
    char close = (open == '[') ? ']' : ')';
    size_t len = 0;
    size_t j = i + 1;
    bool closed = false;
    while (s[j] != '\0' && len < sizeof(tok) - 1) {
      char ch = s[j];
      if (ch == '[' || ch == '(') {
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
            "ERROR",      "PETTED",    "SURPRISED", "WINK",      "SMUG",
            "CURIOUS",    "BORED",     "LAUGHING",  "SCARED",    "SUSPICIOUS",
            "PROUD",      "DIZZY",     "EVIL",      "CRYING",    "HEARTS",
            "DEAD",       "COOL",      "SINGING",   "PARTY",     "NERVOUS",
            "CUTE",       "WHISPER",   "CALM",      "TIRED",     "SHY",
            "CARING"};
        Emotion em = kVocalTags[k].emotion;
        const char *en = ((int)em >= 0 && (int)em < EMOTION_COUNT)
                             ? kEmoNames[(int)em]
                             : "SPEAKING";
        Serial.printf("[FACE] tag=[%s] emotion=%s\n", tok, en);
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
  if (handleReminderCommand(qCmd))
    return;
  if (handleMusicStreamCommand(qCmd))
    return;
  if (handlePcControlCommand(qCmd))
    return;
  if (handleTimerCommand(qCmd))
    return;
  if (handleTimeCommand(qCmd))
    return;
  if (handleVolumeCommand(qCmd))
    return;
  if (handleLightCommand(qCmd))
    return;
  if (handleSkinCommand(qCmd))
    return;
  if (handleSleepCommand(qCmd))
    return;
  if (handleWeatherCommand(qCmd))
    return;
  if (handleEmailCommand(qCmd))
    return;
  if (handlePersonalityCommand(qCmd))
    return;
  if (handleEmotionCommand(qCmd))
    return;
  if (handleHungerCommand(qCmd))
    return;
  if (handleNewTopicCommand(qCmd))
    return;
  if (handleRepeatCommand(qCmd))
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
      (llmProvider == "openrouter")
          ? openrouterModel
          : (llmProvider == "groq" ? groqModel : llmModel);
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
  ttsReplayBeginTurn();
  String answer = askLLM(q, streamCb);
  if (lastLatLlmMs == 0) {
    lastLatLlmMs = millis() - questionStartedAt;
  }
#if LLM_STREAM_TTS
  streamSpk.streamActive = false;
  finishStreamSpeakerTurn();
#endif
  if (cancelRequest) {
    ttsTurnStreamEnd();
    clearDeferredActionSound();
    ttsReplayEndTurn();
    return;
  }
  if (!answer.length()) {
#if LLM_STREAM_TTS
    if (!cancelRequest && streamSpk.pending.length() > 0) {
      streamSpk.ttsInProgress = true;
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(streamSpk.pending, false, nullptr,
                                        &anySegSpoken);
      streamSpk.ttsInProgress = false;
      if (ok || anySegSpoken) {
        streamSpk.anySpoken = true;
      }
      streamSpk.pending = "";
    }
    ttsTurnStreamEnd();
    if (streamSpk.anySpoken) {
      String partial = getTurnStreamAccumulated();
      if (partial.length() > 0) {
        lastLlmAnswer = partial;
      }
      ttsReplayEndTurn();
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
    ttsReplayEndTurn();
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
    bool alreadySpoken = streamSpk.anySpoken;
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

    // Bedtime / sleep fallback: guard against questions & negations
    if (!pendingSleepAction) {
      String qLower = q;
      qLower.toLowerCase();
      String aLower = answer;
      aLower.toLowerCase();
      bool isQuestionOrNeg =
          (qLower.indexOf('?') >= 0) ||
          hasWord(qLower, {"what", "why", "how", "meaning", "matlab", "kya",
                           "kyu", "kyun", "dont", "don't", "not", "never",
                           "mat", "nahi", "na"}) ||
          hasAny(qLower, {"ka matlab", "meaning of", "mat so", "don't sleep",
                          "do not sleep", "nahi sona"});
      if (!isQuestionOrNeg &&
          (hasAny(qLower,
                  {"so jao", "sone jao", "sone chalo", "soja", "so ja",
                   "sleep mode", "go to sleep", "good night", "goodnight",
                   "shubh ratri", "सोने जाओ", "सोने जा", "सो जाओ", "सो जा",
                   "सोने चलो", "शुभ रात्रि", "गुड नाईट"}) ||
           ((hasAny(aLower,
                    {"शुभ रात्रि", "shubh ratri", "good night", "goodnight"}) ||
             hasAny(aLower, {"so raha hoon", "so ja", "sone ja"})) &&
            hasAny(qLower,
                   {"so", "sleep", "night", "sone", "सो", "रात", "नींद"})))) {
        queuePendingSleepAction();
      }
    }

    if (cancelRequest) {
      clearPendingSleepAction();
      clearDeferredActionSound();
      ttsTurnStreamEnd();
      ttsReplayEndTurn();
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
    if (!cancelRequest && streamSpk.pending.length() > 0) {
      streamSpk.ttsInProgress = true;
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(streamSpk.pending, actionHeldEmotion,
                                        nullptr, &anySegSpoken);
      streamSpk.ttsInProgress = false;
      if (ok || anySegSpoken) {
        streamSpk.anySpoken = true;
      }
      streamSpk.pending = "";
    }

    if (cancelRequest) {
      clearPendingSleepAction();
      ttsTurnStreamEnd();
      clearDeferredActionSound();
      ttsReplayEndTurn();
      return;
    }

    if (!streamSpk.anySpoken && !cancelRequest && answer.length() > 0) {
      uint32_t ttsStartAt = millis();
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(answer, actionHeldEmotion, nullptr,
                                        &anySegSpoken);
      if ((ok || anySegSpoken) && lastLatTtsMs == 0) {
        lastLatTtsMs = millis() - ttsStartAt;
        lastLatTotalMs = lastLatSttMs + (millis() - questionStartedAt);
      }
      ttsTurnStreamEnd();
      if (cancelRequest) {
        clearPendingSleepAction();
        clearDeferredActionSound();
        ttsReplayEndTurn();
        return;
      }
      if (!ok && !anySegSpoken) {
        clearPendingSleepAction();
        clearDeferredActionSound();
        ttsReplayEndTurn();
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
    bool ok = speakExpressiveSegments(answer, actionHeldEmotion, nullptr,
                                      &anySegSpoken);
    if (cancelRequest) {
      clearPendingSleepAction();
      clearDeferredActionSound();
      ttsReplayEndTurn();
      setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      return;
    }
    if (!ok && !anySegSpoken) {
      clearPendingSleepAction();
      clearDeferredActionSound();
      ttsReplayEndTurn();
      robotStateDesc = "TTS Failed";
      addTerminalLog("[TTS] Playback error or offline");
      Serial.println("[ROBOT] TTS failed");
      setEmotion(EMOTION_CONFUSED);
      returnIdleAt = millis() + 1500;
      return;
    }
#endif
    ttsReplayEndTurn();
    s_lastTurnEndedWithQuestion =
        !cancelRequest && !pendingSleepAction &&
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

  robotStateDesc = "Ready";
  addTerminalLog("[ROBOT] Turn completed. Ready.");
}
