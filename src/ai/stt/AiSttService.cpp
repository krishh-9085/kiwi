#include "ai/stt/AiSttUpload.h"
#include "core/KiwiLog.h"
#include "ai/stt/AiSttService.h"
#include "behavior/state/CircadianEngine.h"
#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "ai/shared/AiTextTools.h"
#include "ai/shared/AiTransport.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>

std::atomic<bool> sttConnecting{false};
static std::atomic<bool> s_sttPrewarmInFlight{false};
static SemaphoreHandle_t s_sttTlsMux = nullptr;
static portMUX_TYPE s_sttTlsInitMux = portMUX_INITIALIZER_UNLOCKED;

SemaphoreHandle_t getSttTlsMux() {
  if (!s_sttTlsMux) {
    SemaphoreHandle_t created = xSemaphoreCreateMutex();
    if (!created)
      return nullptr;
    bool adopted = false;
    portENTER_CRITICAL(&s_sttTlsInitMux);
    if (!s_sttTlsMux) {
      s_sttTlsMux = created;
      adopted = true;
    }
    portEXIT_CRITICAL(&s_sttTlsInitMux);
    if (!adopted) {
      vSemaphoreDelete(created);
    }
  }
  return s_sttTlsMux;
}

static constexpr uint32_t kSttTlsReuseWindowMs = 45000UL;
static std::atomic<bool> s_sttPrewarmSkipLogged{false};

void resetSttPrewarmSkipLog() {
  s_sttPrewarmSkipLogged.store(false, std::memory_order_release);
}

bool isSttTlsWarm() {
  SemaphoreHandle_t mux = getSttTlsMux();
  if (!mux || xSemaphoreTake(mux, 0) != pdTRUE)
    return false;
  bool warm = (s_sttTls.host == "api.vachana.ai" &&
               s_sttTls.client.connected() &&
               (uint32_t)(millis() - s_sttTls.lastUsedAt) < kSttTlsReuseWindowMs);
  xSemaphoreGive(mux);
  return warm;
}

bool isSttPrewarmInFlight() {
  return s_sttPrewarmInFlight.load(std::memory_order_acquire);
}

bool closeIdleSttTls() {
  if (sttConnecting.load(std::memory_order_acquire))
    return false;
  SemaphoreHandle_t mux = getSttTlsMux();
  if (!mux || xSemaphoreTake(mux, pdMS_TO_TICKS(50)) != pdTRUE)
    return false;
  if (s_sttTls.lastUsedAt != 0 &&
      (uint32_t)(millis() - s_sttTls.lastUsedAt) < 10000UL) {
    xSemaphoreGive(mux);
    return false;
  }
  bool wasOpen = s_sttTls.client.connected() || s_sttTls.host.length() > 0;
  if (wasOpen) {
    s_sttTls.reset();
    Serial.println("[STT] Closed idle TLS socket");
  }
  xSemaphoreGive(mux);
  return wasOpen;
}

static void prewarmSttTlsTask(void *param) {
  (void)param;
  if (WiFi.status() == WL_CONNECTED && !isSleepLightActive()) {
    if (busyProcessing || isSpeechPlaying() || ttsIsAsyncActive() ||
        isLlmStreamActive()) {
      Serial.println("[PREWARM] skip leg=stt reason=busy");
    } else if (ESP.getFreeHeap() < 26000 ||
               ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
      Serial.println("[PREWARM] skip leg=stt reason=heap");
    } else {
      SttCfg cfg = resolveStt();
      if (cfg.isGnani() && cfg.key.length() > 0) {
        String host;
        String dummyPath;
        if (!parseUrl(cfg.url, host, dummyPath) || host.length() == 0) {
          host = "api.vachana.ai";
        }
        SemaphoreHandle_t mux = getSttTlsMux();
        if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(100)) == pdTRUE) {
          uint32_t now = millis();
          bool fresh = (s_sttTls.host == host && s_sttTls.client.connected() &&
                        (uint32_t)(now - s_sttTls.lastUsedAt) < kSttTlsReuseWindowMs);
          if (!fresh) {
            Serial.printf("[PREWARM] leg=stt phase=start free=%lu maxblk=%lu\n",
                          (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)ESP.getMaxAllocHeap());
            s_sttTls.reset();
            if (ensureDns(host)) {
              s_sttTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
              s_sttTls.client.setHandshakeTimeout(8);
              s_sttTls.client.setNoDelay(true);
              uint32_t tc0 = millis();
              if (tlsConnect(s_sttTls.client, host, "STT-PRE")) {
                s_sttTls.host = host;
                s_sttTls.lastUsedAt = millis();
                s_sttPrewarmSkipLogged.store(false, std::memory_order_release);
                Serial.printf("[STT] Pre-warm selected provider=gnani host=%s ok in %lums\n",
                              host.c_str(), (unsigned long)(millis() - tc0));
              } else {
                s_sttTls.reset();
                Serial.println("[STT] Pre-warm TLS failed (non-fatal)");
              }
            }
            Serial.printf("[PREWARM] leg=stt phase=done free=%lu maxblk=%lu\n",
                          (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)ESP.getMaxAllocHeap());
          }
          xSemaphoreGive(mux);
        }
      }
    }
  }
  s_sttPrewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmSttTlsAsync() {
  if (WiFi.status() != WL_CONNECTED || isSleepLightActive())
    return;
  if (busyProcessing || isSpeechPlaying() || startRecording)
    return;
  SttCfg cfg = resolveStt();
  if (!cfg.isGnani() || cfg.key.length() == 0)
    return;
  uint32_t freeH = ESP.getFreeHeap();
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  if (!psramFound() || ESP.getFreePsram() < 80000 ||
      freeH < 26000 || maxBlk < KIWI_VOICE_MIN_MAXBLK) {
    bool expectedLog = false;
    if (s_sttPrewarmSkipLogged.compare_exchange_strong(expectedLog, true,
                                                       std::memory_order_acq_rel)) {
      Serial.printf("[STT] Pre-warm skipped (heap free=%u maxblk=%u)\n",
                    (unsigned)freeH, (unsigned)maxBlk);
    }
    return;
  }
  SemaphoreHandle_t mux = getSttTlsMux();
  if (!mux || xSemaphoreTake(mux, 0) != pdTRUE)
    return;
  bool alreadyFresh = (s_sttTls.host == "api.vachana.ai" &&
                       s_sttTls.client.connected() &&
                       (uint32_t)(millis() - s_sttTls.lastUsedAt) < kSttTlsReuseWindowMs);
  xSemaphoreGive(mux);
  if (alreadyFresh)
    return;
  bool expected = false;
  if (!s_sttPrewarmInFlight.compare_exchange_strong(expected, true,
                                                    std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmSttTlsTask, "stt_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_sttPrewarmInFlight.store(false, std::memory_order_release);
  }
}



String recordAndTranscribe(uint32_t recordSeconds, uint32_t initialSilenceMs,
                           bool silentEntry) {
  // F35: clamp caller/config bounds to prevent overflow or absurd allocations
  if (recordSeconds < 2UL)
    recordSeconds = 2UL;
  else if (recordSeconds > 30UL)
    recordSeconds = 30UL;
  if (sttMaxSilenceMs < 300)
    sttMaxSilenceMs = 300;
  else if (sttMaxSilenceMs > 6000)
    sttMaxSilenceMs = 6000;
  if (!isfinite(sttRelK) || sttRelK < 0.0f)
    sttRelK = 0.0f;
  else if (sttRelK > 1.0f)
    sttRelK = 1.0f;
  if (initialSilenceMs < 1500UL)
    initialSilenceMs = 1500UL;
  else if (initialSilenceMs > 8000UL)
    initialSilenceMs = 8000UL;
  sttFail = "";
  lastLatRecMs = 0;
  lastLatSttMs = 0;
  lastLatLlmMs = 0;
  lastLatTtsMs = 0;
  lastLatTotalMs = 0;
  uint32_t recTurnStartAt = millis();
  uint32_t turnDetectAt = wakeLastDetectAt.load(std::memory_order_relaxed);
  SttCfg cfg = resolveStt();
  SttCfg altCfg;
  String altHost, altPath;
  bool altAvailable = sttResolveAlternate(cfg, altCfg, altHost, altPath);
  bool triedFallback = false;

  if (!cfg.key.length()) {
    if (altAvailable) {
      cfg = altCfg;
      altAvailable = false;
    } else {
      Serial.println("[STT] No API key.");
      sttFail = "no API key";
      sttConnecting.store(false);
      preWakeReset();
      return "";
    }
  }
  struct SttReplayBuf {
    int16_t *pcm = nullptr;
    size_t cap = 0;
    size_t count = 0;
    void init(size_t maxSamples) {
      if (maxSamples == 0 || !psramFound())
        return;
      pcm = (int16_t *)heap_caps_malloc(maxSamples * sizeof(int16_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (pcm) {
        cap = maxSamples;
        count = 0;
      }
    }
    inline void push(int16_t s) {
      if (pcm && count < cap) {
        pcm[count++] = s;
      }
    }
    void release() {
      if (pcm) {
        heap_caps_free(pcm);
        pcm = nullptr;
      }
      cap = 0;
      count = 0;
    }
    ~SttReplayBuf() { release(); }
  };

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[STT] No Wi-Fi.");
    sttFail = "no Wi-Fi";
    sttConnecting.store(false);
    preWakeReset();
    return "";
  }
  if (!rxHandle) {
    Serial.println("[STT] Mic not ready.");
    sttFail = "mic not ready";
    sttConnecting.store(false);
    preWakeReset();
    return "";
  }
  String host, path;
  if (!parseUrl(cfg.url, host, path)) {
    if (altAvailable) {
      cfg = altCfg;
      host = altHost;
      path = altPath;
      altAvailable = false;
      triedFallback = true;
    } else {
      sttFail = "bad URL";
      sttConnecting.store(false);
      preWakeReset();
      return "";
    }
  }
  KLOG_DEBUG("[STT] Provider=%s lang=%s model=%s\n",
                cfg.provider.c_str(), sttLang.c_str(),
                cfg.model.c_str());
  KLOG_DEBUG("[STT] Free heap: %u  max block: %u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  setEmotion(EMOTION_LISTENING);
  bool hasPreWakeEntry = !silentEntry && (preWakeHasData() || preWakeIsBridgeActive());
  if (!hasPreWakeEntry && !silentEntry) {
    soundListening();
  }
  // Finish listening chime / any active prompt tone while easing face into
  // listening pose
  powerRequestCpuFreq(240);
  uint32_t toneWaitStart = millis();
  while (isTonePlaying() && (millis() - toneWaitStart < 130)) {
    updateTonePlayer();
    serviceUi();
    yield();
  }

  bool apWasUp = suspendLocalNet();
  serviceUi(); // Keep face alive after network suspend

  bool chunkedUploadOpen = false;
  SemaphoreHandle_t sttMux = getSttTlsMux();
  struct SttTlsLockGuard {
    SemaphoreHandle_t mux = nullptr;
    bool locked = false;
    bool acquireBounded(uint32_t timeoutMs, bool waitPrewarm) {
      if (!mux || locked)
        return locked;
      uint32_t waitStart = millis();
      while ((uint32_t)(millis() - waitStart) < timeoutMs) {
        if (cancelRequest)
          return false;
        if (!waitPrewarm || !s_sttPrewarmInFlight.load(std::memory_order_acquire)) {
          if (xSemaphoreTake(mux, pdMS_TO_TICKS(10)) == pdTRUE) {
            locked = true;
            return true;
          }
        }
        pumpUI();
        yield();
      }
      return false;
    }
    void release() {
      if (locked && mux) {
        xSemaphoreGive(mux);
        locked = false;
      }
    }
    ~SttTlsLockGuard() { release(); }
  };
  SttTlsLockGuard sttLock{sttMux, false};

  auto bail = [&](const char *why) -> String {
    Serial.printf("[STT] FAIL: %s\n", why);
    bool ownReset = sttLock.locked;
    if (!ownReset && sttMux &&
        !s_sttPrewarmInFlight.load(std::memory_order_acquire)) {
      ownReset = (xSemaphoreTake(sttMux, pdMS_TO_TICKS(50)) == pdTRUE);
      if (ownReset)
        sttLock.locked = true;
    }
    if (ownReset) {
      if (chunkedUploadOpen && s_sttTls.client.connected()) {
        static const char kTerm[] = "0\r\n\r\n";
        size_t tw = s_sttTls.client.write((const uint8_t *)kTerm, 5);
        Serial.printf("[STT] Sent chunked terminator on bail (%s, bytes=%u)\n",
                      why, (unsigned)tw);
        chunkedUploadOpen = false;
      }
      s_sttTls.reset();
    }
    sttLock.release();
    sttFail = why;
    sttConnecting.store(false);
    wakeLastDetectAt.store(0);
    soundLevelResetListening();
    restoreWebAndAP(apWasUp);
    return String("");
  };

  if (!psramFound() && ESP.getMaxAllocHeap() < 26000)
    return bail("low memory");
  if (WiFi.status() != WL_CONNECTED) {
    uint32_t tw = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - tw < 4000) {
      serviceUi();
      yield();
    }
    if (WiFi.status() != WL_CONNECTED)
      return bail("Wi-Fi dropped");
  }
  serviceUi();
  const String boundary = sttMakeBoundary();
  const uint32_t recordSamples = SAMPLE_RATE * recordSeconds;
  SttReplayBuf replayBuf;
  if (psramFound()) {
    replayBuf.init(recordSamples);
  }
  const bool captureFirst = (replayBuf.pcm != nullptr);

  // Hissa 1: Capture-first path acquires mic and records into PSRAM immediately;
  // TLS connect/upload happens AFTER recording ends so network stalls never drop speech.
  uint32_t freeHeapStt = ESP.getFreeHeap();
  uint32_t maxBlkStt = ESP.getMaxAllocHeap();
  uint32_t freePsramStt = psramFound() ? ESP.getFreePsram() : 0;
  Serial.printf("[HEAP] Turn start: free=%lu maxblk=%lu ratio=%lu%% psram=%lu\n",
                (unsigned long)freeHeapStt, (unsigned long)maxBlkStt,
                (unsigned long)(freeHeapStt > 0 ? (maxBlkStt * 100UL) / freeHeapStt : 0),
                (unsigned long)freePsramStt);
  bool sttHeapOk = (maxBlkStt >= KIWI_VOICE_MIN_MAXBLK) &&
                   (psramFound() ? (freePsramStt >= 80000 && freeHeapStt >= 32000)
                                 : (freeHeapStt >= 48000 && maxBlkStt >= 22000));
  if (maxBlkStt < KIWI_VOICE_MIN_MAXBLK) {
    Serial.printf("[HEAP] WARN: low maxblk (%lu < %lu); skipping STT TLS reuse\n",
                  (unsigned long)maxBlkStt, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
  }
  bool useKeepAlive = !captureFirst && psramFound() && sttHeapOk;
  WiFiClientSecure &client = s_sttTls.client;
  bool reusedPrimary = false;
  uint32_t sttConnectMs = 0;
  uint32_t sttIdleMs = 0;
  String part1, part2, ending;

  if (!captureFirst) {
    sttConnecting.store(true);
    // Single-owner TLS access: wait up to 6000ms for any in-flight pre-warm task
    // and acquire s_sttTlsMux BEFORE touching s_sttTls.client. NEVER connect unlocked.
    if (!sttLock.acquireBounded(6000UL, true)) {
      Serial.println("[STT] WARN: TLS mutex busy after 6000ms; aborting without unlocked connect");
      return bail("tls busy");
    }
    sttIdleMs = (s_sttTls.lastUsedAt != 0)
                    ? (uint32_t)(millis() - s_sttTls.lastUsedAt)
                    : 0;
    bool canReuseStt = false;
    if (s_sttTls.lastUsedAt != 0 || s_sttTls.client.connected()) {
      const char *resetReason = nullptr;
      if (s_sttTls.host != host)
        resetReason = "host";
      else if (sttIdleMs > 120000UL)
        resetReason = "idle";
      else if (!sttHeapOk)
        resetReason = "heap";
      else if (!s_sttTls.client.connected() || s_sttTls.client.available() != 0)
        resetReason = "error";
      if (resetReason) {
        KLOG_DEBUG("[STT] tls reset reason=%s\n", resetReason);
        s_sttTls.reset();
      } else {
        canReuseStt = true;
      }
    }
    if (!canReuseStt) {
      client.setCACert(kiwiRootCasForHost(host.c_str()));
      client.setHandshakeTimeout(8);
      client.setNoDelay(true);
    }
    client.setTimeout(canReuseStt ? 4000 : 8000);

    bool connectedOk = ensureDns(host);
    if (connectedOk) {
      pumpUI();
      if (s_sttTls.host == host && client.connected() &&
          s_sttTls.client.available() == 0) {
        reusedPrimary = true;
      } else {
        uint32_t tc0 = millis();
        connectedOk = tlsConnect(client, host, "STT");
        sttConnectMs = millis() - tc0;
      }
    }
    KLOG_DEBUG("[STT] tls reused=%d connect=%lums idle=%lums\n",
               reusedPrimary ? 1 : 0, (unsigned long)sttConnectMs,
               (unsigned long)sttIdleMs);
    if (!connectedOk && altAvailable) {
      Serial.printf("[STT] Primary %s unreachable -> falling back to %s\n",
                    cfg.provider.c_str(), altCfg.provider.c_str());
      s_sttTls.reset();
      reusedPrimary = false;
      cfg = altCfg;
      host = altHost;
      path = altPath;
      altAvailable = false;
      triedFallback = true;
      connectedOk = ensureDns(host);
      if (connectedOk) {
        pumpUI();
        client.setCACert(kiwiRootCasForHost(host.c_str()));
        connectedOk = tlsConnect(client, host, "STT-FB");
      }
    }
    if (!connectedOk)
      return bail("connect failed");
    sttLock.release();
    pumpUI();

    sttBuildMultipartParts(cfg, boundary, part1, part2, ending);
    String reqHdr;
    reqHdr.reserve(320);
    String authHdr = cfg.isGnani()
                         ? ("X-API-Key-ID: " + cfg.key + "\r\n")
                         : (cfg.sarvam ? ("api-subscription-key: " + cfg.key + "\r\n")
                                       : ("Authorization: Bearer " + cfg.key + "\r\n"));
    reqHdr = "POST " + path + " HTTP/1.1\r\n" +
             "Host: " + host + "\r\n" +
             authHdr +
             "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n" +
             "Transfer-Encoding: chunked\r\n" +
             "Connection: " + String(useKeepAlive ? "keep-alive" : "close") +
             "\r\n\r\n";

    static uint8_t wav[44];
    makeWavHeader(wav, 0xFFFFFFFF);
    auto sendPreMicHeader = [&]() -> bool {
      return clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) &&
             sttWriteChunk(client, (const uint8_t *)part1.c_str(), part1.length()) &&
             sttWriteChunk(client, wav, 44);
    };
    if (!sendPreMicHeader()) {
      if (reusedPrimary) {
        if (!sttLock.acquireBounded(3000UL, true)) {
          Serial.println("[STT] WARN: TLS mutex busy during reconnect");
          return bail("tls busy");
        }
        s_sttTls.reset();
        reusedPrimary = false;
        client.setCACert(kiwiRootCasForHost(host.c_str()));
        client.setTimeout(8000);
        client.setHandshakeTimeout(8);
        client.setNoDelay(true);
        if (!ensureDns(host) || !tlsConnect(client, host, "STT") ||
            !sendPreMicHeader()) {
          return bail("upload failed");
        }
        sttLock.release();
      } else {
        return bail("upload failed");
      }
    }
    chunkedUploadOpen = true;
  } else {
    // Capture-first: release any stale idle STT socket only after lock if low heap,
    // never stall mic acquisition for TLS.
    sttConnecting.store(false);
    if (maxBlkStt < KIWI_VOICE_MIN_MAXBLK && sttMux &&
        !s_sttPrewarmInFlight.load(std::memory_order_acquire) &&
        xSemaphoreTake(sttMux, 0) == pdTRUE) {
      s_sttTls.reset();
      xSemaphoreGive(sttMux);
    }
  }

  struct SttMicGuard {
    bool micYielded = false;
    bool rxLocked = false;
    void acquire() {
      if (!micYielded) {
        micYielded = wakeWordAcquireMic(150);
        if (!micYielded) {
          Serial.println("[STT] WARN: wakeWordAcquireMic failed");
        }
      }
      if (!rxLocked) {
        rxLocked = audioRxLock(200);
        if (!rxLocked) {
          Serial.println("[STT] WARN: audioRxLock failed");
        }
      }
    }
    void release() {
      if (rxLocked) {
        audioRxUnlock();
        rxLocked = false;
      }
      if (micYielded) {
        wakeWordReleaseMic();
        micYielded = false;
      }
    }
    ~SttMicGuard() { release(); }
  };

  bool bridgeWasActive = !silentEntry && preWakeIsBridgeActive();
  if (bridgeWasActive && !preWakeHasData()) {
    uint32_t waitPushStart = millis();
    while (preWakeIsBridgeActive() && !preWakeHasData() &&
           (uint32_t)(millis() - waitPushStart) < 150UL) {
      pumpUI();
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  if (bridgeWasActive && preWakeIsBridgeActive()) {
    preWakeWaitBridgeStop(60);
  }
  bool hasPreWake = !silentEntry && preWakeHasData();
  SttMicGuard micGuard;
  micGuard.acquire();

  setEmotion(EMOTION_LISTENING);
  pumpUI();
  if (!hasPreWake && !bridgeWasActive) {
    drainMic(); // Flush prompt chime / ambient residue from mic buffer before
                // recording
    pumpUI();
  }
  if (!micSlotLocked && getMicSlot() < 0) {
    detectMicSlot();
    pumpUI();
  }
  robotStateDesc = silentEntry ? "Follow-up listening..." : "Listening...";
  setEmotion(EMOTION_LISTENING);
  // Keep sttConnecting=true and soundLevel intact during pre-wake drain
  // so listening dots stay active instead of dropping to breath height.
  if (!hasPreWake) {
    sttConnecting.store(false);
    soundLevelResetListening();
  }
  {
    uint32_t wDet = wakeLastDetectAt.load();
    if (wDet != 0) {
      KLOG_DEBUG("[WAKE] detect->recording=%lums tls_reused=%d\n",
                    (unsigned long)(millis() - wDet), reusedPrimary ? 1 : 0);
      wakeLastDetectAt.store(0);
    }
    static uint32_t s_lastI2cErrSnap = 0;
    uint32_t curI2cErr = gPerfI2cErrTotal.load(std::memory_order_relaxed);
    uint32_t deltaI2cErr = curI2cErr - s_lastI2cErrSnap;
    s_lastI2cErrSnap = curI2cErr;
  uint32_t maxGapSnap = gPerfWakeConnectMaxGapMs.exchange(0);
  if (gPerfWakeAvgProb > 0.0f) {
    kiwiLogWake(gPerfWakeModelName, gPerfWakeAvgProb, gPerfWakeFirstFrameMs,
                maxGapSnap);
    gPerfWakeAvgProb = 0.0f;
    gPerfWakeFirstFrameMs = 0;
  }
  KLOG_DEBUG("[PERF] wake_connect max_frame_gap=%lums max_tickFace=%lums "
             "lock_fails=%lu i2c_err=%lu\n",
             (unsigned long)maxGapSnap,
             (unsigned long)gPerfWakeConnectMaxTickMs.exchange(0),
             (unsigned long)gPerfDisplayLockFails.exchange(0),
             (unsigned long)deltaI2cErr);
  }
  Serial.printf(
      "[STT] Recording %lu s (mic slot %d%s, gain %.1f, preWake=%s)...\n",
      (unsigned long)recordSeconds, micSlot, micSlotLocked ? " [cached]" : "",
      (double)MIC_GAIN, hasPreWake ? "YES" : "NO");

  constexpr size_t RAW_BYTES = AUDIO_FRAMES * 2 * sizeof(int32_t);
  constexpr size_t OUT_BYTES = UPLOAD_BATCH * 2;
  struct SttWorkBufs {
    int32_t *raw = nullptr;
    uint8_t *out = nullptr;
    bool init(size_t rawBytes, size_t outBytes) {
      raw = (int32_t *)malloc(rawBytes);
      if (psramFound()) {
        out = (uint8_t *)heap_caps_malloc(outBytes,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      }
      if (!out) {
        out = (uint8_t *)malloc(outBytes);
      }
      return raw != nullptr && out != nullptr;
    }
    void release() {
      if (raw) {
        free(raw);
        raw = nullptr;
      }
      if (out) {
        free(out);
        out = nullptr;
      }
    }
    ~SttWorkBufs() { release(); }
  };
  SttWorkBufs workBufs;
  if (!workBufs.init(RAW_BYTES, OUT_BYTES))
    return bail("low memory");
  int32_t *raw = workBufs.raw;
  uint8_t *out = workBufs.out;
  int outPos = 0;
  uint32_t sent = 0, lastProgress = 0;
  float prevIn = 0, prevOut = 0;
  float sumAbs = 0;
  uint32_t vuMax = 0;

  // ---- Endpointer constants (read from config, applied once) ----------------
  // Block size: 50 ms
  const uint32_t BLK = SAMPLE_RATE / 20;
  // Confident trailing silence clamped to 600..900 ms; weak = confident + 400 ms
  const uint32_t CONF_TRAIL_MS = (uint32_t)constrain(sttTrailingMs, 600, 900);
  const uint32_t WEAK_TRAIL_MS = CONF_TRAIL_MS + 400UL;
  // Trailing silence threshold (samples)
  const uint32_t TRAILING_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * CONF_TRAIL_MS / 1000UL);
  const uint32_t WEAK_TRAILING_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * WEAK_TRAIL_MS / 1000UL);
  // Hard-cap: stop unconditionally after this much time without strong speech
  const uint32_t MAX_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * (uint32_t)sttMaxSilenceMs / 1000UL);
  // Minimum speech before we look for silence
  const uint32_t MIN_SPEECH_SAMPLES = (SAMPLE_RATE * 20) / 100; // 200 ms
  // Initial timeout before any speech (default 3.0s; 4.0s on soft follow-up)
  const uint32_t INITIAL_SILENCE_TIMEOUT_SAMPLES =
      (uint32_t)(((uint64_t)SAMPLE_RATE * initialSilenceMs) / 1000UL);

  // ---- Endpointer state variables -------------------------------------------
  uint32_t blkN = 0;
  float blkSum = 0, blkDiffSum = 0, prevYForHf = 0, maxBlkAvg = 0;
  bool speechStarted = false;
  bool haveFirstSpeechSample = false;
  bool haveLastSpeechSample = false;
  size_t firstSpeechSample = 0;
  size_t lastSpeechSample = 0;
  bool captureStopped = false;
  bool followUpWeakAbort = false;
  uint32_t consecutiveSpeechBlocks = 0;
  uint32_t consecutiveStrongEntryBlocks = 0;
  uint32_t silenceSamples = 0;
  uint32_t sinceBestSamples = 0;
  float prevBlkAvg = 0.0f;
  float prevBlkAvgBeforeOnset = 0.0f;
  bool hasPrevBlkBeforeOnset = false;
  uint32_t speechSamples = 0;
  uint32_t liveSpeechSamples = 0;
  uint32_t speechStartLiveSent = 0;
  uint32_t aboveGateSpikes = 0;
  uint32_t weakPostSpeechBlocks = 0;
  uint32_t liveSent = 0;

  // ---- Noise floor & gate ---------------------------------------------------
  // Seed from wake-word ambient tracker (scaled to post-gain STT units, capped at 1400).
  float ambientSeed = wakeAmbientSttLevel();
  float noiseFloor = (ambientSeed > 0.0f)
                         ? constrain(ambientSeed, 50.0f, 1400.0f)
                         : 200.0f;
  const float seedNoiseFloor = noiseFloor;
  uint32_t clippedSamples = 0;
  float peakSpeechEnergy = 0.0f; // running max over strong speech blocks
  // Speech-entry gate: stricter on silent follow-up to ignore TV/background
  auto computeSpeechGate = [&]() -> float {
    return silentEntry ? max(320.0f, noiseFloor * 1.9f)
                       : max(260.0f, noiseFloor * 1.75f);
  };
  // Hissa 2: peak-relative silence gate decoupled from inflated noise floor
  auto computeSilenceGate = [&]() -> float {
    if (peakSpeechEnergy > 0.0f) {
      return max(250.0f, peakSpeechEnergy * 0.18f);
    }
    return max(170.0f, computeSpeechGate() * 0.85f);
  };

  float speechActivityGate = computeSpeechGate();

  // Mic slot auto-calibration accumulators (live mic path only)
  float calibSumL = 0, calibSumR = 0;
  uint32_t micSlotCalibSamples = 0;
  bool micSlotCalibDone = micSlotLocked;

  // ---- Inline block processor -----------------------------------------------
  auto processBlock = [&](float avg, bool inPreWake, float hfRatio) {

    if (avg > maxBlkAvg)
      maxBlkAvg = avg;
    speechActivityGate = computeSpeechGate();
    float silGate = computeSilenceGate();

    if (!speechStarted) {
      // --- Pre-speech: detect onset, adapt noise floor slowly on low blocks ---
      if (avg >= speechActivityGate) {
        consecutiveSpeechBlocks++;
        if (avg >= noiseFloor * 1.9f)
          consecutiveStrongEntryBlocks++;
        else
          consecutiveStrongEntryBlocks = 0;
        const bool spikeEntry = (avg >= noiseFloor * 2.6f) && (consecutiveSpeechBlocks >= 2);
        // Enter on 3 consecutive blocks >= gate, or 2 >= bg*1.9 (no 1-block fan/click trigger)
        if (consecutiveSpeechBlocks >= 3 ||
            consecutiveStrongEntryBlocks >= 2 ||
            spikeEntry) {
          speechStarted = true;
          speechSamples = BLK * consecutiveSpeechBlocks;
          if (!inPreWake) {
            liveSpeechSamples += BLK * consecutiveSpeechBlocks;
            speechStartLiveSent = liveSent;
            if (!haveFirstSpeechSample) {
              uint32_t onsetSamples = BLK * consecutiveSpeechBlocks;
              firstSpeechSample =
                  (sent >= onsetSamples) ? (sent - onsetSamples) : 0;
              haveFirstSpeechSample = true;
            }
            lastSpeechSample = sent;
            haveLastSpeechSample = true;
          }
          peakSpeechEnergy = spikeEntry
              ? (avg * 0.7f)
              : (hasPrevBlkBeforeOnset ? min(avg, prevBlkAvgBeforeOnset)
                                       : (avg * 0.5f));
          prevBlkAvg = avg;
          silenceSamples = 0;
          sinceBestSamples = 0;
          aboveGateSpikes = 0;
          weakPostSpeechBlocks = 0;
          KLOG_DEBUG("[STT] Speech started at %.2fs (level=%.0f gate=%.0f "
                        "noise=%.0f%s)\n",
                        (float)sent / SAMPLE_RATE, avg, speechActivityGate,
                        noiseFloor, inPreWake ? " pre-wake" : "");
        }
      } else {
        consecutiveSpeechBlocks = 0;
        consecutiveStrongEntryBlocks = 0;
        // Adapt noise EMA only on genuinely quiet/steady-ambient blocks so quiet speech never raises the gate
        if (avg < noiseFloor * 1.35f) {
          noiseFloor = min(1400.0f, noiseFloor * 0.96f + avg * 0.04f);
        }
        speechActivityGate = computeSpeechGate();

        if (!inPreWake && liveSent >= INITIAL_SILENCE_TIMEOUT_SAMPLES) {
          captureStopped = true;
          Serial.printf(
              "[STT] No speech detected in first %.1fs; stopping early\n",
              (float)INITIAL_SILENCE_TIMEOUT_SAMPLES / SAMPLE_RATE);
        }
      }
      if (!speechStarted) {
        prevBlkAvgBeforeOnset = avg;
        hasPrevBlkBeforeOnset = true;
      }
    } else {
      // --- Post-speech: decay peak, track background, detect silence ---
      float smoothAvg = 0.5f * (avg + prevBlkAvg);
      prevBlkAvg = avg;
      peakSpeechEnergy *= 0.995f;

      constexpr float FOREGROUND_REL = 0.42f;
      const float foregroundGate =
          max(noiseFloor * 1.45f,
              noiseFloor + (peakSpeechEnergy - noiseFloor) * FOREGROUND_REL);
      const bool strongSpeech = (avg >= foregroundGate) && (avg >= silGate);
      if (strongSpeech && smoothAvg > peakSpeechEnergy)
        peakSpeechEnergy = smoothAvg;

      // Track time since speaker last produced strong foreground speech.
      if (strongSpeech)
        sinceBestSamples = 0;
      else
        sinceBestSamples += BLK;

      // Hissa 2: noise ratchet during speech intentionally disabled so loud
      // syllables never inflate the noise floor mid-utterance.

      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[STT-BLK] t=%.2fs avg=%.0f silGate=%.0f spGate=%.0f "
                      "sil=%lums peak=%.0f noise=%.0f hf=%.2f\n",
                      (float)sent / SAMPLE_RATE, avg, silGate,
                      speechActivityGate,
                      (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                      peakSpeechEnergy, noiseFloor, hfRatio);
      }

      if (strongSpeech) {
        weakPostSpeechBlocks = 0;
        if (!inPreWake) {
          if (!haveFirstSpeechSample) {
            firstSpeechSample = (sent >= BLK) ? (sent - BLK) : 0;
            haveFirstSpeechSample = true;
          }
          lastSpeechSample = sent;
          haveLastSpeechSample = true;
        }
        if (silenceSamples == 0) {
          speechSamples += BLK;
          if (!inPreWake) {
            liveSpeechSamples += BLK;
          }
          aboveGateSpikes = 0;
        } else if (silenceSamples > BLK * 4) {
          // After >200ms silence, require 2 strong blocks or 1 big spike (1.35x) to resume
          aboveGateSpikes++;
          if (avg >= foregroundGate * 1.35f || aboveGateSpikes >= 2) {
            speechSamples += BLK * aboveGateSpikes;
            if (!inPreWake) {
              liveSpeechSamples += BLK * aboveGateSpikes;
            }
            silenceSamples = 0;
            aboveGateSpikes = 0;
            weakPostSpeechBlocks = 0;
          }
        } else {
          speechSamples += BLK;
          if (!inPreWake) {
            liveSpeechSamples += BLK;
          }
          silenceSamples = 0;
          aboveGateSpikes = 0;
          weakPostSpeechBlocks = 0;
        }
      } else if (avg >= silGate) {
        // Weak post-speech block: never count as speech; after 2 blocks count as silence (retro-credit).
        if (!inPreWake && haveFirstSpeechSample) {
          lastSpeechSample = sent;
          haveLastSpeechSample = true;
        }
        aboveGateSpikes = 0;
        weakPostSpeechBlocks++;
        if (weakPostSpeechBlocks == 2) {
          silenceSamples += BLK * 2;
        } else if (weakPostSpeechBlocks > 2) {
          silenceSamples += BLK;
        }
      } else {
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
        silenceSamples += BLK;
      }

      // ENDPOINTING CUTOFF ONLY APPLIES TO LIVE MIC AUDIO, NEVER TO PRE-WAKE DRAIN!
      if (!inPreWake) {
        const uint32_t liveSinceSpeech =
            (liveSent >= speechStartLiveSent) ? (liveSent - speechStartLiveSent) : 0;

        // Weak-audio guard: abort fan/TV/noise-only audio if no real speech peak appears
        const uint32_t weakGuardSamples =
            silentEntry ? ((SAMPLE_RATE * 12UL) / 10UL)
                        : ((SAMPLE_RATE * 15UL) / 10UL);
        if (liveSinceSpeech >= weakGuardSamples &&
            peakSpeechEnergy < max(600.0f, noiseFloor * 2.0f)) {
          captureStopped = true;
          followUpWeakAbort = true;
        } else if (liveSinceSpeech >= SAMPLE_RATE * 12UL) {
          captureStopped = true;
          ttsMarkEndOfSpeech(millis());
          if (ESP.getMaxAllocHeap() >= KIWI_VOICE_MIN_MAXBLK) {
            prewarmVoiceTlsSequentialAsync();
          }
          KLOG_DEBUG("[STT] Endpoint (12s utterance cap) at %.2fs (noise %.0f, peak %.0f)\n",
                        (float)sent / SAMPLE_RATE, noiseFloor, peakSpeechEnergy);
        } else if (speechSamples >= MIN_SPEECH_SAMPLES) {
          bool confidentSpeech =
              (peakSpeechEnergy >= max(650.0f, noiseFloor * 3.8f));
          uint32_t effTrailMs = confidentSpeech ? CONF_TRAIL_MS : WEAK_TRAIL_MS;
          uint32_t effTrailSamples =
              confidentSpeech ? TRAILING_SILENCE_SAMPLES : WEAK_TRAILING_SILENCE_SAMPLES;
          if (silenceSamples >= effTrailSamples) {
            captureStopped = true;
            ttsMarkEndOfSpeech(millis());
            if (ESP.getMaxAllocHeap() >= KIWI_VOICE_MIN_MAXBLK) {
              prewarmVoiceTlsSequentialAsync();
            }
            KLOG_DEBUG("[STT] trailing_sil=%lums confident=%d\n",
                          (unsigned long)effTrailMs, confidentSpeech ? 1 : 0);
            KLOG_DEBUG("[STT] Endpoint at %.2fs (trailing_sil %lums, noise %.0f, peak %.0f)\n",
                          (float)sent / SAMPLE_RATE,
                          (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                          noiseFloor, peakSpeechEnergy);
          } else if (speechSamples >= SAMPLE_RATE &&
                     sinceBestSamples >= MAX_SILENCE_SAMPLES &&
                     avg < silGate) {
            captureStopped = true;
            ttsMarkEndOfSpeech(millis());
            if (ESP.getMaxAllocHeap() >= KIWI_VOICE_MIN_MAXBLK) {
              prewarmVoiceTlsSequentialAsync();
            }
            KLOG_DEBUG("[STT] trailing_sil=%lums confident=%d (hard-cap)\n",
                          (unsigned long)effTrailMs, confidentSpeech ? 1 : 0);
            KLOG_DEBUG("[STT] Endpoint (hard-cap) at %.2fs (since-best %lums, noise %.0f, peak %.0f)\n",
                          (float)sent / SAMPLE_RATE,
                          (unsigned long)(sinceBestSamples * 1000UL / SAMPLE_RATE),
                          noiseFloor, peakSpeechEnergy);
          }
        }
      }
    }
  };

  bool uploadBroken = captureFirst;

  // Stream pre-wake audio from PSRAM ring buffer cleanly without locking permanent buffers!
  if (hasPreWake) {
    size_t capSamples = 0;
    int16_t *drainBuf = nullptr;
    if (psramFound()) {
      drainBuf = (int16_t *)heap_caps_malloc(
          96000 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (drainBuf) {
        capSamples = 96000;
      }
    }
    if (!drainBuf) {
      const size_t fallbackSamples = 8000; // Match 0.5s SRAM pre-wake ring buffer
      drainBuf = (int16_t *)malloc(fallbackSamples * sizeof(int16_t));
      if (drainBuf) {
        capSamples = fallbackSamples;
      }
    }
    if (drainBuf && capSamples > 0) {
      uint32_t bridgeDroppedMs = preWakeGetBridgeDroppedMs();
      size_t nDrained = preWakeDrain(drainBuf, capSamples);
      uint32_t bufferedMs = (uint32_t)((nDrained * 1000UL) / SAMPLE_RATE);
      uint32_t gapMs = (turnDetectAt != 0)
                           ? (uint32_t)(millis() - turnDetectAt)
                           : (uint32_t)(millis() - recTurnStartAt);
      KLOG_DEBUG("[STT] Streaming %u pre-wake samples (%.2fs) buffered_ms=%lu gap_ms=%lu\n",
                    (unsigned)nDrained, (float)nDrained / SAMPLE_RATE,
                    (unsigned long)bufferedMs, (unsigned long)gapMs);
      if (gapMs >= 200UL && (bufferedMs * 100UL) < (gapMs * 85UL)) {
        Serial.printf("[STT] WARN pre-wake capture loss (buffered_ms=%lu gap_ms=%lu)\n",
                      (unsigned long)bufferedMs, (unsigned long)gapMs);
      }

      // Single noise-floor calibration pass: 30th percentile of 50ms block avgs
      float preWakeBlks[128];
      size_t preWakeBlkCnt = 0;
      {
        uint32_t pN = 0;
        float pSum = 0;
        for (size_t i = 0; i < nDrained && preWakeBlkCnt < 128; i++) {
          pSum += abs((int)drainBuf[i]);
          if (++pN >= BLK) {
            preWakeBlks[preWakeBlkCnt++] = pSum / (float)pN;
            pSum = 0;
            pN = 0;
          }
        }
      }
      if (preWakeBlkCnt > 0) {
        // Simple insertion sort (max 128 floats)
        for (size_t i = 1; i < preWakeBlkCnt; i++) {
          float key = preWakeBlks[i];
          size_t j = i;
          while (j > 0 && preWakeBlks[j - 1] > key) {
            preWakeBlks[j] = preWakeBlks[j - 1];
            j--;
          }
          preWakeBlks[j] = key;
        }
        size_t p30Idx = (size_t)((float)(preWakeBlkCnt - 1) * 0.30f);
        float p30Noise = constrain(preWakeBlks[p30Idx], 50.0f, 1400.0f);
        // Never let immediate post-wake speech push noise floor far above wake ambient seed,
        // while allowing steady fan noise rooms to calibrate above 260.
        if (ambientSeed > 0.0f) {
          float ambientCap = max(800.0f, constrain(ambientSeed * 3.0f, 50.0f, 1400.0f));
          if (p30Noise > ambientCap)
            p30Noise = ambientCap;
        }
        noiseFloor = p30Noise;
        speechActivityGate = computeSpeechGate();
        Serial.printf("[STT] Pre-wake noise p30=%.0f (seed=%.0f, %u blks) -> gate=%.0f\n",
                      noiseFloor, ambientSeed, (unsigned)preWakeBlkCnt, speechActivityGate);
      } else {
        speechActivityGate = computeSpeechGate();
      }

      uint32_t pN = 0;
      float pSum = 0;
      float lastDrainAvg = 0.0f;
      uint32_t drainLevelSamples = 0;
      // Hissa 1: do not count wake-word audio as command speech unless the
      // last ~300ms (4800 samples) of pre-wake drain carries speech-level energy.
      const size_t tailStart = (nDrained > 4800) ? (nDrained - 4800) : 0;
      float tailMaxBlkAvg = 0.0f;
      for (size_t i = 0; i < nDrained && sent < recordSamples; i++) {
        int16_t pcm = drainBuf[i];
        uint32_t a = abs((int)pcm);
        sumAbs += a;
        if (a > vuMax)
          vuMax = a;
        pSum += a;
        if (++pN >= BLK) {
          float avg = pSum / (float)pN;
          lastDrainAvg = avg;
          if (i >= tailStart && avg > tailMaxBlkAvg)
            tailMaxBlkAvg = avg;
          processBlock(avg, true, 0.0f);
          pSum = 0;
          pN = 0;
        }
        if (++drainLevelSamples >= 1024) {
          float lvl = (pN > 0) ? (pSum / (float)pN) : lastDrainAvg;
          soundLevelUpdateListening(lvl, speechStarted);
          drainLevelSamples = 0;
        }
        replayBuf.push(pcm);
        if (!captureFirst) {
          out[outPos++] = pcm & 0xff;
          out[outPos++] = (pcm >> 8) & 0xff;
          if (outPos >= (int)OUT_BYTES) {
            if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
              if (replayBuf.pcm != nullptr) {
                uploadBroken = true;
                client.stop();
                s_sttTls.reset();
                Serial.println("[STT] Socket write error during pre-wake -> "
                               "buffering to PSRAM");
              } else {
                heap_caps_free(drainBuf);
                sttConnecting.store(false);
                soundLevelResetListening();
                return bail("upload failed");
              }
            }
            outPos = 0;
          }
        }
        sent++;
      }
      heap_caps_free(drainBuf);
      sttConnecting.store(false);
      soundLevelResetListening();

      // Hissa 1: zero DMA flush after preWakeDrain() — i2s_channel_read is
      // destructive, so remaining DMA frames are strictly new post-bridge audio.
      Serial.printf("[STT] Wake capture: buffered_ms=%lu gap_ms=%lu flushed=0 bridge_dropped_ms=%lu pre_roll_ms=300\n",
                    (unsigned long)bufferedMs, (unsigned long)gapMs,
                    (unsigned long)bridgeDroppedMs);

      if (tailMaxBlkAvg < speechActivityGate) {
        speechStarted = false;
        haveFirstSpeechSample = false;
        haveLastSpeechSample = false;
        firstSpeechSample = 0;
        lastSpeechSample = 0;
        speechSamples = 0;
        silenceSamples = 0;
        sinceBestSamples = 0;
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
        consecutiveSpeechBlocks = 0;
        consecutiveStrongEntryBlocks = 0;
        speechStartLiveSent = 0;
        peakSpeechEnergy = 0.0f;
        maxBlkAvg = 0.0f;
        prevBlkAvgBeforeOnset = 0.0f;
        hasPrevBlkBeforeOnset = false;
        Serial.println("[STT] Wake word concluded without trailing speech; waiting for command in live audio");
      } else {
        if (silenceSamples >= BLK * 2) {
          silenceSamples = 0;
        }
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
      }
      sinceBestSamples = 0;
    }
  }

  while (sent < recordSamples && !captureStopped) {
    if (cancelRequest)
      return bail("cancelled");
    size_t bytesRead = 0;
    esp_err_t e = i2s_channel_read(rxHandle, raw, RAW_BYTES, &bytesRead, 1000);
    if (e != ESP_OK)
      return bail("mic read failed");
    if (bytesRead > 0)
      lastProgressAt = millis();
    int frames = bytesRead / (2 * sizeof(int32_t));
    float chunkAbsSum = 0.0f;
    int chunkFrames = 0;
    int activeSlot = getMicSlot();
    if (activeSlot != 0 && activeSlot != 1)
      activeSlot = 0;
    for (int i = 0; i < frames && sent < recordSamples; i++) {
      liveSent++;
      int32_t s32 = raw[i * 2 + activeSlot];
      float x = (float)(s32 >> 8) / 256.0f;
      float y = x - prevIn + 0.995f * prevOut;
      prevIn = x;
      prevOut = y;
      y *= MIC_GAIN;
      // Soft saturation compression knee prevents harsh digital square-wave
      // clipping
      if (y > 28000.0f) {
        y = 28000.0f + (y - 28000.0f) * 0.25f;
      } else if (y < -28000.0f) {
        y = -28000.0f + (y + 28000.0f) * 0.25f;
      }
      if (y > 32767.0f) {
        y = 32767.0f;
        clippedSamples++;
      } else if (y < -32768.0f) {
        y = -32768.0f;
        clippedSamples++;
      }
      int16_t pcm = (int16_t)y;
      uint32_t a = abs((int)pcm);
      sumAbs += a;
      chunkAbsSum += (float)a;
      chunkFrames++;

      // ---- Mic slot L/R auto-calibration (first 250 ms of live mic) ----
      if (!micSlotCalibDone) {
        calibSumL += fabsf((float)(raw[i * 2] >> 16));
        calibSumR += fabsf((float)(raw[i * 2 + 1] >> 16));
        micSlotCalibSamples++;
        if (micSlotCalibSamples >= SAMPLE_RATE / 4) {
          if (!micSlotLocked) {
            if (calibSumL > 3.0f * calibSumR && calibSumL > 20.0f) {
              setMicSlot(0, false);
            } else if (calibSumR > 3.0f * calibSumL && calibSumR > 20.0f) {
              setMicSlot(1, false);
            }
            Serial.printf(
                "[STT] Auto-calibrated Mic Slot: %d (L=%.1f, R=%.1f)\n",
                micSlot, calibSumL / micSlotCalibSamples,
                calibSumR / micSlotCalibSamples);
          }
          micSlotCalibDone = true;
        }
      }

      // ---- Endpointer block accumulation (active from first live block) ----
      if (a > vuMax)
        vuMax = a;
      blkSum += a;
      blkDiffSum += fabsf(y - prevYForHf);
      prevYForHf = y;
      if (++blkN >= BLK) {
        float avg = blkSum / (float)blkN;
        float hfRatio = blkDiffSum / fmaxf(blkSum, 1.0f);
        processBlock(avg, false, hfRatio);
        blkSum = 0;
        blkDiffSum = 0;
        blkN = 0;
      }

      replayBuf.push(pcm);
      out[outPos++] = pcm & 0xff;
      out[outPos++] = (pcm >> 8) & 0xff;
      sent++;
      if (outPos >= (int)OUT_BYTES) {
        if (chunkFrames > 0) {
          soundLevelUpdateListening(chunkAbsSum / (float)chunkFrames,
                                    speechStarted);
          chunkAbsSum = 0.0f;
          chunkFrames = 0;
        }
        if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
          if (replayBuf.pcm != nullptr) {
            uploadBroken = true;
            client.stop();
            s_sttTls.reset();
            Serial.println(
                "[STT] Socket write error mid-stream -> buffering to PSRAM");
          } else {
            return bail("upload failed");
          }
        }
        outPos = 0;
      }
    }
    if (chunkFrames > 0) {
      soundLevelUpdateListening(chunkAbsSum / (float)chunkFrames,
                                speechStarted);
    }
    if (sent - lastProgress >= SAMPLE_RATE) {
      lastProgress = sent;
      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[STT] %.0f sec, avg %.0f peak %lu loudest-block %.0f\n",
                      (float)sent / SAMPLE_RATE, sumAbs / sent,
                      (unsigned long)vuMax, maxBlkAvg);
      }
      vuMax = 0;
    }
    serviceUi();
  }

  uint32_t capturedSamples = sent;
  // Release mic immediately at endpoint so upload/thinking never holds RX lock.
  micGuard.release();
  soundLevelResetListening();
  KLOG_DEBUG("[PERF] listen max_tickFace=%lums dirty_pages=%u\n",
             (unsigned long)gPerfMaxTickFaceMs.exchange(0),
             (unsigned)s_lastDirtyPages.load());
  kiwiLogHeard((float)capturedSamples / SAMPLE_RATE, noiseFloor,
               speechActivityGate);
  Serial.printf("[STT] Turn stats: provider=%s lang=%s seed_noise=%.0f final_noise=%.0f peak=%.0f max_blk=%.0f clipped=%lu\n",
                cfg.provider.c_str(), sttLang.c_str(),
                seedNoiseFloor, noiseFloor, peakSpeechEnergy, maxBlkAvg,
                (unsigned long)clippedSamples);
  if (followUpWeakAbort) {
    Serial.printf("[STT] Weak/background-noise guard aborted audio (peak=%.0f noise=%.0f)\n",
                  peakSpeechEnergy, noiseFloor);
    return bail("quiet");
  }
  const bool strongLiveSpeech =
      (liveSpeechSamples >= BLK * 2) &&
      (peakSpeechEnergy >= max(650.0f, noiseFloor * 2.5f));
  const bool hasEnoughSpeech =
      (liveSpeechSamples >= BLK * 3) ||
      (hasPreWake && speechSamples >= MIN_SPEECH_SAMPLES && strongLiveSpeech);
  const bool hadRealLiveSpeech =
      speechStarted &&
      (speechSamples >= MIN_SPEECH_SAMPLES) &&
      hasEnoughSpeech &&
      (peakSpeechEnergy >= max(420.0f, noiseFloor * 1.8f));
  if (!hadRealLiveSpeech) {
    Serial.printf("[STT] Silence/noise threshold not met (speech=%.2fs "
                  "live=%.2fs peak=%.0f noise=%.0f), aborting upload\n",
                  (float)speechSamples / SAMPLE_RATE,
                  (float)liveSpeechSamples / SAMPLE_RATE, peakSpeechEnergy,
                  noiseFloor);
    return bail("quiet");
  }

  robotStateDesc = "Transcribing...";

  if (outPos > 0) {
    if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
        Serial.println("[STT] WARN: upload failed without PSRAM replay buffer; cannot retry on alternate provider");
        return bail("upload failed");
      }
    }
    outPos = 0;
  }

  // Always log the final endpoint summary (even if max-time was hit)
  if (!captureStopped) {
    // Recording reached the hard 7-second max without endpoint firing
    Serial.printf(
        "[STT] Endpoint at %.2fs (speech %.2fs, trailing_sil %lums [max-time], "
        "noise %.0f, peak %.0f, spGate %.0f)\n",
        (float)capturedSamples / SAMPLE_RATE,
        (float)speechSamples / SAMPLE_RATE,
        (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE), noiseFloor,
        peakSpeechEnergy, speechActivityGate);
  }

  KLOG_DEBUG("[STT] Done. captured %.2f s, avg %.0f, loudest 100ms block "
                "%.0f (gate %.0f)\n",
                (float)capturedSamples / SAMPLE_RATE,
                (sent > 0 ? sumAbs / sent : 0.0f), maxBlkAvg,
                speechActivityGate);
  if (!speechStarted)
    return bail("quiet");

  if (!uploadBroken) {
    if (!sttWriteChunk(client, (const uint8_t *)part2.c_str(), part2.length()) ||
        !sttWriteChunk(client, (const uint8_t *)ending.c_str(), ending.length())) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
        Serial.println("[STT] WARN: upload failed without PSRAM replay buffer; cannot retry on alternate provider");
        return bail("upload failed");
      }
    } else {
      // Send HTTP/1.1 chunked transfer stream terminator (0\r\n\r\n)
      static const char chunkTerminator[] = "0\r\n\r\n";
      if (!clientWriteAll(client, (const uint8_t *)chunkTerminator, 5)) {
        if (replayBuf.pcm != nullptr) {
          uploadBroken = true;
          client.stop();
          s_sttTls.reset();
        } else {
          return bail("upload failed");
        }
      } else {
        chunkedUploadOpen = false;
        client.flush();
      }
    }
  }
  workBufs.release();
  Serial.printf("[STT] %s. Waiting for response...\n",
                captureFirst
                    ? "Captured to PSRAM; uploading on fresh TLS"
                    : (uploadBroken
                           ? "Stream buffered in PSRAM; replaying on fresh TLS"
                           : "Upload complete"));
  setEmotion(EMOTION_THINKING);

  String response;
  String retryAfterVal;
  uint32_t sttWaitStartAt = millis();
  lastLatRecMs = sttWaitStartAt - recTurnStartAt;
  bool keptAlive = false;
  int statusCode = 0;
  // Compute trimmed upload window & normalize level ONCE before upload/retry/fallback.
  int16_t *uploadPcm = replayBuf.pcm;
  size_t uploadCount = replayBuf.count;
  if (replayBuf.pcm != nullptr && replayBuf.count > 0) {
    const size_t totalSamples = replayBuf.count;
    const size_t padBefore = (size_t)((SAMPLE_RATE * 250UL) / 1000UL);
    const size_t padAfter = (size_t)((SAMPLE_RATE * 300UL) / 1000UL);
    const size_t minWindow = (size_t)((SAMPLE_RATE * 400UL) / 1000UL);
    size_t winStart = 0;
    size_t winEnd = totalSamples;
    if (haveFirstSpeechSample && haveLastSpeechSample &&
        lastSpeechSample >= firstSpeechSample) {
      size_t s0 =
          (firstSpeechSample > padBefore) ? (firstSpeechSample - padBefore) : 0;
      size_t e0 = lastSpeechSample + padAfter;
      if (e0 > totalSamples)
        e0 = totalSamples;
      if (e0 > s0 && (e0 - s0) >= minWindow) {
        winStart = s0;
        winEnd = e0;
      }
    }
    uploadPcm = replayBuf.pcm + winStart;
    uploadCount = winEnd - winStart;
    Serial.printf("[STT] upload window start_ms=%lu end_ms=%lu total_ms=%lu trimmed_ms=%lu\n",
                  (unsigned long)(((uint64_t)winStart * 1000ULL) / SAMPLE_RATE),
                  (unsigned long)(((uint64_t)winEnd * 1000ULL) / SAMPLE_RATE),
                  (unsigned long)(((uint64_t)totalSamples * 1000ULL) / SAMPLE_RATE),
                  (unsigned long)(((uint64_t)uploadCount * 1000ULL) / SAMPLE_RATE));

    int32_t peakBefore = 0;
    for (size_t i = 0; i < uploadCount; i++) {
      int32_t a =
          (uploadPcm[i] < 0) ? -(int32_t)uploadPcm[i] : (int32_t)uploadPcm[i];
      if (a > peakBefore)
        peakBefore = a;
    }
    float gainX = 1.0f;
    int32_t peakAfter = peakBefore;
    if (peakBefore >= 500 && peakBefore <= 20000) {
      gainX = 26000.0f / (float)peakBefore;
      if (gainX > 6.0f)
        gainX = 6.0f;
      peakAfter = 0;
      for (size_t i = 0; i < uploadCount; i++) {
        float scaled = (float)uploadPcm[i] * gainX;
        if (scaled > 32767.0f)
          scaled = 32767.0f;
        else if (scaled < -32768.0f)
          scaled = -32768.0f;
        int16_t v = (int16_t)scaled;
        uploadPcm[i] = v;
        int32_t a = (v < 0) ? -(int32_t)v : (int32_t)v;
        if (a > peakAfter)
          peakAfter = a;
      }
    }
    Serial.printf("[STT] upload level peak_before=%ld peak_after=%ld gain_x=%.2f\n",
                  (long)peakBefore, (long)peakAfter, gainX);
  }

  if (uploadBroken) {
    if (!captureFirst && sttMux && xSemaphoreTake(sttMux, pdMS_TO_TICKS(50)) == pdTRUE) {
      s_sttTls.reset();
      xSemaphoreGive(sttMux);
    }
    if (!cancelRequest && uploadCount > 0) {
      statusCode = sttUploadReplay(cfg, host, path, uploadPcm,
                                   uploadCount, response, retryAfterVal);
    }
  } else {
    statusCode = sttReadHttpResponse(client, "STT", response, retryAfterVal,
                                     false, &keptAlive,
                                     reusedPrimary ? 4000UL : 12000UL);
    s_sttTls.reset();
  }
  uint32_t sttPostFree = ESP.getFreeHeap();
  uint32_t sttPostMax = ESP.getMaxAllocHeap();
  if (captureFirst && cfg.isGnani() && isSttTlsWarm()) {
    Serial.printf("[HEAP] STT TLS kept warm after upload free=%lu maxblk=%lu ratio=%lu%%\n",
                  (unsigned long)sttPostFree, (unsigned long)sttPostMax,
                  (unsigned long)(sttPostFree > 0 ? (sttPostMax * 100UL) / sttPostFree : 0));
  } else {
    Serial.printf("[HEAP] STT TLS closed after upload free=%lu maxblk=%lu ratio=%lu%%\n",
                  (unsigned long)sttPostFree, (unsigned long)sttPostMax,
                  (unsigned long)(sttPostFree > 0 ? (sttPostMax * 100UL) / sttPostFree : 0));
  }
  s_sttPrewarmSkipLogged.store(false, std::memory_order_release);
  if (statusCode == -2 || cancelRequest) {
    return bail("cancelled");
  }

  // If a kept-alive TLS socket quietly dropped mid-upload, replay seamlessly on fresh primary TLS
  if (!uploadBroken && statusCode == 0 && reusedPrimary && !cancelRequest &&
      uploadCount > 0) {
    Serial.println("[STT] Kept-alive connection dropped -> retrying primary from PSRAM buffer");
    statusCode = sttUploadReplay(cfg, host, path, uploadPcm,
                                 uploadCount, response, retryAfterVal);
    if (statusCode == -2 || cancelRequest) {
      return bail("cancelled");
    }
  }

  if (cfg.isGnani()) {
    if (statusCode == 403) {
      Serial.println("[STT] Gnani key has no STT access (403)");
    } else if (statusCode == 402) {
      Serial.println("[STT] Gnani credits exhausted (402)");
    }
  }
  if ((statusCode == 0 || statusCode == 401 || statusCode == 403 ||
       statusCode == 429 || statusCode >= 500) &&
      !triedFallback && altAvailable && uploadCount > 0) {
    Serial.printf("[STT] Primary HTTP %d -> falling back to %s\n", statusCode,
                  altCfg.provider.c_str());
    addTerminalLog("[STT] Primary failed (HTTP " + String(statusCode) +
                   ") -> fallback to " + altCfg.provider);
    triedFallback = true;
    String fbResp, fbRetry;
    int fbStatus = sttUploadReplay(altCfg, altHost, altPath, uploadPcm,
                                   uploadCount, fbResp, fbRetry);
    if (fbStatus == -2 || cancelRequest) {
      return bail("cancelled");
    }
    if (fbStatus == 200 || statusCode == 0 ||
        (statusCode >= 500 && fbStatus > 0 && fbStatus != 429)) {
      statusCode = fbStatus;
      response = fbResp;
      retryAfterVal = fbRetry;
    }
  }
  replayBuf.release();
  lastLatSttMs = millis() - sttWaitStartAt;

  if (statusCode != 200) {
    if (cfg.isGnani()) {
      if (statusCode == 403) {
        Serial.println("[STT] Gnani key has no STT access (403)");
      } else if (statusCode == 402) {
        Serial.println("[STT] Gnani credits exhausted (402)");
      }
    }
    Serial.print("[STT] Error body: ");
    Serial.println(response.substring(0, 300));
    if (statusCode == 429) {
      sttFail = retryAfterVal.length()
                    ? ("HTTP 429 (retry after " + retryAfterVal + "s)")
                    : String("HTTP 429 (rate limited)");
      addTerminalLog("[STT] " + sttFail);
    } else {
      sttFail =
          (statusCode > 0) ? ("HTTP " + String(statusCode)) : String("no reply");
    }
    restoreWebAndAP(apWasUp);
    return "";
  }
  auto extractVerboseMetric = [](const String &json, const char *key,
                                 bool takeMax, bool &found) -> float {
    found = false;
    float best = takeMax ? -1e9f : 1e9f;
    // F38: whitespace-tolerant key matching ("key" : value, "key": value, "key":value)
    String keyTok = String("\"") + key + "\"";
    int pos = 0;
    while (true) {
      int idx = json.indexOf(keyTok, pos);
      if (idx < 0)
        break;
      int vStart = idx + keyTok.length();
      while (vStart < (int)json.length() &&
             (json[vStart] == ' ' || json[vStart] == '\t' ||
              json[vStart] == '\r' || json[vStart] == '\n'))
        vStart++;
      if (vStart >= (int)json.length() || json[vStart] != ':') {
        pos = idx + keyTok.length();
        continue;
      }
      vStart++;
      while (vStart < (int)json.length() &&
             (json[vStart] == ' ' || json[vStart] == '\t' ||
              json[vStart] == '\r' || json[vStart] == '\n'))
        vStart++;
      int vEnd = vStart;
      while (vEnd < (int)json.length()) {
        char c = json[vEnd];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
            c == 'e' || c == 'E')
          vEnd++;
        else
          break;
      }
      if (vEnd > vStart) {
        float val = json.substring(vStart, vEnd).toFloat();
        if (isfinite(val)) {
          if (!found || (takeMax ? (val > best) : (val < best))) {
            best = val;
            found = true;
          }
        }
      }
      pos = vEnd;
    }
    return found ? best : 0.0f;
  };

  auto normalizeForHalluc = [](const String &in) -> String {
    String s = in;
    s.trim();
    s.toLowerCase();
    String out;
    out.reserve(s.length());
    bool lastSpace = true;
    for (size_t i = 0; i < s.length(); i++) {
      char c = s[i];
      if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' ||
          c == ':' || c == '"' || c == '\'')
        continue;
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        if (!lastSpace) {
          out += ' ';
          lastSpace = true;
        }
      } else {
        out += c;
        lastSpace = false;
      }
    }
    out.trim();
    return out;
  };

  auto wordOverlapRatio = [](const String &aNorm, const String &bNorm) -> float {
    if (!aNorm.length() || !bNorm.length())
      return 0.0f;
    // F90: compare words in place (zero per-word String/padding allocations)
    const char *a = aNorm.c_str();
    const char *b = bNorm.c_str();
    const size_t aLen = aNorm.length();
    const size_t bLen = bNorm.length();
    int total = 0;
    int matched = 0;
    size_t pos = 0;
    while (pos < aLen) {
      while (pos < aLen && a[pos] == ' ')
        pos++;
      if (pos >= aLen)
        break;
      size_t end = pos;
      while (end < aLen && a[end] != ' ')
        end++;
      size_t wLen = end - pos;
      if (wLen >= 2) {
        total++;
        size_t bPos = 0;
        while (bPos < bLen) {
          while (bPos < bLen && b[bPos] == ' ')
            bPos++;
          if (bPos >= bLen)
            break;
          size_t bEnd = bPos;
          while (bEnd < bLen && b[bEnd] != ' ')
            bEnd++;
          if ((bEnd - bPos) == wLen &&
              memcmp(b + bPos, a + pos, wLen) == 0) {
            matched++;
            break;
          }
          bPos = bEnd;
        }
      }
      pos = end;
    }
    return (total > 0) ? ((float)matched / (float)total) : 0.0f;
  };

  if (cfg.isGnani()) {
    String detLang = jsonTextField(response, "detected_language_code");
    if (detLang.length()) {
      Serial.printf("[STT/Gnani] detected_language_code=%s\n", detLang.c_str());
    }
    if (response.indexOf("\"success\":false") >= 0 ||
        response.indexOf("\"success\": false") >= 0) {
      String errType = jsonTextField(response, "type");
      String errMsg = jsonTextField(response, "message");
      Serial.printf("[STT/Gnani] error type=%s msg=%s\n",
                    errType.c_str(), errMsg.c_str());
      restoreWebAndAP(apWasUp);
      return "";
    }
  }
  String text = jsonTextField(response, "transcript");
  if (!text.length() && cfg.isGnani()) {
    int outIdx = response.indexOf("\"output\"");
    if (outIdx >= 0) {
      text = jsonTextField(response.substring(outIdx), "transcript");
    }
  }
  if (!text.length())
    text = jsonTextField(response, "text");
  text.trim();

  // Dedupe consecutively repeated sentences (e.g. Whisper repetition loops)
  if (text.length() > 0) {
    auto normSentence = [](const String &s) -> String {
      String out;
      out.reserve(s.length());
      bool lastSpace = true;
      for (size_t k = 0; k < s.length(); k++) {
        char ch = s[k];
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
          if (!lastSpace) {
            out += ' ';
            lastSpace = true;
          }
        } else {
          out += (char)tolower((unsigned char)ch);
          lastSpace = false;
        }
      }
      out.trim();
      while (out.length() > 0) {
        char tail = out[out.length() - 1];
        if (tail == '.' || tail == '?' || tail == '!' || tail == ',' ||
            tail == ';' || tail == ':') {
          out.remove(out.length() - 1);
          out.trim();
        } else {
          break;
        }
      }
      return out;
    };

    String deduped;
    deduped.reserve(text.length());
    String prevNorm = "";
    int removedCount = 0;
    size_t pos = 0;
    const size_t n = text.length();
    while (pos < n) {
      size_t start = pos;
      while (pos < n && text[pos] != '.' && text[pos] != '?' &&
             text[pos] != '!') {
        pos++;
      }
      if (pos < n) {
        // Keep consecutive terminator(s) with this sentence (e.g. "?!" or "...")
        while (pos < n && (text[pos] == '.' || text[pos] == '?' ||
                           text[pos] == '!')) {
          pos++;
        }
      }
      String seg = text.substring(start, pos);
      seg.trim();
      if (seg.length() == 0)
        continue;
      String curNorm = normSentence(seg);
      if (curNorm.length() > 0 && curNorm == prevNorm) {
        removedCount++;
      } else {
        if (deduped.length() > 0)
          deduped += ' ';
        deduped += seg;
        prevNorm = curNorm;
      }
    }
    if (removedCount > 0) {
      text = deduped;
      Serial.printf("[STT] Deduped repeated sentence x%d\n", removedCount);
    }
  }

  // Strip leading wake-word residue token ONLY on wake-word turns (pre-wake audio present)
  if (hasPreWake && text.length() > 0) {
    auto isAsciiPunct = [](char c) -> bool {
      return c == ',' || c == '.' || c == '!' || c == '?' || c == ':' ||
             c == ';' || c == '-' || c == '\'' || c == '"';
    };
    auto isWakeMishear = [](const String &tok) -> bool {
      static const char *const kMishears[] = {
          "aaditi", "aditi", "aadi", "adi", "aarush", "arush", "aarushmble",
          "kiwi",   "kewi",  "kivi", "keewee", "alexa"};
      for (const char *m : kMishears) {
        if (tok == m)
          return true;
      }
      return false;
    };
    auto editDistSmall = [](const String &a, const String &b) -> int {
      const int la = (int)a.length();
      const int lb = (int)b.length();
      if (abs(la - lb) > 1 || la == 0 || lb == 0 || la > 12 || lb > 12)
        return 99;
      int prev[13];
      int cur[13];
      for (int j = 0; j <= lb; j++)
        prev[j] = j;
      for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
          int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
          int d = min(prev[j] + 1, cur[j - 1] + 1);
          cur[j] = min(d, prev[j - 1] + cost);
        }
        for (int j = 0; j <= lb; j++)
          prev[j] = cur[j];
      }
      return prev[lb];
    };
    auto isFuzzyWake = [&](const String &tok) -> bool {
      if (tok == "kiwi" || tok == "keewee" || tok == "kewi" || tok == "kivi" ||
          tok == "alexa")
        return true;
      if (tok.length() >= 4 &&
          (editDistSmall(tok, "kiwi") <= 1 || editDistSmall(tok, "alexa") <= 1))
        return true;
      return false;
    };

    const int n = (int)text.length();
    int p = 0;
    while (p < n && (isspace((unsigned char)text[p]) || isAsciiPunct(text[p])))
      p++;
    int tok1Start = p;
    while (p < n && !isspace((unsigned char)text[p]) && !isAsciiPunct(text[p]))
      p++;
    int tok1End = p;
    bool tok1HasComma = false;
    int afterTok1 = p;
    while (afterTok1 < n && isspace((unsigned char)text[afterTok1]))
      afterTok1++;
    if (afterTok1 < n && text[afterTok1] == ',') {
      tok1HasComma = true;
      afterTok1++;
    }
    while (afterTok1 < n &&
           (isspace((unsigned char)text[afterTok1]) ||
            text[afterTok1] == ':' || text[afterTok1] == '-'))
      afterTok1++;

    if (tok1End > tok1Start) {
      String tok1 = text.substring(tok1Start, tok1End);
      tok1.toLowerCase();
      int stripTo = -1;

      if (tok1 == "hey") {
        int q = tok1End;
        while (q < n && (isspace((unsigned char)text[q]) || text[q] == ','))
          q++;
        int tok2Start = q;
        while (q < n && !isspace((unsigned char)text[q]) &&
               !isAsciiPunct(text[q]))
          q++;
        int tok2End = q;
        if (tok2End > tok2Start) {
          String tok2 = text.substring(tok2Start, tok2End);
          tok2.toLowerCase();
          if (isFuzzyWake(tok2)) {
            int afterTok2 = tok2End;
            while (afterTok2 < n &&
                   (isspace((unsigned char)text[afterTok2]) ||
                    text[afterTok2] == ',' || text[afterTok2] == ':' ||
                    text[afterTok2] == '-'))
              afterTok2++;
            stripTo = afterTok2;
          }
        }
      } else if (isFuzzyWake(tok1) || (tok1HasComma && isWakeMishear(tok1))) {
        stripTo = afterTok1;
      }

      if (stripTo > 0 && stripTo < n) {
        String rest = text.substring(stripTo);
        rest.trim();
        if (rest.length() > 0) {
          unsigned strippedLen = (unsigned)(stripTo - tok1Start);
          text = rest;
          Serial.printf("[STT] Stripped wake residue token (len=%u)\n",
                        strippedLen);
        }
      }
    }
  }

  // F38: Hallucination guard runs on ALL turns BEFORE kiwiLogYou() so dropped
  // transcripts never appear as "You" or hit the LLM.
  if (text.length() > 0) {
    bool hasNoSpeech = false;
    bool hasLogprob = false;
    float noSpeechProb =
        extractVerboseMetric(response, "no_speech_prob", true, hasNoSpeech);
    float avgLogprob =
        extractVerboseMetric(response, "avg_logprob", false, hasLogprob);
    bool weakAudio = (peakSpeechEnergy < max(1200.0f, noiseFloor * 3.5f));
    bool weakEchoAudio = (peakSpeechEnergy < max(1200.0f, noiseFloor * 3.5f) * 1.5f);
    String norm = normalizeForHalluc(text);
    int wordCount = 0;
    {
      int wp = 0;
      while (wp < (int)norm.length()) {
        while (wp < (int)norm.length() && norm[wp] == ' ')
          wp++;
        if (wp >= (int)norm.length())
          break;
        wordCount++;
        while (wp < (int)norm.length() && norm[wp] != ' ')
          wp++;
      }
    }
    const char *dropReason = nullptr;

    if (hasNoSpeech || hasLogprob) {
      Serial.printf("[STT] metrics: nsp=%.2f lp=%.2f peak=%.0f noise=%.0f words=%d\n",
                    hasNoSpeech ? noSpeechProb : -1.0f,
                    hasLogprob ? avgLogprob : 0.0f,
                    peakSpeechEnergy, noiseFloor, wordCount);
    }

    if (hasNoSpeech && noSpeechProb > 0.70f) {
      dropReason = "high_no_speech_prob";
    } else if (hasNoSpeech && noSpeechProb > 0.50f && hasLogprob && avgLogprob < -0.90f) {
      dropReason = "no_speech_and_low_logprob";
    } else if (weakAudio && hasNoSpeech && noSpeechProb > 0.6f && hasLogprob && avgLogprob < -1.0f) {
      dropReason = "no_speech_and_low_logprob_weak";
    } else if (silentEntry && weakEchoAudio && wordCount < 3 &&
               lastLlmAnswer.length() > 0 &&
               wordOverlapRatio(norm, normalizeForHalluc(lastLlmAnswer)) >
                   0.60f) {
      dropReason = "echo_overlap";
    } else if (weakAudio || (hasNoSpeech && noSpeechProb > 0.35f)) {
      static const char *const kHallucList[] = {
          "thank you for watching",
          "thanks for watching",
          "please subscribe",
          "subscribe to my channel",
          "subtitles by",
          "देखने के लिए धन्यवाद",
          "सब्सक्राइब करें",
          "धन्यवाद दोस्तों"};
      if (norm == "you") {
        dropReason = "blocklist_you";
      } else {
        for (const char *h : kHallucList) {
          if (norm.indexOf(h) >= 0) {
            dropReason = "blocklist";
            break;
          }
        }
      }
    }

    if (dropReason) {
      Serial.printf(
          "[STT] WARN: Dropped likely hallucination: %s (nsp=%.2f lp=%.2f peak=%.0f)\n",
          dropReason, hasNoSpeech ? noSpeechProb : -1.0f,
          hasLogprob ? avgLogprob : 0.0f, peakSpeechEnergy);
      sttFail = "quiet";
      restoreWebAndAP(apWasUp);
      return "";
    }
  }
  if (text.length() > 0) {
    kiwiLogYou(text);
  }
  if (!text.length()) {
    const uint32_t MIN_UNCLEAR_SPEECH_SAMPLES = (SAMPLE_RATE * 450UL) / 1000UL;
    if (liveSpeechSamples >= MIN_UNCLEAR_SPEECH_SAMPLES &&
        peakSpeechEnergy >= max(900.0f, noiseFloor * 3.0f)) {
      sttFail = "empty";
    } else {
      Serial.printf("[STT] Empty transcript after brief/low audio "
                    "(live=%.2fs peak=%.0f noise=%.0f); treating as quiet\n",
                    (float)liveSpeechSamples / SAMPLE_RATE, peakSpeechEnergy,
                    noiseFloor);
      sttFail = "quiet";
    }
  }
  restoreWebAndAP(apWasUp);
  return text;
}

// ============================================================
// TEXT-TO-SPEECH (TTS)
