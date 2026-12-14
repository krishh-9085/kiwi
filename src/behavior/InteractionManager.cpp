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
#include "face/MoodState.h"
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
  if (low.indexOf('?') >= 0 || padded.indexOf(" kya ") >= 0 ||
      padded.indexOf(" kaise ") >= 0 || padded.indexOf(" kyun ") >= 0) {
    return EMOTION_CURIOUS;
  }
  if (padded.indexOf(" sorry ") >= 0 || padded.indexOf(" sorry,") >= 0 ||
      padded.indexOf(" maaf ") >= 0 || padded.indexOf(" afsos ") >= 0 ||
      padded.indexOf(" sad ") >= 0 || padded.indexOf(" dukh ") >= 0) {
    return EMOTION_SAD;
  }
  if (low.indexOf("!!") >= 0 || padded.indexOf(" wow") >= 0 ||
      padded.indexOf(" whoa") >= 0 || padded.indexOf(" omg") >= 0 ||
      low.indexOf("kya baat") >= 0 || low.indexOf("bawal") >= 0 ||
      padded.indexOf(" mazaa ") >= 0 || padded.indexOf(" kamaal ") >= 0 ||
      padded.indexOf(" zabardast") >= 0 || padded.indexOf(" awesome") >= 0 ||
      padded.indexOf(" amazing") >= 0) {
    return EMOTION_EXCITED;
  }
  if (padded.indexOf(" love ") >= 0 || padded.indexOf(" pyaar ") >= 0 ||
      padded.indexOf(" cute ") >= 0 || padded.indexOf(" aww") >= 0 ||
      padded.indexOf(" sweet ") >= 0) {
    return EMOTION_CUTE;
  }
  if (low.indexOf('!') >= 0 || padded.indexOf(" thanks") >= 0 ||
      padded.indexOf(" thank you") >= 0 || padded.indexOf(" shukriya") >= 0 ||
      padded.indexOf(" welcome") >= 0 || padded.indexOf(" badhiya") >= 0) {
    return EMOTION_HAPPY;
  }
  return EMOTION_SPEAKING;
}

static int buildMergedTimelineCues(const String &mergedText,
                                   const TtsTimelineCue *rawCues, int rawCount,
                                   TtsTimelineCue *outCues, int maxOut) {
  if (!outCues || maxOut <= 0) return 0;
  const size_t totalLen = mergedText.length();
  if (totalLen < 24) return 0;

  // Prefer explicit/segment cues recorded during merging; if only 1 segment exists,
  // also inspect sentence boundaries inside mergedText for punctuation/word shifts.
  TtsTimelineCue candidates[8];
  int candCount = 0;
  if (rawCues && rawCount > 1) {
    for (int i = 0; i < rawCount && candCount < 8; i++) {
      candidates[candCount++] = rawCues[i];
    }
  } else {
    size_t sentStart = 0;
    for (size_t idx = 0; idx < totalLen && candCount < 8; idx++) {
      char c = mergedText[idx];
      bool isBoundary = (c == '.' || c == '!' || c == '?');
      if (!isBoundary && idx + 2 < totalLen &&
          (uint8_t)mergedText[idx] == 0xE0 &&
          (uint8_t)mergedText[idx + 1] == 0xA5 &&
          (uint8_t)mergedText[idx + 2] == 0xA4) {
        idx += 2;
        isBoundary = true;
      }
      if (isBoundary || idx + 1 == totalLen) {
        if (idx >= sentStart) {
          String sub = mergedText.substring(sentStart, idx + 1);
          Emotion subEmo = inferFallbackTextEmotion(sub);
          if (subEmo == EMOTION_SPEAKING && rawCount == 1) {
            subEmo = rawCues[0].emo;
          }
          float frac = (float)sentStart / (float)totalLen;
          candidates[candCount++] = {frac, subEmo};
        }
        sentStart = idx + 1;
        while (sentStart < totalLen && mergedText[sentStart] == ' ') {
          sentStart++;
        }
      }
    }
  }

  int outCount = 0;
  float lastFrac = -1.0f;
  Emotion lastEmo = EMOTION_SPEAKING;
  for (int i = 0; i < candCount && outCount < maxOut; i++) {
    if (candidates[i].progress01 <= 0.04f) {
      lastEmo = candidates[i].emo;
      lastFrac = 0.0f;
      continue;
    }
    if (candidates[i].emo != lastEmo &&
        (candidates[i].progress01 - lastFrac) >= 0.28f &&
        candidates[i].progress01 <= 0.88f) {
      outCues[outCount++] = candidates[i];
      if (outCount >= 3) break;
      lastEmo = candidates[i].emo;
      lastFrac = candidates[i].progress01;
    }
  }
  return outCount;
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

  struct MergedSubCue {
    uint16_t charOff;
    uint8_t emo;
  };
  struct SegmentTimeline {
    MergedSubCue cues[8];
    uint8_t count;
  };
  static SegmentTimeline s_timelines[kMaxSegments];
  memset(s_timelines, 0, sizeof(s_timelines));

  // Merge consecutive segments to avoid multi-second TLS handshake pauses
  // between comma clauses or short sentences:
  // - On Fish Audio, inline vocal cues work inside one continuous request.
  // - On Sarvam / Gemini / other TTS, batch adjacent clauses and keep a
  //   character-offset emotion timeline to switch faces mid-audio seamlessly.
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
      int mIdx = mergedCount - 1;
      size_t appendOff = segs[mIdx].text.length() + 1;
      segs[mIdx].text += " ";
      if (segs[i].fishPrefix.length() > 0)
        segs[mIdx].text += segs[i].fishPrefix;
      segs[mIdx].text += segs[i].text;
      if (s_timelines[mIdx].count < 8) {
        uint16_t safeOff = (appendOff > 65535U) ? 65535U : (uint16_t)appendOff;
        s_timelines[mIdx].cues[s_timelines[mIdx].count++] = {
            safeOff, (uint8_t)segs[i].emo};
      }
      if ((segs[mIdx].emo == EMOTION_SPEAKING || segs[mIdx].emo == EMOTION_IDLE) &&
          segs[i].emo != EMOTION_SPEAKING && segs[i].emo != EMOTION_IDLE) {
        segs[mIdx].emo = segs[i].emo;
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
      s_timelines[mergedCount].cues[0] = {0, (uint8_t)segs[mergedCount].emo};
      s_timelines[mergedCount].count = 1;
      mergedCount++;
    }
  }

  if (mergedCount == 0)
    return false;

  const bool turnStream = ttsIsTurnStreamOpen();
  bool anyOk = false;
  for (int i = 0; i < mergedCount; i++) {
    if (cancelRequest)
      break;
    if (!holdFaceEmotion) {
      if (turnStream) {
        ttsQueueTurnEmotion(segs[i].emo);
      } else {
        setEmotion(segs[i].emo);
      }
      static TtsTimelineCue s_rawFrac[8];
      static TtsTimelineCue s_schedCues[8];
      size_t mLen = segs[i].text.length();
      for (int k = 0; k < s_timelines[i].count; k++) {
        float f = (mLen > 0)
                      ? ((float)s_timelines[i].cues[k].charOff / (float)mLen)
                      : 0.0f;
        s_rawFrac[k] = {f, (Emotion)s_timelines[i].cues[k].emo};
      }
      int schedCount = buildMergedTimelineCues(
          segs[i].text, s_rawFrac, s_timelines[i].count, s_schedCues, 8);
      ttsSetPendingTimelineCues(s_schedCues, schedCount);
    } else {
      ttsSetPendingTimelineCues(nullptr, 0);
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

  // Decide heap mode ONCE per question at the first sentence:
  if (!streamSpk.heapDecided) {
    uint32_t maxAlloc = ESP.getMaxAllocHeap();
    streamSpk.heapOk = psramFound() ? (ESP.getFreePsram() >= 65536)
                                    : (maxAlloc >= STREAM_TTS_MIN_MAX_ALLOC);
    streamSpk.heapDecided = true;
    Serial.printf("[STREAM] maxAlloc=%u psram=%u heapOk=%d\n",
                  (unsigned)maxAlloc, (unsigned)ESP.getFreePsram(),
                  streamSpk.heapOk ? 1 : 0);
  }

  if (!streamSpk.heapOk) {
    streamSpk.appendPending(sentence);
    return;
  }

  // Never start overlapping TTS while another fetch is actively encoding
  if (streamSpk.ttsInProgress) {
    streamSpk.appendPending(sentence);
    return;
  }

  // On Gemini TTS (generative LLM-TTS), accumulate the complete LLM reply
  // before opening Gemini TTS SSE so the LLM TCP stream never stalls mid-answer
  // and the entire reply speaks in one steady, uninterrupted voice.
  const bool isGeminiTts = (ttsProvider == "gemini" || ttsProvider == "google");
  if (isGeminiTts) {
    streamSpk.appendPending(sentence);
    return;
  }

  // First sentence (whether mid-stream OR single-sentence isFinal): start
  // overlapped PSRAM turn audio ring immediately without blocking on playback!
  if (!streamSpk.firstSpoken) {
    if (!psramFound() && ESP.getMaxAllocHeap() < STREAM_TTS_MIN_MAX_ALLOC) {
      Serial.printf("[STREAM] Contiguous heap low for first sentence (%u < "
                    "%u). Deferring.\n",
                    (unsigned)ESP.getMaxAllocHeap(),
                    (unsigned)STREAM_TTS_MIN_MAX_ALLOC);
      streamSpk.appendPending(sentence);
      return;
    }

    const bool usePendingForFirst =
        isFinal || (isGeminiTts && streamSpk.pending.length() > 0);
    if (usePendingForFirst) {
      streamSpk.appendPending(sentence);
    }
    const String &firstText = usePendingForFirst ? streamSpk.pending : sentence;

    robotStateDesc = "Speaking...";
    Serial.printf(
        "[LATENCY] question->first_audio=%lu ms (PSRAM overlapped stream)\n",
        (unsigned long)(millis() - streamSpk.questionStartedAt));

    if (lastLatLlmMs == 0) {
      lastLatLlmMs = millis() - streamSpk.questionStartedAt;
    }
    uint32_t ttsStartAt = millis();
    if (psramFound() && !ttsIsTurnStreamOpen()) {
      ttsTurnStreamBegin();
    }

    streamSpk.firstSpoken = true;
    streamSpk.ttsInProgress = true;
    String remaining;
    bool anySegSpoken = false;
    bool ok =
        speakExpressiveSegments(firstText, false, &remaining, &anySegSpoken, true);
    streamSpk.ttsInProgress = false;
    if ((ok || anySegSpoken) && lastLatTtsMs == 0) {
      lastLatTtsMs = millis() - ttsStartAt;
      lastLatTotalMs = lastLatSttMs + (millis() - streamSpk.questionStartedAt);
    }

    if (anySegSpoken) {
      streamSpk.anySpoken = true;
    }
    if (ok) {
      if (usePendingForFirst) {
        streamSpk.pending = "";
      }
    } else {
      streamSpk.ttsFailed = true;
      if (!anySegSpoken && ttsIsTurnStreamOpen()) {
        ttsTurnStreamEnd();
      }
      if (!usePendingForFirst) {
        String appendRem = remaining.length() > 0 ? remaining : sentence;
        streamSpk.appendPending(appendRem);
      } else if (remaining.length() > 0) {
        streamSpk.pending = remaining;
      }
    }
    return;
  }

  if (isFinal) {
    streamSpk.appendPending(sentence);
    return;
  }

  // Later sentences: flush once ~450 chars accumulate OR when PSRAM ring dips
  // below ~2.5s so sentence 2+ plays with zero gap without stalling LLM stream.
  streamSpk.appendPending(sentence);

  const bool ringRunningLow = ttsIsTurnStreamOpen() &&
                              (ttsTurnBufferedMs() < 2500UL) &&
                              (streamSpk.pending.length() >= 60);
  if (!streamSpk.ttsFailed &&
      (ringRunningLow || streamSpk.pending.length() >= 450)) {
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

static bool s_lastTurnEndedWithQuestion = false;

static bool answerEndsWithQuestion(const String &raw) {
  int i = (int)raw.length() - 1;
  bool sawBang = false;
  while (i >= 0) {
    uint8_t b = (uint8_t)raw[i];
    if (b < 0x80) {
      if (b == ' ' || b == '\t' || b == '\r' || b == '\n' || b == '"' ||
          b == '\'' || b == ')' || b == ']' || b == '*' || b == '_') {
        i--;
        continue;
      }
      if (b == '!' && !sawBang) {
        sawBang = true;
        i--;
        continue;
      }
      return (b == '?' && i > 0);
    }
    int lead = i;
    while (lead > 0 && (((uint8_t)raw[lead] & 0xC0) == 0x80)) {
      lead--;
    }
    uint8_t lb = (uint8_t)raw[lead];
    // Full-width question mark '?' (U+FF1F = EF BC 9F)
    if (lead + 2 == i && lb == 0xEF && (uint8_t)raw[lead + 1] == 0xBC &&
        (uint8_t)raw[lead + 2] == 0x9F) {
      return lead > 0;
    }
    // Skip trailing 4-byte emojis, variation selectors, and symbol/dingbat clusters
    bool isSkipCluster =
        ((lb & 0xF8) == 0xF0) ||
        (lb == 0xE2 && lead + 2 == i) ||
        (lb == 0xEF && lead + 2 == i && (uint8_t)raw[lead + 1] == 0xB8);
    if (isSkipCluster) {
      i = lead - 1;
      continue;
    }
    return false;
  }
  return false;
}

bool didLastTurnEndWithQuestion() { return s_lastTurnEndedWithQuestion; }

void handleQuestion(const String &qIn) {
  s_lastTurnEndedWithQuestion = false;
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
      ttsTurnStreamEnd();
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
    } else {
      ttsTurnStreamEnd();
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
