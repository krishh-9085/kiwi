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
static SemaphoreHandle_t s_ttsTlsMux = nullptr;
static std::atomic<bool> s_fishPrewarmInFlight{false};
static std::atomic<int> s_ttsActiveUse{0};

static volatile uint32_t s_endOfSpeechAt = 0;
static uint32_t s_lastFishTlsMs = 0;
static uint32_t s_lastFishReqSentAt = 0;
static uint32_t s_lastFishTtfbMs = 0;
static bool s_lastFishReused = false;
static bool s_fishLatencyLoggedThisCall = false;

void initTtsTlsMutex() {
  if (!s_ttsTlsMux) {
    s_ttsTlsMux = xSemaphoreCreateMutex();
  }
}

void ttsMarkEndOfSpeech(uint32_t ms) {
  s_endOfSpeechAt = ms;
  s_fishLatencyLoggedThisCall = false;
}

static bool isFishProvider() {
  return (ttsProvider == "fish" || ttsProvider == "fishaudio");
}

static bool isGeminiProvider() {
  return (ttsProvider == "gemini" || ttsProvider == "google");
}

static bool hasGeminiTtsKey() {
  if (geminiTtsKey.length() > 0)
    return true;
  return ((llmProvider == "gemini" || llmKey.startsWith("AIza")) &&
          llmKey.length() > 0);
}

enum TtsProvIdx {
  TTS_IDX_SARVAM = 0,
  TTS_IDX_GEMINI = 1,
  TTS_IDX_FISH = 2,
  TTS_IDX_OPENROUTER = 3
};
static constexpr uint32_t TTS_QUOTA_COOLDOWN_MS = 10UL * 60UL * 1000UL;
static uint32_t s_ttsCooldownUntil[4] = {0, 0, 0, 0};

static bool isTtsProviderHealthy(TtsProvIdx idx) {
  uint32_t until = s_ttsCooldownUntil[idx];
  if (until == 0)
    return true;
  if ((int32_t)(millis() - until) >= 0) {
    s_ttsCooldownUntil[idx] = 0;
    return true;
  }
  return false;
}

static void markTtsProviderCooldown(TtsProvIdx idx, const char *label,
                                    int httpStatus) {
  uint32_t until = millis() + TTS_QUOTA_COOLDOWN_MS;
  s_ttsCooldownUntil[idx] = (until == 0) ? 1 : until;
  Serial.printf("[TTS] %s marked unhealthy for 10m (HTTP %d)\n", label,
                httpStatus);
  addTerminalLog(String("[TTS] ") + label + " paused 10m (HTTP " +
                 String(httpStatus) + " quota/credits)");
}

static bool hasAvailableTtsProvider() {
  if (ttsKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_SARVAM))
    return true;
  if (hasGeminiTtsKey() && isTtsProviderHealthy(TTS_IDX_GEMINI))
    return true;
  if (openrouterKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_OPENROUTER))
    return true;
  if (fishKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_FISH))
    return true;
  return false;
}

static bool isTtsQuotaError(int status, const String &errBody) {
  if (status == 402)
    return true;
  if (status != 429)
    return false;
  String low = errBody;
  low.toLowerCase();
  return low.indexOf("quota") >= 0 || low.indexOf("credit") >= 0 ||
         low.indexOf("insufficient") >= 0 || low.indexOf("balance") >= 0 ||
         low.indexOf("exhausted") >= 0 || low.indexOf("billing") >= 0 ||
         low.indexOf("resource_exhausted") >= 0;
}

static bool canUseTtsFallback(const char *prov) {
  if (strcmp(prov, "sarvam") == 0)
    return ttsKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_SARVAM);
  if (strcmp(prov, "gemini") == 0)
    return hasGeminiTtsKey() && isTtsProviderHealthy(TTS_IDX_GEMINI);
  if (strcmp(prov, "openrouter") == 0)
    return openrouterKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_OPENROUTER);
  if (strcmp(prov, "fish") == 0)
    return fishKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_FISH);
  return false;
}

static int runTtsProviderByName(const char *prov, const String &txt) {
  if (strcmp(prov, "sarvam") == 0)
    return ttsSarvam(txt);
  if (strcmp(prov, "gemini") == 0)
    return ttsGemini(txt);
  if (strcmp(prov, "openrouter") == 0)
    return ttsOpenRouter(txt);
  return ttsFishAudio(txt);
}

static bool chunkContainsWhisperCue(const String &chunk) {
  String low = chunk;
  low.toLowerCase();
  return low.indexOf("[whispering]") >= 0 || low.indexOf("<whisper>") >= 0;
}

static constexpr uint32_t kDeadTtsModelTtlMs = 10UL * 60UL * 1000UL;
struct DeadTtsEntry {
  String model;
  uint32_t markedAt = 0;
};
static DeadTtsEntry s_deadFishModels[6];
static int s_deadFishCount = 0;

static bool isDeadFishModel(const String &m) {
  uint32_t now = millis();
  for (int i = 0; i < s_deadFishCount; i++) {
    if (s_deadFishModels[i].model == m) {
      return (uint32_t)(now - s_deadFishModels[i].markedAt) < kDeadTtsModelTtlMs;
    }
  }
  return false;
}

static void markDeadFishModel(const String &m) {
  if (m.length() == 0)
    return;
  uint32_t now = millis();
  for (int i = 0; i < s_deadFishCount; i++) {
    if (s_deadFishModels[i].model == m) {
      s_deadFishModels[i].markedAt = now;
      return;
    }
  }
  if (s_deadFishCount < 6) {
    s_deadFishModels[s_deadFishCount++] = {m, now};
    Serial.printf("[TTS/Fish] Marked dead model (TTL 10m, 404): %s\n",
                  m.c_str());
  }
}

void clearDeadTtsModels() {
  if (s_deadFishCount > 0) {
    s_deadFishCount = 0;
    Serial.println("[TTS] Cleared dead-model cache");
  }
}

static int speakTtsChunk(const String &chunk, const String &provider,
                         bool allowFallback) {
  lastProgressAt = millis();
  spkSetSpeechWhisperMode(chunkContainsWhisperCue(chunk));
  const char *prim = "sarvam";
  if (provider == "fish" || provider == "fishaudio")
    prim = "fish";
  else if (provider == "gemini" || provider == "google")
    prim = "gemini";
  else if (provider == "openrouter")
    prim = "openrouter";

  int res = runTtsProviderByName(prim, chunk);
  if (!allowFallback || res != TTS_NONE || cancelRequest)
    return res;

  String fallbackTxt = (strcmp(prim, "fish") == 0)
                           ? stripAudioCues(stripFishScopedTags(chunk))
                           : chunk;
  fallbackTxt.trim();
  if (fallbackTxt.length() == 0)
    return res;

  static const char *const kFallbackOrder[4] = {"sarvam", "gemini",
                                                "openrouter", "fish"};
  for (const char *cand : kFallbackOrder) {
    if (strcmp(cand, prim) == 0 || !canUseTtsFallback(cand))
      continue;
    Serial.printf("[TTS] %s failed -> falling back to %s\n", prim, cand);
    addTerminalLog(String("[TTS] ") + prim + " failed -> falling back to " +
                   cand);
    res = runTtsProviderByName(cand, fallbackTxt);
    if (res != TTS_NONE || cancelRequest)
      break;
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
  if (!hasAvailableTtsProvider()) {
    Serial.println("[TTS] All configured TTS providers in quota cooldown; skipping.");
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
  bool useAsync = turnKeepOpen ? true : ttsAsyncBeginSession();
  const size_t uttStartSample =
      useAsync ? s_ringTotalPushed.load(std::memory_order_acquire) : 0;
  const int kSafeTtsChunkChars =
      (activeProv == "gemini")
          ? 1400
          : ((activeProv == "fish" || activeProv == "fishaudio")
                 ? 450
                 : (psramFound() ? 650 : 420));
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
    bool allowFallback = (chunkIdx == 0);
    int res = speakTtsChunk(chunk, activeProv, allowFallback);
    if (res == TTS_NONE && chunkIdx > 0 && !cancelRequest &&
        hasAvailableTtsProvider()) {
      waitMs((activeProv == "gemini") ? 800 : 300,
             []() -> bool { return (bool)cancelRequest; });
      if (!cancelRequest) {
        res = speakTtsChunk(chunk, activeProv, false);
      }
    }
    if (res == TTS_COMPLETE) {
      anyOk = true;
      chunkIdx++;
    } else if (res == TTS_PARTIAL) {
      anyOk = true;
      if (!cancelRequest) {
        addTerminalLog("[TTS] Partial chunk played; stopped at chunk " +
                       String(chunkIdx + 1));
      }
      break;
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
    if (span >= 1600) {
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

  // Reuse TTS TLS within a turn or quick follow-up (<= 120s) so a fresh
  // turn avoids an extra ~300-1300ms TLS handshake when the socket is still warm.
  bool canReuse = psramFound() && s_ttsTls.host == host &&
                  s_ttsTls.lastUsedAt != 0 &&
                  (uint32_t)(millis() - s_ttsTls.lastUsedAt) <= 120000UL &&
                  s_ttsTls.client.connected() &&
                  s_ttsTls.client.available() == 0;
  if (!canReuse) {
    s_ttsTls.reset();
    s_ttsTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
    s_ttsTls.client.setTimeout(timeoutMs);
    s_ttsTls.client.setHandshakeTimeout(handshakeSec);
    s_ttsTls.client.setNoDelay(true);
    uint32_t tlsT0 = millis();
    if (!tlsConnect(s_ttsTls.client, host, tag)) {
      s_ttsTls.reset();
      return false;
    }
    if (strcmp(tag, "TTS/FishAudio") == 0) {
      s_lastFishTlsMs = millis() - tlsT0;
      s_lastFishReused = false;
    }
    s_ttsTls.host = host;
  } else {
    s_ttsTls.client.setTimeout(timeoutMs);
    if (strcmp(tag, "TTS/FishAudio") == 0) {
      s_lastFishTlsMs = 0;
      s_lastFishReused = true;
    }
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
                                uint32_t headerWaitMs = 15000,
                                int *outHttpStatus = nullptr,
                                bool *outQuotaError = nullptr) {
  if (outServerClosed)
    *outServerClosed = false;
  if (outHttpStatus)
    *outHttpStatus = 0;
  if (outQuotaError)
    *outQuotaError = false;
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
    if (outHttpStatus)
      *outHttpStatus = status;
    if (outQuotaError)
      *outQuotaError = isTtsQuotaError(status, errBody);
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
                               const String &extraHeaderLine = "",
                               int *outHttpStatus = nullptr,
                               bool *outQuotaError = nullptr) {
  if (outHttpStatus)
    *outHttpStatus = 0;
  if (outQuotaError)
    *outQuotaError = false;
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
    if (strcmp(tag, "TTS/FishAudio") == 0) {
      s_lastFishReqSentAt = millis();
      s_lastFishTtfbMs = 0;
    }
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
    int httpStatus = 0;
    bool quotaErr = false;
    if (!readTtsHttpResponse(tag, client, hs, checkRedirect, !reused || attempt > 0,
                             &serverClosed,
                             reused ? reusedHeaderWaitMs : firstHeaderWaitMs,
                             &httpStatus, &quotaErr)) {
      s_ttsTls.reset();
      if (outHttpStatus)
        *outHttpStatus = httpStatus;
      if (outQuotaError)
        *outQuotaError = quotaErr;
      if (quotaErr || httpStatus == 429 ||
          (httpStatus >= 400 && httpStatus < 500)) {
        return false;
      }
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
  if (!isTtsProviderHealthy(TTS_IDX_SARVAM))
    return 0;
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
  if (isV4 && voiceParam.indexOf('_') < 0) {
    voiceParam = "shubh_enhi_ads";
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

  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    Serial.println("[TTS/Fish] TLS mutex busy.");
    return 0;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  HttpStream hs;
  bool serverClosed = false;
  int httpStatus = 0;
  bool quotaErr = false;
  if (!performTtsHttpPost("TTS/Sarvam", ttsEndpoint, key,
                          "api-subscription-key: " + key, body, 8000, 15000UL,
                          2500UL, net, host, hs, serverClosed, true, true, 8,
                          "", &httpStatus, &quotaErr)) {
    if (quotaErr)
      markTtsProviderCooldown(TTS_IDX_SARVAM, "Sarvam", httpStatus);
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
      serviceUi();
      lastUiPump = millis();
    }
    taskYIELD();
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
  if (!dec.finishPlayback(net))
    return TTS_NONE;
  bool streamComplete = (st == S_DONE) && !dec.aborted && !cancelRequest;
  return streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
}

int ttsGemini(const String &text) {
  if (!isTtsProviderHealthy(TTS_IDX_GEMINI))
    return 0;
  String fallbackKey =
      (llmProvider == "gemini" || llmKey.startsWith("AIza")) ? llmKey : String("");
  String key = geminiTtsKey.length() ? geminiTtsKey : fallbackKey;
  if (!key.length()) {
    Serial.println("[TTS/Gemini] No valid Gemini API key configured.");
    return 0;
  }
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
  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    Serial.println("[TTS/Fish] TLS mutex busy.");
    return 0;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  HttpStream hs;
  bool serverClosed = false;
  int httpStatus = 0;
  bool quotaErr = false;
  if (!performTtsHttpPost("TTS/Gemini", url, key, "x-goog-api-key: " + key,
                          body, 12000, 15000UL, 10000UL, net, host, hs,
                          serverClosed, true, true, 8, "", &httpStatus,
                          &quotaErr)) {
    if (quotaErr)
      markTtsProviderCooldown(TTS_IDX_GEMINI, "Gemini", httpStatus);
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
      serviceUi();
      lastUiPump = millis();
    }
    taskYIELD();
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
  if (!dec.finishPlayback(net))
    return TTS_NONE;
  bool streamComplete = (hs.finished || serverClosed) && gst != G_DECODE &&
                        !dec.aborted && !cancelRequest;
  return streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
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
  if (!isTtsProviderHealthy(TTS_IDX_FISH))
    return 0;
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
  {
    String preview =
        (text.length() > 180) ? (text.substring(0, 180) + "...") : text;
    Serial.printf("[TTS/Fish] payload=\"%s\"\n", preview.c_str());
  }

  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    Serial.println("[TTS/Fish] TLS mutex busy.");
    return 0;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  HttpStream hs;
  bool serverClosed = false;
  String activeModel = fishModel;
  if (isDeadFishModel(activeModel)) {
    if (activeModel == "s3-pro-free" || isDeadFishModel("s3-pro-free")) {
      return 0;
    }
    activeModel = "s3-pro-free";
  }
  String extraHdr =
      (activeModel.length() > 0) ? ("model: " + activeModel + "\r\n") : String("");
  int httpStatus = 0;
  bool quotaErr = false;
  bool postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                   "Authorization: Bearer " + fishKey, body,
                                   15000, 15000UL, 4000UL, net, host, hs,
                                   serverClosed, false, (maxPlayMs == 0), 12,
                                   extraHdr, &httpStatus, &quotaErr);
  if (quotaErr || httpStatus == 429) {
    markTtsProviderCooldown(TTS_IDX_FISH, "Fish Audio", httpStatus);
    return 0;
  }
  if (!postOk && httpStatus == 404) {
    markDeadFishModel(activeModel);
  }
  if (!postOk && !cancelRequest && httpStatus != 429 && httpStatus != 0 &&
      activeModel != "s3-pro-free" && !isDeadFishModel("s3-pro-free")) {
    Serial.printf(
        "[TTS/Fish] model '%s' failed, retrying with 's3-pro-free' (ref='%s')\n",
        activeModel.c_str(), refId.length() ? refId.c_str() : "(default)");
    addTerminalLog("[TTS/Fish] " + activeModel + " failed -> retrying s3-pro-free");
    hs = HttpStream();
    serverClosed = false;
    postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                "Authorization: Bearer " + fishKey, body,
                                15000, 15000UL, 4000UL, net, host, hs,
                                serverClosed, false, (maxPlayMs == 0), 12,
                                "model: s3-pro-free\r\n", &httpStatus, &quotaErr);
    if (quotaErr || httpStatus == 429) {
      markTtsProviderCooldown(TTS_IDX_FISH, "Fish Audio", httpStatus);
      return 0;
    }
    if (!postOk && httpStatus == 404) {
      markDeadFishModel("s3-pro-free");
    }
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
          if (!s_fishLatencyLoggedThisCall) {
            s_fishLatencyLoggedThisCall = true;
            uint32_t ttfb = (s_lastFishReqSentAt != 0)
                                ? (uint32_t)(readStart - s_lastFishReqSentAt)
                                : 0;
            uint32_t eosMs = (s_endOfSpeechAt != 0)
                                 ? (uint32_t)(readStart - s_endOfSpeechAt)
                                 : 0;
            Serial.printf(
                "[LATENCY] end_of_speech->first_audio=%lums fish_ttfb=%lums "
                "fish_tls=%lums reused=%d\n",
                (unsigned long)eosMs, (unsigned long)ttfb,
                (unsigned long)s_lastFishTlsMs, s_lastFishReused ? 1 : 0);
          }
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
      serviceUi();
      lastUiPump = millis();
    }
    taskYIELD();
  }
  finishTtsTlsUse(host, hs, hitMaxPlay, serverClosed || (maxPlayMs > 0));
  bool streamComplete = hs.finished || serverClosed || hitMaxPlay;
  TtsPlayResult res = TTS_NONE;
  if (!cancelRequest && playing) {
    if (!prebuf.asyncDirect) {
      if (!hitMaxPlay) {
        prebuf.flushRemaining();
        res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
      } else if (prebuf.done) {
        res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
      }
      spkFlush();
    } else {
      res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
    }
  }
  if (!prebuf.asyncDirect) {
    spkEndSpeech();
    gFaceFrameMs = prevFaceMs;
  }
  net.leave();
  return res;
}

int ttsOpenRouter(const String &text) {
  if (!isTtsProviderHealthy(TTS_IDX_OPENROUTER))
    return TTS_NONE;
  if (!openrouterKey.length()) {
    Serial.println("[TTS/OpenRouter] No OpenRouter API key configured.");
    return TTS_NONE;
  }

  String model = openrouterTtsModel.length()
                     ? openrouterTtsModel
                     : String(DEFAULT_OPENROUTER_TTS_MODEL);
  String voice = openrouterTtsVoice.length()
                     ? openrouterTtsVoice
                     : String(DEFAULT_OPENROUTER_TTS_VOICE);
  String url = openrouterTtsEndpoint.length()
                   ? openrouterTtsEndpoint
                   : String(DEFAULT_OPENROUTER_TTS_URL);

  (void)ttsGetCurrentProsody();
  Serial.printf("[TTS/OpenRouter] Model=%s Voice=%s len=%d\n", model.c_str(),
                voice.c_str(), (int)text.length());

  String body;
  body.reserve(text.length() + 196);
  body = "{\"model\":\"" + jsonEscape(model) + "\",\"input\":\"" +
         jsonEscape(text) + "\",\"voice\":\"" + jsonEscape(voice) +
         "\",\"response_format\":\"pcm\",\"stream_format\":\"audio\"}";

  String host;
  TtsNetGuard net;
  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    Serial.println("[TTS/Fish] TLS mutex busy.");
    return 0;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  HttpStream hs;
  bool serverClosed = false;
  int httpStatus = 0;
  bool quotaErr = false;
  if (!performTtsHttpPost("TTS/OpenRouter", url, openrouterKey,
                          "Authorization: Bearer " + openrouterKey, body, 15000,
                          15000UL, 5000UL, net, host, hs, serverClosed, true,
                          true, 10, "", &httpStatus, &quotaErr)) {
    if (quotaErr)
      markTtsProviderCooldown(TTS_IDX_OPENROUTER, "OpenRouter", httpStatus);
    return TTS_NONE;
  }

  uint32_t prevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  bool playing = false, haveLo = false;
  uint8_t lo = 0;
  uint8_t *rbuf = ttsRbuf;
  uint32_t readStart = millis();
  uint32_t lastUiPump = 0;

  TtsPrebuf prebuf;
  prebuf.asyncDirect = ttsIsAsyncActive();

  // Streaming 44.1 kHz -> SAMPLE_RATE (16 kHz) anti-aliased downsampler:
  // 2nd-order Butterworth LPF at fc=7kHz, fs=44.1kHz + linear interpolation.
  static constexpr float kB0 = 0.1435f;
  static constexpr float kB1 = 0.2870f;
  static constexpr float kB2 = 0.1435f;
  static constexpr float kA1 = -0.6807f;
  static constexpr float kA2 = 0.2547f;
  static constexpr float kResampStep = 44100.0f / (float)SAMPLE_RATE;

  float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;
  float prevFilt = 0.0f;
  bool havePrevFilt = false;
  float phase = 0.0f;

  while (!cancelRequest) {
    int n = httpReadBlock(hs, rbuf, ttsRbufMax);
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
        continue;
      }
      int16_t rawS = (int16_t)(lo | (rbuf[i] << 8));
      haveLo = false;

      float x0 = (float)rawS;
      float y0 = kB0 * x0 + kB1 * x1 + kB2 * x2 - kA1 * y1 - kA2 * y2;
      x2 = x1;
      x1 = x0;
      y2 = y1;
      y1 = y0;

      if (!havePrevFilt) {
        prevFilt = y0;
        havePrevFilt = true;
        prebuf.push((int16_t)constrain((long)lroundf(y0), -32768L, 32767L));
        if (!playing) {
          playing = true;
          if (!ttsIsTurnStreamOpen() &&
              (currentEmotion == EMOTION_IDLE ||
               currentEmotion == EMOTION_THINKING)) {
            setEmotion(EMOTION_SPEAKING);
          }
        }
        continue;
      }

      phase += 1.0f;
      while (phase >= kResampStep) {
        phase -= kResampStep;
        float frac = 1.0f - phase; // position in [0..1] between prevFilt and y0
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        float interp = prevFilt + (y0 - prevFilt) * frac;
        prebuf.push((int16_t)constrain((long)lroundf(interp), -32768L, 32767L));
        if (!playing) {
          playing = true;
          if (!ttsIsTurnStreamOpen() &&
              (currentEmotion == EMOTION_IDLE ||
               currentEmotion == EMOTION_THINKING)) {
            setEmotion(EMOTION_SPEAKING);
          }
        }
      }
      prevFilt = y0;
    }

    if (millis() - lastUiPump >= 25) {
      serviceUi();
      lastUiPump = millis();
    }
    taskYIELD();
  }

  finishTtsTlsUse(host, hs, cancelRequest, serverClosed);
  bool streamComplete = hs.finished || serverClosed;
  TtsPlayResult res = TTS_NONE;
  if (!cancelRequest && playing) {
    if (!prebuf.asyncDirect) {
      prebuf.flushRemaining();
      spkFlush();
    }
    res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
  }
  if (!prebuf.asyncDirect) {
    spkEndSpeech();
    gFaceFrameMs = prevFaceMs;
  }
  net.leave();
  return res;
}

static void prewarmFishTlsTask(void *arg) {
  (void)arg;
  if (WiFi.status() == WL_CONNECTED && isFishProvider() &&
      fishKey.length() > 0 && s_ttsActiveUse.load(std::memory_order_acquire) == 0) {
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t maxBlk = ESP.getMaxAllocHeap();
    uint32_t freePsram = psramFound() ? ESP.getFreePsram() : 0;
    // Safe floors (above runtime floors 38KB/18KB non-PSRAM, 64KB PSRAM / 24KB heap)
    bool lowMem = psramFound() ? (freePsram < 80000 || freeHeap < 32000)
                               : (freeHeap < 48000 || maxBlk < 22000);
    if (lowMem) {
      Serial.printf("[TTS/Fish] Pre-warm skipped (low mem: heap=%u maxblk=%u psram=%u)\n",
                    (unsigned)freeHeap, (unsigned)maxBlk, (unsigned)freePsram);
    } else {
      String host, path;
      if (parseUrl(fishEndpoint, host, path) && host.length() > 0) {
        if (!s_ttsTlsMux)
          initTtsTlsMutex();
        if (s_ttsTlsMux && xSemaphoreTake(s_ttsTlsMux, 0) == pdTRUE) {
          if (s_ttsActiveUse.load(std::memory_order_acquire) == 0 &&
              !(s_ttsTls.host == host && s_ttsTls.client.connected() &&
                s_ttsTls.client.available() == 0)) {
            uint32_t hb = ESP.getFreeHeap();
            uint32_t mb = ESP.getMaxAllocHeap();
            ensureDns(host);
            s_ttsTls.reset();
            s_ttsTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
            s_ttsTls.client.setTimeout(15000);
            s_ttsTls.client.setHandshakeTimeout(8);
            s_ttsTls.client.setNoDelay(true);
            uint32_t t0 = millis();
            if (s_ttsTls.client.connect(host.c_str(), 443)) {
              uint32_t ms = millis() - t0;
              s_ttsTls.host = host;
              s_ttsTls.lastUsedAt = millis();
              Serial.printf(
                  "[TTS/Fish] Pre-warm TLS ok in %lums (heap %u->%u maxblk %u->%u)\n",
                  (unsigned long)ms, (unsigned)hb, (unsigned)ESP.getFreeHeap(),
                  (unsigned)mb, (unsigned)ESP.getMaxAllocHeap());
            } else {
              s_ttsTls.reset();
              Serial.println("[TTS/Fish] Pre-warm TLS failed (non-fatal)");
            }
          }
          xSemaphoreGive(s_ttsTlsMux);
        }
      }
    }
  }
  s_fishPrewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmFishTlsAsync() {
  if (!isFishProvider() || fishKey.length() == 0)
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (s_ttsActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (s_ttsTls.client.connected() && s_ttsTls.client.available() == 0)
    return;
  bool expected = false;
  if (!s_fishPrewarmInFlight.compare_exchange_strong(expected, true,
                                                     std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmFishTlsTask, "fish_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_fishPrewarmInFlight.store(false, std::memory_order_release);
  }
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
