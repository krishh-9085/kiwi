#include "ai/AiLlmService.h"

#include "ai/AiTransport.h"

#include "ai/AiChatHistory.h"

#include "core/Timing.h"

#include "ai/AiTextTools.h"

#include "memory/MemoryService.h"

#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"

#include "behavior/InteractionManager.h"

#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"

#include "integrations/WeatherService.h"
#include "net/WifiManager.h"

#include "web/WebPortal.h"

#include <WiFi.h>

#include <HTTPClient.h>

#include <WiFiClientSecure.h>
#include <time.h>

static String getLlmTimeContextPrompt() {
  struct tm ti;
  if (timeSynced && getLocalTime(&ti, 5)) {
    const char *DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const char *dayStr = (ti.tm_wday >= 0 && ti.tm_wday < 7) ? DAYS[ti.tm_wday] : "";
    const char *period = "Night";
    if (ti.tm_hour >= 5 && ti.tm_hour < 12) period = "Morning";
    else if (ti.tm_hour >= 12 && ti.tm_hour < 17) period = "Afternoon";
    else if (ti.tm_hour >= 17 && ti.tm_hour < 21) period = "Evening";
    int h12 = ti.tm_hour % 12;
    if (h12 == 0) h12 = 12;
    char buf[48];
    snprintf(buf, sizeof(buf), "%02d:%02d %s (%s, %s)", h12, ti.tm_min,
             (ti.tm_hour >= 12) ? "PM" : "AM", period, dayStr);
    return String(" [CLOCK: ") + buf +
           " — background reference ONLY. NEVER mention time, date, day, or morning/evening unless the user explicitly asks about time/date.]";
  }
  return " [CLOCK: Current local time is unknown; never guess time of day or say Good morning/afternoon/evening/night unless asked.]";
}

static String getLlmWeatherContextPrompt() {
  if (!hasValidWeatherData())
    return "";
  String city = weatherCity;
  String desc = weatherDesc;
  int tempC = (int)roundf(weatherTemp);
  if (displayLock(30)) {
    city = weatherCity;
    desc = weatherDesc;
    tempC = (int)roundf(weatherTemp);
    displayUnlock();
  }
  if (!desc.length())
    return "";
  String out = " [WEATHER: ";
  if (city.length() > 0) {
    out += city;
    out += ", ";
  }
  out += String(tempC) + "C, " + desc +
         " — background reference ONLY. NEVER mention weather, temperature, or city unless the user explicitly asks about weather.]";
  return out;
}

static String getLlmRemindersContextPrompt() {
  if (getActiveReminderCount() <= 0) {
    return " [ACTIVE REMINDERS: None]";
  }
  return String(" [ACTIVE REMINDERS: ") + getRemindersSummary(false) + "]";
}

static String getReplyLangInstruction() {
  bool isSerious = (normalizePersonalityMode(personalityMode) == "serious");
  const char *lengthTone =
      isSerious
          ? "Keep simple greetings 2 sentences; whenever asked any question, "
            "explanation, alphabet, counting, table, list, prayer, chalisa, "
            "mantra, story, poem, or recipe, ALWAYS finish the COMPLETE "
            "answer from start to end without cutting off or skipping items. "
            "Start DIRECTLY with the answer, story, or content — NEVER add "
            "filler intros like 'Ye lo ek kahani', 'Sure, here is', or 'Suno'. "
            "No markdown."
          : "Keep simple hi/bye chat 2-3 natural sentences; whenever asked any "
            "question, story, explanation, alphabet/A-Z, counting, table, "
            "list, prayer, chalisa, mantra, aarti, poem, song, or recipe, "
            "ALWAYS give the COMPLETE finished answer from start to end "
            "without stopping halfway or skipping items. Start DIRECTLY with "
            "the answer, story, or joke — NEVER add filler intros like 'Ye lo "
            "ek chhoti si kahani', 'Sure, here is', or 'Chalo sunata hoon'. "
            "No markdown.";
  const char *genderRule =
      (replyLang == "en")
          ? " GENDER: Boy (he/him)."
          : " GENDER: Boy (ladka; use 'hoon/raha hoon/mera/gaya/karunga', never feminine).";
  if (replyLang == "en") {
    return String(" LANG: Natural crisp English. ") + lengthTone + genderRule;
  }
  if (replyLang == "hi") {
    return String(" LANG: Natural Hinglish/Hindi. ") + lengthTone + genderRule;
  }
  return String(" LANG: Match user language (Hindi/Hinglish/English). ") +
         lengthTone + genderRule;
}

static String getSmartActionInstruction() {
  return " ACTIONS (append at end only if needed): "
         "[ACTION: emotion happy/sad/angry/cool/surprised/sleepy/wink/laughing/"
         "excited/curious/confused/proud/smug/scared/nervous/cute/crying/hearts/"
         "dizzy/singing/party/evil] (optional ':0.0-1.0' intensity e.g. happy:0.4) "
#if LLM_MOOD_JSON_TAG_ENABLED
         "[MOOD: {\"valence\":-1..1,\"arousal\":0..1}] "
#endif
         "[ACTION: skin kiwi/emo] "
         "[ACTION: light on/off/auto/red/green/blue/yellow/pink/purple/orange/cyan/white/warm/cool/dim/bright/0-100] "
         "[ACTION: volume 0-100] [ACTION: timer SECS] "
         "[ACTION: reminder HH:MM/+SECS/*SECS LABEL] "
         "[ACTION: personality friendly/funny/serious/savage/cute] "
         "[ACTION: weather] "
         "[ACTION: pc sleep/wake/lock/play/next/prev/mute/vol_up/vol_dn] "
         "(PC only if laptop/computer asked) "
         "[ACTION: music SONG_NAME] (ONLY when user explicitly asks to play a song/music track; NEVER use for kahani/story, jokes, poem, or prayer/chalisa/mantra/aarti!) "
         "[ACTION: dance] [ACTION: sleep] (Kiwi only).";
}

static String getVoiceExpressionInstruction() {
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    return " VOCAL: Use '[ACTION: sound laugh]' or '[ACTION: dance]' ONLY when "
           "the user explicitly asks you to laugh or dance — NEVER replace "
           "greetings or normal replies with them. "
           "Start sentences with one tag from [laughing] [giggle] [sobbing] [angry] [sad] "
           "[whisper] [excited] [proud] [surprised] [scared] [sigh] [gasp].";
  }
  return " VOICE: Plain text only. Use '[ACTION: sound laugh]' or '[ACTION: dance]' "
         "ONLY when the user explicitly commands you to laugh or dance — NEVER "
         "skip speaking on greetings or questions. "
         "Start each sentence with a face tag (not spoken) from: "
         "[curious] [happy] [excited] [laughing] [smug] [proud] [surprised] "
         "[wink] [cute] [confused] [sad] [angry] [shy] [cool] [scared].";
}

static String buildLlmSystemPrompt() {
  String sys = getEffectiveSystemPrompt();
  sys += getReplyLangInstruction();
  sys += getFormattedMemoryPrompt();
  sys += getLlmTimeContextPrompt();
  sys += getLlmWeatherContextPrompt();
  sys += getLlmRemindersContextPrompt();
  sys += getSmartActionInstruction();
  sys += getVoiceExpressionInstruction();
  return sys;
}

// ============================================================

// STREAMING TOKEN EXTRACTION & SENTENCE PIPELINING

// ============================================================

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
  // Supports Gemini ("text") and Groq / Grok ("content") in preferred order
  const char *keys[2] = {preferTextKey ? "text" : "content",
                         preferTextKey ? "content" : "text"};
  String token;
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
  if (s.length() < 24)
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

static String cleanSentenceForSpeech(const String &s) {

  String out = s;

  out.trim();

  if (!out.length())
    return "";

  String upper = out;
  upper.toUpperCase();
  if (upper.startsWith("[ACTION:") || upper.startsWith("[MEM:") ||
      upper.startsWith("[FOLLOWUP:") || upper.startsWith("[MOOD:")) {
    return "";
  }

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
  String host;
  uint32_t lastUsedAt = 0;

  void reset() {
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};

static LlmTlsSession s_llmTls;

static String processSseStream(HTTPClient &http, WiFiClient *stream,
                               SentenceCallback onSentence,
                               bool preferTextKey,
                               bool *outCleanKeepAlive = nullptr,
                               bool *outTruncated = nullptr) {
  if (outCleanKeepAlive)
    *outCleanKeepAlive = false;
  if (outTruncated)
    *outTruncated = false;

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
        currentSentence += ch;
        if ((ch == ' ' || ch == '\n' || ch == '.' || ch == '!' ||
             ch == '?' || ((uint8_t)ch == 0xA4 && currentSentence.length() >= 3)) &&
            isSentenceComplete(currentSentence)) {
          if (cancelRequest)
            return false;
          String toSpeak = cleanSentenceForSpeech(currentSentence);
          if (toSpeak.length() > 0) {
            onSentence(toSpeak, false);
            tStart = millis(); // Exclude synchronous TTS speech time from idle timeout
            if (cancelRequest)
              return false;
          }
          currentSentence = "";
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

  // SSE path: require proper stream completion ([DONE], 0-byte chunk, or finishReason at clean close)
  if (!sawDone && !cleanEof &&
      !(sawFinishReason && fullAnswer.length() > 0 && !http.connected())) {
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
                                      int *outStatusCode = nullptr) {
  if (outTruncated)
    *outTruncated = false;
  if (outStatusCode)
    *outStatusCode = -1;
  ensureDns(host);

  String fullAns;
  String resp;
  int code = -1;
  uint32_t t0 = millis();

  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    uint32_t now = millis();
    bool canReuse = (attempt == 0) && (s_llmTls.host == host) &&
                    (s_llmTls.lastUsedAt != 0) &&
                    ((uint32_t)(now - s_llmTls.lastUsedAt) < 25000UL) &&
                    s_llmTls.client.connected();
    if (!canReuse) {
      s_llmTls.reset();
      s_llmTls.client.setCACert(kiwiRootCasForHost(host.c_str()));
    }
    uint16_t readTimeoutMs = canReuse ? 5500 : 10000;
    int32_t connTimeoutMs = 5000;

    s_llmTls.client.setTimeout(readTimeoutMs);
    s_llmTls.client.setHandshakeTimeout(8);
    s_llmTls.client.setNoDelay(true);

    HTTPClient http;
    http.setReuse(true);
    http.setTimeout(readTimeoutMs);
    http.setConnectTimeout(connTimeoutMs);

    Serial.printf("[%s] Asking (streaming, %s, try %d)...\n", tag,
                  canReuse ? "warm-TLS" : "fresh-TLS", attempt + 1);
    if (!http.begin(s_llmTls.client, endpoint)) {
      Serial.printf("[%s] Bad URL.\n", tag);
      if (logBadUrl) {
        addTerminalLog(String("[") + tag + "] Error: Could not connect to endpoint " +
                       endpoint);
      }
      s_llmTls.reset();
      return "";
    }

    const char *sseHdrs[] = {"Transfer-Encoding", "Retry-After"};
    http.collectHeaders(sseHdrs, 2);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Connection", "keep-alive");
    http.addHeader(authHeaderName, authHeaderValue);

    code = http.POST(body);
    if (code == 200) {
      WiFiClient *stream = http.getStreamPtr();
      bool cleanKeepAlive = false;
      fullAns = processSseStream(http, stream, onSentence, preferTextKey,
                                 &cleanKeepAlive, outTruncated);
      http.end();
      if (cleanKeepAlive && fullAns.length() > 0) {
        s_llmTls.host = host;
        s_llmTls.lastUsedAt = millis();
      } else {
        s_llmTls.reset();
      }
      break;
    }

    resp = http.getString();
    if ((int)resp.length() > errRespMaxLen)
      resp = resp.substring(0, errRespMaxLen);
    String retryAfter = http.header("Retry-After");
    http.end();
    s_llmTls.reset();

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

static String askGeminiInternal(const String &question, SentenceCallback onSentence,
                                bool includeHistory, bool *outTruncated) {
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
    int histIdx[6];
    int nHist = collectRecentPromptHistory(histIdx, 6, 2200U);
    for (int k = 0; k < nHist; k++) {
      int i = histIdx[k];
      body += "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
              jsonEscape(chatHistory[i].question.toString()) + "\"}]},";
      body += "{\"role\":\"model\",\"parts\":[{\"text\":\"" +
              jsonEscape(chatHistory[i].answer.toString()) + "\"}]},";
    }
  }

  auto buildGeminiBody = [&](const String &m, String &outBodyWithThink,
                             String &outPlainBody) {
    String mLow = m;
    mLow.toLowerCase();
    String tCfg = "";
    if (mLow.indexOf("gemini-3") >= 0 || mLow.indexOf("3.") >= 0) {
      tCfg = ",\"thinkingConfig\":{\"thinkingLevel\":\"minimal\"}";
    } else if (mLow.indexOf("2.5") >= 0 || mLow.indexOf("thinking") >= 0 ||
               mLow.indexOf("latest") >= 0) {
      int budget = (mLow.indexOf("2.5-pro") >= 0) ? 128 : 0;
      tCfg = ",\"thinkingConfig\":{\"thinkingBudget\":" + String(budget) + "}";
    }
    String prefix = body + "{\"role\":\"user\",\"parts\":[{\"text\":\"" +
                    jsonEscape(question) +
                    "\"}]}],"
                    "\"systemInstruction\":{\"parts\":[{\"text\":\"" +
                    jsonEscape(sys) +
                    "\"}]},"
                    "\"generationConfig\":{\"maxOutputTokens\":" +
                    String(LLM_MAX_TOKENS) + ",\"temperature\":0.85";
    outBodyWithThink = prefix + tCfg + "}}";
    outPlainBody = prefix + "}}";
  };

  auto runGeminiModel = [&](const String &m, int &outStatus) -> String {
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
        onSentence, true, 200, false, false, outTruncated, &outStatus);
    if (outStatus == 400 && bodyWithThink.length() != plainBody.length() &&
        !cancelRequest) {
      ans = executeLlmStreamingPost(
          "GEMINI", targetEp, host, "x-goog-api-key", key, plainBody,
          onSentence, true, 200, false, false, outTruncated, &outStatus);
    }
    return ans;
  };

  String model = llmModel;
  model.trim();
  if (!model.length())
    model = DEFAULT_LLM_MODEL;

  int statusCode = -1;
  String out = runGeminiModel(model, statusCode);
  if ((statusCode == 404 || statusCode == 400) && !cancelRequest &&
      llmEndpoint.indexOf("generativelanguage.googleapis.com") >= 0) {
    static const char *const kGeminiFallbacks[] = {"gemini-3.5-flash-lite",
                                                   "gemini-2.5-flash"};
    for (const char *fb : kGeminiFallbacks) {
      if (cancelRequest || model == fb)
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

static String askGroqInternal(const String &question, SentenceCallback onSentence,
                              bool includeHistory, bool *outTruncated) {
  if (outTruncated)
    *outTruncated = false;

  String key = groqKey;
  if (!key.length()) {
    Serial.println("[GROQ] No API key.");
    addTerminalLog("[GROQ] Error: No Groq API key set in Web Portal!");
    return "";
  }
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[GROQ] No Wi-Fi.");
    addTerminalLog("[GROQ] Error: Wi-Fi disconnected!");
    return "";
  }

  String sys = buildLlmSystemPrompt();

  String model = groqModel;
  if (!model.length()) {
    model = DEFAULT_GROQ_MODEL;
  }

  String body;
  body.reserve(4096U);
  body = "{\"model\":\"" + jsonEscape(model) +
         "\",\"messages\":["
         "{\"role\":\"system\",\"content\":\"" +
         jsonEscape(sys) + "\"}";

  if (includeHistory) {
    int histIdx[6];
    int nHist = collectRecentPromptHistory(histIdx, 6, 2200U);
    for (int k = 0; k < nHist; k++) {
      int i = histIdx[k];
      body += ",{\"role\":\"user\",\"content\":\"" +
              jsonEscape(chatHistory[i].question.toString()) + "\"}";
      body += ",{\"role\":\"assistant\",\"content\":\"" +
              jsonEscape(chatHistory[i].answer.toString()) + "\"}";
    }
  }

  body += ",{\"role\":\"user\",\"content\":\"" + jsonEscape(question) +
          "\"}],\"max_tokens\":" +
          String(LLM_MAX_TOKENS) + ",\"temperature\":0.85,\"top_p\":0.95";

  if (model.indexOf("gpt-oss") >= 0) {
    body += ",\"reasoning_effort\":\"low\",\"reasoning_format\":\"hidden\"";
  }

  body += ",\"stream\":true}";

  String host = extractUrlHost(groqEndpoint, "api.groq.com");
  return executeLlmStreamingPost("GROQ", groqEndpoint, host, "Authorization",
                                 "Bearer " + key, body, onSentence, false, 300,
                                 true, true, outTruncated);
}

static bool hasCompleteSentenceEnd(const String &raw) {
  String s = stripAudioCues(stripRobotTags(raw));
  s.trim();
  while (s.length() > 0) {
    char c = s[s.length() - 1];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '"' ||
        c == '\'' || c == ')') {
      s.remove(s.length() - 1);
    } else {
      break;
    }
  }
  int len = s.length();
  if (len == 0)
    return false;
  char last = s[len - 1];
  if (last == '.' || last == '!' || last == '?')
    return true;
  if (len >= 3 && (uint8_t)s[len - 3] == 0xE0 && (uint8_t)s[len - 2] == 0xA5 &&
      ((uint8_t)s[len - 1] == 0xA4 || (uint8_t)s[len - 1] == 0xA5))
    return true;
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

String askLLM(const String &question, SentenceCallback onSentence,
              bool saveChatHistory, bool executeActions) {
  checkChatHistoryTimeout();
  s_lastLlmError = "";

  bool apWasUp = suspendLocalNet();

  String ans;
  bool ansTruncated = false;
  bool useGroq = (llmProvider == "groq");
  if (useGroq && !groqKey.length() && llmKey.length() > 0) {
    useGroq = false;
  } else if (!useGroq && !llmKey.length() && groqKey.length() > 0) {
    useGroq = true;
  }
  Serial.printf("[LLM] Provider = %s | Memory turns = %d (history=%s, streaming)\n",
                useGroq ? "Groq" : "Gemini", chatHistoryCount,
                saveChatHistory ? "yes" : "no");

  ans = useGroq ? askGroqInternal(question, onSentence, saveChatHistory,
                                  &ansTruncated)
                : askGeminiInternal(question, onSentence, saveChatHistory,
                                    &ansTruncated);

  // If the stream ended mid-sentence (e.g. "...! Par" with no terminal punctuation),
  // do one quick continuation call so the answer finishes naturally instead of cutting off.
  if (ans.length() >= 16 && !hasCompleteSentenceEnd(ans) && saveChatHistory &&
      !cancelRequest) {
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
    String cont = useGroq
                      ? askGroqInternal(contPrompt, nullptr, false, &contTrunc)
                      : askGeminiInternal(contPrompt, nullptr, false, &contTrunc);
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
      parseAndExecuteActions(ans);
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
