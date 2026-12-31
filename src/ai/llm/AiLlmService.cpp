#include "ai/llm/AiLlmService.h"
#include "ai/llm/KiwiStoredTexts.h"
#include "ai/stt/AiSttService.h"
#include "ai/tts/AiTtsService.h"
#include "core/KiwiLog.h"
#include "core/PsramUtils.h"
#include "hardware/audio/AudioEngine.h"

static uint32_t s_lastLlmTtftMs = 0;

#include "ai/shared/AiTransport.h"

#include "ai/llm/AiChatHistory.h"

#include "core/Timing.h"

#include "ai/shared/AiTextTools.h"

#include "memory/MemoryService.h"

#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "face/FaceEngine.h"
#include "face/core/FaceDisplay.h"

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

static constexpr uint32_t STORY_MAX_TOKENS = 1200U;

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
          if (parseHex4At(json.c_str() + i + 8, lo) && lo >= 0xDC00 &&
              lo <= 0xDFFF) {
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
  // Gemini SSE uses "text"; OpenAI-compatible SSE (Groq, OpenRouter) uses
  // "content" only so reasoning_details[{"text":...}] is never spoken by TTS.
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
  // Trailing ellipsis ('..', '...', or UTF-8 '…' E2 80 A6) is incomplete.
  if (len >= 2 && s[len - 1] == '.' && s[len - 2] == '.') {
    return false;
  }
  if (len >= 3 && (uint8_t)s[len - 3] == 0xE2 && (uint8_t)s[len - 2] == 0x80 &&
      (uint8_t)s[len - 1] == 0xA6) {
    return false;
  }
  // Devanagari Purna Viram '।' (UTF-8: 0xE0, 0xA5, 0xA4) at end or before space
  if (len >= 3 && (uint8_t)s[len - 3] == 0xE0 && (uint8_t)s[len - 2] == 0xA5 &&
      (uint8_t)s[len - 1] == 0xA4) {
    return true;
  }
  // Urdu full stop '۔' (U+06D4: DB 94) or Arabic question mark '؟' (U+061F: D8
  // 9F)
  if (len >= 2 &&
      (((uint8_t)s[len - 2] == 0xDB && (uint8_t)s[len - 1] == 0x94) ||
       ((uint8_t)s[len - 2] == 0xD8 && (uint8_t)s[len - 1] == 0x9F))) {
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
    if (len >= 3 &&
        (((uint8_t)s[len - 3] == 0xDB && (uint8_t)s[len - 2] == 0x94) ||
         ((uint8_t)s[len - 3] == 0xD8 && (uint8_t)s[len - 2] == 0x9F))) {
      return true;
    }
    for (int i = (int)len - 2; i >= 0 && i >= (int)len - 4; i--) {
      char c = s[i];
      if (c == '.' || c == '!' || c == '?') {
        if (c == '.' && i > 0 &&
            (isdigit((unsigned char)s[i - 1]) || s[i - 1] == '.'))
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
static constexpr int kMaxStreamExecActions = 32;
static bool s_executeStreamActions = false;
static String s_streamActionQuestion = "";
static String s_executedActionTags[kMaxStreamExecActions];
static int s_executedActionCount = 0;

static String normalizeActionTag(const String &rawTag) {
  String s = rawTag;
  s.trim();
  s.toLowerCase();
  String out;
  out.reserve(s.length());
  bool lastSpace = false;
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (!lastSpace && out.length() > 0) {
        out += ' ';
        lastSpace = true;
      }
      continue;
    }
    lastSpace = false;
    out += c;
  }
  out.replace("[ action:", "[action:");
  out.replace("action: ", "action:");
  out.replace(" ]", "]");
  return out;
}

static bool isMalformedReminderTag(const String &tagWithBrackets,
                                   String &outActionTag) {
  if (tagWithBrackets.length() < 10)
    return false;
  String inner = tagWithBrackets.substring(1, tagWithBrackets.length() - 1);
  inner.trim();
  String rest;
  if (inner.length() > 9 &&
      inner.substring(0, 9).equalsIgnoreCase("reminder ")) {
    rest = inner.substring(9);
  } else if (inner.length() > 7 &&
             inner.substring(0, 7).equalsIgnoreCase("remind ")) {
    rest = inner.substring(7);
  } else {
    return false;
  }
  rest.trim();
  if (rest.length() == 0)
    return false;
  int sp = rest.indexOf(' ');
  String tok = (sp > 0) ? rest.substring(0, sp) : rest;
  tok.trim();
  bool validTime = false;
  if (tok.length() >= 3 && tok.indexOf(':') > 0) {
    validTime = true;
    for (size_t i = 0; i < tok.length(); i++) {
      char c = tok[i];
      if (!isdigit((unsigned char)c) && c != ':') {
        validTime = false;
        break;
      }
    }
  } else if (tok.length() >= 2 && (tok[0] == '+' || tok[0] == '*')) {
    validTime = true;
    for (size_t i = 1; i < tok.length(); i++) {
      if (!isdigit((unsigned char)tok[i])) {
        validTime = false;
        break;
      }
    }
  }
  if (!validTime)
    return false;
  outActionTag = "[ACTION: reminder " + rest + "]";
  return true;
}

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

    String tag = rawText.substring(start, end + 1);
    int k = start + 1;
    while (k < end && rawText[k] == ' ')
      k++;
    bool isActionTag =
        (k + 7 <= end &&
         rawText.substring(k, k + 7).equalsIgnoreCase("action:"));
    String execTag = tag;
    bool wasMalformed = false;
    if (!isActionTag) {
      if (!isMalformedReminderTag(tag, execTag))
        continue;
      wasMalformed = true;
    }

    if (isQuotedActionTag(rawText, start, end)) {
      Serial.printf("[ACTION] Skipped quoted action tag: %s\n", tag.c_str());
      continue;
    }

    String norm = normalizeActionTag(tag);
    bool alreadyDone = false;
    for (int i = 0; i < s_executedActionCount; i++) {
      if (s_executedActionTags[i] == norm) {
        alreadyDone = true;
        break;
      }
    }
    if (alreadyDone)
      continue;
    if (s_executedActionCount >= kMaxStreamExecActions) {
      Serial.printf(
          "[LLM] WARN: action dedupe set full, skipping unmarked tag: %s\n",
          tag.c_str());
      continue;
    }
    s_executedActionTags[s_executedActionCount++] = norm;
    if (wasMalformed) {
      Serial.printf("[LLM] normalised malformed reminder tag: %s -> %s\n",
                    tag.c_str(), execTag.c_str());
    } else {
      Serial.printf("[LLM] Executing streamed action immediately: %s\n",
                    tag.c_str());
    }
    String tagCopy = execTag;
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
    String norm = normalizeActionTag(text.substring(start, end + 1));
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
                               SentenceCallback onSentence, bool preferTextKey,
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
  static constexpr size_t kSseLineMaxBytes = 8192;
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
  bool streamIncomplete = false;
  bool sseLineOverflow = false;
  bool loggedSseLineOverflow = false;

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
      Serial.println(
          "[LLM] WARN: PSRAM alloc failed for SSE answer; stopping stream");
      return false;
    }
    lastProgressAt = millis();
    if (s_executeStreamActions && slice.indexOf(']') >= 0) {
      static constexpr size_t kActionOverlapBytes = 256U;
      size_t totalLen = fullAnswerPsram.length();
      size_t winLen = slice.length() + kActionOverlapBytes;
      if (winLen > totalLen)
        winLen = totalLen;
      size_t winStart = totalLen - winLen;
      const char *base = fullAnswerPsram.c_str();
      while (winStart < totalLen &&
             (((uint8_t)base[winStart] & 0xC0) == 0x80)) {
        winStart++;
      }
      String actionWin;
      actionWin.reserve(totalLen - winStart + 1);
      actionWin.concat(base + winStart, (unsigned int)(totalLen - winStart));
      dispatchNewActionTagsFromStream(actionWin, s_streamActionQuestion);
    }
    if (onSentence) {
      for (size_t i = 0; i < slice.length(); i++) {
        char ch = slice[i];
        if (currentSentence.length() == 0) {
          chunkFirstTokenAt = millis();
        }
        currentSentence += ch;
        if (ch == ' ' || ch == '\n' || ch == '.' || ch == '!' || ch == '?' ||
            ch == ',' || ch == ';' || ch == ':' ||
            ((uint8_t)ch == 0xA4 && currentSentence.length() >= 3) ||
            ((uint8_t)ch == 0x94 && currentSentence.length() >= 2 &&
             (uint8_t)currentSentence[currentSentence.length() - 2] == 0xDB) ||
            ((uint8_t)ch == 0x9F && currentSentence.length() >= 2 &&
             (uint8_t)currentSentence[currentSentence.length() - 2] == 0xD8)) {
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
            if (toSpeak.length() > 0 && countSpeakableLetters(toSpeak) < 2) {
              // Keep tiny fragment attached to the next sentence instead of
              // emitting alone.
              reason = nullptr;
            } else if (toSpeak.length() > 0) {
              if (earlyFirstChunk) {
                Serial.printf("[LLM] first chunk sent early (%u chars)\n",
                              (unsigned)toSpeak.length());
              }
              KLOG_DEBUG("[STREAM] flush reason=%s len=%u\n", reason,
                         (unsigned)toSpeak.length());
              anySpokenToStream = true;
              onSentence(toSpeak, false);
              tStart = millis(); // Exclude synchronous TTS speech time from
                                 // idle timeout
              if (cancelRequest)
                return false;
            }
            if (reason != nullptr) {
              currentSentence = "";
              chunkFirstTokenAt = 0;
            }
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
      if (payload.indexOf(preferTextKey ? "\"finishReason\""
                                        : "\"finish_reason\"") >= 0) {
        sawFinishReason = true;
      }
      // Skip Gemini internal thinking parts if a model emits "thought": true
      if (preferTextKey && (payload.indexOf("\"thought\":true") >= 0 ||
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
              if (startIdx > 0 &&
                  !emitDeltaText(thinkBuf.substring(0, startIdx)))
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
        Serial.println(
            "[LLM] WARN: PSRAM alloc failed for SSE raw body; aborting stream");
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
      int nr = stream->read(
          sseBuf, avail < (int)sizeof(sseBuf) ? avail : (int)sizeof(sseBuf));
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
          if (linePsram.length() < kSseLineMaxBytes) {
            if (!linePsram.appendStrict(&ch, 1, "sse_line", kSseLineMaxBytes)) {
              stopLoop = true;
              break;
            }
          } else {
            sseLineOverflow = true;
            if (!loggedSseLineOverflow) {
              loggedSseLineOverflow = true;
              Serial.println("[LLM] WARN: SSE line exceeded 8192 bytes; delta "
                             "dropped, reply marked truncated");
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

  streamIncomplete =
      isSSE && !sawDone && !cleanEof &&
      !(sawFinishReason && fullAnswerPsram.length() > 0 && !http.connected());
  if (streamIncomplete) {
    Serial.println("[LLM] WARN: stream ended incomplete (disconnect/timeout); "
                   "marking reply truncated");
  }

  if (!isSSE) {
    if (linePsram.length() > 0)
      handleSseLine(linePsram.toString());
    if (!fullAnswerPsram.length())
      return "";
    String fullAnswerStr;
    fullAnswerStr.reserve(fullAnswerPsram.length() + 1);
    fullAnswerStr.concat(fullAnswerPsram.c_str(), fullAnswerPsram.length());
    if (hasLengthStopReason(fullAnswerStr, preferTextKey))
      hitLengthCap = true;
    String ans =
        jsonTextField(fullAnswerStr, preferTextKey ? "text" : "content");
    if (!ans.length())
      ans = jsonTextField(fullAnswerStr, preferTextKey ? "content" : "text");
    if (!ans.length()) {
      Serial.println(
          "[LLM] Non-SSE response missing text/content field; rejecting.");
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
      *outTruncated = hitLengthCap || sseLineOverflow;
    return ans;
  }

  // SSE path: require proper stream completion, unless sentences were already
  // spoken to user
  if (streamIncomplete) {
    if (anySpokenToStream && fullAnswerPsram.length() > 0) {
      Serial.println(
          "[LLM] SSE stream ended after partial speech; keeping spoken reply.");
      if (outTruncated)
        *outTruncated = true;
      if (stream)
        stream->stop();
      String partialOut;
      partialOut.reserve(fullAnswerPsram.length() + 1);
      partialOut.concat(fullAnswerPsram.c_str(), fullAnswerPsram.length());
      return partialOut;
    }
    Serial.println("[LLM] SSE stream disconnected before completion; dropping "
                   "partial fragment.");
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
    if (toSpeak.length() > 0 && countSpeakableLetters(toSpeak) < 2) {
      Serial.printf("[LLM] dropped tiny fragment bytes=%u\n",
                    (unsigned)toSpeak.length());
    } else if (toSpeak.length() > 0 && onSentence) {
      if (hitLengthCap) {
        Serial.println("[LLM] WARN: withholding truncated trailing sentence "
                       "for continuation");
      } else {
        if (!hasCompleteSentenceEnd(toSpeak)) {
          Serial.println(
              "[LLM] Speaking final sentence without terminal punctuation");
        }
        onSentence(toSpeak, true);
      }
    }
  }

  if (hitLengthCap) {
    Serial.println("[LLM] Warning: response hit provider token limit.");
  }
  if (outTruncated)
    *outTruncated = hitLengthCap || streamIncomplete || sseLineOverflow;
  if (outCleanKeepAlive) {
    *outCleanKeepAlive =
        cleanEof && (!stream || stream->available() == 0) && !cancelRequest;
  }

  const size_t ansBytes = fullAnswerPsram.length();
  String finalOut;
  finalOut.reserve(ansBytes + 1);
  finalOut.concat(fullAnswerPsram.c_str(), ansBytes);
  Serial.printf(
      "[HEAP] answer bytes=%u internal_copy_bytes=%u free=%lu maxblk=%lu\n",
      (unsigned)ansBytes, (unsigned)ansBytes, (unsigned long)ESP.getFreeHeap(),
      (unsigned long)ESP.getMaxAllocHeap());
  return finalOut;
}

static String executeLlmStreamingPostBuf(
    const char *tag, const String &endpoint, const String &host,
    const char *authHeaderName, const String &authHeaderValue,
    const char *bodyPtr, size_t bodyLen, SentenceCallback onSentence,
    bool preferTextKey, int errRespMaxLen, bool logBadUrl, bool logRateLimit,
    bool *outTruncated, int *outStatusCode = nullptr,
    bool singleAttempt = false) {
  if (outTruncated)
    *outTruncated = false;
  if (outStatusCode)
    *outStatusCode = -1;
  ensureDns(host);

  const bool isGeminiPersist =
      (strcmp(tag, "GEMINI") == 0) || (strcmp(tag, "GNANI") == 0);
  SemaphoreHandle_t tlsMux = isGeminiPersist ? getGeminiTlsMutex() : nullptr;
  extern bool gnaniGateAcquire(const char *holder, uint32_t maxWaitMs);
  extern void gnaniGateRelease(const char *holder);
  const bool isGnaniLlmReq =
      (tag && strstr(tag, "Gnani") != nullptr) || (host == "api.vachana.ai");
  struct LlmGnaniGateGuard {
    bool held = false;
    explicit LlmGnaniGateGuard(bool active) {
      if (active)
        held = gnaniGateAcquire("llm", 15000UL);
    }
    ~LlmGnaniGateGuard() {
      if (held)
        gnaniGateRelease("llm");
    }
  } llmGateGuard(isGnaniLlmReq);
  bool tlsLocked = false;
  if (tlsMux) {
    tlsLocked = (xSemaphoreTake(tlsMux, pdMS_TO_TICKS(15000)) == pdTRUE);
    if (!tlsLocked) {
      KLOG_DEBUG("[GEMINI] TLS mutex busy."
                 "\n");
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
      uint32_t llmIdleMs = (s_geminiTls.lastUsedAt != 0)
                               ? (uint32_t)(millis() - s_geminiTls.lastUsedAt)
                               : 0UL;
      canReuse = (attempt == 0) && (s_geminiTls.host == host) &&
                 (s_geminiTls.lastUsedAt != 0) &&
                 (llmIdleMs <= KIWI_TLS_REUSE_WINDOW_MS) &&
                 s_geminiTls.client.connected() &&
                 (s_geminiTls.client.available() == 0);
      Serial.printf("[TLS] path=llm idle_ms=%lu action=%s\n",
                    (unsigned long)llmIdleMs, canReuse ? "reuse" : "refresh");
      if (!canReuse) {
        s_geminiTls.reset();
        s_geminiTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
      }
    } else {
      localHttp.end();
      localClient.stop();
      localClient.setCACert(kiwiRootCasForHost(host.c_str()));
    }

    uint16_t readTimeoutMs = canReuse ? 5000 : (singleAttempt ? 10000 : 12000);
    int32_t connTimeoutMs = singleAttempt ? 3500 : 4000;
    activeClient->setTimeout(readTimeoutMs);
    activeClient->setHandshakeTimeout(singleAttempt ? 5 : 6);
    activeClient->setNoDelay(true);

    if (isGeminiPersist && !canReuse) {
      uint32_t heapBefore = ESP.getFreeHeap();
      uint32_t c0 = millis();
      bool connOk = tlsConnect(s_geminiTls.client, host, tag);
      connectMs = millis() - c0;
      if (!connOk) {
        s_geminiTls.reset();
        Serial.printf(
            "[GEMINI] Connect failed after %lums phase=connect (try %d)\n",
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
        addTerminalLog(String("[") + tag +
                       "] Error: Could not connect to endpoint " + endpoint);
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
    code = http.POST((uint8_t *)bodyPtr, bodyLen);
    if (code == 200) {
      WiFiClient *stream = http.getStreamPtr();
      bool cleanKeepAlive = false;
      fullAns =
          processSseStream(http, stream, onSentence, preferTextKey,
                           &cleanKeepAlive, outTruncated, reqSentAt, &ttftMs);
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
            "[%s] reused=%d connect=%lums ttft=%lums total=%lums ansLen=%u\n",
            tag, canReuse ? 1 : 0, (unsigned long)connectMs,
            (unsigned long)ttftMs, (unsigned long)totalMs,
            (unsigned)fullAns.length());
      }
      break;
    }

    resp = "";
    size_t errCap = (errRespMaxLen > 0) ? (size_t)errRespMaxLen : 512U;
    resp.reserve(errCap > 2048U ? 2048U : errCap);
    BoundedStringStream errSink(resp,
                                errCap); // F25: cap error body while reading
    http.writeToStream(&errSink);
    String retryAfter = http.header("Retry-After");
    http.end();
    if (isGeminiPersist)
      s_geminiTls.reset();
    else
      localClient.stop();

    if (logRateLimit && code == 429 && retryAfter.length() > 0) {
      addTerminalLog(String("[") + tag +
                     "] Rate limited (429), Retry-After: " + retryAfter + "s");
    }
    if (code >= 0)
      break;
    if (code == -11) {
      bool allowRetry = (attempt + 1 < maxAttempts) && fullAns.length() == 0;
      if (strcmp(tag, "GEMINI") == 0 && allowRetry) {
        Serial.println(
            "[GEMINI] first-byte timeout; retrying once on fresh socket");
      } else {
        Serial.printf(
            "[%s] read timeout (-11) after %lums phase=first_byte; %s\n", tag,
            (unsigned long)(millis() - reqSentAt),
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
    addTerminalLog(String("[") + tag + "] Error HTTP " + String(code) + ": " +
                   resp);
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

static String executeLlmStreamingPost(
    const char *tag, const String &endpoint, const String &host,
    const char *authHeaderName, const String &authHeaderValue,
    const String &body, SentenceCallback onSentence, bool preferTextKey,
    int errRespMaxLen, bool logBadUrl, bool logRateLimit, bool *outTruncated,
    int *outStatusCode = nullptr, bool singleAttempt = false) {
  return executeLlmStreamingPostBuf(
      tag, endpoint, host, authHeaderName, authHeaderValue, body.c_str(),
      body.length(), onSentence, preferTextKey, errRespMaxLen, logBadUrl,
      logRateLimit, outTruncated, outStatusCode, singleAttempt);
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

void releaseLlmTurnBuffers() {
  for (int i = 0; i < kMaxStreamExecActions; i++) {
    if (s_executedActionTags[i].length() > 0) {
      s_executedActionTags[i] = String();
    }
  }
  s_executedActionCount = 0;
  s_streamActionQuestion = String();
  s_lastLlmError = String();
}

static String askGeminiInternal(const String &question,
                                SentenceCallback onSentence,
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
    Serial.println(
        "[LLM] WARN: system prompt PSRAM unavailable; aborting Gemini call");
    return "";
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

  ChatTurnSnapshot histSnap[4];
  int nHist =
      includeHistory ? collectRecentPromptHistory(histSnap, 4, 1400U) : 0;

  // Build single Gemini JSON request body directly in PSRAM (zero duplicate
  // copies).
  auto buildGeminiBodyPsram = [&](const String &m, bool includeThink,
                                  PsramString &outPsram,
                                  bool &outHasThink) -> bool {
    outPsram.clear();
    outHasThink = false;
    auto app = [&](const char *s, size_t len) -> bool {
      return outPsram.appendStrict(s, len, "gemini_body");
    };
    auto appLit = [&](const char *s) -> bool { return app(s, strlen(s)); };
    auto appStr = [&](const String &s) -> bool {
      return app(s.c_str(), s.length());
    };
    if (!appLit("{\"contents\":["))
      return false;
    for (int k = 0; k < nHist; k++) {
      if (!appLit("{\"role\":\"user\",\"parts\":[{\"text\":\"") ||
          !appStr(jsonEscape(histSnap[k].question)) ||
          !appLit("\"}]},{\"role\":\"model\",\"parts\":[{\"text\":\"") ||
          !appStr(jsonEscape(histSnap[k].answer)) || !appLit("\"}]},"))
        return false;
    }
    uint32_t maxTok = isLlmStoryMode() ? STORY_MAX_TOKENS
                                       : (isLlmLongMode() ? LLM_MAX_TOKENS_LONG
                                                          : LLM_MAX_TOKENS);
    KLOG_DEBUG("[GEMINI] maxOutputTokens=%lu longMode=%d storyMode=%d\n",
               (unsigned long)maxTok, isLlmLongMode() ? 1 : 0,
               isLlmStoryMode() ? 1 : 0);
    if (!appLit("{\"role\":\"user\",\"parts\":[{\"text\":\"") ||
        !appStr(jsonEscape(question)) ||
        !appLit("\"}]}],\"systemInstruction\":{\"parts\":[{\"text\":\"") ||
        !appStr(jsonEscape(sys.c_str())) ||
        !appLit("\"}]},\"generationConfig\":{\"maxOutputTokens\":") ||
        !appStr(String(maxTok)) || !appLit(",\"temperature\":") ||
        !appStr(String(getPersonalityTemperature(), 1)))
      return false;
    if (includeThink) {
      String mLow = m;
      mLow.toLowerCase();
      const char *thinkLevel = geminiThinkingLevelForModel(mLow);
      if (thinkLevel != nullptr) {
        if (!appLit(",\"thinkingConfig\":{\"thinkingLevel\":\"") ||
            !appLit(thinkLevel) || !appLit("\"}"))
          return false;
        outHasThink = true;
      } else if (mLow.indexOf("thinking") >= 0 || mLow.indexOf("latest") >= 0) {
        if (!appLit(",\"thinkingConfig\":{\"thinkingBudget\":0}"))
          return false;
        outHasThink = true;
      }
    }
    return appLit("}}");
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
    PsramString bodyPsram;
    bool hasThink = false;
    if (!buildGeminiBodyPsram(m, true, bodyPsram, hasThink)) {
      Serial.println("[LLM] WARN: PSRAM alloc failed for Gemini body; falling "
                     "back to internal String");
      bodyPsram.clear();
      String fallbackBody;
      fallbackBody.reserve(4096U);
      fallbackBody = "{\"contents\":[";
      for (int k = 0; k < nHist; k++) {
        fallbackBody += "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
                        jsonEscape(histSnap[k].question) + "\"}]},";
        fallbackBody += "{\"role\":\"model\",\"parts\":[{\"text\":\"" +
                        jsonEscape(histSnap[k].answer) + "\"}]},";
      }
      uint32_t maxTok =
          isLlmStoryMode()
              ? STORY_MAX_TOKENS
              : (isLlmLongMode() ? LLM_MAX_TOKENS_LONG : LLM_MAX_TOKENS);
      fallbackBody +=
          "{\"role\":\"user\",\"parts\":[{\"text\":\"" + jsonEscape(question) +
          "\"}]}],\"systemInstruction\":{\"parts\":[{\"text\":\"" +
          jsonEscape(sys.c_str()) +
          "\"}]},\"generationConfig\":{\"maxOutputTokens\":" + String(maxTok) +
          ",\"temperature\":" + String(getPersonalityTemperature(), 1) + "}}";
      outStatus = -1;
      String fbAns = executeLlmStreamingPost(
          "GEMINI", targetEp, host, "x-goog-api-key", key, fallbackBody,
          onSentence, true, 200, false, false, outTruncated, &outStatus,
          singleAttempt);
      if (outStatus == 404)
        markDeadGeminiModel(m);
      return fbAns;
    }
    outStatus = -1;
    String ans = executeLlmStreamingPostBuf(
        "GEMINI", targetEp, host, "x-goog-api-key", key, bodyPsram.c_str(),
        bodyPsram.length(), onSentence, true, 200, false, false, outTruncated,
        &outStatus, singleAttempt);
    if (outStatus == 404) {
      markDeadGeminiModel(m);
      return "";
    }
    if (!singleAttempt && outStatus == 400 && hasThink && !cancelRequest) {
      bool dummyThink = false;
      if (buildGeminiBodyPsram(m, false, bodyPsram, dummyThink)) {
        ans = executeLlmStreamingPostBuf(
            "GEMINI", targetEp, host, "x-goog-api-key", key, bodyPsram.c_str(),
            bodyPsram.length(), onSentence, true, 200, false, false,
            outTruncated, &outStatus, false);
        if (outStatus == 404) {
          markDeadGeminiModel(m);
          return "";
        }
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
    static const char *const kGeminiFallbacks[] = {
        "gemini-3.5-flash-lite", "gemini-3.1-flash-lite", "gemini-3.8-flash"};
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

static String askOpenAiCompatInternal(
    const char *tag, const String &endpoint, const char *defaultHost,
    const String &key, const String &model, const String &extraJsonFields,
    const String &question, SentenceCallback onSentence, bool includeHistory,
    bool *outTruncated, int *outStatusCode = nullptr,
    const char *authHeaderName = "Authorization",
    const char *authHeaderPrefix = "Bearer ", uint32_t maxTokensOverride = 0) {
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
    addTerminalLog(String("[") + tag +
                   "] Error: No API key set in Web Portal!");
    return "";
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.printf("[%s] No Wi-Fi.\n", tag);
    addTerminalLog(String("[") + tag + "] Error: Wi-Fi disconnected!");
    return "";
  }

  const PsramString &sys = buildLlmSystemPromptPsram();
  if (!sys.lastAssignOk() || sys.length() == 0) {
    Serial.println(
        "[LLM] WARN: system prompt PSRAM unavailable; aborting Gemini call");
    return "";
  }

  auto buildOpenAiBodyPsram = [&](bool includeTemp,
                                  PsramString &outBody) -> bool {
    outBody.clear();
    auto appLit = [&](const char *lit) -> bool {
      return outBody.appendStrict(lit, strlen(lit), "oai_body_lit", 32768U);
    };
    auto appStr = [&](const String &s) -> bool {
      return outBody.appendStrict(s.c_str(), s.length(), "oai_body_str",
                                  32768U);
    };
    auto appJsonEscaped = [&](const char *raw, size_t len) -> bool {
      for (size_t i = 0; i < len; i++) {
        char ch = raw[i];
        if (ch == '"' || ch == '\\') {
          char esc[2] = {'\\', ch};
          if (!outBody.appendStrict(esc, 2, "oai_esc", 32768U))
            return false;
        } else if (ch == '\n') {
          if (!outBody.appendStrict("\\n", 2, "oai_esc", 32768U))
            return false;
        } else if (ch == '\r') {
          if (!outBody.appendStrict("\\r", 2, "oai_esc", 32768U))
            return false;
        } else if (ch == '\t') {
          if (!outBody.appendStrict("\\t", 2, "oai_esc", 32768U))
            return false;
        } else if ((uint8_t)ch >= 0x20) {
          if (!outBody.appendStrict(&ch, 1, "oai_esc", 32768U))
            return false;
        }
      }
      return true;
    };
    if (!appLit("{\"model\":\"") || !appStr(jsonEscape(model)) ||
        !appLit("\",\"messages\":[{\"role\":\"system\",\"content\":\"") ||
        !appJsonEscaped(sys.c_str(), sys.length()) || !appLit("\"}"))
      return false;

    if (includeHistory) {
      ChatTurnSnapshot histSnap[4];
      int nHist = collectRecentPromptHistory(histSnap, 4, 1400U);
      for (int k = 0; k < nHist; k++) {
        if (!appLit(",{\"role\":\"user\",\"content\":\"") ||
            !appStr(jsonEscape(histSnap[k].question)) || !appLit("\"}") ||
            !appLit(",{\"role\":\"assistant\",\"content\":\"") ||
            !appStr(jsonEscape(histSnap[k].answer)) || !appLit("\"}"))
          return false;
      }
    }

    uint32_t maxTok =
        maxTokensOverride > 0
            ? maxTokensOverride
            : (uint32_t)(isLlmStoryMode()
                             ? STORY_MAX_TOKENS
                             : (isLlmLongMode() ? LLM_MAX_TOKENS_LONG
                                                : LLM_MAX_TOKENS));
    if (!appLit(",{\"role\":\"user\",\"content\":\"") ||
        !appStr(jsonEscape(question)) || !appLit("\"}],\"max_tokens\":") ||
        !appStr(String(maxTok)))
      return false;
    if (includeTemp) {
      if (!appLit(",\"temperature\":") ||
          !appStr(String(getPersonalityTemperature(), 1)))
        return false;
    }
    if (!appLit(",\"top_p\":0.95"))
      return false;
    if (extraJsonFields.length() > 0 && !appStr(extraJsonFields))
      return false;
    if (!appLit(",\"stream\":true}"))
      return false;
    return true;
  };

  String host = extractUrlHost(endpoint, defaultHost);
  PsramString bodyPsram;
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
  String authVal = String(authHeaderPrefix) + key;
  String ans;
  if (buildOpenAiBodyPsram(true, bodyPsram)) {
    ans = executeLlmStreamingPostBuf(
        tag, endpoint, host, authHeaderName, authVal, bodyPsram.c_str(),
        bodyPsram.length(), guardedCb ? guardedCb : onSentence, false, 300,
        true, true, outTruncated, &statusCode);
  } else {
    Serial.printf("[%s] WARN: PSRAM alloc failed for OpenAI body\n", tag);
    bodyPsram.clear();
    return "";
  }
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
      Serial.printf(
          "[%s] Retrying without temperature (HTTP 400, nothing spoken yet)\n",
          tag);
      if (buildOpenAiBodyPsram(false, bodyPsram)) {
        ans = executeLlmStreamingPostBuf(
            tag, endpoint, host, authHeaderName, authVal, bodyPsram.c_str(),
            bodyPsram.length(), onSentence, false, 300, true, true,
            outTruncated, &statusCode);
      }
      if (statusCode == 404) {
        markDeadLlmModel(tag, model);
      }
    }
  }
  bodyPsram.clear();
  if (outStatusCode)
    *outStatusCode = statusCode;
  return ans;
}

static constexpr const char *kGnaniLlmUrl =
    "https://api.vachana.ai/v1/chat/completions";
static constexpr const char *kGnaniLlmModel = "evon-v3.5";
static std::atomic<bool> s_gnaniLlm403Disabled{false};

static bool hasEmotionBracketCue(const String &s) {
  int pos = 0;
  while (pos < (int)s.length()) {
    int open = s.indexOf('[', pos);
    if (open < 0)
      break;
    int close = s.indexOf(']', open + 1);
    if (close < 0)
      break;
    String inside = s.substring(open + 1, close);
    inside.trim();
    String low = inside;
    low.toLowerCase();
    if (low.length() > 0 && !low.startsWith("action:") &&
        !low.startsWith("mood:")) {
      return true;
    }
    pos = close + 1;
  }
  return false;
}

static String askGnaniLlmInternal(const String &question,
                                  SentenceCallback onSentence,
                                  bool includeHistory, bool *outTruncated) {
  if (s_gnaniLlm403Disabled.load(std::memory_order_acquire)) {
    return "";
  }
  if (gnaniApiKey.length() == 0) {
    Serial.println("[LLM] Gnani key missing");
    return "";
  }
  String extra =
      gnaniThinking ? String("") : String(",\"reasoning_effort\":\"none\"");
  // Story mode hard cap: 700 tokens on all providers (even when thinking is
  // ON). Thinking OFF: 3072 normal / 8192 long; Thinking ON: 4096 normal / 8192
  // long.
  uint32_t maxTok =
      isLlmStoryMode()
          ? STORY_MAX_TOKENS
          : (gnaniThinking
                 ? (uint32_t)(isLlmLongMode() ? LLM_MAX_TOKENS_LONG : 4096)
                 : (uint32_t)(isLlmLongMode() ? LLM_MAX_TOKENS_LONG
                                              : LLM_MAX_TOKENS));
  int statusCode = -1;
  String ans = askOpenAiCompatInternal(
      "GNANI", String(kGnaniLlmUrl), "api.vachana.ai", gnaniApiKey,
      String(kGnaniLlmModel), extra, question, onSentence, includeHistory,
      outTruncated, &statusCode, "X-API-Key-ID", "", maxTok);
  if (statusCode == 403) {
    if (!s_gnaniLlm403Disabled.exchange(true, std::memory_order_acq_rel)) {
      Serial.println("[LLM/Gnani] HTTP 403 SCOPE_NOT_ALLOWED: key lacks LLM "
                     "access; enable LLM in Gnani dashboard");
      addTerminalLog(
          "[LLM/Gnani] HTTP 403: enable LLM access in Gnani dashboard");
    }
    return "";
  }
  if (ans.length() > 0 && !hasEmotionBracketCue(ans)) {
    ans = "[happy] " + ans;
    Serial.println("[LLM] Gnani reply had no emotion cue; added [happy]");
  }
  return ans;
}

static String askGroqInternal(const String &question,
                              SentenceCallback onSentence, bool includeHistory,
                              bool *outTruncated) {
  String model = groqModel.length() ? groqModel : String(DEFAULT_GROQ_MODEL);
  String extra =
      (model.indexOf("gpt-oss") >= 0)
          ? String(
                ",\"reasoning_effort\":\"low\",\"reasoning_format\":\"hidden\"")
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
  String ans = askOpenAiCompatInternal(
      "OPENROUTER", openrouterEndpoint, "openrouter.ai", openrouterKey, model,
      extraLow, question, orGuardedCb ? orGuardedCb : onSentence,
      includeHistory, outTruncated, &statusCode);
  if (statusCode == 404) {
    return "";
  }
  if (!s_orEmitted && ans.length() == 0 && !cancelRequest &&
      statusCode == 400) {
    Serial.println("[OPENROUTER] Retrying with reasoning effort minimal (HTTP "
                   "400, nothing spoken yet)");
    String extraMin =
        ",\"reasoning\":{\"effort\":\"minimal\",\"exclude\":true}";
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
      if (b == '.' && i > 0 && s[i - 1] == '.') {
        return false; // Trailing '..' or '...' is incomplete.
      }
      return (b == '.' || b == '!' || b == '?');
    }
    int lead = i;
    while (lead > 0 && (((uint8_t)s[lead] & 0xC0) == 0x80)) {
      lead--;
    }
    uint8_t lb = (uint8_t)s[lead];
    // Horizontal ellipsis '…' (U+2026: E2 80 A6) is incomplete, never skip it.
    if (lead + 2 == i && lb == 0xE2 && (uint8_t)s[lead + 1] == 0x80 &&
        (uint8_t)s[lead + 2] == 0xA6) {
      return false;
    }
    // Devanagari Purna Viram '।' (E0 A5 A4) or Double Danda '॥' (E0 A5 A5)
    if (lead + 2 == i && lb == 0xE0 && (uint8_t)s[lead + 1] == 0xA5 &&
        ((uint8_t)s[lead + 2] == 0xA4 || (uint8_t)s[lead + 2] == 0xA5)) {
      return true;
    }
    // Urdu full stop '۔' (U+06D4: DB 94) or Arabic question mark '؟' (U+061F:
    // D8 9F)
    if (lead + 1 == i && ((lb == 0xDB && (uint8_t)s[lead + 1] == 0x94) ||
                          (lb == 0xD8 && (uint8_t)s[lead + 1] == 0x9F))) {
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
    // Skip trailing 4-byte emojis, variation selectors, and symbol/dingbat
    // clusters
    bool isSkipCluster =
        ((lb & 0xF8) == 0xF0) || (lb == 0xE2 && lead + 2 == i) ||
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
    // Urdu full stop '۔' (U+06D4: DB 94) or Arabic question mark '؟' (U+061F:
    // D8 9F)
    if (i >= 1 && (((uint8_t)s[i - 1] == 0xDB && (uint8_t)s[i] == 0x94) ||
                   ((uint8_t)s[i - 1] == 0xD8 && (uint8_t)s[i] == 0x9F))) {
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
  if (prov == "gnani")
    return gnaniApiKey.length() > 0 &&
           !s_gnaniLlm403Disabled.load(std::memory_order_acquire);
  if (prov == "openrouter")
    return openrouterKey.length() > 0;
  if (prov == "groq")
    return groqKey.length() > 0;
  return llmKey.length() > 0;
}

static String callLlmFor(const String &prov, const String &question,
                         SentenceCallback onSentence, bool includeHistory,
                         bool *outTruncated, bool singleAttempt = false) {
  if (prov == "gnani")
    return askGnaniLlmInternal(question, onSentence, includeHistory,
                               outTruncated);
  if (prov == "openrouter")
    return askOpenRouterInternal(question, onSentence, includeHistory,
                                 outTruncated);
  if (prov == "groq")
    return askGroqInternal(question, onSentence, includeHistory, outTruncated);
  return askGeminiInternal(question, onSentence, includeHistory, outTruncated,
                           singleAttempt);
}

static const char *llmDisplayLabel(const String &prov) {
  if (prov == "gnani")
    return "Gnani";
  if (prov == "openrouter")
    return "OpenRouter";
  if (prov == "groq")
    return "Groq";
  return "Gemini";
}

static constexpr size_t STORY_TARGET_BYTES = 2200;
static constexpr size_t STORY_MAX_BYTES = 2600;
static constexpr int STORY_MIN_SENTENCES = 6;
static constexpr int STORY_MAX_SENTENCES = 16;

static std::atomic<bool> s_llmLongMode{false};
static std::atomic<bool> s_llmStoryMode{false};
static std::atomic<bool> s_llmStoredMode{false};
static std::atomic<bool> s_geminiCloseDoneThisTurn{false};
static std::atomic<bool> s_geminiFragWarnedThisTurn{false};

bool isLlmLongMode() { return s_llmLongMode.load(std::memory_order_relaxed); }
bool isLlmStoryMode() { return s_llmStoryMode.load(std::memory_order_relaxed); }
bool isLlmStoredMode() {
  return s_llmStoredMode.load(std::memory_order_relaxed);
}

void resetGeminiTlsCloseLatch() {
  s_geminiCloseDoneThisTurn.store(false, std::memory_order_relaxed);
  s_geminiFragWarnedThisTurn.store(false, std::memory_order_relaxed);
}

static int parseRequestedCount(const String &question) {
  String q = question;
  q.toLowerCase();
  // Only inspect count when the user asks for
  // points/steps/items/tips/reasons/list/ways
  const bool asksList = q.indexOf("point") >= 0 || q.indexOf("step") >= 0 ||
                        q.indexOf("item") >= 0 || q.indexOf("tip") >= 0 ||
                        q.indexOf("reason") >= 0 || q.indexOf("ways ") >= 0 ||
                        q.indexOf("rule") >= 0 || q.indexOf("benefit") >= 0 ||
                        q.indexOf("fayde") >= 0 || q.indexOf("faayde") >= 0 ||
                        q.indexOf("baatein") >= 0 || q.indexOf("cheez") >= 0 ||
                        q.indexOf("chiz") >= 0 || q.indexOf("list") >= 0 ||
                        q.indexOf("पॉइंट") >= 0 || q.indexOf("फायदे") >= 0 ||
                        q.indexOf("तरीके") >= 0 || q.indexOf("स्टेप") >= 0;
  if (!asksList)
    return 0;

  // Digit count (1..15); ignore years/model numbers (e.g. 2026) and embedded
  // digits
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
      {"two", 2},   {"three", 3}, {"four", 4},   {"five", 5},  {"six", 6},
      {"seven", 7}, {"eight", 8}, {"nine", 9},   {"ten", 10},  {"teen", 3},
      {"char", 4},  {"chaar", 4}, {"paanch", 5}, {"panch", 5}, {"paach", 5},
      {"pach", 5},  {"chhe", 6},  {"che", 6},    {"saat", 7},  {"aath", 8},
      {"nau", 9},   {"das", 10},  {"दो", 2},     {"तीन", 3},   {"चार", 4},
      {"पांच", 5},   {"पाँच", 5},   {"छह", 6},     {"सात", 7},   {"आठ", 8},
      {"नौ", 9},    {"दस", 10}};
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

static bool hasStoryNegation(const String &q) {
  static const char *const kNeg[] = {
      "mat sunao",    "mat sunana",   "mat suna",   "nahi sunao",
      "nahin sunao",  "nahi chahiye", "no story",   "not a story",
      "don't tell",   "dont tell",    "story nahi", "kahani nahi",
      "kahaani nahi", "कहानी मत",     "मत सुनाओ",    "कहानी नहीं",
      "کہانی مت",     "کہانی نہیں",   "مت سناؤ"};
  for (const char *n : kNeg) {
    if (q.indexOf(n) >= 0)
      return true;
  }
  return false;
}

static bool hasRecitationKeyword(const String &q) {
  static const char *const kRecite[] = {"chalisa", "chaalisa", "aarti",
                                        "mantra",  "bhajan",   "चालीसा",
                                        "आरती",    "मंत्र",      "भजन"};
  for (const char *r : kRecite) {
    if (q.indexOf(r) >= 0)
      return true;
  }
  return false;
}

static const char *detectStoryModeKeyword(const String &question) {
  String q = question;
  q.toLowerCase();
  if (hasStoryNegation(q) || hasRecitationKeyword(q))
    return nullptr;
  static const char *const kStoryKeywords[] = {
      "horror story",   "funny story", "kahani sunao", "kahani sunana",
      "kahani suna do", "aage sunao",  "kahani",       "kahaani",
      "story",          "kissa",       "किस्सा",        "कहानी",
      "स्टोरी",         "आगे सुनाओ",  "کہانی",        "قصہ",          "آگے سناؤ"};
  for (const char *kw : kStoryKeywords) {
    if (q.indexOf(kw) >= 0)
      return kw;
  }
  return nullptr;
}

static const char *detectLongModeKeyword(const String &question) {
  String q = question;
  q.toLowerCase();
  if (hasStoryNegation(q) && !hasRecitationKeyword(q))
    return nullptr;
  static const char *const kLongKeywords[] = {
      "chalisa",       "chaalisa",   "aarti",      "mantra",
      "bhajan",        "story",      "kahani",     "kahaani",
      "स्टोरी",        "कहानी",      "किस्सा",
      "poora sunao",   "pura sunao", "full sunao", "recite",
      "poem",          "kavita",     "lambi",      "detail me batao",
      "explain fully", "चालीसा",     "आरती",       "मंत्र",
      "भजन",           "कहानी",      "कविता",      "पूरा सुनाओ"};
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
  s_llmStoryMode.store(false, std::memory_order_relaxed);
  resetGeminiTlsCloseLatch();
  const char *storyKw =
      saveChatHistory ? detectStoryModeKeyword(question) : nullptr;
  const char *longKw =
      saveChatHistory ? detectLongModeKeyword(question) : nullptr;
  s_llmStoryMode.store(storyKw != nullptr, std::memory_order_relaxed);
  s_llmLongMode.store(storyKw != nullptr || longKw != nullptr,
                      std::memory_order_relaxed);
  if (storyKw) {
    KLOG_DEBUG("[LLM] storyMode=1 reason=%s\n", storyKw);
  } else if (longKw) {
    KLOG_DEBUG("[LLM] longMode=1 reason=%s\n", longKw);
  }

  // Intercept canonical fixed texts (e.g. Hanuman Chalisa) before any LLM call
  if (saveChatHistory) {
    if (const KiwiStoredTextEntry *stored = findStoredTextMatch(question)) {
      s_llmLongMode.store(true, std::memory_order_relaxed);
      s_llmStoryMode.store(false, std::memory_order_relaxed);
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
      addChatHistory(question,
                     String(stored->name) + " (stored canonical text)");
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
      activeProv != "groq" && activeProv != "gnani") {
    Serial.printf("[LLM] WARN: unknown provider '%s', falling back to groq\n",
                  activeProv.c_str());
    activeProv = "groq";
  }
  const char *fallbackOrder[] = {"gemini", "groq", "openrouter"};
  if (activeProv == "gnani" && gnaniApiKey.length() == 0) {
    Serial.println("[LLM] Gnani key missing");
  }
  if (!hasLlmKeyFor(activeProv)) {
    for (const char *cand : fallbackOrder) {
      if (hasLlmKeyFor(cand)) {
        activeProv = cand;
        break;
      }
    }
  }
  KLOG_DEBUG(
      "[LLM] Provider = %s | Memory turns = %d (history=%s, streaming)\n",
      llmDisplayLabel(activeProv), getConversationHistoryCount(),
      saveChatHistory ? "yes" : "no");

  static bool s_failoverEmitted = false;
  static SentenceCallback s_failoverOrigCb = nullptr;
  s_failoverEmitted = false;
  s_executedActionCount = 0;
  s_executeStreamActions = executeActions;
  s_streamActionQuestion = question;
  const bool storyModeEarly = isLlmStoryMode();
  SentenceCallback guardedTopCb = nullptr;
  if (onSentence && !storyModeEarly) {
    s_failoverOrigCb = onSentence;
    guardedTopCb = [](const String &sent, bool isFinal) {
      s_failoverEmitted = true;
      if (s_failoverOrigCb) {
        s_failoverOrigCb(sent, isFinal);
      }
    };
  }
  // In story mode, buffer the full reply and pass nullptr so nothing speaks
  // before validation, teaser check, continuation, and dedupe finish.
  SentenceCallback callCb = storyModeEarly
                                ? SentenceCallback(nullptr)
                                : (guardedTopCb ? guardedTopCb : onSentence);

  ans = callLlmFor(activeProv, question, callCb, saveChatHistory, &ansTruncated,
                   !allowFailover);

  // Empty-200 / stream-drop with nothing emitted: one fresh-socket retry on
  // same provider
  if (!s_failoverEmitted && s_executedActionCount == 0 && ans.length() == 0 &&
      !cancelRequest && s_lastLlmHttpCode == 200 && activeProv == "gemini") {
    Serial.println("[GEMINI] empty HTTP 200 with nothing emitted; retrying "
                   "once on fresh socket");
    closeIdleGeminiTls();
    ansTruncated = false;
    s_lastLlmHttpCode = 0;
    ans = callLlmFor(activeProv, question, callCb, saveChatHistory,
                     &ansTruncated, !allowFailover);
  }

  // F26-gap: one bounded same-provider retry on transient HTTP 5xx (500..504),
  // strictly guarded so retry never runs after any text was emitted/spoken.
  if (!s_failoverEmitted && s_executedActionCount == 0 && ans.length() == 0 &&
      !cancelRequest && s_lastLlmHttpCode >= 500 && s_lastLlmHttpCode <= 504) {
    Serial.printf(
        "[LLM] %s returned transient HTTP %d; retrying same provider once\n",
        llmDisplayLabel(activeProv), s_lastLlmHttpCode);
    waitMs(350, []() -> bool { return (bool)cancelRequest; });
    if (!cancelRequest && !s_failoverEmitted) {
      ansTruncated = false;
      ans = callLlmFor(activeProv, question, callCb, saveChatHistory,
                       &ansTruncated, !allowFailover);
    }
  }

  // F26: Runtime failover across ALL remaining configured providers (2nd +
  // 3rd), strictly guarded so failover never runs after text has already been
  // emitted/spoken.
  const String origProv = activeProv;
  if (allowFailover && !s_failoverEmitted && s_executedActionCount == 0 &&
      ans.length() == 0 && !cancelRequest) {
    const int failCode = s_lastLlmHttpCode;
    const char *failClass =
        (failCode == 401 || failCode == 403 || failCode == 429 ||
         failCode == 404 || failCode == 400)
            ? "permanent"
            : (failCode == 200 ? "empty_200" : "transient");
    String tried1 = activeProv;
    String tried2 = "";
    for (int attempt = 0; attempt < 2 && !s_failoverEmitted &&
                          ans.length() == 0 && !cancelRequest;
         attempt++) {
      String altProv = "";
      for (const char *cand : fallbackOrder) {
        if (tried1 == cand || tried2 == cand || !hasLlmKeyFor(cand))
          continue;
        if (strcmp(cand, "groq") == 0 &&
            isDeadLlmModel("GROQ", groqModel.length()
                                       ? groqModel
                                       : String(DEFAULT_GROQ_MODEL)))
          continue;
        if (strcmp(cand, "openrouter") == 0 &&
            isDeadLlmModel("OPENROUTER",
                           openrouterModel.length()
                               ? openrouterModel
                               : String(DEFAULT_OPENROUTER_MODEL)))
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
      ans =
          callLlmFor(altProv, question, callCb, saveChatHistory, &ansTruncated);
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
  auto normalizeForDedupe = [](const String &raw) -> String {
    String t = stripAudioCues(stripRobotTags(raw));
    t.trim();
    String out;
    out.reserve(t.length() < 200 ? t.length() : 200);
    bool lastSp = false;
    for (size_t i = 0; i < t.length() && out.length() < 200; i++) {
      unsigned char c = (unsigned char)t[i];
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        if (!lastSp && out.length() > 0) {
          out += ' ';
          lastSp = true;
        }
        continue;
      }
      lastSp = false;
      if (c >= 'A' && c <= 'Z')
        c = (unsigned char)(c + ('a' - 'A'));
      out += (char)c;
    }
    while (out.length() > 0) {
      size_t n = out.length();
      char lc = out[n - 1];
      if (lc == ' ' || lc == '.' || lc == '!' || lc == '?') {
        out.remove(n - 1);
      } else if (n >= 3 && (uint8_t)out[n - 3] == 0xE0 &&
                 (uint8_t)out[n - 2] == 0xA5 &&
                 ((uint8_t)out[n - 1] == 0xA4 || (uint8_t)out[n - 1] == 0xA5)) {
        out.remove(n - 3, 3);
      } else if (n >= 2 && (((uint8_t)out[n - 2] == 0xDB &&
                             (uint8_t)out[n - 1] == 0x94) ||
                            ((uint8_t)out[n - 2] == 0xD8 &&
                             (uint8_t)out[n - 1] == 0x9F))) {
        out.remove(n - 2, 2);
      } else {
        break;
      }
    }
    return out;
  };
  static constexpr int kMaxDedupeSents = 48;
  auto splitWordsForJaccard = [](const String &s, std::vector<String> &words) {
    words.clear();
    String cur;
    for (size_t i = 0; i < s.length(); i++) {
      char c = s[i];
      if (c == ' ') {
        if (cur.length() > 0) {
          words.push_back(cur);
          cur = "";
        }
      } else {
        cur += c;
      }
    }
    if (cur.length() > 0)
      words.push_back(cur);
  };
  auto jaccardOverlap = [&](const String &a, const String &b) -> float {
    std::vector<String> wa, wb;
    splitWordsForJaccard(a, wa);
    splitWordsForJaccard(b, wb);
    if (wa.size() < 3 || wb.size() < 3)
      return 0.0f;
    int inter = 0;
    for (const auto &x : wa) {
      for (const auto &y : wb) {
        if (x == y) {
          inter++;
          break;
        }
      }
    }
    int uni = (int)(wa.size() + wb.size()) - inter;
    return (uni > 0) ? ((float)inter / (float)uni) : 0.0f;
  };
  std::vector<String> seenSents;
  std::vector<String> spokenListForPrompt;
  auto recordSeenSentence = [&](const String &raw) {
    if ((int)seenSents.size() >= kMaxDedupeSents)
      return;
    String n = normalizeForDedupe(raw);
    if (n.length() < 4)
      return;
    for (const auto &s : seenSents) {
      if (s == n)
        return;
    }
    seenSents.push_back(n);
    String cleanRaw = stripAudioCues(stripRobotTags(raw));
    cleanRaw.trim();
    if (cleanRaw.length() >= 4) {
      spokenListForPrompt.push_back(cleanRaw);
    }
  };
  auto hasConsecutiveWordRun = [&](const String &a, const String &b,
                                   int minRun) -> bool {
    std::vector<String> wa, wb;
    splitWordsForJaccard(a, wa);
    splitWordsForJaccard(b, wb);
    if ((int)wa.size() < minRun || (int)wb.size() < minRun)
      return false;
    for (int i = 0; i <= (int)wa.size() - minRun; i++) {
      for (int j = 0; j <= (int)wb.size() - minRun; j++) {
        bool match = true;
        for (int k = 0; k < minRun; k++) {
          if (wa[i + k] != wb[j + k]) {
            match = false;
            break;
          }
        }
        if (match)
          return true;
      }
    }
    return false;
  };
  auto isDuplicateSentence = [&](const String &raw) -> bool {
    String n = normalizeForDedupe(raw);
    if (n.length() < 4)
      return false;
    for (const auto &s : seenSents) {
      if (s == n)
        return true;
      if (n.length() >= 16 && s.length() >= 16 &&
          (s.indexOf(n) >= 0 || n.indexOf(s) >= 0))
        return true;
      if (jaccardOverlap(n, s) >= 0.40f)
        return true;
      if (hasConsecutiveWordRun(n, s, 5))
        return true;
    }
    return false;
  };
  // Seed seenSents from the initial answer (split on sentence terminators).
  {
    String initClean = stripAudioCues(stripRobotTags(ans));
    initClean.trim();
    size_t segStart = 0;
    for (size_t i = 0; i < initClean.length(); i++) {
      uint8_t b = (uint8_t)initClean[i];
      bool isTerm = (b == '.' || b == '!' || b == '?' || b == '\n');
      size_t termLen = 1;
      if (!isTerm && i + 2 < initClean.length() && b == 0xE0 &&
          (uint8_t)initClean[i + 1] == 0xA5 &&
          ((uint8_t)initClean[i + 2] == 0xA4 ||
           (uint8_t)initClean[i + 2] == 0xA5)) {
        isTerm = true;
        termLen = 3;
      } else if (!isTerm && i + 1 < initClean.length() &&
                 ((b == 0xDB && (uint8_t)initClean[i + 1] == 0x94) ||
                  (b == 0xD8 && (uint8_t)initClean[i + 1] == 0x9F))) {
        isTerm = true;
        termLen = 2;
      }
      if (isTerm) {
        recordSeenSentence(initClean.substring(segStart, i + termLen));
        i += (termLen - 1);
        segStart = i + 1;
      }
    }
    if (segStart < initClean.length()) {
      recordSeenSentence(initClean.substring(segStart));
    }
  }

  auto containsAnySentenceTerminator = [](const String &s) -> bool {
    for (size_t i = 0; i < s.length(); i++) {
      uint8_t b = (uint8_t)s[i];
      if (b == '.' || b == '!' || b == '?')
        return true;
      if (i + 2 < s.length() && b == 0xE0 && (uint8_t)s[i + 1] == 0xA5 &&
          ((uint8_t)s[i + 2] == 0xA4 || (uint8_t)s[i + 2] == 0xA5))
        return true;
      if (i + 1 < s.length() && ((b == 0xDB && (uint8_t)s[i + 1] == 0x94) ||
                                 (b == 0xD8 && (uint8_t)s[i + 1] == 0x9F)))
        return true;
    }
    return false;
  };

  auto countStorySentences = [](const String &s) -> int {
    int count = 0;
    bool inTerm = false;
    const size_t n = s.length();
    for (size_t i = 0; i < n;) {
      uint8_t c = (uint8_t)s[i];
      if (c == '.' || c == '!' || c == '?') {
        if (!inTerm) {
          count++;
          inTerm = true;
        }
        i++;
        continue;
      }
      if (i + 2 < n && c == 0xE0 && (uint8_t)s[i + 1] == 0xA5 &&
          ((uint8_t)s[i + 2] == 0xA4 || (uint8_t)s[i + 2] == 0xA5)) {
        if (!inTerm) {
          count++;
          inTerm = true;
        }
        i += 3;
        continue;
      }
      if (i + 1 < n && ((c == 0xDB && (uint8_t)s[i + 1] == 0x94) ||
                        (c == 0xD8 && (uint8_t)s[i + 1] == 0x9F))) {
        if (!inTerm) {
          count++;
          inTerm = true;
        }
        i += 2;
        continue;
      }
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '"' &&
          c != '\'') {
        inTerm = false;
      }
      i++;
    }
    return count;
  };
  auto endsWithQuestionOrEllipsis = [](const String &s) -> const char * {
    int end = (int)s.length();
    while (end > 0) {
      char ch = s[end - 1];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '"' ||
          ch == '\'') {
        end--;
      } else {
        break;
      }
    }
    if (end <= 0)
      return nullptr;
    if (s[end - 1] == '?')
      return "question";
    if (end >= 2 && (uint8_t)s[end - 2] == 0xD8 && (uint8_t)s[end - 1] == 0x9F)
      return "question";
    if (end >= 3 && s[end - 1] == '.' && s[end - 2] == '.' && s[end - 3] == '.')
      return "ellipsis";
    if (end >= 3 && (uint8_t)s[end - 3] == 0xE2 &&
        (uint8_t)s[end - 2] == 0x80 && (uint8_t)s[end - 1] == 0xA6)
      return "ellipsis";
    return nullptr;
  };

  auto isMetaIntroSentence = [](const String &s) -> bool {
    String l = s;
    l.toLowerCase();
    return (
        l.indexOf("taiyaar ho jao") >= 0 || l.indexOf("kahani sunata") >= 0 ||
        l.indexOf("kahani sunne") >= 0 || l.indexOf("ready for a story") >= 0 ||
        l.indexOf("ready to hear") >= 0 || l.indexOf("let me tell you") >= 0 ||
        l.indexOf("here is a story") >= 0 || l.indexOf("सुनने के लिए तैयार") >= 0 ||
        l.indexOf("कहानी सुनाता") >= 0 || l.indexOf("तैयार हो जाओ") >= 0);
  };
  auto hasUnquotedQuestion = [](const String &s) -> bool {
    bool inQuote = false;
    for (size_t i = 0; i < s.length(); i++) {
      char c = s[i];
      if (c == '"') {
        inQuote = !inQuote;
        continue;
      }
      if (!inQuote && c == '?')
        return true;
      if (!inQuote && i + 1 < s.length() && (uint8_t)c == 0xD8 &&
          (uint8_t)s[i + 1] == 0x9F)
        return true;
    }
    return false;
  };
  auto splitIntoSentencesPreserveCues = [](const String &text,
                                           std::vector<String> &out) {
    out.clear();
    size_t segStart = 0;
    const size_t n = text.length();
    for (size_t i = 0; i < n; i++) {
      uint8_t b = (uint8_t)text[i];
      bool isTerm = (b == '.' || b == '!' || b == '?' || b == '\n');
      size_t termLen = 1;
      if (!isTerm && i + 2 < n && b == 0xE0 && (uint8_t)text[i + 1] == 0xA5 &&
          ((uint8_t)text[i + 2] == 0xA4 || (uint8_t)text[i + 2] == 0xA5)) {
        isTerm = true;
        termLen = 3;
      } else if (!isTerm && i + 1 < n &&
                 ((b == 0xDB && (uint8_t)text[i + 1] == 0x94) ||
                  (b == 0xD8 && (uint8_t)text[i + 1] == 0x9F))) {
        isTerm = true;
        termLen = 2;
      }
      if (isTerm) {
        String seg = text.substring(segStart, i + termLen);
        seg.trim();
        if (seg.length() >= 4)
          out.push_back(seg);
        i += (termLen - 1);
        segStart = i + 1;
      }
    }
    if (segStart < n) {
      String seg = text.substring(segStart);
      seg.trim();
      if (seg.length() >= 4)
        out.push_back(seg);
    }
  };

  const bool storyMode = isLlmStoryMode();
  const int reqCount = saveChatHistory ? parseRequestedCount(question) : 0;
  const int maxContinuations = storyMode ? 1 : 2;
  const uint32_t contDeadlineMs = millis() + (storyMode ? 90000UL : 45000UL);
  int continuations = 0;
  int lastStorySents = 0;
  size_t lastStoryBytes = 0;
  bool lastStoryComplete = false;
  const char *lastFinishReason = ansTruncated ? "length" : "stop";

  // Story initial dedupe & meta-intro strip (no generate-then-discard teaser call).
  if (storyMode && saveChatHistory && !cancelRequest && ans.length() > 0) {
    // Dedupe the full buffered first story answer + drop meta-intro if present.
    std::vector<String> initParts;
    splitIntoSentencesPreserveCues(ans, initParts);
    if (initParts.size() >= 2 && isMetaIntroSentence(initParts[0])) {
      initParts.erase(initParts.begin());
    }
    seenSents.clear();
    spokenListForPrompt.clear();
    String dedupedInit;
    for (const auto &p : initParts) {
      if (isDuplicateSentence(p)) {
        Serial.println("[LLM] story dedupe dropped repeat");
        continue;
      }
      recordSeenSentence(p);
      if (dedupedInit.length() > 0)
        dedupedInit += ' ';
      dedupedInit += p;
    }
    if (dedupedInit.length() > 0)
      ans = dedupedInit;
  }

  while (saveChatHistory && !cancelRequest && ans.length() > 0 &&
         continuations < maxContinuations && ans.length() < 24000 &&
         (int32_t)(millis() - contDeadlineMs) < 0) {
    const int gotCount = (reqCount > 0) ? countNumberedPoints(ans) : 0;
    const bool needLength = ansTruncated;
    const bool needCount =
        (reqCount > 0 && gotCount > 0 && gotCount < reqCount);
    bool needCut = !needLength && !needCount && !hasCompleteSentenceEnd(ans);
    if (needCut && !storyMode) {
      String cleanCheck = stripAudioCues(stripRobotTags(ans));
      cleanCheck.trim();
      bool hasAct =
          (ans.indexOf("[ACTION:") >= 0 || ans.indexOf("[action:") >= 0);
      if (cleanCheck.length() < 280 &&
          (hasAct || containsAnySentenceTerminator(cleanCheck))) {
        needCut = false;
      }
    }

    const char *storyReason = nullptr;
    int storyNeedMore = 0;
    if (storyMode) {
      String cleanStory = stripAudioCues(stripRobotTags(ans));
      cleanStory.trim();
      lastStorySents = countStorySentences(cleanStory);
      lastStoryBytes = cleanStory.length();
      const char *badEnd = endsWithQuestionOrEllipsis(cleanStory);
      const bool hasQ = hasUnquotedQuestion(cleanStory);
      bool cleanEnd = (!badEnd && hasCompleteSentenceEnd(ans) && !needLength && !hasQ);
      bool storyComplete =
          (lastStorySents >= STORY_MIN_SENTENCES && cleanEnd);
      lastStoryComplete = storyComplete;
      if (storyComplete) {
        Serial.printf("[LLM] story complete sentences=%d bytes=%u\n",
                      lastStorySents, (unsigned)lastStoryBytes);
        break;
      }
      if (lastStorySents < STORY_MIN_SENTENCES) {
        storyNeedMore = STORY_MIN_SENTENCES - lastStorySents;
        storyReason = "short";
      } else {
        storyNeedMore = 2;
        storyReason = "ending";
      }
    }

    if (!needLength && !needCount && !needCut && !storyReason)
      break;

    const char *reason =
        storyReason ? storyReason
                    : (needLength ? "length" : (needCount ? "count" : "cut"));
    continuations++;
    if (storyMode && storyReason) {
      Serial.printf("[LLM] story continuation have=%d need=%d attempt=%d\n",
                    lastStorySents, storyNeedMore, continuations);
    } else {
      KLOG_DEBUG("[LLM] continuation %d reason=%s\n", continuations, reason);
    }

    String cleanPartial = stripAudioCues(stripRobotTags(ans));
    cleanPartial.trim();
    const size_t tailKeepBytes = 500U;
    int tailStart = (cleanPartial.length() > tailKeepBytes)
                        ? (int)(cleanPartial.length() - tailKeepBytes)
                        : 0;
    // F29: advance tailStart to a valid UTF-8 codepoint boundary (never split
    // 0x80..0xBF)
    while (tailStart < (int)cleanPartial.length() &&
           (((uint8_t)cleanPartial[tailStart] & 0xC0) == 0x80)) {
      tailStart++;
    }
    String tail = cleanPartial.substring(tailStart);

    String contPrompt;
    if (storyMode) {
      if (storyNeedMore <= 3) {
        contPrompt =
            "[CONTINUATION: already have " + String(lastStorySents) +
            " sentences, write the final 2-3 sentences with a clear ending. "
            "Do not restart, no intro/teaser, no question.]\n";
      } else {
        contPrompt = "[CONTINUATION: already have " + String(lastStorySents) +
                     " sentences, write EXACTLY " + String(storyNeedMore) +
                     " more sentences continuing the story with a clear ending "
                     "in the last sentence. "
                     "Do not restart, no intro/teaser, no question.]\n";
      }
      contPrompt +=
          "Already written, do not repeat any of these in any words:\n";
      for (size_t idx = 0; idx < spokenListForPrompt.size(); idx++) {
        contPrompt += String((unsigned)(idx + 1)) + ". " +
                      spokenListForPrompt[idx] + "\n";
      }
    } else if (needCount) {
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
    if (isGnaniTtsSelected()) {
      if (storyMode) {
        contPrompt +=
            "\nSCRIPT: Devanagari Hindi only, dost \"tum\" (no "
            "\"aap\"/\"ji\"), "
            "English cues in brackets. Pure English story stays English.";
      } else {
        contPrompt += getGnaniScriptRule();
        contPrompt += " Start each sentence with 1 emotion cue in brackets and "
                      "end with a proper complete ending (never '...').";
      }
    } else if (llmProvider == "gnani") {
      contPrompt +=
          "\nKeep the exact same language and script as the last part. "
          "Never switch script mid-answer. Start each sentence with 1 "
          "emotion cue in brackets and end with a proper complete ending "
          "(never '...').";
    }

    // Stream continuation sentences to TTS immediately while keeping F29
    // overlap trim AND per-turn normalised sentence deduplication across every
    // continuation sentence.
    bool contTrunc = false;
    bool contFirstChecked = false;
    bool contAnyEmitted = false;
    bool contDedupedAny = false;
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
        while (cut < seg.length() && (((uint8_t)seg[cut] & 0xC0) == 0x80)) {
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
      if (dst.length() > 0 && dst[dst.length() - 1] != ' ' && piece[0] != ' ' &&
          piece[0] != '.' && piece[0] != '!' && piece[0] != '?' &&
          piece[0] != ',') {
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
          contDedupedAny = true;
          return;
        }
        contFirstChecked = true;
      }
      if (isDuplicateSentence(piece)) {
        Serial.println("[LLM] story dedupe dropped repeat");
        contDedupedAny = true;
        return;
      }
      recordSeenSentence(piece);
      if (!storyMode && onSentence) {
        onSentence(piece, false);
      }
      appendToAccum(contEmittedText, piece);
      contAnyEmitted = true;
    };

    uint32_t contFree0 = ESP.getFreeHeap();
    uint32_t contMax0 = ESP.getMaxAllocHeap();
    const bool sharedGnani = (sttProvider == "gnani" && ttsProvider == "gnani");
    Serial.printf("[HEAP] Continuation heap check: free=%lu maxblk=%lu\n",
                  (unsigned long)contFree0, (unsigned long)contMax0);
    if (contMax0 < KIWI_VOICE_MIN_MAXBLK || contFree0 < 18000UL) {
      bool freedAny = false;
      // Only close other-provider idle sockets; preserve shared Gnani & active
      // TTS
      if (!ttsIsAsyncActive()) {
        uint32_t ttsFreeBefore = ESP.getFreeHeap();
        closeIdleTtsTls();
        if (ESP.getFreeHeap() > ttsFreeBefore)
          freedAny = true;
      }
      if (activeProv != "gemini" && activeProv != "gnani" &&
          closeIdleGeminiTls()) {
        freedAny = true;
      }
      if (!sharedGnani && closeIdleSttTls()) {
        freedAny = true;
      }
      if (freedAny) {
        Serial.printf("[HEAP] Continuation freed idle TLS: free=%lu->%lu "
                      "maxblk=%lu->%lu\n",
                      (unsigned long)contFree0,
                      (unsigned long)ESP.getFreeHeap(), (unsigned long)contMax0,
                      (unsigned long)ESP.getMaxAllocHeap());
      }
    }
    auto emitContSorry = [&]() {
      const char *sorryLine = isGnaniTtsSelected()
                                  ? "[sad] माफ़ करना, कहानी बीच में रुक गई।"
                                  : "[sad] Sorry, kahani beech me ruk gayi.";
      Serial.println("[LLM] Continuation stopped: low heap, speaking sorry");
      if (onSentence) {
        onSentence(String(sorryLine), false);
      }
      lastFinishReason = "incomplete";
    };
    if (ESP.getMaxAllocHeap() <= 8000UL) {
      uint32_t waitStart = millis();
      while (!cancelRequest && ESP.getMaxAllocHeap() <= 8000UL &&
             (uint32_t)(millis() - waitStart) < 2000UL) {
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      if (ESP.getMaxAllocHeap() <= 8000UL) {
        emitContSorry();
        break;
      }
      Serial.printf("[HEAP] Continuation recovered after %lums: maxblk=%lu\n",
                    (unsigned long)(millis() - waitStart),
                    (unsigned long)ESP.getMaxAllocHeap());
    }

    Serial.printf("[LLM] continuation %d streaming sentences to TTS\n",
                  continuations);
    s_lastLlmHttpCode = 0;
    String cont =
        callLlmFor(activeProv, contPrompt, contCb, false, &contTrunc, true);
    int contCode = s_lastLlmHttpCode;
    // Retry once on a fresh socket only if nothing has been emitted yet (zero
    // duplicates)
    if (!contAnyEmitted && !contDedupedAny && cont.length() == 0 &&
        !cancelRequest &&
        (contCode == -11 || contCode == -3 || contCode == -2 ||
         contCode == -4 || contCode == -5 || contCode == -1)) {
      Serial.printf("[LLM] continuation %d HTTP %d on reused socket -> "
                    "retrying once on fresh socket\n",
                    continuations, contCode);
      closeIdleGeminiTls();
      if (!sharedGnani && ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) {
        closeIdleSttTls();
      }
      s_lastLlmHttpCode = 0;
      cont =
          callLlmFor(activeProv, contPrompt, contCb, false, &contTrunc, true);
      contCode = s_lastLlmHttpCode;
    }
    // If still failed with nothing emitted, try alternate configured provider
    // (max 1 when low heap)
    if (!contAnyEmitted && !contDedupedAny && cont.length() == 0 &&
        !cancelRequest && allowFailover) {
      const char *altList[] = {"groq", "gemini", "openrouter"};
      int maxAlts = (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK) ? 1 : 3;
      int altTried = 0;
      for (const char *cand : altList) {
        if (altTried >= maxAlts)
          break;
        if (activeProv != cand && hasLlmKeyFor(cand)) {
          altTried++;
          Serial.printf("[LLM] continuation %d trying alternate provider %s "
                        "(prev HTTP %d)\n",
                        continuations, cand, contCode);
          s_lastLlmHttpCode = 0;
          cont = callLlmFor(cand, contPrompt, contCb, false, &contTrunc, true);
          if (cont.length() > 0 || contAnyEmitted || contDedupedAny)
            break;
        }
      }
    }
    if (!contAnyEmitted && !contDedupedAny && cont.length() == 0 &&
        !cancelRequest &&
        (ESP.getMaxAllocHeap() < KIWI_VOICE_MIN_MAXBLK ||
         s_lastLlmHttpCode == -1)) {
      emitContSorry();
      break;
    }
    if (contAnyEmitted && cont.length() == 0) {
      Serial.printf("[LLM] continuation %d stopped mid-stream after emitting "
                    "%u bytes (no duplicate retry)\n",
                    continuations, (unsigned)contEmittedText.length());
    }
    if (!contAnyEmitted && contDedupedAny) {
      Serial.printf("[LLM] continuation %d emitted only duplicates; stopping "
                    "loop cleanly\n",
                    continuations);
      lastFinishReason = "stop";
      break;
    }
    String contTrim =
        contAnyEmitted ? contEmittedText : trimLeadingOverlap(cont);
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

  if (storyMode) {
    String cleanEndStory = stripAudioCues(stripRobotTags(ans));
    cleanEndStory.trim();
    lastStorySents = countStorySentences(cleanEndStory);
    lastStoryBytes = cleanEndStory.length();
    const bool hasQ = hasUnquotedQuestion(cleanEndStory);
    lastStoryComplete =
        (lastStorySents >= STORY_MIN_SENTENCES &&
         !endsWithQuestionOrEllipsis(cleanEndStory) &&
         !hasQ && hasCompleteSentenceEnd(ans) && !ansTruncated);
    Serial.printf("[LLM] story sentences=%d bytes=%u complete=%d cont=%d\n",
                  lastStorySents, (unsigned)lastStoryBytes,
                  lastStoryComplete ? 1 : 0, continuations);
    // Emit validated buffered story sentences to TTS now (Fix 1).
    if (onSentence && ans.length() > 0 && !cancelRequest) {
      std::vector<String> emitSents;
      splitIntoSentencesPreserveCues(ans, emitSents);
      Serial.printf("[LLM] story buffered emit sentences=%u bytes=%u cont=%d\n",
                    (unsigned)emitSents.size(), (unsigned)ans.length(),
                    continuations);
      for (size_t i = 0; i < emitSents.size() && !cancelRequest; i++) {
        s_failoverEmitted = true;
        onSentence(emitSents[i], (i + 1 == emitSents.size()));
      }
    }
  }

  bool endedIncomplete = (ans.length() > 0 && !hasCompleteSentenceEnd(ans)) ||
                         (strcmp(lastFinishReason, "incomplete") == 0);
  if (endedIncomplete) {
    lastFinishReason = "incomplete";
  }

  s_llmStreamActive.store(false, std::memory_order_release);
  uint32_t llmFree = ESP.getFreeHeap();
  uint32_t llmMaxBlk = ESP.getMaxAllocHeap();
  Serial.printf(
      "[HEAP] After LLM: free=%lu maxblk=%lu ratio=%lu%%\n",
      (unsigned long)llmFree, (unsigned long)llmMaxBlk,
      (unsigned long)(llmFree > 0 ? (llmMaxBlk * 100UL) / llmFree : 0));
  kiwiLogThinking(llmDisplayLabel(activeProv), s_lastLlmTtftMs,
                  (uint32_t)(millis() - askStartedAt), ans.length(),
                  lastFinishReason, continuations);
  KLOG_DEBUG("[LLM] finish=%s ansLen=%u continuations=%d\n", lastFinishReason,
             (unsigned)ans.length(), continuations);

  restoreWebAndAP(apWasUp);
  s_executeStreamActions = false;

  if (endedIncomplete && ans.length() > 0) {
    Serial.println("[LLM] WARN: reply ended incomplete; finish=incomplete (not "
                   "marking complete)");
    String trimmed = trimTruncatedReply(ans);
    if (trimmed.length() > 0) {
      ans = trimmed;
    }
    if (ans.length() < 120) {
      ans += " (Sorry, my reply got cut off before finishing.)";
    }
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
      if ((isLlmLongMode() || histVal.length() > 350) &&
          histVal.length() > 300) {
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
    String host =
        extractUrlHost(llmEndpoint, "generativelanguage.googleapis.com");
    if (host.length() > 0) {
      SemaphoreHandle_t mux = getGeminiTlsMutex();
      if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(5000)) == pdTRUE) {
        if (!s_geminiTls.client.connected()) {
          uint32_t maxBlkNow = ESP.getMaxAllocHeap();
          uint32_t heapBefore = ESP.getFreeHeap();
          if (maxBlkNow < KIWI_VOICE_MIN_MAXBLK) {
            Serial.printf("[GEMINI] Pre-warm skipped in task (maxblk=%lu < %lu "
                          "free=%lu)\n",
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
    if (s_geminiTls.lastUsedAt != 0 &&
        (uint32_t)(millis() - s_geminiTls.lastUsedAt) < 10000UL) {
      xSemaphoreGive(mux);
      return false;
    }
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
  if (!didClose &&
      !s_geminiFragWarnedThisTurn.load(std::memory_order_relaxed) &&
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

  if (canRun() && llmProvider == "gnani") {
    // Keep only the selected LLM warm; never hold Gemini warm alongside Gnani.
    closeIdleGeminiTls();
  }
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
              Serial.printf("[GEMINI] Pre-warm skipped in task (maxblk=%lu < "
                            "%lu free=%lu)\n",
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

  // Strictly sequential: only start selected TTS prewarm AFTER Gemini handshake
  // finished. If Gnani LLM is selected and TTS is Gnani,
  // prewarmSelectedTtsTlsAsync() warms api.vachana.ai once.
  bool wantTtsPrewarm =
      (((ttsProvider == "fish" || ttsProvider == "fishaudio") &&
        fishKey.length() > 0) ||
       ((ttsProvider == "gnani" || ttsProvider == "gnani_realtime") &&
        gnaniApiKey.length() > 0) ||
       (ttsProvider == "azure" && azureApiKey.length() > 0));
  if (canRun() && llmProvider == "gnani" && ttsProvider != "gnani" &&
      gnaniApiKey.length() > 0 &&
      !s_gnaniLlm403Disabled.load(std::memory_order_acquire)) {
    uint32_t maxBlkGn = ESP.getMaxAllocHeap();
    if (maxBlkGn >= KIWI_VOICE_MIN_MAXBLK) {
      Serial.println("[LLM/Gnani] Pre-warm api.vachana.ai skipped (shared TTS "
                     "socket not selected)");
    } else {
      Serial.printf("[LLM/Gnani] Pre-warm skipped (maxblk=%lu < %lu)\n",
                    (unsigned long)maxBlkGn,
                    (unsigned long)KIWI_VOICE_MIN_MAXBLK);
    }
  }
  // Next turn starts with STT: warm selected Gnani STT (shared with Gnani TTS)
  // first
  extern bool isSttPrewarmInFlight();
  extern bool isTtsPrewarmInFlight();
  const bool sharedGnaniMode =
      (sttProvider == "gnani" && ttsProvider == "gnani");
  if (sttProvider == "gnani" && gnaniApiKey.length() > 0 && !isSttTlsWarm()) {
    uint32_t sttFree = ESP.getFreeHeap();
    uint32_t sttMaxBlk = ESP.getMaxAllocHeap();
    if (!canRun()) {
      Serial.println("[PREWARM] skip leg=stt reason=busy");
    } else if (sttMaxBlk >= KIWI_VOICE_MIN_MAXBLK && sttFree >= 26000) {
      prewarmSttTlsAsync();
      uint32_t waitStart = millis();
      while (isSttPrewarmInFlight() &&
             (uint32_t)(millis() - waitStart) < 6000UL) {
        vTaskDelay(pdMS_TO_TICKS(25));
      }
    } else {
      Serial.println("[PREWARM] skip leg=stt reason=heap");
    }
  }
  // Do NOT prewarm a second api.vachana.ai socket when STT+TTS share one Gnani
  // socket
  if (!sharedGnaniMode && wantTtsPrewarm && !isSelectedTtsTlsWarm()) {
    uint32_t ttsFree = ESP.getFreeHeap();
    uint32_t maxBlkAfter = ESP.getMaxAllocHeap();
    if (!canRun()) {
      Serial.println("[PREWARM] skip leg=tts reason=busy");
    } else if (maxBlkAfter < KIWI_VOICE_MIN_MAXBLK || ttsFree < 26000) {
      Serial.println("[PREWARM] skip leg=tts reason=heap");
    } else {
      prewarmSelectedTtsTlsAsync();
      uint32_t waitStart = millis();
      while (isTtsPrewarmInFlight() &&
             (uint32_t)(millis() - waitStart) < 6000UL) {
        vTaskDelay(pdMS_TO_TICKS(25));
      }
    }
  }

  s_seqPrewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmVoiceTlsSequentialAsync() {
  if (WiFi.status() != WL_CONNECTED)
    return;
  if (busyProcessing || isSpeechPlaying() || ttsIsAsyncActive() ||
      s_llmStreamActive.load(std::memory_order_acquire)) {
    if (busyProcessing) {
      Serial.println("[PREWARM] skip leg=both reason=busy_endpoint");
    }
    return;
  }
  bool needGemini = (llmProvider == "gemini" && llmKey.length() > 0 &&
                     !isGeminiTlsWarm() && !isGeminiPrewarmInFlight());
  bool needTts = ((((ttsProvider == "fish" || ttsProvider == "fishaudio") &&
                    fishKey.length() > 0) ||
                   ((ttsProvider == "gnani" || ttsProvider == "gnani_realtime") &&
                    gnaniApiKey.length() > 0) ||
                   (ttsProvider == "azure" && azureApiKey.length() > 0)) &&
                  !isSelectedTtsTlsWarm());
  bool needStt =
      (sttProvider == "gnani" && gnaniApiKey.length() > 0 && !isSttTlsWarm());
  if (!needGemini && !needTts && !needStt)
    return;
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  if (maxBlk < KIWI_VOICE_MIN_MAXBLK) {
    Serial.printf("[PREWARM] Sequential prewarm skipped (maxblk=%lu < %lu)\n",
                  (unsigned long)maxBlk, (unsigned long)KIWI_VOICE_MIN_MAXBLK);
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

struct WakeLlmPrewarmArgs {
  String prov;
  String host;
};

static void prewarmSelectedLlmOnWakeTask(void *arg) {
  WakeLlmPrewarmArgs *args = (WakeLlmPrewarmArgs *)arg;
  if (args && WiFi.status() == WL_CONNECTED && args->host.length() > 0) {
    SemaphoreHandle_t mux = getGeminiTlsMutex();
    if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(2000)) == pdTRUE) {
      bool alreadyWarm = (s_geminiTls.lastUsedAt != 0 &&
                          s_geminiTls.host == args->host &&
                          s_geminiTls.client.connected() &&
                          s_geminiTls.client.available() == 0 &&
                          (uint32_t)(millis() - s_geminiTls.lastUsedAt) <=
                              KIWI_TLS_REUSE_WINDOW_MS);
      if (!alreadyWarm) {
        uint32_t maxBlkNow = ESP.getMaxAllocHeap();
        uint32_t freeNow = ESP.getFreeHeap();
        if (maxBlkNow < KIWI_VOICE_MIN_MAXBLK || freeNow < 26000UL) {
          Serial.printf("[LLM] wake prewarm skipped reason=heap free=%lu maxblk=%lu\n",
                        (unsigned long)freeNow, (unsigned long)maxBlkNow);
        } else {
          Serial.printf("[LLM] wake prewarm start provider=%s host=%s\n",
                        args->prov.c_str(), args->host.c_str());
          ensureDns(args->host);
          s_geminiTls.reset();
          s_geminiTls.client.setCACert(kiwiRootCasForHost(args->host.c_str()));
          s_geminiTls.client.setTimeout(10000);
          s_geminiTls.client.setHandshakeTimeout(8);
          s_geminiTls.client.setNoDelay(true);
          uint32_t c0 = millis();
          if (s_geminiTls.client.connect(args->host.c_str(), 443)) {
            uint32_t ms = (uint32_t)(millis() - c0);
            s_geminiTls.host = args->host;
            s_geminiTls.lastUsedAt = millis();
            resetGeminiTlsCloseLatch();
            Serial.printf("[LLM] wake prewarm done ms=%lu reused_next=1\n",
                          (unsigned long)ms);
          } else {
            uint32_t ms = (uint32_t)(millis() - c0);
            s_geminiTls.reset();
            Serial.printf("[LLM] wake prewarm failed ms=%lu provider=%s\n",
                          (unsigned long)ms, args->prov.c_str());
          }
        }
      }
      xSemaphoreGive(mux);
    }
  }
  delete args;
  s_prewarmInFlight.store(false, std::memory_order_release);
  vTaskDelete(nullptr);
}

void prewarmSelectedLlmOnWakeAsync() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[LLM] wake prewarm skipped reason=wifi_offline");
    return;
  }
  String host = "";
  if (llmProvider == "gemini") {
    if (llmKey.length() == 0) {
      Serial.println("[LLM] wake prewarm skipped reason=no_key");
      return;
    }
    host = extractUrlHost(llmEndpoint, "generativelanguage.googleapis.com");
  } else if (llmProvider == "gnani") {
    if (gnaniApiKey.length() == 0 ||
        s_gnaniLlm403Disabled.load(std::memory_order_acquire)) {
      Serial.println("[LLM] wake prewarm skipped reason=no_key_or_403");
      return;
    }
    host = "api.vachana.ai";
  } else {
    Serial.printf("[LLM] wake prewarm skipped reason=no_persistent_socket provider=%s\n",
                  llmProvider.c_str());
    return;
  }

  uint32_t freeH = ESP.getFreeHeap();
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  uint32_t freePs = psramFound() ? ESP.getFreePsram() : 0;
  if (freeH < 26000UL || maxBlk < KIWI_VOICE_MIN_MAXBLK ||
      (psramFound() && freePs < 80000UL)) {
    Serial.printf("[LLM] wake prewarm skipped reason=heap free=%lu maxblk=%lu psram=%lu\n",
                  (unsigned long)freeH, (unsigned long)maxBlk,
                  (unsigned long)freePs);
    return;
  }

  SemaphoreHandle_t mux = getGeminiTlsMutex();
  if (!mux || xSemaphoreTake(mux, 0) != pdTRUE) {
    Serial.println("[LLM] wake prewarm skipped reason=mutex_busy");
    return;
  }
  bool alreadyWarm = (s_geminiTls.lastUsedAt != 0 &&
                      s_geminiTls.host == host &&
                      s_geminiTls.client.connected() &&
                      s_geminiTls.client.available() == 0 &&
                      (uint32_t)(millis() - s_geminiTls.lastUsedAt) <= KIWI_TLS_REUSE_WINDOW_MS);
  xSemaphoreGive(mux);
  if (alreadyWarm) {
    return;
  }

  bool expected = false;
  if (!s_prewarmInFlight.compare_exchange_strong(expected, true,
                                                 std::memory_order_acq_rel)) {
    Serial.println("[LLM] wake prewarm skipped reason=in_flight");
    return;
  }
  WakeLlmPrewarmArgs *args = new (std::nothrow) WakeLlmPrewarmArgs{llmProvider, host};
  if (!args ||
      xTaskCreatePinnedToCore(prewarmSelectedLlmOnWakeTask, "llm_wake_pw", 6144,
                              args, 1, nullptr, 0) != pdPASS) {
    delete args;
    s_prewarmInFlight.store(false, std::memory_order_release);
    Serial.println("[LLM] wake prewarm skipped reason=task_create_failed");
  }
}
