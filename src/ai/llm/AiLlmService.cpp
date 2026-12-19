#include "ai/llm/AiLlmService.h"

#include "ai/shared/AiTransport.h"

#include "ai/llm/AiChatHistory.h"

#include "core/Timing.h"

#include "ai/shared/AiTextTools.h"

#include "memory/MemoryService.h"

#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"

#include "behavior/interaction/InteractionManager.h"

#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"

#include "integrations/WeatherService.h"
#include "net/WifiManager.h"

#include "web/server/WebPortal.h"

#include <WiFi.h>

#include <HTTPClient.h>

#include <WiFiClientSecure.h>
#include <time.h>


String buildLlmSystemPrompt();

static int findJsonStringValueStart(const String &json, const char *keyName) {
  const size_t keyLen = strlen(keyName);
  const size_t n = json.length();
  size_t i = 0;
  while (i < n) {
    if (json[i] != '"') {
      i++;
      continue;
    }
    i++;
    size_t j = 0;
    bool escaped = false;
    bool matchPossible = true;
    while (i < n) {
      char ch = json[i++];
      if (escaped) {
        escaped = false;
        matchPossible = false;
        continue;
      }
      if (ch == '\\') {
        escaped = true;
        matchPossible = false;
        continue;
      }
      if (ch == '"')
        break;
      if (matchPossible && j < keyLen && ch == keyName[j]) {
        j++;
      } else {
        matchPossible = false;
      }
    }
    if (!matchPossible || j != keyLen)
      continue;

    size_t k = i;
    while (k < n && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' ||
                     json[k] == '\n')) {
      k++;
    }
    if (k < n && json[k] == ':') {
      k++;
      while (k < n && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' ||
                       json[k] == '\n')) {
        k++;
      }
      if (k < n && json[k] == '"') {
        return (int)k;
      }
    }
  }
  return -1;
}

static bool parseHex4At(const char *p, long &out) {
  long val = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    int d = -1;
    if (c >= '0' && c <= '9')
      d = c - '0';
    else if (c >= 'a' && c <= 'f')
      d = 10 + (c - 'a');
    else if (c >= 'A' && c <= 'F')
      d = 10 + (c - 'A');
    else
      return false;
    val = (val << 4) | d;
  }
  out = val;
  return true;
}

static bool extractJsonStringByKey(const String &json, const char *keyName,
                                   String &outVal, size_t reserveHint = 48) {
  int openQuote = findJsonStringValueStart(json, keyName);
  if (openQuote < 0)
    return false;

  int start = openQuote + 1;
  outVal = "";
  outVal.reserve(reserveHint);

  for (int i = start; i < (int)json.length(); i++) {
    char c = json[i];
    if (c == '\\' && i + 1 < (int)json.length()) {
      char next = json[i + 1];
      if (next == '"')
        outVal += '"';
      else if (next == '\\')
        outVal += '\\';
      else if (next == 'n')
        outVal += '\n';
      else if (next == 't')
        outVal += '\t';
      else if (next == 'r') {
      } else if (next == 'u' && i + 5 < (int)json.length()) {
        long cp = 0;
        if (!parseHex4At(json.c_str() + i + 2, cp)) {
          outVal += '\\';
          outVal += next;
          i++;
          continue;
        }
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 11 < (int)json.length() &&
            json[i + 6] == '\\' && json[i + 7] == 'u') {
          long lo = 0;
          if (parseHex4At(json.c_str() + i + 8, lo) &&
              lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            i += 6;
          }
        }
        if (cp < 0x80)
          outVal += (char)cp;
        else if (cp < 0x800) {
          outVal += (char)(0xC0 | (cp >> 6));
          outVal += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
          outVal += (char)(0xE0 | (cp >> 12));
          outVal += (char)(0x80 | ((cp >> 6) & 0x3F));
          outVal += (char)(0x80 | (cp & 0x3F));
        } else {
          outVal += (char)(0xF0 | (cp >> 18));
          outVal += (char)(0x80 | ((cp >> 12) & 0x3F));
          outVal += (char)(0x80 | ((cp >> 6) & 0x3F));
          outVal += (char)(0x80 | (cp & 0x3F));
        }
        i += 5; // loop header executes i++ (+6 total for \uXXXX)
        continue;
      } else {
        outVal += '\\';
        outVal += next;
      }
      i++;
      continue;
    }

    if (c == '"')
      break;

    outVal += c;
  }

  return true;
}

static String extractSseDeltaToken(const String &json, bool preferTextKey) {
  // Gemini SSE uses "text"; OpenAI-compatible SSE (Groq, OpenRouter) uses "content" only
  // so reasoning_details[{"text":...}] is never spoken by TTS.
  String token;
  if (!preferTextKey) {
    if (extractJsonStringByKey(json, "content", token))
      return token;
    return "";
  }
  const char *keys[2] = {"text", "content"};
  for (int k = 0; k < 2; k++) {
    if (extractJsonStringByKey(json, keys[k], token))
      return token;
  }
  return "";
}

static bool hasLengthStopReason(const String &json, bool preferTextKey) {
  String reason;
  if (!extractJsonStringByKey(
          json, preferTextKey ? "finishReason" : "finish_reason", reason, 16))
    return false;
  return reason == "length" || reason == "MAX_TOKENS";
}

static bool isSentenceComplete(const String &s) {
  if (s.length() < 16)
    return false;

  int lastOpen = s.lastIndexOf('[');
  int lastClose = s.lastIndexOf(']');
  if (lastOpen >= 0 && lastOpen > lastClose) {
    return false;
  }

  const size_t len = s.length();
  // Devanagari Purna Viram '।' (UTF-8: 0xE0, 0xA5, 0xA4) at end or before space
  if (len >= 3 && (uint8_t)s[len - 3] == 0xE0 &&
      (uint8_t)s[len - 2] == 0xA5 && (uint8_t)s[len - 1] == 0xA4) {
    return true;
  }

  char last = s[len - 1];
  char prev = (len >= 2) ? s[len - 2] : ' ';

  if (last == '.' || last == '!' || last == '?' || last == '\n') {
    if (last == '.' && isdigit((unsigned char)prev))
      return false;
    return true;
  }

  if (last == ' ') {
    if (len >= 4 && (uint8_t)s[len - 4] == 0xE0 &&
        (uint8_t)s[len - 3] == 0xA5 && (uint8_t)s[len - 2] == 0xA4) {
      return true;
    }
    for (int i = (int)len - 2; i >= 0 && i >= (int)len - 4; i--) {
      char c = s[i];
      if (c == '.' || c == '!' || c == '?') {
        if (c == '.' && i > 0 && isdigit((unsigned char)s[i - 1]))
          return false;
        return true;
      }
    }
  }

  return false;
}

static bool isInsideUnclosedTag(const String &s) {
  int lastOpen = s.lastIndexOf('[');
  int lastClose = s.lastIndexOf(']');
  if (lastOpen >= 0 && lastOpen > lastClose)
    return true;
  int lastLt = s.lastIndexOf('<');
  int lastGt = s.lastIndexOf('>');
  if (lastLt >= 0 && lastLt > lastGt)
    return true;

  static const char *const kScoped[7] = {
      "whisper", "emphasis", "soft", "fast", "slow", "stress", "forceful"};
  int depth = 0;
  for (int i = 0; i < (int)s.length(); i++) {
    if (s[i] != '<')
      continue;
    int gt = s.indexOf('>', i + 1);
    if (gt <= i || (gt - i) > 24)
      continue;
    String tag = s.substring(i + 1, gt);
    tag.trim();
    bool isClose = tag.startsWith("/");
    if (isClose) {
      tag.remove(0, 1);
      tag.trim();
    }
    tag.toLowerCase();
    for (int k = 0; k < 7; k++) {
      if (tag == kScoped[k]) {
        if (!isClose)
          depth++;
        else if (depth > 0)
          depth--;
        break;
      }
    }
    i = gt;
  }
  return depth > 0;
}

static const char *sentenceFlushReason(const String &s, uint32_t chunkAgeMs) {
  if (s.length() < 16)
    return nullptr;
  if (isInsideUnclosedTag(s))
    return nullptr;
  if (isSentenceComplete(s))
    return "sentence";
  const size_t len = s.length();
  char last = s[len - 1];
  char prev = (len >= 2) ? s[len - 2] : '\0';
  if (len >= 48 &&
      ((last == ',' || last == ';' || last == ':') ||
       (last == ' ' && (prev == ',' || prev == ';' || prev == ':')))) {
    return "clause";
  }
  if (last == ' ' && len >= 90) {
    return "len";
  }
  if (last == ' ' && len >= 20 && chunkAgeMs >= 1200UL) {
    return "time";
  }
  return nullptr;
}

static String cleanSentenceForSpeech(const String &s) {

  String out = stripRobotTags(s);

  out.trim();

  if (!out.length())
    return "";

  // Preserve inline mood tags ([curious], [happy], [laughing], etc.) so
  // InteractionManager can dynamically animate each segment on the OLED.
  String cleaned = cleanForSpeech(out, true);
  String spokenOnly = stripAudioCues(cleaned);
  spokenOnly.trim();
  if (!spokenOnly.length())
    return "";

  return cleaned;
}

static String s_lastLlmError = "";

String getLastLlmError() { return s_lastLlmError; }

static String extractUrlHost(const String &url, const char *fallbackHost) {
  String host, path;
  if (parseUrl(url, host, path) && host.length() > 0) {
    return host;
  }
  return String(fallbackHost);
}

static bool isHexChunkSizeLine(const String &s) {
  if (s.length() == 0 || s.length() > 12)
    return false;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == ';')
      return i > 0;
    bool isHex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                 (c >= 'A' && c <= 'F');
    if (!isHex)
      return false;
  }
  return true;
}

static size_t trailingTagPrefixLen(const String &buf, const char *tag) {
  const size_t tLen = strlen(tag);
  const size_t bLen = buf.length();
  const size_t maxKeep = (bLen < tLen - 1) ? bLen : (tLen - 1);
  for (size_t k = maxKeep; k > 0; k--) {
    bool match = true;
    for (size_t j = 0; j < k; j++) {
      if (buf[bLen - k + j] != tag[j]) {
        match = false;
        break;
      }
    }
    if (match)
      return k;
  }
  return 0;
}

struct LlmTlsSession {
  WiFiClientSecure client;
  HTTPClient http;
  String host;
  uint32_t lastUsedAt = 0;

  void reset() {
    http.end();
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};

static LlmTlsSession s_geminiTls;
static SemaphoreHandle_t s_geminiTlsMux = nullptr;
static bool s_geminiHeapLoggedOnce = false;
static std::atomic<bool> s_prewarmInFlight{false};

void initLlmService() {
  if (!s_geminiTlsMux) {
    s_geminiTlsMux = xSemaphoreCreateMutex();
  }
}

static SemaphoreHandle_t getGeminiTlsMutex() {
  if (!s_geminiTlsMux) {
    initLlmService();
  }
  return s_geminiTlsMux;
}

static String processSseStream(HTTPClient &http, WiFiClient *stream,
                               SentenceCallback onSentence,
                               bool preferTextKey,
                               bool *outCleanKeepAlive = nullptr,
                               bool *outTruncated = nullptr,
                               uint32_t reqSentAt = 0,
                               uint32_t *outTtftMs = nullptr) {
  bool anySpokenToStream = false;
  bool gotFirstToken = false;
  if (outCleanKeepAlive)
    *outCleanKeepAlive = false;
  if (outTruncated)
    *outTruncated = false;
  if (outTtftMs)
    *outTtftMs = 0;

  static constexpr size_t kMaxLlmAnswerBytes = 8192;
  String fullAnswer;
  fullAnswer.reserve(2048);
  String currentSentence;
  currentSentence.reserve(256);
  String thinkBuf;
  thinkBuf.reserve(64);
  String line;
  line.reserve(1024);
  String chunkLenLine;
  chunkLenLine.reserve(16);

  bool inThink = false;
  bool isSSE = false;
  bool headerChunked =
      http.header("Transfer-Encoding").equalsIgnoreCase("chunked");
  bool isChunked = headerChunked;
  bool autoDetectPending = !headerChunked;
  long chunkLeft = 0;
  bool chunkSkipTrailerCrlf = false;
  bool sawFirstLine = false;
  bool cleanEof = false;
  bool hitLengthCap = false;

  bool sawDone = false;
  bool sawFinishReason = false;
  uint32_t sawDoneAt = 0;
  uint32_t tStart = millis();
  uint32_t chunkFirstTokenAt = 0;
  const uint32_t totalDeadlineStart = tStart;

  auto emitDeltaText = [&](const String &txt) -> bool {
    if (!txt.length() || fullAnswer.length() >= kMaxLlmAnswerBytes)
      return true;
    size_t room = kMaxLlmAnswerBytes - fullAnswer.length();
    String slice = (txt.length() > room) ? txt.substring(0, room) : txt;
    fullAnswer += slice;
    if (onSentence) {
      for (size_t i = 0; i < slice.length(); i++) {
        char ch = slice[i];
        if (currentSentence.length() == 0) {
          chunkFirstTokenAt = millis();
        }
        currentSentence += ch;
        if (ch == ' ' || ch == '\n' || ch == '.' || ch == '!' ||
            ch == '?' || ch == ',' || ch == ';' || ch == ':' ||
            ((uint8_t)ch == 0xA4 && currentSentence.length() >= 3)) {
          uint32_t ageMs = (chunkFirstTokenAt != 0)
                               ? (uint32_t)(millis() - chunkFirstTokenAt)
                               : 0;
          const char *reason = sentenceFlushReason(currentSentence, ageMs);
          if (reason != nullptr) {
            if (cancelRequest)
              return false;
            String toSpeak = cleanSentenceForSpeech(currentSentence);
            if (toSpeak.length() > 0) {
              Serial.printf("[STREAM] flush reason=%s len=%u\n", reason,
                            (unsigned)toSpeak.length());
              anySpokenToStream = true;
              onSentence(toSpeak, false);
              tStart = millis(); // Exclude synchronous TTS speech time from idle timeout
              if (cancelRequest)
                return false;
            }
            currentSentence = "";
            chunkFirstTokenAt = 0;
          }
        }
      }
    }
    return true;
  };

  auto handleSseLine = [&](const String &rawLine) -> bool {
    if (sawDone)
      return isChunked;
    String ln = rawLine;
    ln.trim();
    if (ln.length() == 0)
      return true;
    if (ln.startsWith("data:")) {
      isSSE = true;
      String payload = ln.substring(5);
      payload.trim();
      if (payload == "[DONE]") {
        sawDone = true;
        sawDoneAt = millis();
        return isChunked;
      }
      if (hasLengthStopReason(payload, preferTextKey)) {
        hitLengthCap = true;
      }
      if (payload.indexOf(preferTextKey ? "\"finishReason\"" : "\"finish_reason\"") >= 0) {
        sawFinishReason = true;
      }
      // Skip Gemini internal thinking parts if a model emits "thought": true
      if (preferTextKey &&
          (payload.indexOf("\"thought\":true") >= 0 ||
           payload.indexOf("\"thought\": true") >= 0)) {
        return true;
      }
      String delta = extractSseDeltaToken(payload, preferTextKey);
      if (delta.length() > 0) {
        if (!gotFirstToken) {
          gotFirstToken = true;
          if (outTtftMs && reqSentAt > 0) {
            *outTtftMs = millis() - reqSentAt;
          }
        }
        thinkBuf += delta;
        while (thinkBuf.length() > 0) {
          if (!inThink) {
            int startIdx = thinkBuf.indexOf("<think>");
            if (startIdx >= 0) {
              if (startIdx > 0 && !emitDeltaText(thinkBuf.substring(0, startIdx)))
                return false;
              thinkBuf.remove(0, startIdx + 7);
              inThink = true;
            } else {
              size_t keep = trailingTagPrefixLen(thinkBuf, "<think>");
              size_t emitLen = thinkBuf.length() - keep;
              if (emitLen > 0) {
                if (!emitDeltaText(thinkBuf.substring(0, emitLen)))
                  return false;
                thinkBuf.remove(0, emitLen);
              }
              break;
            }
          } else {
            int endIdx = thinkBuf.indexOf("</think>");
            if (endIdx >= 0) {
              thinkBuf.remove(0, endIdx + 8);
              inThink = false;
            } else {
              size_t keep = trailingTagPrefixLen(thinkBuf, "</think>");
              if (thinkBuf.length() > keep) {
                thinkBuf.remove(0, thinkBuf.length() - keep);
              }
              break;
            }
          }
        }
      }
    } else if (!isSSE &&
               (fullAnswer.length() > 0 || ln.startsWith("{") ||
                ln.startsWith("[")) &&
               fullAnswer.length() < kMaxLlmAnswerBytes) {
      size_t room = kMaxLlmAnswerBytes - fullAnswer.length();
      fullAnswer += (ln.length() > room) ? ln.substring(0, room) : ln;
    }
    return true;
  };

  uint8_t sseBuf[256];
  bool stopLoop = false;
  while (!stopLoop && (uint32_t)(millis() - tStart) < 20000 &&
         (uint32_t)(millis() - totalDeadlineStart) < 90000) {
    if (cancelRequest)
      break;
    if (sawDone && (!isChunked || millis() - sawDoneAt >= 30))
      break;
    if (!http.connected() && (!stream || !stream->available())) {
      // Unexpected disconnect: do NOT mark cleanEof = true for SSE streams!
      break;
    }

    int avail = stream ? stream->available() : 0;
    if (avail > 0) {
      int nr = stream->read(sseBuf, avail < (int)sizeof(sseBuf) ? avail
                                                                : (int)sizeof(sseBuf));
      if (nr > 0) {
        tStart = millis();
        lastProgressAt = tStart;
      }
      for (int bi = 0; bi < nr && !stopLoop; bi++) {
        char ch = (char)sseBuf[bi];

        if (isChunked) {
          if (chunkLeft == 0) {
            if (chunkSkipTrailerCrlf) {
              if (ch == '\r')
                continue;
              if (ch == '\n') {
                chunkSkipTrailerCrlf = false;
                continue;
              }
              chunkSkipTrailerCrlf = false;
            }
            if (ch == '\r')
              continue;
            if (ch == '\n') {
              chunkLenLine.trim();
              if (chunkLenLine.length() == 0)
                continue;
              long sz = strtol(chunkLenLine.c_str(), NULL, 16);
              chunkLenLine = "";
              if (sz <= 0) {
                cleanEof = true;
                stopLoop = true;
                break;
              }
              chunkLeft = sz;
            } else if (chunkLenLine.length() < 16) {
              chunkLenLine += ch;
            }
            continue;
          }
          chunkLeft--;
          if (chunkLeft == 0) {
            chunkSkipTrailerCrlf = true;
          }
        }

        if (ch == '\n') {
          if (autoDetectPending && !sawFirstLine) {
            String trimmedFirst = line;
            trimmedFirst.trim();
            if (trimmedFirst.length() > 0) {
              sawFirstLine = true;
              autoDetectPending = false;
              if (isHexChunkSizeLine(trimmedFirst)) {
                isChunked = true;
                long sz = strtol(trimmedFirst.c_str(), NULL, 16);
                line = "";
                if (sz <= 0) {
                  cleanEof = true;
                  stopLoop = true;
                  break;
                }
                chunkLeft = sz;
                continue;
              }
            }
          }
          bool cont = handleSseLine(line);
          line = "";
          if (!cont) {
            stopLoop = true;
            break;
          }
          tStart = millis();
        } else if (ch != '\r') {
          if (line.length() < 4096)
            line += ch;
        }
      }
    } else {
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }

  // Consume trailing "\r\n" after chunked "0\r\n" so socket drains cleanly
  if (cleanEof && isChunked && stream) {
    uint32_t drainEnd = millis() + 20;
    while (millis() < drainEnd) {
      int av = stream->available();
      if (av > 0) {
        while (av-- > 0)
          stream->read();
        break;
      }
      if (!http.connected())
        break;
      yield();
    }
  }

  if (cancelRequest) {
    if (stream)
      stream->stop();
    return "";
  }

  if (!isSSE) {
    if (line.length() > 0)
      handleSseLine(line);
    if (!fullAnswer.length())
      return "";
    if (hasLengthStopReason(fullAnswer, preferTextKey))
      hitLengthCap = true;
    String ans = jsonTextField(fullAnswer, preferTextKey ? "text" : "content");
    if (!ans.length())
      ans = jsonTextField(fullAnswer, preferTextKey ? "content" : "text");
    if (!ans.length()) {
      Serial.println("[LLM] Non-SSE response missing text/content field; rejecting.");
      if (stream)
        stream->stop();
      return "";
    }
    if (ans.length() > kMaxLlmAnswerBytes)
      ans = utf8Truncate(ans, kMaxLlmAnswerBytes);
    String toSpeak = cleanSentenceForSpeech(ans);
    if (toSpeak.length() > 0 && onSentence) {
      onSentence(toSpeak, true);
    }
    if (outTruncated)
      *outTruncated = hitLengthCap;
    return ans;
  }

  // SSE path: require proper stream completion, unless sentences were already spoken to user
  if (!sawDone && !cleanEof &&
      !(sawFinishReason && fullAnswer.length() > 0 && !http.connected())) {
    if (anySpokenToStream && fullAnswer.length() > 0) {
      Serial.println("[LLM] SSE stream ended after partial speech; keeping spoken reply.");
      if (stream)
        stream->stop();
      return fullAnswer;
    }
    Serial.println("[LLM] SSE stream disconnected before completion; dropping partial fragment.");
    if (stream)
      stream->stop();
    return "";
  }

  if (line.length() > 0 && !sawDone) {
    handleSseLine(line);
  }
  if (!inThink && thinkBuf.length() > 0) {
    emitDeltaText(thinkBuf);
    thinkBuf = "";
  }

  if (currentSentence.length() > 0) {
    String toSpeak = cleanSentenceForSpeech(currentSentence);
    if (toSpeak.length() > 0 && onSentence) {
      onSentence(toSpeak, true);
    }
  }

  if (hitLengthCap) {
    Serial.println("[LLM] Warning: response hit provider token limit.");
  }
  if (outTruncated)
    *outTruncated = hitLengthCap;
  if (outCleanKeepAlive) {
    *outCleanKeepAlive =
        cleanEof && (!stream || stream->available() == 0) && !cancelRequest;
  }

  return fullAnswer;
}

static String executeLlmStreamingPost(const char *tag, const String &endpoint,
                                      const String &host, const char *authHeaderName,
                                      const String &authHeaderValue, const String &body,
                                      SentenceCallback onSentence, bool preferTextKey,
                                      int errRespMaxLen, bool logBadUrl,
                                      bool logRateLimit, bool *outTruncated,
                                      int *outStatusCode = nullptr,
                                      bool singleAttempt = false) {
  if (outTruncated)
    *outTruncated = false;
  if (outStatusCode)
    *outStatusCode = -1;
  ensureDns(host);

  const bool isGeminiPersist = (strcmp(tag, "GEMINI") == 0);
  SemaphoreHandle_t tlsMux = isGeminiPersist ? getGeminiTlsMutex() : nullptr;
  bool tlsLocked = false;
  if (tlsMux) {
    tlsLocked = (xSemaphoreTake(tlsMux, pdMS_TO_TICKS(15000)) == pdTRUE);
    if (!tlsLocked) {
      Serial.println("[GEMINI] TLS mutex busy.");
      return "";
    }
  }

  WiFiClientSecure localClient;
  HTTPClient localHttp;
  WiFiClientSecure *activeClient =
      isGeminiPersist ? &s_geminiTls.client : &localClient;
  HTTPClient &http = isGeminiPersist ? s_geminiTls.http : localHttp;

  String fullAns;
  String resp;
  int code = -1;
  uint32_t t0 = millis();
  const int maxAttempts = singleAttempt ? 1 : 2;

  for (int attempt = 0; attempt < maxAttempts && !cancelRequest; attempt++) {
    bool canReuse = false;
    uint32_t connectMs = 0;
    if (isGeminiPersist) {
      canReuse = (attempt == 0) && (s_geminiTls.host == host) &&
                 (s_geminiTls.lastUsedAt != 0) &&
                 s_geminiTls.client.connected() &&
                 (s_geminiTls.client.available() == 0);
      if (!canReuse) {
        s_geminiTls.reset();
        s_geminiTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
      }
    } else {
      localHttp.end();
      localClient.stop();
      localClient.setCACert(kiwiRootCasForHost(host.c_str()));
    }

    uint16_t readTimeoutMs = singleAttempt ? 5000 : (canReuse ? 6000 : 10000);
    int32_t connTimeoutMs = singleAttempt ? 3500 : 5000;
    activeClient->setTimeout(readTimeoutMs);
    activeClient->setHandshakeTimeout(singleAttempt ? 5 : 8);
    activeClient->setNoDelay(true);

    if (isGeminiPersist && !canReuse) {
      uint32_t heapBefore = ESP.getFreeHeap();
      uint32_t c0 = millis();
      bool connOk = s_geminiTls.client.connect(host.c_str(), 443);
      connectMs = millis() - c0;
      if (!connOk) {
        s_geminiTls.reset();
        Serial.printf("[GEMINI] Connect failed in %lums (try %d)\n",
                      (unsigned long)connectMs, attempt + 1);
        if (attempt + 1 < maxAttempts && !cancelRequest) {
          ensureDns(host);
          waitMs(200, []() -> bool { return (bool)cancelRequest; });
          continue;
        }
        break;
      }
      uint32_t heapAfter = ESP.getFreeHeap();
      if (!s_geminiHeapLoggedOnce) {
        s_geminiHeapLoggedOnce = true;
        Serial.printf("[GEMINI] TLS heapBefore=%u heapAfter=%u cost=%d bytes\n",
                      (unsigned)heapBefore, (unsigned)heapAfter,
                      (int)heapBefore - (int)heapAfter);
      }
      s_geminiTls.host = host;
      s_geminiTls.lastUsedAt = millis();
    }

    http.setReuse(isGeminiPersist);
    http.setTimeout(readTimeoutMs);
    http.setConnectTimeout(connTimeoutMs);

    if (!http.begin(*activeClient, endpoint)) {
      Serial.printf("[%s] Bad URL.\n", tag);
      if (logBadUrl) {
        addTerminalLog(String("[") + tag + "] Error: Could not connect to endpoint " +
                       endpoint);
      }
      if (isGeminiPersist)
        s_geminiTls.reset();
      else
        localClient.stop();
      if (tlsLocked)
        xSemaphoreGive(tlsMux);
      return "";
    }

    const char *sseHdrs[] = {"Transfer-Encoding", "Retry-After"};
    http.collectHeaders(sseHdrs, 2);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Connection", isGeminiPersist ? "keep-alive" : "close");
    http.addHeader(authHeaderName, authHeaderValue);

    uint32_t reqSentAt = millis();
    uint32_t ttftMs = 0;
    code = http.POST(body);
    if (code == 200) {
      WiFiClient *stream = http.getStreamPtr();
      bool cleanKeepAlive = false;
      fullAns = processSseStream(http, stream, onSentence, preferTextKey,
                                 &cleanKeepAlive, outTruncated, reqSentAt,
                                 &ttftMs);
      uint32_t totalMs = millis() - reqSentAt;
      http.end();
      if (isGeminiPersist) {
        if (cleanKeepAlive && fullAns.length() > 0 && !cancelRequest &&
            s_geminiTls.client.connected() &&
            s_geminiTls.client.available() == 0) {
          s_geminiTls.host = host;
          s_geminiTls.lastUsedAt = millis();
        } else {
          s_geminiTls.reset();
        }
        Serial.printf(
            "[GEMINI] reused=%d connect=%lums ttft=%lums total=%lums ansLen=%u\n",
            canReuse ? 1 : 0, (unsigned long)connectMs, (unsigned long)ttftMs,
            (unsigned long)totalMs, (unsigned)fullAns.length());
      }
      break;
    }

    resp = http.getString();
    if ((int)resp.length() > errRespMaxLen)
      resp = resp.substring(0, errRespMaxLen);
    String retryAfter = http.header("Retry-After");
    http.end();
    if (isGeminiPersist)
      s_geminiTls.reset();
    else
      localClient.stop();

    if (logRateLimit && code == 429 && retryAfter.length() > 0) {
      addTerminalLog(String("[") + tag + "] Rate limited (429), Retry-After: " +
                     retryAfter + "s");
    }
    if (code >= 0)
      break;
    ensureDns(host);
    if (!canReuse) {
      waitMs(200, []() -> bool { return (bool)cancelRequest; });
    }
  }

  if (tlsLocked)
    xSemaphoreGive(tlsMux);

  if (outStatusCode)
    *outStatusCode = code;
  Serial.printf("[%s] HTTP %d in %.1fs, ansLen=%u, heap=%u\n", tag, code,
                (millis() - t0) / 1000.0f, (unsigned)fullAns.length(),
                (unsigned)ESP.getFreeHeap());

  if (code != 200) {
    s_lastLlmError = String(tag) + " HTTP " + String(code);
    if (resp.length() > 0) {
      String msg = jsonTextField(resp, "message");
      if (!msg.length())
        msg = resp;
      msg.trim();
      if (msg.length() > 110)
        msg = msg.substring(0, 110);
      if (msg.length() > 0)
        s_lastLlmError += ": " + msg;
    }
    Serial.printf("[%s] HTTP %d: %s\n", tag, code, resp.c_str());
    addTerminalLog(String("[") + tag + "] Error HTTP " + String(code) + ": " + resp);
    return "";
  }

  if (fullAns.length() == 0) {
    s_lastLlmError = String(tag) + " empty answer";
    addTerminalLog(String("[") + tag + "] Warning: Empty answer received.");
  } else {
    s_lastLlmError = "";
  }

  return fullAns;
}

// ============================================================

static int collectRecentPromptHistory(int *outIndices, int maxTurns,
                                      size_t maxTotalChars) {
  String activePersona = normalizePersonalityMode(personalityMode);
  int rev[MAX_CHAT_HISTORY];
  int count = 0;
  size_t totalChars = 0;
  for (int i = chatHistoryCount - 1; i >= 0 && count < maxTurns; i--) {
    if (chatHistory[i].persona.length() > 0 &&
        chatHistory[i].persona != activePersona) {
      continue;
    }
    size_t turnLen =
        chatHistory[i].question.length() + chatHistory[i].answer.length();
    if (count > 0 && totalChars + turnLen > maxTotalChars)
      break;
    rev[count++] = i;
    totalChars += turnLen;
  }
  for (int k = 0; k < count; k++) {
    outIndices[k] = rev[count - 1 - k];
  }
  return count;
}

static float getPersonalityTemperature() {
  String norm = normalizePersonalityMode(personalityMode);
  if (norm == "serious")
    return 0.3f;
  if (norm == "cute")
    return 0.8f;
  if (norm == "funny" || norm == "savage")
    return 0.9f;
  return 0.7f; // friendly, custom, or default
}

static constexpr uint32_t kDeadLlmModelTtlMs = 10UL * 60UL * 1000UL;
struct DeadLlmEntry {
  String key;
  uint32_t markedAt = 0;
};
static DeadLlmEntry s_deadLlmModels[12];
static int s_deadLlmCount = 0;

static bool isDeadLlmModel(const char *prov, const String &model) {
  if (!prov || model.length() == 0)
    return false;
  String key = String(prov) + ":" + model;
  uint32_t now = millis();
  for (int i = 0; i < s_deadLlmCount; i++) {
    if (s_deadLlmModels[i].key == key) {
      if ((uint32_t)(now - s_deadLlmModels[i].markedAt) < kDeadLlmModelTtlMs) {
        return true;
      }
      return false;
    }
  }
  return false;
}

static void markDeadLlmModel(const char *prov, const String &model) {
  if (!prov || model.length() == 0)
    return;
  String key = String(prov) + ":" + model;
  uint32_t now = millis();
  for (int i = 0; i < s_deadLlmCount; i++) {
    if (s_deadLlmModels[i].key == key) {
      s_deadLlmModels[i].markedAt = now;
      return;
    }
  }
  if (s_deadLlmCount < 12) {
    s_deadLlmModels[s_deadLlmCount++] = {key, now};
    Serial.printf("[LLM] Marked dead model (TTL 10m, 404): %s\n", key.c_str());
  }
}

void clearDeadLlmModels() {
  if (s_deadLlmCount > 0) {
    s_deadLlmCount = 0;
    Serial.println("[LLM] Cleared dead-model cache");
  }
}

static String askGeminiInternal(const String &question, SentenceCallback onSentence,
                                bool includeHistory, bool *outTruncated,
                                bool singleAttempt = false) {
  if (outTruncated)
    *outTruncated = false;

  String key = llmKey;
  if (!key.length()) {
    Serial.println("[GEMINI] No API key.");
    return "";
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GEMINI] No Wi-Fi.");
    return "";
  }

  String sys = buildLlmSystemPrompt();

  String body;
  body.reserve(4096U);
  body = "{\"contents\":[";

  if (includeHistory) {
    int histIdx[4];
    int nHist = collectRecentPromptHistory(histIdx, 4, 1400U);
    for (int k = 0; k < nHist; k++) {
      int i = histIdx[k];
      body += "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
              jsonEscape(chatHistory[i].question.toString()) + "\"}]},";
      body += "{\"role\":\"model\",\"parts\":[{\"text\":\"" +
              jsonEscape(chatHistory[i].answer.toString()) + "\"}]},";
    }
  }

  auto geminiThinkingLevelForModel = [](const String &mLow) -> const char * {
    if (mLow.startsWith("gemini-3.5-flash-lite") ||
        mLow.startsWith("gemini-3.1-flash-lite")) {
      return "minimal";
    }
    if (mLow.startsWith("gemini-4-") || mLow.startsWith("gemini-3.8-flash") ||
        mLow.startsWith("gemini-")) {
      return "low";
    }
    return nullptr;
  };

  auto buildGeminiBody = [&](const String &m, String &outBodyWithThink,
                             String &outPlainBody) {
    String mLow = m;
    mLow.toLowerCase();
    String tCfg = "";
    const char *thinkLevel = geminiThinkingLevelForModel(mLow);
    if (thinkLevel != nullptr) {
      tCfg = String(",\"thinkingConfig\":{\"thinkingLevel\":\"") + thinkLevel + "\"}";
    } else if (mLow.indexOf("thinking") >= 0 || mLow.indexOf("latest") >= 0) {
      tCfg = ",\"thinkingConfig\":{\"thinkingBudget\":0}";
    }
    String prefix = body + "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
                    jsonEscape(question) +
                    "\"}]}],"
                    "\"systemInstruction\":{\"parts\":[{\"text\":\"" +
                    jsonEscape(sys) +
                    "\"}]},"
                    "\"generationConfig\":{\"maxOutputTokens\":" +
                    String(LLM_MAX_TOKENS) + ",\"temperature\":" +
                    String(getPersonalityTemperature(), 1);
    outBodyWithThink = prefix + tCfg + "}}";
    outPlainBody = prefix + "}}";
  };

  auto isDeadGeminiModel = [&](const String &m) -> bool {
    return isDeadLlmModel("GEMINI", m);
  };
  auto markDeadGeminiModel = [&](const String &m) {
    markDeadLlmModel("GEMINI", m);
  };

  auto runGeminiModel = [&](const String &m, int &outStatus) -> String {
    if (isDeadGeminiModel(m)) {
      outStatus = 404;
      return "";
    }
    String targetEp = llmEndpoint;
    if (targetEp == DEFAULT_LLM_URL ||
        targetEp.indexOf("generativelanguage.googleapis.com") >= 0) {
      targetEp = "https://generativelanguage.googleapis.com/v1beta/models/" +
                 m + ":streamGenerateContent?alt=sse";
    } else if (targetEp.indexOf(":streamGenerateContent") < 0) {
      targetEp.replace(":generateContent", "");
      targetEp += ":streamGenerateContent?alt=sse";
    }
    String host = extractUrlHost(targetEp, "generativelanguage.googleapis.com");
    String bodyWithThink, plainBody;
    buildGeminiBody(m, bodyWithThink, plainBody);
    outStatus = -1;
    String ans = executeLlmStreamingPost(
        "GEMINI", targetEp, host, "x-goog-api-key", key, bodyWithThink,
        onSentence, true, 200, false, false, outTruncated, &outStatus,
        singleAttempt);
    if (outStatus == 404) {
      markDeadGeminiModel(m);
      return "";
    }
    if (!singleAttempt && outStatus == 400 &&
        bodyWithThink.length() != plainBody.length() && !cancelRequest) {
      ans = executeLlmStreamingPost(
          "GEMINI", targetEp, host, "x-goog-api-key", key, plainBody,
          onSentence, true, 200, false, false, outTruncated, &outStatus,
          false);
      if (outStatus == 404) {
        markDeadGeminiModel(m);
        return "";
      }
    }
    return ans;
  };

  String model = llmModel;
  model.trim();
  if (!model.length())
    model = DEFAULT_LLM_MODEL;

  int statusCode = -1;
  String out = runGeminiModel(model, statusCode);
  if (!singleAttempt && (statusCode == 404 || statusCode == 400) &&
      !cancelRequest &&
      llmEndpoint.indexOf("generativelanguage.googleapis.com") >= 0) {
    static const char *const kGeminiFallbacks[] = {"gemini-3.5-flash-lite",
                                                   "gemini-3.1-flash-lite",
                                                   "gemini-3.8-flash"};
    for (const char *fb : kGeminiFallbacks) {
      if (cancelRequest || model == fb || isDeadGeminiModel(fb))
        continue;
      int fbStatus = -1;
      String fbOut = runGeminiModel(String(fb), fbStatus);
      if (fbOut.length() > 0) {
        return fbOut;
      }
    }
  }
  return out;
}

static String askOpenAiCompatInternal(const char *tag, const String &endpoint,
                                      const char *defaultHost, const String &key,
                                      const String &model,
                                      const String &extraJsonFields,
                                      const String &question,
                                      SentenceCallback onSentence,
                                      bool includeHistory, bool *outTruncated,
                                      int *outStatusCode = nullptr) {
  if (outTruncated)
    *outTruncated = false;
  if (outStatusCode)
    *outStatusCode = -1;
  if (isDeadLlmModel(tag, model)) {
    if (outStatusCode)
      *outStatusCode = 404;
    return "";
  }

  if (!key.length()) {
    Serial.printf("[%s] No API key.\n", tag);
    addTerminalLog(String("[") + tag + "] Error: No API key set in Web Portal!");
    return "";
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[%s] No Wi-Fi.\n", tag);
    addTerminalLog(String("[") + tag + "] Error: Wi-Fi disconnected!");
    return "";
  }

  String sys = buildLlmSystemPrompt();

  auto buildOpenAiBody = [&](bool includeTemp) -> String {
    String b;
    b.reserve(4096U);
    b = "{\"model\":\"" + jsonEscape(model) +
        "\",\"messages\":["
        "{\"role\":\"system\",\"content\":\"" +
        jsonEscape(sys) + "\"}";

    if (includeHistory) {
      int histIdx[4];
      int nHist = collectRecentPromptHistory(histIdx, 4, 1400U);
      for (int k = 0; k < nHist; k++) {
        int i = histIdx[k];
        b += ",{\"role\":\"user\",\"content\":\"" +
             jsonEscape(chatHistory[i].question.toString()) + "\"}";
        b += ",{\"role\":\"assistant\",\"content\":\"" +
             jsonEscape(chatHistory[i].answer.toString()) + "\"}";
      }
    }

    b += ",{\"role\":\"user\",\"content\":\"" + jsonEscape(question) +
         "\"}],\"max_tokens\":" + String(LLM_MAX_TOKENS);
    if (includeTemp) {
      b += ",\"temperature\":" + String(getPersonalityTemperature(), 1);
    }
    b += ",\"top_p\":0.95";
    if (extraJsonFields.length() > 0) {
      b += extraJsonFields;
    }
    b += ",\"stream\":true}";
    return b;
  };

  String host = extractUrlHost(endpoint, defaultHost);
  String body = buildOpenAiBody(true);
  int statusCode = -1;
  String ans = executeLlmStreamingPost(tag, endpoint, host, "Authorization",
                                       "Bearer " + key, body, onSentence, false,
                                       300, true, true, outTruncated,
                                       &statusCode);
  if (statusCode == 404) {
    markDeadLlmModel(tag, model);
    if (outStatusCode)
      *outStatusCode = 404;
    return "";
  }
  if (ans.length() == 0 && !cancelRequest &&
      s_lastLlmError.startsWith("HTTP 400")) {
    String errLow = s_lastLlmError;
    errLow.toLowerCase();
    if (errLow.indexOf("temperature") >= 0) {
      String noTempBody = buildOpenAiBody(false);
      ans = executeLlmStreamingPost(tag, endpoint, host, "Authorization",
                                    "Bearer " + key, noTempBody, onSentence,
                                    false, 300, true, true, outTruncated,
                                    &statusCode);
      if (statusCode == 404) {
        markDeadLlmModel(tag, model);
      }
    }
  }
  if (outStatusCode)
    *outStatusCode = statusCode;
  return ans;
}

static String askGroqInternal(const String &question, SentenceCallback onSentence,
                              bool includeHistory, bool *outTruncated) {
  String model = groqModel.length() ? groqModel : String(DEFAULT_GROQ_MODEL);
  String extra = (model.indexOf("gpt-oss") >= 0)
                     ? String(",\"reasoning_effort\":\"low\",\"reasoning_format\":\"hidden\"")
                     : String("");
  return askOpenAiCompatInternal("GROQ", groqEndpoint, "api.groq.com", groqKey,
                                 model, extra, question, onSentence,
                                 includeHistory, outTruncated);
}

static String askOpenRouterInternal(const String &question,
                                    SentenceCallback onSentence,
                                    bool includeHistory, bool *outTruncated) {
  String model = openrouterModel.length() ? openrouterModel
                                          : String(DEFAULT_OPENROUTER_MODEL);
  String extraLow = ",\"reasoning\":{\"effort\":\"low\",\"exclude\":true}";
  int statusCode = -1;
  String ans = askOpenAiCompatInternal("OPENROUTER", openrouterEndpoint,
                                       "openrouter.ai", openrouterKey, model,
                                       extraLow, question, onSentence,
                                       includeHistory, outTruncated,
                                       &statusCode);
  if (statusCode == 404) {
    return "";
  }
  if (ans.length() == 0 && !cancelRequest &&
      s_lastLlmError.startsWith("HTTP 400")) {
    String extraMin = ",\"reasoning\":{\"effort\":\"minimal\",\"exclude\":true}";
    ans = askOpenAiCompatInternal("OPENROUTER", openrouterEndpoint,
                                  "openrouter.ai", openrouterKey, model,
                                  extraMin, question, onSentence,
                                  includeHistory, outTruncated, &statusCode);
  }
  return ans;
}

static bool hasCompleteSentenceEnd(const String &raw) {
  String s = stripAudioCues(stripRobotTags(raw));
  s.trim();
  int i = (int)s.length() - 1;
  while (i >= 0) {
    uint8_t b = (uint8_t)s[i];
    if (b < 0x80) {
      if (b == ' ' || b == '\t' || b == '\r' || b == '\n' || b == '"' ||
          b == '\'' || b == ')' || b == ']' || b == '*' || b == '_') {
        i--;
        continue;
      }
      return (b == '.' || b == '!' || b == '?');
    }
    int lead = i;
    while (lead > 0 && (((uint8_t)s[lead] & 0xC0) == 0x80)) {
      lead--;
    }
    uint8_t lb = (uint8_t)s[lead];
    // Devanagari Purna Viram '।' (E0 A5 A4) or Double Danda '॥' (E0 A5 A5)
    if (lead + 2 == i && lb == 0xE0 && (uint8_t)s[lead + 1] == 0xA5 &&
        ((uint8_t)s[lead + 2] == 0xA4 || (uint8_t)s[lead + 2] == 0xA5)) {
      return true;
    }
    // Full-width punctuation (e.g. '！' EF BC 81, '？' EF BC 9F, '。' E3 80 82)
    if (lead + 2 == i &&
        ((lb == 0xEF && (uint8_t)s[lead + 1] == 0xBC &&
          ((uint8_t)s[lead + 2] == 0x81 || (uint8_t)s[lead + 2] == 0x9F)) ||
         (lb == 0xE3 && (uint8_t)s[lead + 1] == 0x80 &&
          (uint8_t)s[lead + 2] == 0x82))) {
      return true;
    }
    // Skip trailing 4-byte emojis, variation selectors, and symbol/dingbat clusters
    bool isSkipCluster =
        ((lb & 0xF8) == 0xF0) ||
        (lb == 0xE2 && lead + 2 == i) ||
        (lb == 0xEF && lead + 2 == i && (uint8_t)s[lead + 1] == 0xB8);
    if (isSkipCluster) {
      i = lead - 1;
      continue;
    }
    return false;
  }
  return false;
}

static String trimTruncatedReply(const String &raw) {
  String s = raw;
  int lastOpen = s.lastIndexOf('[');
  int lastClose = s.lastIndexOf(']');
  if (lastOpen >= 0 && lastOpen > lastClose) {
    s.remove(lastOpen);
  }
  s.trim();
  if (!s.length())
    return s;

  int cut = -1;
  for (int i = (int)s.length() - 1; i >= 16; i--) {
    char c = s[i];
    if (c == '.' || c == '!' || c == '?') {
      if (c == '.' && isdigit((unsigned char)s[i - 1]))
        continue;
      cut = i + 1;
      break;
    }
    if (i >= 2 && (uint8_t)s[i - 2] == 0xE0 && (uint8_t)s[i - 1] == 0xA5 &&
        (uint8_t)s[i] == 0xA4) {
      cut = i + 1;
      break;
    }
  }
  if (cut > 0) {
    s = s.substring(0, cut);
    s.trim();
  }
  return s;
}

static bool hasLlmKeyFor(const String &prov) {
  if (prov == "openrouter")
    return openrouterKey.length() > 0;
  if (prov == "groq")
    return groqKey.length() > 0;
  return llmKey.length() > 0;
}

static String callLlmFor(const String &prov, const String &question,
                         SentenceCallback onSentence, bool includeHistory,
                         bool *outTruncated, bool singleAttempt = false) {
  if (prov == "openrouter")
    return askOpenRouterInternal(question, onSentence, includeHistory,
                                 outTruncated);
  if (prov == "groq")
    return askGroqInternal(question, onSentence, includeHistory, outTruncated);
  return askGeminiInternal(question, onSentence, includeHistory, outTruncated,
                           singleAttempt);
}

static const char *llmDisplayLabel(const String &prov) {
  if (prov == "openrouter")
    return "OpenRouter";
  if (prov == "groq")
    return "Groq";
  return "Gemini";
}

String askLLM(const String &question, SentenceCallback onSentence,
              bool saveChatHistory, bool executeActions, bool allowFailover) {
  checkChatHistoryTimeout();
  s_lastLlmError = "";

  bool apWasUp = suspendLocalNet();

  String ans;
  bool ansTruncated = false;
  String activeProv =
      (llmProvider == "openrouter" || llmProvider == "gemini") ? llmProvider
                                                               : String("groq");
  const char *fallbackOrder[] = {"groq", "gemini", "openrouter"};
  if (!hasLlmKeyFor(activeProv)) {
    for (const char *cand : fallbackOrder) {
      if (hasLlmKeyFor(cand)) {
        activeProv = cand;
        break;
      }
    }
  }
  Serial.printf("[LLM] Provider = %s | Memory turns = %d (history=%s, streaming)\n",
                llmDisplayLabel(activeProv), chatHistoryCount,
                saveChatHistory ? "yes" : "no");

  ans = callLlmFor(activeProv, question, onSentence, saveChatHistory,
                   &ansTruncated, !allowFailover);

  // Runtime failover: if primary provider failed (429 / timeout / 5xx / empty)
  // and a secondary provider has an API key, fail over once cleanly.
  if (allowFailover && ans.length() == 0 && !cancelRequest) {
    String altProv = "";
    for (const char *cand : fallbackOrder) {
      if (activeProv == cand || !hasLlmKeyFor(cand))
        continue;
      if (strcmp(cand, "groq") == 0 &&
          isDeadLlmModel("GROQ", groqModel.length() ? groqModel : String(DEFAULT_GROQ_MODEL)))
        continue;
      if (strcmp(cand, "openrouter") == 0 &&
          isDeadLlmModel("OPENROUTER", openrouterModel.length() ? openrouterModel : String(DEFAULT_OPENROUTER_MODEL)))
        continue;
      altProv = cand;
      break;
    }
    if (altProv.length() > 0) {
      Serial.printf("[LLM] %s failed -> failing over to %s\n",
                    llmDisplayLabel(activeProv), llmDisplayLabel(altProv));
      addTerminalLog(String("[LLM] Primary failed -> failover to ") +
                     llmDisplayLabel(altProv));
      ansTruncated = false;
      ans = callLlmFor(altProv, question, onSentence, saveChatHistory,
                       &ansTruncated);
      if (ans.length() > 0) {
        activeProv = altProv;
      }
    }
  }

  // Only do a quick continuation call for short mid-sentence network hiccups;
  // long or token-capped answers use trimTruncatedReply() to avoid double latency/cost.
  if (ans.length() >= 16 && ans.length() < 300 && !ansTruncated &&
      !hasCompleteSentenceEnd(ans) && saveChatHistory && !cancelRequest) {
    String cleanPartial = stripAudioCues(stripRobotTags(ans));
    cleanPartial.trim();
    int tailStart = (cleanPartial.length() > 140)
                        ? (int)cleanPartial.length() - 140
                        : 0;
    String tail = cleanPartial.substring(tailStart);
    String contPrompt =
        "Your previous reply got cut off mid-sentence right at the end:\n\"" +
        tail +
        "\"\nFinish ONLY that incomplete sentence naturally in 1 short sentence "
        "(do NOT repeat words already written above).";
    bool contTrunc = false;
    String cont = callLlmFor(activeProv, contPrompt, nullptr, false, &contTrunc);
    cont = stripRobotTags(cont);
    cont.replace("\"", "");
    cont.trim();
    if (cont.length() > 0) {
      if (ans[ans.length() - 1] != ' ' && cont[0] != ' ' &&
          cont[0] != '.' && cont[0] != '!' && cont[0] != '?' &&
          cont[0] != ',') {
        ans += ' ';
      }
      ans += cont;
      String contSpeak = cleanSentenceForSpeech(cont);
      if (contSpeak.length() > 0 && onSentence && !cancelRequest) {
        onSentence(contSpeak, true);
      }
      Serial.printf("[LLM] Auto-completed cut-off sentence: +%s\n", cont.c_str());
    }
  }

  restoreWebAndAP(apWasUp);

  if (ans.length() > 0 && !hasCompleteSentenceEnd(ans)) {
    String trimmed = trimTruncatedReply(ans);
    if (trimmed.length() > 0)
      ans = trimmed;
  }

  if (ans.length() > 0) {

    // NOTE: With streaming TTS enabled, ACTION tags are executed after the full
    // LLM reply has completed streaming. Therefore, actions (volume, eye skins,
    // timer, etc.) fire after the first sentence (and any streaming sentences)
    // has already been spoken.
    String personaBeforeActions = personalityMode;
    uint32_t histEpochBefore = getConversationHistoryEpoch();
    if (executeActions) {
      parseAndExecuteActions(ans, false, ACT_SRC_USER_VOICE, question);
      parseAndSaveMemoriesFromLlm(ans);
    }
    if (saveChatHistory && personalityMode == personaBeforeActions &&
        getConversationHistoryEpoch() == histEpochBefore) {
      String cleanHistoryAns = stripAudioCues(stripRobotTags(ans));
      cleanHistoryAns.trim();
      addChatHistory(question, cleanHistoryAns.length() ? cleanHistoryAns : ans);
    }
  }

  return ans;
}

static void prewarmGeminiTlsTask(void *arg) {
  (void)arg;
  if (WiFi.status() == WL_CONNECTED) {
    String host = extractUrlHost(llmEndpoint, "generativelanguage.googleapis.com");
    if (host.length() > 0) {
      SemaphoreHandle_t mux = getGeminiTlsMutex();
      if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(5000)) == pdTRUE) {
        if (!s_geminiTls.client.connected()) {
          uint32_t heapBefore = ESP.getFreeHeap();
          ensureDns(host);
          s_geminiTls.reset();
          s_geminiTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
          s_geminiTls.client.setTimeout(10000);
          s_geminiTls.client.setHandshakeTimeout(8);
          s_geminiTls.client.setNoDelay(true);
          uint32_t c0 = millis();
          if (s_geminiTls.client.connect(host.c_str(), 443)) {
            uint32_t ms = millis() - c0;
            uint32_t heapAfter = ESP.getFreeHeap();
            s_geminiTls.host = host;
            s_geminiTls.lastUsedAt = millis();
            if (!s_geminiHeapLoggedOnce) {
              s_geminiHeapLoggedOnce = true;
              Serial.printf(
                  "[GEMINI] TLS heapBefore=%u heapAfter=%u cost=%d bytes\n",
                  (unsigned)heapBefore, (unsigned)heapAfter,
                  (int)heapBefore - (int)heapAfter);
            }
            Serial.printf("[GEMINI] Pre-warm TLS ok in %lums (heap=%u)\n",
                          (unsigned long)ms, (unsigned)heapAfter);
          } else {
            s_geminiTls.reset();
            Serial.println("[GEMINI] Pre-warm TLS failed (non-fatal)");
          }
        }
        xSemaphoreGive(mux);
      }
    }
  }
  s_prewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmGeminiTlsAsync() {
  if (llmProvider != "gemini" && llmKey.length() == 0)
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (s_geminiTls.client.connected())
    return;
  bool expected = false;
  if (!s_prewarmInFlight.compare_exchange_strong(expected, true,
                                                 std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmGeminiTlsTask, "gemini_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_prewarmInFlight.store(false, std::memory_order_release);
  }
}
