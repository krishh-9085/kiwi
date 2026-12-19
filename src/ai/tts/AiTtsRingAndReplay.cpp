#include "ai/tts/AiTtsService.h"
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

// PSRAM 0ms Last-Reply Audio Replay
int16_t *s_replayPcm = nullptr;
static std::atomic<size_t> s_replaySamples{0};
std::atomic<size_t> s_replayWrite{0};
std::atomic<bool> s_replayCapturing{false};

// PSRAM Async PCM Ring Buffer + Keep-Alive TLS Session (0ms inter-chunk gap)
static constexpr size_t kPcmRingSamples = 229376; // ~14.3s @ 16kHz = 448 KB PSRAM
static int16_t *s_pcmRing = nullptr;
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

void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo) {
  taskENTER_CRITICAL(&s_emoMux);
  size_t nextHead = (s_emoHead + 1) % kEmoQueueCap;
  if (nextHead != s_emoTail) {
    s_emoQueue[s_emoHead] = {atSample, emo};
    s_emoHead = nextHead;
  }
  taskEXIT_CRITICAL(&s_emoMux);
}

static void flushDueTurnEmotions(size_t playedSamples) {
  bool haveDue = false;
  Emotion dueEmo = EMOTION_SPEAKING;
  taskENTER_CRITICAL(&s_emoMux);
  while (s_emoTail != s_emoHead &&
         s_emoQueue[s_emoTail].atSample <= playedSamples) {
    dueEmo = s_emoQueue[s_emoTail].emo;
    s_emoTail = (s_emoTail + 1) % kEmoQueueCap;
    haveDue = true;
  }
  taskEXIT_CRITICAL(&s_emoMux);
  if (haveDue) {
    setEmotion(dueEmo);
  }
}

static inline size_t ttsRingUsed() {
  size_t h = s_ringHead.load(std::memory_order_acquire);
  size_t t = s_ringTail.load(std::memory_order_acquire);
  return (h >= t) ? (h - t) : (kPcmRingSamples - t + h);
}

bool ttsIsAsyncActive() {
  return s_asyncActive.load(std::memory_order_acquire);
}

void ttsRingPushSample(int16_t s) {
  while (!cancelRequest && s_asyncActive.load(std::memory_order_acquire)) {
    size_t h = s_ringHead.load(std::memory_order_relaxed);
    size_t nextH = (h + 1 == kPcmRingSamples) ? 0 : (h + 1);
    size_t t = s_ringTail.load(std::memory_order_acquire);
    if (nextH != t) {
      s_pcmRing[h] = s;
      s_ringHead.store(nextH, std::memory_order_release);
      s_ringTotalPushed.fetch_add(1, std::memory_order_release);
      return;
    }
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

static void pcmRingPlayerTask(void *) {
  static constexpr size_t kMinStartSamples = 1600; // 100ms @ 16kHz fast start cushion
  while (!cancelRequest) {
    if (ttsRingUsed() >= kMinStartSamples ||
        s_ringEof.load(std::memory_order_acquire)) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }

  bool didPlay = false;
  if (!cancelRequest && ttsRingUsed() > 0) {
    didPlay = true;
    robotStateDesc = "Speaking...";
    flushDueTurnEmotions(0);
    if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_THINKING) {
      setEmotion(EMOTION_SPEAKING);
    }
    spkBeginSpeech();
    while (!cancelRequest) {
      size_t t = s_ringTail.load(std::memory_order_relaxed);
      size_t h = s_ringHead.load(std::memory_order_acquire);
      if (t == h) {
        if (s_ringEof.load(std::memory_order_acquire))
          break;
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      size_t batch = 0;
      while (t != h && batch < 256 && !cancelRequest) {
        int16_t sample = s_pcmRing[t];
        if (s_replayCapturing.load(std::memory_order_acquire) && s_replayPcm) {
          size_t rw = s_replayWrite.load(std::memory_order_relaxed);
          if (rw < kMaxReplaySamples) {
            s_replayPcm[rw] = sample;
            s_replayWrite.store(rw + 1, std::memory_order_relaxed);
          }
        }
        spkPushSample(sample);
        t = (t + 1 == kPcmRingSamples) ? 0 : (t + 1);
        batch++;
      }
      s_ringTail.store(t, std::memory_order_release);
      size_t popped = s_ringTotalPopped.fetch_add(batch, std::memory_order_acq_rel) + batch;
      flushDueTurnEmotions(popped);
      lastProgressAt = millis();
    }
  }

  if (didPlay) {
    if (cancelRequest) {
      spkAbortSpeech();
    } else {
      spkEndSpeech();
    }
  }
  s_asyncTask = nullptr;
  s_asyncActive.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

bool ttsAsyncBeginSession() {
  if (!psramFound())
    return false;
  if (ttsIsAsyncActive())
    return true;
  if (!s_pcmRing) {
    size_t needBytes = kPcmRingSamples * sizeof(int16_t);
    if (ESP.getFreePsram() < needBytes + 96000)
      return false;
    s_pcmRing = (int16_t *)kiwiPsramAlloc(needBytes);
    if (!s_pcmRing)
      return false;
  }
  s_ringHead.store(0, std::memory_order_relaxed);
  s_ringTail.store(0, std::memory_order_relaxed);
  s_ringEof.store(false, std::memory_order_relaxed);
  s_ringTotalPushed.store(0, std::memory_order_relaxed);
  s_ringTotalPopped.store(0, std::memory_order_relaxed);
  taskENTER_CRITICAL(&s_emoMux);
  s_emoHead = 0;
  s_emoTail = 0;
  s_pendingTimelineCount = 0;
  taskEXIT_CRITICAL(&s_emoMux);
  s_asyncActive.store(true, std::memory_order_release);
  s_asyncPrevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  powerNotifyActivity();
  BaseType_t ok = xTaskCreatePinnedToCore(pcmRingPlayerTask, "tts_pcm", 4096,
                                          nullptr, 3, &s_asyncTask, 0);
  if (ok != pdPASS) {
    gFaceFrameMs = s_asyncPrevFaceMs;
    s_asyncTask = nullptr;
    s_asyncActive.store(false, std::memory_order_release);
    return false;
  }
  return true;
}

void ttsAsyncWaitPrefetchWindow() {
  while (ttsIsAsyncActive() && ttsRingUsed() > 128000 && !cancelRequest) {
    lastProgressAt = millis();
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void ttsAsyncEndSession() {
  if (!ttsIsAsyncActive())
    return;
  s_ringEof.store(true, std::memory_order_release);
  while (s_asyncActive.load(std::memory_order_acquire)) {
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
    wakeWordSuppressUntil(millis() + 2000UL);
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
    if (ttsPrebuf)
      ttsPrebufMax = 2560; // 160ms @ 16kHz SRAM fallback
  }
  if (!ttsRbuf) {
    ttsRbuf = (uint8_t *)malloc(2048);
    if (ttsRbuf)
      ttsRbufMax = 2048;
  }
}

// ============================================================
// PSRAM 0MS AUDIO REPLAY ENGINE
// ============================================================
void ttsReplayBeginTurn() {
  if (!psramFound()) {
    s_replayCapturing.store(false, std::memory_order_release);
    return;
  }
  if (!s_replayPcm) {
    s_replayPcm = (int16_t *)kiwiPsramAlloc(kMaxReplaySamples * sizeof(int16_t));
  }
  if (s_replayPcm) {
    s_replayWrite.store(0, std::memory_order_relaxed);
    s_replaySamples.store(0, std::memory_order_relaxed);
    s_replayCapturing.store(true, std::memory_order_release);
  } else {
    s_replayCapturing.store(false, std::memory_order_release);
  }
}

void ttsReplayEndTurn() {
  size_t rw = s_replayWrite.load(std::memory_order_acquire);
  if (s_replayCapturing.load(std::memory_order_acquire) && rw >= 1600) {
    s_replaySamples.store(rw, std::memory_order_release);
  }
  s_replayCapturing.store(false, std::memory_order_release);
}

bool hasLastTtsReplay() {
  return s_replayPcm != nullptr && s_replaySamples.load() >= 1600;
}

bool playLastTtsReplay() {
  size_t total = s_replaySamples.load();
  if (!txHandle || !s_replayPcm || total < 1600)
    return false;

  bool prevCapture = s_replayCapturing.exchange(false, std::memory_order_acq_rel);

  if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_THINKING) {
    setEmotion(EMOTION_SPEAKING);
  }
  uint32_t prevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  uint32_t lastUiPump = 0;

  spkBeginSpeech();
  for (size_t i = 0; i < total; i++) {
    if (cancelRequest || startRecording)
      break;
    spkPushSample(s_replayPcm[i]);
    if ((i & 255U) == 0) {
      lastProgressAt = millis();
      serviceUi();
      uint32_t now = millis();
      if (now - lastUiPump >= 25UL) {
        pumpUI();
        lastUiPump = now;
      }
      yield();
    }
  }
  if (cancelRequest || startRecording) {
    spkAbortSpeech();
  } else {
    spkEndSpeech();
  }
  gFaceFrameMs = prevFaceMs;
  if (!cancelRequest) {
    audioDrainRxDmaOnly();
    wakeWordSuppressUntil(millis() + 2000UL);
  }
  if (currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
  s_replayCapturing.store(prevCapture, std::memory_order_release);
  return !cancelRequest && !startRecording;
}

// ============================================================
