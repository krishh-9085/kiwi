#include "ai/tts/AiTtsService.h"
#include "ai/llm/AiLlmService.h"
#include "core/KiwiLog.h"
#include "ai/shared/AiTransport.h"
#include "ai/shared/AiTextTools.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/BehaviorConfig.h"
#include "config/RootCaBundle.h"
#include "core/PsramUtils.h"
#include "core/Timing.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "face/FaceEngine.h"
#include "face/emotions/MoodState.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include "behavior/interaction/InteractionManager.h"
#include <WiFiClientSecure.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "ai/tts/AiTtsInternal.h"

// Unified shared audio buffers with PSRAM dynamic scaling (zero idle internal SRAM waste)
int16_t *ttsPrebuf = nullptr;
uint8_t *ttsRbuf = nullptr;
size_t ttsPrebufMax = 0;
size_t ttsRbufMax = 0;

// PSRAM Async PCM Ring Buffer + Keep-Alive TLS Session (0ms inter-chunk gap)
static constexpr size_t kPcmRingSamples = 327680;         // ~20.5s @ 16kHz = 640 KB PSRAM
static constexpr size_t kPcmRingFallbackSamples = 229376; // ~14.3s fallback if PSRAM tight
static size_t s_ringCapSamples = kPcmRingSamples;
static int16_t *s_pcmRing = nullptr;
static std::atomic<bool> s_nextSessionLongMode{false};
static std::atomic<size_t> s_ringHead{0};
static std::atomic<size_t> s_ringTail{0};
static std::atomic<bool> s_ringEof{false};
static std::atomic<bool> s_asyncActive{false};
std::atomic<bool> s_turnStreamMode{false};
std::atomic<size_t> s_ringTotalPushed{0};
static std::atomic<size_t> s_ringTotalPopped{0};
static TaskHandle_t s_asyncTask = nullptr;
static uint32_t s_asyncPrevFaceMs = FACE_FRAME_MS_ACTIVE;

struct TurnEmotionCue {
  size_t atSample;
  Emotion emo;
};
static constexpr size_t kEmoQueueCap = 16;
static TurnEmotionCue s_emoQueue[kEmoQueueCap];
static size_t s_emoHead = 0;
static size_t s_emoTail = 0;
portMUX_TYPE s_emoMux = portMUX_INITIALIZER_UNLOCKED;
TtsTimelineCue s_pendingTimeline[8];
int s_pendingTimelineCount = 0;

void ttsSetPendingTimelineCues(const TtsTimelineCue *cues, int count) {
  taskENTER_CRITICAL(&s_emoMux);
  s_pendingTimelineCount = 0;
  if (cues && count > 0) {
    int lim = (count > 8) ? 8 : count;
    for (int i = 0; i < lim; i++) {
      float p = cues[i].progress01;
      if (p < 0.0f) p = 0.0f;
      if (p > 1.0f) p = 1.0f;
      s_pendingTimeline[s_pendingTimelineCount++] = {p, cues[i].emo};
    }
  }
  taskEXIT_CRITICAL(&s_emoMux);
}

TtsProsody ttsComputeProsodyForMood(Emotion e, float valence, float arousal) {
  TtsProsody p;
  if (!isfinite(valence)) valence = 0.0f;
  if (!isfinite(arousal)) arousal = 0.3f;

  // Base rate from continuous arousal (0.90..1.15)
  float rate = 1.0f + (arousal - 0.40f) * 0.18f;
  float pitch = valence * 1.2f;

  switch (e) {
  case EMOTION_EXCITED:
  case EMOTION_PARTY:
  case EMOTION_LAUGHING:
    rate = fmaxf(rate, 1.08f);
    pitch = fmaxf(pitch, 1.2f);
    break;
  case EMOTION_HAPPY:
  case EMOTION_CUTE:
  case EMOTION_HEARTS:
  case EMOTION_CARING:
    rate = fmaxf(rate, 1.03f);
    pitch = fmaxf(pitch, 0.8f);
    break;
  case EMOTION_SAD:
  case EMOTION_CRYING:
  case EMOTION_BORED:
  case EMOTION_SLEEPING:
  case EMOTION_TIRED:
  case EMOTION_CALM:
    rate = fminf(rate, 0.93f);
    pitch = fminf(pitch, -1.2f);
    break;
  case EMOTION_ANGRY:
    rate = fmaxf(rate, 1.06f);
    pitch = fminf(pitch, -0.6f);
    break;
  default:
    break;
  }

  if (rate < 0.90f) rate = 0.90f;
  if (rate > 1.15f) rate = 1.15f;
  if (pitch < -2.0f) pitch = -2.0f;
  if (pitch > 2.0f) pitch = 2.0f;
  p.rateScale = rate;
  p.pitchSemitones = pitch;
  return p;
}

TtsProsody ttsGetCurrentProsody() {
  Mood m = moodGetCurrent();
  return ttsComputeProsodyForMood(currentEmotion.load(), m.valence, m.arousal);
}

static std::atomic<uint32_t> s_emoDroppedCount{0};
static uint32_t s_lastEmoDropLogAt = 0;

void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo) {
  bool dropped = false;
  uint32_t totalDropped = 0;
  taskENTER_CRITICAL(&s_emoMux);
  size_t count = (s_emoHead >= s_emoTail)
                     ? (s_emoHead - s_emoTail)
                     : (kEmoQueueCap - s_emoTail + s_emoHead);
  if (count >= kEmoQueueCap - 1) {
    // F85: queue full — drop the furthest-future cue if new cue is earlier, else drop new cue
    size_t lastIdx = (s_emoHead == 0) ? (kEmoQueueCap - 1) : (s_emoHead - 1);
    if (atSample < s_emoQueue[lastIdx].atSample) {
      s_emoQueue[lastIdx] = {atSample, emo};
      // Bubble new entry into sorted order by atSample
      size_t cur = lastIdx;
      while (cur != s_emoTail) {
        size_t prev = (cur == 0) ? (kEmoQueueCap - 1) : (cur - 1);
        if (s_emoQueue[prev].atSample <= s_emoQueue[cur].atSample)
          break;
        TurnEmotionCue tmp = s_emoQueue[prev];
        s_emoQueue[prev] = s_emoQueue[cur];
        s_emoQueue[cur] = tmp;
        cur = prev;
      }
    }
    dropped = true;
    totalDropped = s_emoDroppedCount.fetch_add(1, std::memory_order_relaxed) + 1;
  } else {
    // Insert sorted by atSample so an out-of-order future cue never blocks due cues
    size_t cur = s_emoHead;
    s_emoQueue[cur] = {atSample, emo};
    s_emoHead = (s_emoHead + 1) % kEmoQueueCap;
    while (cur != s_emoTail) {
      size_t prev = (cur == 0) ? (kEmoQueueCap - 1) : (cur - 1);
      if (s_emoQueue[prev].atSample <= s_emoQueue[cur].atSample)
        break;
      TurnEmotionCue tmp = s_emoQueue[prev];
      s_emoQueue[prev] = s_emoQueue[cur];
      s_emoQueue[cur] = tmp;
      cur = prev;
    }
  }
  taskEXIT_CRITICAL(&s_emoMux);
  if (dropped) {
    uint32_t now = millis();
    if (s_lastEmoDropLogAt == 0 || (uint32_t)(now - s_lastEmoDropLogAt) >= 2000UL) {
      s_lastEmoDropLogAt = now;
      Serial.printf("[TTS] WARN: emotion cue queue full (dropped=%lu)\n",
                    (unsigned long)totalDropped);
    }
  }
}

static void flushDueTurnEmotions(size_t playedSamples) {
  uint32_t dueCount = 0;
  Emotion dueEmo = EMOTION_SPEAKING;
  taskENTER_CRITICAL(&s_emoMux);
  while (s_emoTail != s_emoHead &&
         s_emoQueue[s_emoTail].atSample <= playedSamples) {
    dueEmo = s_emoQueue[s_emoTail].emo;
    s_emoTail = (s_emoTail + 1) % kEmoQueueCap;
    dueCount++;
  }
  taskEXIT_CRITICAL(&s_emoMux);
  if (dueCount > 1) {
    Serial.printf("[TTS] WARN: %lu emotion cues due at once; applied latest (%lu skipped)\n",
                  (unsigned long)dueCount, (unsigned long)(dueCount - 1));
  }
  if (dueCount > 0) {
    setEmotion(dueEmo);
  }
}

static inline size_t ttsRingUsed() {
  size_t h = s_ringHead.load(std::memory_order_acquire);
  size_t t = s_ringTail.load(std::memory_order_acquire);
  return (h >= t) ? (h - t) : (s_ringCapSamples - t + h);
}

bool ttsIsAsyncActive() {
  return s_asyncActive.load(std::memory_order_acquire);
}

// Producer-side silence trimming so ring_ms always reflects real playable audio.
static constexpr int32_t kProdSilenceThresh = 40;          // ~ -58 dBFS
static constexpr uint32_t kProdLeadingKeepSamples = 640;   // 40 ms @ 16 kHz
static constexpr uint32_t kProdPauseKeepSamples = 9600;    // 600 ms @ 16 kHz
static bool s_prodSpeechStarted = false;
static uint32_t s_prodSilentRun = 0;
static std::atomic<uint32_t> s_prodSilenceDropped{0};
static std::atomic<uint32_t> s_prodMaxSilentRun{0};
static std::atomic<uint32_t> s_chunkDroppedSamples{0};
static std::atomic<uint32_t> s_turnDroppedSamples{0};
static std::atomic<uint32_t> s_lastRingFullAt{0};
static std::atomic<int> s_activeSpeakProducers{0};
static std::atomic<bool> s_turnFirstChunkDispatched{false};
static std::atomic<bool> s_turnFirstPcmLogged{false};
static std::atomic<uint32_t> s_turnQuestionStartedAt{0};
static std::atomic<uint32_t> s_fetchStartMs{0};
static std::atomic<bool> s_fetchFirstPcmRecorded{false};
static std::atomic<uint32_t> s_lastTtsFetchMs{0};
static std::atomic<uint32_t> s_ttsDroppedBytes{0};
static std::atomic<uint32_t> s_ttsRemainderRetries{0};
static std::atomic<bool> s_ttsCancelOnly{false};

void ttsMarkFetchStart() {
  s_fetchStartMs.store(millis(), std::memory_order_release);
  s_fetchFirstPcmRecorded.store(false, std::memory_order_release);
}

uint32_t ttsGetLastFetchMs() {
  return s_lastTtsFetchMs.load(std::memory_order_acquire);
}

void ttsAddDroppedBytes(uint32_t n) {
  if (n > 0)
    s_ttsDroppedBytes.fetch_add(n, std::memory_order_relaxed);
}

uint32_t ttsGetDroppedBytes() {
  return s_ttsDroppedBytes.load(std::memory_order_acquire);
}

void ttsRecordRemainderRetry() {
  s_ttsRemainderRetries.fetch_add(1, std::memory_order_relaxed);
}

uint32_t ttsGetRemainderRetries() {
  return s_ttsRemainderRetries.load(std::memory_order_acquire);
}

void ttsSetCancelOnly(bool on) {
  s_ttsCancelOnly.store(on, std::memory_order_release);
}

bool ttsIsCancelOnly() {
  return s_ttsCancelOnly.load(std::memory_order_acquire);
}

bool ttsIsAsyncPlayerAlive() {
  return (s_asyncTask != nullptr || s_asyncActive.load(std::memory_order_acquire));
}

void ttsMarkQuestionStartedAt(uint32_t startedAt) {
  s_turnQuestionStartedAt.store(startedAt, std::memory_order_release);
  s_turnFirstPcmLogged.store(false, std::memory_order_release);
}

void ttsProducerEnter() {
  s_activeSpeakProducers.fetch_add(1, std::memory_order_acq_rel);
}

void ttsProducerExit() {
  int prev = s_activeSpeakProducers.fetch_sub(1, std::memory_order_acq_rel);
  if (prev <= 0) {
    s_activeSpeakProducers.store(0, std::memory_order_release);
  }
}

int ttsGetActiveSpeakProducers() {
  return s_activeSpeakProducers.load(std::memory_order_acquire);
}

bool ttsTakeTurnFirstChunkFlag() {
  return !s_turnFirstChunkDispatched.exchange(true, std::memory_order_acq_rel);
}

void ttsRingResetChunkDropped() {
  s_chunkDroppedSamples.store(0, std::memory_order_relaxed);
}

uint32_t ttsRingTakeChunkDropped() {
  return s_chunkDroppedSamples.exchange(0, std::memory_order_relaxed);
}

uint32_t ttsRingGetTotalDropped() {
  return s_turnDroppedSamples.load(std::memory_order_acquire);
}

bool ttsRingPushSample(int16_t s) {
  int32_t absRaw = (s < 0) ? -(int32_t)s : (int32_t)s;
  if (!s_prodSpeechStarted) {
    if (absRaw > kProdSilenceThresh) {
      s_prodSpeechStarted = true;
      s_prodSilentRun = 0;
    } else if (++s_prodSilentRun > kProdLeadingKeepSamples) {
      s_prodSilenceDropped.fetch_add(1, std::memory_order_relaxed);
      return true;
    }
  } else if (absRaw <= kProdSilenceThresh) {
    if (++s_prodSilentRun > s_prodMaxSilentRun.load(std::memory_order_relaxed)) {
      s_prodMaxSilentRun.store(s_prodSilentRun, std::memory_order_relaxed);
    }
    if (s_prodSilentRun > kProdPauseKeepSamples) {
      s_prodSilenceDropped.fetch_add(1, std::memory_order_relaxed);
      return true;
    }
  } else {
    s_prodSilentRun = 0;
  }

  while (!cancelRequest && s_asyncActive.load(std::memory_order_acquire)) {
    size_t h = s_ringHead.load(std::memory_order_relaxed);
    size_t nextH = (h + 1 == s_ringCapSamples) ? 0 : (h + 1);
    size_t t = s_ringTail.load(std::memory_order_acquire);
    if (nextH != t) {
      s_pcmRing[h] = s;
      s_ringHead.store(nextH, std::memory_order_release);
      s_ringTotalPushed.fetch_add(1, std::memory_order_release);
      if (!s_fetchFirstPcmRecorded.exchange(true, std::memory_order_acq_rel)) {
        uint32_t fStart = s_fetchStartMs.load(std::memory_order_acquire);
        if (fStart != 0) {
          s_lastTtsFetchMs.store((uint32_t)(millis() - fStart),
                                 std::memory_order_release);
        }
      }
      if (!s_turnFirstPcmLogged.exchange(true, std::memory_order_acq_rel)) {
        uint32_t qStart =
            s_turnQuestionStartedAt.load(std::memory_order_acquire);
        if (qStart != 0) {
          Serial.printf("[LATENCY] question->first_audio=%lu ms\n",
                        (unsigned long)(millis() - qStart));
        }
      }
      return true;
    }
    s_lastRingFullAt.store(millis(), std::memory_order_release);
    static uint32_t s_lastRingFullUiPump = 0;
    uint32_t nowPump = millis();
    if (nowPump - s_lastRingFullUiPump >= 100UL) {
      serviceUi();
      s_lastRingFullUiPump = nowPump;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  if (!cancelRequest && !s_asyncActive.load(std::memory_order_acquire)) {
    static uint32_t s_lastInactivePushWarnAt = 0;
    uint32_t now = millis();
    if (s_lastInactivePushWarnAt == 0 ||
        (uint32_t)(now - s_lastInactivePushWarnAt) >= 2000UL) {
      s_lastInactivePushWarnAt = now;
      Serial.println("[TTS] WARN: ring push with inactive session");
    }
    spkPushSample(s);
    return true;
  }
  s_chunkDroppedSamples.fetch_add(1, std::memory_order_relaxed);
  s_turnDroppedSamples.fetch_add(1, std::memory_order_relaxed);
  return false;
}

size_t ttsRingPushBlock(const int16_t *samples, size_t count,
                        uint32_t *outBlockedMs) {
  if (!samples || count == 0)
    return 0;

  // Apply identical producer-side silence trim into a compact filtered view.
  int16_t keptBuf[512];
  size_t totalPushed = 0;
  size_t idx = 0;
  while (idx < count) {
    size_t kept = 0;
    while (idx < count && kept < 512) {
      int16_t s = samples[idx++];
      int32_t absRaw = (s < 0) ? -(int32_t)s : (int32_t)s;
      if (!s_prodSpeechStarted) {
        if (absRaw > kProdSilenceThresh) {
          s_prodSpeechStarted = true;
          s_prodSilentRun = 0;
        } else if (++s_prodSilentRun > kProdLeadingKeepSamples) {
          s_prodSilenceDropped.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
      } else if (absRaw <= kProdSilenceThresh) {
        if (++s_prodSilentRun >
            s_prodMaxSilentRun.load(std::memory_order_relaxed)) {
          s_prodMaxSilentRun.store(s_prodSilentRun, std::memory_order_relaxed);
        }
        if (s_prodSilentRun > kProdPauseKeepSamples) {
          s_prodSilenceDropped.fetch_add(1, std::memory_order_relaxed);
          continue;
        }
      } else {
        s_prodSilentRun = 0;
      }
      keptBuf[kept++] = s;
    }

    size_t off = 0;
    while (off < kept && !cancelRequest &&
           s_asyncActive.load(std::memory_order_acquire)) {
      size_t h = s_ringHead.load(std::memory_order_relaxed);
      size_t t = s_ringTail.load(std::memory_order_acquire);
      size_t freeSpace = (h >= t) ? (s_ringCapSamples - 1 - (h - t))
                                  : (t - h - 1);
      if (freeSpace > 0) {
        size_t take = kept - off;
        if (take > freeSpace)
          take = freeSpace;
        for (size_t k = 0; k < take; k++) {
          s_pcmRing[h] = keptBuf[off + k];
          if (++h == s_ringCapSamples)
            h = 0;
        }
        s_ringHead.store(h, std::memory_order_release);
        s_ringTotalPushed.fetch_add(take, std::memory_order_release);
        if (!s_fetchFirstPcmRecorded.exchange(true, std::memory_order_acq_rel)) {
          uint32_t fStart = s_fetchStartMs.load(std::memory_order_acquire);
          if (fStart != 0) {
            s_lastTtsFetchMs.store((uint32_t)(millis() - fStart),
                                   std::memory_order_release);
          }
        }
        if (!s_turnFirstPcmLogged.exchange(true, std::memory_order_acq_rel)) {
          uint32_t qStart =
              s_turnQuestionStartedAt.load(std::memory_order_acquire);
          if (qStart != 0) {
            Serial.printf("[LATENCY] question->first_audio=%lu ms\n",
                          (unsigned long)(millis() - qStart));
          }
        }
        off += take;
        totalPushed += take;
        continue;
      }
      uint32_t blockStart = millis();
      s_lastRingFullAt.store(blockStart, std::memory_order_release);
      static uint32_t s_lastRingFullUiPump = 0;
      if (blockStart - s_lastRingFullUiPump >= 100UL) {
        serviceUi();
        s_lastRingFullUiPump = blockStart;
      }
      vTaskDelay(pdMS_TO_TICKS(2));
      if (outBlockedMs) {
        *outBlockedMs += (uint32_t)(millis() - blockStart);
      }
    }

    if (off < kept) {
      if (!cancelRequest && !s_asyncActive.load(std::memory_order_acquire)) {
        for (size_t k = off; k < kept; k++) {
          spkPushSample(keptBuf[k]);
        }
        totalPushed += (kept - off);
      } else {
        uint32_t dropped = (uint32_t)(kept - off);
        s_chunkDroppedSamples.fetch_add(dropped, std::memory_order_relaxed);
        s_turnDroppedSamples.fetch_add(dropped, std::memory_order_relaxed);
      }
    }
  }
  return totalPushed;
}

extern uint32_t spkGetDroppedBytes();
extern uint32_t spkGetSilenceDroppedSamples();
extern uint32_t spkGetMaxSilentRunMs();

static std::atomic<bool> s_pendingSpeakingDesc{false};
static std::atomic<uint32_t> s_lastTurnUnderruns{0};
static std::atomic<size_t> s_startCushionSamples{19200};
static std::atomic<uint32_t> s_prevTurnUnderruns{0};
static std::atomic<bool> s_havePrevTurnStats{false};

uint32_t ttsGetLastTurnUnderruns() {
  return s_lastTurnUnderruns.load(std::memory_order_acquire);
}

static void pcmRingPlayerTask(void *) {
  static constexpr size_t kRebufferResumeSamples =
      (size_t)(((uint64_t)800UL * (uint64_t)SAMPLE_RATE) / 1000ULL); // 800ms (12800 samples @ 16kHz) rebuffer resume
  static constexpr uint32_t kPlayerWatchdogMs = 30000UL;
  const size_t startCushion =
      s_startCushionSamples.load(std::memory_order_acquire);
  uint32_t lastActivityMs = millis();
  size_t lastSeenPushed = s_ringTotalPushed.load(std::memory_order_acquire);
  bool watchdogFired = false;
  uint32_t perfWaitMs = 0;
  uint32_t perfWriteMs = 0;
  uint32_t perfEmotionMs = 0;
  uint32_t cushionWaitStart = millis();

  while (!cancelRequest && !s_ttsCancelOnly.load(std::memory_order_acquire)) {
    size_t used = ttsRingUsed();
    size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
    if (curPushed != lastSeenPushed) {
      lastSeenPushed = curPushed;
      lastActivityMs = millis();
    }
    if (used >= startCushion ||
        s_ringEof.load(std::memory_order_acquire)) {
      break;
    }
    if ((uint32_t)(millis() - lastActivityMs) >= kPlayerWatchdogMs) {
      Serial.println("[TTS] WARN: player watchdog exit, no data/EOF for 30s");
      watchdogFired = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  perfWaitMs += (uint32_t)(millis() - cushionWaitStart);

  bool didPlay = false;
  bool rebuffering = false;
  uint32_t perfMinBufMs = 0xFFFFFFFFUL;
  uint32_t perfUnderruns = 0;
  uint32_t perfUnderrunMs = 0;
  uint32_t perfUnderrunStart = 0;
  uint32_t lastBatchAt = 0;
  uint32_t maxBatchGapMs = 0;
  // F45: defer String global robotStateDesc write from Core 0 player task to main task
  if (!cancelRequest && !s_ttsCancelOnly.load(std::memory_order_acquire) &&
      !watchdogFired && ttsRingUsed() > 0) {
    didPlay = true;
    lastActivityMs = millis();
    s_pendingSpeakingDesc.store(true, std::memory_order_release);
    flushDueTurnEmotions(0);
    if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_THINKING) {
      setEmotion(EMOTION_SPEAKING);
    }
    spkBeginSpeech();
    uint32_t qStart = s_turnQuestionStartedAt.load(std::memory_order_acquire);
    if (qStart != 0) {
      Serial.printf("[LATENCY] question->speaker_start=%lu ms cushion_ms=%lu buffered_ms=%lu\n",
                    (unsigned long)(millis() - qStart),
                    (unsigned long)(startCushion / 16UL),
                    (unsigned long)(ttsRingUsed() / 16UL));
    }
    while (!cancelRequest && !s_ttsCancelOnly.load(std::memory_order_acquire)) {
      size_t t = s_ringTail.load(std::memory_order_relaxed);
      size_t h = s_ringHead.load(std::memory_order_acquire);
      size_t used = (h >= t) ? (h - t) : (s_ringCapSamples - t + h);
      if (t == h) {
        if (s_ringEof.load(std::memory_order_acquire))
          break;
        const bool producerActive =
            (ttsIsFetchWorkerActive() || ttsGetActiveSpeakProducers() > 0);
        size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
        if (curPushed != lastSeenPushed) {
          lastSeenPushed = curPushed;
          lastActivityMs = millis();
        } else if ((uint32_t)(millis() - lastActivityMs) >= kPlayerWatchdogMs) {
          Serial.println("[TTS] WARN: player watchdog exit, no data/EOF for 30s");
          watchdogFired = true;
          break;
        }
        if (perfUnderrunStart == 0 && producerActive) {
          perfUnderrunStart = millis();
          perfUnderruns++;
          s_lastTurnUnderruns.store(perfUnderruns, std::memory_order_release);
        }
        rebuffering = true;
        decaySpeechAmplitude(0.85f);
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      if (rebuffering) {
        const bool eof = s_ringEof.load(std::memory_order_acquire);
        const bool producerActive =
            (ttsIsFetchWorkerActive() || ttsGetActiveSpeakProducers() > 0);
        if (!eof && producerActive && used < kRebufferResumeSamples) {
          size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
          if (curPushed != lastSeenPushed) {
            lastSeenPushed = curPushed;
            lastActivityMs = millis();
          } else if ((uint32_t)(millis() - lastActivityMs) >= kPlayerWatchdogMs) {
            Serial.println("[TTS] WARN: player watchdog exit, no data/EOF for 30s");
            watchdogFired = true;
            break;
          }
          decaySpeechAmplitude(0.85f);
          vTaskDelay(pdMS_TO_TICKS(2));
          continue;
        }
        Serial.printf("[TTS] rebuffer resume ring_ms=%lu producer_active=%d\n",
                      (unsigned long)(((uint64_t)used * 1000ULL) / (uint64_t)SAMPLE_RATE),
                      producerActive ? 1 : 0);
        rebuffering = false;
      }
      bool underrunRecoveredThisIter = false;
      if (perfUnderrunStart != 0) {
        uint32_t stallDur = (uint32_t)(millis() - perfUnderrunStart);
        perfUnderrunMs += stallDur;
        perfWaitMs += stallDur;
        perfUnderrunStart = 0;
        underrunRecoveredThisIter = true;
      }
      uint32_t bufMs = (uint32_t)((used * 1000UL) / 16000UL);
      if (bufMs < perfMinBufMs)
        perfMinBufMs = bufMs;
      size_t batch = 0;
      uint32_t writeT0 = millis();
      while (t != h && batch < 1024 && !cancelRequest) {
        int16_t sample = s_pcmRing[t];
        spkPushSample(sample);
        t = (t + 1 == s_ringCapSamples) ? 0 : (t + 1);
        batch++;
      }
      perfWriteMs += (uint32_t)(millis() - writeT0);
      s_ringTail.store(t, std::memory_order_release);
      size_t popped = s_ringTotalPopped.fetch_add(batch, std::memory_order_acq_rel) + batch;
      uint32_t emoT0 = millis();
      flushDueTurnEmotions(popped);
      perfEmotionMs += (uint32_t)(millis() - emoT0);
      lastActivityMs = millis();
      if (lastBatchAt != 0) {
        uint32_t batchGap = (uint32_t)(lastActivityMs - lastBatchAt);
        if (batchGap > maxBatchGapMs)
          maxBatchGapMs = batchGap;
        if (batchGap > 192UL && !underrunRecoveredThisIter) {
          // Count every audible batch gap > 192ms so underruns and underrun_ms agree.
          perfUnderruns++;
          perfUnderrunMs += batchGap;
          s_lastTurnUnderruns.store(perfUnderruns, std::memory_order_release);
        }
      }
      lastBatchAt = lastActivityMs;
      lastSeenPushed = s_ringTotalPushed.load(std::memory_order_acquire);
      lastProgressAt = lastActivityMs;
    }
  }

  if (didPlay) {
    if (cancelRequest) {
      spkAbortSpeech();
    } else {
      spkEndSpeech();
    }
    if (perfUnderrunStart != 0)
      perfUnderrunMs += (uint32_t)(millis() - perfUnderrunStart);
    s_prevTurnUnderruns.store(perfUnderruns, std::memory_order_release);
    s_havePrevTurnStats.store(true, std::memory_order_release);
    uint32_t minRingMs = (perfMinBufMs == 0xFFFFFFFFUL ? 0 : perfMinBufMs);
    Serial.printf("[TTS] player wait_ms=%lu write_ms=%lu emotion_ms=%lu min_ring_ms=%lu\n",
                  (unsigned long)perfWaitMs, (unsigned long)perfWriteMs,
                  (unsigned long)perfEmotionMs, (unsigned long)minRingMs);
    uint32_t prodSilDropped = s_prodSilenceDropped.load(std::memory_order_relaxed);
    uint32_t prodMaxSilMs = (uint32_t)(((uint64_t)s_prodMaxSilentRun.load(std::memory_order_relaxed) * 1000ULL) / 16000ULL);
    Serial.printf("[TTS] stats min_ring_ms=%lu max_batch_gap_ms=%lu dropped_bytes=%lu sil_dropped=%lu max_sil_ms=%lu underruns=%lu underrun_ms=%lu remainder_retries=%lu\n",
                  (unsigned long)minRingMs,
                  (unsigned long)maxBatchGapMs,
                  (unsigned long)(spkGetDroppedBytes() + s_ttsDroppedBytes.load(std::memory_order_acquire)),
                  (unsigned long)(prodSilDropped + spkGetSilenceDroppedSamples()),
                  (unsigned long)(prodMaxSilMs > spkGetMaxSilentRunMs() ? prodMaxSilMs : spkGetMaxSilentRunMs()),
                  (unsigned long)perfUnderruns,
                  (unsigned long)perfUnderrunMs,
                  (unsigned long)s_ttsRemainderRetries.load(std::memory_order_acquire));
    kiwiLogSpeaking(gPerfSpeakFirstAudioMs, (int)gPerfSpeakChunks,
                    perfUnderruns, perfUnderrunMs);
    gPerfSpeakFirstAudioMs = 0;
    gPerfSpeakChunks = 0;
  } else if (watchdogFired && isSpeechPlaying()) {
    spkEndSpeech();
  }
  if (watchdogFired && currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
  s_asyncTask = nullptr;
  s_asyncActive.store(false, std::memory_order_release);
  {
    static bool s_ttsPcmStackLogged = false;
    if (!s_ttsPcmStackLogged) {
      s_ttsPcmStackLogged = true;
      Serial.printf("[STACK] tts_pcm free=%u of 4096\n",
                    (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
    }
  }
  vTaskDeleteWithCaps(nullptr);
}

void ttsAsyncSetLongMode(bool longMode) {
  s_nextSessionLongMode.store(longMode, std::memory_order_release);
}

bool ttsAsyncBeginSession() {
  if (!psramFound())
    return false;
  if (s_asyncTask != nullptr || s_asyncActive.load(std::memory_order_acquire)) {
    uint32_t waitStart = millis();
    while ((s_asyncTask != nullptr || s_asyncActive.load(std::memory_order_acquire)) &&
           (uint32_t)(millis() - waitStart) < 2000UL) {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (s_asyncTask != nullptr || s_asyncActive.load(std::memory_order_acquire)) {
      Serial.println("[TTS] WARN: refusing new async session while old player is alive");
      return false;
    }
  }
  if (!s_pcmRing) {
    size_t freePs = ESP.getFreePsram();
    size_t wantBytes = kPcmRingSamples * sizeof(int16_t);
    size_t fallbackBytes = kPcmRingFallbackSamples * sizeof(int16_t);
    if (freePs >= wantBytes + 96000) {
      s_pcmRing = (int16_t *)kiwiPsramAlloc(wantBytes);
      if (s_pcmRing)
        s_ringCapSamples = kPcmRingSamples;
    }
    if (!s_pcmRing && freePs >= fallbackBytes + 96000) {
      s_pcmRing = (int16_t *)kiwiPsramAlloc(fallbackBytes);
      if (s_pcmRing) {
        s_ringCapSamples = kPcmRingFallbackSamples;
        Serial.println("[TTS] WARN: PSRAM tight, using 14s fallback ring");
      }
    }
    if (!s_pcmRing)
      return false;
  }
  Serial.printf("[TTS] ring_seconds=%lu\n",
                (unsigned long)(s_ringCapSamples / 16000UL));
  s_ringHead.store(0, std::memory_order_relaxed);
  s_ringTail.store(0, std::memory_order_relaxed);
  s_ringEof.store(false, std::memory_order_relaxed);
  s_ringTotalPushed.store(0, std::memory_order_relaxed);
  s_ringTotalPopped.store(0, std::memory_order_relaxed);
  s_chunkDroppedSamples.store(0, std::memory_order_relaxed);
  s_turnDroppedSamples.store(0, std::memory_order_relaxed);
  s_ttsDroppedBytes.store(0, std::memory_order_relaxed);
  s_ttsRemainderRetries.store(0, std::memory_order_relaxed);
  s_ttsCancelOnly.store(false, std::memory_order_release);
  s_turnFirstChunkDispatched.store(false, std::memory_order_release);
  s_turnFirstPcmLogged.store(false, std::memory_order_release);
  size_t chosenCushion = 19200; // 1200ms @ 16kHz default
  if (s_nextSessionLongMode.exchange(false, std::memory_order_acq_rel) ||
      isLlmStoryMode() || isLlmLongMode()) {
    chosenCushion =
        (size_t)(((uint64_t)6000UL * (uint64_t)SAMPLE_RATE) / 1000ULL); // 6000ms @ 16kHz for stories / long utterances
  } else if (s_havePrevTurnStats.load(std::memory_order_acquire) &&
             s_prevTurnUnderruns.load(std::memory_order_acquire) == 0) {
    chosenCushion = 9600; // 600ms @ 16kHz for quick single-line answers when clean
  }
  s_startCushionSamples.store(chosenCushion, std::memory_order_release);
  s_lastTurnUnderruns.store(0, std::memory_order_relaxed);
  s_prodSpeechStarted = false;
  s_prodSilentRun = 0;
  s_prodSilenceDropped.store(0, std::memory_order_relaxed);
  s_prodMaxSilentRun.store(0, std::memory_order_relaxed);
  taskENTER_CRITICAL(&s_emoMux);
  s_emoHead = 0;
  s_emoTail = 0;
  s_pendingTimelineCount = 0;
  taskEXIT_CRITICAL(&s_emoMux);
  s_asyncActive.store(true, std::memory_order_release);
  s_asyncPrevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  powerNotifyActivity();
  // Verified: pcmRingPlayerTask does not touch NVS, flash, OTA, or DMA-direct stack buffers.
  BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
      pcmRingPlayerTask, "tts_pcm", 4096, nullptr, 5, &s_asyncTask, 0,
      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (ok != pdPASS) {
    Serial.println("[HEAP] WARN: PSRAM alloc failed, tts_pcm stack, 4096");
    gFaceFrameMs = s_asyncPrevFaceMs;
    s_asyncTask = nullptr;
    s_asyncActive.store(false, std::memory_order_release);
    return false;
  }
  return true;
}

void ttsAsyncWaitPrefetchWindow() {
  uint32_t t0 = millis();
  // Dynamic fetch-latency-aware prefetch threshold:
  // keep a larger cushion (14s-16.5s on the 20s ring) so the next chunk starts
  // before the buffer drains too low or the Gnani keep-alive socket goes idle.
  const uint32_t lastFetchMs = s_lastTtsFetchMs.load(std::memory_order_acquire);
  uint32_t thresholdMs = 14000UL;
  if (lastFetchMs > 0) {
    thresholdMs = lastFetchMs + 12000UL;
    if (thresholdMs < 14000UL)
      thresholdMs = 14000UL;
    else if (thresholdMs > 16500UL)
      thresholdMs = 16500UL;
  }
  const size_t prefetchThreshold =
      (size_t)(((uint64_t)thresholdMs * (uint64_t)SAMPLE_RATE) / 1000ULL);
  const size_t startRingUsed = ttsRingUsed();
  Serial.printf("[TTS] prefetch ring_ms=%lu threshold_ms=%lu last_fetch_ms=%lu\n",
                (unsigned long)(((uint64_t)startRingUsed * 1000ULL) / (uint64_t)SAMPLE_RATE),
                (unsigned long)thresholdMs, (unsigned long)lastFetchMs);
  while (ttsIsAsyncActive() && ttsRingUsed() > prefetchThreshold && !cancelRequest) {
    if (s_pendingSpeakingDesc.exchange(false, std::memory_order_acq_rel)) {
      robotStateDesc = "Speaking...";
    }
    uint32_t now = millis();
    if ((uint32_t)(now - t0) >= 30000UL) {
      Serial.println("[TTS] WARN: ttsAsyncWaitPrefetchWindow timeout (30s)");
      break;
    }
    lastProgressAt = now;
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void ttsAsyncEndSession() {
  if (!ttsIsAsyncActive() && s_asyncTask == nullptr)
    return;

  static constexpr uint32_t kStallAbortMs = 25000UL;
  size_t lastPushed = s_ringTotalPushed.load(std::memory_order_acquire);
  size_t lastPopped = s_ringTotalPopped.load(std::memory_order_acquire);
  uint32_t lastRingFull = s_lastRingFullAt.load(std::memory_order_acquire);
  uint32_t lastAdvanceMs = millis();

  // Never set EOF while the fetch worker or any speakText producer is still active.
  while (ttsIsFetchWorkerActive() || ttsGetActiveSpeakProducers() > 0) {
    if (s_pendingSpeakingDesc.exchange(false, std::memory_order_acq_rel)) {
      robotStateDesc = "Speaking...";
    }
    size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
    size_t curPopped = s_ringTotalPopped.load(std::memory_order_acquire);
    uint32_t curRingFull = s_lastRingFullAt.load(std::memory_order_acquire);
    uint32_t now = millis();
    if (curPushed != lastPushed || curPopped != lastPopped ||
        curRingFull != lastRingFull) {
      lastPushed = curPushed;
      lastPopped = curPopped;
      lastRingFull = curRingFull;
      lastAdvanceMs = now;
    } else if (!cancelRequest && (uint32_t)(now - lastAdvanceMs) >= kStallAbortMs) {
      Serial.println("[TTS] WARN: fetch worker stalled 25s without progress; aborting session");
      s_ringEof.store(true, std::memory_order_release);
      break;
    }
    lastProgressAt = now;
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(8));
  }

  if (!ttsIsFetchWorkerActive() && ttsGetActiveSpeakProducers() == 0) {
    s_ringEof.store(true, std::memory_order_release);
  }

  // Wait for player drain using progress-based stall detection (never force-clear flags).
  lastAdvanceMs = millis();
  lastPushed = s_ringTotalPushed.load(std::memory_order_acquire);
  lastPopped = s_ringTotalPopped.load(std::memory_order_acquire);
  lastRingFull = s_lastRingFullAt.load(std::memory_order_acquire);
  while (s_asyncActive.load(std::memory_order_acquire) || s_asyncTask != nullptr) {
    if (s_pendingSpeakingDesc.exchange(false, std::memory_order_acq_rel)) {
      robotStateDesc = "Speaking...";
    }
    size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
    size_t curPopped = s_ringTotalPopped.load(std::memory_order_acquire);
    uint32_t curRingFull = s_lastRingFullAt.load(std::memory_order_acquire);
    uint32_t now = millis();
    if (curPushed != lastPushed || curPopped != lastPopped ||
        curRingFull != lastRingFull) {
      lastPushed = curPushed;
      lastPopped = curPopped;
      lastRingFull = curRingFull;
      lastAdvanceMs = now;
    } else if (!cancelRequest && (uint32_t)(now - lastAdvanceMs) >= kStallAbortMs) {
      Serial.println("[TTS] WARN: async player stalled 25s without progress; aborting session");
      s_ringEof.store(true, std::memory_order_release);
      lastAdvanceMs = now;
      break;
    } else if (cancelRequest && (uint32_t)(now - lastAdvanceMs) >= kStallAbortMs) {
      Serial.println("[TTS] WARN: async player still exiting after cancel; returning without force-clear");
      break;
    }
    lastProgressAt = now;
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(8));
  }
  gFaceFrameMs = s_asyncPrevFaceMs;
}

void ttsTurnStreamBegin() {
  if (!psramFound())
    return;
  s_turnStreamMode.store(true, std::memory_order_release);
  if (!ttsAsyncBeginSession()) {
    s_turnStreamMode.store(false, std::memory_order_release);
  }
}

void ttsTurnStreamEnd() {
  bool wasOpen = s_turnStreamMode.exchange(false, std::memory_order_acq_rel);
  bool wasActive = ttsIsAsyncActive();
  if (!wasOpen && !wasActive)
    return;
  ttsAsyncEndSession();
  if (!cancelRequest) {
    audioDrainRxDmaOnly();
    wakeWordSuppressUntil(millis() + 400UL);
  }
  if (currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
}

bool ttsIsTurnStreamOpen() {
  return s_turnStreamMode.load(std::memory_order_acquire) && ttsIsAsyncActive();
}

uint32_t ttsTurnBufferedMs() {
  if (!ttsIsTurnStreamOpen())
    return 0;
  return (uint32_t)((ttsRingUsed() * 1000ULL) / SAMPLE_RATE);
}

void ttsQueueTurnEmotion(Emotion emo) {
  if (!ttsIsTurnStreamOpen()) {
    setEmotion(emo);
    return;
  }
  size_t atSample = s_ringTotalPushed.load(std::memory_order_acquire);
  ttsQueueTurnEmotionAt(atSample, emo);
}

void initTtsBuffers() {
  if (ttsPrebuf && ttsRbuf)
    return;
  if (psramFound()) {
    if (!ttsPrebuf) {
      // 4000 samples = 250ms jitter cushion @ 16kHz in PSRAM
      int16_t *p = (int16_t *)kiwiPsramAlloc(4000 * sizeof(int16_t));
      if (p) {
        ttsPrebuf = p;
        ttsPrebufMax = 4000;
      }
    }
    if (!ttsRbuf) {
      // 16KB read chunk in PSRAM consumes large TLS bursts cleanly
      uint8_t *r = (uint8_t *)kiwiPsramAlloc(16384);
      if (r) {
        ttsRbuf = r;
        ttsRbufMax = 16384;
      }
    }
  }
  if (!ttsPrebuf) {
    ttsPrebuf = (int16_t *)malloc(2560 * sizeof(int16_t));
    if (ttsPrebuf) {
      ttsPrebufMax = 2560; // 160ms @ 16kHz SRAM fallback
      Serial.println("[TTS] WARN: ttsPrebuf fell back to internal SRAM (5120 B)");
    }
  }
  if (!ttsRbuf) {
    ttsRbuf = (uint8_t *)malloc(2048);
    if (ttsRbuf) {
      ttsRbufMax = 2048;
      Serial.println("[TTS] WARN: ttsRbuf fell back to internal SRAM (2048 B)");
    }
  }
}



// ============================================================
