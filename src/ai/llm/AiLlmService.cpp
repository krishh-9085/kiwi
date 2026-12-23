#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "hardware/audio/AudioEngine.h"
#include "ai/llm/KiwiStoredTexts.h"
#include "core/KiwiLog.h"
#include "core/PsramUtils.h"
static uint32_t s_lastLlmTtftMs = 0;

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
const PsramString &buildLlmSystemPromptPsram();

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

    if (c == '"') {
      return true;
    }

    outVal += c;
  }

  // F31: unterminated JSON string must not be accepted as a valid token
  outVal = "";
  return false;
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
static int s_lastLlmHttpCode = 0;
static std::atomic<bool> s_llmStreamActive{false};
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

static bool hasCompleteSentenceEnd(const String &raw);

// F30-gap: immediate deduped execution of [ACTION:...] tags during streaming
static constexpr int kMaxStreamExecActions = 12;
static bool s_executeStreamActions = false;
static String s_streamActionQuestion = "";
static String s_executedActionTags[kMaxStreamExecActions];
static int s_executedActionCount = 0;

static void dispatchNewActionTagsFromStream(const String &rawText,
                                            const String &question) {
  int pos = 0;
  const int len = (int)rawText.length();
  while (pos < len) {
    int start = rawText.indexOf('[', pos);
    if (start < 0)
      break;
    int end = rawText.indexOf(']', start + 1);
    if (end < 0)
      break; // Wait for closing ']'
    pos = end + 1;

    int k = start + 1;
    while (k < end && rawText[k] == ' ')
      k++;
    bool isActionTag = (k + 7 <= end &&
                        rawText.substring(k, k + 7).equalsIgnoreCase("action:"));
    if (!isActionTag)
      continue;

    String tag = rawText.substring(start, end + 1);
    String norm = tag;
    norm.trim();
    norm.toLowerCase();
    bool alreadyDone = false;
    for (int i = 0; i < s_executedActionCount; i++) {
      if (s_executedActionTags[i] == norm) {
        alreadyDone = true;
        break;
      }
    }
    if (alreadyDone)
      continue;
    if (s_executedActionCount < kMaxStreamExecActions) {
      s_executedActionTags[s_executedActionCount++] = norm;
    }
    Serial.printf("[LLM] Executing streamed action immediately: %s\n",
                  tag.c_str());
    String tagCopy = tag;
    parseAndExecuteActions(tagCopy, false, ACT_SRC_USER_VOICE, question);
  }
}

static void stripExecutedActionTags(String &text) {
  if (s_executedActionCount <= 0)
    return;
  int pos = 0;
  while (pos < (int)text.length()) {
    int start = text.indexOf('[', pos);
    if (start < 0)
      break;
    int end = text.indexOf(']', start + 1);
    if (end < 0)
      break;
    String norm = text.substring(start, end + 1);
    norm.trim();
    norm.toLowerCase();
    bool matched = false;
    for (int i = 0; i < s_executedActionCount; i++) {
      if (s_executedActionTags[i] == norm) {
        matched = true;
        break;
      }
    }
    if (matched) {
      text.remove(start, (end - start) + 1);
    } else {
      pos = end + 1;
    }
  }
  text.trim();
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

  const size_t kMaxLlmAnswerBytes =
      (psramFound() && ESP.getFreePsram() >= 65536) ? 24576 : 8192;
  PsramString fullAnswerPsram;
  String currentSentence;
  currentSentence.reserve(256);
  String thinkBuf;
  thinkBuf.reserve(64);
  PsramString linePsram;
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
    if (!txt.length() || fullAnswerPsram.length() >= kMaxLlmAnswerBytes)
      return true;
    size_t room = kMaxLlmAnswerBytes - fullAnswerPsram.length();
    String slice = (txt.length() > room) ? txt.substring(0, room) : txt;
    if (!fullAnswerPsram.appendStrict(slice.c_str(), slice.length(),
                                      "sse_full_answer", kMaxLlmAnswerBytes)) {
      Serial.println("[LLM] WARN: PSRAM alloc failed for SSE answer; stopping stream");
      return false;
    }
    if (s_executeStreamActions && slice.indexOf(']') >= 0) {
      dispatchNewActionTagsFromStream(fullAnswerPsram.toString(), s_streamActionQuestion);
    }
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
          bool earlyFirstChunk = false;
          if (reason == nullptr && !anySpokenToStream &&
              (ch == ' ' || ch == '\n') &&
              currentSentence.length() >= (size_t)KIWI_TTS_FIRST_CHUNK_CHARS) {
            reason = "early_first_100";
            earlyFirstChunk = true;
          }
          if (reason != nullptr) {
            if (cancelRequest)
              return false;
            String toSpeak = cleanSentenceForSpeech(currentSentence);
            if (toSpeak.length() > 0) {
              if (earlyFirstChunk) {
                Serial.printf("[LLM] first chunk sent early (%u chars)\n",
                              (unsigned)toSpeak.length());
              }
              KLOG_DEBUG("[STREAM] flush reason=%s len=%u\n", reason,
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
            if (s_lastLlmTtftMs == 0)
              s_lastLlmTtftMs = *outTtftMs;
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
               (fullAnswerPsram.length() > 0 || ln.startsWith("{") ||
                ln.startsWith("[")) &&
               fullAnswerPsram.length() < kMaxLlmAnswerBytes) {
      size_t room = kMaxLlmAnswerBytes - fullAnswerPsram.length();
      size_t take = (ln.length() > room) ? room : ln.length();
      if (!fullAnswerPsram.appendStrict(ln.c_str(), take, "sse_raw_body",
                                        kMaxLlmAnswerBytes)) {
        Serial.println("[LLM] WARN: PSRAM alloc failed for SSE raw body; aborting stream");
        return false;
      }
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
            String trimmedFirst = linePsram.toString();
            trimmedFirst.trim();
            if (trimmedFirst.length() > 0) {
              sawFirstLine = true;
              autoDetectPending = false;
              if (isHexChunkSizeLine(trimmedFirst)) {
                isChunked = true;
                long sz = strtol(trimmedFirst.c_str(), NULL, 16);
                linePsram.clear();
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
          bool cont = handleSseLine(linePsram.toString());
          linePsram.clear();
          if (!cont) {
            stopLoop = true;
            break;
          }
          tStart = millis();
        } else if (ch != '\r') {
          if (linePsram.length() < 4096) {
            if (!linePsram.appendStrict(&ch, 1, "sse_line", 4096)) {
              stopLoop = true;
              break;
            }
          }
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
    if (linePsram.length() > 0)
      handleSseLine(linePsram.toString());
    if (!fullAnswerPsram.length())
      return "";
    String fullAnswerStr = fullAnswerPsram.toString();
    if (hasLengthStopReason(fullAnswerStr, preferTextKey))
      hitLengthCap = true;
    String ans = jsonTextField(fullAnswerStr, preferTextKey ? "text" : "content");
    if (!ans.length())
      ans = jsonTextField(fullAnswerStr, preferTextKey ? "content" : "text");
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
      !(sawFinishReason && fullAnswerPsram.length() > 0 && !http.connected())) {
    if (anySpokenToStream && fullAnswerPsram.length() > 0) {
      Serial.println("[LLM] SSE stream ended after partial speech; keeping spoken reply.");
      if (stream)
        stream->stop();
      return fullAnswerPsram.toString();
    }
    Serial.println("[LLM] SSE stream disconnected before completion; dropping partial fragment.");
    if (stream)
      stream->stop();
    return "";
  }

  if (linePsram.length() > 0 && !sawDone) {
    handleSseLine(linePsram.toString());
  }
  if (!inThink && thinkBuf.length() > 0) {
    emitDeltaText(thinkBuf);
    thinkBuf = "";
  }

  if (currentSentence.length() > 0) {
    String toSpeak = cleanSentenceForSpeech(currentSentence);
    if (toSpeak.length() > 0 && onSentence) {
      if (hitLengthCap) {
        Serial.println("[LLM] WARN: withholding truncated trailing sentence for continuation");
      } else {
        if (!hasCompleteSentenceEnd(toSpeak)) {
          Serial.println("[LLM] Speaking final sentence without terminal punctuation");
        }
        onSentence(toSpeak, true);
      }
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

  return fullAnswerPsram.toString();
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
      KLOG_DEBUG("[GEMINI] TLS mutex busy." "\n");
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

    uint16_t readTimeoutMs =
        canReuse ? 5000 : (singleAttempt ? 10000 : 12000);
    int32_t connTimeoutMs = singleAttempt ? 3500 : 4000;
    activeClient->setTimeout(readTimeoutMs);
    activeClient->setHandshakeTimeout(singleAttempt ? 5 : 6);
    activeClient->setNoDelay(true);

    if (isGeminiPersist && !canReuse) {
      uint32_t heapBefore = ESP.getFreeHeap();
      uint32_t c0 = millis();
      bool connOk = s_geminiTls.client.connect(host.c_str(), 443);
      connectMs = millis() - c0;
      if (!connOk) {
        s_geminiTls.reset();
        Serial.printf("[GEMINI] Connect failed after %lums phase=connect (try %d)\n",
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
        KLOG_DEBUG("[GEMINI] TLS heapBefore=%u heapAfter=%u cost=%d bytes\n",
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

    resp = "";
    size_t errCap = (errRespMaxLen > 0) ? (size_t)errRespMaxLen : 512U;
    resp.reserve(errCap > 2048U ? 2048U : errCap);
    BoundedStringStream errSink(resp, errCap); // F25: cap error body while reading
    http.writeToStream(&errSink);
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
    if (code == -11) {
      bool allowRetry = (attempt + 1 < maxAttempts) && fullAns.length() == 0;
      if (strcmp(tag, "GEMINI") == 0 && allowRetry) {
        Serial.println("[GEMINI] first-byte timeout; retrying once on fresh socket");
      } else {
        Serial.printf("[%s] read timeout (-11) after %lums phase=first_byte; %s\n",
                      tag, (unsigned long)(millis() - reqSentAt),
                      allowRetry ? "retrying once" : "failing over");
      }
      if (!allowRetry)
        break;
    }
    ensureDns(host);
    if (!canReuse) {
      waitMs(200, []() -> bool { return (bool)cancelRequest; });
    }
  }

  if (tlsLocked)
    xSemaphoreGive(tlsMux);

  s_lastLlmHttpCode = code;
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

static int collectRecentPromptHistory(ChatTurnSnapshot *outTurns, int maxTurns,
                                      size_t maxTotalChars) {
  String activePersona = normalizePersonalityMode(personalityMode);
  return snapshotRecentChatHistory(outTurns, maxTurns, maxTotalChars,
                                   activePersona);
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
  int evictIdx = 0;
  uint32_t oldestAge = 0;
  for (int i = 0; i < s_deadLlmCount; i++) {
    if (s_deadLlmModels[i].key == key) {
      s_deadLlmModels[i].markedAt = now;
      return;
    }
    uint32_t age = (uint32_t)(now - s_deadLlmModels[i].markedAt);
    if (age >= kDeadLlmModelTtlMs || age >= oldestAge) {
      oldestAge = age;
      evictIdx = i;
    }
  }
  if (s_deadLlmCount < 12) {
    s_deadLlmModels[s_deadLlmCount++] = {key, now};
  } else {
    s_deadLlmModels[evictIdx] = {key, now};
  }
  Serial.printf("[LLM] Marked dead model (TTL 10m, 404): %s\n", key.c_str());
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

  const PsramString &sys = buildLlmSystemPromptPsram();
  if (!sys.lastAssignOk() || sys.length() == 0) {
    Serial.println("[LLM] WARN: system prompt PSRAM unavailable; aborting Gemini call");
    return "";
  }

  String body;
  body.reserve(4096U);
  body = "{\"contents\":[";

  if (includeHistory) {
    ChatTurnSnapshot histSnap[4];
    int nHist = collectRecentPromptHistory(histSnap, 4, 1400U);
    for (int k = 0; k < nHist; k++) {
      body += "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
              jsonEscape(histSnap[k].question) + "\"}]},";
      body += "{\"role\":\"model\",\"parts\":[{\"text\":\"" +
              jsonEscape(histSnap[k].answer) + "\"}]},";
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
    uint32_t maxTok = isLlmLongMode() ? LLM_MAX_TOKENS_LONG : LLM_MAX_TOKENS;
    KLOG_DEBUG("[GEMINI] maxOutputTokens=%lu longMode=%d\n",
               (unsigned long)maxTok, isLlmLongMode() ? 1 : 0);
    String prefix = body + "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
                    jsonEscape(question) +
                    "\"}]}],"
                    "\"systemInstruction\":{\"parts\":[{\"text\":\"" +
                    jsonEscape(sys.c_str()) +
                    "\"}]},"
                    "\"generationConfig\":{\"maxOutputTokens\":" +
                    String(maxTok) + ",\"temperature\":" +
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

  const PsramString &sys = buildLlmSystemPromptPsram();
  if (!sys.lastAssignOk() || sys.length() == 0) {
    Serial.println("[LLM] WARN: system prompt PSRAM unavailable; aborting Gemini call");
    return "";
  }

  auto buildOpenAiBody = [&](bool includeTemp) -> String {
    String b;
    b.reserve(4096U);
    b = "{\"model\":\"" + jsonEscape(model) +
        "\",\"messages\":["
        "{\"role\":\"system\",\"content\":\"" +
        jsonEscape(sys) + "\"}";

    if (includeHistory) {
      ChatTurnSnapshot histSnap[4];
      int nHist = collectRecentPromptHistory(histSnap, 4, 1400U);
      for (int k = 0; k < nHist; k++) {
        b += ",{\"role\":\"user\",\"content\":\"" +
             jsonEscape(histSnap[k].question) + "\"}";
        b += ",{\"role\":\"assistant\",\"content\":\"" +
             jsonEscape(histSnap[k].answer) + "\"}";
      }
    }

    b += ",{\"role\":\"user\",\"content\":\"" + jsonEscape(question) +
         "\"}],\"max_tokens\":" +
         String(isLlmLongMode() ? LLM_MAX_TOKENS_LONG : LLM_MAX_TOKENS);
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
  static bool s_retryGuardEmitted = false;
  s_retryGuardEmitted = false;
  SentenceCallback guardedCb = nullptr;
  static SentenceCallback s_origCb = nullptr;
  if (onSentence) {
    s_origCb = onSentence;
    guardedCb = [](const String &sent, bool isFinal) {
      s_retryGuardEmitted = true;
      if (s_origCb) {
        s_origCb(sent, isFinal);
      }
    };
  }
  String ans = executeLlmStreamingPost(tag, endpoint, host, "Authorization",
                                       "Bearer " + key, body,
                                       guardedCb ? guardedCb : onSentence, false,
                                       300, true, true, outTruncated,
                                       &statusCode);
  if (statusCode == 404) {
    markDeadLlmModel(tag, model);
    if (outStatusCode)
      *outStatusCode = 404;
    return "";
  }
  if (!s_retryGuardEmitted && ans.length() == 0 && !cancelRequest &&
      statusCode == 400) {
    String errLow = s_lastLlmError;
    errLow.toLowerCase();
    if (errLow.indexOf("temperature") >= 0) {
      Serial.printf("[%s] Retrying without temperature (HTTP 400, nothing spoken yet)\n", tag);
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
  static bool s_orEmitted = false;
  static SentenceCallback s_orOrigCb = nullptr;
  s_orEmitted = false;
  SentenceCallback orGuardedCb = nullptr;
  if (onSentence) {
    s_orOrigCb = onSentence;
    orGuardedCb = [](const String &sent, bool isFinal) {
      s_orEmitted = true;
      if (s_orOrigCb) {
        s_orOrigCb(sent, isFinal);
      }
    };
  }
  String ans = askOpenAiCompatInternal("OPENROUTER", openrouterEndpoint,
                                       "openrouter.ai", openrouterKey, model,
                                       extraLow, question,
                                       orGuardedCb ? orGuardedCb : onSentence,
                                       includeHistory, outTruncated,
                                       &statusCode);
  if (statusCode == 404) {
    return "";
  }
  if (!s_orEmitted && ans.length() == 0 && !cancelRequest && statusCode == 400) {
    Serial.println("[OPENROUTER] Retrying with reasoning effort minimal (HTTP 400, nothing spoken yet)");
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

static std::atomic<bool> s_llmLongMode{false};
static std::atomic<bool> s_llmStoredMode{false};
static std::atomic<bool> s_geminiCloseDoneThisTurn{false};
static std::atomic<bool> s_geminiFragWarnedThisTurn{false};

bool isLlmLongMode() { return s_llmLongMode.load(std::memory_order_relaxed); }
bool isLlmStoredMode() { return s_llmStoredMode.load(std::memory_order_relaxed); }

void resetGeminiTlsCloseLatch() {
  s_geminiCloseDoneThisTurn.store(false, std::memory_order_relaxed);
  s_geminiFragWarnedThisTurn.store(false, std::memory_order_relaxed);
}

static int parseRequestedCount(const String &question) {
  String q = question;
  q.toLowerCase();
  // Only inspect count when the user asks for points/steps/items/tips/reasons/list/ways
  const bool asksList =
      q.indexOf("point") >= 0 || q.indexOf("step") >= 0 ||
      q.indexOf("item") >= 0 || q.indexOf("tip") >= 0 ||
      q.indexOf("reason") >= 0 || q.indexOf("ways ") >= 0 ||
      q.indexOf("rule") >= 0 || q.indexOf("benefit") >= 0 ||
      q.indexOf("fayde") >= 0 || q.indexOf("faayde") >= 0 ||
      q.indexOf("baatein") >= 0 || q.indexOf("cheez") >= 0 ||
      q.indexOf("chiz") >= 0 || q.indexOf("list") >= 0 ||
      q.indexOf("पॉइंट") >= 0 ||
      q.indexOf("फायदे") >= 0 || q.indexOf("तरीके") >= 0 ||
      q.indexOf("स्टेप") >= 0;
  if (!asksList)
    return 0;

  // Digit count (1..15); ignore years/model numbers (e.g. 2026) and embedded digits
  for (size_t i = 0; i < q.length(); i++) {
    char c = q[i];
    if (c >= '1' && c <= '9') {
      if (i > 0 && isalnum((unsigned char)q[i - 1]))
        continue;
      int val = c - '0';
      size_t endIdx = i + 1;
      while (endIdx < q.length() && isdigit((unsigned char)q[endIdx])) {
        val = val * 10 + (q[endIdx] - '0');
        endIdx++;
      }
      if (endIdx < q.length() && isalnum((unsigned char)q[endIdx])) {
        i = endIdx - 1;
        continue;
      }
      if (val >= 2 && val <= 15 && (endIdx - i) <= 2) {
        return val;
      }
      i = endIdx - 1;
    }
  }

  // Word counts (English + Hinglish + Devanagari)
  struct WordNum {
    const char *w;
    int n;
  };
  static const WordNum kWords[] = {
      {"two", 2},    {"three", 3},   {"four", 4},   {"five", 5},
      {"six", 6},    {"seven", 7},   {"eight", 8},  {"nine", 9},
      {"ten", 10},   {"teen", 3},    {"char", 4},   {"chaar", 4},
      {"paanch", 5}, {"panch", 5},   {"paach", 5},  {"pach", 5},
      {"chhe", 6},   {"che", 6},     {"saat", 7},   {"aath", 8},
      {"nau", 9},    {"das", 10},    {"दो", 2},     {"तीन", 3},
      {"चार", 4},    {"पांच", 5},    {"पाँच", 5},   {"छह", 6},
      {"सात", 7},    {"आठ", 8},      {"नौ", 9},     {"दस", 10}};
  for (const auto &wn : kWords) {
    int pos = q.indexOf(wn.w);
    if (pos >= 0) {
      bool leftOk = (pos == 0 || q[pos - 1] == ' ' || q[pos - 1] == ',');
      size_t end = (size_t)pos + strlen(wn.w);
      bool rightOk = (end >= q.length() || q[end] == ' ' || q[end] == ',' ||
                      q[end] == '?' || q[end] == '.');
      if (leftOk && rightOk)
        return wn.n;
    }
  }
  return 0;
}

static int countNumberedPoints(const String &ans) {
  int maxNum = 0;
  int found = 0;
  for (size_t i = 0; i < ans.length(); i++) {
    char c = ans[i];
    if (c < '1' || c > '9')
      continue;
    bool atStart = (i == 0 || ans[i - 1] == '\n' || ans[i - 1] == ' ' ||
                    ans[i - 1] == '\r');
    if (!atStart)
      continue;
    int val = c - '0';
    size_t j = i + 1;
    if (j < ans.length() && ans[j] >= '0' && ans[j] <= '9') {
      val = val * 10 + (ans[j] - '0');
      j++;
    }
    if (j < ans.length() && (ans[j] == '.' || ans[j] == ')') &&
        (j + 1 >= ans.length() || ans[j + 1] == ' ')) {
      if (val >= 1 && val <= 20 && val > maxNum) {
        maxNum = val;
        found++;
      }
      i = j;
    }
  }
  return (maxNum > found) ? maxNum : found;
}

static const char *detectLongModeKeyword(const String &question) {
  String q = question;
  q.toLowerCase();
  static const char *const kLongKeywords[] = {
      "chalisa", "chaalisa", "aarti", "mantra", "bhajan", "story", "kahani",
      "kahaani", "poora sunao", "pura sunao", "full sunao", "recite", "poem",
      "kavita", "lambi", "detail me batao", "explain fully",
      "चालीसा", "आरती", "मंत्र", "भजन", "कहानी", "कविता", "पूरा सुनाओ"};
  for (const char *kw : kLongKeywords) {
    if (q.indexOf(kw) >= 0)
      return kw;
  }
  return nullptr;
}

String askLLM(const String &question, SentenceCallback onSentence,
              bool saveChatHistory, bool executeActions, bool allowFailover) {
  uint32_t askStartedAt = millis();
  s_lastLlmTtftMs = 0;
  checkChatHistoryTimeout();
  s_lastLlmError = "";
  s_llmStoredMode.store(false, std::memory_order_relaxed);
  resetGeminiTlsCloseLatch();
  const char *longKw = saveChatHistory ? detectLongModeKeyword(question) : nullptr;
  s_llmLongMode.store(longKw != nullptr, std::memory_order_relaxed);
  if (longKw) {
    KLOG_DEBUG("[LLM] longMode=1 reason=%s\n", longKw);
  }

  // Intercept canonical fixed texts (e.g. Hanuman Chalisa) before any LLM call
  if (saveChatHistory) {
    if (const KiwiStoredTextEntry *stored = findStoredTextMatch(question)) {
      s_llmLongMode.store(true, std::memory_order_relaxed);
      s_llmStoredMode.store(true, std::memory_order_relaxed);
      Serial.printf("[STORED] %s from flash, LLM skipped\n", stored->name);
      String fullText(stored->text);
      if (onSentence) {
        size_t pos = 0;
        const size_t total = fullText.length();
        while (pos < total && !cancelRequest) {
          String chunk;
          chunk.reserve(180);
          int linesInChunk = 0;
          while (pos < total && linesInChunk < 2) {
            int nl = fullText.indexOf('\n', pos);
            size_t lineEnd = (nl < 0) ? total : (size_t)nl;
            if (lineEnd > pos) {
              if (chunk.length() > 0)
                chunk += ' ';
              chunk += fullText.substring(pos, lineEnd);
              linesInChunk++;
            }
            pos = (nl < 0) ? total : (size_t)nl + 1;
            if (chunk.length() >= 120)
              break;
          }
          chunk.trim();
          if (chunk.length() > 0) {
            onSentence(chunk, false);
          }
        }
      }
      addChatHistory(question, String(stored->name) + " (stored canonical text)");
      kiwiLogThinking("StoredFlash", 0, (uint32_t)(millis() - askStartedAt),
                      fullText.length(), "stop", 0);
      return fullText;
    }
  }

  bool apWasUp = suspendLocalNet();
  s_llmStreamActive.store(true, std::memory_order_release);

  String ans;
  bool ansTruncated = false;
  String activeProv = llmProvider;
  if (activeProv != "openrouter" && activeProv != "gemini" &&
      activeProv != "groq") {
    Serial.printf("[LLM] WARN: unknown provider '%s', falling back to groq\n",
                  activeProv.c_str());
    activeProv = "groq";
  }
  const char *fallbackOrder[] = {"groq", "gemini", "openrouter"};
  if (!hasLlmKeyFor(activeProv)) {
    for (const char *cand : fallbackOrder) {
      if (hasLlmKeyFor(cand)) {
        activeProv = cand;
        break;
      }
    }
  }
  KLOG_DEBUG("[LLM] Provider = %s | Memory turns = %d (history=%s, streaming)\n",
                llmDisplayLabel(activeProv), getConversationHistoryCount(),
                saveChatHistory ? "yes" : "no");

  static bool s_failoverEmitted = false;
  static SentenceCallback s_failoverOrigCb = nullptr;
  s_failoverEmitted = false;
  s_executedActionCount = 0;
  s_executeStreamActions = executeActions;
  s_streamActionQuestion = question;
  SentenceCallback guardedTopCb = nullptr;
  if (onSentence) {
    s_failoverOrigCb = onSentence;
    guardedTopCb = [](const String &sent, bool isFinal) {
      s_failoverEmitted = true;
      if (s_failoverOrigCb) {
        s_failoverOrigCb(sent, isFinal);
      }
    };
  }
  SentenceCallback callCb = guardedTopCb ? guardedTopCb : onSentence;

  ans = callLlmFor(activeProv, question, callCb, saveChatHistory,
                   &ansTruncated, !allowFailover);

  // Empty-200 / stream-drop with nothing emitted: one fresh-socket retry on same provider
  if (!s_failoverEmitted && ans.length() == 0 && !cancelRequest &&
      s_lastLlmHttpCode == 200 && activeProv == "gemini") {
    Serial.println("[GEMINI] empty HTTP 200 with nothing emitted; retrying once on fresh socket");
    closeIdleGeminiTls();
    ansTruncated = false;
    s_lastLlmHttpCode = 0;
    ans = callLlmFor(activeProv, question, callCb, saveChatHistory,
                     &ansTruncated, !allowFailover);
  }

  // F26-gap: one bounded same-provider retry on transient HTTP 5xx (500..504),
  // strictly guarded so retry never runs after any text was emitted/spoken.
  if (!s_failoverEmitted && ans.length() == 0 && !cancelRequest &&
      s_lastLlmHttpCode >= 500 && s_lastLlmHttpCode <= 504) {
    Serial.printf("[LLM] %s returned transient HTTP %d; retrying same provider once\n",
                  llmDisplayLabel(activeProv), s_lastLlmHttpCode);
    waitMs(350, []() -> bool { return (bool)cancelRequest; });
    if (!cancelRequest && !s_failoverEmitted) {
      ansTruncated = false;
      ans = callLlmFor(activeProv, question, callCb, saveChatHistory,
                       &ansTruncated, !allowFailover);
    }
  }

  // F26: Runtime failover across ALL remaining configured providers (2nd + 3rd),
  // strictly guarded so failover never runs after text has already been emitted/spoken.
  const String origProv = activeProv;
  if (allowFailover && !s_failoverEmitted && ans.length() == 0 && !cancelRequest) {
    const int failCode = s_lastLlmHttpCode;
    const char *failClass =
        (failCode == 401 || failCode == 403 || failCode == 429 ||
         failCode == 404 || failCode == 400)
            ? "permanent"
            : (failCode == 200 ? "empty_200" : "transient");
    String tried1 = activeProv;
    String tried2 = "";
    for (int attempt = 0; attempt < 2 && !s_failoverEmitted && ans.length() == 0 && !cancelRequest; attempt++) {
      String altProv = "";
      for (const char *cand : fallbackOrder) {
        if (tried1 == cand || tried2 == cand || !hasLlmKeyFor(cand))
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
      if (altProv.length() == 0)
        break;
      if (tried2.length() == 0)
        tried2 = altProv;
      Serial.printf("[LLM] %s failed code=%d class=%s; failing over to %s\n",
                    llmDisplayLabel(activeProv), failCode, failClass,
                    llmDisplayLabel(altProv));
      addTerminalLog(String("[LLM] Primary failed -> failover to ") +
                     llmDisplayLabel(altProv));
      ansTruncated = false;
      ans = callLlmFor(altProv, question, callCb, saveChatHistory,
                       &ansTruncated);
      if (ans.length() > 0) {
        activeProv = altProv;
        break;
      }
    }
    if (origProv == "gemini" && activeProv != "gemini") {
      prewarmGeminiTlsAsync();
    }
  }

  // Universal automatic continuation loop (max 3 continuations, safety guards)
  const int reqCount = saveChatHistory ? parseRequestedCount(question) : 0;
  const uint32_t contDeadlineMs = millis() + 45000UL;
  int continuations = 0;
  const char *lastFinishReason = ansTruncated ? "length" : "stop";

  while (saveChatHistory && !cancelRequest && ans.length() > 0 &&
         continuations < 3 && ans.length() < 24000 &&
         (int32_t)(millis() - contDeadlineMs) < 0) {
    const int gotCount = (reqCount > 0) ? countNumberedPoints(ans) : 0;
    const bool needLength = ansTruncated;
    const bool needCount = (reqCount > 0 && gotCount > 0 && gotCount < reqCount);
    const bool needCut = !needLength && !needCount && !hasCompleteSentenceEnd(ans);
    if (!needLength && !needCount && !needCut)
      break;

    const char *reason = needLength ? "length" : (needCount ? "count" : "cut");
    continuations++;
    KLOG_DEBUG("[LLM] continuation %d reason=%s\n", continuations, reason);

    String cleanPartial = stripAudioCues(stripRobotTags(ans));
    cleanPartial.trim();
    int tailStart = (cleanPartial.length() > 500)
                        ? (int)cleanPartial.length() - 500
                        : 0;
    // F29: advance tailStart to a valid UTF-8 codepoint boundary (never split 0x80..0xBF)
    while (tailStart < (int)cleanPartial.length() &&
           (((uint8_t)cleanPartial[tailStart] & 0xC0) == 0x80)) {
      tailStart++;
    }
    String tail = cleanPartial.substring(tailStart);

    String contPrompt;
    if (needCount) {
      contPrompt = "Original question: " + question + "\nYou gave " +
                   String(gotCount) + " of " + String(reqCount) +
                   " points. Continue with point " + String(gotCount + 1) +
                   " to " + String(reqCount) +
                   " only, numbered clearly. Do not repeat earlier points, "
                   "no intro, no follow-up question.\nLast part:\n\"" +
                   tail + "\"";
    } else {
      contPrompt = "Original question: " + question +
                   "\nContinue exactly from where you stopped. Do not repeat "
                   "anything already said. Do not restart. No intro, no "
                   "follow-up question. Finish the answer completely.\nLast "
                   "part:\n\"" +
                   tail + "\"";
    }

    // Stream continuation sentences to TTS immediately while keeping F29 overlap trim
    // strictly before the first continuation sentence is emitted.
    bool contTrunc = false;
    bool contFirstChecked = false;
    bool contAnyEmitted = false;
    String contEmittedText;
    auto trimLeadingOverlap = [&](const String &in) -> String {
      String seg = in;
      seg.trim();
      if (seg.length() < 4 || tail.indexOf(seg) >= 0) {
        return "";
      }
      size_t maxCheck = min((size_t)120, min(tail.length(), seg.length()));
      size_t bestOverlap = 0;
      for (size_t ov = maxCheck; ov >= 12; ov--) {
        if (tail.endsWith(seg.substring(0, ov))) {
          bestOverlap = ov;
          break;
        }
      }
      if (bestOverlap > 0) {
        size_t cut = bestOverlap;
        while (cut < seg.length() &&
               (((uint8_t)seg[cut] & 0xC0) == 0x80)) {
          cut++;
        }
        Serial.printf("[LLM] continuation %d trimmed overlap=%u bytes\n",
                      continuations, (unsigned)cut);
        seg = seg.substring(cut);
        seg.trim();
        if (seg.length() < 4) {
          Serial.printf("[LLM] continuation %d skipped overlap-only chunk\n",
                        continuations);
          return "";
        }
      }
      return seg;
    };
    auto appendToAccum = [](String &dst, const String &piece) {
      if (piece.length() == 0)
        return;
      if (dst.length() > 0 && dst[dst.length() - 1] != ' ' &&
          piece[0] != ' ' && piece[0] != '.' && piece[0] != '!' &&
          piece[0] != '?' && piece[0] != ',') {
        dst += ' ';
      }
      dst += piece;
    };
    SentenceCallback contCb = [&](const String &sent, bool /*isFinal*/) {
      if (cancelRequest)
        return;
      String piece = sent;
      piece.trim();
      if (piece.length() == 0)
        return;
      if (!contFirstChecked) {
        piece = trimLeadingOverlap(piece);
        if (piece.length() == 0) {
          return;
        }
        contFirstChecked = true;
      }
      if (onSentence) {
        onSentence(piece, false);
      }
      appendToAccum(contEmittedText, piece);
      contAnyEmitted = true;
    };

    Serial.printf("[LLM] continuation %d streaming sentences to TTS\n",
                  continuations);
    s_lastLlmHttpCode = 0;
    String cont = callLlmFor(activeProv, contPrompt, contCb, false,
                             &contTrunc, true);
    int contCode = s_lastLlmHttpCode;
    // Retry once on a fresh socket only if nothing has been emitted yet (zero duplicates)
    if (!contAnyEmitted && cont.length() == 0 && !cancelRequest &&
        (contCode == -11 || contCode == -3 || contCode == -2 ||
         contCode == -4 || contCode == -5)) {
      Serial.printf("[LLM] continuation %d HTTP %d on reused socket -> retrying once on fresh socket\n",
                    continuations, contCode);
      closeIdleGeminiTls();
      s_lastLlmHttpCode = 0;
      cont = callLlmFor(activeProv, contPrompt, contCb, false,
                        &contTrunc, true);
      contCode = s_lastLlmHttpCode;
    }
    // If still failed with nothing emitted, try alternate configured provider
    if (!contAnyEmitted && cont.length() == 0 && !cancelRequest && allowFailover) {
      const char *altList[] = {"groq", "gemini", "openrouter"};
      for (const char *cand : altList) {
        if (activeProv != cand && hasLlmKeyFor(cand)) {
          Serial.printf("[LLM] continuation %d trying alternate provider %s (prev HTTP %d)\n",
                        continuations, cand, contCode);
          s_lastLlmHttpCode = 0;
          cont = callLlmFor(cand, contPrompt, contCb, false,
                            &contTrunc, true);
          if (cont.length() > 0 || contAnyEmitted)
            break;
        }
      }
    }
    if (contAnyEmitted && cont.length() == 0) {
      Serial.printf("[LLM] continuation %d stopped mid-stream after emitting %u bytes (no duplicate retry)\n",
                    continuations, (unsigned)contEmittedText.length());
    }
    String contTrim = contAnyEmitted ? contEmittedText : trimLeadingOverlap(cont);
    contTrim.trim();
    if (contTrim.length() < 4) {
      Serial.printf("[LLM] WARN: continuation %d failed/empty (last HTTP %d)\n",
                    continuations, s_lastLlmHttpCode);
      lastFinishReason = "incomplete";
      break;
    }
    if (ans[ans.length() - 1] != ' ' && contTrim[0] != ' ' &&
        contTrim[0] != '.' && contTrim[0] != '!' && contTrim[0] != '?' &&
        contTrim[0] != ',') {
      ans += ' ';
    }
    ans += contTrim;
    ansTruncated = contTrunc;
    lastFinishReason = contTrunc ? "length" : "stop";
  }

  bool endedIncomplete = (ans.length() > 0 && !hasCompleteSentenceEnd(ans)) ||
                         (strcmp(lastFinishReason, "incomplete") == 0);
  if (endedIncomplete) {
    lastFinishReason = "incomplete";
  }

  s_llmStreamActive.store(false, std::memory_order_release);
  uint32_t llmFree = ESP.getFreeHeap();
  uint32_t llmMaxBlk = ESP.getMaxAllocHeap();
  Serial.printf("[HEAP] After LLM: free=%lu maxblk=%lu ratio=%lu%%\n",
                (unsigned long)llmFree, (unsigned long)llmMaxBlk,
                (unsigned long)(llmFree > 0 ? (llmMaxBlk * 100UL) / llmFree : 0));
  kiwiLogThinking(llmDisplayLabel(activeProv), s_lastLlmTtftMs,
                  (uint32_t)(millis() - askStartedAt), ans.length(),
                  lastFinishReason, continuations);
  KLOG_DEBUG("[LLM] finish=%s ansLen=%u continuations=%d\n",
             lastFinishReason, (unsigned)ans.length(), continuations);

  restoreWebAndAP(apWasUp);
  s_executeStreamActions = false;

  if (endedIncomplete && ans.length() > 0) {
    Serial.println("[LLM] WARN: reply ended incomplete; finish=incomplete (not marking complete)");
    String trimmed = trimTruncatedReply(ans);
    if (trimmed.length() > 0) {
      ans = trimmed;
    }
    ans += " (Sorry, my reply got cut off before finishing.)";
  }

  if (ans.length() > 0) {
    String personaBeforeActions = personalityMode;
    uint32_t histEpochBefore = getConversationHistoryEpoch();
    if (executeActions) {
      stripExecutedActionTags(ans);
      parseAndExecuteActions(ans, false, ACT_SRC_USER_VOICE, question);
      parseAndSaveMemoriesFromLlm(ans);
    }
    // F30: preserve turn history even when a personality switch action ran
    if (saveChatHistory && getConversationHistoryEpoch() == histEpochBefore) {
      String cleanHistoryAns = stripAudioCues(stripRobotTags(ans));
      cleanHistoryAns.trim();
      String histVal = cleanHistoryAns.length() ? cleanHistoryAns : ans;
      if ((isLlmLongMode() || histVal.length() > 350) && histVal.length() > 300) {
        histVal = utf8Truncate(histVal, 300) + "...(long recitation)";
      }
      addChatHistory(question, histVal);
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
          uint32_t maxBlkNow = ESP.getMaxAllocHeap();
          uint32_t heapBefore = ESP.getFreeHeap();
          if (maxBlkNow < KIWI_VOICE_MIN_MAXBLK) {
            Serial.printf("[GEMINI] Pre-warm skipped in task (maxblk=%lu < %lu free=%lu)\n",
                          (unsigned long)maxBlkNow,
                          (unsigned long)KIWI_VOICE_MIN_MAXBLK,
                          (unsigned long)heapBefore);
          } else {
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
              resetGeminiTlsCloseLatch();
              if (!s_geminiHeapLoggedOnce) {
                s_geminiHeapLoggedOnce = true;
                Serial.printf(
                    "[GEMINI] TLS heapBefore=%u heapAfter=%u cost=%d bytes\n",
                    (unsigned)heapBefore, (unsigned)heapAfter,
                    (int)heapBefore - (int)heapAfter);
              }
              KLOG_DEBUG("[GEMINI] Pre-warm TLS ok in %lums (heap=%u)\n",
                            (unsigned long)ms, (unsigned)heapAfter);
            } else {
              s_geminiTls.reset();
              Serial.println("[GEMINI] Pre-warm TLS failed (non-fatal)");
            }
          }
        }
        xSemaphoreGive(mux);
      }
    }
  }
  s_prewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

bool isLlmStreamActive() {
  return s_llmStreamActive.load(std::memory_order_acquire);
}

bool isGeminiTlsWarm() {
  SemaphoreHandle_t mux = getGeminiTlsMutex();
  if (!mux || xSemaphoreTake(mux, 0) != pdTRUE)
    return false;
  bool warm = (s_geminiTls.lastUsedAt != 0 && s_geminiTls.client.connected() &&
               s_geminiTls.client.available() == 0);
  xSemaphoreGive(mux);
  return warm;
}

bool isGeminiPrewarmInFlight() {
  return s_prewarmInFlight.load(std::memory_order_acquire);
}

bool closeIdleGeminiTls() {
  if (s_geminiCloseDoneThisTurn.load(std::memory_order_relaxed)) {
    if (!s_geminiFragWarnedThisTurn.load(std::memory_order_relaxed) &&
        ESP.getMaxAllocHeap() < 8000UL) {
      s_geminiFragWarnedThisTurn.store(true, std::memory_order_relaxed);
      Serial.println("[HEAP] Gemini TLS already closed; fragmentation");
    }
    return false;
  }
  SemaphoreHandle_t mux = getGeminiTlsMutex();
  if (!mux)
    return false;
  bool didClose = false;
  if (xSemaphoreTake(mux, pdMS_TO_TICKS(50)) == pdTRUE) {
    if (s_geminiTls.client.connected() || s_geminiTls.lastUsedAt != 0) {
      s_geminiTls.reset();
      didClose = true;
      s_geminiCloseDoneThisTurn.store(true, std::memory_order_relaxed);
      Serial.printf("[HEAP] Closed idle Gemini TLS (free=%lu maxblk=%lu)\n",
                    (unsigned long)ESP.getFreeHeap(),
                    (unsigned long)ESP.getMaxAllocHeap());
    } else {
      s_geminiCloseDoneThisTurn.store(true, std::memory_order_relaxed);
    }
    xSemaphoreGive(mux);
  }
  if (!didClose && !s_geminiFragWarnedThisTurn.load(std::memory_order_relaxed) &&
      ESP.getMaxAllocHeap() < 8000UL) {
    s_geminiFragWarnedThisTurn.store(true, std::memory_order_relaxed);
    Serial.println("[HEAP] Gemini TLS already closed; fragmentation");
  }
  return didClose;
}

static std::atomic<bool> s_seqPrewarmInFlight{false};

static void prewarmVoiceTlsSeqTask(void *arg) {
  (void)arg;
  auto canRun = []() -> bool {
    return (WiFi.status() == WL_CONNECTED) && !busyProcessing &&
           !isSpeechPlaying() && !ttsIsAsyncActive() &&
           !s_llmStreamActive.load(std::memory_order_acquire);
  };

  if (canRun() && llmProvider == "gemini" && llmKey.length() > 0 &&
      !isGeminiTlsWarm()) {
    uint32_t maxBlk = ESP.getMaxAllocHeap();
    if (maxBlk >= KIWI_VOICE_MIN_MAXBLK) {
      String host =
          extractUrlHost(llmEndpoint, "generativelanguage.googleapis.com");
      if (host.length() > 0) {
        SemaphoreHandle_t mux = getGeminiTlsMutex();
        if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(5000)) == pdTRUE) {
          if (!s_geminiTls.client.connected()) {
            uint32_t maxBlkNow = ESP.getMaxAllocHeap();
            uint32_t heapBefore = ESP.getFreeHeap();
            if (maxBlkNow < KIWI_VOICE_MIN_MAXBLK) {
              Serial.printf(
                  "[GEMINI] Pre-warm skipped in task (maxblk=%lu < %lu free=%lu)\n",
                  (unsigned long)maxBlkNow,
                  (unsigned long)KIWI_VOICE_MIN_MAXBLK,
                  (unsigned long)heapBefore);
            } else {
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
                resetGeminiTlsCloseLatch();
                if (!s_geminiHeapLoggedOnce) {
                  s_geminiHeapLoggedOnce = true;
                  Serial.printf(
                      "[GEMINI] TLS heapBefore=%u heapAfter=%u cost=%d bytes\n",
                      (unsigned)heapBefore, (unsigned)heapAfter,
                      (int)heapBefore - (int)heapAfter);
                }
                KLOG_DEBUG("[GEMINI] Pre-warm TLS ok in %lums (heap=%u)\n",
                           (unsigned long)ms, (unsigned)heapAfter);
              } else {
                s_geminiTls.reset();
                Serial.println("[GEMINI] Pre-warm TLS failed (non-fatal)");
              }
            }
          }
          xSemaphoreGive(mux);
        }
      }
    } else {
      Serial.printf("[PREWARM] Gemini skipped, maxblk low (%lu < %lu)\n",
                    (unsigned long)maxBlk,
                    (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    }
  }

  // Strictly sequential: only start selected TTS prewarm AFTER Gemini handshake finished.
  bool wantTtsPrewarm =
      (((ttsProvider == "fish" || ttsProvider == "fishaudio") &&
        fishKey.length() > 0) ||
       (ttsProvider == "gnani" && gnaniApiKey.length() > 0));
  if (canRun() && wantTtsPrewarm && !isSelectedTtsTlsWarm()) {
    uint32_t maxBlkAfter = ESP.getMaxAllocHeap();
    if (maxBlkAfter < KIWI_VOICE_MIN_MAXBLK) {
      Serial.println("[PREWARM] TTS skipped, maxblk low after Gemini");
    } else {
      prewarmSelectedTtsTlsAsync();
    }
  }

  s_seqPrewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmVoiceTlsSequentialAsync() {
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (busyProcessing || isSpeechPlaying() || ttsIsAsyncActive() ||
      s_llmStreamActive.load(std::memory_order_acquire))
    return;
  bool needGemini = (llmProvider == "gemini" && llmKey.length() > 0 &&
                     !isGeminiTlsWarm() && !isGeminiPrewarmInFlight());
  bool needTts =
      ((((ttsProvider == "fish" || ttsProvider == "fishaudio") &&
         fishKey.length() > 0) ||
        (ttsProvider == "gnani" && gnaniApiKey.length() > 0)) &&
       !isSelectedTtsTlsWarm());
  if (!needGemini && !needTts)
    return;
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  if (maxBlk < KIWI_VOICE_MIN_MAXBLK) {
    Serial.printf("[PREWARM] Sequential prewarm skipped (maxblk=%lu < %lu)\n",
                  (unsigned long)maxBlk,
                  (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    return;
  }
  bool expected = false;
  if (!s_seqPrewarmInFlight.compare_exchange_strong(expected, true,
                                                    std::memory_order_acq_rel))
    return;
  if (xTaskCreatePinnedToCore(prewarmVoiceTlsSeqTask, "voice_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_seqPrewarmInFlight.store(false, std::memory_order_release);
  }
}

void prewarmGeminiTlsAsync() {
  if (llmProvider != "gemini" || llmKey.length() == 0)
    return;
  if (WiFi.status() != WL_CONNECTED)
    return;
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  if (maxBlk < KIWI_VOICE_MIN_MAXBLK) {
    Serial.printf("[GEMINI] Pre-warm skipped (maxblk=%lu < %lu free=%lu)\n",
                  (unsigned long)maxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK,
                  (unsigned long)ESP.getFreeHeap());
    return;
  }
  SemaphoreHandle_t mux = getGeminiTlsMutex();
  if (!mux)
    return;
  if (xSemaphoreTake(mux, 0) != pdTRUE) {
    KLOG_DEBUG("[GEMINI] Pre-warm skipped (mutex busy)\n");
    return;
  }
  bool alreadyConnected = s_geminiTls.client.connected();
  xSemaphoreGive(mux);
  if (alreadyConnected)
    return;
  bool expected = false;
  if (!s_prewarmInFlight.compare_exchange_strong(expected, true,
                                                 std::memory_order_acq_rel)) {
    KLOG_DEBUG("[GEMINI] Pre-warm skipped (already in flight)\n");
    return;
  }
  if (xTaskCreatePinnedToCore(prewarmGeminiTlsTask, "gemini_prewarm", 6144,
                              nullptr, 1, nullptr, 0) != pdPASS) {
    s_prewarmInFlight.store(false, std::memory_order_release);
  }
}
