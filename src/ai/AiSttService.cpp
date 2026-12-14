#include "ai/AiSttService.h"
#include "ai/AiTextTools.h"
#include "ai/AiTransport.h"
#include "behavior/InteractionManager.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include "hardware/WakeWordEngine.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/WebPortal.h"
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>


// ============================================================
// HTTP/1.1 CHUNKED TRANSFER HELPER
// ============================================================
static bool writeChunk(WiFiClient &c, const uint8_t *p, size_t n) {
  if (n == 0)
    return true;
  char hexBuf[16];
  int hLen = snprintf(hexBuf, sizeof(hexBuf), "%X\r\n", (unsigned int)n);
  if (hLen <= 0)
    return false;
  if (n <= 2048) {
    uint8_t frame[2072];
    memcpy(frame, hexBuf, (size_t)hLen);
    memcpy(frame + hLen, p, n);
    frame[hLen + n] = '\r';
    frame[hLen + n + 1] = '\n';
    return clientWriteAll(c, frame, (size_t)hLen + n + 2);
  }
  if (!clientWriteAll(c, (const uint8_t *)hexBuf, (size_t)hLen))
    return false;
  if (!clientWriteAll(c, p, n))
    return false;
  if (!clientWriteAll(c, (const uint8_t *)"\r\n", 2))
    return false;
  return true;
}

// ============================================================
// SPEECH-TO-TEXT (STT)
// ============================================================
static SttCfg resolveSttByProvider(bool useGroq) {
  SttCfg c;
  if (useGroq) {
    c.url = groqSttEndpoint;
    c.key = groqSttKey;
    c.model = groqSttModel;
    c.sarvam = false;
  } else {
    c.url = sttEndpoint;
    c.key = sttKey;
    c.model = sttModel;
    c.sarvam = true;
  }
  return c;
}

SttCfg resolveStt() { return resolveSttByProvider(sttProvider == "groq"); }

static bool resolveAlternateStt(const SttCfg &primary, SttCfg &altOut,
                                String &altHost, String &altPath) {
  altOut = resolveSttByProvider(primary.sarvam);
  if (!altOut.key.length())
    return false;
  return parseUrl(altOut.url, altHost, altPath);
}

static void buildSttMultipartParts(const SttCfg &cfg, const String &boundary,
                                   String &part1, String &part2,
                                   String &ending) {
  part1 = "--" + boundary +
          "\r\n"
          "Content-Disposition: form-data; name=\"file\"; "
          "filename=\"audio.wav\"\r\n"
          "Content-Type: audio/wav\r\n\r\n";

  part2 = "";
  part2.reserve(384);
  if (cfg.sarvam) {
    String sarvamLang = sarvamSttLangCode();
    part2 = "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
            cfg.model + "\r\n";
    if (sarvamLang.length()) {
      part2 +=
          "--" + boundary +
          "\r\n"
          "Content-Disposition: form-data; name=\"language_code\"\r\n\r\n" +
          sarvamLang + "\r\n";
    }
    part2 +=
        "--" + boundary +
        "\r\n"
        "Content-Disposition: form-data; name=\"mode\"\r\n\r\ntranscribe\r\n";
  } else {
    String wl = whisperSttLangCode();
    part2 = "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
            cfg.model +
            "\r\n"
            "--" +
            boundary +
            "\r\n"
            "Content-Disposition: form-data; "
            "name=\"response_format\"\r\n\r\njson\r\n";
    if (wl.length()) {
      part2 += "--" + boundary +
               "\r\n"
               "Content-Disposition: form-data; name=\"language\"\r\n\r\n" +
               wl + "\r\n";
    }
    String sttPrompt = "नमस्ते कीवी, हे कीवी, Hey Kiwi, Kiwi";
    String owner = getOwnerName();
    if (owner.length() > 0) {
      sttPrompt += ", " + owner;
    }
    String friends = getFriendsFamily();
    if (friends.length() > 0) {
      sttPrompt += ", " + friends;
    }
    sttPrompt +=
        "। क्या हाल है? सुनो कीवी, आज का मौसम कैसा है? क्या समय हुआ है? Hello Kiwi, "
        "how are you? Suno kiwi, time kya hua hai, mausam kaisa hai.\r\n";

    part2 += "--" + boundary +
             "\r\n"
             "Content-Disposition: form-data; name=\"prompt\"\r\n\r\n" +
             sttPrompt;
  }

  ending = "--" + boundary + "--\r\n";
}

struct SttTlsSession {
  WiFiClientSecure client;
  String host;
  uint32_t lastUsedAt = 0;

  void reset() {
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};

static SttTlsSession s_sttTls;

static int readSttHttpResponse(WiFiClientSecure &client, const char *logTag,
                               String &responseOut, String &retryAfterOut,
                               bool keepAliveRequested = false,
                               bool *outKeptAlive = nullptr,
                               uint32_t firstByteTimeoutMs = 12000) {
  if (outKeptAlive)
    *outKeptAlive = false;
  retryAfterOut = "";
  uint32_t waitStart = millis();
  while (!client.available() && client.connected() &&
         millis() - waitStart < firstByteTimeoutMs) {
    if (cancelRequest) {
      client.stop();
      return -2;
    }
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(1));
  }

  Serial.printf(
      "[%s] Response received after %lu ms (connected=%d, avail=%d)\n", logTag,
      (unsigned long)(millis() - waitStart), client.connected(),
      client.available());

  responseOut = "";
  responseOut.reserve(1024);
  uint32_t readStart = millis();
  int hdrEndIdx = -1;
  long expectedContentLen = -1;
  bool isChunkedResp = false;
  bool serverClosed = false;
  bool completeBody = false;
  while ((client.connected() || client.available()) &&
         millis() - readStart < 10000 && responseOut.length() < 6000) {
    if (cancelRequest)
      break;
    while (client.available() && responseOut.length() < 6000) {
      uint8_t tmp[256];
      size_t room = (size_t)(6000 - responseOut.length());
      size_t want = room < sizeof(tmp) ? room : sizeof(tmp);
      int nr = client.read(tmp, want);
      if (nr <= 0)
        break;
      responseOut.concat((const char *)tmp, nr);
      readStart = millis();
    }
    if (hdrEndIdx < 0) {
      hdrEndIdx = responseOut.indexOf("\r\n\r\n");
      if (hdrEndIdx >= 0) {
        String hdrLower = responseOut.substring(0, hdrEndIdx);
        hdrLower.toLowerCase();
        if (hdrLower.indexOf("transfer-encoding:") >= 0 &&
            hdrLower.indexOf("chunked") >= 0) {
          isChunkedResp = true;
        }
        if (hdrLower.indexOf("connection:") >= 0 &&
            hdrLower.indexOf("close") >= 0 &&
            hdrLower.indexOf("keep-alive") < 0) {
          serverClosed = true;
        }
        int clPos = hdrLower.indexOf("content-length:");
        if (clPos >= 0) {
          int clEnd = hdrLower.indexOf('\n', clPos);
          String clVal = (clEnd > clPos)
                             ? hdrLower.substring(clPos + 15, clEnd)
                             : hdrLower.substring(clPos + 15);
          clVal.trim();
          expectedContentLen = clVal.toInt();
        }
        int raPos = hdrLower.indexOf("retry-after:");
        if (raPos >= 0) {
          int raEnd = hdrLower.indexOf('\n', raPos);
          retryAfterOut = (raEnd > raPos)
                              ? hdrLower.substring(raPos + 12, raEnd)
                              : hdrLower.substring(raPos + 12);
          retryAfterOut.trim();
        }
      }
    }
    if (hdrEndIdx >= 0) {
      size_t bodyOff = (size_t)hdrEndIdx + 4;
      if (expectedContentLen >= 0 &&
          responseOut.length() >= bodyOff + (size_t)expectedContentLen) {
        completeBody =
            (responseOut.length() == bodyOff + (size_t)expectedContentLen);
        break;
      }
      if (isChunkedResp &&
          (responseOut.indexOf("\r\n0\r\n\r\n", hdrEndIdx) >= 0 ||
           responseOut.startsWith("0\r\n\r\n", bodyOff))) {
        completeBody = responseOut.endsWith("\r\n0\r\n\r\n") ||
                       responseOut.endsWith("0\r\n\r\n");
        break;
      }
      if (!isChunkedResp && expectedContentLen < 0 &&
          responseOut.length() > bodyOff + 2) {
        size_t p = bodyOff;
        while (p < responseOut.length() &&
               (responseOut[p] == ' ' || responseOut[p] == '\r' ||
                responseOut[p] == '\n'))
          p++;
        if (p < responseOut.length() && responseOut[p] == '{') {
          int depth = 0;
          bool inStr = false;
          bool esc = false;
          bool closedObj = false;
          for (; p < responseOut.length(); p++) {
            char ch = responseOut[p];
            if (inStr) {
              if (esc)
                esc = false;
              else if (ch == '\\')
                esc = true;
              else if (ch == '"')
                inStr = false;
            } else {
              if (ch == '"')
                inStr = true;
              else if (ch == '{')
                depth++;
              else if (ch == '}') {
                depth--;
                if (depth == 0) {
                  closedObj = true;
                  break;
                }
              }
            }
          }
          if (closedObj) {
            completeBody = true;
            break;
          }
        }
      }
    }
    serviceUi();
    yield();
  }
  int nlIdx = responseOut.indexOf("\r\n");
  String statusLine = (nlIdx > 0) ? responseOut.substring(0, nlIdx) : responseOut;
  int statusCode = 0;
  if (statusLine.startsWith("HTTP/1.")) {
    int sp = statusLine.indexOf(' ');
    if (sp > 0)
      statusCode = statusLine.substring(sp + 1, sp + 4).toInt();
  }
  bool keepOpen = keepAliveRequested && completeBody && !serverClosed &&
                  statusCode == 200 && !cancelRequest && psramFound() &&
                  client.connected() && client.available() == 0;
  if (!keepOpen) {
    client.stop();
  }
  if (outKeptAlive)
    *outKeptAlive = keepOpen;
  if (cancelRequest)
    return -2;
  Serial.printf("[%s] HTTP %d\n", logTag, statusCode);
  int body = responseOut.indexOf("\r\n\r\n");
  if (body >= 0)
    responseOut = responseOut.substring(body + 4);
  if (isChunkedResp && responseOut.length() > 0) {
    String decoded;
    decoded.reserve(responseOut.length());
    size_t pos = 0;
    while (pos < responseOut.length()) {
      int lineEnd = responseOut.indexOf("\r\n", pos);
      if (lineEnd < 0)
        break;
      long cLen = strtol(responseOut.substring(pos, lineEnd).c_str(), NULL, 16);
      pos = (size_t)lineEnd + 2;
      if (cLen <= 0)
        break;
      size_t take = min((size_t)cLen, responseOut.length() - pos);
      decoded += responseOut.substring(pos, pos + take);
      pos += take + 2;
    }
    if (decoded.length() > 0)
      responseOut = decoded;
  }
  return statusCode;
}

static int uploadSttReplay(const SttCfg &cfg, const String &host,
                           const String &path, const int16_t *pcm,
                           size_t count, String &responseOut,
                           String &retryAfterOut) {
  if (!ensureDns(host))
    return 0;
  WiFiClientSecure fbClient;
  fbClient.setCACert(kiwiRootCasForHost(host.c_str()));
  fbClient.setTimeout(8000);
  fbClient.setHandshakeTimeout(8);
  if (!tlsConnect(fbClient, host, "STT-FB"))
    return 0;

  const String boundary = "----MyRobotBoundary9A7F";
  String part1, part2, ending;
  buildSttMultipartParts(cfg, boundary, part1, part2, ending);
  size_t pcmBytes = count * sizeof(int16_t);
  size_t totalLen = part1.length() + 44 + pcmBytes + part2.length() + ending.length();

  String reqHdr;
  reqHdr.reserve(320);
  reqHdr = "POST " + path + " HTTP/1.1\r\n" +
           "Host: " + host + "\r\n" +
           (cfg.sarvam ? ("api-subscription-key: " + cfg.key + "\r\n")
                       : ("Authorization: Bearer " + cfg.key + "\r\n")) +
           "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n" +
           "Content-Length: " + String((unsigned long)totalLen) + "\r\n" +
           "Connection: close\r\n\r\n";

  if (!clientWriteAll(fbClient, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
      !clientWriteAll(fbClient, (const uint8_t *)part1.c_str(), part1.length())) {
    fbClient.stop();
    return 0;
  }

  uint8_t wav[44];
  makeWavHeader(wav, (uint32_t)pcmBytes);
  if (!clientWriteAll(fbClient, wav, 44)) {
    fbClient.stop();
    return 0;
  }

  const uint8_t *rawBytes = (const uint8_t *)pcm;
  size_t off = 0;
  while (off < pcmBytes) {
    if (cancelRequest) {
      fbClient.stop();
      return -2;
    }
    size_t chunk = min((size_t)2048, pcmBytes - off);
    if (!clientWriteAll(fbClient, rawBytes + off, chunk)) {
      fbClient.stop();
      return 0;
    }
    off += chunk;
    serviceUi();
  }

  if (!clientWriteAll(fbClient, (const uint8_t *)part2.c_str(), part2.length()) ||
      !clientWriteAll(fbClient, (const uint8_t *)ending.c_str(), ending.length())) {
    fbClient.stop();
    return 0;
  }
  fbClient.flush();
  return readSttHttpResponse(fbClient, "STT-FB", responseOut, retryAfterOut);
}

String recordAndTranscribe(uint32_t recordSeconds, uint32_t initialSilenceMs,
                           bool silentEntry) {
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
  SttCfg cfg = resolveStt();
  SttCfg altCfg;
  String altHost, altPath;
  bool altAvailable = resolveAlternateStt(cfg, altCfg, altHost, altPath);
  bool triedFallback = false;

  if (!cfg.key.length()) {
    if (altAvailable) {
      cfg = altCfg;
      altAvailable = false;
    } else {
      Serial.println("[STT] No API key.");
      sttFail = "no API key";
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
    return "";
  }
  if (!rxHandle) {
    Serial.println("[STT] Mic not ready.");
    sttFail = "mic not ready";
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
      return "";
    }
  }
  Serial.printf("[STT] Provider=%s lang=%s model=%s\n",
                cfg.sarvam ? "sarvam" : "groq", sttLang.c_str(),
                cfg.model.c_str());
  Serial.printf("[STT] Free heap: %u  max block: %u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  setEmotion(EMOTION_LISTENING);
  bool hasPreWakeEntry = !silentEntry && (preWakeHasData() || preWakeIsBridgeActive());
  if (!hasPreWakeEntry && !silentEntry) {
    soundListening();
  }
  // Finish listening chime / any active prompt tone while easing face into
  // listening pose
  powerSetCpuFreq(240);
  uint32_t toneWaitStart = millis();
  while (isTonePlaying() && (millis() - toneWaitStart < 130)) {
    updateTonePlayer();
    serviceUi();
    yield();
  }

  bool apWasUp = suspendLocalNet();
  serviceUi(); // Keep face alive after network suspend
  // Fresh TLS per STT turn connects BEFORE/DURING speech (0ms post-speech cost)
  // and avoids 9.5s hangs on half-closed keep-alive sockets across idle turns.
  bool useKeepAlive = false;
  s_sttTls.reset();
  WiFiClientSecure &client = s_sttTls.client;
  client.setCACert(kiwiRootCasForHost(host.c_str()));
  client.setTimeout(8000);
  client.setHandshakeTimeout(8);
  client.setNoDelay(true);

  auto bail = [&](const char *why) -> String {
    Serial.printf("[STT] FAIL: %s\n", why);
    sttFail = why;
    soundLevelResetListening();
    s_sttTls.reset();
    restoreWebAndAP(apWasUp);
    return String("");
  };

  if (!psramFound() && ESP.getMaxAllocHeap() < 30000)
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
  bool reusedPrimary = false;
  bool connectedOk = ensureDns(host);
  if (connectedOk) {
    pumpUI();
    if (client.connected()) {
      reusedPrimary = true;
    } else {
      connectedOk = tlsConnect(client, host, "STT");
    }
  }
  if (!connectedOk && altAvailable) {
    Serial.printf("[STT] Primary %s unreachable -> falling back to %s\n",
                  cfg.sarvam ? "sarvam" : "groq",
                  altCfg.sarvam ? "sarvam" : "groq");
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
      connectedOk = tlsConnect(client, host, "STT-FB");
    }
  }
  if (!connectedOk)
    return bail("connect failed");
  pumpUI();

  const String boundary = "----MyRobotBoundary9A7F";
  const uint32_t recordSamples = SAMPLE_RATE * recordSeconds;
  SttReplayBuf replayBuf;
  if (psramFound()) {
    replayBuf.init(recordSamples);
  }

  String part1, part2, ending;
  buildSttMultipartParts(cfg, boundary, part1, part2, ending);

  String reqHdr;
  reqHdr.reserve(320);
  reqHdr = "POST " + path + " HTTP/1.1\r\n" +
           "Host: " + host + "\r\n" +
           (cfg.sarvam ? ("api-subscription-key: " + cfg.key + "\r\n")
                       : ("Authorization: Bearer " + cfg.key + "\r\n")) +
           "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n" +
           "Transfer-Encoding: chunked\r\n" +
           "Connection: " + String(useKeepAlive ? "keep-alive" : "close") +
           "\r\n\r\n";

  static uint8_t wav[44];
  makeWavHeader(wav, 0xFFFFFFFF);
  auto sendPreMicHeader = [&]() -> bool {
    return clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) &&
           writeChunk(client, (const uint8_t *)part1.c_str(), part1.length()) &&
           writeChunk(client, wav, 44);
  };
  if (!sendPreMicHeader()) {
    if (reusedPrimary) {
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
    } else {
      return bail("upload failed");
    }
  }

  struct SttMicGuard {
    bool acquired = false;
    void acquire() {
      if (!acquired) {
        wakeWordAcquireMic(150);
        audioRxLock(200);
        acquired = true;
      }
    }
    void release() {
      if (acquired) {
        audioRxUnlock();
        wakeWordReleaseMic();
        acquired = false;
      }
    }
    ~SttMicGuard() { release(); }
  };

  bool hasPreWake = !silentEntry && preWakeHasData();
  if (hasPreWake) {
    preWakeWaitBridgeStop(60);
  }
  SttMicGuard micGuard;
  micGuard.acquire();

  setEmotion(EMOTION_LISTENING);
  pumpUI();
  if (!hasPreWake) {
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
  soundLevelResetListening();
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
  // Trailing silence threshold (samples)
  const uint32_t TRAILING_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * (uint32_t)sttTrailingMs / 1000UL);
  // Hard-cap: stop unconditionally after this much silence post-speech
  const uint32_t MAX_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * (uint32_t)sttMaxSilenceMs / 1000UL);
  // Minimum speech before we look for silence
  const uint32_t MIN_SPEECH_SAMPLES = (SAMPLE_RATE * 20) / 100; // 200 ms
  // Initial timeout before any speech (default 3.0s; 4.0s on soft follow-up)
  const uint32_t INITIAL_SILENCE_TIMEOUT_SAMPLES =
      (uint32_t)(((uint64_t)SAMPLE_RATE * initialSilenceMs) / 1000UL);
  // Hysteresis: re-enter speech only if 2+ consecutive blocks or big spike
  const float SPEECH_ENTRY_HYST = 1.4f; // single-block entry if avg > gate*1.4

  // ---- Endpointer state variables -------------------------------------------
  uint32_t blkN = 0;
  float blkSum = 0, maxBlkAvg = 0;
  bool speechStarted = false;
  bool captureStopped = false;
  uint32_t consecutiveSpeechBlocks = 0;
  uint32_t silenceSamples = 0;
  uint32_t sinceBestSamples = 0;
  float prevBlkAvg = 0.0f;
  float prevBlkAvgBeforeOnset = 0.0f;
  bool hasPrevBlkBeforeOnset = false;
  uint32_t speechSamples = 0;
  uint32_t liveSpeechSamples = 0;
  uint32_t aboveGateSpikes = 0;
  uint32_t weakPostSpeechBlocks = 0;
  uint32_t liveSent = 0;

  // ---- Noise floor & gate ---------------------------------------------------
  // Calibration accumulates the first 250 ms of live mic samples.
  // The pre-wake drain uses the initial estimate (200) and updates it
  // afterwards from the FIRST calibration window that is classified as
  // non-speech.
  float noiseFloor = 200.0f;     // initial estimate; refined during calib
  float peakSpeechEnergy = 0.0f; // running max over speech blocks
  // EMA alpha for ambient noise adaptation (non-speech blocks only)
  const float NOISE_EMA_ALPHA = 0.08f;
  // Speech-entry gate: noiseFloor * sttNoiseK (clamped to >=260 for far-field voice)
  auto computeSpeechGate = [&]() -> float {
    return max(260.0f, noiseFloor * sttNoiseK);
  };
  // Silence gate (hysteresis lower bound):
  //   max(noiseFloor * 1.90,  peakSpeechEnergy * sttRelK + noiseFloor)
  // If peak is known: use relative threshold so a steady hum/fan
  //   well below the speech peak is classified as silence.
  // Before any speech: same as entry gate * 0.85.
  auto computeSilenceGate = [&]() -> float {
    if (peakSpeechEnergy > 0.0f) {
      float relThr = noiseFloor + (peakSpeechEnergy - noiseFloor) * sttRelK;
      float absThr = noiseFloor * 1.90f;
      return max(absThr, relThr);
    }
    return max(210.0f, computeSpeechGate() * 0.85f);
  };

  float speechActivityGate = computeSpeechGate(); // updated after calib

  // NVS calib accumulators (live mic path only)
  float noiseSum = 0;
  uint32_t noiseSamples = 0;
  float calibSumL = 0, calibSumR = 0;
  bool calibDone = false; // Calibrate from pre-wake quiet blocks OR live 250ms window

  // ---- Inline block processor -----------------------------------------------
  // Called with the per-block average `avg` and current `sent` count.
  // Updates speechStarted, speechSamples, silenceSamples, peakSpeechEnergy,
  // captureStopped, and the noise EMA.  Returns immediately if calib not done.
  auto processBlock = [&](float avg, bool inPreWake) {
    if (!calibDone && !inPreWake)
      return; // calib not complete yet

    if (avg > maxBlkAvg)
      maxBlkAvg = avg;
    speechActivityGate = computeSpeechGate();
    float silGate = computeSilenceGate();

    if (!speechStarted) {
      // --- Pre-speech: detect onset, adapt noise floor ---
      if (avg >= speechActivityGate) {
        consecutiveSpeechBlocks++;
        // Enter speech immediately on big spike OR after 2 consecutive blocks
        if (consecutiveSpeechBlocks >= 2 ||
            avg >= speechActivityGate * SPEECH_ENTRY_HYST) {
          speechStarted = true;
          speechSamples = BLK * consecutiveSpeechBlocks;
          if (!inPreWake) {
            liveSpeechSamples += BLK * consecutiveSpeechBlocks;
          }
          peakSpeechEnergy = hasPrevBlkBeforeOnset
              ? min(avg, prevBlkAvgBeforeOnset)
              : (avg * 0.5f);
          prevBlkAvg = avg;
          silenceSamples = 0;
          sinceBestSamples = 0;
          aboveGateSpikes = 0;
          Serial.printf("[STT] Speech started at %.2fs (level=%.0f gate=%.0f "
                        "noise=%.0f%s)\n",
                        (float)sent / SAMPLE_RATE, avg, speechActivityGate,
                        noiseFloor, inPreWake ? " pre-wake" : "");
        }
      } else {
        consecutiveSpeechBlocks = 0;
        // Adapt noise EMA upward-only while pre-speech (cap at 400)
        noiseFloor = min(400.0f, noiseFloor * (1.0f - NOISE_EMA_ALPHA) +
                                     avg * NOISE_EMA_ALPHA);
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
      // --- Post-speech: track peak, detect silence, adapt noise ---
      float smoothAvg = 0.5f * (avg + prevBlkAvg);
      prevBlkAvg = avg;
      if (silenceSamples == 0 && smoothAvg > peakSpeechEnergy)
        peakSpeechEnergy = smoothAvg;
      // Track time since speaker was last near peak level (70%).
      // Quiet background / TV below 70% of peak cannot reset this.
      if (avg >= peakSpeechEnergy * 0.70f)
        sinceBestSamples = 0;
      else
        sinceBestSamples += BLK;

      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[STT-BLK] t=%.2fs avg=%.0f silGate=%.0f spGate=%.0f "
                      "sil=%lums peak=%.0f noise=%.0f\n",
                      (float)sent / SAMPLE_RATE, avg, silGate,
                      speechActivityGate,
                      (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                      peakSpeechEnergy, noiseFloor);
      }

      constexpr float FOREGROUND_REL = 0.38f;
      const float foregroundGate =
          (speechSamples >= MIN_SPEECH_SAMPLES && peakSpeechEnergy >= 600.0f)
              ? max(speechActivityGate,
                    noiseFloor + (peakSpeechEnergy - noiseFloor) * FOREGROUND_REL)
              : speechActivityGate;
      const bool strongSpeech = (avg >= foregroundGate) && (avg >= silGate);
      const bool sustainedSpeech =
          (avg >= silGate) && (strongSpeech || weakPostSpeechBlocks < 4);

      if (sustainedSpeech) {
        if (strongSpeech) {
          weakPostSpeechBlocks = 0;
        } else {
          weakPostSpeechBlocks++;
        }
        // Block is speech-level
        if (silenceSamples == 0) {
          speechSamples += BLK;
          if (!inPreWake) {
            liveSpeechSamples += BLK;
          }
          aboveGateSpikes = 0;
        } else {
          // Once silence has begun, only foreground-level speech can resume
          // and reset the trailing silence timer (ignores quieter background talk).
          if (strongSpeech) {
            aboveGateSpikes++;
            if (avg >= foregroundGate * 1.15f || aboveGateSpikes >= 2) {
              speechSamples += BLK * aboveGateSpikes;
              if (!inPreWake) {
                liveSpeechSamples += BLK * aboveGateSpikes;
              }
              silenceSamples = 0;
              aboveGateSpikes = 0;
              weakPostSpeechBlocks = 0;
            }
          } else {
            aboveGateSpikes = 0;
            silenceSamples += BLK;
          }
        }
      } else {
        aboveGateSpikes = 0;
        // If weak background noise/speech hovered above silGate for 4 blocks
        // (200ms) without foreground speech, credit those 4 blocks to silence.
        if (silenceSamples == 0 && weakPostSpeechBlocks >= 4) {
          silenceSamples += BLK * 4;
        } else {
          silenceSamples += BLK;
        }
        // Adapt noise EMA during post-speech silence / steady background talk
        noiseFloor = min(400.0f, noiseFloor * (1.0f - NOISE_EMA_ALPHA * 0.5f) +
                                     avg * (NOISE_EMA_ALPHA * 0.5f));
      }

      // ENDPOINTING CUTOFF ONLY APPLIES TO LIVE MIC AUDIO, NEVER TO PRE-WAKE
      // DRAIN!
      if (!inPreWake && speechSamples >= MIN_SPEECH_SAMPLES) {
        if (silenceSamples >= TRAILING_SILENCE_SAMPLES) {
          captureStopped = true;
          Serial.printf("[STT] Endpoint at %.2fs (trailing_sil %lums, noise %.0f, peak %.0f)\n",
                        (float)sent / SAMPLE_RATE,
                        (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                        noiseFloor, peakSpeechEnergy);
        } else if (sinceBestSamples >= MAX_SILENCE_SAMPLES) {
          captureStopped = true;
          Serial.printf("[STT] Endpoint (hard-cap) at %.2fs (since-best %lums, noise %.0f, peak %.0f)\n",
                        (float)sent / SAMPLE_RATE,
                        (unsigned long)(sinceBestSamples * 1000UL / SAMPLE_RATE),
                        noiseFloor, peakSpeechEnergy);
        }
      }
    }
  };

  bool uploadBroken = false;

  // Stream pre-wake audio from PSRAM ring buffer cleanly without locking permanent buffers!
  if (hasPreWake) {
    size_t capSamples = 0;
    int16_t *drainBuf = nullptr;
    if (psramFound()) {
      drainBuf = (int16_t *)heap_caps_malloc(
          48000 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (drainBuf) {
        capSamples = 48000;
      }
    }
    if (!drainBuf) {
      const size_t fallbackSamples = 2048; // 4 KB bounded SRAM fallback
      drainBuf = (int16_t *)malloc(fallbackSamples * sizeof(int16_t));
      if (drainBuf) {
        capSamples = fallbackSamples;
      }
    }
    if (drainBuf && capSamples > 0) {
      size_t nDrained = preWakeDrain(drainBuf, capSamples);
      Serial.printf("[STT] Streaming %u pre-wake samples (%.2fs) from ring buffer\n",
                    (unsigned)nDrained, (float)nDrained / SAMPLE_RATE);

      // Single noise-floor calibration pass before state machine run
      float preWakeNoiseAcc = 0.0f;
      uint32_t preWakeNoiseCnt = 0;
      float preWakeMinBlk = 1e9f;
      {
        uint32_t pN = 0;
        float pSum = 0;
        for (size_t i = 0; i < nDrained; i++) {
          pSum += abs((int)drainBuf[i]);
          if (++pN >= BLK) {
            float avg = pSum / (float)pN;
            if (avg > 1.0f && avg < preWakeMinBlk)
              preWakeMinBlk = avg;
            if (avg < computeSpeechGate()) {
              preWakeNoiseAcc += avg;
              preWakeNoiseCnt++;
            }
            pSum = 0;
            pN = 0;
          }
        }
      }
      if (preWakeNoiseCnt >= 4) {
        float measuredNoise = preWakeNoiseAcc / (float)preWakeNoiseCnt;
        noiseFloor = constrain(measuredNoise, 50.0f, 400.0f);
        speechActivityGate = computeSpeechGate();
        calibDone = true;
        Serial.printf("[STT] Pre-wake noise floor %.0f -> speech gate %.0f\n",
                      noiseFloor, speechActivityGate);
      } else if (preWakeMinBlk < 500.0f) {
        noiseFloor = constrain(preWakeMinBlk * 1.05f, 50.0f, 400.0f);
        speechActivityGate = computeSpeechGate();
        calibDone = true;
      } else {
        // Pre-wake had continuous speech: use a slightly higher safe baseline
        // so live audio isn't skipped by a 250ms calibration gate
        noiseFloor = 240.0f;
        speechActivityGate = computeSpeechGate();
        calibDone = true;
      }

      uint32_t pN = 0;
      float pSum = 0;
      for (size_t i = 0; i < nDrained && sent < recordSamples; i++) {
        int16_t pcm = drainBuf[i];
        uint32_t a = abs((int)pcm);
        sumAbs += a;
        if (a > vuMax)
          vuMax = a;
        pSum += a;
        if (++pN >= BLK) {
          float avg = pSum / (float)pN;
          processBlock(avg, true);
          pSum = 0;
          pN = 0;
        }
        replayBuf.push(pcm);
        out[outPos++] = pcm & 0xff;
        out[outPos++] = (pcm >> 8) & 0xff;
        sent++;
        if (outPos >= (int)OUT_BYTES) {
          if (!uploadBroken && !writeChunk(client, out, outPos)) {
            if (replayBuf.pcm != nullptr) {
              uploadBroken = true;
              client.stop();
              s_sttTls.reset();
              Serial.println("[STT] Socket write error during pre-wake -> "
                             "buffering to PSRAM");
            } else {
              heap_caps_free(drainBuf);
              return bail("upload failed");
            }
          }
          outPos = 0;
        }
      }
      heap_caps_free(drainBuf);

      if (silenceSamples >= BLK * 2) {
        speechStarted = false;
        speechSamples = 0;
        silenceSamples = 0;
        sinceBestSamples = 0;
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
        consecutiveSpeechBlocks = 0;
        peakSpeechEnergy = 0.0f;
        maxBlkAvg = 0.0f;
        prevBlkAvgBeforeOnset = 0.0f;
        hasPrevBlkBeforeOnset = false;
        Serial.println("[STT] Wake word concluded with pause; waiting for "
                       "command in live audio");
      } else {
        silenceSamples = 0;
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
    int frames = bytesRead / (2 * sizeof(int32_t));
    float chunkAbsSum = 0.0f;
    int chunkFrames = 0;
    int activeSlot = getMicSlot();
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
      if (y > 32767.0f)
        y = 32767.0f;
      else if (y < -32768.0f)
        y = -32768.0f;
      int16_t pcm = (int16_t)y;
      uint32_t a = abs((int)pcm);
      sumAbs += a;
      chunkAbsSum += (float)a;
      chunkFrames++;

      // ---- Calibration window (first 250 ms of live mic) ----
      if (!calibDone) {
        if (noiseSamples < SAMPLE_RATE / 4) {
          calibSumL += fabsf((float)(raw[i * 2] >> 16));
          calibSumR += fabsf((float)(raw[i * 2 + 1] >> 16));
          noiseSum += a;
          noiseSamples++;
          if (noiseSamples == SAMPLE_RATE / 4) {
            if (!micSlotLocked) {
              if (calibSumL > 3.0f * calibSumR && calibSumL > 20.0f) {
                setMicSlot(0, false);
              } else if (calibSumR > 3.0f * calibSumL && calibSumR > 20.0f) {
                setMicSlot(1, false);
              }
              Serial.printf(
                  "[STT] Auto-calibrated Mic Slot: %d (L=%.1f, R=%.1f)\n",
                  micSlot, calibSumL / noiseSamples, calibSumR / noiseSamples);
            }
            float measuredNoise = noiseSum / (float)noiseSamples;
            noiseFloor = constrain(measuredNoise, 50.0f, 400.0f);
            speechActivityGate = computeSpeechGate();
            calibDone = true;
            Serial.printf("[STT] Ambient noise floor %.0f (raw %.0f) -> speech "
                          "gate %.0f (Mic Slot %d)\n",
                          noiseFloor, measuredNoise, speechActivityGate,
                          micSlot);
          }
        }
      } else {
        // ---- Endpointer block accumulation ----
        if (a > vuMax)
          vuMax = a;
        blkSum += a;
        if (++blkN >= BLK) {
          float avg = blkSum / (float)blkN;
          processBlock(avg, false);
          blkSum = 0;
          blkN = 0;
        }
      }

      replayBuf.push(pcm);
      out[outPos++] = pcm & 0xff;
      out[outPos++] = (pcm >> 8) & 0xff;
      sent++;
      if (outPos >= (int)OUT_BYTES) {
        if (!uploadBroken && !writeChunk(client, out, outPos)) {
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
  soundLevelResetListening();
  const bool hadRealLiveSpeech =
      speechStarted && (speechSamples >= MIN_SPEECH_SAMPLES) &&
      (liveSpeechSamples >= BLK * 3) &&
      (peakSpeechEnergy >= max(420.0f, noiseFloor * 2.2f));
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
    if (!uploadBroken && !writeChunk(client, out, outPos)) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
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

  Serial.printf("[STT] Done. captured %.2f s, avg %.0f, loudest 100ms block "
                "%.0f (gate %.0f)\n",
                (float)capturedSamples / SAMPLE_RATE,
                (sent > 0 ? sumAbs / sent : 0.0f), maxBlkAvg,
                speechActivityGate);
  if (!speechStarted)
    return bail("quiet");

  if (!uploadBroken) {
    if (!writeChunk(client, (const uint8_t *)part2.c_str(), part2.length()) ||
        !writeChunk(client, (const uint8_t *)ending.c_str(), ending.length())) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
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
        client.flush();
      }
    }
  }
  workBufs.release();
  Serial.printf("[STT] %s. Waiting for response...\n",
                uploadBroken
                    ? "Stream buffered in PSRAM; replaying on fresh TLS"
                    : "Upload complete");
  setEmotion(EMOTION_THINKING);

  String response;
  String retryAfterVal;
  uint32_t sttWaitStartAt = millis();
  lastLatRecMs = sttWaitStartAt - recTurnStartAt;
  bool keptAlive = false;
  int statusCode = 0;
  if (uploadBroken) {
    client.stop();
    s_sttTls.reset();
    if (!cancelRequest && replayBuf.count > 0) {
      statusCode = uploadSttReplay(cfg, host, path, replayBuf.pcm,
                                   replayBuf.count, response, retryAfterVal);
    }
  } else {
    statusCode = readSttHttpResponse(client, "STT", response, retryAfterVal,
                                     useKeepAlive, &keptAlive,
                                     reusedPrimary ? 4000UL : 10000UL);
    if (keptAlive) {
      s_sttTls.host = host;
      s_sttTls.lastUsedAt = millis();
    } else {
      s_sttTls.reset();
    }
  }
  if (statusCode == -2 || cancelRequest) {
    return bail("cancelled");
  }

  // If a kept-alive TLS socket quietly dropped mid-upload, replay seamlessly on fresh primary TLS
  if (!uploadBroken && statusCode == 0 && reusedPrimary && !cancelRequest &&
      replayBuf.count > 0) {
    Serial.println("[STT] Kept-alive connection dropped -> retrying primary from PSRAM buffer");
    statusCode = uploadSttReplay(cfg, host, path, replayBuf.pcm,
                                 replayBuf.count, response, retryAfterVal);
    if (statusCode == -2 || cancelRequest) {
      return bail("cancelled");
    }
  }

  if ((statusCode == 0 || statusCode == 429 || statusCode >= 500) &&
      !triedFallback && altAvailable && replayBuf.count > 0) {
    Serial.printf("[STT] Primary HTTP %d -> falling back to %s\n", statusCode,
                  altCfg.sarvam ? "sarvam" : "groq");
    addTerminalLog("[STT] Primary failed (HTTP " + String(statusCode) +
                   ") -> fallback to " +
                   String(altCfg.sarvam ? "Sarvam" : "Groq"));
    triedFallback = true;
    String fbResp, fbRetry;
    int fbStatus = uploadSttReplay(altCfg, altHost, altPath, replayBuf.pcm,
                                   replayBuf.count, fbResp, fbRetry);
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
  String text = jsonTextField(response, "transcript");
  if (!text.length())
    text = jsonTextField(response, "text");
  text.trim();
  Serial.print("[STT] Text: ");
  Serial.println(text);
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
