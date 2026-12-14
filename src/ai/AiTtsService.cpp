#include "ai/AiTtsService.h"
#include "ai/AiTransport.h"
#include "ai/AiTextTools.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/BehaviorConfig.h"
#include "config/RootCaBundle.h"
#include "core/PsramUtils.h"
#include "core/Timing.h"
#include "hardware/AudioEngine.h"
#include "hardware/WakeWordEngine.h"
#include "face/FaceEngine.h"
#include "face/MoodState.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/WebPortal.h"
#include "behavior/InteractionManager.h"
#include <WiFiClientSecure.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Unified shared audio buffers with PSRAM dynamic scaling (zero idle internal SRAM waste)
static int16_t *ttsPrebuf = nullptr;
static uint8_t *ttsRbuf = nullptr;
static size_t ttsPrebufMax = 0;
static size_t ttsRbufMax = 0;

// PSRAM 0ms Last-Reply Audio Replay
static constexpr size_t kMaxReplaySamples = 160000; // 10s @ 16kHz = 320 KB PSRAM
static int16_t *s_replayPcm = nullptr;
static std::atomic<size_t> s_replaySamples{0};
static std::atomic<size_t> s_replayWrite{0};
static std::atomic<bool> s_replayCapturing{false};

// PSRAM Async PCM Ring Buffer + Keep-Alive TLS Session (0ms inter-chunk gap)
static constexpr size_t kPcmRingSamples = 229376; // ~14.3s @ 16kHz = 448 KB PSRAM
static int16_t *s_pcmRing = nullptr;
static std::atomic<size_t> s_ringHead{0};
static std::atomic<size_t> s_ringTail{0};
static std::atomic<bool> s_ringEof{false};
static std::atomic<bool> s_asyncActive{false};
static std::atomic<bool> s_turnStreamMode{false};
static std::atomic<size_t> s_ringTotalPushed{0};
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
static portMUX_TYPE s_emoMux = portMUX_INITIALIZER_UNLOCKED;
static TtsTimelineCue s_pendingTimeline[8];
static int s_pendingTimelineCount = 0;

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
    rate = fmaxf(rate, 1.03f);
    pitch = fmaxf(pitch, 0.8f);
    break;
  case EMOTION_SAD:
  case EMOTION_CRYING:
  case EMOTION_BORED:
  case EMOTION_SLEEPING:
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

static void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo) {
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

struct TtsTlsSession {
  WiFiClientSecure client;
  String host;
  uint32_t lastUsedAt = 0;

  void reset() {
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};
static TtsTlsSession s_ttsTls;

static inline size_t ttsRingUsed() {
  size_t h = s_ringHead.load(std::memory_order_acquire);
  size_t t = s_ringTail.load(std::memory_order_acquire);
  return (h >= t) ? (h - t) : (kPcmRingSamples - t + h);
}

bool ttsIsAsyncActive() {
  return s_asyncActive.load(std::memory_order_acquire);
}

static void ttsRingPushSample(int16_t s) {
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

static bool ttsAsyncBeginSession() {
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

static void ttsAsyncWaitPrefetchWindow() {
  while (ttsIsAsyncActive() && ttsRingUsed() > 128000 && !cancelRequest) {
    lastProgressAt = millis();
    pumpUI();
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

static void ttsAsyncEndSession() {
  if (!ttsIsAsyncActive())
    return;
  s_ringEof.store(true, std::memory_order_release);
  while (s_asyncActive.load(std::memory_order_acquire)) {
    pumpUI();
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
static bool isFishProvider() {
  return (ttsProvider == "fish" || ttsProvider == "fishaudio");
}

static bool isGeminiProvider() {
  return (ttsProvider == "gemini" || ttsProvider == "google");
}

static bool hasGeminiTtsKey() {
  return (geminiTtsKey.length() > 0 || llmKey.length() > 0);
}

static int speakTtsChunk(const String &chunk, const String &provider,
                         bool allowFallback) {
  lastProgressAt = millis();
  int res = 0;
  if (provider == "fish" || provider == "fishaudio") {
    res = ttsFishAudio(chunk);
    if (allowFallback && res != 1 && !cancelRequest) {
      String fallbackTxt = stripAudioCues(chunk);
      fallbackTxt.trim();
      if (fallbackTxt.length() > 0) {
        if (ttsKey.length() > 0) {
          Serial.println("[TTS] Fish Audio failed -> falling back to Sarvam TTS");
          addTerminalLog("[TTS] Fish failed -> falling back to Sarvam");
          res = ttsSarvam(fallbackTxt);
        } else if (hasGeminiTtsKey()) {
          Serial.println("[TTS] Fish Audio failed -> falling back to Gemini TTS");
          addTerminalLog("[TTS] Fish failed -> falling back to Gemini");
          res = ttsGemini(fallbackTxt);
        }
      }
    }
  } else if (provider == "gemini" || provider == "google") {
    res = ttsGemini(chunk);
    if (allowFallback && res != 1 && !cancelRequest && chunk.length() > 0) {
      if (ttsKey.length() > 0) {
        Serial.println("[TTS] Gemini TTS failed -> falling back to Sarvam TTS");
        addTerminalLog("[TTS] Gemini failed -> falling back to Sarvam");
        res = ttsSarvam(chunk);
      } else if (fishKey.length() > 0) {
        Serial.println("[TTS] Gemini TTS failed -> falling back to Fish Audio");
        addTerminalLog("[TTS] Gemini failed -> falling back to Fish Audio");
        res = ttsFishAudio(chunk);
      }
    }
  } else {
    res = ttsSarvam(chunk);
    if (allowFallback && res != 1 && !cancelRequest && chunk.length() > 0) {
      if (hasGeminiTtsKey()) {
        Serial.println("[TTS] Sarvam TTS failed -> falling back to Gemini TTS");
        addTerminalLog("[TTS] Sarvam failed -> falling back to Gemini");
        res = ttsGemini(chunk);
      } else if (fishKey.length() > 0) {
        Serial.println("[TTS] Sarvam TTS failed -> falling back to Fish Audio");
        addTerminalLog("[TTS] Sarvam failed -> falling back to Fish Audio");
        res = ttsFishAudio(chunk);
      }
    }
  }
  return res;
}

bool speakText(const String &text, bool alreadyCleaned) {
  initTtsBuffers();
  bool isFish = isFishProvider();
  String activeProv = ttsProvider;
  if (!isFish && isGeminiProvider()) {
    activeProv = "gemini";
  }
  String toSpeak = alreadyCleaned
                       ? text
                       : cleanForSpeechForProvider(text, false, isFish, 0);
  Serial.printf("[TTS] speakText() prov='%s' len=%d heap=%u txHandle=%s\n",
                activeProv.c_str(), (int)toSpeak.length(),
                (unsigned)ESP.getFreeHeap(), txHandle ? "OK" : "NULL");

  if (!txHandle) {
    Serial.println("[TTS] Error: I2S speaker driver (txHandle) is NULL!");
    addTerminalLog("[TTS] Error: Speaker driver not initialized!");
    return false;
  }
  if (!toSpeak.length()) {
    Serial.println("[TTS] Warning: Text is empty after stripping cues.");
    return false;
  }

  TtsTimelineCue localCues[8];
  int localCueCount = 0;
  taskENTER_CRITICAL(&s_emoMux);
  localCueCount = s_pendingTimelineCount;
  if (localCueCount > 8) localCueCount = 8;
  for (int k = 0; k < localCueCount; k++) {
    localCues[k] = s_pendingTimeline[k];
  }
  s_pendingTimelineCount = 0;
  taskEXIT_CRITICAL(&s_emoMux);

  const bool turnKeepOpen = ttsIsTurnStreamOpen();
  const bool turnAlreadyHasAudio =
      turnKeepOpen && (s_ringTotalPushed.load(std::memory_order_acquire) > 0);
  bool useAsync = turnKeepOpen ? true : ttsAsyncBeginSession();
  const size_t uttStartSample =
      useAsync ? s_ringTotalPushed.load(std::memory_order_acquire) : 0;
  const int kSafeTtsChunkChars = (activeProv == "gemini") ? 1400 : 420;
  bool anyOk = false;
  size_t offset = 0;
  int chunkIdx = 0;
  String chunk;
  while (!cancelRequest &&
         nextSpeechChunk(toSpeak, offset, kSafeTtsChunkChars, chunk)) {
    if (!chunk.length())
      continue;
    if (chunkIdx > 0 && useAsync) {
      ttsAsyncWaitPrefetchWindow();
      if (cancelRequest)
        break;
    }
    bool allowFallback = (chunkIdx == 0) && !turnAlreadyHasAudio;
    int res = speakTtsChunk(chunk, activeProv, allowFallback);
    if (res != 1 && chunkIdx > 0 && !cancelRequest) {
      waitMs((activeProv == "gemini") ? 800 : 300,
             []() -> bool { return (bool)cancelRequest; });
      if (!cancelRequest) {
        res = speakTtsChunk(chunk, activeProv, false);
      }
    }
    if (res == 1) {
      anyOk = true;
      chunkIdx++;
    } else {
      if (chunkIdx > 0 && !cancelRequest) {
        addTerminalLog("[TTS] Stopped mid-reply at chunk " +
                       String(chunkIdx + 1));
      }
      break;
    }
  }

  if (useAsync && anyOk && localCueCount > 0 && !cancelRequest) {
    size_t uttEndSample = s_ringTotalPushed.load(std::memory_order_acquire);
    size_t span = (uttEndSample > uttStartSample) ? (uttEndSample - uttStartSample) : 0;
    if (span >= 8000) {
      for (int k = 0; k < localCueCount; k++) {
        if (localCues[k].progress01 <= 0.02f) continue;
        size_t atSample =
            uttStartSample + (size_t)(localCues[k].progress01 * (float)span);
        ttsQueueTurnEmotionAt(atSample, localCues[k].emo);
      }
    }
  }

  if (turnKeepOpen) {
    // Keep pcmRingPlayerTask playing in background so askLLM() resumes immediately
    Serial.printf("[TTS] speakText() streamed chunk returned %d\n", anyOk ? 1 : 0);
    return anyOk;
  }

  if (useAsync) {
    ttsAsyncEndSession();
  } else {
    spkEndSpeech();
  }
  if (!cancelRequest) {
    audioDrainRxDmaOnly();
    wakeWordSuppressUntil(millis() + 2000UL);
  }
  if (currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
  Serial.printf("[TTS] speakText() returned %d\n", anyOk ? 1 : 0);
  return anyOk;
}

// ============================================================
// SHARED TTS TRANSPORT & PREBUFFER HELPERS
// ============================================================
struct TtsNetGuard {
  bool apWasUp = false;
  bool active = false;
  void enter() {
    if (!active) {
      apWasUp = suspendLocalNet();
      active = true;
    }
  }
  void leave() {
    if (active) {
      restoreWebAndAP(apWasUp);
      active = false;
    }
  }
  ~TtsNetGuard() { leave(); }
};

struct TtsPrebuf {
  size_t count = 0;
  bool done = false;
  bool asyncDirect = false;
  void emitOut(int16_t s) {
    if (s_replayCapturing.load(std::memory_order_acquire) && s_replayPcm) {
      size_t rw = s_replayWrite.load(std::memory_order_relaxed);
      if (rw < kMaxReplaySamples) {
        s_replayPcm[rw] = s;
        s_replayWrite.store(rw + 1, std::memory_order_relaxed);
      }
    }
    spkPushSample(s);
  }
  void push(int16_t s) {
    if (asyncDirect) {
      ttsRingPushSample(s);
      return;
    }
    if (!done) {
      ttsPrebuf[count++] = s;
      if (count >= ttsPrebufMax) {
        for (size_t k = 0; k < count; k++)
          emitOut(ttsPrebuf[k]);
        count = 0;
        done = true;
      }
    } else {
      emitOut(s);
    }
  }
  void flushRemaining() {
    if (asyncDirect)
      return;
    if (!done && count > 0) {
      for (size_t k = 0; k < count; k++)
        emitOut(ttsPrebuf[k]);
      count = 0;
      done = true;
    }
  }
};

static bool prepareTtsConnection(const char *tag, const String &url,
                                 const String &key, String &host, String &path,
                                 TtsNetGuard &net, uint32_t timeoutMs,
                                 int handshakeSec, bool logDetail,
                                 bool *outReused) {
  if (outReused)
    *outReused = false;
  if (!key.length()) {
    Serial.printf("[%s] No API key.\n", tag);
    if (logDetail)
      addTerminalLog("[" + String(tag) + "] Error: No API key in Settings!");
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[TTS] No Wi-Fi.");
    if (logDetail)
      addTerminalLog("[TTS] Error: Wi-Fi disconnected!");
    return false;
  }
  if (!parseUrl(url, host, path)) {
    if (logDetail) {
      Serial.printf("[TTS] Bad URL: %s\n", url.c_str());
      addTerminalLog("[TTS] Error: Bad URL " + url);
    }
    return false;
  }
  if (logDetail) {
    Serial.printf("[%s] Free heap before: %u\n", tag, (unsigned)ESP.getFreeHeap());
  }
  initTtsBuffers();
  if (!ttsPrebuf || !ttsRbuf) {
    Serial.printf("[%s] Failed to allocate TTS buffers.\n", tag);
    return false;
  }
  net.enter();
  if (!psramFound()) {
    if (ESP.getFreeHeap() < 38000 || ESP.getMaxAllocHeap() < 18000) {
      Serial.printf("[%s] Low heap: free=%u (<38000) or maxblk=%u (<18000)\n",
                    tag, (unsigned)ESP.getFreeHeap(),
                    (unsigned)ESP.getMaxAllocHeap());
      addTerminalLog("[" + String(tag) + "] Low heap (free: " +
                     String(ESP.getFreeHeap()) + ", maxblk: " +
                     String(ESP.getMaxAllocHeap()) + ")");
      return false;
    }
  } else if (ESP.getFreePsram() < 64000 && ESP.getFreeHeap() < 24000) {
    Serial.printf("[%s] Low memory: psram=%u, heap=%u\n", tag,
                  (unsigned)ESP.getFreePsram(), (unsigned)ESP.getFreeHeap());
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    uint32_t tw = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - tw < 4000) {
      serviceUi();
      yield();
    }
    if (WiFi.status() != WL_CONNECTED) {
      if (logDetail) {
        Serial.printf("[%s] Wi-Fi lost while waiting.\n", tag);
        addTerminalLog("[TTS] Error: Wi-Fi lost");
      }
      return false;
    }
  }
  if (!ensureDns(host)) {
    if (logDetail) {
      Serial.printf("[%s] DNS resolution failed for %s\n", tag, host.c_str());
      addTerminalLog("[TTS] Error: DNS failed for " + host);
    }
    return false;
  }

  // Reuse TTS TLS only within the same turn (<= 8s between chunks) so a fresh
  // turn never hits a stale half-closed CDN socket and waits 6s before failing over.
  bool canReuse = psramFound() && s_ttsTls.host == host &&
                  s_ttsTls.lastUsedAt != 0 &&
                  (uint32_t)(millis() - s_ttsTls.lastUsedAt) <= 8000UL &&
                  s_ttsTls.client.connected() &&
                  s_ttsTls.client.available() == 0;
  if (!canReuse) {
    s_ttsTls.reset();
    s_ttsTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
    s_ttsTls.client.setTimeout(timeoutMs);
    s_ttsTls.client.setHandshakeTimeout(handshakeSec);
    s_ttsTls.client.setNoDelay(true);
    if (!tlsConnect(s_ttsTls.client, host, tag)) {
      s_ttsTls.reset();
      return false;
    }
    s_ttsTls.host = host;
  } else {
    s_ttsTls.client.setTimeout(timeoutMs);
    if (outReused)
      *outReused = true;
  }
  lastProgressAt = millis();
  return true;
}

static bool readTtsHttpResponse(const char *tag, WiFiClientSecure &client,
                                HttpStream &hs, bool logChunked,
                                bool logTerminalErr,
                                bool *outServerClosed = nullptr,
                                uint32_t headerWaitMs = 15000) {
  if (outServerClosed)
    *outServerClosed = false;
  String line;
  if (!httpReadLine(client, line, headerWaitMs)) {
    client.stop();
    return false;
  }
  int sp = line.indexOf(' ');
  int status = sp > 0 ? line.substring(sp + 1).toInt() : 0;
  hs.c = &client;
  bool gotBlank = false;
  while (httpReadLine(client, line, 10000)) {
    if (line.length() == 0) {
      gotBlank = true;
      break;
    }
    String l = line;
    l.toLowerCase();
    if (l.startsWith("transfer-encoding:") && l.indexOf("chunked") > 0)
      hs.chunked = true;
    if (l.startsWith("content-length:"))
      hs.contentLeft = l.substring(15).toInt();
    if (l.startsWith("connection:") && l.indexOf("close") >= 0 &&
        l.indexOf("keep-alive") < 0 && outServerClosed)
      *outServerClosed = true;
  }
  if (!gotBlank) {
    client.stop();
    return false;
  }
  if (logChunked) {
    Serial.printf("[TTS] HTTP %d%s\n", status, hs.chunked ? " (chunked)" : "");
  }
  if (status != 200) {
    uint32_t tErr = millis();
    while (!client.available() && client.connected() && millis() - tErr < 1200) {
      serviceUi();
      yield();
    }
    String errBody;
    while (client.available() && errBody.length() < 400)
      errBody += (char)client.read();
    Serial.printf("[%s] HTTP %d: %s\n", tag, status, errBody.c_str());
    if (logTerminalErr) {
      addTerminalLog("[" + String(tag) + "] HTTP " + String(status) +
                     (errBody.length() ? (": " + errBody) : String("")));
    }
    client.stop();
    return false;
  }
  return true;
}

static void finishTtsTlsUse(const String &host, const HttpStream &hs,
                            bool aborted, bool serverClosed) {
  if (psramFound() && !cancelRequest && !aborted && !serverClosed &&
      hs.finished && (hs.chunked || hs.contentLeft == 0) &&
      s_ttsTls.client.connected() && s_ttsTls.client.available() == 0) {
    s_ttsTls.host = host;
    s_ttsTls.lastUsedAt = millis();
  } else {
    s_ttsTls.reset();
  }
}

static bool performTtsHttpPost(const char *tag, const String &url,
                               const String &key, const String &authHeaderLine,
                               const String &body, uint32_t socketTimeoutMs,
                               uint32_t firstHeaderWaitMs,
                               uint32_t reusedHeaderWaitMs, TtsNetGuard &net,
                               String &host, HttpStream &hs,
                               bool &serverClosed, bool checkRedirect = true,
                               bool useKeepAlive = true,
                               uint32_t handshakeTimeoutSec = 8,
                               const String &extraHeaderLine = "") {
  String path;
  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    bool reused = false;
    if (!prepareTtsConnection(tag, url, key, host, path, net, socketTimeoutMs,
                              handshakeTimeoutSec,
                              (attempt == 0) && useKeepAlive, &reused)) {
      return false;
    }
    WiFiClientSecure &client = s_ttsTls.client;
    String reqHdr;
    reqHdr.reserve(256);
    reqHdr = "POST " + path + " HTTP/1.1\r\n" +
             "Host: " + host + "\r\n" +
             authHeaderLine + "\r\n";
    if (extraHeaderLine.length() > 0) {
      reqHdr += extraHeaderLine;
      if (!extraHeaderLine.endsWith("\n"))
        reqHdr += "\r\n";
    }
    reqHdr += "Content-Type: application/json\r\n";
    reqHdr += "Content-Length: " + String((unsigned)body.length()) + "\r\n";
    reqHdr += "Connection: " +
              String((psramFound() && useKeepAlive) ? "keep-alive" : "close") +
              "\r\n\r\n";
    if (!clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
        !clientWriteAll(client, (const uint8_t *)body.c_str(), body.length())) {
      s_ttsTls.reset();
      if (attempt == 0 && !cancelRequest) {
        if (!reused)
          waitMs(150, []() -> bool { return (bool)cancelRequest; });
        continue;
      }
      return false;
    }
    hs = HttpStream();
    serverClosed = false;
    if (!readTtsHttpResponse(tag, client, hs, checkRedirect, !reused || attempt > 0,
                             &serverClosed,
                             reused ? reusedHeaderWaitMs : firstHeaderWaitMs)) {
      s_ttsTls.reset();
      if (attempt == 0 && !cancelRequest) {
        if (!reused)
          waitMs(250, []() -> bool { return (bool)cancelRequest; });
        continue;
      }
      return false;
    }
    return true;
  }
  return false;
}

struct StreamWavPcmDecoder {
  enum WavState { WP_RIFF, WP_CH_HDR, WP_FMT, WP_SKIP, WP_DATA, WP_DONE };
  WavState wp = WP_RIFF;
  uint8_t wpBuf[16] = {};
  size_t wpPos = 0;
  uint32_t wpChunkLeft = 0;
  uint32_t wpFmtRead = 0;
  uint32_t dataChunkSize = 0;
  uint32_t dataBytesLeft = 0;
  bool hasDataLimit = false;
  bool fmtSeen = false, dataSeen = false;
  uint32_t srcRate = 0;
  uint16_t channels = 1, bits = 16;
  bool allowRawPcmFallback = false;
  uint32_t fallbackRawRate = 24000;
  bool hasPrevRate = false;
  uint32_t prevSrcRate = 24000;
  uint16_t prevChannels = 1;
  bool isContinuationChunk = false;
  bool playing = false, aborted = false;
  float step = 1.0f, fpos = 0.0f, prev = 0.0f;
  uint16_t chIdx = 0;
  int16_t firstCh = 0;
  bool haveLo = false;
  uint8_t lo = 0;
  uint32_t prevFaceMs = gFaceFrameMs.load();
  TtsPrebuf prebuf;

  explicit StreamWavPcmDecoder(bool rawFallback = false,
                               uint32_t rawRate = 24000)
      : allowRawPcmFallback(rawFallback), fallbackRawRate(rawRate) {
    prebuf.asyncDirect = ttsIsAsyncActive();
  }

  void beginAudioPlayback() {
    step = (float)srcRate / (float)SAMPLE_RATE;
    if (!(prebuf.asyncDirect &&
          s_turnStreamMode.load(std::memory_order_acquire)) &&
        (currentEmotion == EMOTION_IDLE ||
         currentEmotion == EMOTION_THINKING)) {
      setEmotion(EMOTION_SPEAKING);
    }
    gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
    playing = true;
  }

  void emitSample(int16_t s) {
    if (chIdx == 0)
      firstCh = s;
    if (++chIdx >= channels) {
      chIdx = 0;
      if (srcRate == SAMPLE_RATE) {
        prebuf.push(firstCh);
      } else {
        float cur = (float)firstCh;
        while (fpos < 1.0f) {
          int16_t out = (int16_t)(prev + (cur - prev) * fpos);
          prebuf.push(out);
          fpos += step;
        }
        fpos -= 1.0f;
        prev = cur;
      }
    }
  }

  void feedPcmByte(uint8_t b) {
    if (!haveLo) {
      lo = b;
      haveLo = true;
    } else {
      int16_t s = (int16_t)(lo | (b << 8));
      haveLo = false;
      emitSample(s);
    }
  }

  void beginNextChunk() {
    if (hasPrevRate) {
      isContinuationChunk = true;
      wp = WP_RIFF;
      wpPos = 0;
      wpChunkLeft = 0;
      wpFmtRead = 0;
      dataSeen = false;
      hasDataLimit = false;
      dataBytesLeft = 0;
    }
  }

  void flushTailChunk() {
    if (wp == WP_RIFF && wpPos > 0 && isContinuationChunk && hasPrevRate) {
      channels = prevChannels;
      bits = 16;
      srcRate = prevSrcRate;
      fmtSeen = true;
      dataSeen = true;
      hasDataLimit = false;
      wp = WP_DATA;
      for (size_t j = 0; j < wpPos; j++) {
        feedPcmByte(wpBuf[j]);
      }
      wpPos = 0;
    }
  }

  void onByte(uint8_t b) {
    if (aborted || wp == WP_DONE)
      return;
    if (wp == WP_DATA) {
      if (hasDataLimit) {
        if (dataBytesLeft == 0) {
          wp = WP_DONE;
          return;
        }
        dataBytesLeft--;
      }
      feedPcmByte(b);
      if (hasDataLimit && dataBytesLeft == 0) {
        wp = WP_DONE;
      }
      return;
    }
    if (wp == WP_RIFF) {
      wpBuf[wpPos++] = b;
      if (wpPos == 12) {
        if (memcmp(wpBuf, "RIFF", 4) == 0 && memcmp(wpBuf + 8, "WAVE", 4) == 0) {
          wp = WP_CH_HDR;
          wpPos = 0;
        } else if (isContinuationChunk && hasPrevRate) {
          channels = prevChannels;
          bits = 16;
          srcRate = prevSrcRate;
          fmtSeen = true;
          dataSeen = true;
          hasDataLimit = false;
          wp = WP_DATA;
          for (size_t j = 0; j < 12; j++) {
            feedPcmByte(wpBuf[j]);
          }
        } else if (allowRawPcmFallback) {
          channels = 1;
          bits = 16;
          srcRate = (fallbackRawRate >= 8000 && fallbackRawRate <= 96000)
                        ? fallbackRawRate
                        : 24000U;
          hasPrevRate = true;
          prevSrcRate = srcRate;
          prevChannels = channels;
          fmtSeen = true;
          dataSeen = true;
          hasDataLimit = false;
          wp = WP_DATA;
          beginAudioPlayback();
          for (size_t j = 0; j < 12; j++) {
            feedPcmByte(wpBuf[j]);
          }
        } else {
          aborted = true;
        }
      }
    } else if (wp == WP_CH_HDR) {
      wpBuf[wpPos++] = b;
      if (wpPos == 8) {
        uint32_t chunkSize = (uint32_t)wpBuf[4] | ((uint32_t)wpBuf[5] << 8) |
                             ((uint32_t)wpBuf[6] << 16) |
                             ((uint32_t)wpBuf[7] << 24);
        wpPos = 0;
        if (memcmp(wpBuf, "fmt ", 4) == 0 && chunkSize >= 16) {
          wp = WP_FMT;
          wpChunkLeft = chunkSize;
          wpFmtRead = 0;
        } else if (memcmp(wpBuf, "data", 4) == 0 && fmtSeen && !dataSeen) {
          dataSeen = true;
          dataChunkSize = chunkSize;
          hasDataLimit = (chunkSize > 0 && chunkSize < 0xFFFFFFFEUL);
          dataBytesLeft = chunkSize;
          Serial.printf("[TTS/WAV] fmt=%uHz %uch %ubits dataBytes=%u\n",
                        (unsigned)srcRate, (unsigned)channels, (unsigned)bits,
                        (unsigned)chunkSize);
          if (chunkSize == 0) {
            wp = WP_DONE;
            return;
          }
          wp = WP_DATA;
          beginAudioPlayback();
        } else {
          if (chunkSize == 0) {
            wp = WP_CH_HDR;
          } else if (chunkSize >= 0xFFFFFFFEUL) {
            aborted = true;
            return;
          } else {
            wp = WP_SKIP;
            wpChunkLeft = chunkSize + (chunkSize & 1U);
          }
        }
      }
    } else if (wp == WP_FMT) {
      if (wpFmtRead < 16) {
        wpBuf[wpFmtRead] = b;
      }
      wpFmtRead++;
      wpChunkLeft--;
      if (wpFmtRead == 16) {
        uint16_t audioFmt = wpBuf[0] | (wpBuf[1] << 8);
        channels = wpBuf[2] | (wpBuf[3] << 8);
        srcRate = (uint32_t)wpBuf[4] | ((uint32_t)wpBuf[5] << 8) |
                  ((uint32_t)wpBuf[6] << 16) | ((uint32_t)wpBuf[7] << 24);
        bits = wpBuf[14] | (wpBuf[15] << 8);
        fmtSeen = true;
        if ((audioFmt != 1 && audioFmt != 0xFFFE) || bits != 16 ||
            channels == 0 || srcRate < 8000 || srcRate > 96000) {
          aborted = true;
          return;
        }
        hasPrevRate = true;
        prevSrcRate = srcRate;
        prevChannels = channels;
      }
      if (wpChunkLeft == 0) {
        if ((wpFmtRead & 1U) != 0) {
          wp = WP_SKIP;
          wpChunkLeft = 1;
        } else {
          wp = WP_CH_HDR;
          wpPos = 0;
        }
      }
    } else if (wp == WP_SKIP) {
      if (wpChunkLeft > 0)
        wpChunkLeft--;
      if (wpChunkLeft == 0) {
        wp = WP_CH_HDR;
        wpPos = 0;
      }
    }
  }

  bool finishPlayback(TtsNetGuard &net) {
    bool audioPlayed = false;
    if (!cancelRequest && playing) {
      if (!prebuf.asyncDirect) {
        prebuf.flushRemaining();
        spkFlush();
      }
      audioPlayed = true;
    }
    if (!prebuf.asyncDirect) {
      spkEndSpeech();
      gFaceFrameMs = prevFaceMs;
    }
    net.leave();
    return audioPlayed;
  }
};

int ttsSarvam(const String &text) {
  String key = ttsKey;
  String host, path;
  TtsNetGuard net;

  // Sarvam bulbul:v3 handles Hindi and Hinglish natively with hi-IN, and English with en-IN
  String langCode = "hi-IN";
  if (replyLang == "en") {
    langCode = "en-IN";
  } else if (replyLang == "hi") {
    langCode = "hi-IN";
  } else if (!containsDevanagari(text) && sttLang == "en") {
    langCode = "en-IN";
  }

  bool isV4 = (ttsModel.indexOf("v4") >= 0);
  String voiceParam = ttsVoice;
  if (isV4) {
    if (voiceParam.indexOf('_') < 0) {
      if (voiceParam.equalsIgnoreCase("amit")) voiceParam = "amit_hi_conversational";
      else if (voiceParam.equalsIgnoreCase("priya")) voiceParam = "ishita_hi_conversational";
      else if (voiceParam.equalsIgnoreCase("aditya")) voiceParam = "aditya_hi_conversational";
      else if (voiceParam.equalsIgnoreCase("ritu")) voiceParam = "ritu_hi_conversational";
      else if (voiceParam.equalsIgnoreCase("shubh")) voiceParam = "shubh_enhi_ads";
      else if (voiceParam.length() == 0) voiceParam = "amit_hi_conversational";
      else voiceParam = voiceParam + "_hi_conversational";
    }
  }

  TtsProsody prosody = ttsGetCurrentProsody();
  float safePace = constrain(ttsPace * prosody.rateScale, 0.50f, 2.00f);
  Serial.printf("[TTS/Sarvam] Model=%s Voice=%s Lang=%s Pace=%.2f (prosody=%.2f, replyLang=%s)\n",
                ttsModel.c_str(), voiceParam.c_str(), langCode.c_str(),
                safePace, prosody.rateScale, replyLang.c_str());

  String body = "{\"text\":\"" + jsonEscape(text) + "\",";
  if (isV4) {
    body += "\"language_code\":\"" + jsonEscape(langCode) + "\",";
  } else {
    body += "\"target_language_code\":\"" + jsonEscape(langCode) + "\",";
  }
  body += "\"speaker\":\"" + jsonEscape(voiceParam) + "\",";
  body += "\"model\":\"" + jsonEscape(ttsModel) + "\",";
  body += "\"pace\":" + String(safePace, 2) + ",";
  body += "\"loudness\":1.0,";
  body += "\"speech_sample_rate\":16000,\"enable_preprocessing\":false}";

  HttpStream hs;
  bool serverClosed = false;
  if (!performTtsHttpPost("TTS/Sarvam", ttsEndpoint, key,
                          "api-subscription-key: " + key, body, 8000, 15000UL,
                          2500UL, net, host, hs, serverClosed)) {
    return 0;
  }

  enum ScanState { S_KEY, S_BRACKET, S_OPEN_Q, S_DECODE, S_DONE };
  ScanState st = S_KEY;
  static const char KEY[] = "\"audios\"";
  int keyPos = 0;
  int b64val = 0, b64bits = 0;
  StreamWavPcmDecoder dec(false, 16000);

  uint8_t *rbuf = ttsRbuf;
  int n;
  uint32_t readStart = millis();
  uint32_t lastUiPump = 0;
  while (st != S_DONE) {
    if (cancelRequest) {
      dec.aborted = true;
      break;
    }
    n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if (millis() - readStart > 12000)
        break;
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    readStart = millis();
    lastProgressAt = readStart;
    for (int i = 0; i < n && st != S_DONE; i++) {
      char c = (char)rbuf[i];
      if (st == S_KEY) {
        if (c == KEY[keyPos]) {
          keyPos++;
          if (KEY[keyPos] == 0) {
            st = S_BRACKET;
            keyPos = 0;
          }
        } else
          keyPos = (c == KEY[0]) ? 1 : 0;
      } else if (st == S_BRACKET) {
        if (c == '[')
          st = S_OPEN_Q;
        else if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != ':') {
          st = S_KEY;
          keyPos = 0;
        }
      } else if (st == S_OPEN_Q) {
        if (c == '"')
          st = S_DECODE;
        else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
          st = S_KEY;
          keyPos = 0;
        }
      } else if (st == S_DECODE) {
        if (c == '"') {
          st = S_DONE;
          break;
        }
        int8_t d = b64_lookup[(unsigned char)c];
        if (d < 0)
          continue;
        b64val = (b64val << 6) | d;
        b64bits += 6;
        if (b64bits >= 8) {
          b64bits -= 8;
          uint8_t byte = (b64val >> b64bits) & 0xFF;
          dec.onByte(byte);
          if (dec.aborted) {
            st = S_DONE;
            break;
          }
        }
      }
    }
    if (st != S_DONE && millis() - lastUiPump >= 25) {
      pumpUI();
      lastUiPump = millis();
    }
  }
  // Drain trailing JSON closing bytes and chunk terminator for clean TLS keep-alive
  if (psramFound() && !dec.aborted && !cancelRequest && !serverClosed &&
      !hs.finished) {
    uint32_t drainEnd = millis() + 120;
    while (!hs.finished && millis() < drainEnd && !cancelRequest) {
      int dr = httpReadBlock(hs, rbuf, ttsRbufMax);
      if (dr < 0)
        break;
      if (dr == 0)
        yield();
    }
  }
  finishTtsTlsUse(host, hs, dec.aborted, serverClosed);
  return dec.finishPlayback(net) ? 1 : 0;
}

int ttsGemini(const String &text) {
  String key = geminiTtsKey.length() ? geminiTtsKey : llmKey;
  String model = geminiTtsModel.length() ? geminiTtsModel
                                         : String(DEFAULT_GEMINI_TTS_MODEL);
  String voice = geminiTtsVoice.length() ? geminiTtsVoice
                                         : String(DEFAULT_GEMINI_TTS_VOICE);
  String url = geminiTtsEndpoint.length() ? geminiTtsEndpoint
                                          : String(DEFAULT_GEMINI_TTS_URL);
  if (url.indexOf("generativelanguage.googleapis.com") >= 0 &&
      model.length() > 0) {
    url = "https://generativelanguage.googleapis.com/v1beta/models/" + model +
          ":streamGenerateContent?alt=sse";
  } else if (url.endsWith(":generateContent")) {
    url.replace(":generateContent", ":streamGenerateContent?alt=sse");
  }

  // Gemini TTS: prosody hook is a no-op (no speed/pitch JSON field in v1beta schema)
  (void)ttsGetCurrentProsody();
  Serial.printf("[TTS/Gemini] Model=%s Voice=%s len=%d\n", model.c_str(),
                voice.c_str(), (int)text.length());

  String body;
  body.reserve(text.length() + 196);
  body = "{\"contents\":[{\"parts\":[{\"text\":\"" + jsonEscape(text) +
         "\"}]}],\"generationConfig\":{\"responseModalities\":[\"AUDIO\"],"
         "\"speechConfig\":{\"voiceConfig\":{\"prebuiltVoiceConfig\":{"
         "\"voiceName\":\"" +
         jsonEscape(voice) + "\"}}}}}";

  String host;
  TtsNetGuard net;
  HttpStream hs;
  bool serverClosed = false;
  if (!performTtsHttpPost("TTS/Gemini", url, key, "x-goog-api-key: " + key,
                          body, 12000, 15000UL, 10000UL, net, host, hs,
                          serverClosed)) {
    return 0;
  }

  enum GState {
    G_INLINE,
    G_OBJ_OPEN,
    G_KEY,
    G_MIME_COLON,
    G_MIME_Q,
    G_MIME_VAL,
    G_DATA_COLON,
    G_DATA_Q,
    G_DECODE,
    G_DONE
  };
  GState gst = G_INLINE;
  static const char INLINE_KEY[] = "\"inlineData\"";
  static const char MIME_KEY[] = "\"mimeType\"";
  static const char DATA_KEY[] = "\"data\"";
  int inlinePos = 0, mimePos = 0, dataPos = 0;
  char mimeBuf[52] = {};
  size_t mimeLen = 0;
  int b64val = 0, b64bits = 0;
  bool sseStartedOnce = false;
  StreamWavPcmDecoder dec(true, 24000);

  uint8_t *rbuf = ttsRbuf;
  int n;
  uint32_t readStart = millis();
  uint32_t lastUiPump = 0;
  while (gst != G_DONE) {
    if (cancelRequest) {
      dec.aborted = true;
      break;
    }
    n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if (millis() - readStart > 20000)
        break;
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    readStart = millis();
    lastProgressAt = readStart;
    for (int i = 0; i < n && gst != G_DONE; i++) {
      char c = (char)rbuf[i];
      if (gst == G_INLINE) {
        if (c == INLINE_KEY[inlinePos]) {
          inlinePos++;
          if (INLINE_KEY[inlinePos] == 0) {
            gst = G_OBJ_OPEN;
            inlinePos = 0;
          }
        } else {
          inlinePos = (c == INLINE_KEY[0]) ? 1 : 0;
        }
      } else if (gst == G_OBJ_OPEN) {
        if (c == '{') {
          gst = G_KEY;
          mimePos = 0;
          dataPos = 0;
        }
      } else if (gst == G_KEY) {
        if (c == MIME_KEY[mimePos]) {
          mimePos++;
          if (MIME_KEY[mimePos] == 0) {
            gst = G_MIME_COLON;
            mimePos = 0;
            dataPos = 0;
            continue;
          }
        } else {
          mimePos = (c == MIME_KEY[0]) ? 1 : 0;
        }
        if (c == DATA_KEY[dataPos]) {
          dataPos++;
          if (DATA_KEY[dataPos] == 0) {
            gst = G_DATA_COLON;
            mimePos = 0;
            dataPos = 0;
          }
        } else {
          dataPos = (c == DATA_KEY[0]) ? 1 : 0;
        }
      } else if (gst == G_MIME_COLON) {
        if (c == ':')
          gst = G_MIME_Q;
        else if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
          gst = G_KEY;
      } else if (gst == G_MIME_Q) {
        if (c == '"') {
          mimeLen = 0;
          gst = G_MIME_VAL;
        } else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
          gst = G_KEY;
        }
      } else if (gst == G_MIME_VAL) {
        if (c == '"') {
          mimeBuf[mimeLen] = 0;
          const char *rp = strstr(mimeBuf, "rate=");
          if (rp) {
            uint32_t parsed = (uint32_t)strtoul(rp + 5, nullptr, 10);
            if (parsed >= 8000 && parsed <= 96000) {
              dec.fallbackRawRate = parsed;
            }
          }
          gst = G_KEY;
        } else if (mimeLen + 1 < sizeof(mimeBuf)) {
          mimeBuf[mimeLen++] = c;
        }
      } else if (gst == G_DATA_COLON) {
        if (c == ':')
          gst = G_DATA_Q;
        else if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
          gst = G_KEY;
      } else if (gst == G_DATA_Q) {
        if (c == '"') {
          if (sseStartedOnce) {
            dec.beginNextChunk();
          }
          sseStartedOnce = true;
          gst = G_DECODE;
        } else if (c != ' ' && c != '\t' && c != '\n' && c != '\r')
          gst = G_KEY;
      } else if (gst == G_DECODE) {
        if (c == '"') {
          // Finish this Base64 inlineData chunk and keep scanning for next SSE chunk
          dec.flushTailChunk();
          b64val = 0;
          b64bits = 0;
          inlinePos = 0;
          mimePos = 0;
          dataPos = 0;
          gst = G_INLINE;
          continue;
        }
        int8_t d = b64_lookup[(unsigned char)c];
        if (d < 0)
          continue;
        b64val = (b64val << 6) | d;
        b64bits += 6;
        if (b64bits >= 8) {
          b64bits -= 8;
          uint8_t byte = (b64val >> b64bits) & 0xFF;
          dec.onByte(byte);
          if (dec.aborted) {
            gst = G_DONE;
            break;
          }
        }
      }
    }
    if (gst != G_DONE && millis() - lastUiPump >= 25) {
      pumpUI();
      lastUiPump = millis();
    }
  }
  dec.flushTailChunk();
  if (psramFound() && !dec.aborted && !cancelRequest && !serverClosed &&
      !hs.finished) {
    uint32_t drainEnd = millis() + 120;
    while (!hs.finished && millis() < drainEnd && !cancelRequest) {
      int dr = httpReadBlock(hs, rbuf, ttsRbufMax);
      if (dr < 0)
        break;
      if (dr == 0)
        yield();
    }
  }
  finishTtsTlsUse(host, hs, dec.aborted, serverClosed);
  return dec.finishPlayback(net) ? 1 : 0;
}

static String normalizeFishRefId(const String &raw) {
  String v = raw;
  v.trim();
  if (!v.length() || v.equalsIgnoreCase("default"))
    return "";
  int q = v.indexOf('?');
  if (q >= 0)
    v = v.substring(0, q);
  int slash = v.lastIndexOf('/');
  if (slash >= 0)
    v = v.substring(slash + 1);
  v.trim();
  return v;
}

int ttsFishAudio(const String &text, uint32_t maxPlayMs, Emotion playEmotion) {
  String host, path;
  TtsNetGuard net;

  String refId = normalizeFishRefId(fishVoice);
  String body = "{\"text\":\"" + jsonEscape(text) +
                "\",\"format\":\"pcm\",\"sample_rate\":16000";
  if (refId.length() > 0) {
    body += ",\"reference_id\":\"" + jsonEscape(refId) + "\"";
  }
  body += "}";

  // Fish Audio: inline [tag] cues carry emotion; numeric prosody hook is a no-op
  (void)ttsGetCurrentProsody();
  Serial.printf("[TTS/Fish] model='%s' ref='%s' len=%d\n",
                fishModel.c_str(), refId.length() ? refId.c_str() : "(default)",
                (int)text.length());

  HttpStream hs;
  bool serverClosed = false;
  String activeModel = fishModel;
  String extraHdr =
      (activeModel.length() > 0) ? ("model: " + activeModel + "\r\n") : String("");
  bool postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                   "Authorization: Bearer " + fishKey, body,
                                   15000, 15000UL, 2500UL, net, host, hs,
                                   serverClosed, false, (maxPlayMs == 0), 12,
                                   extraHdr);
  if (!postOk && !cancelRequest && activeModel != "s1") {
    Serial.printf("[TTS/Fish] model '%s' failed, retrying with 's1' (ref='%s')\n",
                  activeModel.c_str(),
                  refId.length() ? refId.c_str() : "(default)");
    addTerminalLog("[TTS/Fish] " + activeModel + " failed -> retrying s1");
    hs = HttpStream();
    serverClosed = false;
    postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                "Authorization: Bearer " + fishKey, body,
                                15000, 15000UL, 2500UL, net, host, hs,
                                serverClosed, false, (maxPlayMs == 0), 12,
                                "model: s1\r\n");
  }
  if (!postOk)
    return 0;
  uint32_t prevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  bool playing = false, haveLo = false;
  uint8_t lo = 0;
  uint8_t *rbuf = ttsRbuf;
  int n;
  uint32_t readStart = millis();
  uint32_t playStartedAt = 0;

  TtsPrebuf prebuf;
  prebuf.asyncDirect = (maxPlayMs == 0) && ttsIsAsyncActive();

  uint32_t lastUiPump = 0;
  bool hitMaxPlay = false;
  while (true) {
    if (cancelRequest)
      break;
    if (maxPlayMs > 0 && playing && (millis() - playStartedAt) >= maxPlayMs) {
      hitMaxPlay = true;
      break;
    }
    n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if (millis() - readStart > 15000)
        break;
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    readStart = millis();
    lastProgressAt = readStart;
    for (int i = 0; i < n; i++) {
      if (!haveLo) {
        lo = rbuf[i];
        haveLo = true;
      } else {
        int16_t s = (int16_t)(lo | (rbuf[i] << 8));
        haveLo = false;
        prebuf.push(s);
        if (!playing) {
          playing = true;
          playStartedAt = readStart;
          if (!(maxPlayMs == 0 && ttsIsTurnStreamOpen()) &&
              (playEmotion != EMOTION_SPEAKING ||
               currentEmotion == EMOTION_IDLE ||
               currentEmotion == EMOTION_THINKING)) {
            setEmotion(playEmotion);
          }
        }
      }
    }
    if (millis() - lastUiPump >= 25) {
      pumpUI();
      lastUiPump = millis();
    }
  }
  finishTtsTlsUse(host, hs, hitMaxPlay, serverClosed || (maxPlayMs > 0));
  bool audioPlayed = false;
  if (!cancelRequest && playing) {
    if (!prebuf.asyncDirect) {
      if (!hitMaxPlay) {
        prebuf.flushRemaining();
        audioPlayed = true;
      } else if (prebuf.done) {
        audioPlayed = true;
      }
      spkFlush();
    } else {
      audioPlayed = true;
    }
  }
  if (!prebuf.asyncDirect) {
    spkEndSpeech();
    gFaceFrameMs = prevFaceMs;
  }
  net.leave();
  return audioPlayed ? 1 : 0;
}

bool speakFishAudio(const String &text, uint32_t maxPlayMs, Emotion playEmotion) {
  initTtsBuffers();
  String toSpeak = cleanForSpeechForProvider(
      text, false, true, (maxPlayMs > 0) ? TTS_MAX_CHARS : 0);
  Serial.printf("[TTS] speakFishAudio() model='%s' len=%d keyLen=%d heap=%u txHandle=%s\n",
                fishModel.c_str(), (int)toSpeak.length(), (int)fishKey.length(),
                (unsigned)ESP.getFreeHeap(), txHandle ? "OK" : "NULL");

  if (!txHandle || !fishKey.length() || WiFi.status() != WL_CONNECTED ||
      !toSpeak.length()) {
    return false;
  }

  bool anyOk = false;
  bool useAsync = false;
  if (maxPlayMs > 0) {
    anyOk = (ttsFishAudio(toSpeak, maxPlayMs, playEmotion) == 1);
  } else {
    useAsync = ttsAsyncBeginSession();
    static constexpr int kSafeTtsChunkChars = 420;
    size_t offset = 0;
    int chunkIdx = 0;
    String chunk;
    while (!cancelRequest &&
           nextSpeechChunk(toSpeak, offset, kSafeTtsChunkChars, chunk)) {
      if (!chunk.length())
        continue;
      if (chunkIdx > 0 && useAsync) {
        ttsAsyncWaitPrefetchWindow();
        if (cancelRequest)
          break;
      }
      if (ttsFishAudio(chunk, 0, playEmotion) == 1) {
        anyOk = true;
        chunkIdx++;
      } else {
        break;
      }
    }
  }
  if (useAsync) {
    ttsAsyncEndSession();
  } else {
    spkEndSpeech();
  }
  if (!cancelRequest) {
    audioDrainRxDmaOnly();
    wakeWordSuppressUntil(millis() + 2000UL);
  }
  if (currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
  Serial.printf("[TTS] speakFishAudio() returned %d\n", anyOk ? 1 : 0);
  return anyOk;
}
