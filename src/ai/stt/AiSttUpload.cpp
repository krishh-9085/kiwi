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

SttCfg resolveStt() {
  if (sttProvider != "groq" && sttProvider != "sarvam") {
    Serial.printf("[STT] WARN: unknown provider '%s', falling back to sarvam\n",
                  sttProvider.c_str());
  }
  return resolveSttByProvider(sttProvider == "groq");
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
  altOut = resolveSttByProvider(primary.sarvam);
  if (!altOut.key.length())
    return false;
  return parseUrl(altOut.url, altHost, altPath);
}

void sttBuildMultipartParts(const SttCfg &cfg, const String &boundary,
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
    String sttPrompt =
        "Hey Kiwi, Kiwi, Kiwi, Alexa, suno, kya haal hai, mausam, time, gaana chalao, reminder";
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

int sttUploadReplay(const SttCfg &cfg, const String &host,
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

  const String boundary = sttMakeBoundary();
  String part1, part2, ending;
  sttBuildMultipartParts(cfg, boundary, part1, part2, ending);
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
  return sttReadHttpResponse(fbClient, "STT-FB", responseOut, retryAfterOut);
}

