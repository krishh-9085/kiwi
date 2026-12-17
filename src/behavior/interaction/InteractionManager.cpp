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
  setEmotion(EMOTION_PETTED);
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
    uint8_t rank;
    Emotion emotion;
  };
  static const VocalTagSpec kVocalTags[] = {
      // 1. Laughing / Amused
      {"laugh", 0, EMOTION_LAUGHING},       {"laughs", 0, EMOTION_LAUGHING},
      {"laughing", 0, EMOTION_LAUGHING},    {"chuckle", 0, EMOTION_LAUGHING},
      {"chuckles", 0, EMOTION_LAUGHING},    {"chuckling", 0, EMOTION_LAUGHING},
      {"giggle", 0, EMOTION_LAUGHING},      {"giggles", 0, EMOTION_LAUGHING},
      {"giggling", 0, EMOTION_LAUGHING},
      // 2. Crying / Sobbing
      {"crying", 1, EMOTION_CRYING},        {"cry", 1, EMOTION_CRYING},
      {"sob", 1, EMOTION_CRYING},           {"sobbing", 1, EMOTION_CRYING},
      {"crying loudly", 1, EMOTION_CRYING}, {"tears", 1, EMOTION_CRYING},
      // 3. Anger / Frustration
      {"angry", 2, EMOTION_ANGRY},          {"furious", 2, EMOTION_ANGRY},
      {"frustrated", 2, EMOTION_ANGRY},     {"annoyed", 2, EMOTION_ANGRY},
      {"mad", 2, EMOTION_ANGRY},
      // 4. Sadness
      {"sad", 3, EMOTION_SAD},              {"melancholic", 3, EMOTION_SAD},
      {"gloomy", 3, EMOTION_SAD},           {"heartbroken", 3, EMOTION_SAD},
      // 5. Excited
      {"excited", 4, EMOTION_EXCITED},      {"enthusiastic", 4, EMOTION_EXCITED},
      {"celebration", 4, EMOTION_EXCITED},  {"energetic", 4, EMOTION_EXCITED},
      // 6. Happy
      {"happy", 5, EMOTION_HAPPY},          {"delighted", 5, EMOTION_HAPPY},
      {"satisfied", 5, EMOTION_HAPPY},      {"cheerful", 5, EMOTION_HAPPY},
      {"joyful", 5, EMOTION_HAPPY},         {"glad", 5, EMOTION_HAPPY},
      // 7. Shocked / Surprised
      {"shocked", 6, EMOTION_SURPRISED},
      {"surprised", 7, EMOTION_SURPRISED},  {"amazed", 7, EMOTION_SURPRISED},
      {"astonished", 7, EMOTION_SURPRISED}, {"gasp", 7, EMOTION_SURPRISED},
      {"gasps", 7, EMOTION_SURPRISED},
      // 8. Scared
      {"scared", 8, EMOTION_SCARED},        {"fearful", 8, EMOTION_SCARED},
      {"terrified", 8, EMOTION_SCARED},     {"worried", 8, EMOTION_SCARED},
      {"frightened", 8, EMOTION_SCARED},
      // 9. Nervous
      {"nervous", 9, EMOTION_NERVOUS},      {"anxious", 9, EMOTION_NERVOUS},
      {"embarrassed", 9, EMOTION_NERVOUS},  {"hesitant", 9, EMOTION_NERVOUS},
      {"shy", 9, EMOTION_NERVOUS},
      // 10. Whispering / Soft
      {"whisper", 10, EMOTION_CUTE},        {"whispers", 10, EMOTION_CUTE},
      {"whispering", 10, EMOTION_CUTE},     {"soft", 10, EMOTION_CUTE},
      {"breathy", 10, EMOTION_CUTE},        {"gentle", 10, EMOTION_CUTE},
      // 11. Relieved / Calm / Sigh -> Happy smile
      {"calm", 11, EMOTION_HAPPY},          {"relieved", 11, EMOTION_HAPPY},
      {"peaceful", 11, EMOTION_HAPPY},      {"relaxed", 11, EMOTION_HAPPY},
      {"sigh", 11, EMOTION_HAPPY},          {"sighs", 11, EMOTION_HAPPY},
      {"sighing", 11, EMOTION_HAPPY},       {"groan", 11, EMOTION_HAPPY},
      {"groaning", 11, EMOTION_HAPPY},      {"pant", 11, EMOTION_HAPPY},
      {"panting", 11, EMOTION_HAPPY},
      // 12. Proud
      {"proud", 12, EMOTION_PROUD},         {"confident", 12, EMOTION_PROUD},
      {"assertive", 12, EMOTION_PROUD},
      // 13. Bored / Sleepy
      {"bored", 13, EMOTION_BORED},         {"tired", 13, EMOTION_BORED},
      {"exhausted", 13, EMOTION_BORED},     {"sleepy", 13, EMOTION_BORED},
      {"yawn", 13, EMOTION_BORED},
      // 14. Confused / Curious
      {"confused", 14, EMOTION_CONFUSED},   {"puzzled", 14, EMOTION_CONFUSED},
      {"curious", 15, EMOTION_CURIOUS},     {"inquisitive", 15, EMOTION_CURIOUS},
      // 15. Playful / Expressive
      {"wink", 16, EMOTION_WINK},           {"winking", 16, EMOTION_WINK},
      {"smug", 17, EMOTION_SMUG},           {"cool", 18, EMOTION_COOL},
      {"evil", 19, EMOTION_EVIL},           {"dizzy", 20, EMOTION_DIZZY},
      {"party", 21, EMOTION_PARTY},         {"hearts", 22, EMOTION_HEARTS},
      {"lovestruck", 22, EMOTION_HEARTS},   {"love", 22, EMOTION_HEARTS},
      {"cute", 23, EMOTION_CUTE},
  };

  const char *s = text.c_str();
  uint8_t bestRank = 255;
  Emotion bestEmotion = EMOTION_SPEAKING;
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
        // Restart cleanly at inner bracket without skipping it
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
    for (size_t k = 0; k < sizeof(kVocalTags) / sizeof(kVocalTags[0]); k++) {
      if (strcmp(tok, kVocalTags[k].tag) == 0) {
        if (kVocalTags[k].rank < bestRank) {
          bestRank = kVocalTags[k].rank;
          bestEmotion = kVocalTags[k].emotion;
          if (bestRank == 0)
            return bestEmotion;
        }
        break;
      }
    }
    i = j;
  }

  return bestEmotion;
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
  addTerminalLog("[LLM] Sending to " +
                 (llmProvider == "groq" ? groqModel : llmModel) + ": \"" + q +
                 "\"");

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
