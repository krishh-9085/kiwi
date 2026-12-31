#include "ai/shared/AiTextTools.h"
#include "ai/shared/AiTransport.h"
#include "ai/tts/AiTtsInternal.h"
#include "ai/tts/AiTtsService.h"
#include "behavior/state/CircadianEngine.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/RootCaBundle.h"
#include "core/PsramUtils.h"
#include "core/Timing.h"
#include "hardware/audio/AudioEngine.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <atomic>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>

// ============================================================
// Gnani Realtime TTS (WebSocket)
// Endpoint: wss://api.vachana.ai/api/v1/tts
// Auth:     X-API-Key-ID: <gnaniApiKey>
// Format:   16000 Hz, mono, 16-bit signed linear_pcm, raw
// Note:     Old Gnani REST/SSE path (ttsGnani) is completely untouched.
// ============================================================

static constexpr const char *kGnaniRtHost = "api.vachana.ai";
static constexpr uint16_t kGnaniRtPort = 443;
static constexpr const char *kGnaniRtPath = "/api/v1/tts";
static constexpr uint32_t kGnaniRtRateLimitMs = 1050UL;
static constexpr uint32_t kGnaniRtIdleCheckMs = 10000UL;
static constexpr uint32_t kGnaniRtIdlePumpMs = 300UL;
static constexpr uint32_t kGnaniRtConnectTimeoutMs = 6000UL;
static constexpr uint32_t kGnaniRtFirstAudioTimeoutMs = 8000UL;
static constexpr uint32_t kGnaniRtTotalTimeoutMs = 25000UL;
static constexpr uint32_t kGnaniRtAuthCooldownMs = 6UL * 60UL * 60UL * 1000UL;
static constexpr uint32_t kGnaniRtErrorCooldownMs = 5UL * 60UL * 1000UL;
static constexpr size_t kGnaniRtPcmStageSamples =
    2048; // 4 KB PSRAM staging buffer
static constexpr size_t kGnaniRtFragMaxBytes =
    327680UL; // 320 KB PSRAM fragment reassembly cap

static WebSocketsClient s_rtWs;
static SemaphoreHandle_t s_rtMux = nullptr;
static std::atomic<bool> s_rtConnected{false};
static std::atomic<bool> s_rtPrewarmInFlight{false};
static std::atomic<int> s_rtActiveUse{0};
static uint32_t s_rtLastUsedAt = 0;
static uint32_t s_rtLastSendAt = 0;
static String s_rtAuthHeader = "";
static bool s_rtWsConfigured = false;
static bool s_rtEventHooked = false;

// Independent cooldown state (never touches old Gnani REST cooldown)
static uint32_t s_rtCooldownUntil = 0;
static int s_rtConsecFails = 0;

// Bounded PSRAM fragment reassembly buffer (handles WStype_FRAGMENT_* messages)
static char *s_fragBuf = nullptr;
static size_t s_fragLen = 0;
static bool s_fragActive = false;
static bool s_fragOverflowed = false;

// Per-request streaming decode state (guarded by s_rtMux / single active
// request)
struct GnaniRtReqState {
  bool active = false;
  bool gotStart = false;
  bool gotFinal = false;
  bool gotError = false;
  bool disconnected = false;
  bool gotFirstAudio = false;
  uint32_t reqSentAt = 0;
  uint32_t firstAudioMs = 0;
  uint32_t audioChunks = 0;
  uint32_t fragFrames = 0;
  size_t totalPcmBytes = 0;
  size_t maxFrameBytes = 0;
  uint32_t blockedMs = 0;
  int16_t *pcmStage = nullptr;
  size_t pcmStageUsed = 0;
  uint8_t carryByte = 0;
  bool hasCarryByte = false;
  // Incremental base64 4-char quartet buffer
  uint8_t b64Buf[4] = {0, 0, 0, 0};
  uint8_t b64Len = 0;
  char errType[48] = {0};
  char errMsg[160] = {0};
};

static GnaniRtReqState s_req;

static bool ensureRtMutex() {
  if (!s_rtMux) {
    s_rtMux = xSemaphoreCreateMutex();
  }
  return s_rtMux != nullptr;
}

static void sanitizePreview(const uint8_t *src, size_t len, char *out,
                            size_t outCap) {
  if (!out || outCap == 0)
    return;
  size_t maxCopy = (len < outCap - 1) ? len : (outCap - 1);
  for (size_t i = 0; i < maxCopy; i++) {
    unsigned char c = src[i];
    out[i] = (c >= 32 && c < 127) ? (char)c : ' ';
  }
  out[maxCopy] = '\0';
}

bool gnaniRtIsHealthy() {
  if (s_rtCooldownUntil == 0)
    return true;
  if ((int32_t)(millis() - s_rtCooldownUntil) >= 0) {
    s_rtCooldownUntil = 0;
    s_rtConsecFails = 0;
    return true;
  }
  return false;
}

void gnaniRtClearCooldown() {
  if (s_rtCooldownUntil != 0 || s_rtConsecFails != 0) {
    s_rtCooldownUntil = 0;
    s_rtConsecFails = 0;
    Serial.println("[GNANI-RT] cooldown cleared");
  }
}

static void markRtFailure(bool authError) {
  if (authError) {
    s_rtConsecFails = 0;
    uint32_t until = millis() + kGnaniRtAuthCooldownMs;
    s_rtCooldownUntil = (until == 0) ? 1 : until;
    Serial.println("[GNANI-RT] paused 6h (auth error)");
    return;
  }
  s_rtConsecFails++;
  if (s_rtConsecFails >= 2) {
    s_rtConsecFails = 0;
    uint32_t until = millis() + kGnaniRtErrorCooldownMs;
    s_rtCooldownUntil = (until == 0) ? 1 : until;
    Serial.println("[GNANI-RT] paused 5m after 2 consecutive failures");
  }
}

static void ensurePcmStageAllocated() {
  if (s_req.pcmStage)
    return;
  s_req.pcmStage = (int16_t *)kiwiPsramAllocStrict(
      kGnaniRtPcmStageSamples * sizeof(int16_t), "gnani_rt_pcm");
  if (!s_req.pcmStage) {
    s_req.pcmStage = (int16_t *)malloc(256 * sizeof(int16_t));
  }
}

static bool ensureFragBufAllocated() {
  if (s_fragBuf)
    return true;
  s_fragBuf =
      (char *)kiwiPsramAllocStrict(kGnaniRtFragMaxBytes + 1, "gnani_rt_frag");
  if (!s_fragBuf) {
    Serial.printf(
        "[GNANI-RT] error type=frag_alloc msg=PSRAM alloc %lu failed\n",
        (unsigned long)kGnaniRtFragMaxBytes);
    return false;
  }
  s_fragBuf[0] = '\0';
  return true;
}

static void resetFragState() {
  s_fragLen = 0;
  s_fragActive = false;
  s_fragOverflowed = false;
}

static inline size_t pcmStageCapSamples() {
  return psramFound() ? kGnaniRtPcmStageSamples : 256;
}

static void flushPcmStage() {
  if (!s_req.pcmStage || s_req.pcmStageUsed == 0)
    return;
  if (cancelRequest) {
    s_req.pcmStageUsed = 0;
    return;
  }
  uint32_t blk = 0;
  size_t pushed = ttsRingPushBlock(s_req.pcmStage, s_req.pcmStageUsed, &blk);
  s_req.blockedMs += blk;
  s_req.totalPcmBytes += pushed * sizeof(int16_t);
  s_req.pcmStageUsed = 0;
  lastProgressAt = millis();
}

static inline void pushDecodedByte(uint8_t b) {
  if (!s_req.pcmStage || cancelRequest)
    return;
  if (!s_req.hasCarryByte) {
    s_req.carryByte = b;
    s_req.hasCarryByte = true;
    return;
  }
  int16_t sample = (int16_t)((uint16_t)s_req.carryByte | ((uint16_t)b << 8));
  s_req.hasCarryByte = false;
  s_req.pcmStage[s_req.pcmStageUsed++] = sample;
  if (s_req.pcmStageUsed >= pcmStageCapSamples()) {
    flushPcmStage();
  }
}

static void decodeBase64Slice(const char *data, size_t len) {
  for (size_t i = 0; i < len && !cancelRequest; i++) {
    unsigned char ch = (unsigned char)data[i];
    if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t')
      continue;
    if (ch == '=') {
      s_req.b64Buf[s_req.b64Len++] = 0xFF;
    } else {
      int8_t v = b64_lookup[ch];
      if (v < 0)
        continue;
      s_req.b64Buf[s_req.b64Len++] = (uint8_t)v;
    }
    if (s_req.b64Len == 4) {
      uint8_t a = s_req.b64Buf[0];
      uint8_t b = s_req.b64Buf[1];
      uint8_t c = s_req.b64Buf[2];
      uint8_t d = s_req.b64Buf[3];
      s_req.b64Len = 0;
      if (a == 0xFF || b == 0xFF)
        continue;
      pushDecodedByte((uint8_t)((a << 2) | (b >> 4)));
      if (c != 0xFF) {
        pushDecodedByte((uint8_t)(((b & 0x0F) << 4) | (c >> 2)));
        if (d != 0xFF) {
          pushDecodedByte((uint8_t)(((c & 0x03) << 6) | d));
        }
      }
    }
  }
}

// Find the start of the value for JSON key `"key": <val>`, skipping any string
// *value* that happens to equal `"key"` (e.g. `"type":"audio"` before
// `"audio":"..."`).
static const char *findJsonKeyValueStart(const char *json, size_t len,
                                         const char *key) {
  if (!json || len == 0 || !key || !key[0])
    return nullptr;
  const char *endAll = json + len;
  size_t klen = strlen(key);
  const char *scan = json;
  while (scan < endAll && (scan = strstr(scan, key)) != nullptr &&
         scan < endAll) {
    if (scan > json && scan[-1] == '"' && (scan + klen) < endAll &&
        scan[klen] == '"') {
      const char *q = scan + klen + 1;
      while (q < endAll && isspace((unsigned char)*q))
        q++;
      if (q < endAll && *q == ':') {
        q++;
        while (q < endAll && isspace((unsigned char)*q))
          q++;
        if (q < endAll)
          return q;
      }
    }
    scan += klen;
  }
  return nullptr;
}

static void copyJsonStringField(const char *json, size_t len, const char *key,
                                char *out, size_t outCap) {
  if (!out || outCap == 0)
    return;
  out[0] = '\0';
  const char *endAll = json + len;
  const char *q = findJsonKeyValueStart(json, len, key);
  if (!q || *q != '"')
    return;
  q++;
  size_t w = 0;
  while (q < endAll && *q != '"' && w + 1 < outCap) {
    if (*q == '\\' && q + 1 < endAll) {
      q++;
    }
    out[w++] = *q++;
  }
  out[w] = '\0';
}

static void handleRtTextFrame(const char *payload, size_t length, bool isFrag) {
  if (!payload || length == 0)
    return;

  if (length > s_req.maxFrameBytes) {
    s_req.maxFrameBytes = length;
  }

  char msgType[24] = {0};
  copyJsonStringField(payload, length, "type", msgType, sizeof(msgType));

  if (!s_req.active) {
    if (strcmp(msgType, "complete") == 0) {
      Serial.println("[GNANI-RT] trailing_complete");
    } else {
      char preview[201];
      sanitizePreview((const uint8_t *)payload, length, preview,
                      sizeof(preview));
      Serial.printf("[GNANI-RT] frame (inactive) len=%u type=%s body=%s\n",
                    (unsigned)length, msgType[0] ? msgType : "none", preview);
    }
    return;
  }

  // Fast key-followed-by-colon scan for is_final:true
  const char *endAll = payload + length;
  const char *finalVal = findJsonKeyValueStart(payload, length, "is_final");
  if (finalVal && finalVal + 4 <= endAll && strncmp(finalVal, "true", 4) == 0) {
    s_req.gotFinal = true;
  }

  if (strcmp(msgType, "start") == 0) {
    s_req.gotStart = true;
  } else if (strcmp(msgType, "error") == 0) {
    s_req.gotError = true;
    copyJsonStringField(payload, length, "error_type", s_req.errType,
                        sizeof(s_req.errType));
    if (s_req.errType[0] == '\0') {
      copyJsonStringField(payload, length, "code", s_req.errType,
                          sizeof(s_req.errType));
    }
    copyJsonStringField(payload, length, "message", s_req.errMsg,
                        sizeof(s_req.errMsg));
    if (s_req.errMsg[0] == '\0') {
      copyJsonStringField(payload, length, "error", s_req.errMsg,
                          sizeof(s_req.errMsg));
    }
    char preview[201];
    sanitizePreview((const uint8_t *)payload, length, preview, sizeof(preview));
    Serial.printf("[GNANI-RT] error type=%s msg=%s\n",
                  s_req.errType[0] ? s_req.errType : "unknown",
                  s_req.errMsg[0] ? s_req.errMsg : "none");
    Serial.printf("[GNANI-RT] frame len=%u type=error body=%s\n",
                  (unsigned)length, preview);
    return;
  }

  // Incremental base64 decode of the real `"audio": "<b64>"` key (skips
  // `"type":"audio"`)
  bool hasAudio = false;
  const char *audioVal = findJsonKeyValueStart(payload, length, "audio");
  if (audioVal && *audioVal == '"') {
    const char *b64Start = audioVal + 1;
    const char *b64End =
        (const char *)memchr(b64Start, '"', (size_t)(endAll - b64Start));
    if (b64End && b64End > b64Start) {
      hasAudio = true;
      size_t b64Len = (size_t)(b64End - b64Start);
      if (!s_req.gotFirstAudio) {
        s_req.gotFirstAudio = true;
        s_req.firstAudioMs = (uint32_t)(millis() - s_req.reqSentAt);
        Serial.printf(
            "[GNANI-RT] first_audio ms=%lu frag=%d frame_len=%u b64_len=%u\n",
            (unsigned long)s_req.firstAudioMs, isFrag ? 1 : 0, (unsigned)length,
            (unsigned)b64Len);
      }
      s_req.audioChunks++;
      s_req.b64Len = 0;
      ensurePcmStageAllocated();
      if (s_req.pcmStage) {
        static constexpr size_t kSlice = 512;
        size_t off = 0;
        while (off < b64Len && !cancelRequest) {
          size_t n = b64Len - off;
          if (n > kSlice)
            n = kSlice;
          decodeBase64Slice(b64Start + off, n);
          off += n;
        }
      }
    }
  }

  // Log only non-audio frames (start/complete/unknown); audio frames report in
  // outcome line
  if (!hasAudio) {
    char preview[201];
    sanitizePreview((const uint8_t *)payload, length, preview, sizeof(preview));
    Serial.printf("[GNANI-RT] frame len=%u type=%s final=%d frag=%d body=%s\n",
                  (unsigned)length, msgType[0] ? msgType : "none",
                  s_req.gotFinal ? 1 : 0, isFrag ? 1 : 0, preview);
  }

  if (s_req.gotFinal) {
    flushPcmStage();
  }
}

static void appendFragment(uint8_t *payload, size_t length, bool isStart,
                           bool isFin) {
  if (isStart) {
    resetFragState();
    s_fragActive = true;
    s_req.fragFrames++;
    if (!ensureFragBufAllocated()) {
      s_fragOverflowed = true;
      s_req.gotError = true;
      strncpy(s_req.errType, "frag_alloc", sizeof(s_req.errType) - 1);
      return;
    }
  }
  if (!s_fragActive) {
    Serial.printf("[GNANI-RT] fragment orphan len=%u fin=%d\n",
                  (unsigned)length, isFin ? 1 : 0);
    return;
  }
  if (!s_fragOverflowed && payload && length > 0) {
    if (s_fragLen + length > kGnaniRtFragMaxBytes) {
      s_fragOverflowed = true;
      Serial.printf("[GNANI-RT] error type=frag_overflow msg=%lu>%lu bytes\n",
                    (unsigned long)(s_fragLen + length),
                    (unsigned long)kGnaniRtFragMaxBytes);
      if (s_req.active) {
        s_req.gotError = true;
        strncpy(s_req.errType, "frag_overflow", sizeof(s_req.errType) - 1);
        snprintf(s_req.errMsg, sizeof(s_req.errMsg),
                 "fragment exceeded %lu bytes",
                 (unsigned long)kGnaniRtFragMaxBytes);
      }
    } else if (s_fragBuf) {
      memcpy(s_fragBuf + s_fragLen, payload, length);
      s_fragLen += length;
      s_fragBuf[s_fragLen] = '\0';
    }
  }
  if (isFin) {
    size_t total = s_fragLen;
    bool ovf = s_fragOverflowed;
    resetFragState();
    if (!ovf && s_fragBuf && total > 0) {
      handleRtTextFrame(s_fragBuf, total, true);
    }
  }
}

static void onGnaniRtWsEvent(WStype_t type, uint8_t *payload, size_t length) {
  switch (type) {
  case WStype_CONNECTED:
    s_rtConnected.store(true, std::memory_order_release);
    s_rtLastUsedAt = millis();
    Serial.printf("[GNANI-RT] event=connected len=%u\n", (unsigned)length);
    break;
  case WStype_DISCONNECTED: {
    s_rtConnected.store(false, std::memory_order_release);
    resetFragState();
    char preview[161] = {0};
    if (payload && length > 0) {
      sanitizePreview(payload, length, preview, sizeof(preview));
    }
    Serial.printf("[GNANI-RT] event=disconnected len=%u active=%d body=%s\n",
                  (unsigned)length, s_req.active ? 1 : 0,
                  preview[0] ? preview : "none");
    if (s_req.active) {
      s_req.disconnected = true;
    }
    break;
  }
  case WStype_ERROR: {
    char preview[161] = {0};
    if (payload && length > 0) {
      sanitizePreview(payload, length, preview, sizeof(preview));
    }
    Serial.printf("[GNANI-RT] event=error len=%u active=%d body=%s\n",
                  (unsigned)length, s_req.active ? 1 : 0,
                  preview[0] ? preview : "none");
    if (s_req.active) {
      s_req.gotError = true;
      if (s_req.errType[0] == '\0') {
        strncpy(s_req.errType, "ws_error", sizeof(s_req.errType) - 1);
      }
      if (preview[0] && s_req.errMsg[0] == '\0') {
        strncpy(s_req.errMsg, preview, sizeof(s_req.errMsg) - 1);
      }
    }
    break;
  }
  case WStype_TEXT:
    s_rtLastUsedAt = millis();
    if (payload && length > 0) {
      handleRtTextFrame((const char *)payload, length, false);
    } else {
      Serial.println("[GNANI-RT] event=text len=0");
    }
    break;
  case WStype_FRAGMENT_TEXT_START:
    s_rtLastUsedAt = millis();
    Serial.printf("[GNANI-RT] event=frag_text_start len=%u\n",
                  (unsigned)length);
    appendFragment(payload, length, true, false);
    break;
  case WStype_FRAGMENT:
    s_rtLastUsedAt = millis();
    Serial.printf("[GNANI-RT] event=frag len=%u\n", (unsigned)length);
    appendFragment(payload, length, false, false);
    break;
  case WStype_FRAGMENT_FIN:
    s_rtLastUsedAt = millis();
    Serial.printf("[GNANI-RT] event=frag_fin len=%u\n", (unsigned)length);
    appendFragment(payload, length, false, true);
    break;
  case WStype_FRAGMENT_BIN_START:
    Serial.printf("[GNANI-RT] event=frag_bin_start len=%u\n", (unsigned)length);
    break;
  case WStype_BIN:
    s_rtLastUsedAt = millis();
    Serial.printf("[GNANI-RT] event=bin len=%u\n", (unsigned)length);
    break;
  case WStype_PING:
    Serial.printf("[GNANI-RT] event=ping len=%u\n", (unsigned)length);
    break;
  case WStype_PONG:
    Serial.printf("[GNANI-RT] event=pong len=%u\n", (unsigned)length);
    break;
  default:
    Serial.printf("[GNANI-RT] event=other type=%d len=%u\n", (int)type,
                  (unsigned)length);
    break;
  }
}

static bool connectRtWsLocked(uint32_t timeoutMs) {
  if (gnaniApiKey.length() == 0) {
    Serial.println("[GNANI-RT] connect skipped: no API key");
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GNANI-RT] connect skipped: Wi-Fi offline");
    return false;
  }
  if (s_rtConnected.load(std::memory_order_acquire) && s_rtWs.isConnected())
    return true;

  if (!ensureDns(String(kGnaniRtHost))) {
    Serial.println("[GNANI-RT] DNS failed for api.vachana.ai");
    return false;
  }

  s_rtWs.disconnect();
  s_rtConnected.store(false, std::memory_order_release);
  resetFragState();

  if (!s_rtEventHooked) {
    s_rtWs.onEvent(onGnaniRtWsEvent);
    s_rtEventHooked = true;
  }
  s_rtAuthHeader = String("X-API-Key-ID: ") + gnaniApiKey;
  s_rtWs.setExtraHeaders(s_rtAuthHeader.c_str());
  s_rtWs.enableHeartbeat(15000, 5000, 2);
  s_rtWs.setReconnectInterval(0); // We manage reconnects explicitly
  s_rtWs.beginSslWithCA(kGnaniRtHost, kGnaniRtPort, kGnaniRtPath,
                        kiwiRootCasForHost(kGnaniRtHost));
  s_rtWsConfigured = true;

  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < timeoutMs && !cancelRequest) {
    s_rtWs.loop();
    if (s_rtConnected.load(std::memory_order_acquire) && s_rtWs.isConnected()) {
      s_rtLastUsedAt = millis();
      Serial.printf("[GNANI-RT] connected ms=%lu free=%lu maxblk=%lu\n",
                    (unsigned long)(millis() - t0),
                    (unsigned long)ESP.getFreeHeap(),
                    (unsigned long)ESP.getMaxAllocHeap());
      return true;
    }
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  Serial.printf("[GNANI-RT] connect failed ms=%lu cancel=%d\n",
                (unsigned long)(millis() - t0), cancelRequest ? 1 : 0);
  s_rtWs.disconnect();
  s_rtConnected.store(false, std::memory_order_release);
  return false;
}

static void closeRtWsLocked(const char *reason) {
  resetFragState();
  if (s_rtWsConfigured || s_rtConnected.load(std::memory_order_acquire)) {
    s_rtWs.disconnect();
    s_rtConnected.store(false, std::memory_order_release);
    s_rtLastUsedAt = 0;
    Serial.printf("[GNANI-RT] closed reason=%s free=%lu maxblk=%lu\n",
                  reason ? reason : "idle", (unsigned long)ESP.getFreeHeap(),
                  (unsigned long)ESP.getMaxAllocHeap());
  }
}

static constexpr uint32_t kGnaniRtWakeRefreshMs = 45000UL;

static void prewarmRtTask(void *arg) {
  const bool onWake = (arg != nullptr);
  if (!isSleepLightActive() && !powerIsHardwareSleeping() &&
      WiFi.status() == WL_CONNECTED && ttsProvider == "gnani_realtime" &&
      gnaniApiKey.length() > 0 && gnaniRtIsHealthy()) {
    const bool isBusy = (!onWake && busyProcessing) || isSpeechPlaying() ||
                        ttsIsAsyncActive() ||
                        s_rtActiveUse.load(std::memory_order_acquire) > 0;
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t maxBlk = ESP.getMaxAllocHeap();
    uint32_t freePsram = psramFound() ? ESP.getFreePsram() : 0;
    bool lowMem = (freeHeap < 26000UL) || (maxBlk < KIWI_VOICE_MIN_MAXBLK) ||
                  (psramFound() && freePsram < 80000);
    if (!isBusy && !lowMem && ensureRtMutex() &&
        xSemaphoreTake(s_rtMux, onWake ? pdMS_TO_TICKS(500) : 0) == pdTRUE) {
      bool connected = s_rtConnected.load(std::memory_order_acquire);
      if (connected && onWake) {
        // Pump pending events briefly so a silently dropped idle WS is caught
        // on wake.
        uint32_t probeStart = millis();
        while ((uint32_t)(millis() - probeStart) < 80UL &&
               s_rtConnected.load(std::memory_order_acquire)) {
          s_rtWs.loop();
          if (!s_rtConnected.load(std::memory_order_acquire) ||
              !s_rtWs.isConnected()) {
            s_rtConnected.store(false, std::memory_order_release);
            break;
          }
          vTaskDelay(pdMS_TO_TICKS(10));
        }
        connected = s_rtConnected.load(std::memory_order_acquire);
      }
      uint32_t idleMs =
          (s_rtLastUsedAt != 0) ? (uint32_t)(millis() - s_rtLastUsedAt) : 0UL;
      if (connected && onWake && s_rtLastUsedAt != 0 &&
          idleMs > kGnaniRtWakeRefreshMs) {
        Serial.printf("[GNANI-RT] wake_prewarm refresh idle_ms=%lu\n",
                      (unsigned long)idleMs);
        closeRtWsLocked("wake_refresh");
        connected = false;
      }
      if (ttsProvider == "gnani_realtime" && !connected) {
        if (onWake) {
          Serial.println("[GNANI-RT] wake_prewarm connect start");
        }
        connectRtWsLocked(kGnaniRtConnectTimeoutMs);
      }
      xSemaphoreGive(s_rtMux);
    }
  }
  s_rtPrewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void gnaniRtPrewarmAsync() {
  if (isSleepLightActive() || powerIsHardwareSleeping())
    return;
  if (ttsProvider != "gnani_realtime")
    return;
  if (gnaniApiKey.length() == 0 || !gnaniRtIsHealthy())
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (s_rtConnected.load(std::memory_order_acquire))
    return;
  if (s_rtActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK)
    return;
  bool expected = false;
  if (!s_rtPrewarmInFlight.compare_exchange_strong(expected, true,
                                                   std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmRtTask, "gnani_rt_pw", 6144, nullptr, 1,
                              nullptr, 0) != pdPASS) {
    s_rtPrewarmInFlight.store(false, std::memory_order_release);
  }
}

void gnaniRtPrewarmOnWakeAsync() {
  if (isSleepLightActive() || powerIsHardwareSleeping())
    return;
  if (ttsProvider != "gnani_realtime")
    return;
  if (gnaniApiKey.length() == 0 || !gnaniRtIsHealthy())
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (isSpeechPlaying() || ttsIsAsyncActive() ||
      s_rtActiveUse.load(std::memory_order_acquire) > 0)
    return;
  // Allow wake check even if s_rtConnected is true and idle > 15s (server may
  // have silently dropped it); prewarmRtTask will pump loop() to verify.
  if (s_rtConnected.load(std::memory_order_acquire) && s_rtLastUsedAt != 0 &&
      (uint32_t)(millis() - s_rtLastUsedAt) <= 15000UL)
    return;
  if (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK ||
      ESP.getFreeHeap() < 26000UL)
    return;
  bool expected = false;
  if (!s_rtPrewarmInFlight.compare_exchange_strong(expected, true,
                                                   std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmRtTask, "gnani_rt_pw", 6144, (void *)1, 1,
                              nullptr, 0) != pdPASS) {
    s_rtPrewarmInFlight.store(false, std::memory_order_release);
  }
}

bool gnaniRtIsWarm() { return s_rtConnected.load(std::memory_order_acquire); }

bool gnaniRtIsPrewarmInFlight() {
  return s_rtPrewarmInFlight.load(std::memory_order_acquire);
}

void gnaniRtCloseIdle() {
  if (s_rtActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (!ensureRtMutex())
    return;
  if (xSemaphoreTake(s_rtMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    closeRtWsLocked("idle");
    xSemaphoreGive(s_rtMux);
  }
}

void gnaniRtCloseIfLowHeap() {
  uint32_t freeH = ESP.getFreeHeap();
  uint32_t maxB = ESP.getMaxAllocHeap();
  if (freeH >= KIWI_KEEP_WARM_MIN_FREE && maxB >= KIWI_VOICE_MIN_MAXBLK)
    return;
  if (s_rtActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (!ensureRtMutex())
    return;
  if (xSemaphoreTake(s_rtMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    closeRtWsLocked("low_heap");
    xSemaphoreGive(s_rtMux);
  }
}

static bool isAuthErrorText(const char *errType, const char *errMsg) {
  if (!errType && !errMsg)
    return false;
  String s;
  if (errType)
    s += errType;
  s += ' ';
  if (errMsg)
    s += errMsg;
  s.toLowerCase();
  return s.indexOf("401") >= 0 || s.indexOf("403") >= 0 ||
         s.indexOf("unauth") >= 0 || s.indexOf("invalid api") >= 0 ||
         s.indexOf("forbidden") >= 0;
}

static void logAttemptOutcome(int attempt, uint32_t elapsedMs,
                              const char *outcome) {
  Serial.printf(
      "[GNANI-RT] attempt=%d outcome=%s elapsed_ms=%lu start=%d final=%d "
      "err=%d disc=%d chunks=%lu bytes=%u frags=%lu max_frame=%u "
      "errType=%s errMsg=%s\n",
      attempt + 1, outcome, (unsigned long)elapsedMs, s_req.gotStart ? 1 : 0,
      s_req.gotFinal ? 1 : 0, s_req.gotError ? 1 : 0,
      s_req.disconnected ? 1 : 0, (unsigned long)s_req.audioChunks,
      (unsigned)s_req.totalPcmBytes, (unsigned long)s_req.fragFrames,
      (unsigned)s_req.maxFrameBytes, s_req.errType[0] ? s_req.errType : "none",
      s_req.errMsg[0] ? s_req.errMsg : "none");
}

int ttsGnaniRealtime(const String &text) {
  if (gnaniApiKey.length() == 0) {
    Serial.println("[GNANI-RT] skip: no API key");
    return TTS_NONE;
  }
  if (!gnaniRtIsHealthy()) {
    int32_t remSec = (int32_t)(s_rtCooldownUntil - millis()) / 1000;
    Serial.printf("[GNANI-RT] skip: cooldown (%ld s left)\n",
                  (long)(remSec > 0 ? remSec : 0));
    return TTS_NONE;
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GNANI-RT] skip: Wi-Fi offline");
    return TTS_NONE;
  }

  String gnaniText = mapFishTagsToGnani(text);
  if (gnaniText.length() == 0) {
    Serial.println("[GNANI-RT] skip: empty text after tag mapping");
    return TTS_NONE;
  }

  s_rtActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct UseGuard {
    ~UseGuard() { s_rtActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } useGuard;

  // Acquire the shared Gnani gate so Gnani STT and TTS never overlap on the
  // same key
  struct GateGuard {
    bool held = false;
    GateGuard() { held = gnaniGateAcquire("tts_rt", 15000UL); }
    ~GateGuard() {
      if (held)
        gnaniGateRelease("tts_rt");
    }
  } gateGuard;
  if (!gateGuard.held) {
    Serial.printf("[GNANI-RT] skip: gate acquire failed (cancel=%d)\n",
                  cancelRequest ? 1 : 0);
    return TTS_NONE;
  }
  if (cancelRequest) {
    Serial.println("[GNANI-RT] skip: cancelled after gate acquire");
    return TTS_NONE;
  }

  if (!ensureRtMutex() ||
      xSemaphoreTake(s_rtMux, pdMS_TO_TICKS(5000)) != pdTRUE) {
    Serial.println("[GNANI-RT] skip: mutex timeout");
    return TTS_NONE;
  }
  struct MuxGuard {
    ~MuxGuard() { xSemaphoreGive(s_rtMux); }
  } muxGuard;

  // Requirement 6: idle-socket liveness check before send (idle > 10 s)
  if (s_rtConnected.load(std::memory_order_acquire) && s_rtLastUsedAt != 0) {
    uint32_t idleMs = (uint32_t)(millis() - s_rtLastUsedAt);
    if (idleMs > kGnaniRtIdleCheckMs) {
      uint32_t p0 = millis();
      while ((uint32_t)(millis() - p0) < kGnaniRtIdlePumpMs && !cancelRequest) {
        s_rtWs.loop();
        if (!s_rtConnected.load(std::memory_order_acquire) ||
            !s_rtWs.isConnected()) {
          break;
        }
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(15));
      }
      if (!s_rtConnected.load(std::memory_order_acquire) ||
          !s_rtWs.isConnected()) {
        Serial.printf("[GNANI-RT] idle_reconnect idle_ms=%lu\n",
                      (unsigned long)idleMs);
        closeRtWsLocked("idle_dropped");
      }
    }
  }

  // Pace consecutive synthesis messages >= 1050ms apart (1 req/s Gnani rate
  // limit)
  if (s_rtLastSendAt != 0) {
    uint32_t elapsed = (uint32_t)(millis() - s_rtLastSendAt);
    if (elapsed < kGnaniRtRateLimitMs) {
      uint32_t waitRem = kGnaniRtRateLimitMs - elapsed;
      uint32_t w0 = millis();
      while ((uint32_t)(millis() - w0) < waitRem && !cancelRequest) {
        s_rtWs.loop();
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(10));
      }
      if (cancelRequest) {
        Serial.println("[GNANI-RT] skip: cancelled during rate-limit pace");
        return TTS_NONE;
      }
    }
  }

  String voice = gnaniVoice.length() ? gnaniVoice : String("Shivani");
  String payload;
  payload.reserve(gnaniText.length() + 192);
  payload += "{\"text\":\"";
  appendJsonEscaped(payload, gnaniText.c_str());
  payload += "\",\"model\":\"timbre-v3.0\",\"voice\":\"";
  appendJsonEscaped(payload, voice.c_str());
  payload +=
      "\",\"language\":\"hi-en\",\"speed\":1.0,"
      "\"audio_config\":{\"sample_rate\":16000,\"channels\":1,"
      "\"sample_width\":2,\"encoding\":\"linear_pcm\",\"container\":\"raw\"}}";

  ensurePcmStageAllocated();

  // Up to 2 attempts: initial send + 1 reconnect ONLY if zero audio received
  // yet
  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    if (attempt == 1) {
      Serial.println("[GNANI-RT] reconnect");
      closeRtWsLocked("reconnect");
    }
    if (!s_rtConnected.load(std::memory_order_acquire) ||
        !s_rtWs.isConnected()) {
      if (!connectRtWsLocked(kGnaniRtConnectTimeoutMs)) {
        if (attempt == 1) {
          Serial.println("[GNANI-RT] fail: reconnect failed on attempt 2");
          markRtFailure(false);
          return TTS_NONE;
        }
        continue;
      }
    }

    // Reset per-request state
    resetFragState();
    s_req.active = true;
    s_req.gotStart = false;
    s_req.gotFinal = false;
    s_req.gotError = false;
    s_req.disconnected = false;
    s_req.gotFirstAudio = false;
    s_req.reqSentAt = millis();
    s_req.firstAudioMs = 0;
    s_req.audioChunks = 0;
    s_req.fragFrames = 0;
    s_req.totalPcmBytes = 0;
    s_req.maxFrameBytes = 0;
    s_req.blockedMs = 0;
    s_req.pcmStageUsed = 0;
    s_req.hasCarryByte = false;
    s_req.b64Len = 0;
    s_req.errType[0] = '\0';
    s_req.errMsg[0] = '\0';

    bool wsConnBefore = s_rtWs.isConnected();
    Serial.printf("[GNANI-RT] send chars=%u voice=%s lang=hi-en "
                  "model=timbre-v3.0 rate=16000 attempt=%d connected=%d\n",
                  (unsigned)gnaniText.length(), voice.c_str(), attempt + 1,
                  wsConnBefore ? 1 : 0);

    s_rtLastSendAt = s_req.reqSentAt;
    bool sent = s_rtWs.sendTXT(payload);
    Serial.printf("[GNANI-RT] sendTXT ok=%d connected=%d\n", sent ? 1 : 0,
                  s_rtWs.isConnected() ? 1 : 0);
    if (!sent) {
      s_req.active = false;
      logAttemptOutcome(attempt, (uint32_t)(millis() - s_req.reqSentAt),
                        "send_failed");
      if (attempt == 0)
        continue;
      closeRtWsLocked("send_failed");
      markRtFailure(false);
      return TTS_NONE;
    }

    while (!cancelRequest && !s_req.gotFinal && !s_req.gotError &&
           !s_req.disconnected) {
      s_rtWs.loop();
      uint32_t elapsed = (uint32_t)(millis() - s_req.reqSentAt);
      if (!s_req.gotFirstAudio && elapsed >= kGnaniRtFirstAudioTimeoutMs) {
        Serial.printf(
            "[GNANI-RT] error type=timeout msg=no first audio in %lums\n",
            (unsigned long)elapsed);
        s_req.gotError = true;
        strncpy(s_req.errType, "timeout", sizeof(s_req.errType) - 1);
        snprintf(s_req.errMsg, sizeof(s_req.errMsg), "no first audio in %lums",
                 (unsigned long)elapsed);
        break;
      }
      if (elapsed >= kGnaniRtTotalTimeoutMs) {
        Serial.printf("[GNANI-RT] error type=timeout msg=total timeout %lums\n",
                      (unsigned long)elapsed);
        s_req.gotError = true;
        strncpy(s_req.errType, "total_timeout", sizeof(s_req.errType) - 1);
        snprintf(s_req.errMsg, sizeof(s_req.errMsg), "total timeout %lums",
                 (unsigned long)elapsed);
        break;
      }
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
    }

    uint32_t elapsedMs = (uint32_t)(millis() - s_req.reqSentAt);

    if (cancelRequest) {
      s_req.active = false;
      logAttemptOutcome(attempt, elapsedMs, "cancelled");
      closeRtWsLocked("cancel");
      return s_req.totalPcmBytes > 0 ? TTS_PARTIAL : TTS_NONE;
    }

    flushPcmStage();
    s_req.active = false;

    if (s_req.gotFinal && !s_req.gotError && s_req.totalPcmBytes > 0) {
      s_rtConsecFails = 0;
      s_rtLastUsedAt = millis();
      Serial.printf(
          "[GNANI-RT] complete chunks=%lu bytes=%u frags=%lu max_frame=%u "
          "blocked_ms=%lu\n",
          (unsigned long)s_req.audioChunks, (unsigned)s_req.totalPcmBytes,
          (unsigned long)s_req.fragFrames, (unsigned)s_req.maxFrameBytes,
          (unsigned long)s_req.blockedMs);
      return TTS_COMPLETE;
    }

    if (s_req.totalPcmBytes > 0) {
      // Partial audio already pushed: NEVER resend (prevents repeated words)
      logAttemptOutcome(attempt, elapsedMs, "partial");
      if (s_req.disconnected) {
        closeRtWsLocked("partial_disconnect");
      }
      return TTS_PARTIAL;
    }

    // Zero audio received
    if (s_req.gotError && isAuthErrorText(s_req.errType, s_req.errMsg)) {
      logAttemptOutcome(attempt, elapsedMs, "auth_error");
      closeRtWsLocked("auth_error");
      markRtFailure(true);
      return TTS_NONE;
    }
    logAttemptOutcome(
        attempt, elapsedMs,
        s_req.gotFinal
            ? "final_no_audio"
            : (s_req.gotError ? "error_no_audio" : "disconnected_no_audio"));
    if (attempt == 0 && (s_req.disconnected || s_req.gotError)) {
      continue;
    }
    if (s_req.disconnected) {
      closeRtWsLocked("error_disconnect");
    }
    markRtFailure(false);
    return TTS_NONE;
  }

  Serial.printf("[GNANI-RT] fail: loop exited (cancel=%d)\n",
                cancelRequest ? 1 : 0);
  return TTS_NONE;
}
