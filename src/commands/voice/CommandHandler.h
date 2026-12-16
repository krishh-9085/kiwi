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

inline bool hasNegationIntent(const String &qLower) {
  return hasWord(qLower, {"dont", "never", "not", "mat", "nahi", "nahin", "mt", "na"}) ||
         hasAny(qLower, {"don't", "do not", "नहीं", "मत"});
}

inline bool isQuestionFormQuery(const String &qIn, const String &qLower) {
  if (qIn.indexOf('?') >= 0)
    return true;
  return hasWord(qLower, {"why", "what", "how", "when", "where", "who",
                          "kyun", "kyo", "kya", "kaise", "kab", "kahan", "kaun"});
}
bool hasExplicitMusicKeyword(const String &qLower);
bool isSpokenRecitationOrStoryQuery(const String &qLower);
bool handleTimeCommand(const String &qIn);
bool handleWeatherCommand(const String &qIn);
bool handleEmailCommand(const String &qIn);
bool handleEmotionCommand(const String &qIn);
bool handleSkinCommand(const String &qIn);
bool handleVolumeCommand(const String &qIn);
bool handleReminderCommand(const String &qIn);
bool handleMusicStreamCommand(const String &qIn);
bool handlePcControlCommand(const String &qIn);
bool handleTimerCommand(const String &qIn);
bool handleLightCommand(const String &qIn);
bool handleSleepCommand(const String &qIn);
bool handleHungerCommand(const String &qIn);
bool handlePersonalityCommand(const String &qIn);
bool handleNewTopicCommand(const String &qIn);
bool handleRepeatCommand(const String &qIn);
