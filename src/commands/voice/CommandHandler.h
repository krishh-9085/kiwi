#pragma once
#include <Arduino.h>
#include <ctype.h>
#include <initializer_list>

inline bool isCommandQueryLowerTrimmed(const String &s) {
  const size_t n = s.length();
  if (n == 0)
    return true;
  if (isspace((unsigned char)s[0]) || isspace((unsigned char)s[n - 1]))
    return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c >= 'A' && c <= 'Z')
      return false;
  }
  return true;
}

#define KIWI_NORMALIZE_CMD_QUERY(qIn, qVar) \
  String qVar##_buf; \
  bool qVar##_ready = isCommandQueryLowerTrimmed(qIn); \
  if (!qVar##_ready) { \
    qVar##_buf = (qIn); \
    qVar##_buf.toLowerCase(); \
    qVar##_buf.trim(); \
  } \
  const String &qVar = qVar##_ready ? (qIn) : qVar##_buf;

bool matchWord(const String &s, const char *word);
bool hasWord(const String &s, std::initializer_list<const char *> words);
bool hasAny(const String &s, std::initializer_list<const char *> words);

inline bool hasHindiNaNegation(const String &qLower) {
  if (!hasWord(qLower, {"na", "naa"}))
    return false;
  // Explicit Hindi negation phrases win over polite trailing particle
  if (hasAny(qLower, {"na karo", "na kar", "na kr", "na chala", "na badha",
                      "na jala", "na band", "na so", "na ro", "na has"})) {
    return true;
  }
  // Trailing "na" / "naa" in Hindi imperatives ("kar do na", "volume badha do naa",
  // "light jala na", "so jao na", "haso na", "dance karo na") is polite, not negation.
  if (qLower.endsWith(" na") || qLower.endsWith(" naa") ||
      qLower.endsWith(" na!") || qLower.endsWith(" naa!") ||
      qLower.indexOf("do na") >= 0 || qLower.indexOf("lo na") >= 0 ||
      qLower.indexOf("de na") >= 0 || qLower.indexOf("karo na") >= 0 ||
      qLower.indexOf("jao na") >= 0 || qLower.indexOf("batao na") >= 0 ||
      qLower.indexOf("chalao na") >= 0 || qLower.indexOf("lagao na") >= 0 ||
      qLower.indexOf("sunao na") >= 0 || qLower.indexOf("rakho na") >= 0 ||
      qLower.indexOf("badha na") >= 0 || qLower.indexOf("jala na") >= 0 ||
      qLower.indexOf("haso na") >= 0 || qLower.indexOf("nacho na") >= 0 ||
      qLower.indexOf("kar na") >= 0) {
    return false;
  }
  return true;
}

inline bool hasNegationIntent(const String &qLower) {
  return hasWord(qLower, {"dont", "never", "not", "mat", "nahi", "nahin", "mt"}) ||
         hasAny(qLower, {"don't", "do not", "नहीं", "मत",
                         "مت ہنسو", "مت ہنسنا", "مت رو", "مت رونا",
                         "نہ ہنسو", "نہ رو"}) ||
         hasHindiNaNegation(qLower);
}

inline bool isQuestionFormQuery(const String &qIn, const String &qLower) {
  if (qIn.indexOf('?') >= 0)
    return true;
  if (hasWord(qLower, {"why", "what", "how", "when", "where", "who",
                       "kyun", "kyo", "kaise", "kab", "kahan", "kaun"})) {
    return true;
  }
  // F63: tighten "kya" so polite requests like "kya tum light jala doge" pass,
  // while definitional questions like "light kya hoti hai" / "new topic kya hai" block.
  if (hasWord(qLower, {"kya"})) {
    if (hasAny(qLower, {"kya hai", "kya hota", "kya hoti", "kya hote",
                        "kya matlab", "kya tha", "kya thi"})) {
      return true;
    }
    if (qLower.startsWith("kya tum ") || qLower.startsWith("kya aap ") ||
        qLower.startsWith("kya kiwi ")) {
      return false;
    }
    return true;
  }
  return false;
}
bool hasExplicitMusicKeyword(const String &qLower);
bool isSpokenRecitationOrStoryQuery(const String &qLower);
bool handleTimeCommand(const String &qIn);
bool handleAqiCommand(const String &qIn);
bool handleWeatherCommand(const String &qIn);
bool handleGameCommand(const String &qIn);
bool handleLocalInfoCommand(const String &qIn);
bool handleEmotionCommand(const String &qIn);
bool handleSkinCommand(const String &qIn);
bool handleVolumeCommand(const String &qIn);
bool handleBrightnessCommand(const String &qIn);
bool handleReminderCommand(const String &qIn);
bool handleMusicStreamCommand(const String &qIn);
bool handleTimerCommand(const String &qIn);
bool handleLightCommand(const String &qIn);
bool handleSleepCommand(const String &qIn);
bool handleHungerCommand(const String &qIn);
bool handlePersonalityCommand(const String &qIn);
bool handleNewTopicCommand(const String &qIn);
