#include "behavior/interaction/InteractionManager.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/voice/CommandHandler.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "core/Timing.h"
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
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static String s_turnStreamAccumulated = "";
static bool s_turnHadTtsOutput = false;
static bool s_turnStreamAborted = false;
static bool s_turnSpokeSomething = false;

static portMUX_TYPE s_ttsWorkMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_ttsWorkSem = nullptr;
static std::atomic<bool> s_ttsWorkerActive{false};
static std::atomic<bool> s_ttsWorkerStop{false};
static String s_ttsWorkQueue = "";

static void appendBoundedText(String &dst, const String &s, size_t maxBytes) {
  if (s.length() == 0)
    return;
  size_t curLen = dst.length();
  size_t sep = (curLen > 0) ? 1 : 0;
  if (curLen + sep >= maxBytes)
    return;
  size_t avail = maxBytes - curLen - sep;
  if (s.length() > avail) {
    while (avail > 0 && (((uint8_t)s[avail] & 0xC0) == 0x80)) {
      avail--;
    }
    if (avail == 0)
      return;
  }
  if (sep)
    dst += " ";
  dst += (s.length() <= avail) ? s : s.substring(0, avail);
}

void resetInteractionTurnState() {
  s_turnStreamAccumulated = "";
  s_turnHadTtsOutput = false;
  s_turnStreamAborted = false;
  s_turnSpokeSomething = false;
  taskENTER_CRITICAL(&s_ttsWorkMux);
  s_ttsWorkQueue = "";
  taskEXIT_CRITICAL(&s_ttsWorkMux);
  s_ttsWorkerStop.store(false, std::memory_order_release);
}

String getTurnStreamAccumulated() {
  return s_turnStreamAccumulated;
}

static bool isFishVocalTag(const String &tagLower) {
  return isFishDocumentedOrAliasedTag(tagLower);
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
                                   TtsTimelineCue *outCues, int maxOut,
                                   bool hasExplicitSubCues) {
  if (!outCues || maxOut <= 0) return 0;
  const size_t totalLen = mergedText.length();
  if (!hasExplicitSubCues && totalLen < 24 && mergedText.indexOf('<') < 0) return 0;

  // Scoped-tag micro-face cues (<whisper>, <soft>, <emphasis>, <forceful>):
  // apply micro-face for the span only, then return to sentence emotion.
  TtsTimelineCue candidates[8];
  int candCount = 0;
  if (mergedText.indexOf('<') >= 0) {
    struct ScopedMap {
      const char *openTag;
      const char *closeTag;
      Emotion emo;
    };
    static const ScopedMap kScopedMaps[] = {
        {"<whisper>", "</whisper>", EMOTION_WHISPER},
        {"<soft>", "</soft>", EMOTION_CALM},
        {"<emphasis>", "</emphasis>", EMOTION_PROUD},
        {"<forceful>", "</forceful>", EMOTION_PROUD},
    };
    Emotion baseEmo = (rawCues && rawCount > 0) ? rawCues[0].emo : EMOTION_SPEAKING;
    for (const auto &sm : kScopedMaps) {
      int op = mergedText.indexOf(sm.openTag);
      if (op < 0)
        continue;
      int cl = mergedText.indexOf(sm.closeTag, op);
      if (cl <= op)
        continue;
      size_t clEnd = (size_t)(cl + (int)strlen(sm.closeTag));
      if (candCount + 2 <= 8 && totalLen > 0) {
        candidates[candCount++] = {(float)op / (float)totalLen, sm.emo};
        candidates[candCount++] = {(float)clEnd / (float)totalLen, baseEmo};
        hasExplicitSubCues = true;
        Serial.printf("[FACE] scoped %s -> micro-face queued (%.2f..%.2f)\n",
                      sm.openTag, (float)op / (float)totalLen,
                      (float)clEnd / (float)totalLen);
      }
    }
  }

  // Prefer explicit/segment cues recorded during merging; if only 1 segment exists,
  // also inspect sentence boundaries inside mergedText for punctuation/word shifts.
  if (candCount > 0) {
    // Scoped micro-face cues already populated (sort by progress01)
    for (int i = 0; i < candCount - 1; i++) {
      for (int j = i + 1; j < candCount; j++) {
        if (candidates[j].progress01 < candidates[i].progress01) {
          TtsTimelineCue tmp = candidates[i];
          candidates[i] = candidates[j];
          candidates[j] = tmp;
        }
      }
    }
  } else if (rawCues && rawCount > 1) {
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
    if (candidates[i].progress01 <= 0.02f) {
      lastEmo = candidates[i].emo;
      lastFrac = 0.0f;
      continue;
    }
    if (hasExplicitSubCues) {
      if (candidates[i].emo != lastEmo) {
        outCues[outCount++] = candidates[i];
        lastEmo = candidates[i].emo;
        lastFrac = candidates[i].progress01;
      }
    } else if (candidates[i].emo != lastEmo &&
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

bool speakExpressiveSegments(const String &rawText,
                             bool holdFaceEmotion,
                             String *unspokenOut,
                             bool *anySpokenOut,
                             bool alreadyPreCleaned) {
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
    if (lowerTag == "break" || lowerTag == "long-break" ||
        lowerTag == "pause" || lowerTag == "long pause") {
      if (useFish && isFishVocalTag(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      }
      pos = b2 + 1;
      continue;
    }
    Emotion tagEmo = detectVocalEmotion("[" + lowerTag + "]");

    if (tagEmo == EMOTION_SPEAKING) {
      // Unknown natural-language cue: keep for Fish if valid, never force SPEAKING
      if (useFish && isFishVocalTag(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      } else {
        pushTextChunk(clean.substring(b1, b2 + 1));
      }
      pos = b2 + 1;
      continue;
    }

    if (pendingTagNeedsText) {
      // Consecutive cues like [mysterious][whispering]: first cue keeps the face,
      // both cues pass to Fish.
      pendingTagToken += "[" + lowerTag + "] ";
      if (useFish && isFishVocalTag(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      }
    } else {
      activeEmo = tagEmo;
      activeExplicit = true;
      pendingTagToken = "[" + lowerTag + "] ";
      pendingFishPrefix =
          (useFish && isFishVocalTag(lowerTag)) ? pendingTagToken : "";
      pendingTagNeedsText = true;
    }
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
    Serial.printf("[FACE] tag=%s emotion=%d explicit=%d\n",
                  segs[i].rawTagToken.length() ? segs[i].rawTagToken.c_str()
                                               : "(none)",
                  (int)segs[i].emo, segs[i].explicitTag ? 1 : 0);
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
          segs[i].text, s_rawFrac, s_timelines[i].count, s_schedCues, 8,
          segs[i].explicitTag || (s_timelines[i].count > 1));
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
void StreamSpeakerState::reset(uint32_t startedAt) {
  firstSpoken = false;
  ttsFailed = false;
  streamActive = true;
  pending = "";
  questionStartedAt = startedAt;
  anySpoken = false;
  heapDecided = false;
  heapOk = false;
  ttsInProgress = false;
  s_turnStreamAccumulated = "";
  taskENTER_CRITICAL(&s_ttsWorkMux);
  s_ttsWorkQueue = "";
  taskEXIT_CRITICAL(&s_ttsWorkMux);
  s_ttsWorkerStop.store(false, std::memory_order_release);
}

void StreamSpeakerState::appendPending(const String &s) {
  appendBoundedText(pending, s, kMaxPendingBytes);
}

StreamSpeakerState streamSpk;

static void ttsFetchWorkerTask(void *) {
  while (!cancelRequest) {
    if (s_ttsWorkSem) {
      xSemaphoreTake(s_ttsWorkSem, pdMS_TO_TICKS(25));
    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (cancelRequest)
      break;

    String batch;
    bool shouldExit = false;
    bool isFirstBatch = false;

    taskENTER_CRITICAL(&s_ttsWorkMux);
    const bool stopReq = s_ttsWorkerStop.load(std::memory_order_acquire);
    const size_t qLen = s_ttsWorkQueue.length();
    if (!streamSpk.ttsFailed && qLen > 0) {
      if (!streamSpk.firstSpoken) {
        batch = s_ttsWorkQueue;
        s_ttsWorkQueue = "";
        streamSpk.firstSpoken = true;
        isFirstBatch = true;
      } else {
        const bool ringLow = ttsIsTurnStreamOpen() &&
                             (ttsTurnBufferedMs() < 2500UL) && (qLen >= 60);
        if (stopReq || ringLow || qLen >= 450) {
          batch = s_ttsWorkQueue;
          s_ttsWorkQueue = "";
        }
      }
    }
    if (stopReq && s_ttsWorkQueue.length() == 0 && batch.length() == 0) {
      shouldExit = true;
    }
    if (streamSpk.ttsFailed) {
      shouldExit = true;
    }
    taskEXIT_CRITICAL(&s_ttsWorkMux);

    if (batch.length() > 0 && !cancelRequest) {
      uint32_t ttsStartAt = millis();
      streamSpk.ttsInProgress = true;
      String remaining;
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(batch, false, &remaining, &anySegSpoken,
                                        true);
      streamSpk.ttsInProgress = false;
      if (isFirstBatch && (ok || anySegSpoken) && lastLatTtsMs == 0) {
        lastLatTtsMs = millis() - ttsStartAt;
        lastLatTotalMs = lastLatSttMs + (millis() - streamSpk.questionStartedAt);
      }
      if (anySegSpoken) {
        streamSpk.anySpoken = true;
      }
      if (!ok) {
        streamSpk.ttsFailed = true;
        if (!anySegSpoken && isFirstBatch && ttsIsTurnStreamOpen()) {
          ttsTurnStreamEnd();
        }
        if (remaining.length() > 0) {
          streamSpk.appendPending(remaining);
        }
      }
    }

    if (shouldExit || streamSpk.ttsFailed) {
      break;
    }
  }

  taskENTER_CRITICAL(&s_ttsWorkMux);
  if (s_ttsWorkQueue.length() > 0) {
    streamSpk.appendPending(s_ttsWorkQueue);
    s_ttsWorkQueue = "";
  }
  taskEXIT_CRITICAL(&s_ttsWorkMux);

  s_ttsWorkerActive.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void finishStreamSpeakerTurn() {
  if (!s_ttsWorkerActive.load(std::memory_order_acquire))
    return;
  s_ttsWorkerStop.store(true, std::memory_order_release);
  if (s_ttsWorkSem) {
    xSemaphoreGive(s_ttsWorkSem);
  }
  while (s_ttsWorkerActive.load(std::memory_order_acquire)) {
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void streamSentenceCallback(const String &sentence, bool isFinal) {
  // a. If cancelRequest is true -> clear pending, return.
  if (cancelRequest) {
    streamSpk.pending = "";
    taskENTER_CRITICAL(&s_ttsWorkMux);
    s_ttsWorkQueue = "";
    taskEXIT_CRITICAL(&s_ttsWorkMux);
    return;
  }

  // b. If sentence is empty -> return.
  if (sentence.length() == 0) {
    return;
  }

  appendBoundedText(s_turnStreamAccumulated, stripAudioCues(stripRobotTags(sentence)),
                    StreamSpeakerState::kMaxPendingBytes);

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

  // On Gemini TTS (generative LLM-TTS), accumulate the complete LLM reply
  // before opening Gemini TTS SSE so the entire reply speaks in one steady voice.
  const bool isGeminiTts = (ttsProvider == "gemini" || ttsProvider == "google");
  if (isGeminiTts) {
    streamSpk.appendPending(sentence);
    return;
  }

  // PSRAM parallel pipeline: enqueue sentence to Core 0 tts_fetch worker so
  // processSseStream() never blocks waiting for TTS TLS/HTTP!
  if (psramFound() && !isFinal) {
    if (!s_ttsWorkSem) {
      s_ttsWorkSem = xSemaphoreCreateBinary();
    }
    if (s_ttsWorkSem && !s_ttsWorkerActive.load(std::memory_order_acquire) &&
        !streamSpk.firstSpoken && !streamSpk.ttsFailed) {
      if (!ttsIsTurnStreamOpen()) {
        ttsTurnStreamBegin();
      }
      if (ttsIsTurnStreamOpen()) {
        robotStateDesc = "Speaking...";
        Serial.printf(
            "[LATENCY] question->first_audio=%lu ms (PSRAM async worker)\n",
            (unsigned long)(millis() - streamSpk.questionStartedAt));
        if (lastLatLlmMs == 0) {
          lastLatLlmMs = millis() - streamSpk.questionStartedAt;
        }
        s_ttsWorkerStop.store(false, std::memory_order_release);
        s_ttsWorkerActive.store(true, std::memory_order_release);
        BaseType_t ok = xTaskCreatePinnedToCore(ttsFetchWorkerTask, "tts_fetch",
                                                8192, nullptr, 1, nullptr, 0);
        if (ok != pdPASS) {
          s_ttsWorkerActive.store(false, std::memory_order_release);
        }
      }
    }
    if (s_ttsWorkerActive.load(std::memory_order_acquire)) {
      taskENTER_CRITICAL(&s_ttsWorkMux);
      appendBoundedText(s_ttsWorkQueue, sentence,
                        StreamSpeakerState::kMaxPendingBytes);
      taskEXIT_CRITICAL(&s_ttsWorkMux);
      xSemaphoreGive(s_ttsWorkSem);
      return;
    }
  } else if (s_ttsWorkerActive.load(std::memory_order_acquire)) {
    taskENTER_CRITICAL(&s_ttsWorkMux);
    appendBoundedText(s_ttsWorkQueue, sentence,
                      StreamSpeakerState::kMaxPendingBytes);
    taskEXIT_CRITICAL(&s_ttsWorkMux);
    xSemaphoreGive(s_ttsWorkSem);
    return;
  }

  // Never start overlapping TTS while another fetch is actively encoding
  if (streamSpk.ttsInProgress) {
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

bool s_lastTurnEndedWithQuestion = false;

bool answerEndsWithQuestion(const String &raw) {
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

