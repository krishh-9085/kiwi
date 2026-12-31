#include "ai/tts/AiTtsService.h"
#include "ai/stt/AiSttService.h"
#include "ai/stt/AiSttUpload.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiTransport.h"
#include "ai/shared/AiTextTools.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "core/KiwiLog.h"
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
#include "behavior/state/CircadianEngine.h"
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
static std::atomic<bool> s_ttsPrewarmInFlight{false};
static std::atomic<int> s_ttsActiveUse{0};
static const char *const kGnaniTtsUrl = "https://api.vachana.ai/api/v1/tts/inference";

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

static bool isGnaniProvider() {
  return (ttsProvider == "gnani");
}

static bool isGnaniRealtimeProvider() {
  return (ttsProvider == "gnani_realtime");
}

static bool isAzureProvider() {
  return (ttsProvider == "azure");
}

static bool isAnyGnaniTtsProvider() {
  return (ttsProvider == "gnani" || ttsProvider == "gnani_realtime");
}

static bool isSharedGnaniSttTts() {
  return (sttProvider == "gnani" && ttsProvider == "gnani");
}

struct ActiveTtsTls {
  WiFiClientSecure &client;
  String &host;
  uint32_t &lastUsedAt;
  bool isShared;

  void reset() {
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};

static ActiveTtsTls selectTtsTls(bool useShared) {
  if (useShared) {
    return ActiveTtsTls{s_sttTls.client, s_sttTls.host, s_sttTls.lastUsedAt, true};
  }
  return ActiveTtsTls{s_ttsTls.client, s_ttsTls.host, s_ttsTls.lastUsedAt, false};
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
  TTS_IDX_OPENROUTER = 3,
  TTS_IDX_GNANI = 4,
  TTS_IDX_AZURE = 5
};
static constexpr uint32_t TTS_QUOTA_COOLDOWN_MS = 10UL * 60UL * 1000UL;
static constexpr uint32_t TTS_PROVIDER_STALL_PAUSE_MS = 5UL * 60UL * 1000UL;
static constexpr uint32_t TTS_SARVAM_402_COOLDOWN_MS = 6UL * 60UL * 60UL * 1000UL;
static constexpr uint32_t TTS_GNANI_AUTH_COOLDOWN_MS = 6UL * 60UL * 60UL * 1000UL;
static uint32_t s_ttsCooldownUntil[6] = {0, 0, 0, 0, 0, 0};
static int s_ttsConsecFails[6] = {0, 0, 0, 0, 0, 0};
static String s_stickyFallbackProv = "";

static bool isTtsProviderHealthy(TtsProvIdx idx) {
  uint32_t until = s_ttsCooldownUntil[idx];
  if (until == 0)
    return true;
  if ((int32_t)(millis() - until) >= 0) {
    s_ttsCooldownUntil[idx] = 0;
    s_ttsConsecFails[idx] = 0;
    if (idx == TTS_IDX_FISH) {
      s_stickyFallbackProv = "";
    }
    return true;
  }
  return false;
}

static void noteTtsFirstSample(int idx) {
  if (idx >= 0 && idx < 6) {
    s_ttsConsecFails[idx] = 0;
  }
}

static void markTtsProviderFailure(TtsProvIdx idx, const char *label) {
  s_ttsConsecFails[idx]++;
  if (s_ttsConsecFails[idx] >= 2) {
    uint32_t until = millis() + TTS_PROVIDER_STALL_PAUSE_MS;
    s_ttsCooldownUntil[idx] = (until == 0) ? 1 : until;
    s_ttsConsecFails[idx] = 0;
    Serial.printf("[TTS] %s paused 5m after 2 consecutive no-audio failures\n",
                  label);
    addTerminalLog(String("[TTS] ") + label +
                   " paused 5m after 2 consecutive no-audio failures");
  }
}

static void markTtsProviderCooldown(TtsProvIdx idx, const char *label,
                                    int httpStatus) {
  s_ttsConsecFails[idx] = 0;
  if (idx == TTS_IDX_GNANI && (httpStatus == 401 || httpStatus == 403)) {
    uint32_t until = millis() + TTS_GNANI_AUTH_COOLDOWN_MS;
    s_ttsCooldownUntil[idx] = (until == 0) ? 1 : until;
    Serial.printf("[TTS/Gnani] Pausing Gnani 6h (HTTP %d auth error)\n", httpStatus);
    addTerminalLog("[TTS/Gnani] Paused 6h (HTTP " + String(httpStatus) + " auth)");
    return;
  }
  if (idx == TTS_IDX_SARVAM && httpStatus == 402) {
    uint32_t until = millis() + TTS_SARVAM_402_COOLDOWN_MS;
    s_ttsCooldownUntil[idx] = (until == 0) ? 1 : until;
    Serial.println("[TTS] Sarvam marked unhealthy for 6h (HTTP 402 no credits)");
    addTerminalLog("[TTS] Sarvam paused 6h (HTTP 402 no credits)");
    return;
  }
  uint32_t until = millis() + TTS_QUOTA_COOLDOWN_MS;
  s_ttsCooldownUntil[idx] = (until == 0) ? 1 : until;
  Serial.printf("[TTS] %s marked unhealthy for 10m (HTTP %d)\n", label,
                httpStatus);
  addTerminalLog(String("[TTS] ") + label + " paused 10m (HTTP " +
                 String(httpStatus) + " quota/credits)");
}

static bool hasAvailableTtsProvider() {
  if (azureApiKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_AZURE))
    return true;
  if (gnaniApiKey.length() > 0 &&
      (isTtsProviderHealthy(TTS_IDX_GNANI) || gnaniRtIsHealthy()))
    return true;
  if (fishKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_FISH))
    return true;
  if (ttsKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_SARVAM))
    return true;
  if (hasGeminiTtsKey() && isTtsProviderHealthy(TTS_IDX_GEMINI))
    return true;
  if (openrouterKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_OPENROUTER))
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
  if (strcmp(prov, "azure") == 0)
    return azureApiKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_AZURE);
  if (strcmp(prov, "gnani_realtime") == 0)
    return gnaniApiKey.length() > 0 && gnaniRtIsHealthy();
  if (strcmp(prov, "gnani") == 0)
    return gnaniApiKey.length() > 0 && isTtsProviderHealthy(TTS_IDX_GNANI);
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
  if (strcmp(prov, "azure") == 0)
    return ttsAzure(txt);
  if (strcmp(prov, "gnani_realtime") == 0)
    return ttsGnaniRealtime(txt);
  if (strcmp(prov, "gnani") == 0)
    return ttsGnani(txt);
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
  int evictIdx = 0;
  uint32_t oldestAge = 0;
  for (int i = 0; i < s_deadFishCount; i++) {
    if (s_deadFishModels[i].model == m) {
      s_deadFishModels[i].markedAt = now;
      return;
    }
    uint32_t age = (uint32_t)(now - s_deadFishModels[i].markedAt);
    if (age >= kDeadTtsModelTtlMs || age >= oldestAge) {
      oldestAge = age;
      evictIdx = i;
    }
  }
  if (s_deadFishCount < 6) {
    s_deadFishModels[s_deadFishCount++] = {m, now};
  } else {
    s_deadFishModels[evictIdx] = {m, now};
  }
  Serial.printf("[TTS/Fish] Marked dead model (TTL 10m, 404): %s\n",
                m.c_str());
}

void clearDeadTtsModels() {
  if (s_deadFishCount > 0) {
    s_deadFishCount = 0;
    Serial.println("[TTS] Cleared dead-model cache");
  }
}

void clearTtsProviderCooldowns() {
  gnaniRtClearCooldown();
  bool hadAny = (s_stickyFallbackProv.length() > 0);
  for (int i = 0; i < 6; i++) {
    if (s_ttsCooldownUntil[i] != 0 || s_ttsConsecFails[i] != 0)
      hadAny = true;
    s_ttsCooldownUntil[i] = 0;
    s_ttsConsecFails[i] = 0;
  }
  s_stickyFallbackProv = "";
  if (hadAny) {
    Serial.println("[TTS] Cleared provider cooldowns (settings saved)");
  }
}

static size_t countUtf8Codepoints(const String &s) {
  size_t count = 0;
  const char *p = s.c_str();
  const size_t n = s.length();
  for (size_t i = 0; i < n; i++) {
    if (((uint8_t)p[i] & 0xC0) != 0x80)
      count++;
  }
  return count;
}

static SemaphoreHandle_t s_gnaniGateMux = nullptr;
static const char *s_gnaniGateHolder = nullptr;

bool gnaniGateAcquire(const char *holder, uint32_t maxWaitMs) {
  if (!s_gnaniGateMux) {
    s_gnaniGateMux = xSemaphoreCreateMutex();
  }
  if (!s_gnaniGateMux)
    return true;
  uint32_t t0 = millis();
  while (!cancelRequest && (uint32_t)(millis() - t0) < maxWaitMs) {
    if (xSemaphoreTake(s_gnaniGateMux, pdMS_TO_TICKS(100)) == pdTRUE) {
      uint32_t waited = (uint32_t)(millis() - t0);
      if (waited > 200UL) {
        Serial.printf("[GNANI] gate wait_ms=%lu holder=%s\n",
                      (unsigned long)waited,
                      s_gnaniGateHolder ? s_gnaniGateHolder : "none");
      }
      s_gnaniGateHolder = holder;
      return true;
    }
    serviceUi();
  }
  uint32_t waited = (uint32_t)(millis() - t0);
  if (waited > 200UL) {
    Serial.printf("[GNANI] gate wait_ms=%lu holder=%s\n",
                  (unsigned long)waited,
                  s_gnaniGateHolder ? s_gnaniGateHolder : "busy");
  }
  return false;
}

void gnaniGateRelease(const char *holder) {
  (void)holder;
  if (!s_gnaniGateMux)
    return;
  s_gnaniGateHolder = nullptr;
  xSemaphoreGive(s_gnaniGateMux);
}

static int speakTtsChunk(const String &chunk, const String &provider,
                         bool allowFallback, String *outUsedProv = nullptr) {
  lastProgressAt = millis();
  ttsMarkFetchStart();
  spkSetSpeechWhisperMode(chunkContainsWhisperCue(chunk));
  const char *prim = "gnani";
  if (provider == "azure")
    prim = "azure";
  else if (provider == "gnani_realtime")
    prim = "gnani_realtime";
  else if (provider == "gnani")
    prim = "gnani";
  else if (provider == "fish" || provider == "fishaudio")
    prim = "fish";
  else if (provider == "sarvam")
    prim = "sarvam";
  else if (provider == "gemini" || provider == "google")
    prim = "gemini";
  else if (provider == "openrouter")
    prim = "openrouter";

  int res = TTS_NONE;
  const size_t primPushedBefore = s_ringTotalPushed.load(std::memory_order_acquire);
  if (canUseTtsFallback(prim)) {
    res = runTtsProviderByName(prim, chunk);
    if (res != TTS_NONE && outUsedProv) {
      *outUsedProv = String(prim);
    }
  }
  const size_t primPushed =
      (s_ringTotalPushed.load(std::memory_order_acquire) >= primPushedBefore)
          ? (s_ringTotalPushed.load(std::memory_order_acquire) - primPushedBefore)
          : 0;
  // Never fail over and replay the full chunk if the primary already pushed audio.
  if (!allowFallback || res != TTS_NONE || primPushed > 0 || cancelRequest)
    return res;

  String fallbackTxt = (strcmp(prim, "fish") == 0 || strcmp(prim, "gnani") == 0 ||
                        strcmp(prim, "gnani_realtime") == 0)
                           ? stripAudioCues(stripFishScopedTags(chunk))
                           : chunk;
  // Strip any Gnani inline angle tags on failover so Fish/other providers never speak them aloud.
  if (fallbackTxt.indexOf('<') >= 0) {
    static const char *const kGnaniStrip[13] = {
        "<laugh>", "<giggle>", "<sigh>", "<exhales>", "<sniffles>",
        "<yawns>", "<coughs>", "<clears throat>", "<whispers>",
        "<shouting>", "<excited>", "<slow>", "<pauses>"};
    for (const char *gt : kGnaniStrip) {
      fallbackTxt.replace(gt, "");
    }
  }
  fallbackTxt.trim();
  if (fallbackTxt.length() == 0)
    return res;

  static const char *const kFallbackOrder[6] = {"gnani_realtime", "gnani",
                                                "fish", "gemini",
                                                "openrouter", "sarvam"};
  for (const char *cand : kFallbackOrder) {
    if (strcmp(cand, prim) == 0 || !canUseTtsFallback(cand))
      continue;
    Serial.printf("[TTS] %s failed -> falling back to %s\n", prim, cand);
    addTerminalLog(String("[TTS] ") + prim + " failed -> falling back to " +
                   cand);
    const bool hasGnaniAngleTag = (chunk.indexOf('<') >= 0);
    const String &candTxt =
        (strcmp(cand, "gnani") == 0 || strcmp(cand, "gnani_realtime") == 0 ||
         (strcmp(cand, "fish") == 0 && !hasGnaniAngleTag))
            ? chunk
            : fallbackTxt;
    res = runTtsProviderByName(cand, candTxt);
    if (res != TTS_NONE && outUsedProv) {
      *outUsedProv = String(cand);
    }
    if (res != TTS_NONE || cancelRequest)
      break;
  }
  return res;
}

bool speakText(const String &text, bool alreadyCleaned,
               size_t *outSpokenOffset) {
  struct SpeakProducerGuard {
    bool released = false;
    SpeakProducerGuard() { ttsProducerEnter(); }
    void release() {
      if (!released) {
        released = true;
        ttsProducerExit();
      }
    }
    ~SpeakProducerGuard() { release(); }
  } producerGuard;
  struct SpeechContGuard {
    SpeechContGuard() { spkSetSpeechContinuation(false); }
    ~SpeechContGuard() { spkSetSpeechContinuation(false); }
  } speechContGuard;
  if (outSpokenOffset)
    *outSpokenOffset = 0;
  if (!isLlmStreamActive() && !isSpeechPlaying()) {
    resetGeminiTlsCloseLatch();
  }
  initTtsBuffers();
  bool isFish = isFishProvider();
  bool isGnani = isAnyGnaniTtsProvider();
  bool isGnaniRt = isGnaniRealtimeProvider();
  String activeProv = ttsProvider;
  if (activeProv != "azure" && activeProv != "gnani_realtime" &&
      activeProv != "gnani" && activeProv != "sarvam" &&
      activeProv != "fish" && activeProv != "fishaudio" &&
      activeProv != "gemini" && activeProv != "google" &&
      activeProv != "openrouter") {
    Serial.printf("[TTS] WARN: unknown provider '%s', falling back to fish\n",
                  activeProv.c_str());
    activeProv = "fish";
  } else if (!isFish && !isGnani && isGeminiProvider()) {
    activeProv = "gemini";
  }
  if (isAzureProvider() && !canUseTtsFallback("azure")) {
    static const char *const kAzureFastFallback[6] = {
        "gnani_realtime", "gnani", "fish", "gemini", "openrouter", "sarvam"};
    for (const char *cand : kAzureFastFallback) {
      if (canUseTtsFallback(cand)) {
        activeProv = cand;
        break;
      }
    }
  } else if (isGnaniRt && !canUseTtsFallback("gnani_realtime")) {
    static const char *const kGnaniRtFastFallback[5] = {
        "gnani", "fish", "gemini", "openrouter", "sarvam"};
    for (const char *cand : kGnaniRtFastFallback) {
      if (canUseTtsFallback(cand)) {
        activeProv = cand;
        break;
      }
    }
  } else if (!isGnaniRt && isGnani && !canUseTtsFallback("gnani")) {
    static const char *const kGnaniFastFallback[4] = {"fish", "gemini",
                                                      "openrouter", "sarvam"};
    for (const char *cand : kGnaniFastFallback) {
      if (canUseTtsFallback(cand)) {
        activeProv = cand;
        break;
      }
    }
  } else if (isFish && !isTtsProviderHealthy(TTS_IDX_FISH)) {
    if (s_stickyFallbackProv.length() > 0 &&
        canUseTtsFallback(s_stickyFallbackProv.c_str())) {
      activeProv = s_stickyFallbackProv;
    } else {
      static const char *const kFastFallback[4] = {"gnani", "gemini",
                                                   "openrouter", "sarvam"};
      for (const char *cand : kFastFallback) {
        if (canUseTtsFallback(cand)) {
          activeProv = cand;
          break;
        }
      }
    }
  } else if (isFish && isTtsProviderHealthy(TTS_IDX_FISH)) {
    s_stickyFallbackProv = "";
  }
  String toSpeak = alreadyCleaned
                       ? text
                       : (isGnani ? cleanForSpeechForGnani(text, 0)
                                  : cleanForSpeechForProvider(text, false, isFish, 0));
  KLOG_DEBUG("[TTS] speakText() prov='%s' len=%d heap=%u txHandle=%s\n",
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

  const bool isLongUtterance =
      (toSpeak.length() > 900 || (toSpeak.length() / 150) > 6);
  if (isLongUtterance) {
    Serial.printf("[TTS] long_mode=1 bytes=%u\n", (unsigned)toSpeak.length());
  }
  const bool turnKeepOpen = ttsIsTurnStreamOpen();
  if (!turnKeepOpen) {
    ttsAsyncSetLongMode(isLongUtterance);
  }
  bool useAsync = turnKeepOpen ? true : ttsAsyncBeginSession();
  bool syncOwnerClaimed = false;
  if (!useAsync && ttsIsAsyncPlayerAlive()) {
    // (a) Wait up to 5000ms for old player to exit, then retry once.
    uint32_t waitStart = millis();
    while (ttsIsAsyncPlayerAlive() && !cancelRequest &&
           (uint32_t)(millis() - waitStart) < 5000UL) {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(25));
    }
    if (!cancelRequest && !ttsIsAsyncPlayerAlive()) {
      useAsync = ttsAsyncBeginSession();
    }
    // (b) If still alive, request TTS-only cancel and wait 2000ms more.
    if (!useAsync && !cancelRequest && ttsIsAsyncPlayerAlive()) {
      ttsSetCancelOnly(true);
      uint32_t cStart = millis();
      while (ttsIsAsyncPlayerAlive() && !cancelRequest &&
             (uint32_t)(millis() - cStart) < 2000UL) {
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(25));
      }
      ttsSetCancelOnly(false);
      if (!cancelRequest && !ttsIsAsyncPlayerAlive()) {
        useAsync = ttsAsyncBeginSession();
      }
    }
  }
  if (!useAsync) {
    syncOwnerClaimed = !ttsIsAsyncPlayerAlive() && spkTryClaimSpeechOwner();
    if (!syncOwnerClaimed) {
      Serial.println("[TTS] async refuse abort reason=player_alive");
      return false;
    }
  }
  const size_t uttStartSample =
      useAsync ? s_ringTotalPushed.load(std::memory_order_acquire) : 0;
  // Queue merged-timeline (sub-sentence) emotion cues BEFORE first chunk fetch
  // so playback cannot outrun them. Estimate ~70ms/char (1120 samples @ 16kHz).
  if (useAsync && localCueCount > 0 && !cancelRequest) {
    size_t estSpan = (size_t)toSpeak.length() * 1120UL;
    if (estSpan < 4800UL)
      estSpan = 4800UL;
    for (int k = 0; k < localCueCount; k++) {
      if (localCues[k].progress01 <= 0.02f)
        continue;
      size_t atSample =
          uttStartSample + (size_t)(localCues[k].progress01 * (float)estSpan);
      ttsQueueTurnEmotionAt(atSample, localCues[k].emo);
    }
    localCueCount = 0;
  }
  bool anyOk = false;
  size_t offset = 0;
  int chunkIdx = 0;
  int consecutiveChunkFails = 0;
  String chunk;
  while (!cancelRequest) {
    bool isFirstTurnChunk = ttsTakeTurnFirstChunkFlag();
    const uint32_t ringMsBeforeChunk = useAsync ? ttsTurnBufferedMs() : 0;
    const int capChars = (chunkIdx == 0 && ringMsBeforeChunk < 1000UL)
                             ? KIWI_TTS_CHUNK_FIRST_MAX_CHARS
                             : ((activeProv == "azure") ? 400
                                                        : KIWI_TTS_CHUNK_MAX_CHARS);
    const int capBytes = (activeProv == "azure") ? 1200 : KIWI_TTS_CHUNK_MAX_BYTES;
    size_t chunkStartOffset = offset;
    if (!nextSentenceSpeechChunk(toSpeak, offset, isFirstTurnChunk, chunk,
                                 isLongUtterance))
      break;
    // Azure F0 pacing optimization (20 req/60s): merge consecutive short sentences
    // up to ~400 chars after the first chunk (never merge the fast first chunk).
    if (activeProv == "azure" && chunkIdx > 0) {
      while ((int)countUtf8Codepoints(chunk) < 380 && offset < toSpeak.length()) {
        size_t saveOff = offset;
        String nextSent;
        if (!nextSentenceSpeechChunk(toSpeak, offset, false, nextSent,
                                     isLongUtterance)) {
          offset = saveOff;
          break;
        }
        if (nextSent.length() == 0)
          continue;
        if ((int)(countUtf8Codepoints(chunk) + countUtf8Codepoints(nextSent) + 1) > 400 ||
            (int)(chunk.length() + nextSent.length() + 1) > capBytes) {
          offset = saveOff;
          break;
        }
        chunk += " ";
        chunk += nextSent;
      }
    }
    const size_t rawChunkChars = countUtf8Codepoints(chunk);
    if ((int)rawChunkChars > capChars ||
        (int)chunk.length() > capBytes) {
      // Split cleanly at clause/space within codepoint cap & byte ceiling (never split UTF-8).
      size_t maxCut = 0;
      int seenCp = 0;
      const size_t chunkLen = chunk.length();
      for (size_t i = 0; i < chunkLen;) {
        uint8_t b = (uint8_t)chunk[i];
        size_t cpLen = 1;
        if ((b & 0xE0) == 0xC0)
          cpLen = 2;
        else if ((b & 0xF0) == 0xE0)
          cpLen = 3;
        else if ((b & 0xF8) == 0xF0)
          cpLen = 4;
        if (i + cpLen > chunkLen)
          cpLen = chunkLen - i;
        if (seenCp + 1 > capChars ||
            (int)(i + cpLen) > capBytes)
          break;
        i += cpLen;
        seenCp++;
        maxCut = i;
      }
      if (maxCut == 0 && chunkLen > 0) {
        uint8_t b = (uint8_t)chunk[0];
        size_t cpLen = 1;
        if ((b & 0xE0) == 0xC0)
          cpLen = 2;
        else if ((b & 0xF0) == 0xE0)
          cpLen = 3;
        else if ((b & 0xF8) == 0xF0)
          cpLen = 4;
        maxCut = (cpLen <= chunkLen) ? cpLen : chunkLen;
      }
      size_t cut = maxCut;
      size_t bestSpace = 0;
      for (size_t i = cut; i > maxCut / 2; i--) {
        char c = chunk[i - 1];
        if (c == ' ' || c == ',' || c == ';' || c == ':' || c == '.' ||
            c == '!' || c == '?') {
          bestSpace = i;
          break;
        }
      }
      if (bestSpace > 0)
        cut = bestSpace;
      while (cut > 0 && (((uint8_t)chunk[cut] & 0xC0) == 0x80))
        cut--;
      if (cut == 0)
        cut = maxCut;
      offset = chunkStartOffset + cut;
      while (offset < toSpeak.length() && toSpeak[offset] == ' ')
        offset++;
      chunk = chunk.substring(0, cut);
      chunk.trim();
    }
    // Avoid sending a tiny (< 40B) tail chunk as its own separate TTS request; merge into current chunk.
    if (offset < toSpeak.length()) {
      size_t remStart = offset;
      while (remStart < toSpeak.length() && toSpeak[remStart] == ' ')
        remStart++;
      size_t remLen = toSpeak.length() - remStart;
      if (remLen > 0 && remLen < 40U &&
          chunk.length() + 1U + remLen <= (size_t)KIWI_TTS_CHUNK_MAX_BYTES) {
        if (chunk.length() > 0 && chunk[chunk.length() - 1] != ' ')
          chunk += ' ';
        chunk += toSpeak.substring(remStart);
        chunk.trim();
        offset = toSpeak.length();
      }
    }
    if (!chunk.length())
      continue;
    // Never send a tiny (< 2 speakable letters) chunk to TTS or trigger fallback.
    if (countSpeakableLetters(chunk) < 2) {
      Serial.printf("[TTS] skipped tiny chunk bytes=%u\n",
                    (unsigned)chunk.length());
      continue;
    }
    if (chunkIdx > 0 && useAsync && !isLongUtterance && !isLlmStoryMode() &&
        !isLlmLongMode()) {
      ttsAsyncWaitPrefetchWindow();
      if (cancelRequest)
        break;
    }
    Serial.printf("[TTS] chunk idx=%d chars=%u bytes=%u cap_chars=%d\n",
                  chunkIdx, (unsigned)countUtf8Codepoints(chunk),
                  (unsigned)chunk.length(), capChars);
    Serial.printf("[TTS] sentence idx=%d chars=%u ring_ms=%lu\n",
                  chunkIdx, (unsigned)chunk.length(),
                  (unsigned long)(useAsync ? ttsTurnBufferedMs() : 0));
    if (useAsync) {
      ttsRingResetChunkDropped();
    } else {
      spkSetSpeechContinuation(chunkIdx > 0);
    }
    String usedProv;
    const size_t pushedBefore =
        useAsync ? s_ringTotalPushed.load(std::memory_order_acquire) : 0;
    int res = speakTtsChunk(chunk, activeProv, true, &usedProv);
    size_t pushedInAttempt = 0;
    if (useAsync) {
      size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
      pushedInAttempt = (curPushed >= pushedBefore) ? (curPushed - pushedBefore) : 0;
    }
    auto logPartialOutcome = [](size_t pushed, size_t spoken, size_t rem,
                                const char *act) {
      Serial.printf("[TTS] partial pushed_samples=%lu spoken_chars=%u remainder_chars=%u action=%s\n",
                    (unsigned long)pushed, (unsigned)spoken, (unsigned)rem, act);
    };
    if (res == TTS_NONE && pushedInAttempt == 0 && !cancelRequest &&
        hasAvailableTtsProvider()) {
      logPartialOutcome(0, 0, countUtf8Codepoints(chunk), "fallback_full");
      waitMs((activeProv == "gemini") ? 800 : 300,
             []() -> bool { return (bool)cancelRequest; });
      if (!cancelRequest) {
        const size_t retryBefore =
            useAsync ? s_ringTotalPushed.load(std::memory_order_acquire) : 0;
        // Keep dropped-sample counter accumulating across retries in this chunk.
        res = speakTtsChunk(chunk, activeProv, true, &usedProv);
        if (useAsync) {
          size_t curPushed = s_ringTotalPushed.load(std::memory_order_acquire);
          pushedInAttempt = (curPushed >= retryBefore) ? (curPushed - retryBefore) : 0;
        }
      }
    }
    uint32_t droppedInChunk = useAsync ? ttsRingTakeChunkDropped() : 0;
    if (droppedInChunk > 0) {
      Serial.printf("[TTS] WARN: ring push dropped %lu samples\n",
                    (unsigned long)droppedInChunk);
      if (res == TTS_COMPLETE) {
        res = TTS_PARTIAL;
      }
    }
    if (usedProv.length() > 0 && usedProv != activeProv) {
      // Only stick fallback when primary is genuinely in cooldown/unhealthy;
      // otherwise retry the user's selected primary provider on the next chunk.
      if (isGnaniRt && !gnaniRtIsHealthy()) {
        activeProv = usedProv;
      } else if (!isGnaniRt && isGnani && !isTtsProviderHealthy(TTS_IDX_GNANI)) {
        activeProv = usedProv;
      } else if (isFish && !isTtsProviderHealthy(TTS_IDX_FISH)) {
        activeProv = usedProv;
        s_stickyFallbackProv = usedProv;
      }
    } else if (res != TTS_NONE && isFish &&
               !isTtsProviderHealthy(TTS_IDX_FISH) &&
               activeProv != "fish" && activeProv != "fishaudio") {
      s_stickyFallbackProv = activeProv;
    }
    if (res == TTS_COMPLETE) {
      anyOk = true;
      consecutiveChunkFails = 0;
      gPerfSpeakChunks++;
      if (outSpokenOffset)
        *outSpokenOffset = offset;
      chunkIdx++;
    } else if (res == TTS_PARTIAL || (res == TTS_NONE && pushedInAttempt > 0)) {
      // Never duplicate a chunk that already pushed audio. Always record outSpokenOffset.
      anyOk = true;
      consecutiveChunkFails = 0;
      gPerfSpeakChunks++;
      const bool offsetReliable =
          (offset > chunkStartOffset && offset <= toSpeak.length());
      if (outSpokenOffset && offsetReliable)
        *outSpokenOffset = offset;
      const size_t spokenChars = offsetReliable ? countUtf8Codepoints(chunk) : 0;
      const size_t remChars =
          (offsetReliable && offset < toSpeak.length())
              ? countUtf8Codepoints(toSpeak.substring(offset))
              : 0;
      if (offsetReliable && remChars > 0 && !cancelRequest) {
        logPartialOutcome(pushedInAttempt, spokenChars, remChars,
                          "retry_remainder");
        ttsRecordRemainderRetry();
        chunkIdx++;
        continue;
      }
      logPartialOutcome(pushedInAttempt, spokenChars, remChars, "advance");
      if (!cancelRequest) {
        chunkIdx++;
        continue;
      }
      break;
    } else {
      consecutiveChunkFails++;
      if (!cancelRequest && consecutiveChunkFails < 3) {
        Serial.printf("[TTS] WARN: chunk skip idx=%d continuing (%d/3)\n",
                      chunkIdx, consecutiveChunkFails);
        chunkIdx++;
        continue;
      }
      if (chunkIdx > 0 && !cancelRequest) {
        addTerminalLog("[TTS] Stopped mid-reply at chunk " +
                       String(chunkIdx + 1));
      }
      break;
    }
  }

  if (turnKeepOpen) {
    // Keep pcmRingPlayerTask playing in background so askLLM() resumes immediately
    KLOG_DEBUG("[TTS] speakText() streamed chunk returned %d\n", anyOk ? 1 : 0);
    return anyOk;
  }

  if (useAsync) {
    producerGuard.release();
    ttsAsyncEndSession();
  } else {
    spkEndSpeech();
    if (syncOwnerClaimed)
      spkReleaseSpeechOwner();
  }
  if (!cancelRequest) {
    audioDrainRxDmaOnly();
    wakeWordSuppressUntil(millis() + 400UL);
  }
  if (currentEmotion == EMOTION_SPEAKING) {
    setEmotion(EMOTION_IDLE);
  }
  KLOG_DEBUG("[TTS] speakText() returned %d\n", anyOk ? 1 : 0);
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
  int provIdx = -1;
  uint32_t pushedSamples = 0;
  void emitOut(int16_t s) {
    spkPushSample(s);
  }
  void push(int16_t s) {
    if (pushedSamples++ == 0 && provIdx >= 0)
      noteTtsFirstSample(provIdx);
    if (asyncDirect) {
      ttsRingPushSample(s);
      return;
    }
    if (!ttsPrebuf || ttsPrebufMax == 0) {
      emitOut(s);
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
    if (asyncDirect || !ttsPrebuf || ttsPrebufMax == 0)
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
                                 bool *outReused, bool useShared = false) {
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
    KLOG_DEBUG("[%s] Free heap before: %u\n", tag, (unsigned)ESP.getFreeHeap());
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

  ActiveTtsTls sess = selectTtsTls(useShared);
  uint32_t idleMs = (sess.lastUsedAt != 0) ? (uint32_t)(millis() - sess.lastUsedAt) : 0UL;
  bool gnaniStale = (strcmp(tag, "TTS/Gnani") == 0) &&
                    sess.lastUsedAt != 0 &&
                    idleMs > KIWI_GNANI_TLS_IDLE_REFRESH_MS;
  if (gnaniStale) {
    Serial.printf("[TTS/Gnani] socket idle %lums, refreshing before request\n",
                  (unsigned long)idleMs);
  }
  // Reuse TTS TLS within a turn or quick follow-up (<= 45s) before server closes idle socket.
  // Gnani only: proactively refresh if idle > KIWI_GNANI_TLS_IDLE_REFRESH_MS (15s).
  bool canReuse = !gnaniStale && psramFound() && sess.host == host &&
                  sess.lastUsedAt != 0 &&
                  idleMs <= KIWI_TLS_REUSE_WINDOW_MS &&
                  sess.client.connected() &&
                  sess.client.available() == 0;
  const char *tlsPath =
      (strcmp(tag, "TTS/Gnani") == 0) ? "gnani_tts" : "other_tts";
  Serial.printf("[TLS] path=%s idle_ms=%lu action=%s\n", tlsPath,
                (unsigned long)idleMs, canReuse ? "reuse" : "refresh");
  if (!canReuse) {
    sess.reset();
    sess.client.setCACert(kiwiRootCasForHost(host.c_str()));
    sess.client.setTimeout(timeoutMs);
    sess.client.setHandshakeTimeout(handshakeSec);
    sess.client.setNoDelay(true);
    uint32_t tlsT0 = millis();
    if (!tlsConnect(sess.client, host, tag)) {
      sess.reset();
      return false;
    }
    if (strcmp(tag, "TTS/FishAudio") == 0) {
      s_lastFishTlsMs = millis() - tlsT0;
      s_lastFishReused = false;
    }
    sess.host = host;
  } else {
    sess.client.setTimeout(timeoutMs);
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
    if (l.startsWith("connection:")) {
      Serial.printf("[%s] hdr %s\n", tag, line.c_str());
      if (l.indexOf("close") >= 0 && l.indexOf("keep-alive") < 0 &&
          outServerClosed) {
        *outServerClosed = true;
      }
    }
  }
  if (!gotBlank) {
    client.stop();
    return false;
  }
  if (logChunked) {
    Serial.printf("[TTS] HTTP %d%s\n", status, hs.chunked ? " (chunked)" : "");
  }
  if (status != 200) {
    if (status >= 300 && status < 400) {
      Serial.printf("[TTS] WARN: unexpected HTTP %d redirect (not treated as audio)\n",
                    status);
    }
    // F43: read full error body (up to 1024B) with bounded 1500ms wait for quota detection
    uint32_t tErr = millis();
    String errBody;
    errBody.reserve(256);
    while ((client.available() || client.connected()) &&
           errBody.length() < 1024 && (uint32_t)(millis() - tErr) < 1500UL) {
      while (client.available() && errBody.length() < 1024) {
        errBody += (char)client.read();
        tErr = millis();
      }
      if (errBody.length() >= 1024 || (!client.connected() && !client.available()))
        break;
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (errBody.length() == 0) {
      Serial.printf("[%s] WARN: empty error body on HTTP %d\n", tag, status);
    } else {
      Serial.printf("[%s] HTTP %d: %s\n", tag, status, errBody.c_str());
    }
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
                            bool aborted, bool serverClosed,
                            bool useShared = false) {
  ActiveTtsTls sess = selectTtsTls(useShared);
  bool conn = sess.client.connected();
  int avail = sess.client.available();
  if (psramFound() && !cancelRequest && !aborted && !serverClosed &&
      hs.finished && (hs.chunked || hs.contentLeft == 0) &&
      conn && avail == 0) {
    sess.host = host;
    sess.lastUsedAt = millis();
  } else {
    Serial.printf("[%s] TLS not kept: serverClosed=%d finished=%d chunked=%d contentLeft=%ld connected=%d available=%d\n",
                  useShared ? "TTS/Gnani" : "TTS/Fish",
                  serverClosed ? 1 : 0,
                  hs.finished ? 1 : 0,
                  hs.chunked ? 1 : 0,
                  (long)hs.contentLeft,
                  conn ? 1 : 0,
                  avail);
    sess.reset();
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
                               bool *outQuotaError = nullptr,
                               bool useShared = false,
                               const char *contentType = "application/json") {
  if (outHttpStatus)
    *outHttpStatus = 0;
  if (outQuotaError)
    *outQuotaError = false;
  String path;
  ActiveTtsTls sess = selectTtsTls(useShared);
  const bool isFishTag = (strcmp(tag, "TTS/FishAudio") == 0);
  int freshAttemptsDone = 0;
  const int maxFreshAttempts = isFishTag ? 2 : 1;
  for (int attempt = 0; attempt < 3 && !cancelRequest; attempt++) {
    bool reused = false;
    if (!prepareTtsConnection(tag, url, key, host, path, net, socketTimeoutMs,
                              handshakeTimeoutSec,
                              (attempt == 0) && useKeepAlive, &reused,
                              useShared)) {
      return false;
    }
    if (!reused) {
      freshAttemptsDone++;
    }
    WiFiClientSecure &client = sess.client;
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
    reqHdr += "Content-Type: ";
    reqHdr += contentType ? contentType : "application/json";
    reqHdr += "\r\n";
    reqHdr += "Content-Length: " + String((unsigned)body.length()) + "\r\n";
    reqHdr += "Connection: " +
              String((psramFound() && useKeepAlive) ? "keep-alive" : "close") +
              "\r\n\r\n";
    if (isFishTag) {
      s_lastFishReqSentAt = millis();
      s_lastFishTtfbMs = 0;
    }
    if (!clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
        !clientWriteAll(client, (const uint8_t *)body.c_str(), body.length())) {
      sess.reset();
      if (!cancelRequest && (reused || (isFishTag && freshAttemptsDone < maxFreshAttempts))) {
        Serial.printf("[%s] WARN: socket write failed (reused=%d, fresh=%d/%d), retrying on fresh TLS\n",
                      tag, reused ? 1 : 0, freshAttemptsDone, maxFreshAttempts);
        continue;
      }
      return false;
    }
    hs = HttpStream();
    serverClosed = false;
    int httpStatus = 0;
    bool quotaErr = false;
    uint32_t hdrWaitMs = reused ? reusedHeaderWaitMs : firstHeaderWaitMs;
    if (!readTtsHttpResponse(tag, client, hs, checkRedirect, !reused || attempt > 0,
                             &serverClosed, hdrWaitMs,
                             &httpStatus, &quotaErr)) {
      sess.reset();
      if (outHttpStatus)
        *outHttpStatus = httpStatus;
      if (outQuotaError)
        *outQuotaError = quotaErr;
      if (quotaErr || httpStatus == 429 ||
          (httpStatus >= 300 && httpStatus < 500)) {
        return false;
      }
      const bool allowFishSecondFresh =
          !isFishTag || (freshAttemptsDone < maxFreshAttempts &&
                         ttsTurnBufferedMs() > 3000UL);
      if (!cancelRequest && httpStatus == 0 &&
          (reused || (isFishTag && freshAttemptsDone < maxFreshAttempts &&
                      allowFishSecondFresh))) {
        if (reused && strcmp(tag, "TTS/Gnani") == 0) {
          Serial.printf("[TTS/Gnani] WARN stale retry during playback ring_ms=%lu\n",
                        (unsigned long)(ttsIsAsyncActive() ? ttsTurnBufferedMs() : 0));
        } else {
          Serial.printf("[%s] WARN: no headers received (reused=%d, fresh=%d/%d, wait=%lums), retrying on fresh TLS\n",
                        tag, reused ? 1 : 0, freshAttemptsDone, maxFreshAttempts,
                        (unsigned long)hdrWaitMs);
        }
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
  uint32_t samplesEmitted = 0;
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
        samplesEmitted++;
      } else {
        float cur = (float)firstCh;
        while (fpos < 1.0f) {
          int16_t out = (int16_t)(prev + (cur - prev) * fpos);
          prebuf.push(out);
          samplesEmitted++;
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
    static constexpr uint32_t kMinChunkSamples = 1600UL; // 100ms @ 16kHz
    if (!cancelRequest && playing) {
      if (samplesEmitted < kMinChunkSamples) {
        Serial.printf("[TTS] WARN: WAV chunk too short (%lu samples < 100ms); treating as failure\n",
                      (unsigned long)samplesEmitted);
      } else {
        if (!prebuf.asyncDirect) {
          prebuf.flushRemaining();
          spkFlush();
        }
        audioPlayed = true;
      }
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
  if (!isTtsProviderHealthy(TTS_IDX_SARVAM)) {
    Serial.println("[TTS/Sarvam] Skipped, cooldown active");
    return 0;
  }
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
    KLOG_DEBUG("[TTS/Fish] TLS mutex busy." "\n");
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
    else if (!cancelRequest && (httpStatus == 0 || httpStatus >= 500))
      markTtsProviderFailure(TTS_IDX_SARVAM, "Sarvam");
    return 0;
  }

  enum ScanState { S_KEY, S_BRACKET, S_OPEN_Q, S_DECODE, S_AFTER_ENTRY, S_DONE };
  ScanState st = S_KEY;
  static const char KEY[] = "\"audios\"";
  int keyPos = 0;
  int b64val = 0, b64bits = 0;
  int audioEntryCount = 0;
  StreamWavPcmDecoder dec(false, 16000);
  dec.prebuf.provIdx = TTS_IDX_SARVAM;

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
      if (millis() - lastUiPump >= 100) {
        serviceUi();
        lastUiPump = millis();
      }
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
        if (c == '"') {
          st = S_DECODE;
          b64val = 0;
          b64bits = 0;
          audioEntryCount++;
        } else if (c == ']') {
          st = S_DONE;
          break;
        } else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
          st = S_KEY;
          keyPos = 0;
        }
      } else if (st == S_DECODE) {
        if (c == '"') {
          // F42-gap: continue scanning for additional entries in Sarvam "audios": [...]
          st = S_AFTER_ENTRY;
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
            st = S_DONE;
            break;
          }
        }
      } else if (st == S_AFTER_ENTRY) {
        if (c == ',') {
          dec.beginNextChunk();
          st = S_OPEN_Q;
        } else if (c == ']') {
          st = S_DONE;
          break;
        } else if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
          Serial.println("[TTS/Sarvam] WARN: unexpected token after audios[] entry");
          st = S_DONE;
          break;
        }
      }
    }
    if (st != S_DONE && millis() - lastUiPump >= 100) {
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
  if (!dec.finishPlayback(net)) {
    if (!cancelRequest && dec.prebuf.pushedSamples == 0)
      markTtsProviderFailure(TTS_IDX_SARVAM, "Sarvam");
    return TTS_NONE;
  }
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
    KLOG_DEBUG("[TTS/Fish] TLS mutex busy." "\n");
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
    else if (!cancelRequest && (httpStatus == 0 || httpStatus >= 500))
      markTtsProviderFailure(TTS_IDX_GEMINI, "Gemini");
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
  dec.prebuf.provIdx = TTS_IDX_GEMINI;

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
      if (millis() - lastUiPump >= 100) {
        serviceUi();
        lastUiPump = millis();
      }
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
          // F42-gap (Gemini): finish Base64 chunk and stay in G_KEY if mimeType follows
          dec.flushTailChunk();
          if (mimeLen == 0) {
            Serial.println("[TTS/Gemini] WARN: mimeType not yet seen before data; defaulting to 24000Hz until seen");
          }
          b64val = 0;
          b64bits = 0;
          mimePos = 0;
          dataPos = 0;
          gst = G_KEY;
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
    if (gst != G_DONE && millis() - lastUiPump >= 100) {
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
  if (!dec.finishPlayback(net)) {
    if (!cancelRequest && dec.prebuf.pushedSamples == 0)
      markTtsProviderFailure(TTS_IDX_GEMINI, "Gemini");
    return TTS_NONE;
  }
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

static bool isCitationBracketContent(const String &inner) {
  if (inner.length() == 0)
    return false;
  bool hasDigit = false;
  for (size_t i = 0; i < inner.length(); i++) {
    char c = inner[i];
    if (c >= '0' && c <= '9') {
      hasDigit = true;
    } else if (c != '-' && c != ',' && c != ' ') {
      return false;
    }
  }
  return hasDigit;
}

static bool isExactGnaniTag(const String &tagLower) {
  return (tagLower == "laugh" || tagLower == "giggle" || tagLower == "sigh" ||
          tagLower == "exhales" || tagLower == "sniffles" ||
          tagLower == "yawns" || tagLower == "coughs" ||
          tagLower == "clears throat" || tagLower == "whispers" ||
          tagLower == "shouting" || tagLower == "excited" ||
          tagLower == "slow" || tagLower == "pauses");
}

static bool isSpecificGnaniEffect(const char *gtag) {
  return (strcmp(gtag, "<excited>") != 0 && strcmp(gtag, "<slow>") != 0);
}

static void pushGnaniRunTag(const char **run, int &runCount, const char *gtag) {
  if (!gtag || gtag[0] == '\0')
    return;
  for (int k = 0; k < runCount; k++) {
    if (strcmp(run[k], gtag) == 0)
      return; // collapse exact duplicates
  }
  if (runCount < 8) {
    run[runCount++] = gtag;
  }
}

static void emitGnaniTagRun(String &out, const char **run, int &runCount) {
  if (runCount <= 0)
    return;
  const char *selected[2] = {nullptr, nullptr};
  int selCount = 0;
  if (runCount <= 2) {
    for (int i = 0; i < runCount; i++)
      selected[selCount++] = run[i];
  } else {
    // Cap at 2 tags at one point; effect tags win over <excited>/<slow>.
    for (int i = 0; i < runCount && selCount < 2; i++) {
      if (isSpecificGnaniEffect(run[i]))
        selected[selCount++] = run[i];
    }
    for (int i = 0; i < runCount && selCount < 2; i++) {
      if (!isSpecificGnaniEffect(run[i]))
        selected[selCount++] = run[i];
    }
  }
  for (int i = 0; i < selCount; i++) {
    if (out.length() > 0 && out[out.length() - 1] != ' ')
      out += ' ';
    out += selected[i];
    out += ' ';
  }
  runCount = 0;
}

static void mapBracketTagToGnani(const String &tag, const char **run,
                                 int &runCount) {
  // HAPPY: normal happy/cheerful/etc. -> none; giggle/chuckle -> <giggle>
  if (tag == "giggle" || tag == "giggles" || tag == "giggling" ||
      tag == "chuckle" || tag == "chuckles" || tag == "chuckling") {
    pushGnaniRunTag(run, runCount, "<giggle>");
  } else if (tag == "happy" || tag == "cheerful" || tag == "joyful" ||
             tag == "glad" || tag == "optimistic") {
    return;
  }
  // PARTY / ECSTATIC -> <excited> then <laugh>
  else if (tag == "party" || tag == "ecstatic") {
    pushGnaniRunTag(run, runCount, "<excited>");
    pushGnaniRunTag(run, runCount, "<laugh>");
  }
  // EXCITED / SURPRISED / PROUD / HEARTS -> <excited>
  else if (tag == "excited" || tag == "delighted" || tag == "enthusiastic" ||
           tag == "energetic" || tag == "pant" || tag == "panting" ||
           tag == "surprised" || tag == "amazed" || tag == "astonished" ||
           tag == "gasp" || tag == "gasps" || tag == "gasping" ||
           tag == "proud" || tag == "confident" || tag == "determined" ||
           tag == "assertive" || tag == "emphasis" ||
           tag == "hearts" || tag == "love" || tag == "lovestruck") {
    pushGnaniRunTag(run, runCount, "<excited>");
  }
  // SAD / BORED / TIRED / ERROR -> <sigh>
  else if (tag == "sad" || tag == "unhappy" || tag == "upset" ||
           tag == "disappointed" || tag == "lonely" || tag == "depressed" ||
           tag == "melancholic" || tag == "heartbroken" ||
           tag == "pessimistic" || tag == "regretful" || tag == "error" ||
           tag == "bored" || tag == "indifferent" || tag == "resigned" ||
           tag == "groaning" || tag == "groan" ||
           tag == "tired" || tag == "exhausted" ||
           tag == "sigh" || tag == "sighs" || tag == "sighing") {
    pushGnaniRunTag(run, runCount, "<sigh>");
  }
  // DEAD -> <sigh> then <slow>
  else if (tag == "dead") {
    pushGnaniRunTag(run, runCount, "<sigh>");
    pushGnaniRunTag(run, runCount, "<slow>");
  }
  // SLEEPING / snoring -> <yawns> then <slow>
  else if (tag == "sleepy" || tag == "snoring" || tag == "snore") {
    pushGnaniRunTag(run, runCount, "<yawns>");
    pushGnaniRunTag(run, runCount, "<slow>");
  }
  // CONFUSED / SUSPICIOUS / PAUSE -> <pauses>
  else if (tag == "confused" || tag == "uncertain" || tag == "puzzled" ||
           tag == "suspicious" || tag == "doubtful" || tag == "jealous" ||
           tag == "envious" || tag == "mysterious" ||
           tag == "pause" || tag == "break" ||
           tag == "long-break" || tag == "long pause") {
    pushGnaniRunTag(run, runCount, "<pauses>");
  }
  // ANGRY -> none; ONLY shouting/scream/screaming -> <shouting>
  else if (tag == "shouting" || tag == "shout" || tag == "scream" ||
           tag == "screaming") {
    pushGnaniRunTag(run, runCount, "<shouting>");
  } else if (tag == "angry" || tag == "frustrated" || tag == "disgusted" ||
             tag == "furious") {
    return;
  }
  // WINK / SMUG / EVIL / CUTE -> <giggle>
  else if (tag == "wink" || tag == "winking" || tag == "smug" ||
           tag == "sarcastic" || tag == "disdainful" || tag == "contemptuous" ||
           tag == "evil" || tag == "cute" || tag == "gentle" ||
           tag == "nostalgic") {
    pushGnaniRunTag(run, runCount, "<giggle>");
  }
  // LAUGHING -> <laugh>
  else if (tag == "laughing" || tag == "laugh" || tag == "laughs" ||
           tag == "laughter" || tag == "hysterical" ||
           tag == "audience laughing" || tag == "background laughter" ||
           tag == "crowd laughing") {
    pushGnaniRunTag(run, runCount, "<laugh>");
  }
  // SCARED / WHISPER / SHY -> <whispers>
  else if (tag == "scared" || tag == "fearful" || tag == "terrified" ||
           tag == "nervous tension" || tag == "whisper" ||
           tag == "whispering" || tag == "whispers" || tag == "soft" ||
           tag == "soft tone" || tag == "breathy" ||
           tag == "shy" || tag == "embarrassed" || tag == "guilty" ||
           tag == "ashamed") {
    pushGnaniRunTag(run, runCount, "<whispers>");
  }
  // CRYING / SHIVER / SNIFFLES -> <sniffles>
  else if (tag == "crying" || tag == "cry" || tag == "sob" ||
           tag == "sobbing" || tag == "crying loudly" ||
           tag == "shiver" || tag == "shivering" || tag == "trembling" ||
           tag == "tremble" || tag == "chattering" ||
           tag == "sniffle" || tag == "sniffles") {
    pushGnaniRunTag(run, runCount, "<sniffles>");
  }
  // NERVOUS / EXHALES -> <exhales>
  else if (tag == "nervous" || tag == "anxious" || tag == "worried" ||
           tag == "hesitant" || tag == "exhale" || tag == "exhales" ||
           tag == "breath out") {
    pushGnaniRunTag(run, runCount, "<exhales>");
  }
  // DIZZY / SLOW -> <slow>
  else if (tag == "dizzy" || tag == "slow" || tag == "slowly") {
    pushGnaniRunTag(run, runCount, "<slow>");
  }
  // COUGH / YAWN / CLEAR THROAT
  else if (tag == "cough" || tag == "coughing") {
    pushGnaniRunTag(run, runCount, "<coughs>");
  } else if (tag == "yawn" || tag == "yawning") {
    pushGnaniRunTag(run, runCount, "<yawns>");
  } else if (tag == "clear throat" || tag == "clears throat" ||
             tag == "clearing throat") {
    pushGnaniRunTag(run, runCount, "<clears throat>");
  }
  // CURIOUS / CALM / COOL / SINGING / CARING -> none (drop tag)
}

String mapFishTagsToGnani(const String &text) {
  String out;
  out.reserve(text.length() + 32);
  const char *run[8];
  int runCount = 0;
  size_t len = text.length();
  for (size_t i = 0; i < len; ) {
    if (text[i] == '[') {
      int close = text.indexOf(']', (int)i + 1);
      if (close > (int)i) {
        String raw = text.substring((int)i + 1, close);
        raw.trim();
        if (isCitationBracketContent(raw)) {
          emitGnaniTagRun(out, run, runCount);
          out += text.substring((int)i, close + 1);
          i = (size_t)close + 1;
          continue;
        }
        String tag = raw;
        tag.toLowerCase();
        mapBracketTagToGnani(tag, run, runCount);
        i = (size_t)close + 1;
        continue;
      }
    } else if (text[i] == '<') {
      int close = text.indexOf('>', (int)i + 1);
      if (close > (int)i) {
        String raw = text.substring((int)i + 1, close);
        raw.trim();
        String tag = raw;
        tag.toLowerCase();
        if (isExactGnaniTag(tag)) {
          static const char *const kGnaniLiterals[13] = {
              "<laugh>", "<giggle>", "<sigh>", "<exhales>", "<sniffles>",
              "<yawns>", "<coughs>", "<clears throat>", "<whispers>",
              "<shouting>", "<excited>", "<slow>", "<pauses>"};
          for (const char *lit : kGnaniLiterals) {
            String litInner = String(lit).substring(1, strlen(lit) - 1);
            if (tag == litInner) {
              pushGnaniRunTag(run, runCount, lit);
              break;
            }
          }
        } else if (tag == "whisper") {
          pushGnaniRunTag(run, runCount, "<whispers>");
        }
        // Any other <...> marker (including closing tags, Fish scoped tags) is stripped.
        i = (size_t)close + 1;
        continue;
      }
    }
    if (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' || text[i] == '\n') {
      if (runCount > 0) {
        i++;
        continue;
      }
      if (out.length() > 0 && out[out.length() - 1] != ' ') {
        out += ' ';
      }
      i++;
      continue;
    }
    emitGnaniTagRun(out, run, runCount);
    out += text[i++];
  }
  emitGnaniTagRun(out, run, runCount);
  out.trim();
  return out;
}

String gnaniTagPreview(const String &rawTagToken) {
  if (rawTagToken.length() == 0)
    return "<none>";
  String mapped = mapFishTagsToGnani(rawTagToken);
  mapped.trim();
  return mapped.length() > 0 ? mapped : String("<none>");
}

int ttsGnani(const String &text) {
  if (gnaniApiKey.length() == 0) {
    Serial.println("[TTS/Gnani] No API key, skipping");
    return TTS_NONE;
  }
  if (!isTtsProviderHealthy(TTS_IDX_GNANI))
    return TTS_NONE;

  String gnaniText = mapFishTagsToGnani(text);
  if (gnaniText.length() == 0)
    return TTS_NONE;

  String host;
  TtsNetGuard net;

  String voice = gnaniVoice.length() ? gnaniVoice : String("Shivani");
  String body = "{\"text\":\"" + jsonEscape(gnaniText) +
                "\",\"voice\":\"" + jsonEscape(voice) +
                "\",\"model\":\"timbre-v3.0\","
                "\"language\":\"hi-en\",\"audio_config\":{"
                "\"container\":\"raw\",\"encoding\":\"linear_pcm\",\"sample_rate\":16000}}";

  KLOG_DEBUG("[TTS/Gnani] model='timbre-v3.0' voice='%s' lang='hi-en' len=%d\n",
             voice.c_str(), (int)text.length());

  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  const bool useShared = isSharedGnaniSttTts();
  if (useShared && s_ttsTlsMux &&
      xSemaphoreTake(s_ttsTlsMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    if (s_ttsTls.client.connected() || s_ttsTls.lastUsedAt != 0) {
      s_ttsTls.reset();
      Serial.println("[TTS/Gnani] Released duplicate TTS TLS; sharing STT socket");
    }
    xSemaphoreGive(s_ttsTlsMux);
  }
  SemaphoreHandle_t tlsMux = useShared ? getSttTlsMux() : s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    KLOG_DEBUG("[TTS/Gnani] TLS mutex busy.\n");
    return TTS_NONE;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  uint32_t gnaniMaxBlk = ESP.getMaxAllocHeap();
  if (gnaniMaxBlk < KIWI_VOICE_MIN_MAXBLK) {
    // Close other-provider idle Gemini TLS first
    if (!isLlmStreamActive() && closeIdleGeminiTls()) {
      Serial.printf("[HEAP] WARN: maxblk=%lu < %lu before Gnani chunk; closed idle Gemini TLS\n",
                    (unsigned long)gnaniMaxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    }
    if (!useShared) {
      uint32_t afterGemMaxBlk = ESP.getMaxAllocHeap();
      if (afterGemMaxBlk < KIWI_VOICE_MIN_MAXBLK) {
        if (closeIdleSttTls()) {
          Serial.printf("[HEAP] WARN: maxblk=%lu < %lu before Gnani chunk; closed idle STT TLS\n",
                        (unsigned long)afterGemMaxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
        }
      }
    }
  }

  struct GnaniTtsGateGuard {
    bool held = false;
    GnaniTtsGateGuard() { held = gnaniGateAcquire("tts", 15000UL); }
    ~GnaniTtsGateGuard() {
      if (held)
        gnaniGateRelease("tts");
    }
  } gnaniGateGuard;

  HttpStream hs;
  bool serverClosed = false;
  int httpStatus = 0;
  bool quotaErr = false;
  uint32_t reqStartMs = millis();
  bool postOk = false;
  static constexpr uint32_t kGnani429BackoffMs[2] = {600UL, 1200UL};
  for (int gTry = 0; gTry < 3 && !cancelRequest; gTry++) {
    httpStatus = 0;
    quotaErr = false;
    serverClosed = false;
    reqStartMs = millis();
    Serial.printf("[TTS/Gnani] req start llm_active=%d ring_ms=%lu attempt=%d\n",
                  isLlmStreamActive() ? 1 : 0,
                  (unsigned long)(ttsIsAsyncActive() ? ttsTurnBufferedMs() : 0),
                  gTry + 1);
    postOk = performTtsHttpPost("TTS/Gnani", String(kGnaniTtsUrl), gnaniApiKey,
                                "X-API-Key-ID: " + gnaniApiKey, body,
                                15000, 6000UL, 1200UL, net, host, hs,
                                serverClosed, false, true, 6,
                                "", &httpStatus, &quotaErr, useShared);
    if (postOk)
      break;
    // Gnani "Only 1 active request" 429 is NOT a quota error: wait and retry same provider.
    if (httpStatus == 429 && !quotaErr && !cancelRequest) {
      bool llmAct = isLlmStreamActive();
      uint32_t ringMs = ttsIsAsyncActive() ? ttsTurnBufferedMs() : 0;
      Serial.printf("[TTS/Gnani] 429 busy llm_active=%d ring_ms=%lu attempt=%d\n",
                    llmAct ? 1 : 0, (unsigned long)ringMs, gTry + 1);
      if (gTry < 2) {
        uint32_t waitStart = millis();
        if (llmAct && ringMs >= 3000UL) {
          while (!cancelRequest && isLlmStreamActive()) {
            uint32_t curRingMs = ttsIsAsyncActive() ? ttsTurnBufferedMs() : 0;
            if (curRingMs < 2500UL ||
                (uint32_t)(millis() - waitStart) >= 5000UL) {
              break;
            }
            waitMs(200UL, []() -> bool { return (bool)cancelRequest; });
          }
        } else {
          waitMs(kGnani429BackoffMs[gTry],
                 []() -> bool { return (bool)cancelRequest; });
        }
        Serial.printf("[TTS/Gnani] 429 wait waited_ms=%lu llm_active=%d ring_ms=%lu\n",
                      (unsigned long)(millis() - waitStart),
                      isLlmStreamActive() ? 1 : 0,
                      (unsigned long)(ttsIsAsyncActive() ? ttsTurnBufferedMs() : 0));
        continue;
      }
      if (ttsIsAsyncActive() && ttsTurnBufferedMs() > 0) {
        Serial.println("[TTS/Gnani] 429 busy after 3 tries with ring audio; skipping fallback");
        return TTS_PARTIAL;
      }
      Serial.println("[TTS/Gnani] 429 busy after 3 tries; allowing fallback for this chunk");
      return TTS_NONE;
    }
    break;
  }
  if (!postOk) {
    if (httpStatus == 401 || httpStatus == 403 || quotaErr) {
      markTtsProviderCooldown(TTS_IDX_GNANI, "Gnani", httpStatus);
    } else if (!cancelRequest && (httpStatus == 0 || httpStatus >= 500)) {
      markTtsProviderFailure(TTS_IDX_GNANI, "Gnani");
    }
    return TTS_NONE;
  }

  uint32_t prevFaceMs = gFaceFrameMs.load();
  gFaceFrameMs = FACE_FRAME_MS_ACTIVE;
  bool playing = false, haveLo = false;
  uint8_t lo = 0;
  uint8_t *rbuf = ttsRbuf;
  uint32_t readStart = millis();
  uint32_t firstByteWaitStart = reqStartMs;
  bool gotAnyByte = false;

  TtsPrebuf prebuf;
  prebuf.asyncDirect = ttsIsAsyncActive();
  prebuf.provIdx = TTS_IDX_GNANI;

  // PSRAM spool: download the entire chunk BEFORE pushing to the ring so HTTP
  // never blocks waiting for ring space while holding the Gnani request open.
  static constexpr size_t kGnaniSpoolPartBytes = 32768U; // 32KB (~1s PCM) per part
  static constexpr size_t kGnaniSpoolMaxParts = 16U;     // 512KB (~16s PCM) max per chunk
  uint8_t *spoolParts[kGnaniSpoolMaxParts] = {};
  size_t spoolLens[kGnaniSpoolMaxParts] = {};
  size_t spoolPartCount = 0;
  size_t spoolTotalBytes = 0;
  bool useSpool = prebuf.asyncDirect && psramFound();

  uint32_t lastUiPump = 0;
  uint32_t gnaniBytesTotal = 0;
  uint32_t gnaniBlockedMs = 0;
  uint32_t gnaniChunkStartAt = millis();
  int16_t gnaniBlock[512];
  size_t gnaniBlockLen = 0;
  while (true) {
    if (cancelRequest)
      break;
    int n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if (!gotAnyByte && (millis() - firstByteWaitStart) > 6000UL) {
        Serial.println("[TTS/Gnani] First byte timeout (>6s), falling back");
        break;
      }
      if (millis() - readStart > 15000)
        break;
      if (millis() - lastUiPump >= 100) {
        serviceUi();
        lastUiPump = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    gotAnyByte = true;
    gnaniBytesTotal += (uint32_t)n;
    readStart = millis();
    lastProgressAt = readStart;
    if (useSpool) {
      size_t off = 0;
      while (off < (size_t)n) {
        if (spoolPartCount == 0 ||
            spoolLens[spoolPartCount - 1] >= kGnaniSpoolPartBytes) {
          if (spoolPartCount >= kGnaniSpoolMaxParts) {
            break;
          }
          uint8_t *part = (uint8_t *)kiwiPsramAllocStrict(kGnaniSpoolPartBytes,
                                                          "gnani_spool");
          if (!part) {
            useSpool = false;
            break;
          }
          spoolParts[spoolPartCount] = part;
          spoolLens[spoolPartCount] = 0;
          spoolPartCount++;
        }
        size_t curIdx = spoolPartCount - 1;
        size_t space = kGnaniSpoolPartBytes - spoolLens[curIdx];
        size_t take = (size_t)n - off;
        if (take > space)
          take = space;
        memcpy(spoolParts[curIdx] + spoolLens[curIdx], rbuf + off, take);
        spoolLens[curIdx] += take;
        spoolTotalBytes += take;
        off += take;
      }
      if (!playing && spoolTotalBytes >= 2) {
        playing = true;
        uint32_t ttfb = (uint32_t)(readStart - reqStartMs);
        uint32_t eosMs = (s_endOfSpeechAt != 0)
                             ? (uint32_t)(readStart - s_endOfSpeechAt)
                             : 0;
        if (gPerfSpeakFirstAudioMs == 0 && eosMs > 0) {
          gPerfSpeakFirstAudioMs = eosMs;
        }
        Serial.printf("[TTS/Gnani] first_audio=%lums eos_to_audio=%lums\n",
                      (unsigned long)ttfb, (unsigned long)eosMs);
      }
    }
    if (!useSpool) {
      for (int i = 0; i < n; i++) {
        if (!haveLo) {
          lo = rbuf[i];
          haveLo = true;
        } else {
          int16_t s = (int16_t)(lo | (rbuf[i] << 8));
          haveLo = false;
          if (prebuf.asyncDirect) {
            gnaniBlock[gnaniBlockLen++] = s;
            if (gnaniBlockLen >= 512) {
              if (prebuf.pushedSamples == 0 && prebuf.provIdx >= 0)
                noteTtsFirstSample(prebuf.provIdx);
              prebuf.pushedSamples += (uint32_t)gnaniBlockLen;
              ttsRingPushBlock(gnaniBlock, gnaniBlockLen, &gnaniBlockedMs);
              gnaniBlockLen = 0;
            }
          } else {
            prebuf.push(s);
          }
          if (!playing) {
            playing = true;
            uint32_t ttfb = (uint32_t)(readStart - reqStartMs);
            uint32_t eosMs = (s_endOfSpeechAt != 0)
                                 ? (uint32_t)(readStart - s_endOfSpeechAt)
                                 : 0;
            if (gPerfSpeakFirstAudioMs == 0 && eosMs > 0) {
              gPerfSpeakFirstAudioMs = eosMs;
            }
            Serial.printf("[TTS/Gnani] first_audio=%lums eos_to_audio=%lums\n",
                          (unsigned long)ttfb, (unsigned long)eosMs);
          }
        }
      }
    }
    if (millis() - lastUiPump >= 100) {
      serviceUi();
      lastUiPump = millis();
    }
    readStart = millis();
    taskYIELD();
  }

  // Close HTTP and release Gnani gate IMMEDIATELY before pushing spooled PCM to ring.
  finishTtsTlsUse(host, hs, false, serverClosed, useShared);
  if (gnaniGateGuard.held) {
    gnaniGateRelease("tts");
    gnaniGateGuard.held = false;
  }

  if (spoolPartCount > 0) {
    Serial.printf("[TTS] chunk spooled bytes=%lu spool_parts=%u\n",
                  (unsigned long)spoolTotalBytes, (unsigned)spoolPartCount);
    for (size_t p = 0; p < spoolPartCount; p++) {
      const uint8_t *pData = spoolParts[p];
      size_t pLen = spoolLens[p];
      for (size_t i = 0; i < pLen && !cancelRequest; i++) {
        if (!haveLo) {
          lo = pData[i];
          haveLo = true;
        } else {
          int16_t s = (int16_t)(lo | (pData[i] << 8));
          haveLo = false;
          gnaniBlock[gnaniBlockLen++] = s;
          if (gnaniBlockLen >= 512) {
            if (prebuf.pushedSamples == 0 && prebuf.provIdx >= 0)
              noteTtsFirstSample(prebuf.provIdx);
            prebuf.pushedSamples += (uint32_t)gnaniBlockLen;
            ttsRingPushBlock(gnaniBlock, gnaniBlockLen, &gnaniBlockedMs);
            gnaniBlockLen = 0;
          }
        }
      }
      kiwiPsramFree(spoolParts[p]);
      spoolParts[p] = nullptr;
    }
  }
  if (prebuf.asyncDirect && gnaniBlockLen > 0) {
    if (prebuf.pushedSamples == 0 && prebuf.provIdx >= 0)
      noteTtsFirstSample(prebuf.provIdx);
    prebuf.pushedSamples += (uint32_t)gnaniBlockLen;
    ttsRingPushBlock(gnaniBlock, gnaniBlockLen, &gnaniBlockedMs);
    gnaniBlockLen = 0;
  }
  uint32_t elapsedMs = (uint32_t)(millis() - gnaniChunkStartAt);
  uint32_t netMs =
      (elapsedMs > gnaniBlockedMs) ? (elapsedMs - gnaniBlockedMs) : elapsedMs;
  uint32_t bps = (netMs > 0)
                     ? (uint32_t)(((uint64_t)gnaniBytesTotal * 1000ULL) / netMs)
                     : 0;
  Serial.printf("[TTS/Gnani] chunk bytes=%lu rate_Bps=%lu blocked_ms=%lu\n",
                (unsigned long)gnaniBytesTotal, (unsigned long)bps,
                (unsigned long)gnaniBlockedMs);
  bool streamComplete = hs.finished || serverClosed;
  TtsPlayResult res = TTS_NONE;
  if (!cancelRequest && playing && gnaniBytesTotal >= 3200UL) {
    if (!prebuf.asyncDirect) {
      prebuf.flushRemaining();
      res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
      spkFlush();
    } else {
      res = streamComplete ? TTS_COMPLETE : TTS_PARTIAL;
    }
  } else if (!cancelRequest && prebuf.pushedSamples == 0) {
    markTtsProviderFailure(TTS_IDX_GNANI, "Gnani");
  }
  if (!prebuf.asyncDirect) {
    spkEndSpeech();
    gFaceFrameMs = prevFaceMs;
  }
  net.leave();
  return res;
}

int ttsFishAudio(const String &text, uint32_t maxPlayMs, Emotion playEmotion) {
  if (!isTtsProviderHealthy(TTS_IDX_FISH))
    return 0;
  String host, path;
  TtsNetGuard net;

  String refId = normalizeFishRefId(fishVoice);
  String body = "{\"text\":\"" + jsonEscape(text) +
                "\",\"format\":\"pcm\",\"sample_rate\":16000,\"latency\":\"low\"";
  if (refId.length() > 0) {
    body += ",\"reference_id\":\"" + jsonEscape(refId) + "\"";
  }
  body += "}";

  // Fish Audio: inline [tag] cues carry emotion; numeric prosody hook is a no-op
  (void)ttsGetCurrentProsody();
  KLOG_DEBUG("[TTS/Fish] model='%s' ref='%s' len=%d\n",
                fishModel.c_str(), refId.length() ? refId.c_str() : "(default)",
                (int)text.length());
  if (currentLogLevel >= LOG_LEVEL_DEBUG) {
    Serial.printf("[TTS/Fish] payload len=%u\n", (unsigned)text.length());
  }

  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    KLOG_DEBUG("[TTS/Fish] TLS mutex busy." "\n");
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
  uint32_t fishFree = ESP.getFreeHeap();
  uint32_t fishMaxBlk = ESP.getMaxAllocHeap();
  Serial.printf("[HEAP] Before Fish chunk: free=%lu maxblk=%lu ratio=%lu%%\n",
                (unsigned long)fishFree, (unsigned long)fishMaxBlk,
                (unsigned long)(fishFree > 0 ? (fishMaxBlk * 100UL) / fishFree : 0));
  // Only close idle Gemini after the LLM stream is complete (never mid-stream).
  if (fishMaxBlk < KIWI_VOICE_MIN_MAXBLK) {
    if (closeIdleSttTls()) {
      Serial.printf("[HEAP] WARN: maxblk=%lu < %lu before Fish chunk; closed idle STT TLS\n",
                    (unsigned long)fishMaxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    }
    if (!isLlmStreamActive()) {
      static bool s_fishFragLogged = false;
      bool closedNow = closeIdleGeminiTls();
      if (closedNow) {
        Serial.printf("[HEAP] WARN: maxblk=%lu < %lu before Fish chunk; closing idle Gemini TLS\n",
                      (unsigned long)fishMaxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
        s_fishFragLogged = false;
      } else if (!s_fishFragLogged && ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
        s_fishFragLogged = true;
        Serial.println("[HEAP] Gemini TLS already closed; fragmentation");
      }
    }
  }
  // Keep-alive enabled so pre-warmed Fish TLS can be reused (2s fast-failover if stale).
  bool postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                   "Authorization: Bearer " + fishKey, body,
                                   15000, 6000UL, 2000UL, net, host, hs,
                                   serverClosed, false, (maxPlayMs == 0), 6,
                                   extraHdr, &httpStatus, &quotaErr);
  // F41: long 10m cooldown only on quota errors; transient 429 does not blackhole Fish for 10m
  if (quotaErr) {
    markTtsProviderCooldown(TTS_IDX_FISH, "Fish Audio", httpStatus);
    return 0;
  }
  if (!postOk && httpStatus == 429 && !cancelRequest) {
    Serial.println("[TTS/Fish] WARN: transient HTTP 429 rate limit; retrying once after 350ms");
    vTaskDelay(pdMS_TO_TICKS(350));
    hs = HttpStream();
    serverClosed = false;
    postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                "Authorization: Bearer " + fishKey, body,
                                15000, 6000UL, 2000UL, net, host, hs,
                                serverClosed, false, (maxPlayMs == 0), 6,
                                extraHdr, &httpStatus, &quotaErr);
    if (quotaErr) {
      markTtsProviderCooldown(TTS_IDX_FISH, "Fish Audio", httpStatus);
      return 0;
    }
    if (!postOk && httpStatus == 429) {
      Serial.println("[TTS/Fish] WARN: transient HTTP 429 after retry (no 10m cooldown)");
      return 0;
    }
  }
  if (!postOk && httpStatus == 404) {
    markDeadFishModel(activeModel);
  }
  // F41: retry fallback model only on 404 or 5xx (never on 400/401/403)
  if (!postOk && !cancelRequest && (httpStatus == 404 || httpStatus >= 500) &&
      activeModel != "s3-pro-free" && !isDeadFishModel("s3-pro-free")) {
    Serial.printf(
        "[TTS/Fish] model '%s' failed, retrying with 's3-pro-free' (ref='%s')\n",
        activeModel.c_str(), refId.length() ? refId.c_str() : "(default)");
    addTerminalLog("[TTS/Fish] " + activeModel + " failed -> retrying s3-pro-free");
    hs = HttpStream();
    serverClosed = false;
    postOk = performTtsHttpPost("TTS/FishAudio", fishEndpoint, fishKey,
                                "Authorization: Bearer " + fishKey, body,
                                15000, 6000UL, 2000UL, net, host, hs,
                                serverClosed, false, (maxPlayMs == 0), 6,
                                "model: s3-pro-free\r\n", &httpStatus, &quotaErr);
    // F41-gap: long 10m cooldown ONLY on quota errors (model retry path too)
    if (quotaErr) {
      markTtsProviderCooldown(TTS_IDX_FISH, "Fish Audio", httpStatus);
      return 0;
    }
    if (!postOk && httpStatus == 429) {
      Serial.println("[TTS/Fish] WARN: transient HTTP 429 after model retry (no 10m cooldown)");
      return 0;
    }
    if (!postOk && httpStatus == 404) {
      markDeadFishModel("s3-pro-free");
    }
  }
  if (!postOk) {
    if (!cancelRequest && httpStatus == 0) {
      markTtsProviderFailure(TTS_IDX_FISH, "Fish");
    }
    return 0;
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
  prebuf.provIdx = TTS_IDX_FISH;

  uint32_t lastUiPump = 0;
  uint32_t fishBytesTotal = 0;
  uint32_t fishChunkStartAt = millis();
  uint32_t ringMsAtChunkStart = ttsTurnBufferedMs();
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
      if (millis() - lastUiPump >= 100) {
        serviceUi();
        lastUiPump = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    fishBytesTotal += (uint32_t)n;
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
            if (gPerfSpeakFirstAudioMs == 0 && eosMs > 0) {
              gPerfSpeakFirstAudioMs = eosMs;
            }
            KLOG_DEBUG(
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
    if (millis() - lastUiPump >= 100) {
      serviceUi();
      lastUiPump = millis();
    }
    readStart = millis(); // refresh after any ring-full block
    taskYIELD();
  }
  finishTtsTlsUse(host, hs, hitMaxPlay, serverClosed || (maxPlayMs > 0));
  uint32_t fishElapsedMs = (uint32_t)(millis() - fishChunkStartAt);
  uint32_t fishBps = (fishElapsedMs > 0)
                         ? (uint32_t)(((uint64_t)fishBytesTotal * 1000ULL) / fishElapsedMs)
                         : 0;
  Serial.printf("[TTS/Fish] chunk ring_ms_at_chunk_start=%lu bytes=%lu rate_Bps=%lu\n",
                (unsigned long)ringMsAtChunkStart,
                (unsigned long)fishBytesTotal,
                (unsigned long)fishBps);
  bool streamComplete = hs.finished || serverClosed || hitMaxPlay;
  TtsPlayResult res = TTS_NONE;
  if (!cancelRequest && playing && fishBytesTotal >= 3200UL) {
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
  } else if (!cancelRequest && prebuf.pushedSamples == 0) {
    markTtsProviderFailure(TTS_IDX_FISH, "Fish");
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
    KLOG_DEBUG("[TTS/Fish] TLS mutex busy." "\n");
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
    else if (!cancelRequest && (httpStatus == 0 || httpStatus >= 500))
      markTtsProviderFailure(TTS_IDX_OPENROUTER, "OpenRouter");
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
  prebuf.provIdx = TTS_IDX_OPENROUTER;

  // Streaming 44.1 kHz -> SAMPLE_RATE (16 kHz) anti-aliased downsampler:
  // 2nd-order Butterworth LPF at fc=7kHz, fs=44.1kHz + linear interpolation.
  static constexpr float kB0 = 0.1435f;
  static constexpr float kB1 = 0.2870f;
  static constexpr float kB2 = 0.1435f;
  static constexpr float kA1 = -0.6807f;
  static constexpr float kA2 = 0.2547f;
  static constexpr float kResampStep = 44100.0f / (float)SAMPLE_RATE;
  Serial.println("[TTS/OpenRouter] WARN: assuming 44100Hz raw PCM rate (no rate header in stream)");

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
      if (millis() - lastUiPump >= 100) {
        serviceUi();
        lastUiPump = millis();
      }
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

    if (millis() - lastUiPump >= 100) {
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
  } else if (!cancelRequest && prebuf.pushedSamples == 0) {
    markTtsProviderFailure(TTS_IDX_OPENROUTER, "OpenRouter");
  }
  if (!prebuf.asyncDirect) {
    spkEndSpeech();
    gFaceFrameMs = prevFaceMs;
  }
  net.leave();
  return res;
}

struct TtsPrewarmTarget {
  const char *name = nullptr;
  const char *url = nullptr;
  const String *key = nullptr;
  TtsProvIdx idx = TTS_IDX_FISH;
};

static bool resolvePrewarmTtsTarget(TtsPrewarmTarget &out) {
  if (isFishProvider()) {
    out.name = "fish";
    out.url = fishEndpoint.c_str();
    out.key = &fishKey;
    out.idx = TTS_IDX_FISH;
    return true;
  }
  if (isGnaniProvider()) {
    out.name = "gnani";
    out.url = kGnaniTtsUrl;
    out.key = &gnaniApiKey;
    out.idx = TTS_IDX_GNANI;
    return true;
  }
  if (isAzureProvider()) {
    static String s_azurePrewarmUrl;
    s_azurePrewarmUrl = azureBuildEndpointUrl(azureRegion);
    out.name = "azure";
    out.url = s_azurePrewarmUrl.c_str();
    out.key = &azureApiKey;
    out.idx = TTS_IDX_AZURE;
    return true;
  }
  return false;
}

static bool isTtsTlsFreshForHostLocked(const String &host) {
  const uint32_t maxAgeMs = isGnaniProvider() ? KIWI_GNANI_PREWARM_FRESH_MS
                                              : KIWI_TLS_REUSE_WINDOW_MS;
  return (host.length() > 0 && s_ttsTls.host == host &&
          s_ttsTls.lastUsedAt != 0 &&
          (uint32_t)(millis() - s_ttsTls.lastUsedAt) < maxAgeMs &&
          s_ttsTls.client.connected() &&
          s_ttsTls.client.available() == 0);
}

static const char *prewarmLogTagForProvider(const char *name) {
  if (strcmp(name, "gnani") == 0)
    return "TTS/Gnani";
  if (strcmp(name, "azure") == 0)
    return "TTS/Azure";
  return "TTS/Fish";
}

static void prewarmSelectedTtsTlsTask(void *arg) {
  (void)arg;
  TtsPrewarmTarget target;
  if (!isSleepLightActive() && !powerIsHardwareSleeping() &&
      WiFi.status() == WL_CONNECTED && resolvePrewarmTtsTarget(target) &&
      target.key && target.key->length() > 0 &&
      isTtsProviderHealthy(target.idx)) {
    const bool isBusy = busyProcessing || isSpeechPlaying() ||
                        ttsIsAsyncActive() || isLlmStreamActive() ||
                        s_ttsActiveUse.load(std::memory_order_acquire) != 0;
    const char *tag = prewarmLogTagForProvider(target.name);
    uint32_t freeHeap = ESP.getFreeHeap();
    uint32_t maxBlk = ESP.getMaxAllocHeap();
    uint32_t freePsram = psramFound() ? ESP.getFreePsram() : 0;
    // Unified voice policy: free >= 26000 && maxblk >= KIWI_VOICE_MIN_MAXBLK; PSRAM keeps 80KB headroom check.
    bool lowMem = (freeHeap < 26000UL) ||
                  (maxBlk < KIWI_VOICE_MIN_MAXBLK) ||
                  (psramFound() && freePsram < 80000);
    if (isBusy) {
      Serial.println("[PREWARM] skip leg=tts reason=busy");
    } else if (lowMem) {
      Serial.println("[PREWARM] skip leg=tts reason=heap");
    } else {
      String host, path;
      if (parseUrl(String(target.url), host, path) && host.length() > 0) {
        if (!s_ttsTlsMux)
          initTtsTlsMutex();
        if (s_ttsTlsMux && xSemaphoreTake(s_ttsTlsMux, 0) == pdTRUE) {
          TtsPrewarmTarget nowTarget;
          String nowHost, nowPath;
          bool stillSelected =
              !isSleepLightActive() && !powerIsHardwareSleeping() &&
              resolvePrewarmTtsTarget(nowTarget) &&
              strcmp(nowTarget.name, target.name) == 0 &&
              parseUrl(String(nowTarget.url), nowHost, nowPath) &&
              nowHost == host;
          bool alreadyFresh = isTtsTlsFreshForHostLocked(host);
          if (stillSelected &&
              s_ttsActiveUse.load(std::memory_order_acquire) == 0 &&
              !alreadyFresh) {
            Serial.printf("[PREWARM] leg=tts phase=start free=%lu maxblk=%lu\n",
                          (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)ESP.getMaxAllocHeap());
            bool wasConnected = s_ttsTls.client.connected() || (s_ttsTls.lastUsedAt != 0);
            bool hostChanged = (s_ttsTls.host.length() > 0 && s_ttsTls.host != host);
            const uint32_t staleAgeMs = (strcmp(target.name, "gnani") == 0)
                                            ? KIWI_GNANI_PREWARM_FRESH_MS
                                            : KIWI_TLS_REUSE_WINDOW_MS;
            bool socketStale = (s_ttsTls.lastUsedAt == 0) ||
                               ((uint32_t)(millis() - s_ttsTls.lastUsedAt) >= staleAgeMs);
            uint32_t hb = ESP.getFreeHeap();
            uint32_t mb = ESP.getMaxAllocHeap();
            ensureDns(host);
            s_ttsTls.reset();
            if (wasConnected && socketStale && !hostChanged) {
              Serial.printf("[%s] Pre-warm refreshed stale socket\n", tag);
            }
            s_ttsTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
            s_ttsTls.client.setTimeout(15000);
            s_ttsTls.client.setHandshakeTimeout(8);
            s_ttsTls.client.setNoDelay(true);
            uint32_t t0 = millis();
            if (s_ttsTls.client.connect(host.c_str(), 443)) {
              uint32_t ms = millis() - t0;
              TtsPrewarmTarget postTarget;
              String postHost, postPath;
              bool postStillSelected =
                  !isSleepLightActive() && !powerIsHardwareSleeping() &&
                  resolvePrewarmTtsTarget(postTarget) &&
                  strcmp(postTarget.name, target.name) == 0 &&
                  parseUrl(String(postTarget.url), postHost, postPath) &&
                  postHost == host;
              if (postStillSelected) {
                s_ttsTls.host = host;
                s_ttsTls.lastUsedAt = millis();
                Serial.printf(
                    "[%s] Pre-warm TLS ok in %lums (heap %u->%u maxblk %u->%u)\n",
                    tag, (unsigned long)ms, (unsigned)hb, (unsigned)ESP.getFreeHeap(),
                    (unsigned)mb, (unsigned)ESP.getMaxAllocHeap());
              } else {
                s_ttsTls.reset();
              }
            } else {
              s_ttsTls.reset();
              Serial.printf("[%s] Pre-warm TLS failed (non-fatal)\n", tag);
            }
            Serial.printf("[PREWARM] leg=tts phase=done free=%lu maxblk=%lu\n",
                          (unsigned long)ESP.getFreeHeap(),
                          (unsigned long)ESP.getMaxAllocHeap());
          }
          xSemaphoreGive(s_ttsTlsMux);
        }
      }
    }
  }
  s_ttsPrewarmInFlight.store(false, std::memory_order_release);
  {
    static bool s_ttsPrewarmStackLogged = false;
    if (!s_ttsPrewarmStackLogged) {
      s_ttsPrewarmStackLogged = true;
      Serial.printf("[STACK] tts_prewarm free=%u of 6144\n",
                    (unsigned)(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
    }
  }
  vTaskDelete(nullptr);
}

void prewarmSelectedTtsTlsAsync() {
  if (isSleepLightActive() || powerIsHardwareSleeping())
    return;
  if (isGnaniRealtimeProvider()) {
    gnaniRtPrewarmAsync();
    return;
  }
  gnaniRtCloseIdle();
  if (isSharedGnaniSttTts()) {
    prewarmSttTlsAsync();
    return;
  }
  TtsPrewarmTarget target;
  if (!resolvePrewarmTtsTarget(target))
    return;
  if (!target.key || target.key->length() == 0)
    return;
  const char *tag = prewarmLogTagForProvider(target.name);
  if (!isTtsProviderHealthy(target.idx)) {
    KLOG_DEBUG("[%s] Pre-warm skipped (cooldown)\n", tag);
    return;
  }
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (s_ttsActiveUse.load(std::memory_order_acquire) > 0) {
    KLOG_DEBUG("[%s] Pre-warm skipped (activeUse>0)\n", tag);
    return;
  }
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  if (maxBlk < KIWI_VOICE_MIN_MAXBLK) {
    Serial.printf("[%s] Pre-warm skipped (maxblk=%lu < %lu free=%lu)\n",
                  tag, (unsigned long)maxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK,
                  (unsigned long)ESP.getFreeHeap());
    return;
  }
  String host, path;
  if (!parseUrl(String(target.url), host, path) || host.length() == 0)
    return;
  if (isSelectedTtsTlsWarm())
    return;
  bool expected = false;
  if (!s_ttsPrewarmInFlight.compare_exchange_strong(expected, true,
                                                    std::memory_order_acq_rel)) {
    KLOG_DEBUG("[%s] Pre-warm skipped (already in flight)\n", tag);
    return;
  }
  Serial.printf("[TTS] Pre-warm selected provider=%s host=%s\n",
                target.name, host.c_str());
  if (xTaskCreatePinnedToCore(prewarmSelectedTtsTlsTask, "tts_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_ttsPrewarmInFlight.store(false, std::memory_order_release);
  }
}

void prewarmFishTlsAsync() {
  prewarmSelectedTtsTlsAsync();
}

bool isSelectedTtsTlsWarm() {
  if (isGnaniRealtimeProvider())
    return gnaniRtIsWarm();
  if (isSharedGnaniSttTts())
    return isSttTlsWarm();
  TtsPrewarmTarget target;
  if (!resolvePrewarmTtsTarget(target))
    return false;
  String host, path;
  if (!parseUrl(String(target.url), host, path) || host.length() == 0)
    return false;
  if (!s_ttsTlsMux || xSemaphoreTake(s_ttsTlsMux, 0) != pdTRUE)
    return false;
  bool warm = isTtsTlsFreshForHostLocked(host);
  xSemaphoreGive(s_ttsTlsMux);
  return warm;
}

bool isFishTlsWarm() {
  return isSelectedTtsTlsWarm();
}

bool isTtsPrewarmInFlight() {
  return s_ttsPrewarmInFlight.load(std::memory_order_acquire) ||
         gnaniRtIsPrewarmInFlight();
}

void closeIdleTtsTls() {
  gnaniRtCloseIdle();
  if (s_ttsActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (s_ttsTlsMux && xSemaphoreTake(s_ttsTlsMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    if (s_ttsTls.lastUsedAt != 0 &&
        (uint32_t)(millis() - s_ttsTls.lastUsedAt) < 10000UL) {
      xSemaphoreGive(s_ttsTlsMux);
      return;
    }
    if (s_ttsTls.client.connected() || s_ttsTls.lastUsedAt != 0) {
      s_ttsTls.reset();
      Serial.printf("[HEAP] Closed idle TTS TLS (free=%lu maxblk=%lu)\n",
                    (unsigned long)ESP.getFreeHeap(),
                    (unsigned long)ESP.getMaxAllocHeap());
    }
    xSemaphoreGive(s_ttsTlsMux);
  }
}

void closeIdleFishTls() {
  closeIdleTtsTls();
}

void closeTtsTlsIfLowHeap() {
  gnaniRtCloseIfLowHeap();
  uint32_t freeH = ESP.getFreeHeap();
  uint32_t maxB = ESP.getMaxAllocHeap();
  if (freeH >= KIWI_KEEP_WARM_MIN_FREE && maxB >= KIWI_VOICE_MIN_MAXBLK)
    return;
  if (s_ttsActiveUse.load(std::memory_order_acquire) > 0)
    return;
  if (s_ttsTlsMux && xSemaphoreTake(s_ttsTlsMux, pdMS_TO_TICKS(50)) == pdTRUE) {
    if (s_ttsTls.client.connected() || s_ttsTls.lastUsedAt != 0) {
      s_ttsTls.reset();
      Serial.printf("[HEAP] Closed idle TTS TLS (free=%lu < %lu or maxblk=%lu < %lu)\n",
                    (unsigned long)freeH, (unsigned long)KIWI_KEEP_WARM_MIN_FREE,
                    (unsigned long)maxB, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    }
    xSemaphoreGive(s_ttsTlsMux);
  }
}

void closeFishTlsIfLowHeap() {
  closeTtsTlsIfLowHeap();
}

// ============================================================
// Azure TTS Shared-Socket & Health Hooks (used by AiTtsAzure.cpp)
// ============================================================
bool ttsAzureIsHealthy() {
  return isTtsProviderHealthy(TTS_IDX_AZURE);
}

void ttsAzureMarkFailure() {
  markTtsProviderFailure(TTS_IDX_AZURE, "Azure");
}

void ttsAzureMarkCooldown(int httpStatus, uint32_t customCooldownMs) {
  s_ttsConsecFails[TTS_IDX_AZURE] = 0;
  uint32_t until = millis() + customCooldownMs;
  s_ttsCooldownUntil[TTS_IDX_AZURE] = (until == 0) ? 1 : until;
  Serial.printf("[TTS] Azure paused %lus (HTTP %d)\n",
                (unsigned long)(customCooldownMs / 1000UL), httpStatus);
  addTerminalLog("[TTS/Azure] Paused " + String(customCooldownMs / 1000UL) +
                 "s (HTTP " + String(httpStatus) + ")");
}

void ttsAzureNoteFirstSample() {
  noteTtsFirstSample(TTS_IDX_AZURE);
}

int ttsAzureStreamPost(const String &url, const String &ssml,
                       const String &apiKey, uint32_t reqStartMs,
                       int *outHttpStatus, bool *outQuotaError,
                       size_t *outBytesTotal, uint32_t *outFirstAudioMs,
                       uint32_t *outBlockedMs, uint32_t *outConnectMs,
                       bool *outReused) {
  if (outHttpStatus) *outHttpStatus = 0;
  if (outQuotaError) *outQuotaError = false;
  if (outBytesTotal) *outBytesTotal = 0;
  if (outFirstAudioMs) *outFirstAudioMs = 0;
  if (outBlockedMs) *outBlockedMs = 0;
  if (outConnectMs) *outConnectMs = 0;
  if (outReused) *outReused = false;

  s_ttsActiveUse.fetch_add(1, std::memory_order_acq_rel);
  struct TtsUseGuard {
    ~TtsUseGuard() { s_ttsActiveUse.fetch_sub(1, std::memory_order_acq_rel); }
  } ttsUseGuard;
  SemaphoreHandle_t tlsMux = s_ttsTlsMux;
  bool tlsLocked = (tlsMux && xSemaphoreTake(tlsMux, pdMS_TO_TICKS(10000)) == pdTRUE);
  if (tlsMux && !tlsLocked) {
    return TTS_NONE;
  }
  struct TtsMuxGuard {
    SemaphoreHandle_t m;
    bool locked;
    ~TtsMuxGuard() {
      if (locked && m)
        xSemaphoreGive(m);
    }
  } tlsMuxGuard{tlsMux, tlsLocked};

  TtsNetGuard net;
  String host;
  HttpStream hs;
  bool serverClosed = false;
  String authHdr = "Ocp-Apim-Subscription-Key: " + apiKey;
  String extraHdr = "X-Microsoft-OutputFormat: raw-16khz-16bit-mono-pcm\r\n"
                    "User-Agent: KiwiRobot/1.0\r\n";

  uint32_t connT0 = millis();
  if (!performTtsHttpPost("TTS/Azure", url, apiKey, authHdr, ssml,
                          15000, 15000, 5000, net, host, hs, serverClosed,
                          true, true, 8, extraHdr, outHttpStatus,
                          outQuotaError, false, "application/ssml+xml")) {
    net.leave();
    return TTS_NONE;
  }
  if (outConnectMs) {
    *outConnectMs = (uint32_t)(millis() - connT0);
  }
  if (outReused) {
    *outReused = (*outConnectMs < 150UL);
  }

  uint32_t prevFaceMs = gFaceFrameMs.load();
  TtsPrebuf prebuf;
  prebuf.provIdx = TTS_IDX_AZURE;
  prebuf.asyncDirect = ttsIsAsyncActive();
  if (!prebuf.asyncDirect) {
    spkBeginSpeech();
    gFaceFrameMs = 33;
  }

  uint8_t *rbuf = ttsRbuf;
  if (!rbuf || ttsRbufMax == 0) {
    finishTtsTlsUse(host, hs, true, serverClosed, false);
    if (!prebuf.asyncDirect) {
      spkEndSpeech();
      gFaceFrameMs = prevFaceMs;
    }
    net.leave();
    return TTS_NONE;
  }

  bool playing = false;
  bool haveLo = false;
  uint8_t lo = 0;
  int16_t pcmBlock[512];
  size_t pcmLen = 0;
  size_t bytesTotal = 0;
  uint32_t blockedMs = 0;
  uint32_t readStart = millis();
  uint32_t lastUiPump = readStart;

  while (!cancelRequest) {
    int n = httpReadBlock(hs, rbuf, ttsRbufMax);
    if (n < 0)
      break;
    if (n == 0) {
      if ((uint32_t)(millis() - readStart) > 15000UL)
        break;
      if ((uint32_t)(millis() - lastUiPump) >= 100UL) {
        serviceUi();
        lastUiPump = millis();
      }
      vTaskDelay(pdMS_TO_TICKS(1));
      continue;
    }
    readStart = millis();
    lastProgressAt = readStart;
    bytesTotal += (size_t)n;
    if (!playing) {
      playing = true;
      if (outFirstAudioMs) {
        *outFirstAudioMs = (uint32_t)(millis() - reqStartMs);
      }
      if (!ttsIsTurnStreamOpen() &&
          (currentEmotion == EMOTION_IDLE || currentEmotion == EMOTION_THINKING)) {
        setEmotion(EMOTION_SPEAKING);
      }
    }
    for (int i = 0; i < n; i++) {
      if (!haveLo) {
        lo = rbuf[i];
        haveLo = true;
      } else {
        int16_t s = (int16_t)(lo | (rbuf[i] << 8));
        haveLo = false;
        if (prebuf.asyncDirect) {
          pcmBlock[pcmLen++] = s;
          if (pcmLen >= 512) {
            if (prebuf.pushedSamples == 0)
              noteTtsFirstSample(TTS_IDX_AZURE);
            prebuf.pushedSamples += (uint32_t)pcmLen;
            ttsRingPushBlock(pcmBlock, pcmLen, &blockedMs);
            pcmLen = 0;
          }
        } else {
          prebuf.push(s);
        }
      }
    }
    if ((uint32_t)(millis() - lastUiPump) >= 100UL) {
      serviceUi();
      lastUiPump = millis();
    }
    taskYIELD();
  }

  if (prebuf.asyncDirect && pcmLen > 0 && !cancelRequest) {
    if (prebuf.pushedSamples == 0)
      noteTtsFirstSample(TTS_IDX_AZURE);
    prebuf.pushedSamples += (uint32_t)pcmLen;
    ttsRingPushBlock(pcmBlock, pcmLen, &blockedMs);
    pcmLen = 0;
  }

  finishTtsTlsUse(host, hs, cancelRequest, serverClosed, false);
  if (outBytesTotal) *outBytesTotal = bytesTotal;
  if (outBlockedMs) *outBlockedMs = blockedMs;

  bool streamComplete = hs.finished || serverClosed;
  TtsPlayResult res = TTS_NONE;
  if (!cancelRequest && playing && bytesTotal >= 320UL) {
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
