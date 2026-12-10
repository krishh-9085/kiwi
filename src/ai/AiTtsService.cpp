#include "ai/AiTtsService.h"
#include "ai/AiTransport.h"
#include "ai/AiTextTools.h"
#include "config/AppConfig.h"
#include "config/RootCaBundle.h"
#include "core/PsramUtils.h"
#include "core/Timing.h"
#include "hardware/AudioEngine.h"
#include "hardware/WakeWordEngine.h"
#include "face/FaceEngine.h"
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
static constexpr size_t kMaxReplaySamples = 240000; // 15s @ 16kHz = 480 KB PSRAM
static int16_t *s_replayPcm = nullptr;
static std::atomic<size_t> s_replaySamples{0};
static size_t s_replayWrite = 0;
static bool s_replayCapturing = false;

// PSRAM Async PCM Ring Buffer + Keep-Alive TLS Session (0ms inter-chunk gap)
static constexpr size_t kPcmRingSamples = 327680; // ~20.5s @ 16kHz = 640 KB PSRAM
static int16_t *s_pcmRing = nullptr;
static std::atomic<size_t> s_ringHead{0};
static std::atomic<size_t> s_ringTail{0};
static std::atomic<bool> s_ringEof{false};
static std::atomic<bool> s_asyncActive{false};
static TaskHandle_t s_asyncTask = nullptr;
static uint32_t s_asyncPrevFaceMs = FACE_FRAME_MS_ACTIVE;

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
      return;
    }
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

static void pcmRingPlayerTask(void *) {
  static constexpr size_t kMinStartSamples = 4000; // 250ms @ 16kHz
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
        if (s_replayCapturing && s_replayPcm &&
            s_replayWrite < kMaxReplaySamples) {
          s_replayPcm[s_replayWrite++] = sample;
        }
        spkPushSample(sample);
        t = (t + 1 == kPcmRingSamples) ? 0 : (t + 1);
        batch++;
      }
      s_ringTail.store(t, std::memory_order_release);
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
  s_asyncActive.store(true, std::memory_order_release);
  s_asyncPrevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  powerNotifyActivity();
  BaseType_t ok = xTaskCreatePinnedToCore(pcmRingPlayerTask, "tts_pcm", 3072,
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
    s_replayCapturing = false;
    return;
  }
  if (!s_replayPcm) {
    s_replayPcm = (int16_t *)kiwiPsramAlloc(kMaxReplaySamples * sizeof(int16_t));
  }
  if (s_replayPcm) {
    s_replayWrite = 0;
    s_replaySamples.store(0);
    s_replayCapturing = true;
  } else {
    s_replayCapturing = false;
  }
}

void ttsReplayEndTurn() {
  if (s_replayCapturing && s_replayWrite >= 1600) {
    s_replaySamples.store(s_replayWrite);
  }
  s_replayCapturing = false;
}

bool hasLastTtsReplay() {
  return s_replayPcm != nullptr && s_replaySamples.load() >= 1600;
}

bool playLastTtsReplay() {
  size_t total = s_replaySamples.load();
  if (!txHandle || !s_replayPcm || total < 1600)
    return false;

  bool prevCapture = s_replayCapturing;
  s_replayCapturing = false;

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
  s_replayCapturing = prevCapture;
  return !cancelRequest && !startRecording;
}

// ============================================================
static int speakTtsChunk(const String &chunk, bool isFish) {
  lastProgressAt = millis();
  int res = 0;
  if (isFish) {
    res = ttsFishAudio(chunk);
    if (res != 1 && !cancelRequest && ttsKey.length() > 0) {
      String fallbackTxt = stripAudioCues(chunk);
      fallbackTxt.trim();
      if (fallbackTxt.length() > 0) {
        Serial.println("[TTS] Fish Audio failed -> falling back to Sarvam TTS");
        addTerminalLog("[TTS] Fish failed -> falling back to Sarvam");
        res = ttsSarvam(fallbackTxt);
      }
    }
  } else {
    res = ttsSarvam(chunk);
    if (res != 1 && !cancelRequest && fishKey.length() > 0 && chunk.length() > 0) {
      Serial.println("[TTS] Sarvam TTS failed -> falling back to Fish Audio");
      addTerminalLog("[TTS] Sarvam failed -> falling back to Fish Audio");
      res = ttsFishAudio(chunk);
    }
  }
  return res;
}

bool speakText(const String &text, bool alreadyCleaned) {
  initTtsBuffers();
  bool isFish = (ttsProvider == "fish" || ttsProvider == "fishaudio");
  String toSpeak = alreadyCleaned
                       ? text
                       : cleanForSpeechForProvider(text, false, isFish, 0);
  Serial.printf("[TTS] speakText() prov='%s' len=%d heap=%u txHandle=%s\n",
                ttsProvider.c_str(), (int)toSpeak.length(), (unsigned)ESP.getFreeHeap(),
                txHandle ? "OK" : "NULL");

  if (!txHandle) {
    Serial.println("[TTS] Error: I2S speaker driver (txHandle) is NULL!");
    addTerminalLog("[TTS] Error: Speaker driver not initialized!");
    return false;
  }
  if (!toSpeak.length()) {
    Serial.println("[TTS] Warning: Text is empty after stripping cues.");
    return false;
  }

  bool useAsync = ttsAsyncBeginSession();
  static constexpr int kSafeTtsChunkChars = 420;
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
    int res = speakTtsChunk(chunk, isFish);
    if (res == 1) {
      anyOk = true;
      chunkIdx++;
    } else {
      break;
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
    if (s_replayCapturing && s_replayPcm && s_replayWrite < kMaxReplaySamples) {
      s_replayPcm[s_replayWrite++] = s;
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
      addTerminalLog("[TTS] Error: No Sarvam key in Web Portal Settings!");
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

  bool canReuse = psramFound() && s_ttsTls.host == host &&
                  s_ttsTls.lastUsedAt != 0 &&
                  (uint32_t)(millis() - s_ttsTls.lastUsedAt) <= 40000UL &&
                  s_ttsTls.client.connected() &&
                  s_ttsTls.client.available() == 0;
  if (!canReuse) {
    s_ttsTls.reset();
    s_ttsTls.client.setCACert(kKiwiTrustedRootCas);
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
                                bool *outServerClosed = nullptr) {
  if (outServerClosed)
    *outServerClosed = false;
  String line;
  if (!httpReadLine(client, line, 20000)) {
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

  float safePace = constrain(ttsPace, 0.50f, 2.00f);
  Serial.printf("[TTS/Sarvam] Model=%s Voice=%s Lang=%s Pace=%.2f (replyLang=%s)\n",
                ttsModel.c_str(), voiceParam.c_str(), langCode.c_str(),
                safePace, replyLang.c_str());

  String body = "{\"text\":\"" + jsonEscape(text) + "\",";
  if (isV4) {
    body += "\"language_code\":\"" + jsonEscape(langCode) + "\",";
  } else {
    body += "\"target_language_code\":\"" + jsonEscape(langCode) + "\",";
  }
  body += "\"speaker\":\"" + jsonEscape(voiceParam) + "\",";
  body += "\"model\":\"" + jsonEscape(ttsModel) + "\",";
  body += "\"pace\":" + String(safePace, 2) + ",";
  body += "\"loudness\":1.15,";
  body += "\"speech_sample_rate\":16000,\"enable_preprocessing\":false}";

  HttpStream hs;
  bool serverClosed = false;
  bool gotResponse = false;
  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    bool reused = false;
    if (!prepareTtsConnection("TTS/Sarvam", ttsEndpoint, key, host, path, net,
                              8000, 8, attempt == 0, &reused)) {
      return 0;
    }
    WiFiClientSecure &client = s_ttsTls.client;
    String reqHdr;
    reqHdr.reserve(256);
    reqHdr = "POST " + path + " HTTP/1.1\r\n" +
             "Host: " + host + "\r\n" +
             "api-subscription-key: " + key + "\r\n" +
             "Content-Type: application/json\r\n" +
             "Content-Length: " + String((unsigned)body.length()) + "\r\n" +
             "Connection: " + String(psramFound() ? "keep-alive" : "close") +
             "\r\n\r\n";
    if (!clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
        !clientWriteAll(client, (const uint8_t *)body.c_str(), body.length())) {
      s_ttsTls.reset();
      if (reused)
        continue;
      return 0;
    }
    hs = HttpStream();
    serverClosed = false;
    if (!readTtsHttpResponse("TTS/Sarvam", client, hs, true, !reused,
                             &serverClosed)) {
      s_ttsTls.reset();
      if (reused)
        continue;
      return 0;
    }
    gotResponse = true;
    break;
  }
  if (!gotResponse)
    return 0;

  enum ScanState { S_KEY, S_BRACKET, S_OPEN_Q, S_DECODE, S_DONE };
  ScanState st = S_KEY;
  static const char KEY[] = "\"audios\"";
  int keyPos = 0;
  int b64val = 0, b64bits = 0;
  enum WavState { WP_RIFF, WP_CH_HDR, WP_FMT, WP_SKIP, WP_DATA };
  WavState wp = WP_RIFF;
  uint8_t wpBuf[16];
  size_t wpPos = 0;
  uint32_t wpChunkLeft = 0;
  uint32_t wpFmtRead = 0;
  bool fmtSeen = false, dataSeen = false;
  uint32_t srcRate = 0;
  uint16_t channels = 1, bits = 16;
  bool playing = false, aborted = false;
  float step = 1.0f, fpos = 0, prev = 0;
  uint16_t chIdx = 0;
  int16_t firstCh = 0;
  bool haveLo = false;
  uint8_t lo = 0;

  uint32_t prevFaceMs = gFaceFrameMs.load();
  // Jitter Pre-Buffer (dynamic 160ms - 600ms): Prevents Wi-Fi packet latency from causing audio gaps
  TtsPrebuf prebuf;
  prebuf.asyncDirect = ttsIsAsyncActive();

  auto emitSample = [&](int16_t s) {
    if (chIdx == 0)
      firstCh = s;
    if (++chIdx >= channels) {
      chIdx = 0;
      // Fast path: Native 16kHz rate requires ZERO float resampling math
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
  };
  auto onWavByte = [&](uint8_t b) {
    if (aborted)
      return;
    if (wp == WP_DATA) {
      if (!haveLo) {
        lo = b;
        haveLo = true;
      } else {
        int16_t s = (int16_t)(lo | (b << 8));
        haveLo = false;
        emitSample(s);
      }
      return;
    }

    if (wp == WP_RIFF) {
      wpBuf[wpPos++] = b;
      if (wpPos == 12) {
        if (memcmp(wpBuf, "RIFF", 4) != 0 || memcmp(wpBuf + 8, "WAVE", 4) != 0) {
          aborted = true;
          return;
        }
        wp = WP_CH_HDR;
        wpPos = 0;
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
        } else if (memcmp(wpBuf, "data", 4) == 0 && fmtSeen) {
          wp = WP_DATA;
          dataSeen = true;
          step = (float)srcRate / (float)SAMPLE_RATE;
          if (currentEmotion == EMOTION_IDLE ||
              currentEmotion == EMOTION_THINKING) {
            setEmotion(EMOTION_SPEAKING);
          }
          gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
          playing = true;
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
        channels = wpBuf[2] | (wpBuf[3] << 8);
        srcRate = (uint32_t)wpBuf[4] | ((uint32_t)wpBuf[5] << 8) |
                  ((uint32_t)wpBuf[6] << 16) | ((uint32_t)wpBuf[7] << 24);
        bits = wpBuf[14] | (wpBuf[15] << 8);
        fmtSeen = true;
        if (bits != 16 || channels == 0 || srcRate < 8000 || srcRate > 96000) {
          aborted = true;
          return;
        }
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
  };

  uint8_t *rbuf = ttsRbuf;
  int n;
  uint32_t readStart = millis();
  uint32_t lastUiPump = 0;
  while (st != S_DONE) {
    if (cancelRequest) {
      aborted = true;
      break;
    }
    n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if (millis() - readStart > 12000)
        break;
      serviceUi();
      yield();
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
          onWavByte(byte);
          if (aborted) {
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
  if (psramFound() && !aborted && !cancelRequest && !serverClosed &&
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
  finishTtsTlsUse(host, hs, aborted, serverClosed);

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
  return audioPlayed ? 1 : 0;
}

int ttsFishAudio(const String &text, uint32_t maxPlayMs) {
  String host, path;
  TtsNetGuard net;

  String body = "{\"text\":\"" + jsonEscape(text) +
                "\",\"format\":\"pcm\",\"sample_rate\":16000";
  if (fishVoice.length() > 0 && fishVoice != "default") {
    body += ",\"reference_id\":\"" + jsonEscape(fishVoice) + "\"";
  }
  body += "}";

  HttpStream hs;
  bool serverClosed = false;
  bool gotResponse = false;
  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    bool reused = false;
    if (!prepareTtsConnection("TTS/FishAudio", fishEndpoint, fishKey, host, path,
                              net, 15000, 12, false, &reused)) {
      return 0;
    }
    WiFiClientSecure &client = s_ttsTls.client;
    String reqHdr;
    reqHdr.reserve(256);
    reqHdr = "POST " + path + " HTTP/1.1\r\n" +
             "Host: " + host + "\r\n" +
             "Authorization: Bearer " + fishKey + "\r\n";
    if (fishModel.length() > 0) {
      reqHdr += "model: " + fishModel + "\r\n";
    }
    reqHdr += "Content-Type: application/json\r\n";
    reqHdr += "Content-Length: " + String((unsigned)body.length()) + "\r\n";
    reqHdr += "Connection: " +
              String(psramFound() && maxPlayMs == 0 ? "keep-alive" : "close") +
              "\r\n\r\n";
    if (!clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
        !clientWriteAll(client, (const uint8_t *)body.c_str(), body.length())) {
      s_ttsTls.reset();
      if (reused)
        continue;
      return 0;
    }
    hs = HttpStream();
    serverClosed = false;
    if (!readTtsHttpResponse("TTS/FishAudio", client, hs, false, !reused,
                             &serverClosed)) {
      s_ttsTls.reset();
      if (reused)
        continue;
      return 0;
    }
    gotResponse = true;
    break;
  }
  if (!gotResponse)
    return 0;
  if (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_THINKING) {
    setEmotion(EMOTION_SPEAKING);
  }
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
      yield();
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

bool speakFishAudio(const String &text, uint32_t maxPlayMs) {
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
    anyOk = (ttsFishAudio(toSpeak, maxPlayMs) == 1);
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
      if (ttsFishAudio(chunk, 0) == 1) {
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
