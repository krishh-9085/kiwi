#include "integrations/MusicStreamService.h"
#include "ai/shared/AiTextTools.h"
#include "config/NetworkConfig.h"
#include "config/HardwareConfig.h"
#include "config/AiConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "net/WifiManager.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <memory>

// 80,000 samples * 2 bytes = 160 KB (~5.0s audio cushion @ 16 kHz) in PSRAM
static constexpr size_t kMusicRingSamples = 80000;
// Pre-buffer 1.5s (24,000 samples = 48 KB) before starting I2S playback
static constexpr size_t kMusicPrebufferSamples = 24000;

static int16_t *s_musicRing = nullptr;
static std::atomic<size_t> s_ringHead{0};
static std::atomic<size_t> s_ringTail{0};
static std::atomic<bool> s_httpEof{false};
static std::atomic<bool> s_musicActive{false};
static std::atomic<bool> s_stopRequested{false};
static std::atomic<bool> s_paused{false};
static std::atomic<int> s_lastHttpStatus{0};
static std::atomic<uint32_t> s_samplesPlayed{0};
static TaskHandle_t s_playerTask = nullptr;
static portMUX_TYPE s_clientMux = portMUX_INITIALIZER_UNLOCKED;
static WiFiClient *s_activeClient = nullptr;
static String s_currentSong;

static inline size_t ringAvailable() {
  size_t h = s_ringHead.load(std::memory_order_acquire);
  size_t t = s_ringTail.load(std::memory_order_acquire);
  return (h >= t) ? (h - t) : (kMusicRingSamples - t + h);
}

static inline size_t ringFreeSpace() {
  return (kMusicRingSamples - 1) - ringAvailable();
}

static bool ensureMusicRingAllocated() {
  if (s_musicRing)
    return true;
  if (psramFound()) {
    s_musicRing = (int16_t *)heap_caps_malloc(
        kMusicRingSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (!s_musicRing) {
    return false;
  }
  return true;
}

static void musicPcmPlayerTask(void *arg) {
  (void)arg;
  // Wait until pre-buffer fills (or HTTP finishes early)
  while (!s_stopRequested.load(std::memory_order_acquire) && !cancelRequest &&
         !startRecording) {
    if (ringAvailable() >= kMusicPrebufferSamples ||
        (s_httpEof.load(std::memory_order_acquire) && ringAvailable() > 0)) {
      break;
    }
    if (s_httpEof.load(std::memory_order_acquire) && ringAvailable() == 0) {
      s_playerTask = nullptr;
      vTaskDelete(nullptr);
      return;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }

  if (s_stopRequested.load(std::memory_order_acquire) || cancelRequest ||
      startRecording) {
    s_playerTask = nullptr;
    vTaskDelete(nullptr);
    return;
  }

  toneStop();
  spkBeginMusic();
  // Sync singing face to actual I2S audio start (after pre-buffer)
  setEmotion(EMOTION_SINGING);
  robotStateDesc = "Playing: " + s_currentSong;

  uint32_t popped = 0;
  bool aborted = false;
  while (!s_stopRequested.load(std::memory_order_acquire) && !cancelRequest &&
         !startRecording) {
    if (s_paused.load(std::memory_order_acquire)) {
      vTaskDelay(pdMS_TO_TICKS(30));
      continue;
    }
    size_t avail = ringAvailable();
    if (avail == 0) {
      if (s_httpEof.load(std::memory_order_acquire)) {
        break;
      }
      // Re-cushion to half pre-buffer on underrun instead of 60ms stutter
      robotStateDesc = "Buffering: " + s_currentSong;
      while (!s_stopRequested.load(std::memory_order_acquire) && !cancelRequest &&
             !startRecording && !s_httpEof.load(std::memory_order_acquire) &&
             ringAvailable() < (kMusicPrebufferSamples / 2)) {
        vTaskDelay(pdMS_TO_TICKS(25));
      }
      if (!s_stopRequested.load(std::memory_order_acquire) && !cancelRequest &&
          !startRecording && ringAvailable() > 0) {
        robotStateDesc = "Playing: " + s_currentSong;
      }
      continue;
    }

    size_t batch = (avail > 512) ? 512 : avail;
    size_t tail = s_ringTail.load(std::memory_order_relaxed);
    for (size_t i = 0; i < batch; i++) {
      int16_t sample = s_musicRing[tail];
      tail++;
      if (tail >= kMusicRingSamples)
        tail = 0;
      spkPushSample(sample);
      popped++;
      if ((popped & 255U) == 0) {
        s_samplesPlayed.store(popped, std::memory_order_relaxed);
        if (s_stopRequested.load(std::memory_order_acquire) || cancelRequest ||
            startRecording || s_paused.load(std::memory_order_acquire)) {
          if (!s_paused.load(std::memory_order_acquire))
            aborted = true;
          break;
        }
      }
    }
    s_samplesPlayed.store(popped, std::memory_order_relaxed);
    s_ringTail.store(tail, std::memory_order_release);
    if (aborted)
      break;
    taskYIELD();
  }

  if (aborted || s_stopRequested.load(std::memory_order_acquire) ||
      cancelRequest || startRecording) {
    spkAbortSpeech();
  } else {
    spkEndSpeech();
  }

  s_playerTask = nullptr;
  vTaskDelete(nullptr);
}

bool isMusicBridgeConfigured() {
  String u = musicBridgeUrl;
  u.trim();
  return u.startsWith("http://") || u.startsWith("https://");
}

bool isMusicStreaming() { return s_musicActive.load(std::memory_order_acquire); }

void stopMusicStream() {
  s_stopRequested.store(true, std::memory_order_release);
  s_paused.store(false, std::memory_order_release);
}

void pauseMusicStream() { s_paused.store(true, std::memory_order_release); }
void resumeMusicStream() { s_paused.store(false, std::memory_order_release); }
bool isMusicPaused() { return s_paused.load(std::memory_order_acquire); }

uint8_t getMusicBufferPercent() {
  if (!s_musicActive.load(std::memory_order_acquire))
    return 0;
  return (uint8_t)((ringAvailable() * 100ULL) / (kMusicRingSamples - 1));
}

uint32_t getMusicPlayedSeconds() {
  return s_samplesPlayed.load(std::memory_order_relaxed) / (uint32_t)SAMPLE_RATE;
}

int getLastMusicStreamStatus() {
  return s_lastHttpStatus.load(std::memory_order_acquire);
}

static String normalizedMusicBridgeBase() {
  String base = musicBridgeUrl;
  base.trim();
  while (base.endsWith("/"))
    base.remove(base.length() - 1);
  return base;
}

bool pingMusicBridge() {
  if (!isMusicBridgeConfigured() || WiFi.status() != WL_CONNECTED)
    return false;
  String url = normalizedMusicBridgeBase() + "/ping";
  const bool isHttps = url.startsWith("https://");
  std::unique_ptr<WiFiClientSecure> tlsClient;
  WiFiClient plainClient;
  WiFiClient *clientPtr = &plainClient;
  if (isHttps) {
    tlsClient.reset(new WiFiClientSecure());
    if (!tlsClient)
      return false;
    tlsClient->setCACert(kKiwiCloudRootCas);
    tlsClient->setHandshakeTimeout(3);
    clientPtr = tlsClient.get();
  }
  HTTPClient http;
  http.setConnectTimeout(2000);
  http.setTimeout(2500);
  if (!http.begin(*clientPtr, url))
    return false;
  int code = http.GET();
  http.end();
  return (code == 200);
}

static bool looksLikeTextOrHtml(const uint8_t *buf, int len) {
  if (!buf || len < 5)
    return false;
  if (memcmp(buf, "<!DOC", 5) == 0 || memcmp(buf, "<html", 5) == 0 ||
      memcmp(buf, "<HTML", 5) == 0 || memcmp(buf, "{\"err", 5) == 0) {
    return true;
  }
  return false;
}

bool streamMusicFromBridge(const String &songQuery) {
  s_lastHttpStatus.store(0, std::memory_order_release);
  if (!isMusicBridgeConfigured() || WiFi.status() != WL_CONNECTED)
    return false;

  // If another stream is active, stop it cleanly and wait before starting new one
  if (s_musicActive.load(std::memory_order_acquire)) {
    stopMusicStream();
    uint32_t waitStart = millis();
    while (s_musicActive.load(std::memory_order_acquire) &&
           (uint32_t)(millis() - waitStart) < 1500UL) {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(20));
    }
  }

  bool expected = false;
  if (!s_musicActive.compare_exchange_strong(expected, true,
                                             std::memory_order_acq_rel)) {
    Serial.println("[MUSIC] Previous stream still busy, rejecting new stream");
    return false;
  }

  if (!ensureMusicRingAllocated()) {
    Serial.println("[MUSIC] PSRAM ring buffer unavailable!");
    s_musicActive.store(false, std::memory_order_release);
    return false;
  }

  String base = musicBridgeUrl;
  base.trim();
  while (base.endsWith("/"))
    base.remove(base.length() - 1);

  String url = base + "/stream?q=" + urlEncode(songQuery);
  Serial.printf("[MUSIC] Connecting to bridge (%s)...\n",
                url.startsWith("https://") ? "HTTPS" : "HTTP");

  s_currentSong = songQuery;
  s_ringHead.store(0, std::memory_order_relaxed);
  s_ringTail.store(0, std::memory_order_relaxed);
  s_httpEof.store(false, std::memory_order_relaxed);
  s_stopRequested.store(false, std::memory_order_relaxed);
  s_paused.store(false, std::memory_order_relaxed);
  s_samplesPlayed.store(0, std::memory_order_relaxed);

  setEmotion(EMOTION_THINKING);
  robotStateDesc = "Loading: " + songQuery;

  const bool isHttps = url.startsWith("https://");
  std::unique_ptr<WiFiClientSecure> tlsClient;
  WiFiClient plainClient;
  WiFiClient *clientPtr = &plainClient;
  if (isHttps) {
    tlsClient.reset(new WiFiClientSecure());
    if (!tlsClient) {
      heap_caps_free(s_musicRing);
      s_musicRing = nullptr;
      s_musicActive.store(false, std::memory_order_release);
      return false;
    }
    tlsClient->setCACert(kKiwiCloudRootCas);
    tlsClient->setHandshakeTimeout(8);
    clientPtr = tlsClient.get();
  }
  clientPtr->setNoDelay(true);

  HTTPClient http;
  // HTTP/1.0 disables chunked encoding headers in raw PCM streams
  http.useHTTP10(true);
  // Allow up to 28s for initial YouTube search + ffmpeg startup before 200 OK headers
  http.setTimeout(28000);
  http.setConnectTimeout(4500);
  const char *hdrKeys[] = {"Content-Type"};
  http.collectHeaders(hdrKeys, 1);
  if (!http.begin(*clientPtr, url)) {
    Serial.println("[MUSIC] HTTP begin failed");
    s_lastHttpStatus.store(-1, std::memory_order_release);
    heap_caps_free(s_musicRing);
    s_musicRing = nullptr;
    s_musicActive.store(false, std::memory_order_release);
    return false;
  }

  portENTER_CRITICAL(&s_clientMux);
  s_activeClient = clientPtr;
  portEXIT_CRITICAL(&s_clientMux);

  int code = http.GET();

  portENTER_CRITICAL(&s_clientMux);
  s_activeClient = nullptr;
  portEXIT_CRITICAL(&s_clientMux);

  s_lastHttpStatus.store(code, std::memory_order_release);
  if (code != 200 || s_stopRequested.load(std::memory_order_acquire) ||
      cancelRequest || startRecording) {
    Serial.printf("[MUSIC] HTTP status %d (or aborted)\n", code);
    http.end();
    heap_caps_free(s_musicRing);
    s_musicRing = nullptr;
    s_musicActive.store(false, std::memory_order_release);
    return false;
  }

  String ct = http.header("Content-Type");
  ct.toLowerCase();
  if (ct.indexOf("text/html") >= 0 || ct.indexOf("application/json") >= 0 ||
      ct.indexOf("text/plain") >= 0) {
    Serial.printf("[MUSIC] Rejecting non-audio Content-Type: %s\n", ct.c_str());
    s_lastHttpStatus.store(-2, std::memory_order_release);
    http.end();
    heap_caps_free(s_musicRing);
    s_musicRing = nullptr;
    s_musicActive.store(false, std::memory_order_release);
    return false;
  }

  // Launch Core 0 I2S consumer task (priority 3)
  BaseType_t ok = xTaskCreatePinnedToCore(musicPcmPlayerTask, "music_pcm", 4096,
                                          nullptr, 3, &s_playerTask, 0);
  if (ok != pdPASS) {
    Serial.println("[MUSIC] Failed to start player task");
    http.end();
    heap_caps_free(s_musicRing);
    s_musicRing = nullptr;
    s_musicActive.store(false, std::memory_order_release);
    return false;
  }

  uint8_t netBuf[2048];
  WiFiClient *stream = http.getStreamPtr();
  uint32_t lastDataAt = millis();
  uint8_t carryByte = 0;
  bool hasCarry = false;
  bool checkedFirstBytes = false;
  bool streamTimedOut = false;

  while (http.connected() && !s_stopRequested.load(std::memory_order_acquire) &&
         !cancelRequest && !startRecording) {
    int avail = stream ? stream->available() : 0;
    if (avail > 0) {
      size_t freeSamp = ringFreeSpace();
      if (freeSamp < 1024) {
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(15));
        continue;
      }
      size_t maxBytes = freeSamp * sizeof(int16_t);
      if (maxBytes > sizeof(netBuf))
        maxBytes = sizeof(netBuf);
      if ((size_t)avail < maxBytes)
        maxBytes = (size_t)avail;

      int got = stream->readBytes(netBuf, maxBytes);
      if (got > 0) {
        if (!checkedFirstBytes) {
          checkedFirstBytes = true;
          if (looksLikeTextOrHtml(netBuf, got)) {
            Serial.println("[MUSIC] Rejecting HTML/JSON payload from bridge");
            s_lastHttpStatus.store(-2, std::memory_order_release);
            s_stopRequested.store(true, std::memory_order_release);
            break;
          }
        }
        lastDataAt = millis();
        lastProgressAt = lastDataAt;
        size_t head = s_ringHead.load(std::memory_order_relaxed);
        int idx = 0;
        if (hasCarry) {
          int16_t s = (int16_t)((uint16_t)carryByte | ((uint16_t)netBuf[0] << 8));
          s_musicRing[head] = s;
          head = (head + 1 >= kMusicRingSamples) ? 0 : head + 1;
          hasCarry = false;
          idx = 1;
        }
        while (idx + 1 < got) {
          int16_t s = (int16_t)((uint16_t)netBuf[idx] | ((uint16_t)netBuf[idx + 1] << 8));
          s_musicRing[head] = s;
          head = (head + 1 >= kMusicRingSamples) ? 0 : head + 1;
          idx += 2;
        }
        if (idx < got) {
          carryByte = netBuf[idx];
          hasCarry = true;
        }
        s_ringHead.store(head, std::memory_order_release);
      }
    } else {
      // 16s no-data timeout (aligned above bridge's 10s stall watchdog)
      if (millis() - lastDataAt > 16000UL) {
        Serial.println("[MUSIC] Stream timeout (no PCM for 16s)");
        streamTimedOut = true;
        break;
      }
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }

  s_httpEof.store(true, std::memory_order_release);
  http.end();

  // Wait for player task to drain remaining buffered audio (or abort on touch)
  while (s_playerTask != nullptr) {
    if (cancelRequest || startRecording) {
      s_stopRequested.store(true, std::memory_order_release);
    }
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(20));
  }

  // Free 160 KB PSRAM ring when stream completes so AI/TTS/TLS keeps headroom
  heap_caps_free(s_musicRing);
  s_musicRing = nullptr;

  audioDrainRxDmaOnly();
  wakeWordSuppressUntil(millis() + 1200UL);
  bool playedAudio = (s_samplesPlayed.load(std::memory_order_relaxed) > 0);
  if (streamTimedOut) {
    Serial.printf("[MUSIC] Truncated song (stalled after %lus played)\n",
                  (unsigned long)(s_samplesPlayed.load(std::memory_order_relaxed) /
                                  (uint32_t)SAMPLE_RATE));
  }
  s_musicActive.store(false, std::memory_order_release);
  return playedAudio;
}
