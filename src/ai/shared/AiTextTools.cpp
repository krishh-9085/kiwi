#include "ai/shared/AiTextTools.h"
#include "config/AiConfig.h"
#include "memory/MemoryService.h"

// ============================================================
// BASE64 & UTF-8 HELPERS
// ============================================================
static const char b64_table[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
int8_t b64_lookup[256];

void initBase64Lookup() {
  for (int i = 0; i < 256; i++)
    b64_lookup[i] = -1;
  for (int i = 0; i < 64; i++)
    b64_lookup[(unsigned char)b64_table[i]] = i;
}

int utf8CharLen(unsigned char c) {
  if ((c & 0x80) == 0x00)
    return 1;
  if ((c & 0xE0) == 0xC0)
    return 2;
  if ((c & 0xF0) == 0xE0)
    return 3;
  if ((c & 0xF8) == 0xF0)
    return 4;
  return 1;
}

int countSpeakableLetters(const String &s) {
  int count = 0;
  bool inBracket = false;
  bool inAngle = false;
  const size_t n = s.length();
  for (size_t i = 0; i < n; ) {
    uint8_t c = (uint8_t)s[i];
    if (c == '[') { inBracket = true; i++; continue; }
    if (c == ']' && inBracket) { inBracket = false; i++; continue; }
    if (c == '<') { inAngle = true; i++; continue; }
    if (c == '>' && inAngle) { inAngle = false; i++; continue; }
    if (inBracket || inAngle) { i++; continue; }
    if (c < 0x80) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9')) {
        count++;
      }
      i++;
      continue;
    }
    int cl = utf8CharLen(c);
    if (cl == 3 && i + 2 < n && c == 0xE0) {
      uint8_t b1 = (uint8_t)s[i + 1];
      uint8_t b2 = (uint8_t)s[i + 2];
      // Devanagari block U+0900..U+097F excluding danda (U+0964) & double danda (U+0965)
      if ((b1 >= 0xA4 && b1 <= 0xA5) &&
          !(b1 == 0xA5 && (b2 == 0xA4 || b2 == 0xA5))) {
        count++;
      }
    } else if (cl == 2 && i + 1 < n && (c >= 0xD8 && c <= 0xDB)) {
      // Urdu/Arabic letters excluding full stop (DB 94) & question mark (D8 9F)
      uint8_t b1 = (uint8_t)s[i + 1];
      if (!((c == 0xDB && b1 == 0x94) || (c == 0xD8 && b1 == 0x9F))) {
        count++;
      }
    }
    i += (cl > 0) ? (size_t)cl : 1;
  }
  return count;
}

String utf8Truncate(const String &s, int maxChars) {
  int n = 0;
  size_t i = 0;
  size_t lastSpace = (size_t)-1;
  while (i < s.length() && n < maxChars) {
    unsigned char c = (unsigned char)s[i];
    if (c == ' ')
      lastSpace = i;
    i += utf8CharLen(c);
    n++;
  }
  if (i >= s.length())
    return s;
  size_t cut = (lastSpace != (size_t)-1 && lastSpace > 20) ? lastSpace : i;
  // Match Devanagari danda / double-danda ('।' / '॥') as sentence boundaries too
  auto isSentenceTermEnd = [&](size_t endIdx) -> bool {
    if (endIdx == 0)
      return false;
    char c = s[endIdx - 1];
    if (c == '.' || c == '!' || c == '?' || c == '\n')
      return true;
    if (endIdx >= 3 && (uint8_t)s[endIdx - 3] == 0xE0 &&
        (uint8_t)s[endIdx - 2] == 0xA5 &&
        ((uint8_t)s[endIdx - 1] == 0xA4 || (uint8_t)s[endIdx - 1] == 0xA5)) {
      return true;
    }
    return false;
  };
  for (size_t p = cut; p > 20; p--) {
    if (isSentenceTermEnd(p)) {
      cut = p;
      break;
    }
  }
  // Avoid chopping inside a bracketed [tag] such as Fish Audio cues.
  int openBr = -1;
  int closeBr = -1;
  for (size_t k = 0; k < cut; k++) {
    if (s[k] == '[')
      openBr = (int)k;
    else if (s[k] == ']')
      closeBr = (int)k;
  }
  if (openBr > closeBr && openBr > 0) {
    cut = (size_t)openBr;
  }
  String r = s.substring(0, cut);
  r.trim();
  return r;
}

static inline long parseHex4Inline(const char *p) {
  long val = 0;
  for (int k = 0; k < 4; k++) {
    char c = p[k];
    int d = (c >= '0' && c <= '9')   ? (c - '0')
            : (c >= 'a' && c <= 'f') ? (c - 'a' + 10)
            : (c >= 'A' && c <= 'F') ? (c - 'A' + 10)
                                     : -1;
    if (d < 0)
      return 0;
    val = (val << 4) | d;
  }
  return val;
}

/**
 * Extracts a top-level or nested JSON string value for exact key while tracking
 * string quotes and escapes so keys inside string literals are ignored.
 */
String jsonTextField(const String &json, const char *key) {
  if (!key || !key[0])
    return "";
  const size_t keyLen = strlen(key);
  const size_t n = json.length();
  size_t i = 0;
  int valueStart = -1;
  // F16: track nesting depth and skip error/thought/reasoning subtrees
  int depth = 0;
  int excludedDepth = -1;
  String lastObjKey = "";

  while (i < n) {
    char c = json[i];
    if (c == '{' || c == '[') {
      depth++;
      // F16-gap: skip BOTH object ({...}) and array ([...]) subtrees for excluded keys
      if (excludedDepth < 0 &&
          (lastObjKey == "error" || lastObjKey == "thought" ||
           lastObjKey == "reasoning" || lastObjKey == "reasoning_details")) {
        excludedDepth = depth;
      }
      lastObjKey = "";
      i++;
      continue;
    }
    if (c == '}' || c == ']') {
      if (excludedDepth >= 0 && depth == excludedDepth) {
        excludedDepth = -1;
      }
      if (depth > 0)
        depth--;
      lastObjKey = "";
      i++;
      continue;
    }
    if (c != '"') {
      i++;
      continue;
    }

    size_t strStart = i + 1;
    i++;
    bool matchedKey = false;
    size_t j = 0;
    bool escaped = false;
    bool matchPossible = true;
    String curKey;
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
      if (ch == '"') {
        if (matchPossible && j == keyLen) {
          matchedKey = true;
        }
        break;
      }
      if (curKey.length() < 24) {
        curKey += ch;
      }
      if (matchPossible) {
        if (j < keyLen && ch == key[j]) {
          j++;
        } else {
          matchPossible = false;
        }
      }
    }
    (void)strStart;

    size_t k = i;
    while (k < n && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' ||
                     json[k] == '\n')) {
      k++;
    }
    if (k < n && json[k] == ':') {
      lastObjKey = curKey;
      if (excludedDepth >= 0 || !matchedKey) {
        continue;
      }
      k++;
      while (k < n && (json[k] == ' ' || json[k] == '\t' || json[k] == '\r' ||
                       json[k] == '\n')) {
        k++;
      }
      if (k < n && json[k] == '"') {
        valueStart = (int)k;
        break;
      }
    }
  }

  if (valueStart < 0)
    return "";

  String out;
  out.reserve(128);
  int e = valueStart + 1;
  while (e < (int)n) {
    char c = json[e];
    if (c == '\\' && e + 1 < (int)n) {
      char esc = json[e + 1];
      if (esc == 'u' && e + 5 < (int)n) {
        const char *p = json.c_str() + e;
        long cp = parseHex4Inline(p + 2);
        // F17: handle invalid hex escapes and lone surrogates safely (no NUL or CESU-8)
        if (cp < 0) {
          out += "\xEF\xBF\xBD"; // U+FFFD replacement char
          e += 6;
          continue;
        }
        if (cp >= 0xD800 && cp <= 0xDBFF) {
          if (e + 11 < (int)n && p[6] == '\\' && p[7] == 'u') {
            long lo = parseHex4Inline(p + 8);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
              e += 6;
            } else {
              cp = 0xFFFD;
            }
          } else {
            cp = 0xFFFD;
          }
        } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
          cp = 0xFFFD;
        } else if (cp == 0) {
          e += 6;
          continue;
        }
        if (cp < 0x80)
          out += (char)cp;
        else if (cp < 0x800) {
          out += (char)(0xC0 | (cp >> 6));
          out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
          out += (char)(0xE0 | (cp >> 12));
          out += (char)(0x80 | ((cp >> 6) & 0x3F));
          out += (char)(0x80 | (cp & 0x3F));
        } else {
          out += (char)(0xF0 | (cp >> 18));
          out += (char)(0x80 | ((cp >> 12) & 0x3F));
          out += (char)(0x80 | ((cp >> 6) & 0x3F));
          out += (char)(0x80 | (cp & 0x3F));
        }
        e += 6;
        continue;
      }
      if (esc == 'n' || esc == 't' || esc == 'r')
        out += ' ';
      else
        out += esc;
      e += 2;
      continue;
    }
    if (c == '"')
      return out;
    out += c;
    e++;
  }
  return "";
}

void appendJsonEscaped(String &o, const char *s) {
  if (!s)
    return;
  size_t len = strlen(s);
  o.reserve(o.length() + len + 8);
  for (size_t i = 0; i < len; i++) {
    char c = s[i];
    if (c == '"')
      o += "\\\"";
    else if (c == '\\')
      o += "\\\\";
    else if (c == '\b')
      o += "\\b";
    else if (c == '\f')
      o += "\\f";
    else if (c == '\n')
      o += "\\n";
    else if (c == '\r')
      o += "\\r";
    else if (c == '\t')
      o += "\\t";
    else if ((unsigned char)c < 0x20)
      o += ' ';
    else
      o += c;
  }
}

String jsonEscape(const String &s) {
  String o;
  appendJsonEscaped(o, s.c_str());
  return o;
}

String urlEncode(const String &in) {
  static const char kHex[] = "0123456789ABCDEF";
  String out;
  out.reserve(in.length() + 12);
  for (size_t i = 0; i < in.length(); i++) {
    uint8_t c = (uint8_t)in[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += kHex[(c >> 4) & 0x0F];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

void trimToFirstSentence(String &res, int minLen) {
  auto nextTerminator = [&](int from) -> int {
    int p = res.indexOf('.', from);
    int e = res.indexOf('!', from);
    int q = res.indexOf('?', from);
    int best = -1;
    if (p > 0 && (best == -1 || p < best)) best = p;
    if (e > 0 && (best == -1 || e < best)) best = e;
    if (q > 0 && (best == -1 || q < best)) best = q;
    return best;
  };
  int cut = nextTerminator(0);
  if (cut >= 0 && cut < minLen) {
    int secondCut = nextTerminator(cut + 1);
    if (secondCut > 0) cut = secondCut;
  }
  if (cut >= minLen && cut < (int)res.length() - 1) {
    res.remove(cut + 1);
  }
}

String stripAudioCues(const String &text) {
  String s = text;
  int i = 0;
  while (i < (int)s.length()) {
    int b1 = s.indexOf('[', i);
    if (b1 < 0)
      break;
    int b2 = s.indexOf(']', b1);
    if (b2 < 0)
      break;
    String tag = s.substring(b1 + 1, b2);
    tag.trim();
    String tagUpper = tag;
    tagUpper.toUpperCase();
    // Preserve action and memory tags for robot command parser
    if (tagUpper.startsWith("ACTION:") || tagUpper.startsWith("MEM:") ||
        tagUpper.startsWith("FOLLOWUP:") || tagUpper.startsWith("MOOD:")) {
      i = b2 + 1;
      continue;
    }
    // F18: preserve numeric/citation brackets (e.g. [2026], [1]); strip only audio cue tags
    bool hasAlpha = false;
    bool looksLikeCitation = (tag.length() > 0 && isdigit((unsigned char)tag[0]));
    for (size_t k = 0; k < tag.length(); k++) {
      unsigned char tc = (unsigned char)tag[k];
      if ((tc >= 'a' && tc <= 'z') || (tc >= 'A' && tc <= 'Z')) {
        hasAlpha = true;
      }
    }
    if (!hasAlpha || looksLikeCitation) {
      i = b2 + 1;
      continue;
    }
    // Remove sound/tone cue tag like [laughing], [whispering], etc.
    s.remove(b1, (b2 - b1) + 1);
  }
  s.trim();
  return s;
}

String stripRobotTags(const String &text) {
  String s = text;
  int i = 0;
  while (i < (int)s.length()) {
    int b1 = s.indexOf('[', i);
    if (b1 < 0)
      break;
    int b2 = s.indexOf(']', b1);
    if (b2 < 0) {
      String tail = s.substring(b1 + 1);
      tail.trim();
      tail.toUpperCase();
      if (tail.startsWith("ACTION:") || tail.startsWith("MEM:") ||
          tail.startsWith("FOLLOWUP:") || tail.startsWith("MOOD:") ||
          tail == "ACTION" || tail == "MEM" ||
          tail == "FOLLOWUP" || tail == "MOOD") {
        s.remove(b1);
      }
      break;
    }
    String tag = s.substring(b1 + 1, b2);
    tag.trim();
    String tagUpper = tag;
    tagUpper.toUpperCase();
    if (tagUpper.startsWith("ACTION:") || tagUpper.startsWith("MEM:") ||
        tagUpper.startsWith("FOLLOWUP:") || tagUpper.startsWith("MOOD:")) {
      s.remove(b1, (b2 - b1) + 1);
    } else {
      i = b2 + 1;
    }
  }
  s.trim();
  return s;
}

static const char *const FISH_DOCUMENTED_TAGS[] = {
    // Sorted alphabetically for binary search (71 documented + 5 intensity/NL examples = 76)
    "angry",              "anxious",           "ashamed",
    "audience laughing",  "background laughter", "bored",
    "break",              "calm",              "chuckling",
    "clear throat",       "compassionate",     "confident",
    "confused",           "contemptuous",      "crowd laughing",
    "crying loudly",      "curious",           "delighted",
    "depressed",          "determined",        "disappointed",
    "disdainful",         "disgusted",         "doubtful",
    "ecstatic",           "embarrassed",       "empathetic",
    "emphasis",           "envious",           "excited",
    "frustrated",         "furious",           "gasping",
    "grateful",           "groaning",          "guilty",
    "happy",              "hopeful",           "hysterical",
    "in a hurry tone",    "indifferent",       "interested",
    "jealous",            "laughing",          "lonely",
    "long-break",         "moved",             "mysterious",
    "nervous",            "nostalgic",         "optimistic",
    "panting",            "pessimistic",       "proud",
    "regretful",          "relaxed",           "resigned",
    "sad",                "sarcastic",         "satisfied",
    "scared",             "screaming",         "shouting",
    "sighing",            "snoring",           "sobbing",
    "soft tone",          "surprised",         "sympathetic",
    "terrified",          "uncertain",         "unhappy",
    "upset",              "whispering",        "worried",
    "yawning"};

static bool isDocumentedFishTag(const char *s) {
  int lo = 0;
  int hi = (int)(sizeof(FISH_DOCUMENTED_TAGS) / sizeof(FISH_DOCUMENTED_TAGS[0])) - 1;
  while (lo <= hi) {
    int mid = lo + (hi - lo) / 2;
    int cmp = strcmp(s, FISH_DOCUMENTED_TAGS[mid]);
    if (cmp == 0)
      return true;
    if (cmp < 0)
      hi = mid - 1;
    else
      lo = mid + 1;
  }
  return false;
}

static bool isKiwiFaceOnlyTag(const char *s) {
  static const char *const kStripTags[] = {
      "blush",       "cool",      "cry",       "crying face", "crying-face",
      "cute",        "dead",      "dizzy",     "error",       "evil",
      "heart",       "hearts",    "idle",      "kiss",        "ko",
      "listening",   "love",      "party",     "pet",         "petted",
      "shy",         "singing",   "sleepy",    "smug",        "speaking",
      "thinking",    "tickle",    "wink",      nullptr};
  for (int i = 0; kStripTags[i] != nullptr; i++) {
    if (strcmp(s, kStripTags[i]) == 0)
      return true;
  }
  return false;
}

static const char *mapFishAlias(const String &rawLower) {
  struct AliasEntry {
    const char *alias;
    const char *target;
  };
  static const AliasEntry kAliases[] = {
      {"whisper", "whispering"},     {"whispers", "whispering"},
      {"sigh", "sighing"},           {"sighs", "sighing"},
      {"gasp", "gasping"},           {"gasps", "gasping"},
      {"chuckle", "chuckling"},      {"chuckles", "chuckling"},
      {"laugh", "laughing"},         {"laughs", "laughing"},
      {"laughter", "laughing"},      {"crying", "sobbing"},
      {"sob", "sobbing"},            {"giggle", "chuckling"},
      {"giggles", "chuckling"},      {"giggling", "chuckling"},
      {"soft", "soft tone"},         {"breathy", "soft tone"},
      {"pant", "panting"},           {"groan", "groaning"},
      {"yawn", "yawning"},           {"snore", "snoring"},
      {"hurry", "in a hurry tone"},  {"hurried", "in a hurry tone"},
      {"shout", "shouting"},         {"scream", "screaming"},
      {"pause", "break"},            {"long pause", "long-break"},
      {"joyful", "happy"},           {"cheerful", "happy"},
      {"glad", "happy"},             {"melancholic", "sad"},
      {"heartbroken", "sad"},        {"enthusiastic", "excited"},
      {"energetic", "excited"},      {"amazed", "surprised"},
      {"astonished", "surprised"},   {"fearful", "scared"},
      {"hesitant", "nervous"},       {"gentle", "soft tone"},
      {"peaceful", "calm"},          {"relieved", "relaxed"},
      {"assertive", "confident"},    {"exhausted", "sighing"},
      {"puzzled", "confused"},       {"inquisitive", "curious"},
      {"shiver", "shivering"},       {"shivering", "shivering"},
      {"chattering", "shivering"},   {"tremble", "shivering"},
      {"trembling", "shivering"}};
  for (size_t i = 0; i < sizeof(kAliases) / sizeof(kAliases[0]); i++) {
    if (rawLower == kAliases[i].alias)
      return kAliases[i].target;
  }
  return nullptr;
}

static bool isValidNaturalFishCue(const String &rawLower) {
  const int len = (int)rawLower.length();
  if (len == 0 || len > 32)
    return false;
  if (rawLower.startsWith("action:") || rawLower.startsWith("mem:") ||
      rawLower.startsWith("followup:") || rawLower.startsWith("mood:"))
    return false;
  int words = 1;
  bool prevSpace = false;
  for (int i = 0; i < len; i++) {
    char c = rawLower[i];
    if (c == ' ') {
      if (prevSpace || i == 0 || i == len - 1)
        return false;
      words++;
      if (words > 4)
        return false;
      prevSpace = true;
    } else if (c == '-') {
      if (i == 0 || i == len - 1)
        return false;
      prevSpace = false;
    } else if (c >= 'a' && c <= 'z') {
      prevSpace = false;
    } else {
      return false;
    }
  }
  return true;
}

static const char *mapSupportedFishTag(const String &rawLower) {
  if (isKiwiFaceOnlyTag(rawLower.c_str()))
    return nullptr;
  const char *alias = mapFishAlias(rawLower);
  if (alias)
    return alias;
  if (isDocumentedFishTag(rawLower.c_str()))
    return rawLower.c_str();
  return nullptr;
}

bool isFishDocumentedOrAliasedTag(const String &tagLower) {
  return mapSupportedFishTag(tagLower) != nullptr;
}

String getFishDocumentedCuesPromptList() {
  String out;
  out.reserve(960);
  const size_t n = sizeof(FISH_DOCUMENTED_TAGS) / sizeof(FISH_DOCUMENTED_TAGS[0]);
  for (size_t i = 0; i < n; i++) {
    if (i > 0)
      out += ' ';
    out += '[';
    out += FISH_DOCUMENTED_TAGS[i];
    out += ']';
  }
  return out;
}

String normalizeFishAudioTags(const String &text) {
  if (text.indexOf('[') < 0 && text.indexOf('(') < 0)
    return text;

  String out;
  out.reserve(text.length() + 8);
  const int n = (int)text.length();
  for (int i = 0; i < n; i++) {
    char ch = text[i];
    if (ch == '[' || ch == '(') {
      char closeCh = (ch == '[') ? ']' : ')';
      int closePos = text.indexOf(closeCh, i + 1);
      if (closePos > i && (closePos - i) <= 36) {
        String inner = text.substring(i + 1, closePos);
        inner.trim();
        String lower = inner;
        lower.toLowerCase();
        const char *mapped = mapSupportedFishTag(lower);
        if (mapped) {
          out += '[';
          out += mapped;
          out += ']';
          i = closePos;
          continue;
        }
        if (ch == '[') {
          if (!isKiwiFaceOnlyTag(lower.c_str()) &&
              isValidNaturalFishCue(lower)) {
            out += '[';
            out += lower;
            out += ']';
          }
          i = closePos;
          continue;
        }
      } else if (ch == '[') {
        // No closing ']' within 36 chars: emit '[' literally instead of truncating
        out += ch;
        continue;
      }
    }
    out += ch;
  }
  out.trim();
  return out;
}

static bool isTagNameShape(const String &raw) {
  String t = raw;
  t.trim();
  if (t.startsWith("/")) {
    t.remove(0, 1);
    t.trim();
  }
  if (t.length() == 0 || t.length() > 20)
    return false;
  bool hasAlpha = false;
  for (size_t i = 0; i < t.length(); i++) {
    char c = t[i];
    if (isAlpha((unsigned char)c)) {
      hasAlpha = true;
    } else if (!isDigit((unsigned char)c) && c != '_' && c != '-') {
      return false;
    }
  }
  return hasAlpha;
}

static int findFishScopedTagId(const String &tagLower) {
  static const char *const kScopedTags[7] = {
      "whisper", "emphasis", "soft", "fast", "slow", "stress", "forceful"};
  for (int i = 0; i < 7; i++) {
    if (tagLower == kScopedTags[i])
      return i;
  }
  return -1;
}

static String processFishScopedTags(const String &s, bool keepForFish) {
  if (s.indexOf('<') < 0)
    return s;

  static const char *const kScopedTags[7] = {
      "whisper", "emphasis", "soft", "fast", "slow", "stress", "forceful"};
  const int n = (int)s.length();
  String out;
  out.reserve(n + 16);

  if (!keepForFish) {
    for (int i = 0; i < n; i++) {
      if (s[i] == '<') {
        int closePos = s.indexOf('>', i + 1);
        if (closePos > i && (closePos - i) <= 24 &&
            isTagNameShape(s.substring(i + 1, closePos))) {
          i = closePos;
          continue;
        }
      }
      out += s[i];
    }
    return out;
  }

  // Two-pass validation for Fish S3 Pro paired tags: only emit tags whose
  // open/close pair is properly balanced (max depth 8, zero heap).
  struct TagSpan {
    int start;
    int end;
    int id;
    bool isClose;
    bool valid;
  };
  static constexpr int MAX_SPANS = 128; // F18: handle long recitations without raw pass-through
  TagSpan spans[MAX_SPANS];
  int spanCount = 0;
  int stack[8];
  int stackTop = 0;

  for (int i = 0; i < n && spanCount < MAX_SPANS; i++) {
    if (s[i] != '<')
      continue;
    int closePos = s.indexOf('>', i + 1);
    if (closePos <= i || (closePos - i) > 24)
      continue;
    String raw = s.substring(i + 1, closePos);
    raw.trim();
    bool isClose = raw.startsWith("/");
    if (isClose) {
      raw.remove(0, 1);
      raw.trim();
    }
    raw.toLowerCase();
    int id = findFishScopedTagId(raw);
    if (id < 0) {
      if (!isTagNameShape(raw)) {
        continue;
      }
      // Unknown HTML-like tag: strip it
      spans[spanCount++] = {i, closePos, -1, isClose, false};
      i = closePos;
      continue;
    }
    if (!isClose) {
      if (stackTop < 8) {
        stack[stackTop++] = spanCount;
        spans[spanCount++] = {i, closePos, id, false, false};
      } else {
        spans[spanCount++] = {i, closePos, -1, false, false};
      }
    } else {
      if (stackTop > 0 && spans[stack[stackTop - 1]].id == id) {
        int openIdx = stack[--stackTop];
        spans[openIdx].valid = true;
        spans[spanCount++] = {i, closePos, id, true, true};
      } else {
        // Unbalanced or crossed nesting: invalidate stack up to match (if any)
        int matchAt = -1;
        for (int k = stackTop - 1; k >= 0; k--) {
          if (spans[stack[k]].id == id) {
            matchAt = k;
            break;
          }
        }
        if (matchAt >= 0) {
          stackTop = matchAt; // drop unclosed inner tags and this crossed pair
        }
        spans[spanCount++] = {i, closePos, -1, true, false};
      }
    }
    i = closePos;
  }

  int spIdx = 0;
  int overflowFrom = (spanCount >= MAX_SPANS) ? (spans[spanCount - 1].end + 1) : n;
  for (int i = 0; i < n; i++) {
    if (spIdx < spanCount && i == spans[spIdx].start) {
      const TagSpan &sp = spans[spIdx++];
      if (sp.valid && sp.id >= 0) {
        out += sp.isClose ? "</" : "<";
        out += kScopedTags[sp.id];
        out += '>';
      }
      i = sp.end;
      continue;
    }
    // F18-gap: never pass raw <tag> through after MAX_SPANS is reached
    if (i >= overflowFrom && s[i] == '<') {
      int closePos = s.indexOf('>', i + 1);
      if (closePos > i && (closePos - i) <= 24 &&
          isTagNameShape(s.substring(i + 1, closePos))) {
        i = closePos;
        continue;
      }
    }
    out += s[i];
  }
  return out;
}

static int countWordsPlain(const String &s, int from, int to) {
  int words = 0;
  bool inWord = false;
  bool inTag = false;
  for (int i = from; i < to; i++) {
    char c = s[i];
    if (c == '<' || c == '[') {
      inTag = true;
      inWord = false;
      continue;
    }
    if (inTag) {
      if (c == '>' || c == ']')
        inTag = false;
      continue;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      inWord = false;
    } else if (!inWord) {
      inWord = true;
      words++;
    }
  }
  return words;
}

static String convertLongWhisperSpans(const String &s) {
  if (s.indexOf("<whisper>") < 0)
    return s;

  String out;
  out.reserve(s.length() + 24);
  const int n = (int)s.length();
  int segStart = 0;

  for (int i = 0; i <= n; i++) {
    bool isBoundary = (i == n);
    int segEnd = i;
    if (!isBoundary) {
      char c = s[i];
      if (c == '.' || c == '!' || c == '?' || c == '\n') {
        segEnd = i + 1;
        isBoundary = true;
      } else if (i + 2 < n && (uint8_t)s[i] == 0xE0 &&
                 (uint8_t)s[i + 1] == 0xA5 &&
                 ((uint8_t)s[i + 2] == 0xA4 || (uint8_t)s[i + 2] == 0xA5)) {
        segEnd = i + 3;
        i += 2;
        isBoundary = true;
      }
    }
    if (!isBoundary)
      continue;

    String seg = s.substring(segStart, segEnd);
    int leadSpaces = 0;
    while (leadSpaces < (int)seg.length() && seg[leadSpaces] == ' ')
      leadSpaces++;

    int wOpen = seg.indexOf("<whisper>");
    int wClose = (wOpen >= 0) ? seg.indexOf("</whisper>", wOpen + 9) : -1;
    if (wOpen >= 0 && wClose > wOpen) {
      int totalWords = countWordsPlain(seg, 0, (int)seg.length());
      int whisperWords = countWordsPlain(seg, wOpen + 9, wClose);
      if (whisperWords > 6 || (totalWords > 0 && whisperWords * 100 > totalWords * 60)) {
        seg.replace("<whisper>", "");
        seg.replace("</whisper>", "");
        String trimmed = seg.substring(leadSpaces);
        if (!trimmed.startsWith("[whispering]")) {
          seg = seg.substring(0, leadSpaces) + String("[whispering] ") + trimmed;
        }
      }
    }
    out += seg;
    segStart = segEnd;
    if (segEnd > i)
      i = segEnd - 1;
  }
  return out;
}

String stripFishScopedTags(const String &text) {
  return processFishScopedTags(text, false);
}

String cleanForSpeechForGnani(const String &in, int maxChars) {
  String s = in;
  int t1 = s.indexOf("<think>");
  while (t1 >= 0) {
    int t2 = s.indexOf("</think>", t1);
    if (t2 >= 0) {
      s.remove(t1, (t2 + 8) - t1);
    } else {
      s = s.substring(0, t1);
      break;
    }
    t1 = s.indexOf("<think>");
  }
  s.trim();
  // Keep [bracket] emotion/citation tags and raw <...> tags so
  // mapFishTagsToGnani() converts/strips them cleanly without Fish normalization.
  s = stripRobotTags(s);
  if (maxChars > 0) {
    s = utf8Truncate(s, maxChars);
  }
  s.trim();
  return s;
}

String cleanForSpeechForProvider(const String &in, bool keepAudioCues,
                                 bool forFishAudio, int maxChars) {
  String s = in;
  int t1 = s.indexOf("<think>");
  while (t1 >= 0) {
    int t2 = s.indexOf("</think>", t1);
    if (t2 >= 0) {
      s.remove(t1, (t2 + 8) - t1);
    } else {
      s = s.substring(0, t1);
      break;
    }
    t1 = s.indexOf("<think>");
  }
  s.trim();

  // Always strip internal robot control tags ([ACTION:], [MEM:], [FOLLOWUP:])
  s = stripRobotTags(s);
  s = processFishScopedTags(s, forFishAudio);
  if (forFishAudio) {
    s = convertLongWhisperSpans(s);
  }

  if (!keepAudioCues) {
    if (forFishAudio) {
      s = normalizeFishAudioTags(s);
    } else {
      // For Sarvam / other TTS: strip all vocal emotion cues
      s = stripAudioCues(s);
    }
  }

  String o;
  o.reserve(s.length() + 8);
  bool lastSpace = true;
  auto lastNonSpaceChar = [&]() -> char {
    int k = (int)o.length() - 1;
    while (k >= 0 && o[k] == ' ')
      k--;
    return k >= 0 ? o[k] : '\0';
  };
  auto trimTrailingSpaces = [&]() {
    while (o.length() > 0 && o[o.length() - 1] == ' ')
      o.remove(o.length() - 1);
    lastSpace = (o.length() == 0);
  };
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    // Skip 4-byte UTF-8 emojis (0xF0..0xF4)
    if ((c & 0xF8) == 0xF0 && i + 3 < s.length()) {
      i += 3; // Advances past emoji
      continue;
    }
    // Collapse UTF-8 ellipsis (…), em-dash (—), and en-dash (–) to brief comma
    // so TTS does not inject a dramatic 500ms+ pause mid-sentence.
    if (c == 0xE2 && i + 2 < s.length() && (unsigned char)s[i + 1] == 0x80) {
      unsigned char b2 = (unsigned char)s[i + 2];
      if (b2 == 0xA6 || b2 == 0x94 || b2 == 0x93) {
        i += 2;
        trimTrailingSpaces();
        char prev = lastNonSpaceChar();
        if (prev != '\0' && prev != ',' && prev != '.' && prev != '!' &&
            prev != '?') {
          o += ',';
        }
        lastSpace = false;
        continue;
      }
    }
    if (c >= 0x80) {
      o += (char)c;
      lastSpace = false;
      continue;
    }
    // F83: strip markdown punctuation, but preserve '_' inside identifiers/model names/URLs
    if (c == '*' || c == '#' || c == '`' || c == '~')
      continue;
    if (c == '_') {
      bool prevAlnum = (i > 0 && isalnum((unsigned char)s[i - 1]));
      bool nextAlnum = (i + 1 < s.length() && isalnum((unsigned char)s[i + 1]));
      if (!(prevAlnum && nextAlnum))
        continue;
    }
    // Collapse ASCII ellipses (".." / "...") and double-hyphens ("--")
    if (c == '.' && i + 1 < s.length() && s[i + 1] == '.') {
      while (i + 1 < s.length() && s[i + 1] == '.')
        i++;
      trimTrailingSpaces();
      char prev = lastNonSpaceChar();
      if (prev != '\0' && prev != ',' && prev != '.' && prev != '!' &&
          prev != '?') {
        o += (i + 1 >= s.length()) ? '.' : ',';
      }
      lastSpace = false;
      continue;
    }
    if (c == '-' && i + 1 < s.length() && s[i + 1] == '-') {
      while (i + 1 < s.length() && s[i + 1] == '-')
        i++;
      c = ',';
    }
    if (c == ';')
      c = ',';
    if (c < 32)
      c = ' ';
    if (c == ' ') {
      if (lastSpace)
        continue;
      lastSpace = true;
    } else {
      if (c == ',' || c == '.' || c == '!' || c == '?') {
        trimTrailingSpaces();
        char prev = lastNonSpaceChar();
        if (c == ',' && (prev == '\0' || prev == ',' || prev == '.' ||
                         prev == '!' || prev == '?')) {
          continue;
        }
      }
      lastSpace = false;
    }
    o += (char)c;
  }
  o.trim();
  return (maxChars > 0) ? utf8Truncate(o, maxChars) : o;
}

bool nextSpeechChunk(const String &s, size_t &offset, int maxChars,
                     String &outChunk) {
  if (maxChars <= 0) {
    maxChars = KIWI_TTS_CHUNK_CHARS; // universal default chunk cap
  }
  const size_t len = s.length();
  while (offset < len &&
         (s[offset] == ' ' || s[offset] == '\n' || s[offset] == '\r' ||
          s[offset] == '\t')) {
    offset++;
  }
  if (offset >= len) {
    outChunk = "";
    return false;
  }

  size_t start = offset;
  size_t i = start;
  int n = 0;
  size_t lastSentEnd = (size_t)-1;
  size_t lastClauseEnd = (size_t)-1;
  size_t lastSpace = (size_t)-1;
  int lastOpenBr = -1;
  int lastCloseBr = -1;
  int lastOpenAng = -1;
  int lastCloseAng = -1;
  int scopedDepth = 0;
  int openScopedStart = -1;

  while (i < len && n < maxChars) {
    unsigned char c = (unsigned char)s[i];
    size_t step = (size_t)utf8CharLen(c);
    if (i + step > len)
      step = len - i;
    size_t nextI = i + step;

    if (c == '[')
      lastOpenBr = (int)i;
    else if (c == ']')
      lastCloseBr = (int)i;
    else if (c == '<') {
      lastOpenAng = (int)i;
      int gt = s.indexOf('>', (int)i + 1);
      if (gt > (int)i && (gt - (int)i) <= 24) {
        String tag = s.substring((int)i + 1, gt);
        tag.trim();
        bool isClose = tag.startsWith("/");
        if (isClose) {
          tag.remove(0, 1);
          tag.trim();
        }
        tag.toLowerCase();
        if (findFishScopedTagId(tag) >= 0) {
          if (!isClose) {
            if (scopedDepth == 0)
              openScopedStart = (int)i;
            scopedDepth++;
          } else if (scopedDepth > 0) {
            scopedDepth--;
            if (scopedDepth == 0)
              openScopedStart = -1;
          }
        }
      }
    } else if (c == '>')
      lastCloseAng = (int)i;

    if (c == ' ' || c == '\n' || c == '\r' || c == '\t') {
      lastSpace = i;
    }
    if ((i - start) >= 20) {
      if (c == '.' || c == '!' || c == '?' || c == '\n' ||
          (step == 3 && c == 0xE0 && (uint8_t)s[i + 1] == 0xA5 &&
           ((uint8_t)s[i + 2] == 0xA4 || (uint8_t)s[i + 2] == 0xA5))) {
        if (!(c == '.' && i > start && isdigit((unsigned char)s[i - 1]))) {
          lastSentEnd = nextI;
        }
      } else if (c == ',' || c == ';') {
        lastClauseEnd = nextI;
      }
    }
    i = nextI;
    n++;
  }

  size_t cut = len;
  if (i < len) {
    if (lastSentEnd != (size_t)-1) {
      cut = lastSentEnd;
    } else if (lastClauseEnd != (size_t)-1) {
      cut = lastClauseEnd;
    } else if (lastSpace != (size_t)-1 && lastSpace > start + 20) {
      cut = lastSpace;
    } else {
      cut = i;
    }
    if (lastOpenBr > lastCloseBr && (size_t)lastOpenBr > start) {
      cut = (size_t)lastOpenBr;
    }
    if (lastOpenAng > lastCloseAng && (size_t)lastOpenAng > start &&
        (size_t)lastOpenAng < cut) {
      cut = (size_t)lastOpenAng;
    }
    if (scopedDepth > 0 && openScopedStart > (int)start &&
        (size_t)openScopedStart < cut) {
      cut = (size_t)openScopedStart;
    }
  }

  if (cut <= start) {
    cut = (i > start) ? i : len;
  }

  outChunk = s.substring(start, cut);
  outChunk.trim();
  offset = cut;
  return outChunk.length() > 0 || offset < len;
}

bool nextSentenceSpeechChunk(const String &s, size_t &offset,
                             bool isFirstChunk, String &outChunk,
                             bool longMode) {
  static constexpr int kTtsHardCapChars = 300;
  static constexpr int kFirstChunkMaxChars = 180;
  static constexpr int kNormChunkMaxChars = 260;
  static constexpr int kTinySentenceChars = 30;
  static constexpr int kTinyMergeMaxChars = 240;
  static constexpr int kLongHardCapChars = 220;
  static constexpr int kLongNormChunkMaxChars = 200;
  static constexpr int kLongTinyMergeMaxChars = 200;

  const size_t len = s.length();
  while (offset < len &&
         (s[offset] == ' ' || s[offset] == '\n' || s[offset] == '\r' ||
          s[offset] == '\t')) {
    offset++;
  }
  if (offset >= len) {
    outChunk = "";
    return false;
  }

  const int hardCap = longMode ? kLongHardCapChars : kTtsHardCapChars;
  const int mergeCap = longMode ? kLongTinyMergeMaxChars : kTinyMergeMaxChars;
  const int maxChars =
      isFirstChunk ? kFirstChunkMaxChars
                   : (longMode ? kLongNormChunkMaxChars : kNormChunkMaxChars);
  const int safeMax = (maxChars > hardCap) ? hardCap : maxChars;

  auto findFirstSentenceEnd = [&](size_t from, int limitChars,
                                  size_t &outEnd) -> bool {
    size_t i = from;
    int chars = 0;
    int scopedDepth = 0;
    int openBr = -1, closeBr = -1;
    int openAng = -1, closeAng = -1;
    while (i < len && chars < limitChars) {
      unsigned char c = (unsigned char)s[i];
      size_t step = (size_t)utf8CharLen(c);
      if (i + step > len)
        step = len - i;
      size_t nextI = i + step;

      if (c == '[')
        openBr = (int)i;
      else if (c == ']')
        closeBr = (int)i;
      else if (c == '<') {
        openAng = (int)i;
        int gt = s.indexOf('>', (int)i + 1);
        if (gt > (int)i && (gt - (int)i) <= 24) {
          String tag = s.substring((int)i + 1, gt);
          tag.trim();
          bool isClose = tag.startsWith("/");
          if (isClose) {
            tag.remove(0, 1);
            tag.trim();
          }
          tag.toLowerCase();
          if (findFishScopedTagId(tag) >= 0) {
            if (!isClose)
              scopedDepth++;
            else if (scopedDepth > 0)
              scopedDepth--;
          }
        }
      } else if (c == '>')
        closeAng = (int)i;

      bool insideTag =
          (openBr > closeBr) || (openAng > closeAng) || (scopedDepth > 0);
      bool isDanda =
          (step == 3 && c == 0xE0 && (uint8_t)s[i + 1] == 0xA5 &&
           ((uint8_t)s[i + 2] == 0xA4 || (uint8_t)s[i + 2] == 0xA5));
      bool isAsciiEnd = (c == '.' || c == '!' || c == '?' || c == '\n');
      if (!insideTag && (isAsciiEnd || isDanda)) {
        bool decimalDot = (c == '.' && i > from &&
                           isdigit((unsigned char)s[i - 1]) &&
                           nextI < len && isdigit((unsigned char)s[nextI]));
        bool numListDot = false;
        if (c == '.' && i > from && isdigit((unsigned char)s[i - 1]) &&
            nextI < len && (s[nextI] == ' ' || s[nextI] == '\t')) {
          size_t dStart = i;
          int digitCount = 0;
          while (dStart > from && isdigit((unsigned char)s[dStart - 1]) &&
                 digitCount < 4) {
            dStart--;
            digitCount++;
          }
          if (digitCount >= 1 && digitCount <= 2) {
            if (dStart == from) {
              numListDot = true;
            } else {
              unsigned char prev = (unsigned char)s[dStart - 1];
              if (prev == ' ' || prev == '\t' || prev == '\n' || prev == '\r' ||
                  prev == ':' || prev == ',' || prev == ';' || prev == '(' ||
                  prev == '-' || prev == ']') {
                numListDot = true;
              }
            }
          }
        }
        if (!decimalDot && !numListDot) {
          outEnd = nextI;
          return true;
        }
      }
      i = nextI;
      chars++;
    }
    return false;
  };

  size_t start = offset;
  size_t sentEnd = 0;
  if (findFirstSentenceEnd(start, safeMax, sentEnd)) {
    // Merge very short sentences (< 30 chars) with the following sentence up to 240 chars.
    String cand = s.substring(start, sentEnd);
    cand.trim();
    while ((int)cand.length() < kTinySentenceChars && sentEnd < len) {
      size_t nextStart = sentEnd;
      while (nextStart < len &&
             (s[nextStart] == ' ' || s[nextStart] == '\n' ||
              s[nextStart] == '\r' || s[nextStart] == '\t')) {
        nextStart++;
      }
      if (nextStart >= len)
        break;
      size_t nextEnd = 0;
      if (!findFirstSentenceEnd(nextStart, mergeCap, nextEnd)) {
        break;
      }
      if ((int)(nextEnd - start) > mergeCap) {
        break;
      }
      sentEnd = nextEnd;
      cand = s.substring(start, sentEnd);
      cand.trim();
    }
    outChunk = cand;
    offset = sentEnd;
    if ((int)outChunk.length() > hardCap) {
      size_t tmpOff = start;
      return nextSpeechChunk(s, tmpOff, hardCap, outChunk) &&
             ((offset = tmpOff), true);
    }
    return outChunk.length() > 0 || offset < len;
  }

  // Long sentence (> safeMax) or trailing text without terminal punctuation:
  // reuse nextSpeechChunk() for clause-, word-, and tag-safe splitting.
  return nextSpeechChunk(s, offset, safeMax, outChunk);
}

String cleanForSpeech(const String &in, bool keepAudioCues) {
  bool isFish = (ttsProvider == "fish" || ttsProvider == "fishaudio");
  return cleanForSpeechForProvider(in, keepAudioCues, isFish, 0);
}

bool parseUrl(const String &url, String &host, String &path) {
  int p = url.indexOf("://");
  if (p < 0)
    return false;
  String rest = url.substring(p + 3);
  int authEnd = rest.length();
  for (int i = 0; i < (int)rest.length(); i++) {
    char c = rest[i];
    if (c == '/' || c == '?' || c == '#') {
      authEnd = i;
      break;
    }
  }
  String authority = rest.substring(0, authEnd);
  path = (authEnd >= (int)rest.length() || rest[authEnd] != '/')
             ? "/"
             : rest.substring(authEnd);
  // F20: strip optional userinfo (user:pass@) and handle IPv6 literals [::1]:port
  int atIdx = authority.lastIndexOf('@');
  if (atIdx >= 0) {
    authority = authority.substring(atIdx + 1);
  }
  if (authority.startsWith("[")) {
    int rb = authority.indexOf(']');
    if (rb <= 1)
      return false;
    host = authority.substring(1, rb);
  } else {
    int colon = authority.indexOf(':');
    host = (colon < 0) ? authority : authority.substring(0, colon);
  }
  host.trim();
  return host.length() > 0;
}

bool containsDevanagari(const String &s) {
  for (size_t i = 0; i + 1 < s.length(); i++) {
    if ((uint8_t)s[i] == 0xE0 &&
        ((uint8_t)s[i + 1] == 0xA4 || (uint8_t)s[i + 1] == 0xA5)) {
      return true;
    }
  }
  return false;
}

String sarvamSttLangCode() {
  if (sttLang == "en")
    return "en-IN";
  if (sttLang == "hi")
    return "hi-IN";
  return "unknown"; // Sarvam AI official code for auto-detection
}

String whisperSttLangCode() {
  if (sttLang == "en")
    return "en";
  if (sttLang == "hi")
    return "hi";
  // Empty omits language parameter so Whisper auto-detects Hindi/Hinglish/English accurately
  return "";
}

// ============================================================
// ============================================================
// CLEAN & NORMALIZE TRANSCRIBED USER QUESTION
// ============================================================
static void trimOuterPunct(String &q) {
  static const char *const punct[] = {"\"",
                                      "'",
                                      "\xE2\x80\x9C",
                                      "\xE2\x80\x9D",
                                      "\xE2\x80\x98",
                                      "\xE2\x80\x99",
                                      "`",
                                      ",",
                                      ".",
                                      "!",
                                      "?",
                                      "-",
                                      ":",
                                      ";",
                                      "\xE0\xA5\xA4",
                                      "\xE0\xA5\xA5",
                                      " ",
                                      "\t",
                                      "\r",
                                      "\n",
                                      nullptr};
  q.trim();
  bool changed = true;
  while (changed && q.length() > 0) {
    changed = false;
    for (int i = 0; punct[i] != nullptr; i++) {
      size_t pLen = strlen(punct[i]);
      if (q.startsWith(punct[i])) {
        if ((punct[i][0] == '-' || punct[i][0] == '.') &&
            punct[i][1] == '\0' && q.length() > 1 &&
            isdigit((unsigned char)q[1])) {
          continue;
        }
        q.remove(0, pLen);
        q.trim();
        changed = true;
        break;
      }
      if (q.endsWith(punct[i])) {
        q.remove(q.length() - pLen, pLen);
        q.trim();
        changed = true;
        break;
      }
    }
  }
}

static bool isWakeBoundaryChar(const String &s, int idx) {
  if (idx < 0 || idx >= (int)s.length())
    return true;
  char c = s[idx];
  if (c == ' ' || c == '\t' || c == ',' || c == '.' || c == '!' || c == '?' ||
      c == '-' || c == ':' || c == ';')
    return true;
  // Devanagari danda (\xE0\xA5\xA4 / \xE0\xA5\xA5)
  if (idx + 2 < (int)s.length() && (uint8_t)s[idx] == 0xE0 &&
      (uint8_t)s[idx + 1] == 0xA5 &&
      ((uint8_t)s[idx + 2] == 0xA4 || (uint8_t)s[idx + 2] == 0xA5))
    return true;
  return false;
}

String cleanTranscribedQuestion(const String &rawQ) {
  String q = rawQ;
  q.trim();
  if (!q.length())
    return q;

  // Strip leading dialogue quotes/spaces without eating internal sentence marks
  // yet
  static const char *const leadQuotes[] = {
      "\"", "'", "\xE2\x80\x9C", "\xE2\x80\x98", "`", ",", " ", nullptr};
  static const char *const trailQuotes[] = {
      "\"", "'", "\xE2\x80\x9D", "\xE2\x80\x99", "`", " ", nullptr};
  bool trimmed = true;
  while (trimmed && q.length() > 0) {
    trimmed = false;
    for (int i = 0; leadQuotes[i] != nullptr; i++) {
      if (q.startsWith(leadQuotes[i])) {
        q.remove(0, strlen(leadQuotes[i]));
        q.trim();
        trimmed = true;
        break;
      }
    }
  }
  trimmed = true;
  while (trimmed && q.length() > 0) {
    trimmed = false;
    for (int i = 0; trailQuotes[i] != nullptr; i++) {
      if (q.endsWith(trailQuotes[i])) {
        size_t qLen = strlen(trailQuotes[i]);
        q.remove(q.length() - qLen, qLen);
        q.trim();
        trimmed = true;
        break;
      }
    }
  }

  // 1. Guard: If query asks about the robot's identity or Alexa/Kiwi, keep
  // intact!
  String lowerQ = q;
  lowerQ.toLowerCase();
  bool isAskingAboutRobot =
      lowerQ.startsWith("who is ") || lowerQ.startsWith("what is ") ||
      lowerQ.startsWith("kiwi fruit") || lowerQ.startsWith("kiwi bird") ||
      lowerQ.startsWith("kiwi benefits") || lowerQ.startsWith("kiwi ke ") ||
      lowerQ.indexOf("kiwi fruit") >= 0 || lowerQ.indexOf("kiwi bird") >= 0 ||
      lowerQ.indexOf("kaun hai") >= 0 || lowerQ.indexOf("kya hai") >= 0 ||
      lowerQ.indexOf("naam kya") >= 0 || lowerQ.indexOf("कौन है") >= 0 ||
      lowerQ.indexOf("क्या है") >= 0 || lowerQ.indexOf("नाम क्या") >= 0;

  if (!isAskingAboutRobot) {
    // Common wake word / vocative phrases (longest first)
    static const char *const wakeTokens[] = {
        "hey alexa",  "hello alexa", "ok alexa",   "hi alexa",  "suno alexa",
        "arey alexa", "arre alexa",  "haan alexa", "alexa",     "hey kiwi",
        "hello kiwi", "ok kiwi",     "hi kiwi",    "suno kiwi", "arey kiwi",
        "arre kiwi",  "haan kiwi",   "kiwi",       "kiwee",     "सुनो अलेक्सा",
        "सुनो अलैक्सा",  "सुनो एलेक्सा",   "सुनो ऐलेक्सा",  "सुनो इलेक्सा", "हे अलेक्सा",
        "हे अलैक्सा",    "हे एलेक्सा",     "हे ऐलेक्सा",    "हे इलेक्सा",   "हेलो अलेक्सा",
        "हेलो एलेक्सा",  "नमस्ते अलेक्सा",  "नमस्ते एलेक्सा", "ओके अलेक्सा",  "ओके एलेक्सा",
        "अरे अलेक्सा",   "अरे एलेक्सा",    "हाँ अलेक्सा",   "हाँ एलेक्सा",  "अलेक्सा",
        "अलैक्सा",      "एलेक्सा",       "ऐलेक्सा",      "इलेक्सा",     "एलिक्सा",
        "लेक्सा",       "सुनो कीवी",    "सुनो किवी",   "सुनो किवि",  "हे कीवी",
        "हे किवी",     "हे किवि",      "हेलो कीवी",   "हेलो किवी",  "नमस्ते कीवी",
        "ओके कीवी",    "अरे कीवी",     "हाँ कीवी",    "कीवी",      "किवी",
        "किवि",       nullptr};

    auto eqRangeIgnoreCase = [](const String &a, int start, int len, const char *lit) -> bool {
      for (int j = 0; j < len; j++) {
        unsigned char ca = (unsigned char)a[start + j];
        unsigned char cb = (unsigned char)lit[j];
        if (ca < 0x80 && cb < 0x80) {
          if (tolower(ca) != tolower(cb))
            return false;
        } else if (ca != cb) {
          return false;
        }
      }
      return true;
    };

    // Strip matching wake words repeatedly from start and end (handles
    // "एलेक्सा।", "कौनसी? एलेक्सा।", etc.)
    bool stripped = true;
    while (stripped && q.length() > 0) {
      stripped = false;
      trimOuterPunct(q);
      if (!q.length())
        break;
      int qLen = (int)q.length();
      for (int i = 0; wakeTokens[i] != nullptr; i++) {
        const char *tok = wakeTokens[i];
        int tLen = (int)strlen(tok);
        if (qLen < tLen)
          continue;

        // Exact standalone wake word (possibly with outer punctuation)
        if (qLen == tLen && eqRangeIgnoreCase(q, 0, tLen, tok)) {
          q = "";
          stripped = true;
          break;
        }
        // Prefix wake word at a word/punctuation boundary (unless followed by
        // object postposition like "Alexa ko band karo")
        if (eqRangeIgnoreCase(q, 0, tLen, tok) && isWakeBoundaryChar(q, tLen)) {
          String rest = q.substring(tLen);
          rest.trim();
          String restLow = rest;
          restLow.toLowerCase();
          if (restLow.startsWith("ko ") || restLow.startsWith("ka ") ||
              restLow.startsWith("ki ") || restLow.startsWith("ke ") ||
              restLow.startsWith("se ") || restLow.startsWith("me ") ||
              restLow.startsWith("par ") || restLow.startsWith("is ") ||
              restLow.startsWith("are ") || restLow.startsWith("was ") ||
              restLow == "ko") {
            continue;
          }
          q.remove(0, tLen);
          trimOuterPunct(q);
          stripped = true;
          break;
        }
        // Suffix wake word after whitespace/punctuation
        int tailIdx = qLen - tLen;
        if (tailIdx > 0 && eqRangeIgnoreCase(q, tailIdx, tLen, tok) &&
            isWakeBoundaryChar(q, tailIdx - 1)) {
          q.remove(tailIdx, tLen);
          trimOuterPunct(q);
          stripped = true;
          break;
        }
      }
    }

    // Check if nothing substantive remains (only punctuation/spaces left)
    String subst = q;
    trimOuterPunct(subst);
    if (!subst.length()) {
      return String("");
    }
  }

  q.trim();

  // Safety-net dedupe: if the exact same >=3-word sentence is repeated twice
  // (split on . ? ! or Devanagari ।, with or without space), keep one copy.
  if (q.length() >= 12) {
    auto normRepeatHalf = [](const String &in) -> String {
      String s = in;
      s.trim();
      s.toLowerCase();
      String out;
      out.reserve(s.length());
      bool lastSp = true;
      for (size_t i = 0; i < s.length(); i++) {
        char c = s[i];
        if (c == '.' || c == '?' || c == '!' || c == ',' || c == ';' ||
            c == ':' || c == '"' || c == '\'')
          continue;
        if (i + 2 < s.length() && (uint8_t)s[i] == 0xE0 &&
            (uint8_t)s[i + 1] == 0xA5 && (uint8_t)s[i + 2] == 0xA4) {
          i += 2;
          continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
          if (!lastSp) {
            out += ' ';
            lastSp = true;
          }
        } else {
          out += c;
          lastSp = false;
        }
      }
      out.trim();
      return out;
    };
    auto countWords = [](const String &s) -> int {
      int w = 0;
      bool inW = false;
      for (size_t i = 0; i < s.length(); i++) {
        bool sp = (s[i] == ' ');
        if (!sp && !inW) {
          w++;
          inW = true;
        } else if (sp) {
          inW = false;
        }
      }
      return w;
    };
    // F83: single normalized comparison pass instead of O(n^2) substring allocations
    size_t splitEnd = 0;
    size_t splitCount = 0;
    for (size_t i = 0; i < q.length(); i++) {
      char c = q[i];
      if (c == '.' || c == '?' || c == '!') {
        splitEnd = i + 1;
        splitCount++;
      } else if (i + 2 < q.length() && (uint8_t)q[i] == 0xE0 &&
                 (uint8_t)q[i + 1] == 0xA5 && (uint8_t)q[i + 2] == 0xA4) {
        splitEnd = i + 3;
        i += 2;
        splitCount++;
      }
      if (splitCount == 1 && splitEnd > 0 && splitEnd < q.length()) {
        String leftRaw = q.substring(0, splitEnd);
        String rightRaw = q.substring(splitEnd);
        leftRaw.trim();
        rightRaw.trim();
        if (leftRaw.length() > 0 && rightRaw.length() > 0) {
          String leftNorm = normRepeatHalf(leftRaw);
          String rightNorm = normRepeatHalf(rightRaw);
          if (leftNorm == rightNorm && countWords(leftNorm) >= 3) {
            q = leftRaw;
            Serial.println("[STT] deduped repeated transcript");
            break;
          }
        }
        splitCount = 0;
      }
    }
  }

  return q;
}
