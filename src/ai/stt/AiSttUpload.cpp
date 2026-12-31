#include "ai/stt/AiSttUpload.h"
#include "ai/stt/AiSttService.h"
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



// ============================================================
// HTTP/1.1 CHUNKED TRANSFER HELPER
// ============================================================
bool sttWriteChunk(WiFiClient &c, const uint8_t *p, size_t n) {
  if (n == 0)
    return true;
  char hexBuf[16];
  int hLen = snprintf(hexBuf, sizeof(hexBuf), "%X\r\n", (unsigned int)n);
  if (hLen <= 0)
    return false;
  // F90: stream header + payload + CRLF directly (avoids 2072B stack frame)
  if (!clientWriteAll(c, (const uint8_t *)hexBuf, (size_t)hLen))
    return false;
  if (!clientWriteAll(c, p, n))
    return false;
  if (!clientWriteAll(c, (const uint8_t *)"\r\n", 2))
    return false;
  return true;
}

String sttMakeBoundary() {
  char buf[40];
  snprintf(buf, sizeof(buf), "----KiwiBnd%08lX%08lX",
           (unsigned long)esp_random(), (unsigned long)millis());
  return String(buf);
}

// ============================================================
// SPEECH-TO-TEXT (STT)
// ============================================================
static const char *gnaniSttLangCode() {
  if (sttLang == "hi")
    return "hi-IN";
  if (sttLang == "en")
    return "en-IN,hi-IN";
  return "indic-auto";
}

static SttCfg resolveSttByProvider(const String &prov) {
  SttCfg c;
  if (prov == "groq") {
    c.url = groqSttEndpoint;
    c.key = groqSttKey;
    c.model = groqSttModel;
    c.provider = "groq";
    c.sarvam = false;
  } else if (prov == "gnani") {
    c.url = "https://api.vachana.ai/stt/v3";
    c.key = gnaniApiKey;
    c.model = "prisma-v3.0";
    c.provider = "gnani";
    c.sarvam = false;
  } else {
    c.url = sttEndpoint;
    c.key = sttKey;
    c.model = sttModel;
    c.provider = "sarvam";
    c.sarvam = true;
  }
  return c;
}

SttCfg resolveStt() {
  if (sttProvider != "groq" && sttProvider != "sarvam" &&
      sttProvider != "gnani") {
    Serial.printf("[STT] WARN: unknown provider '%s', falling back to sarvam\n",
                  sttProvider.c_str());
    return resolveSttByProvider("sarvam");
  }
  return resolveSttByProvider(sttProvider);
}

static String sanitizeMultipartField(String v, const String &boundary) {
  v.replace("\r", " ");
  v.replace("\n", " ");
  if (boundary.length() > 0 && v.indexOf(boundary) >= 0) {
    v.replace(boundary, "");
  }
  v.trim();
  return v;
}

bool sttResolveAlternate(const SttCfg &primary, SttCfg &altOut,
                                String &altHost, String &altPath) {
  if (primary.isGnani()) {
    altOut = resolveSttByProvider("groq");
  } else {
    altOut = resolveSttByProvider(primary.sarvam ? "groq" : "sarvam");
  }
  if (!altOut.key.length())
    return false;
  return parseUrl(altOut.url, altHost, altPath);
}

void sttBuildMultipartParts(const SttCfg &cfg, const String &boundary,
                                   String &part1, String &part2,
                                   String &ending) {
  const char *fileField = cfg.isGnani() ? "audio_file" : "file";
  part1 = "--" + boundary +
          "\r\n"
          "Content-Disposition: form-data; name=\"" +
          String(fileField) +
          "\"; "
          "filename=\"audio.wav\"\r\n"
          "Content-Type: audio/wav\r\n\r\n";

  part2 = "";
  part2.reserve(384);
  if (cfg.isGnani()) {
    const char *langCode = gnaniSttLangCode();
    String safeModel = sanitizeMultipartField(cfg.model, boundary);
    if (!safeModel.length())
      safeModel = "prisma-v3.0";
    Serial.printf("[STT/Gnani] lang_code=%s model=%s format=codemix\n",
                  langCode, safeModel.c_str());
    part2 = "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
            safeModel +
            "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"language_code\"\r\n\r\n" +
            String(langCode) +
            "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"format\"\r\n\r\ncodemix"
            "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"keyterms\"\r\n\r\n"
            "[\"Kiwi\"]\r\n";
  } else if (cfg.sarvam) {
    String sarvamLang = sarvamSttLangCode();
    String safeModel = sanitizeMultipartField(cfg.model, boundary);
    part2 = "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
            safeModel + "\r\n";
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
    String safeModel = sanitizeMultipartField(cfg.model, boundary);
    part2 = "\r\n--" + boundary +
            "\r\n"
            "Content-Disposition: form-data; name=\"model\"\r\n\r\n" +
            safeModel +
            "\r\n"
            "--" +
            boundary +
            "\r\n"
            "Content-Disposition: form-data; "
            "name=\"response_format\"\r\n\r\nverbose_json\r\n"
            "--" +
            boundary +
            "\r\n"
            "Content-Disposition: form-data; "
            "name=\"temperature\"\r\n\r\n0\r\n";
    if (wl.length()) {
      part2 += "--" + boundary +
               "\r\n"
               "Content-Disposition: form-data; name=\"language\"\r\n\r\n" +
               wl + "\r\n";
    }
    // Keep Whisper prompt short (prevents silence prompt-echo hallucinations)
    // while hinting owner/friend names so names like "Yunay" aren't misheard.
    String sttPrompt = "Kiwi";
    String owner = getOwnerName();
    owner.trim();
    if (owner.length() > 0) {
      sttPrompt += ", ";
      sttPrompt += owner;
    }
    String ff = getFriendsFamily();
    ff.trim();
    if (ff.length() > 0) {
      int start = 0;
      while (start < (int)ff.length() && sttPrompt.length() < 120) {
        int sep = ff.indexOf(',', start);
        if (sep < 0)
          sep = ff.indexOf('\n', start);
        String item = (sep >= 0) ? ff.substring(start, sep) : ff.substring(start);
        start = (sep >= 0) ? (sep + 1) : (int)ff.length();
        int cut = item.indexOf('(');
        if (cut >= 0) item = item.substring(0, cut);
        cut = item.indexOf(':');
        if (cut >= 0) item = item.substring(0, cut);
        cut = item.indexOf('-');
        if (cut >= 0) item = item.substring(0, cut);
        item.trim();
        if (item.length() >= 2 && item.length() <= 24) {
          sttPrompt += ", ";
          sttPrompt += item;
        }
      }
    }
    sttPrompt = sanitizeMultipartField(sttPrompt, boundary) + "\r\n";

    part2 += "--" + boundary +
             "\r\n"
             "Content-Disposition: form-data; name=\"prompt\"\r\n\r\n" +
             sttPrompt;
  }

  ending = "--" + boundary + "--\r\n";
}

SttTlsSession s_sttTls;

int sttReadHttpResponse(WiFiClientSecure &client, const char *logTag,
                        String &responseOut, String &retryAfterOut,
                        bool keepAliveRequested,
                        bool *outKeptAlive,
                        uint32_t firstByteTimeoutMs) {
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
  static constexpr size_t kMaxSttRespBytes = 16384; // F34: ample room for verbose_json
  while ((client.connected() || client.available()) &&
         millis() - readStart < 10000 && responseOut.length() < kMaxSttRespBytes) {
    if (cancelRequest)
      break;
    while (client.available() && responseOut.length() < kMaxSttRespBytes) {
      uint8_t tmp[256];
      size_t room = (size_t)(kMaxSttRespBytes - responseOut.length());
      size_t want = room < sizeof(tmp) ? room : sizeof(tmp);
      int nr = client.read(tmp, want);
      if (nr <= 0)
        break;
      responseOut.concat((const char *)tmp, nr);
      readStart = millis();
      lastProgressAt = readStart;
    }
    if (hdrEndIdx < 0) {
      hdrEndIdx = responseOut.indexOf("\r\n\r\n");
      if (hdrEndIdx >= 0) {
        // F34: strict line-by-line HTTP header parsing (no cross-header substring match)
        int lineStart = 0;
        while (lineStart < hdrEndIdx) {
          int lineEnd = responseOut.indexOf('\n', lineStart);
          if (lineEnd < 0 || lineEnd > hdrEndIdx)
            lineEnd = hdrEndIdx;
          String hdrLine = responseOut.substring(lineStart, lineEnd);
          hdrLine.trim();
          int colon = hdrLine.indexOf(':');
          if (colon > 0) {
            String name = hdrLine.substring(0, colon);
            String val = hdrLine.substring(colon + 1);
            name.trim();
            name.toLowerCase();
            val.trim();
            String valLow = val;
            valLow.toLowerCase();
            if (name == "transfer-encoding" && valLow.indexOf("chunked") >= 0) {
              isChunkedResp = true;
            } else if (name == "connection" && valLow.indexOf("close") >= 0 &&
                       valLow.indexOf("keep-alive") < 0) {
              serverClosed = true;
            } else if (name == "content-length") {
              char *endPtr = nullptr;
              long cl = strtol(val.c_str(), &endPtr, 10);
              if (endPtr && endPtr != val.c_str() && *endPtr == '\0' && cl >= 0) {
                expectedContentLen = cl;
              }
            } else if (name == "retry-after") {
              retryAfterOut = val;
            }
          }
          lineStart = lineEnd + 1;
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
      if (isChunkedResp) {
        // F34-gap: strict HTTP/1.1 hex chunk-size parsing instead of body marker search.
        size_t pos = bodyOff;
        bool malformed = false;
        bool sawZeroChunk = false;
        const size_t totalLen = responseOut.length();
        while (pos < totalLen) {
          int lineEnd = responseOut.indexOf("\r\n", pos);
          if (lineEnd < 0)
            break; // Wait for more bytes of chunk size line
          String sizeLine = responseOut.substring(pos, lineEnd);
          int semi = sizeLine.indexOf(';');
          if (semi >= 0)
            sizeLine = sizeLine.substring(0, semi);
          sizeLine.trim();
          if (sizeLine.length() == 0) {
            malformed = true;
            break;
          }
          char *endPtr = nullptr;
          long chunkSz = strtol(sizeLine.c_str(), &endPtr, 16);
          if (!endPtr || endPtr == sizeLine.c_str() || *endPtr != '\0' || chunkSz < 0) {
            malformed = true;
            break;
          }
          pos = (size_t)lineEnd + 2;
          if (chunkSz == 0) {
            // Drain optional trailer headers until final CRLF
            if (pos + 2 <= totalLen && responseOut[pos] == '\r' && responseOut[pos + 1] == '\n') {
              sawZeroChunk = true;
              break;
            }
            int trEnd = responseOut.indexOf("\r\n\r\n", pos);
            if (trEnd >= 0) {
              sawZeroChunk = true;
              break;
            }
            break; // Wait for end of trailer
          }
          if (pos + (size_t)chunkSz + 2 > totalLen)
            break; // Wait for full chunk payload + CRLF
          if (responseOut[pos + (size_t)chunkSz] != '\r' ||
              responseOut[pos + (size_t)chunkSz + 1] != '\n') {
            malformed = true;
            break;
          }
          pos += (size_t)chunkSz + 2;
        }
        if (malformed) {
          Serial.println("[STT] WARN: malformed HTTP chunked response size");
          completeBody = false;
          break;
        }
        if (sawZeroChunk) {
          completeBody = true;
          break;
        }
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
    vTaskDelay(1);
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

static bool sttSendReplayPayload(WiFiClientSecure &client, const SttCfg &cfg,
                                 const String &host, const String &path,
                                 const int16_t *pcm, size_t count,
                                 bool keepAlive) {
  const String boundary = sttMakeBoundary();
  String part1, part2, ending;
  sttBuildMultipartParts(cfg, boundary, part1, part2, ending);
  size_t pcmBytes = count * sizeof(int16_t);
  size_t totalLen = part1.length() + 44 + pcmBytes + part2.length() + ending.length();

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
           "Content-Length: " + String((unsigned long)totalLen) + "\r\n" +
           "Connection: " + String(keepAlive ? "keep-alive" : "close") + "\r\n\r\n";

  if (!clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) ||
      !clientWriteAll(client, (const uint8_t *)part1.c_str(), part1.length())) {
    return false;
  }

  uint8_t wav[44];
  makeWavHeader(wav, (uint32_t)pcmBytes);
  if (!clientWriteAll(client, wav, 44)) {
    return false;
  }

  const uint8_t *rawBytes = (const uint8_t *)pcm;
  size_t off = 0;
  while (off < pcmBytes) {
    if (cancelRequest)
      return false;
    size_t chunk = min((size_t)2048, pcmBytes - off);
    if (!clientWriteAll(client, rawBytes + off, chunk)) {
      return false;
    }
    off += chunk;
    serviceUi();
  }

  if (!clientWriteAll(client, (const uint8_t *)part2.c_str(), part2.length()) ||
      !clientWriteAll(client, (const uint8_t *)ending.c_str(), ending.length())) {
    return false;
  }
  client.flush();
  return true;
}

int sttUploadReplay(const SttCfg &cfg, const String &host,
                    const String &path, const int16_t *pcm,
                    size_t count, String &responseOut,
                    String &retryAfterOut) {
  // Primary Gnani reuses warm s_sttTls under lock with keep-alive; fallback stays fresh + Connection: close
  if (cfg.isGnani()) {
    extern bool gnaniGateAcquire(const char *holder, uint32_t maxWaitMs);
    extern void gnaniGateRelease(const char *holder);
    struct SttGnaniGateGuard {
      bool held = false;
      SttGnaniGateGuard() { held = gnaniGateAcquire("stt", 15000UL); }
      ~SttGnaniGateGuard() {
        if (held)
          gnaniGateRelease("stt");
      }
    } sttGateGuard;
    SemaphoreHandle_t mux = getSttTlsMux();
    uint32_t muxWaitStart = millis();
    bool gotMux = false;
    while (mux && !cancelRequest &&
           (uint32_t)(millis() - muxWaitStart) < 6000UL) {
      if (xSemaphoreTake(mux, pdMS_TO_TICKS(250)) == pdTRUE) {
        gotMux = true;
        break;
      }
      serviceUi();
    }
    uint32_t muxWaitedMs = (uint32_t)(millis() - muxWaitStart);
    if (muxWaitedMs > 250UL || !gotMux) {
      Serial.printf("[STT] mux wait_ms=%lu outcome=%s\n",
                    (unsigned long)muxWaitedMs,
                    gotMux ? "acquired" : "timeout_no_fallback");
    }
    if (!gotMux) {
      return 0;
    }
    {
      bool reused = false;
      uint32_t now = millis();
      uint32_t idleMs = (s_sttTls.lastUsedAt != 0)
                            ? (uint32_t)(now - s_sttTls.lastUsedAt)
                            : 0UL;
      uint32_t connectMs = 0;
      if (s_sttTls.host == host && s_sttTls.client.connected() &&
          s_sttTls.client.available() == 0 &&
          s_sttTls.lastUsedAt != 0 &&
          idleMs <= KIWI_GNANI_TLS_IDLE_REFRESH_MS) {
        reused = true;
      } else {
        s_sttTls.reset();
        if (!ensureDns(host)) {
          xSemaphoreGive(mux);
          return 0;
        }
        s_sttTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
        s_sttTls.client.setTimeout(8000);
        s_sttTls.client.setHandshakeTimeout(8);
        s_sttTls.client.setNoDelay(true);
        uint32_t t0 = millis();
        if (!tlsConnect(s_sttTls.client, host, "STT")) {
          s_sttTls.reset();
          xSemaphoreGive(mux);
          return 0;
        }
        connectMs = millis() - t0;
        s_sttTls.host = host;
      }
      Serial.printf("[TLS] path=gnani_stt idle_ms=%lu action=%s\n",
                    (unsigned long)idleMs, reused ? "reuse" : "refresh");
      Serial.printf("[STT] tls reused=%d connect=%lums idle=%lums\n",
                    reused ? 1 : 0, (unsigned long)connectMs,
                    (unsigned long)idleMs);

      bool sent = sttSendReplayPayload(s_sttTls.client, cfg, host, path, pcm, count, true);
      int status = 0;
      bool keptAlive = false;
      if (sent) {
        status = sttReadHttpResponse(s_sttTls.client, "STT", responseOut,
                                     retryAfterOut, true, &keptAlive,
                                     reused ? 4000UL : 12000UL);
      }
      if (keptAlive && status == 200 && !cancelRequest) {
        s_sttTls.lastUsedAt = millis();
      } else {
        s_sttTls.reset();
      }

      // If reused socket dropped silently, retry ONCE on fresh TLS
      if (reused && (!sent || status == 0) && !cancelRequest) {
        Serial.println("[STT] Warm socket dropped -> retrying fresh TLS");
        if (ensureDns(host)) {
          s_sttTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
          s_sttTls.client.setTimeout(8000);
          s_sttTls.client.setHandshakeTimeout(8);
          s_sttTls.client.setNoDelay(true);
          uint32_t t0 = millis();
          if (tlsConnect(s_sttTls.client, host, "STT")) {
            connectMs = millis() - t0;
            s_sttTls.host = host;
            Serial.printf("[STT] tls reused=0 connect=%lums idle=0ms\n",
                          (unsigned long)connectMs);
            if (sttSendReplayPayload(s_sttTls.client, cfg, host, path, pcm, count, true)) {
              keptAlive = false;
              status = sttReadHttpResponse(s_sttTls.client, "STT", responseOut,
                                           retryAfterOut, true, &keptAlive, 12000UL);
              if (keptAlive && status == 200 && !cancelRequest) {
                s_sttTls.lastUsedAt = millis();
              } else {
                s_sttTls.reset();
              }
            } else {
              s_sttTls.reset();
              status = 0;
            }
          } else {
            s_sttTls.reset();
          }
        }
      }
      xSemaphoreGive(mux);
      return status;
    }
  }

  // Fallback / non-Gnani providers: always fresh TLS + Connection: close
  if (!ensureDns(host))
    return 0;
  WiFiClientSecure fbClient;
  fbClient.setCACert(kiwiRootCasForHost(host.c_str()));
  fbClient.setTimeout(8000);
  fbClient.setHandshakeTimeout(8);
  uint32_t t0 = millis();
  if (!tlsConnect(fbClient, host, "STT-FB"))
    return 0;
  Serial.printf("[STT] tls reused=0 connect=%lums idle=0ms\n",
                (unsigned long)(millis() - t0));
  if (!sttSendReplayPayload(fbClient, cfg, host, path, pcm, count, false)) {
    fbClient.stop();
    return 0;
  }
  return sttReadHttpResponse(fbClient, "STT-FB", responseOut, retryAfterOut);
}

