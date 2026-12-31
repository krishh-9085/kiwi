#include "behavior/interaction/InteractionManager.h"
#include "core/KiwiLog.h"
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
#include "face/idle/FaceIdle.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"

// ============================================================
// UI PUMP (Display + Touch + Tone Update)
// ============================================================
#include "behavior/interaction/InteractionSpeechFlow.h"
#include "ai/tts/AiTtsInternal.h"
#include "core/PsramUtils.h"
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

extern uint32_t ttsGetLastTurnUnderruns();

static PsramString s_turnStreamAccumulated;
static bool s_turnHadTtsOutput = false;
static bool s_turnStreamAborted = false;
static bool s_turnSpokeSomething = false;

static portMUX_TYPE s_ttsWorkMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_ttsWorkSem = nullptr;
static SemaphoreHandle_t s_ttsQueueBufMux = nullptr;
static portMUX_TYPE s_ttsInitMux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<uint32_t> s_streamTurnId{0};
static std::atomic<uint32_t> s_psramPartsQueued{0};
static std::atomic<uint32_t> s_psramPartsSpoken{0};
static std::atomic<uint32_t> s_psramPartsDropped{0};
static std::atomic<bool> s_ttsWorkerActive{false};
static std::atomic<bool> s_ttsWorkerStop{false};
static char *s_ttsWorkBuf[2] = {nullptr, nullptr};
static uint8_t s_ttsProdIdx = 0;
static size_t s_ttsProdLen = 0;
static uint32_t s_ttsOldestQueuedAt = 0;

static void ensureTtsWorkBuffers() {
  if (!s_ttsQueueBufMux) {
    SemaphoreHandle_t created = xSemaphoreCreateMutex();
    bool keep = false;
    taskENTER_CRITICAL(&s_ttsInitMux);
    if (!s_ttsQueueBufMux && created) {
      s_ttsQueueBufMux = created;
      keep = true;
    }
    taskEXIT_CRITICAL(&s_ttsInitMux);
    if (!keep && created) {
      vSemaphoreDelete(created);
    }
  }
  const size_t cap = StreamSpeakerState::kMaxPendingBytes + 1;
  if (!s_ttsWorkBuf[0]) {
    s_ttsWorkBuf[0] = (char *)kiwiPsramCalloc(1, cap);
  }
  if (!s_ttsWorkBuf[1]) {
    s_ttsWorkBuf[1] = (char *)kiwiPsramCalloc(1, cap);
  }
}

static size_t ttsQueueLen() {
  taskENTER_CRITICAL(&s_ttsWorkMux);
  size_t len = s_ttsProdLen;
  taskEXIT_CRITICAL(&s_ttsWorkMux);
  return len;
}

static void ttsQueueClear() {
  taskENTER_CRITICAL(&s_ttsWorkMux);
  s_ttsProdLen = 0;
  s_ttsOldestQueuedAt = 0;
  taskEXIT_CRITICAL(&s_ttsWorkMux);
}

static void ttsQueueAppend(const String &s) {
  if (s.length() == 0)
    return;
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux || !s_ttsWorkBuf[0] || !s_ttsWorkBuf[1]) {
    ttsAddDroppedBytes((uint32_t)s.length());
    Serial.printf("[TTS] queue drop bytes=%u reason=queue_timeout\n",
                  (unsigned)s.length());
    return;
  }

  // F46: chunked backpressure append — never truncate or drop a long sentence.
  // Consumer never waits on producer, so waiting for space cannot deadlock.
  static constexpr uint32_t kQueueAppendTimeoutMs = 30000UL;
  static constexpr uint32_t kLlmDeadlineMarginMs = 80000UL; // 90s deadline - 10s margin
  const size_t maxBytes = StreamSpeakerState::kMaxPendingBytes;
  const uint32_t tStart = millis();
  size_t pos = 0;
  const size_t totalLen = s.length();

  while (pos < totalLen) {
    const bool stopped =
        cancelRequest || s_ttsWorkerStop.load(std::memory_order_acquire) ||
        !s_ttsWorkerActive.load(std::memory_order_acquire);
    if (stopped) {
      uint32_t remBytes = (uint32_t)(totalLen - pos);
      ttsAddDroppedBytes(remBytes);
      Serial.printf("[TTS] queue drop bytes=%u reason=queue_timeout\n",
                    (unsigned)remBytes);
      return;
    }
    const bool nearLlmDeadline =
        (streamSpk.questionStartedAt != 0) &&
        ((uint32_t)(millis() - streamSpk.questionStartedAt) >= kLlmDeadlineMarginMs);
    if (nearLlmDeadline ||
        (uint32_t)(millis() - tStart) >= kQueueAppendTimeoutMs) {
      uint32_t remBytes = (uint32_t)(totalLen - pos);
      ttsAddDroppedBytes(remBytes);
      Serial.printf("[TTS] queue drop bytes=%u reason=queue_timeout\n",
                    (unsigned)remBytes);
      return;
    }

    if (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(250)) != pdTRUE) {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    taskENTER_CRITICAL(&s_ttsWorkMux);
    uint8_t idx = s_ttsProdIdx;
    size_t curLen = s_ttsProdLen;
    taskEXIT_CRITICAL(&s_ttsWorkMux);

    size_t sep = (curLen > 0) ? 1 : 0;
    if (curLen + sep >= maxBytes) {
      xSemaphoreGive(s_ttsQueueBufMux);
      if (s_ttsWorkSem)
        xSemaphoreGive(s_ttsWorkSem);
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(8));
      continue;
    }

    size_t avail = maxBytes - curLen - sep;
    size_t rem = totalLen - pos;
    size_t copyLen = rem;
    if (copyLen > avail) {
      // Prefer sentence/clause/space boundary without splitting UTF-8 codepoints
      size_t cut = avail;
      while (cut > 0 && (((uint8_t)s[pos + cut] & 0xC0) == 0x80)) {
        cut--;
      }
      size_t bestSent = 0;
      size_t bestSpace = 0;
      for (size_t k = cut; k > 0; k--) {
        char c = s[pos + k - 1];
        if (bestSent == 0 && (c == '.' || c == '!' || c == '?' || c == ';' || c == ',')) {
          bestSent = k;
          if (k >= cut / 2)
            break;
        }
        if (bestSpace == 0 && (c == ' ' || c == '\n' || c == '\t')) {
          bestSpace = k;
        }
      }
      if (bestSent >= cut / 3) {
        copyLen = bestSent;
      } else if (bestSpace >= cut / 3) {
        copyLen = bestSpace;
      } else {
        copyLen = (cut > 0) ? cut : 1;
      }
    }

    char *dst = s_ttsWorkBuf[idx];
    if (sep) {
      dst[curLen] = ' ';
    }
    memcpy(dst + curLen + sep, s.c_str() + pos, copyLen);
    size_t newLen = curLen + sep + copyLen;
    dst[newLen] = '\0';

    bool committed = false;
    taskENTER_CRITICAL(&s_ttsWorkMux);
    if (s_ttsProdIdx == idx) {
      if (s_ttsProdLen == 0)
        s_ttsOldestQueuedAt = millis();
      s_ttsProdLen = newLen;
      committed = true;
    }
    taskEXIT_CRITICAL(&s_ttsWorkMux);

    xSemaphoreGive(s_ttsQueueBufMux);
    if (s_ttsWorkSem)
      xSemaphoreGive(s_ttsWorkSem);

    // F46-gap: if consumer swapped buffers mid-copy, do NOT advance pos; retry this slice.
    if (!committed) {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    pos += copyLen;
    // Skip leading spaces after a split boundary so next piece starts cleanly
    while (pos < totalLen && s[pos] == ' ') {
      pos++;
    }
  }
}

void resetInteractionTurnState() {
  s_turnStreamAccumulated = "";
  s_turnHadTtsOutput = false;
  s_turnStreamAborted = false;
  s_turnSpokeSomething = false;
  ttsQueueClear();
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
  // Never trigger CURIOUS on a bare '?' or trailing follow-up question;
  // default untagged neutral sentences to EMOTION_SPEAKING.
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
  } else if (!hasExplicitSubCues) {
    // Only infer sentence-level emotions for fully untagged segments;
    // explicit tags must never be overridden by a trailing question.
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
  bool useGnani = (ttsProvider == "gnani" || ttsProvider == "gnani_realtime");
  auto keepCueForTts = [&](const String &lowerTag) -> bool {
    if (useGnani)
      return true;
    return useFish && isFishVocalTag(lowerTag);
  };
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
      if (keepCueForTts(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      }
      pos = b2 + 1;
      continue;
    }
    Emotion tagEmo = detectVocalEmotion("[" + lowerTag + "]");
    if (lowerTag == "yawn" || lowerTag == "yawning") {
      triggerYawnAnimation("llm", false);
    }

    if (tagEmo == EMOTION_SPEAKING) {
      // Unknown natural-language cue: keep for Fish/Gnani if valid, never force SPEAKING
      if (keepCueForTts(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      } else {
        pushTextChunk(clean.substring(b1, b2 + 1));
      }
      pos = b2 + 1;
      continue;
    }

    if (pendingTagNeedsText) {
      // Consecutive cues like [mysterious][whispering]: LAST/most-specific cue
      // wins the face; valid Fish/Gnani cues still pass to TTS copy only.
      activeEmo = tagEmo;
      activeExplicit = true;
      pendingTagToken += "[" + lowerTag + "] ";
      if (keepCueForTts(lowerTag)) {
        pendingFishPrefix += "[" + lowerTag + "] ";
      }
    } else {
      // Face cue parsed from original tag; valid Fish/Gnani cues enter TTS copy
      // (Fish filters out face-only tags; Gnani maps/drops them in mapFishTagsToGnani).
      activeEmo = tagEmo;
      activeExplicit = true;
      pendingTagToken = "[" + lowerTag + "] ";
      pendingFishPrefix = keepCueForTts(lowerTag) ? pendingTagToken : "";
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
    MergedSubCue cues[16];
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
      int mergeCap = !streamSpk.firstSpoken.load(std::memory_order_acquire)
                         ? 180
                         : 260;
      canMerge = (combinedLen <= (size_t)mergeCap);
    }

    if (canMerge) {
      int mIdx = mergedCount - 1;
      size_t appendOff = segs[mIdx].text.length() + 1;
      segs[mIdx].text += " ";
      if (segs[i].fishPrefix.length() > 0)
        segs[mIdx].text += segs[i].fishPrefix;
      segs[mIdx].text += segs[i].text;
      if (s_timelines[mIdx].count < 16) {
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

  const bool preExistingTurnStream = ttsIsTurnStreamOpen();
  bool openedLocalTurnStream = false;
  if (!preExistingTurnStream && mergedCount > 1 && psramFound()) {
    ttsTurnStreamBegin();
    openedLocalTurnStream = ttsIsTurnStreamOpen();
  }
  const bool turnStream = preExistingTurnStream || openedLocalTurnStream;
  static uint32_t s_lastEmoSoundAt = 0;
  static std::atomic<int> s_lastSpokenEmo{(int)EMOTION_IDLE};
  bool anyOk = false;
  for (int i = 0; i < mergedCount; i++) {
    if (cancelRequest)
      break;
    if (currentLogLevel >= LOG_LEVEL_DEBUG) {
      static const char *const kFaceEmoNames[] = {
          "IDLE", "LISTENING", "THINKING", "SPEAKING", "HAPPY", "EXCITED",
          "SAD", "CONFUSED", "ANGRY", "SLEEPING", "ERROR", "SURPRISED",
          "WINK", "SMUG", "CURIOUS", "BORED", "LAUGHING", "SCARED",
          "SUSPICIOUS", "PROUD", "DIZZY", "EVIL", "CRYING", "HEARTS",
          "DEAD", "COOL", "SINGING", "PARTY", "NERVOUS", "CUTE",
          "WHISPER", "CALM", "TIRED", "SHY", "CARING", "SHIVER"};
      const int eIdx = (int)segs[i].emo;
      const char *eName = (eIdx >= 0 && eIdx < (int)(sizeof(kFaceEmoNames) / sizeof(kFaceEmoNames[0])))
                              ? kFaceEmoNames[eIdx]
                              : "UNKNOWN";
      String gPrev = useGnani ? gnaniTagPreview(segs[i].rawTagToken) : String("n/a");
      Serial.printf("[FACE] tag=%s emotion=%s gnani=%s\n",
                    segs[i].rawTagToken.length() ? segs[i].rawTagToken.c_str()
                                                 : "(none)",
                    eName, gPrev.c_str());
    }
    if (!holdFaceEmotion) {
      const char *soundStatus = "skip-implicit";
      EmotionSoundFn sndFn = nullptr;
      if (turnStream || i > 0) {
        soundStatus = "skip-midturn";
      } else if (!segs[i].explicitTag) {
        soundStatus = "skip-implicit";
      } else if (segs[i].emo == (Emotion)s_lastSpokenEmo.load(std::memory_order_relaxed)) {
        soundStatus = "skip-same";
      } else if (segs[i].emo == EMOTION_IDLE ||
                 segs[i].emo == EMOTION_LISTENING ||
                 segs[i].emo == EMOTION_THINKING ||
                 segs[i].emo == EMOTION_SPEAKING ||
                 segs[i].emo == EMOTION_SLEEPING) {
        soundStatus = "skip-state";
      } else if ((useFish || useGnani) &&
                 (segs[i].emo == EMOTION_LAUGHING ||
                  segs[i].emo == EMOTION_CRYING ||
                  segs[i].emo == EMOTION_WHISPER ||
                  segs[i].emo == EMOTION_SINGING)) {
        soundStatus = useGnani ? "skip-gnani" : "skip-fish";
      } else if (isSpeechPlaying()) {
        soundStatus = "skip-speech";
      } else if (s_lastEmoSoundAt != 0 &&
                 (uint32_t)(millis() - s_lastEmoSoundAt) < 2500UL) {
        soundStatus = "skip-cooldown";
      } else {
        sndFn = emotionSoundFn(segs[i].emo);
        soundStatus = sndFn ? "play" : "skip-nosound";
      }
      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[FACE] emotion=%d explicit=%d sound=%s\n",
                      (int)segs[i].emo, segs[i].explicitTag ? 1 : 0,
                      soundStatus);
      }
      if (turnStream) {
        ttsQueueTurnEmotion(segs[i].emo);
      } else {
        setEmotion(segs[i].emo);
      }
      if (sndFn) {
        sndFn();
        s_lastEmoSoundAt = millis();
        uint32_t p0 = millis();
        while ((uint32_t)(millis() - p0) < 150UL && !cancelRequest) {
          updateTonePlayer();
          serviceUi();
          delay(5);
        }
      }
      s_lastSpokenEmo.store((int)segs[i].emo, std::memory_order_relaxed);
      static constexpr int kMaxTimelineCues = 16;
      TtsTimelineCue rawFrac[kMaxTimelineCues];
      TtsTimelineCue schedCues[kMaxTimelineCues];
      const int cueCount = (s_timelines[i].count < kMaxTimelineCues)
                               ? s_timelines[i].count
                               : kMaxTimelineCues;
      size_t mLen = segs[i].text.length();
      for (int k = 0; k < cueCount; k++) {
        float f = (mLen > 0)
                      ? ((float)s_timelines[i].cues[k].charOff / (float)mLen)
                      : 0.0f;
        rawFrac[k] = {f, (Emotion)s_timelines[i].cues[k].emo};
      }
      int schedCount = buildMergedTimelineCues(
          segs[i].text, rawFrac, cueCount, schedCues, kMaxTimelineCues,
          segs[i].explicitTag || (cueCount > 1));
      ttsSetPendingTimelineCues(schedCues, schedCount);
    } else {
      ttsSetPendingTimelineCues(nullptr, 0);
    }
    bool segClean = alreadyPreCleaned && !useFish && !useGnani &&
                    (segs[i].text.indexOf('[') < 0) &&
                    (segs[i].text.indexOf('(') < 0);
    size_t segSpokenOff = 0;
    bool ok = speakText(segs[i].text, segClean, &segSpokenOff);
    if (cancelRequest) {
      if (openedLocalTurnStream)
        ttsTurnStreamEnd();
      if (anySpokenOut)
        *anySpokenOut = anyOk;
      return anyOk;
    }
    if (!ok) {
      // F48-gap: exclude already-spoken segments (0..i-1) AND spoken prefix of segs[i]
      size_t spokenBytes = segSpokenOff;
      for (int p = 0; p < i; p++) {
        spokenBytes += segs[p].text.length();
      }
      if (unspokenOut) {
        String rem;
        if (segSpokenOff < segs[i].text.length()) {
          size_t cut = segSpokenOff;
          while (cut < segs[i].text.length() &&
                 (((uint8_t)segs[i].text[cut] & 0xC0) == 0x80)) {
            cut++;
          }
          String tail = segs[i].text.substring(cut);
          tail.trim();
          if (tail.length() > 0) {
            if (!useFish && !useGnani && segSpokenOff == 0 && segs[i].rawTagToken.length() > 0)
              rem += segs[i].rawTagToken;
            rem += tail;
          }
        }
        for (int j = i + 1; j < mergedCount; j++) {
          if (rem.length() > 0)
            rem += " ";
          if (!useFish && !useGnani && segs[j].rawTagToken.length() > 0)
            rem += segs[j].rawTagToken;
          rem += segs[j].text;
        }
        *unspokenOut = rem;
        Serial.printf(
            "[STREAM] WARN: segment %d/%d failed (spokenBytes=%u, remainingBytes=%u)\n",
            i + 1, mergedCount, (unsigned)spokenBytes, (unsigned)rem.length());
      }
      if (anySpokenOut)
        *anySpokenOut = anyOk;
      if (openedLocalTurnStream)
        ttsTurnStreamEnd();
      return false;
    }
    anyOk = true;
  }
  if (openedLocalTurnStream) {
    ttsTurnStreamEnd();
  }
  if (mergedCount > 1) {
    Serial.printf("[TTS] multi-segment complete chunks=%d underruns=%lu\n",
                  mergedCount, (unsigned long)ttsGetLastTurnUnderruns());
  }
  if (anySpokenOut)
    *anySpokenOut = anyOk;
  return anyOk;
}

#if LLM_STREAM_TTS
void StreamSpeakerState::reset(uint32_t startedAt) {
  ensureTtsWorkBuffers();
  s_streamTurnId.fetch_add(1, std::memory_order_acq_rel);
  ttsMarkQuestionStartedAt(startedAt);
  firstSpoken.store(false, std::memory_order_release);
  ttsFailed.store(false, std::memory_order_release);
  streamActive.store(true, std::memory_order_release);
  clearPending();
  questionStartedAt = startedAt;
  anySpoken.store(false, std::memory_order_release);
  heapDecided = false;
  heapOk = false;
  ttsInProgress.store(false, std::memory_order_release);
  s_turnStreamAccumulated.clear();
  ttsQueueClear();
  s_ttsWorkerStop.store(false, std::memory_order_release);
}

void StreamSpeakerState::appendPending(const String &s) {
  if (s.length() == 0)
    return;
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux) {
    ttsAddDroppedBytes((uint32_t)s.length());
    Serial.printf("[TTS] queue drop bytes=%u reason=pending_cap\n",
                  (unsigned)s.length());
    ttsFailed.store(true, std::memory_order_release);
    return;
  }
  static constexpr size_t kAppendPieceMaxBytes = 4096U;
  size_t pos = 0;
  const size_t totalLen = s.length();
  while (pos < totalLen) {
    size_t pieceLen = totalLen - pos;
    if (pieceLen > kAppendPieceMaxBytes) {
      pieceLen = kAppendPieceMaxBytes;
      while (pieceLen > 0 && (((uint8_t)s[pos + pieceLen] & 0xC0) == 0x80))
        pieceLen--;
      if (pieceLen == 0)
        pieceLen = 1;
    }
    bool gotLock = (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE);
    if (!gotLock) {
      vTaskDelay(pdMS_TO_TICKS(5));
      gotLock = (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE);
    }
    if (!gotLock) {
      uint32_t rem = (uint32_t)(totalLen - pos);
      ttsAddDroppedBytes(rem);
      Serial.printf("[TTS] queue drop bytes=%u reason=pending_cap\n",
                    (unsigned)rem);
      ttsFailed.store(true, std::memory_order_release);
      return;
    }
    size_t sep = (pending.length() > 0) ? 1U : 0U;
    if (pending.length() + sep + pieceLen > kMaxPendingBytes) {
      String toFlush;
      bool canFlush = s_ttsWorkerActive.load(std::memory_order_acquire) &&
                      pending.length() > 0;
      if (canFlush) {
        toFlush = pending.c_str();
        pending.clear();
      }
      xSemaphoreGive(s_ttsQueueBufMux);
      if (canFlush) {
        ttsQueueAppend(toFlush);
        if (s_ttsWorkSem)
          xSemaphoreGive(s_ttsWorkSem);
        continue;
      }
      uint32_t rem = (uint32_t)(totalLen - pos);
      ttsAddDroppedBytes(rem);
      Serial.printf("[TTS] queue drop bytes=%u reason=pending_cap\n",
                    (unsigned)rem);
      return;
    }
    if (sep) {
      pending.appendStrict(" ", 1, "stream_pending_sep", kMaxPendingBytes);
    }
    pending.appendStrict(s.c_str() + pos, pieceLen, "stream_pending", kMaxPendingBytes);
    if (!pending.lastAssignOk()) {
      uint32_t rem = (uint32_t)(totalLen - pos);
      ttsAddDroppedBytes(rem);
      Serial.printf("[TTS] queue drop bytes=%u reason=pending_cap\n",
                    (unsigned)rem);
      xSemaphoreGive(s_ttsQueueBufMux);
      return;
    }
    xSemaphoreGive(s_ttsQueueBufMux);
    pos += pieceLen;
  }
}

void StreamSpeakerState::setPending(const String &s) {
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux) {
    Serial.printf("[STREAM] ERROR: pending mutex unavailable, dropping %u chars\n",
                  (unsigned)s.length());
    ttsFailed.store(true, std::memory_order_release);
    return;
  }
  if (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    pending.setStrict(s, "stream_pending_set");
    if (!pending.lastAssignOk()) {
      Serial.println("[STREAM] WARN: PSRAM pending set failed");
    }
    xSemaphoreGive(s_ttsQueueBufMux);
  } else {
    Serial.println("[STREAM] WARN: pending lock timeout on setPending");
  }
}

void StreamSpeakerState::clearPending() {
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux) {
    Serial.println("[STREAM] ERROR: pending mutex unavailable on clearPending");
    return;
  }
  if (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    pending.clear();
    xSemaphoreGive(s_ttsQueueBufMux);
  } else {
    Serial.println("[STREAM] WARN: pending lock timeout on clearPending");
  }
}

String StreamSpeakerState::takePending() {
  String out;
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux) {
    Serial.println("[STREAM] ERROR: pending mutex unavailable on takePending");
    return out;
  }
  if (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    out = pending.toString();
    pending.clear();
    xSemaphoreGive(s_ttsQueueBufMux);
  } else {
    Serial.println("[STREAM] WARN: pending lock timeout on takePending");
  }
  return out;
}

size_t StreamSpeakerState::pendingLength() const {
  size_t len = 0;
  ensureTtsWorkBuffers();
  if (!s_ttsQueueBufMux) {
    Serial.println("[STREAM] ERROR: pending mutex unavailable on pendingLength");
    return len;
  }
  if (xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(20)) == pdTRUE) {
    len = pending.length();
    xSemaphoreGive(s_ttsQueueBufMux);
  } else {
    Serial.println("[STREAM] WARN: pending lock timeout on pendingLength");
  }
  return len;
}

StreamSpeakerState streamSpk;

bool ttsIsFetchWorkerActive() {
  return s_ttsWorkerActive.load(std::memory_order_acquire);
}

static std::atomic<bool> s_firstBatchDispatched{false};

static size_t countUtf8CpBuf(const char *buf, size_t len) {
  size_t count = 0;
  for (size_t i = 0; i < len; i++) {
    if (((uint8_t)buf[i] & 0xC0) != 0x80)
      count++;
  }
  return count;
}

static size_t findUtf8CutForMaxCp(const char *buf, size_t len, size_t maxCp) {
  size_t seenCp = 0;
  size_t maxCut = 0;
  for (size_t i = 0; i < len;) {
    uint8_t b = (uint8_t)buf[i];
    size_t cpLen = 1;
    if ((b & 0xE0) == 0xC0)
      cpLen = 2;
    else if ((b & 0xF0) == 0xE0)
      cpLen = 3;
    else if ((b & 0xF8) == 0xF0)
      cpLen = 4;
    if (i + cpLen > len)
      cpLen = len - i;
    if (seenCp + 1 > maxCp)
      break;
    i += cpLen;
    seenCp++;
    maxCut = i;
  }
  if (maxCut == 0 && len > 0) {
    uint8_t b = (uint8_t)buf[0];
    size_t cpLen = 1;
    if ((b & 0xE0) == 0xC0)
      cpLen = 2;
    else if ((b & 0xF0) == 0xE0)
      cpLen = 3;
    else if ((b & 0xF8) == 0xF0)
      cpLen = 4;
    maxCut = (cpLen <= len) ? cpLen : len;
  }
  if (maxCut < len) {
    size_t bestSpace = 0;
    for (size_t i = maxCut; i > maxCut / 2; i--) {
      char c = buf[i - 1];
      if (c == ' ' || c == ',' || c == ';' || c == ':' || c == '.' ||
          c == '!' || c == '?') {
        bestSpace = i;
        break;
      }
    }
    if (bestSpace > 0)
      maxCut = bestSpace;
    while (maxCut > 0 && (((uint8_t)buf[maxCut] & 0xC0) == 0x80))
      maxCut--;
  }
  return maxCut;
}

static void ttsFetchWorkerTask(void *arg) {
  const uint32_t workerTurnId = (uint32_t)(uintptr_t)arg;
  s_firstBatchDispatched.store(false, std::memory_order_release);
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
    const char *batchReason = nullptr;
    size_t batchChars = 0;
    uint32_t batchRingMs = 0;
    char *swapBuf = nullptr;
    size_t swapLen = 0;

    static constexpr size_t kBatchMinChars = 100U;
    static constexpr size_t kBatchMaxChars = 220U;
    static constexpr uint32_t kBatchUrgentRingMs = 2500UL;
    static constexpr uint32_t kBatchStaleMs = 400UL;

    // Fish TLS is warmed sequentially at Wi-Fi connect/endpoint/turn-end; avoid
    // racing a background prewarm task against chunk 1 inside the fetch worker.
    if (s_ttsQueueBufMux && xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(10)) == pdTRUE) {
      taskENTER_CRITICAL(&s_ttsWorkMux);
      const bool stopReq = s_ttsWorkerStop.load(std::memory_order_acquire);
      const size_t qLen = s_ttsProdLen;
      if (!streamSpk.ttsFailed.load(std::memory_order_acquire) && qLen > 0) {
        const uint32_t curRingMs = ttsIsTurnStreamOpen() ? ttsTurnBufferedMs() : 0;
        const size_t qChars = countUtf8CpBuf(s_ttsWorkBuf[s_ttsProdIdx], qLen);
        if (!s_firstBatchDispatched.load(std::memory_order_acquire)) {
          swapBuf = s_ttsWorkBuf[s_ttsProdIdx];
          swapLen = qLen;
          s_ttsProdIdx ^= 1U;
          s_ttsProdLen = 0;
          s_ttsOldestQueuedAt = 0;
          s_firstBatchDispatched.store(true, std::memory_order_release);
          isFirstBatch = true;
          batchReason = "first";
          batchRingMs = curRingMs;
        } else {
          const bool urgent = ttsIsTurnStreamOpen() &&
                              (curRingMs < kBatchUrgentRingMs);
          const bool staleQueue =
              (s_ttsOldestQueuedAt != 0) &&
              ((uint32_t)(millis() - s_ttsOldestQueuedAt) > kBatchStaleMs);
          const bool full = (qChars >= kBatchMinChars);
          if (full || staleQueue || urgent || stopReq) {
            swapBuf = s_ttsWorkBuf[s_ttsProdIdx];
            swapLen = qLen;
            s_ttsProdIdx ^= 1U;
            s_ttsProdLen = 0;
            s_ttsOldestQueuedAt = 0;
            batchRingMs = curRingMs;
            if (full)
              batchReason = "full";
            else if (staleQueue)
              batchReason = "stale";
            else if (urgent)
              batchReason = "urgent";
            else
              batchReason = "stop";
          }
        }
        if (swapBuf && swapLen > 0) {
          size_t sendLen = swapLen;
          if (qChars > kBatchMaxChars) {
            size_t cut = findUtf8CutForMaxCp(swapBuf, swapLen, kBatchMaxChars);
            if (cut > 0 && cut < swapLen) {
              size_t remLen = swapLen - cut;
              if (remLen <= StreamSpeakerState::kMaxPendingBytes) {
                memcpy(s_ttsWorkBuf[s_ttsProdIdx], swapBuf + cut, remLen);
                s_ttsProdLen = remLen;
                s_ttsOldestQueuedAt = millis();
                sendLen = cut;
              }
            }
          }
          swapLen = sendLen;
          batchChars = countUtf8CpBuf(swapBuf, swapLen);
        }
      }
      if (stopReq && s_ttsProdLen == 0 && swapLen == 0) {
        shouldExit = true;
      }
      if (streamSpk.ttsFailed.load(std::memory_order_acquire)) {
        shouldExit = true;
      }
      taskEXIT_CRITICAL(&s_ttsWorkMux);

      if (swapBuf && swapLen > 0) {
        s_psramPartsQueued.fetch_add(1, std::memory_order_relaxed);
        batch.reserve(swapLen + 1);
        batch.concat(swapBuf, swapLen);
      }
      xSemaphoreGive(s_ttsQueueBufMux);
    } else {
      taskENTER_CRITICAL(&s_ttsWorkMux);
      const bool stopReq = s_ttsWorkerStop.load(std::memory_order_acquire);
      if ((stopReq && s_ttsProdLen == 0) ||
          streamSpk.ttsFailed.load(std::memory_order_acquire)) {
        shouldExit = true;
      }
      taskEXIT_CRITICAL(&s_ttsWorkMux);
    }

    if (batch.length() > 0 && !cancelRequest) {
      Serial.printf("[TTS] batch chars=%u ring_ms=%lu reason=%s\n",
                    (unsigned)batchChars, (unsigned long)batchRingMs,
                    batchReason ? batchReason : "unknown");
      static int s_consecutiveWorkerFails = 0;
      if (isFirstBatch)
        s_consecutiveWorkerFails = 0;
      uint32_t ttsStartAt = millis();
      streamSpk.ttsInProgress.store(true, std::memory_order_release);
      String remaining;
      bool anySegSpoken = false;
      bool ok = speakExpressiveSegments(batch, false, &remaining, &anySegSpoken,
                                        true);
      streamSpk.ttsInProgress.store(false, std::memory_order_release);
      if (isFirstBatch && (ok || anySegSpoken) && lastLatTtsMs == 0) {
        lastLatTtsMs = millis() - ttsStartAt;
        lastLatTotalMs = lastLatRecMs + lastLatSttMs + lastLatLlmMs + lastLatTtsMs;
      }
      if (ok && anySegSpoken) {
        s_psramPartsSpoken.fetch_add(1, std::memory_order_relaxed);
      } else if (cancelRequest || !ok) {
        s_psramPartsDropped.fetch_add(1, std::memory_order_relaxed);
      }
      if (anySegSpoken) {
        streamSpk.anySpoken.store(true, std::memory_order_release);
        streamSpk.firstSpoken.store(true, std::memory_order_release);
      }
      if (!ok) {
        s_consecutiveWorkerFails++;
        if (remaining.length() > 0) {
          // F05: always preserve unspoken remainder on any worker failure
          streamSpk.appendPending(remaining);
        }
        if (s_consecutiveWorkerFails >= 3) {
          streamSpk.ttsFailed.store(true, std::memory_order_release);
          if (!anySegSpoken && isFirstBatch && ttsIsTurnStreamOpen()) {
            ttsTurnStreamEnd();
          }
        } else {
          Serial.printf("[TTS] WARN: worker batch failed (%d/3), saved remainder and continuing\n",
                        s_consecutiveWorkerFails);
        }
      } else {
        s_consecutiveWorkerFails = 0;
      }
    }

    if (shouldExit || streamSpk.ttsFailed.load(std::memory_order_acquire)) {
      break;
    }
  }

  String leftover;
  if (s_ttsQueueBufMux && xSemaphoreTake(s_ttsQueueBufMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    char *leftBuf = nullptr;
    size_t leftLen = 0;
    taskENTER_CRITICAL(&s_ttsWorkMux);
    if (s_ttsProdLen > 0) {
      leftBuf = s_ttsWorkBuf[s_ttsProdIdx];
      leftLen = s_ttsProdLen;
      s_ttsProdIdx ^= 1U;
      s_ttsProdLen = 0;
    }
    taskEXIT_CRITICAL(&s_ttsWorkMux);
    if (leftBuf && leftLen > 0) {
      leftover.concat(leftBuf, leftLen);
    }
    xSemaphoreGive(s_ttsQueueBufMux);
  }
  if (leftover.length() > 0) {
    uint32_t curTurnId = s_streamTurnId.load(std::memory_order_acquire);
    if (workerTurnId == curTurnId) {
      streamSpk.appendPending(leftover);
    } else {
      Serial.printf("[STREAM] WARN: dropped stale worker leftover (turn %lu != %lu len=%u)\n",
                    (unsigned long)workerTurnId, (unsigned long)curTurnId,
                    (unsigned)leftover.length());
    }
  }

  Serial.printf("[PSRAM] answer done parts=%lu spoken=%lu dropped=%lu psram_free=%lu\n",
                (unsigned long)s_psramPartsQueued.exchange(0, std::memory_order_relaxed),
                (unsigned long)s_psramPartsSpoken.exchange(0, std::memory_order_relaxed),
                (unsigned long)s_psramPartsDropped.exchange(0, std::memory_order_relaxed),
                (unsigned long)(psramFound() ? ESP.getFreePsram() : 0));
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
  static constexpr uint32_t kStallAbortMs = 20000UL;
  size_t lastPushed = s_ringTotalPushed.load(std::memory_order_acquire);
  uint32_t lastAdvanceMs = millis();
  while (s_ttsWorkerActive.load(std::memory_order_acquire)) {
    uint32_t now = millis();
    size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
    if (curPushed != lastPushed) {
      lastPushed = curPushed;
      lastAdvanceMs = now;
    } else if (!cancelRequest && !ttsIsCancelOnly() &&
               (uint32_t)(now - lastAdvanceMs) >= kStallAbortMs) {
      Serial.println("[TTS] stall cancel scope=tts_only");
      ttsSetCancelOnly(true);
      s_ttsWorkerStop.store(true, std::memory_order_release);
      if (s_ttsWorkSem)
        xSemaphoreGive(s_ttsWorkSem);
      lastAdvanceMs = now;
    } else if ((cancelRequest || ttsIsCancelOnly()) &&
               (uint32_t)(now - lastAdvanceMs) >= kStallAbortMs) {
      Serial.println("[TTS] WARN: fetch worker did not exit after cancel");
      break;
    }
    lastProgressAt = now;
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

void streamSentenceCallback(const String &sentence, bool isFinal) {
  // a. If cancelRequest is true -> clear pending, return.
  if (cancelRequest) {
    streamSpk.clearPending();
    ttsQueueClear();
    return;
  }

  // b. If sentence is empty -> return.
  if (sentence.length() == 0) {
    return;
  }

  {
    String cleaned = stripAudioCues(stripRobotTags(sentence));
    if (cleaned.length() > 0) {
      if (s_turnStreamAccumulated.length() > 0) {
        s_turnStreamAccumulated.appendStrict(" ", 1, "turn_accum_sep",
                                             StreamSpeakerState::kMaxPendingBytes);
      }
      s_turnStreamAccumulated.appendStrict(cleaned.c_str(), cleaned.length(),
                                           "turn_accum",
                                           StreamSpeakerState::kMaxPendingBytes);
    }
  }

  // Decide heap mode ONCE per question at the first sentence:
  if (!streamSpk.heapDecided) {
    uint32_t maxAlloc = ESP.getMaxAllocHeap();
    uint32_t freePsram = ESP.getFreePsram();
    streamSpk.heapOk =
        psramFound() ? ((freePsram >= 65536UL) && (maxAlloc >= KIWI_VOICE_MIN_MAXBLK))
                     : (maxAlloc >= STREAM_TTS_MIN_MAX_ALLOC);
    streamSpk.heapDecided = true;
    if (!streamSpk.heapOk) {
      Serial.printf("[HEAP] sequential mode, maxblk=%lu\n",
                    (unsigned long)maxAlloc);
    } else {
      KLOG_DEBUG("[STREAM] maxAlloc=%u psram=%u heapOk=%d\n",
                    (unsigned)maxAlloc, (unsigned)freePsram,
                    streamSpk.heapOk ? 1 : 0);
    }
  }

  if (!streamSpk.heapOk) {
    streamSpk.appendPending(sentence);
    return;
  }

  // On Gemini TTS (generative LLM-TTS) OR story/long answers, finish the full LLM
  // reply (including any continuation) before starting TTS so requests never collide.
  const bool isGeminiTts = (ttsProvider == "gemini" || ttsProvider == "google");
  const bool serializeFullReply =
      isGeminiTts || isLlmStoryMode() || isLlmLongMode();
  if (serializeFullReply) {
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
        !streamSpk.firstSpoken.load(std::memory_order_acquire) &&
        !streamSpk.ttsFailed.load(std::memory_order_acquire)) {
      if (!ttsIsTurnStreamOpen()) {
        ttsTurnStreamBegin();
      }
      if (ttsIsTurnStreamOpen()) {
        robotStateDesc = "Speaking...";
        if (lastLatLlmMs == 0) {
          lastLatLlmMs = millis() - streamSpk.questionStartedAt;
        }
        uint32_t spawnTurnId = s_streamTurnId.load(std::memory_order_acquire);
        s_ttsWorkerStop.store(false, std::memory_order_release);
        s_ttsWorkerActive.store(true, std::memory_order_release);
        BaseType_t ok = xTaskCreatePinnedToCore(
            ttsFetchWorkerTask, "tts_fetch", 8192,
            (void *)(uintptr_t)spawnTurnId, 2, nullptr, 0);
        if (ok != pdPASS) {
          s_ttsWorkerActive.store(false, std::memory_order_release);
        }
      }
    }
    if (s_ttsWorkerActive.load(std::memory_order_acquire)) {
      // Backpressure: wait while queue is near full OR audio ring > 9000ms
      while (!cancelRequest && s_ttsWorkerActive.load(std::memory_order_acquire)) {
        size_t qNow = ttsQueueLen();
        bool ringBusy = ttsIsTurnStreamOpen() && (ttsTurnBufferedMs() > 9000UL);
        if (!ringBusy && qNow + sentence.length() + 1 <= StreamSpeakerState::kMaxPendingBytes)
          break;
        xSemaphoreGive(s_ttsWorkSem);
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(15));
        qNow = ttsQueueLen();
        if (!ringBusy && qNow < 2048)
          break;
      }
      if (cancelRequest) {
        s_psramPartsDropped.fetch_add(1, std::memory_order_relaxed);
        return;
      }
      ttsQueueAppend(sentence);
      xSemaphoreGive(s_ttsWorkSem);
      return;
    }
  } else if (s_ttsWorkerActive.load(std::memory_order_acquire)) {
    while (!cancelRequest && s_ttsWorkerActive.load(std::memory_order_acquire)) {
      size_t qNow = ttsQueueLen();
      if (qNow + sentence.length() + 1 <= StreamSpeakerState::kMaxPendingBytes)
        break;
      xSemaphoreGive(s_ttsWorkSem);
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(15));
      qNow = ttsQueueLen();
      if (qNow < 2048)
        break;
    }
    if (cancelRequest)
      return;
    ttsQueueAppend(sentence);
    xSemaphoreGive(s_ttsWorkSem);
    return;
  }

  // Never start overlapping TTS while another fetch is actively encoding
  if (streamSpk.ttsInProgress.load(std::memory_order_acquire)) {
    streamSpk.appendPending(sentence);
    return;
  }

  // First sentence (whether mid-stream OR single-sentence isFinal): start
  // overlapped PSRAM turn audio ring immediately without blocking on playback!
  if (!streamSpk.firstSpoken.load(std::memory_order_acquire)) {
    if (!psramFound() && ESP.getMaxAllocHeap() < STREAM_TTS_MIN_MAX_ALLOC) {
      Serial.printf("[STREAM] Contiguous heap low for first sentence (%u < "
                    "%u). Deferring.\n",
                    (unsigned)ESP.getMaxAllocHeap(),
                    (unsigned)STREAM_TTS_MIN_MAX_ALLOC);
      streamSpk.appendPending(sentence);
      return;
    }

    const bool usePendingForFirst =
        isFinal || (isGeminiTts && streamSpk.pendingLength() > 0);
    String firstText;
    if (usePendingForFirst) {
      streamSpk.appendPending(sentence);
      firstText = streamSpk.takePending();
    } else {
      firstText = sentence;
    }

    robotStateDesc = "Speaking...";

    if (lastLatLlmMs == 0) {
      lastLatLlmMs = millis() - streamSpk.questionStartedAt;
    }
    uint32_t ttsStartAt = millis();
    if (psramFound() && !ttsIsTurnStreamOpen()) {
      ttsTurnStreamBegin();
    }

    streamSpk.ttsInProgress.store(true, std::memory_order_release);
    String remaining;
    bool anySegSpoken = false;
    bool ok =
        speakExpressiveSegments(firstText, false, &remaining, &anySegSpoken, true);
    streamSpk.ttsInProgress.store(false, std::memory_order_release);
    if (ok || anySegSpoken) {
      streamSpk.firstSpoken.store(true, std::memory_order_release);
    }
    if ((ok || anySegSpoken) && lastLatTtsMs == 0) {
      lastLatTtsMs = millis() - ttsStartAt;
      lastLatTotalMs = lastLatRecMs + lastLatSttMs + lastLatLlmMs + lastLatTtsMs;
    }

    if (anySegSpoken) {
      streamSpk.anySpoken.store(true, std::memory_order_release);
    }
    if (!ok) {
      streamSpk.ttsFailed.store(true, std::memory_order_release);
      if (!anySegSpoken && ttsIsTurnStreamOpen()) {
        ttsTurnStreamEnd();
      }
      if (!usePendingForFirst) {
        String appendRem = remaining.length() > 0 ? remaining : sentence;
        streamSpk.appendPending(appendRem);
      } else if (remaining.length() > 0) {
        streamSpk.setPending(remaining);
      }
    }
    return;
  }

  if (isFinal) {
    streamSpk.appendPending(sentence);
    return;
  }

  // Later sentences: flush once ~150 chars accumulate OR when PSRAM ring dips
  // below ~8.0s so sentence 2+ plays with zero gap without stalling LLM stream.
  streamSpk.appendPending(sentence);

  const size_t pendLen = streamSpk.pendingLength();
  const size_t pendFlushLimit = KIWI_TTS_CHUNK_CHARS;
  const bool ringRunningLow = ttsIsTurnStreamOpen() &&
                              (ttsTurnBufferedMs() < 8000UL) &&
                              (pendLen >= 20);
  if (!streamSpk.ttsFailed.load(std::memory_order_acquire) &&
      (ringRunningLow || pendLen >= pendFlushLimit)) {
    if (cancelRequest) {
      streamSpk.clearPending();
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
    String batch = streamSpk.takePending();
    if (batch.length() == 0)
      return;
    streamSpk.ttsInProgress.store(true, std::memory_order_release);
    String remaining;
    bool anySegSpoken = false;
    bool ok = speakExpressiveSegments(batch, false, &remaining,
                                      &anySegSpoken, true);
    streamSpk.ttsInProgress.store(false, std::memory_order_release);

    if (anySegSpoken) {
      streamSpk.anySpoken.store(true, std::memory_order_release);
    }
    if (!ok) {
      streamSpk.ttsFailed.store(true, std::memory_order_release);
      if (remaining.length() > 0) {
        streamSpk.setPending(remaining);
      }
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

