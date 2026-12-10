#include "behavior/InteractionManager.h"
#include "ai/AiService.h"
#include "ai/AiTextTools.h"
#include "commands/ActionExecutor.h"
#include "commands/CommandHandler.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "face/BootWakeAnim.h"
#include "face/FaceEngine.h"
#include "face/FaceExpressions.h"
#include "hardware/AudioEngine.h"
#include "hardware/RgbLed.h"
#include "hardware/TouchController.h"
#include "power/PowerManager.h"
#include "web/WebPortal.h"

// ============================================================
// UI PUMP (Display + Touch + Tone Update)
// ============================================================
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
      if (ch >= 'A' && ch <= 'Z')
        ch = (char)(ch - 'A' + 'a');
      tok[len++] = ch;
      j++;
    }
    if (!closed || len == 0)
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

static bool isFishVocalTag(const String &tagLower) {
  static const char *const kFishTags[] = {
      "laugh",     "laughs",  "laughing", "chuckle",  "chuckles",   "chuckling",
      "giggle",    "giggles", "giggling", "sob",      "sobbing",    "angry",
      "sad",       "excited", "curious",  "shy",      "proud",      "surprised",
      "scared",    "cute",    "whisper",  "whispers", "whispering", "sigh",
      "sighs",     "sighing", "gasp",     "gasps",    "calm",       "nervous",
      "confident", "worried", "soft",     "breathy",  "delighted",  "satisfied",
      nullptr};
  for (int i = 0; kFishTags[i] != nullptr; i++) {
    if (tagLower == kFishTags[i])
      return true;
  }
  return false;
}

static Emotion inferFallbackTextEmotion(const String &plainText) {
  String low = stripAudioCues(plainText);
  low.trim();
  low.toLowerCase();
  if (!low.length())
    return EMOTION_SPEAKING;

  String padded = " " + low + " ";
  if (low.indexOf("haha") >= 0 || low.indexOf("hehe") >= 0 ||
      low.indexOf("hihi") >= 0 || padded.indexOf(" lol ") >= 0 ||
      padded.indexOf(" lol!") >= 0 || padded.indexOf(" rofl ") >= 0 ||
      padded.indexOf(" lmao ") >= 0) {
    return EMOTION_LAUGHING;
  }
  if (low.indexOf('?') >= 0) {
    return EMOTION_CURIOUS;
  }
  if (low.indexOf("!!") >= 0 || padded.indexOf(" wow") >= 0 ||
      padded.indexOf(" whoa") >= 0 || padded.indexOf(" omg") >= 0 ||
      low.indexOf("kya baat") >= 0 || low.indexOf("bawal") >= 0) {
    return EMOTION_EXCITED;
  }
  if (low.indexOf('!') >= 0) {
    return EMOTION_HAPPY;
  }
  return EMOTION_SPEAKING;
}

static bool speakExpressiveSegments(const String &rawText,
                                    bool holdFaceEmotion = false,
                                    String *unspokenOut = nullptr,
                                    bool *anySpokenOut = nullptr,
                                    bool alreadyPreCleaned = false) {
  if (unspokenOut)
    *unspokenOut = "";
  if (anySpokenOut)
    *anySpokenOut = false;

  String clean = stripRobotTags(rawText);
  clean.trim();
  if (!clean.length())
    return false;

  struct ExpressiveSegment {
    Emotion emo = EMOTION_SPEAKING;
    bool explicitTag = false;
    String fishPrefix = "";
    String rawTagToken = "";
    String text = "";
  };

  static constexpr int kMaxSegments = 12;
  ExpressiveSegment segs[kMaxSegments];
  int segCount = 0;

  bool useFish = (ttsProvider == "fish" || ttsProvider == "fishaudio");
  Emotion activeEmo = EMOTION_SPEAKING;
  bool activeExplicit = false;
  String pendingFishPrefix = "";
  String pendingTagToken = "";
  bool pendingTagNeedsText = false;

  auto pushTextChunk = [&](const String &chunkRaw) {
    String chunk = chunkRaw;
    chunk.trim();
    if (!chunk.length())
      return;
    if (segCount == 0 || pendingTagNeedsText ||
        segs[segCount - 1].emo != activeEmo ||
        segs[segCount - 1].explicitTag != activeExplicit) {
      if (segCount < kMaxSegments) {
        segs[segCount].emo = activeEmo;
        segs[segCount].explicitTag = activeExplicit;
        segs[segCount].fishPrefix = pendingFishPrefix;
        segs[segCount].rawTagToken = pendingTagToken;
        segs[segCount].text = chunk;
        segCount++;
      } else {
        if (pendingFishPrefix.length() > 0)
          segs[segCount - 1].text += " " + pendingFishPrefix;
        segs[segCount - 1].text += " " + chunk;
      }
      pendingFishPrefix = "";
      pendingTagNeedsText = false;
    } else {
      segs[segCount - 1].text += " " + chunk;
    }
  };

  int pos = 0;
  const int len = (int)clean.length();
  while (pos < len) {
    int b1 = clean.indexOf('[', pos);
    if (b1 < 0) {
      pushTextChunk(clean.substring(pos));
      break;
    }
    if (b1 > pos) {
      pushTextChunk(clean.substring(pos, b1));
    }
    int b2 = clean.indexOf(']', b1);
    if (b2 < 0) {
      pushTextChunk(clean.substring(b1));
      break;
    }

    String rawTag = clean.substring(b1 + 1, b2);
    rawTag.trim();
    String lowerTag = rawTag;
    lowerTag.toLowerCase();
    Emotion tagEmo = detectVocalEmotion("[" + lowerTag + "]");

    if (tagEmo == EMOTION_SPEAKING) {
      // Non-emotion literal bracket: keep inside current spoken segment
      pushTextChunk(clean.substring(b1, b2 + 1));
      pos = b2 + 1;
      continue;
    }

    activeEmo = tagEmo;
    activeExplicit = true;
    pendingTagToken = "[" + lowerTag + "] ";
    pendingFishPrefix =
        (useFish && isFishVocalTag(lowerTag)) ? pendingTagToken : "";
    pendingTagNeedsText = true;
    pos = b2 + 1;
  }

  // Handle legacy trailing tag (e.g. "Wah mazaa aa gaya! [happy]")
  if (pendingTagNeedsText && segCount > 0 && !segs[segCount - 1].explicitTag) {
    segs[segCount - 1].emo = activeEmo;
    segs[segCount - 1].explicitTag = true;
    segs[segCount - 1].rawTagToken = pendingTagToken;
    if (pendingFishPrefix.length() > 0 &&
        !segs[segCount - 1].fishPrefix.length()) {
      segs[segCount - 1].fishPrefix = pendingFishPrefix;
    }
  }

  if (segCount == 0)
    return false;

  // Resolve untagged segments using lightweight punctuation/laughter cues
  for (int i = 0; i < segCount; i++) {
    if (segs[i].emo == EMOTION_SPEAKING) {
      segs[i].emo = inferFallbackTextEmotion(segs[i].text);
    }
  }

  // Merge consecutive segments to avoid multi-second TLS handshake pauses
  // between comma clauses or short sentences:
  // - On Fish Audio, inline vocal cues work inside one continuous request.
  // - On Sarvam / other TTS, batch short/medium adjacent clauses together.
  int mergedCount = 0;
  for (int i = 0; i < segCount; i++) {
    String spokenCheck = stripAudioCues(segs[i].text);
    spokenCheck.trim();
    if (!spokenCheck.length())
      continue;

    bool canMerge = false;
    if (mergedCount > 0) {
      size_t combinedLen = segs[mergedCount - 1].text.length() + 1 +
                           segs[i].fishPrefix.length() + segs[i].text.length();
      if (useFish) {
        canMerge = (combinedLen <= 450);
      } else {
        int maxSarvamMerge = psramFound() ? 650 : 280;
        canMerge = (segs[i].emo == segs[mergedCount - 1].emo) ||
                   (combinedLen <= maxSarvamMerge);
      }
    }

    if (canMerge) {
      segs[mergedCount - 1].text += " ";
      if (segs[i].fishPrefix.length() > 0)
        segs[mergedCount - 1].text += segs[i].fishPrefix;
      segs[mergedCount - 1].text += segs[i].text;
      if ((segs[mergedCount - 1].emo == EMOTION_SPEAKING ||
           segs[mergedCount - 1].emo == EMOTION_IDLE) &&
          segs[i].emo != EMOTION_SPEAKING && segs[i].emo != EMOTION_IDLE) {
        segs[mergedCount - 1].emo = segs[i].emo;
      }
    } else {
      if (mergedCount != i) {
        segs[mergedCount] = segs[i];
      }
      if (segs[mergedCount].fishPrefix.length() > 0) {
        segs[mergedCount].text =
            segs[mergedCount].fishPrefix + segs[mergedCount].text;
        segs[mergedCount].fishPrefix = "";
      }
      mergedCount++;
    }
  }

  if (mergedCount == 0)
    return false;

  bool anyOk = false;
  for (int i = 0; i < mergedCount; i++) {
    if (cancelRequest)
      break;
    if (!holdFaceEmotion) {
      setEmotion(segs[i].emo);
    }
    bool segClean = alreadyPreCleaned && !useFish &&
                    (segs[i].text.indexOf('[') < 0) &&
                    (segs[i].text.indexOf('(') < 0);
    bool ok = speakText(segs[i].text, segClean);
    if (cancelRequest) {
      if (anySpokenOut)
        *anySpokenOut = anyOk;
      return anyOk;
    }
    if (!ok) {
      if (unspokenOut) {
        String rem;
        for (int j = i; j < mergedCount; j++) {
          if (rem.length() > 0)
            rem += " ";
          if (!useFish && segs[j].rawTagToken.length() > 0)
            rem += segs[j].rawTagToken;
          rem += segs[j].text;
        }
        *unspokenOut = rem;
      }
      if (anySpokenOut)
        *anySpokenOut = anyOk;
      return false;
    }
    anyOk = true;
  }
  if (anySpokenOut)
    *anySpokenOut = anyOk;
  return anyOk;
}

#if LLM_STREAM_TTS
struct StreamSpeakerState {
  static constexpr size_t kMaxPendingBytes = 4096;

  bool firstSpoken = false;
  bool ttsFailed = false;
  bool streamActive = false;
  String pending = "";
  uint32_t questionStartedAt = 0;
  bool anySpoken = false;
  bool heapDecided = false;
  bool heapOk = false;
  bool ttsInProgress = false;

  void reset(uint32_t startedAt) {
    firstSpoken = false;
    ttsFailed = false;
    streamActive = true;
    pending = "";
    questionStartedAt = startedAt;
    anySpoken = false;
    heapDecided = false;
    heapOk = false;
    ttsInProgress = false;
  }

  void appendPending(const String &s) {
    if (s.length() == 0)
      return;
    size_t curLen = pending.length();
    size_t sep = (curLen > 0) ? 1 : 0;
    if (curLen + sep >= kMaxPendingBytes)
      return;
    size_t avail = kMaxPendingBytes - curLen - sep;
    if (s.length() > avail) {
      while (avail > 0 && (((uint8_t)s[avail] & 0xC0) == 0x80)) {
        avail--;
      }
      if (avail == 0)
        return;
    }
    if (sep)
      pending += " ";
    pending += (s.length() <= avail) ? s : s.substring(0, avail);
  }
};

static StreamSpeakerState streamSpk;

static void streamSentenceCallback(const String &sentence, bool isFinal) {
  // a. If cancelRequest is true -> clear pending, return.
  if (cancelRequest) {
    streamSpk.pending = "";
    return;
  }

  // b. If sentence is empty -> return.
  if (sentence.length() == 0) {
    return;
  }

  // When isFinal arrives, LLM stream is finishing right now.
  // On PSRAM with dual-TLS support, if first sentence hasn't spoken yet (e.g.
  // 1-sentence answer), speak it immediately without waiting for LLM connection
  // teardown!
  if (isFinal) {
    if (psramFound() && !streamSpk.firstSpoken) {
      streamSpk.appendPending(sentence);
      robotStateDesc = "Speaking...";
      Serial.printf(
          "[LATENCY] question->first_audio=%lu ms (PSRAM 1-turn direct)\n",
          (unsigned long)(millis() - streamSpk.questionStartedAt));
      streamSpk.firstSpoken = true;
      streamSpk.ttsInProgress = true;
      String remaining;
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(streamSpk.pending, false, &remaining,
                                        &anySegSpoken, true);
      streamSpk.ttsInProgress = false;
      if (anySegSpoken) {
        streamSpk.anySpoken = true;
      }
      if (ok) {
        streamSpk.pending = "";
      } else {
        streamSpk.ttsFailed = true;
        streamSpk.pending = remaining;
      }
      return;
    }

    streamSpk.appendPending(sentence);
    return;
  }

  // c. Decide heap mode ONCE per question at the first sentence:
  //      heapOk = ESP.getMaxAllocHeap() >= STREAM_TTS_MIN_MAX_ALLOC (or PSRAM
  //      available)
  //    Log: "[STREAM] maxAlloc=%u psram=%u heapOk=%d" and, at first audio,
  //    "[LATENCY] question->first_audio=%lu ms".
  if (!streamSpk.heapDecided) {
    uint32_t maxAlloc = ESP.getMaxAllocHeap();
    streamSpk.heapOk = psramFound() ? (ESP.getFreePsram() >= 65536)
                                    : (maxAlloc >= STREAM_TTS_MIN_MAX_ALLOC);
    streamSpk.heapDecided = true;
    Serial.printf("[STREAM] maxAlloc=%u psram=%u heapOk=%d\n",
                  (unsigned)maxAlloc, (unsigned)ESP.getFreePsram(),
                  streamSpk.heapOk ? 1 : 0);
  }

  // d. If heapOk == false -> just append to pending (no TTS during stream).
  if (!streamSpk.heapOk) {
    streamSpk.appendPending(sentence);
    return;
  }

  // f. Never call speakText while another speakText is in progress.
  if (streamSpk.ttsInProgress) {
    streamSpk.appendPending(sentence);
    return;
  }

  // e. If heapOk == true:
  //      - First sentence (firstSpoken == false): call speakText(sentence)
  //        immediately if contiguous heap is safe. Set firstSpoken = true. If
  //        it returns false, set ttsFailed = true and append the sentence to
  //        pending.
  if (!streamSpk.firstSpoken) {
    // Contiguous heap protection: Ensure at least STREAM_TTS_MIN_MAX_ALLOC
    // contiguous bytes before dual-TLS (when no PSRAM)
    if (!psramFound() && ESP.getMaxAllocHeap() < STREAM_TTS_MIN_MAX_ALLOC) {
      Serial.printf("[STREAM] Contiguous heap low for first sentence (%u < "
                    "%u). Deferring.\n",
                    (unsigned)ESP.getMaxAllocHeap(),
                    (unsigned)STREAM_TTS_MIN_MAX_ALLOC);
      streamSpk.appendPending(sentence);
      return;
    }

    robotStateDesc = "Speaking...";

    Serial.printf(
        "[LATENCY] question->first_audio=%lu ms (PSRAM dual-TLS parallel)\n",
        (unsigned long)(millis() - streamSpk.questionStartedAt));

    streamSpk.firstSpoken = true;
    streamSpk.ttsInProgress = true;
    String remaining;
    bool anySegSpoken = false;
    bool ok =
        speakExpressiveSegments(sentence, false, &remaining, &anySegSpoken, true);
    streamSpk.ttsInProgress = false;

    if (anySegSpoken) {
      streamSpk.anySpoken = true;
    }
    if (!ok) {
      streamSpk.ttsFailed = true;
      String appendRem = remaining.length() > 0 ? remaining : sentence;
      streamSpk.appendPending(appendRem);
    }
    return;
  }

  //      - Later sentences: append to pending and batch larger multi-sentence
  //        chunks to prevent multi-second gaps between sentences.
  streamSpk.appendPending(sentence);

  size_t flushThreshold = psramFound() ? 220 : 160;
  if (!streamSpk.ttsFailed && streamSpk.pending.length() >= flushThreshold) {
    if (cancelRequest) {
      streamSpk.pending = "";
      return;
    }
    // Contiguous heap protection: Check heap before initiating secondary TLS
    // handshake
    if (!psramFound() && ESP.getMaxAllocHeap() < STREAM_TTS_MIN_MAX_ALLOC) {
      Serial.printf("[STREAM] Dual-TLS heap tight (maxAlloc=%u < %u). "
                    "Deferring to final flush.\n",
                    (unsigned)ESP.getMaxAllocHeap(),
                    (unsigned)STREAM_TTS_MIN_MAX_ALLOC);
      return;
    }
    streamSpk.ttsInProgress = true;
    String remaining;
    bool anySegSpoken = false;
    bool ok = speakExpressiveSegments(streamSpk.pending, false, &remaining,
                                      &anySegSpoken, true);
    streamSpk.ttsInProgress = false;

    if (anySegSpoken) {
      streamSpk.anySpoken = true;
    }
    if (ok) {
      streamSpk.pending = "";
    } else {
      streamSpk.ttsFailed = true;
      streamSpk.pending = remaining;
    }
  }
}
#endif

void handleQuestion(const String &qIn) {
  String q = cleanTranscribedQuestion(qIn);
  uint32_t questionStartedAt = millis();
  lastUserInteractionAt = questionStartedAt;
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
#if LLM_STREAM_TTS
  streamSpk.streamActive = false;
#endif
  if (cancelRequest) {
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
    if (streamSpk.anySpoken) {
      ttsReplayEndTurn();
      robotStateDesc = "Ready";
      addTerminalLog("[ROBOT] Turn completed. Ready.");
      setEmotion(EMOTION_IDLE);
      returnIdleAt = 0;
      emotionAutoReturnAt = 0;
      return;
    }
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
    lastLlmAnswer =
        "Error: No response from AI. Please check Wi-Fi, model, or API key.";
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

  robotStateDesc = "Speaking...";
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
      Emotion vocalEmotion = detectVocalEmotion(answer);
      if (vocalEmotion != EMOTION_SPEAKING) {
        setEmotion(vocalEmotion);
      } else {
        setEmotion(EMOTION_SPEAKING);
      }
    }

    // Bedtime / sleep fallback: If user asked to sleep or answer says good
    // night / shubh ratri, queue sleep action so Kiwi falls asleep as soon as
    // speaking completes!
    if (!pendingSleepAction) {
      String qLower = q;
      qLower.toLowerCase();
      String aLower = answer;
      aLower.toLowerCase();
      if (hasAny(qLower,
                 {"so jao", "sone jao", "sone chalo", "soja", "so ja",
                  "sleep mode", "go to sleep", "good night", "goodnight",
                  "shubh ratri", "सोने जाओ", "सोने जा", "सो जाओ", "सो जा",
                  "सोने चलो", "शुभ रात्रि", "गुड नाईट"}) ||
          ((hasAny(aLower,
                   {"शुभ रात्रि", "shubh ratri", "good night", "goodnight"}) ||
            hasAny(aLower, {"so raha hoon", "so ja", "sone ja"})) &&
           hasAny(qLower,
                  {"so", "sleep", "night", "sone", "सो", "रात", "नींद"}))) {
        pendingSleepAction = true;
      }
    }

    if (cancelRequest) {
      ttsReplayEndTurn();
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
    //    - If cancelRequest -> do nothing more for speech.
    //    - If pending is non-empty and !cancelRequest -> speakText(pending)
    //    once.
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
      clearDeferredActionSound();
      ttsReplayEndTurn();
      return;
    }

    //    - Do NOT speakText(answer) again if anything was already spoken
    //      (anySpoken == true). Only fall back to speaking the whole answer if
    //      nothing was spoken at all and answer is non-empty (keeps the old
    //      path).
    if (!streamSpk.anySpoken && !cancelRequest && answer.length() > 0) {
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(answer, actionHeldEmotion, nullptr,
                                        &anySegSpoken);
      if (cancelRequest) {
        clearDeferredActionSound();
        ttsReplayEndTurn();
        return;
      }
      if (!ok && !anySegSpoken) {
        clearDeferredActionSound();
        ttsReplayEndTurn();
        robotStateDesc = "TTS Failed";
        addTerminalLog("[TTS] Playback error or offline");
        Serial.println("[ROBOT] TTS failed");
        setEmotion(EMOTION_CONFUSED);
        returnIdleAt = millis() + 1500;
        return;
      }
    }
#else
    cancelRequest = false;
    bool anySegSpoken = false;
    bool ok = speakExpressiveSegments(answer, actionHeldEmotion, nullptr,
                                      &anySegSpoken);
    if (cancelRequest) {
      clearDeferredActionSound();
      ttsReplayEndTurn();
      return;
    }
    if (!ok && !anySegSpoken) {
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
