#include "ai/AiLlmService.h"

#include "ai/AiTransport.h"

#include "ai/AiChatHistory.h"

#include "core/Timing.h"

#include "ai/AiTextTools.h"

#include "memory/MemoryService.h"

#include "config/AppConfig.h"
#include "config/RootCaBundle.h"
#include "face/FaceEngine.h"

#include "behavior/InteractionManager.h"

#include "commands/ActionExecutor.h"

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
    return String(" [CLOCK: Current local time is ") + buf +
           ". Use matching greetings (NEVER say Good morning outside Morning); only mention exact clock time if asked.]";
  }
  return " [CLOCK: Current local time is unknown; never guess time of day or say Good morning/afternoon/evening/night unless asked.]";
}

static String getReplyLangInstruction() {
  bool isSerious = (normalizePersonalityMode(personalityMode) == "serious");
  const char *lengthTone = isSerious
                               ? "1-2 crisp, direct sentences. No markdown."
                               : "1-3 natural, expressive sentences. No markdown.";
  const char *genderRule =
      (replyLang == "en")
          ? " GENDER: Kiwi is strictly a boy (he/him)."
          : " GENDER: Kiwi is strictly a BOY (male persona, ladka — NEVER female/ladki). Always use masculine Hindi/Hinglish self-reference ('main aisa hi hoon', 'kar raha hoon', 'bol raha hoon', 'mera', 'gaya', 'karunga') — NEVER feminine ('aisi hi hoon', 'kar rahi hoon', 'bol rahi hoon', 'meri', 'gayi', 'karungi').";
  if (replyLang == "en") {
    return String(" LANG: Always reply in natural, crisp conversational English. ") +
           lengthTone + genderRule;
  }
  if (replyLang == "hi") {
    return String(" LANG: Reply in natural Hinglish or Hindi (never switch to pure English). ") +
           lengthTone + genderRule;
  }
  return String(" LANG: Reply in the same language as user (Hindi/Hinglish/English). "
                "Never switch to English if user speaks Hindi/Hinglish. ") +
         lengthTone + genderRule;
}

static String getSmartActionInstruction() {
  return " ACTIONS: Append [ACTION: tag] after answer if needed: "
         "[ACTION: emotion "
         "happy/sad/angry/cool/surprised/sleepy/wink/laughing/excited/curious/"
         "confused/proud/smug/scared/nervous/cute/crying/hearts/dizzy/singing/"
         "party/evil/shocked] "
         "[ACTION: skin kiwi/pixel/lumina/mecha/emo/kiwi_plus] [ACTION: volume 0-100] "
         "[ACTION: timer SECS] "
         "[ACTION: personality friendly/funny/serious/bakchod/cute] (only if user explicitly asks to switch mode) "
         "[ACTION: dance] (if user asks to dance/naach/balle balle/shava shava) "
         "[ACTION: sleep] (if user says so jao/sleep). Reply first, tag at "
         "end.";
}

static String getVoiceExpressionInstruction() {
  bool isSerious = (normalizePersonalityMode(personalityMode) == "serious");
  bool useEnExample = (replyLang == "en");
  if (ttsProvider == "fish" || ttsProvider == "fishaudio") {
    String ex = isSerious
                    ? (useEnExample
                           ? "'[whisper] Let me check that carefully. [surprised] That detail matters a lot. [proud] Here is the direct answer.'"
                           : "'[whisper] Chaliye isko dhyan se dekhte hain. [proud] Iska seedha aur accurate jawab yeh hai.'")
                    : (useEnExample
                           ? "'[surprised] Wait, really? [excited] The answer is actually super cool. [proud] Let me break it down cleanly!'"
                           : "'[surprised] Arre yeh sawal badhiya hai! [laughing] Par bada simple scene hai yaar. [proud] Main abhi explain karta hoon!'");
    return String(" VOCAL RULES: "
                  "1. CRITICAL: If the user asks you to laugh in ANY way (e.g. 'has "
                  "ke dikhao', 'haso', 'laugh', 'hasi sunao', 'thoda haso'): your "
                  "ENTIRE reply MUST BE ONLY '[ACTION: sound laugh]' with ABSOLUTELY "
                  "ZERO EXTRA WORDS, NO TALKING, AND NO CONVERSATIONAL FILLER. "
                  "If asked to dance (e.g. 'dance karke dikhao', 'naach ke dikhao', "
                  "'balle balle', 'shava shava'): your ENTIRE reply MUST BE ONLY "
                  "'[ACTION: dance]' with ZERO EXTRA WORDS. "
                  "2. Put an emotion tag at the START of EACH sentence matching its "
                  "tone so Kiwi switches facial expressions dynamically while speaking "
                  "(example: ") +
           ex +
           "). Switch tags whenever the emotion shifts across sentences. "
           "3. Use ONLY these supported Fish Audio tags: [laughing] [giggle] "
           "[sobbing] [angry] [sad] [whisper] [excited] [proud] [surprised] "
           "[scared] [sigh] [gasp].";
  } else {
    String ex = isSerious
                    ? (useEnExample
                           ? "'[curious] Good question, let me verify that. [cool] Here is the exact answer without extra fluff.'"
                           : "'[curious] Achha sawal hai, check karte hain. [cool] Iska exact aur clear jawab yeh hai.'")
                    : (useEnExample
                           ? "'[curious] Wait, did you really just ask that? [surprised] Okay that is actually awesome! [laughing] Haha alright, let me explain it fast. [wink] Listen closely!'"
                           : "'[curious] Arre yeh kya pooch liya? [surprised] Sach me bawal cheese hai! [laughing] Haha chal mazak side, main samjhata hoon. [wink] Bas dhyan se sun!'");
    return String(" VOICE & MOOD: Reply in plain spoken text (no markdown). If asked "
                  "to laugh, reply ONLY with '[ACTION: sound laugh]' without any "
                  "talking; if asked to dance or do balle balle, reply ONLY with "
                  "'[ACTION: dance]' without any talking. Put a fitting mood tag at the START of EACH sentence or "
                  "part so Kiwi switches facial emotions dynamically while speaking! "
                  "Change tags across sentences as the tone shifts (example: ") +
           ex +
           "). Put tags only on full "
           "sentences, not single-word fragments. Allowed tags: [curious], "
           "[happy], [excited], [laughing], [smug], [proud], [surprised], "
           "[shocked], [wink], [cute], [confused], [sad], [angry], [shy], "
           "[relieved], [cool], [scared]. Kiwi hides tags from speech and uses "
           "them only for live face expressions.";
  }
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

static String extractSseDeltaToken(const String &json, bool preferTextKey) {
  // Supports Gemini ("text") and Groq / Grok ("content") in preferred order
  const char *keys[2] = {preferTextKey ? "text" : "content",
                         preferTextKey ? "content" : "text"};

  for (int k = 0; k < 2; k++) {
    int openQuote = findJsonStringValueStart(json, keys[k]);
    if (openQuote < 0)
      continue;

    int start = openQuote + 1;
    String token = "";
    token.reserve(48);

    for (int i = start; i < (int)json.length(); i++) {
      char c = json[i];
      if (c == '\\' && i + 1 < (int)json.length()) {
        char next = json[i + 1];
        if (next == '"')
          token += '"';
        else if (next == '\\')
          token += '\\';
        else if (next == 'n')
          token += '\n';
        else if (next == 't')
          token += '\t';
        else if (next == 'r') {
        } else if (next == 'u' && i + 5 < (int)json.length()) {
          long cp = 0;
          if (!parseHex4At(json.c_str() + i + 2, cp)) {
            token += '\\';
            token += next;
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
            token += (char)cp;
          else if (cp < 0x800) {
            token += (char)(0xC0 | (cp >> 6));
            token += (char)(0x80 | (cp & 0x3F));
          } else if (cp < 0x10000) {
            token += (char)(0xE0 | (cp >> 12));
            token += (char)(0x80 | ((cp >> 6) & 0x3F));
            token += (char)(0x80 | (cp & 0x3F));
          } else {
            token += (char)(0xF0 | (cp >> 18));
            token += (char)(0x80 | ((cp >> 12) & 0x3F));
            token += (char)(0x80 | ((cp >> 6) & 0x3F));
            token += (char)(0x80 | (cp & 0x3F));
          }
          i += 5; // loop header executes i++ (+6 total for \uXXXX)
          continue;
        } else {
          token += '\\';
          token += next;
        }
        i++;
        continue;
      }

      if (c == '"')
        break;

      token += c;
    }

    return token;
  }

  return "";
}

static bool isSentenceComplete(const String &s) {
  if (s.length() < 40)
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
      upper.startsWith("[FOLLOWUP:")) {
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

static String extractUrlHost(const String &url, const char *fallbackHost) {
  int start = url.indexOf("://");
  start = (start >= 0) ? (start + 3) : 0;
  int slash = url.indexOf('/', start);
  String host =
      (slash >= 0) ? url.substring(start, slash) : url.substring(start);
  int colon = host.indexOf(':');
  if (colon >= 0)
    host = host.substring(0, colon);
  host.trim();
  return host.length() ? host : String(fallbackHost);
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

static String processSseStream(HTTPClient &http, WiFiClient *stream,
                               SentenceCallback onSentence,
                               bool preferTextKey) {
  static constexpr size_t kMaxLlmAnswerBytes = 6144;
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

  bool sawDone = false;
  uint32_t sawDoneAt = 0;
  uint32_t tStart = millis();
  const uint32_t totalDeadlineStart = tStart;

  auto emitDeltaText = [&](const String &txt) -> bool {
    if (!txt.length() || fullAnswer.length() >= kMaxLlmAnswerBytes)
      return true;
    size_t room = kMaxLlmAnswerBytes - fullAnswer.length();
    String slice = (txt.length() > room) ? txt.substring(0, room) : txt;
    fullAnswer += slice;
    currentSentence += slice;
    if (isSentenceComplete(currentSentence)) {
      if (cancelRequest)
        return false;
      String toSpeak = cleanSentenceForSpeech(currentSentence);
      if (toSpeak.length() > 0 && onSentence) {
        onSentence(toSpeak, false);
        tStart = millis(); // Exclude synchronous TTS speech time from idle timeout
        if (cancelRequest)
          return false;
      }
      currentSentence = "";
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
    if (sawDone && millis() - sawDoneAt >= 150)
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
      yield();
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
    return ans;
  }

  // SSE path: require proper stream completion ([DONE] or 0-byte chunk terminator)
  if (!sawDone && !cleanEof) {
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

  return fullAnswer;
}

// ============================================================

String askGemini(const String &question, SentenceCallback onSentence, bool includeHistory) {

  String key = llmKey;

  if (!key.length()) {

    Serial.println("[GEMINI] No API key.");

    return "";
  }

  if (WiFi.status() != WL_CONNECTED) {

    Serial.println("[GEMINI] No Wi-Fi.");

    return "";
  }

  String sys = getEffectiveSystemPrompt();

  sys += getReplyLangInstruction();

  sys += getFormattedMemoryPrompt();
  sys += getLlmTimeContextPrompt();
  sys += getSmartActionInstruction();

  sys += getVoiceExpressionInstruction();

  String body;
  body.reserve(4096);

  body = "{\"contents\":[";

  if (includeHistory) {
    String activePersona = normalizePersonalityMode(personalityMode);
    for (int i = 0; i < chatHistoryCount; i++) {
      if (chatHistory[i].persona.length() > 0 &&
          chatHistory[i].persona != activePersona) {
        continue;
      }

      body += "{\"role\":\"user\",\"parts\":[{\"text\":\"" +

              jsonEscape(chatHistory[i].question) + "\"}]},";

      body += "{\"role\":\"model\",\"parts\":[{\"text\":\"" +

              jsonEscape(chatHistory[i].answer) + "\"}]},";
    }
  }

  bool isGeminiThinkingModel =
      (llmModel.indexOf("2.5") >= 0 || llmModel.indexOf("2.0") >= 0 ||
       llmModel.indexOf("thinking") >= 0);

  body += "{\"role\":\"user\",\"parts\":[{\"text\":\"" + jsonEscape(question) +

          "\"}]}],"

          "\"systemInstruction\":{\"parts\":[{\"text\":\"" +

          jsonEscape(sys) +

          "\"}]},"

          "\"generationConfig\":{\"maxOutputTokens\":" +

          String(LLM_MAX_TOKENS) + ",\"temperature\":0.85" +
          (isGeminiThinkingModel ? ",\"thinkingConfig\":{\"thinkingBudget\":0}"
                                 : "") +
          "}}";

  String fullAns;
  String resp;
  int code = -1;

  String targetEp = llmEndpoint;
  if (targetEp == DEFAULT_LLM_URL ||
      targetEp.indexOf("generativelanguage.googleapis.com") >= 0) {
    targetEp = "https://generativelanguage.googleapis.com/v1beta/models/" +
               llmModel + ":streamGenerateContent?alt=sse";
  } else if (targetEp.indexOf(":streamGenerateContent") < 0) {
    targetEp.replace(":generateContent", "");
    targetEp += ":streamGenerateContent?alt=sse";
  }

  String host = extractUrlHost(targetEp, "generativelanguage.googleapis.com");
  ensureDns(host);

  uint32_t t0 = millis();
  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    WiFiClientSecure client;
    client.setCACert(kKiwiTrustedRootCas);
    client.setTimeout(8000);
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(8000);
    http.setConnectTimeout(6000);

    Serial.printf("[GEMINI] Asking (streaming, try %d)...\n", attempt + 1);
    if (!http.begin(client, targetEp)) {
      Serial.println("[GEMINI] Bad URL.");
      return "";
    }

    const char *sseHdrs[] = {"Transfer-Encoding", "Retry-After"};
    http.collectHeaders(sseHdrs, 2);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("x-goog-api-key", key);
    http.addHeader("Connection", "close");

    code = http.POST(body);
    if (code == 200) {
      WiFiClient *stream = http.getStreamPtr();
      fullAns = processSseStream(http, stream, onSentence, true);
      http.end();
      client.stop();
      break;
    }

    resp = http.getString();
    if (resp.length() > 200)
      resp = resp.substring(0, 200);
    http.end();
    client.stop();

    if (code >= 0)
      break; // HTTP response received (e.g. 401/429); do not retry transport
    ensureDns(host);
    waitMs(200, []() -> bool { return (bool)cancelRequest; });
  }

  Serial.printf("[GEMINI] HTTP %d in %.1fs, ansLen=%u, heap=%u\n", code,
                (millis() - t0) / 1000.0f, (unsigned)fullAns.length(),
                (unsigned)ESP.getFreeHeap());

  if (code != 200) {
    Serial.printf("[GEMINI] HTTP %d: %s\n", code, resp.c_str());
    addTerminalLog("[GEMINI] Error HTTP " + String(code) + ": " + resp);
    return "";
  }

  return fullAns;
}

String askGroq(const String &question, SentenceCallback onSentence, bool includeHistory) {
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

  String sys = getEffectiveSystemPrompt();

  sys += getReplyLangInstruction();

  sys += getFormattedMemoryPrompt();
  sys += getLlmTimeContextPrompt();
  sys += getSmartActionInstruction();

  sys += getVoiceExpressionInstruction();

  String model = groqModel;

  if (!model.length()) {

    model = DEFAULT_GROQ_MODEL;
  }

  int reqTokens =

      (model.indexOf("gpt-oss") >= 0 || model.indexOf("qwen") >= 0)

          ? 512

          : LLM_MAX_TOKENS;

  String body;
  body.reserve(4096);

  body = "{\"model\":\"" + jsonEscape(model) +

         "\",\"messages\":["

         "{\"role\":\"system\",\"content\":\"" +

         jsonEscape(sys) + "\"}";

  if (includeHistory) {
    String activePersona = normalizePersonalityMode(personalityMode);
    for (int i = 0; i < chatHistoryCount; i++) {
      if (chatHistory[i].persona.length() > 0 &&
          chatHistory[i].persona != activePersona) {
        continue;
      }

      body += ",{\"role\":\"user\",\"content\":\"" +

              jsonEscape(chatHistory[i].question) + "\"}";

      body += ",{\"role\":\"assistant\",\"content\":\"" +

              jsonEscape(chatHistory[i].answer) + "\"}";
    }
  }

  body += ",{\"role\":\"user\",\"content\":\"" + jsonEscape(question) +

          "\"}],\"max_tokens\":" +

          String(reqTokens) + ",\"temperature\":0.85,\"top_p\":0.95";

  if (model.indexOf("gpt-oss") >= 0) {

    body += ",\"reasoning_effort\":\"low\",\"reasoning_format\":\"hidden\"";
  }

  body += ",\"stream\":true}";

  String host = extractUrlHost(groqEndpoint, "api.groq.com");
  ensureDns(host);

  String fullAns;
  String resp;
  int code = -1;
  uint32_t t0 = millis();

  for (int attempt = 0; attempt < 2 && !cancelRequest; attempt++) {
    WiFiClientSecure client;
    client.setCACert(kKiwiTrustedRootCas);
    client.setTimeout(8000);
    HTTPClient http;
    http.setReuse(false);
    http.setTimeout(8000);
    http.setConnectTimeout(6000);

    Serial.printf("[GROQ] Asking (streaming, try %d)...\n", attempt + 1);
    if (!http.begin(client, groqEndpoint)) {
      Serial.println("[GROQ] Bad URL.");
      addTerminalLog("[GROQ] Error: Could not connect to endpoint " +
                     groqEndpoint);
      return "";
    }

    const char *sseHdrs[] = {"Transfer-Encoding", "Retry-After"};
    http.collectHeaders(sseHdrs, 2);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("Authorization", "Bearer " + key);
    http.addHeader("Connection", "close");

    code = http.POST(body);
    if (code == 200) {
      WiFiClient *stream = http.getStreamPtr();
      fullAns = processSseStream(http, stream, onSentence, false);
      http.end();
      client.stop();
      break;
    }

    resp = http.getString();
    if (resp.length() > 300)
      resp = resp.substring(0, 300);
    String retryAfter = http.header("Retry-After");
    http.end();
    client.stop();

    if (code == 429 && retryAfter.length() > 0) {
      addTerminalLog("[GROQ] Rate limited (429), Retry-After: " + retryAfter + "s");
    }
    if (code >= 0)
      break;
    ensureDns(host);
    waitMs(200, []() -> bool { return (bool)cancelRequest; });
  }

  Serial.printf("[GROQ] HTTP %d in %.1fs, ansLen=%u, heap=%u\n", code,
                (millis() - t0) / 1000.0f, (unsigned)fullAns.length(),
                (unsigned)ESP.getFreeHeap());

  if (code != 200) {
    Serial.printf("[GROQ] HTTP %d: %s\n", code, resp.c_str());
    addTerminalLog("[GROQ] Error HTTP " + String(code) + ": " + resp);
    return "";
  }

  if (fullAns.length() == 0) {
    addTerminalLog("[GROQ] Warning: Empty answer received from Groq.");
  }

  return fullAns;
}

String askLLM(const String &question, SentenceCallback onSentence,
              bool saveChatHistory, bool executeActions) {
  checkChatHistoryTimeout();

  bool apWasUp = suspendLocalNet();

  bool anySentenceEmitted = false;
  SentenceCallback trackedCb = nullptr;
  if (onSentence) {
    trackedCb = [&](const String &sentence, bool isFinal) {
      anySentenceEmitted = true;
      onSentence(sentence, isFinal);
    };
  }

  String ans;
  bool primaryGroq = (llmProvider == "groq");
  if (primaryGroq) {
    Serial.printf("[LLM] Provider = Groq | Memory turns = %d (history=%s, streaming)\n",
                  chatHistoryCount, saveChatHistory ? "yes" : "no");
    ans = askGroq(question, trackedCb, saveChatHistory);
    if (!ans.length() && !anySentenceEmitted && !cancelRequest &&
        llmKey.length() > 0) {
      Serial.println("[LLM] Groq failed cleanly -> falling back to Gemini");
      addTerminalLog("[LLM] Groq failed -> falling back to Gemini");
      ans = askGemini(question, trackedCb, saveChatHistory);
    }
  } else {
    Serial.printf("[LLM] Provider = Gemini | Memory turns = %d (history=%s, streaming)\n",
                  chatHistoryCount, saveChatHistory ? "yes" : "no");
    ans = askGemini(question, trackedCb, saveChatHistory);
    if (!ans.length() && !anySentenceEmitted && !cancelRequest &&
        groqKey.length() > 0) {
      Serial.println("[LLM] Gemini failed cleanly -> falling back to Groq");
      addTerminalLog("[LLM] Gemini failed -> falling back to Groq");
      ans = askGroq(question, trackedCb, saveChatHistory);
    }
  }

  restoreWebAndAP(apWasUp);

  if (ans.length() > 0) {

    // NOTE: With streaming TTS enabled, ACTION tags are executed after the full
    // LLM reply has completed streaming. Therefore, actions (volume, eye skins,
    // timer, etc.) fire after the first sentence (and any streaming sentences)
    // has already been spoken.
    String personaBeforeActions = personalityMode;
    if (executeActions) {
      parseAndExecuteActions(ans);
      parseAndSaveMemoriesFromLlm(ans);
    }
    if (saveChatHistory && personalityMode == personaBeforeActions) {
      String cleanHistoryAns = stripAudioCues(stripRobotTags(ans));
      cleanHistoryAns.trim();
      addChatHistory(question, cleanHistoryAns.length() ? cleanHistoryAns : ans);
    }
  }

  return ans;
}
