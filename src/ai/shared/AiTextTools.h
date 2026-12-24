#pragma once
#include <Arduino.h>

void initBase64Lookup();
int utf8CharLen(uint8_t b);
String utf8Truncate(const String &s, int maxChars);
String jsonTextField(const String &json, const char *key);
void appendJsonEscaped(String &out, const char *s);
String jsonEscape(const String &s);
String urlEncode(const String &in);
void trimToFirstSentence(String &res, int minLen = 15);
String cleanForSpeech(const String &s, bool keepAudioCues = false);
String cleanForSpeechForProvider(const String &s, bool keepAudioCues,
                                 bool forFishAudio, int maxChars = 0);
String cleanForSpeechForGnani(const String &s, int maxChars = 0);
bool nextSpeechChunk(const String &s, size_t &offset, int maxChars,
                     String &outChunk);
bool nextSentenceSpeechChunk(const String &s, size_t &offset,
                             bool isFirstChunk, String &outChunk,
                             bool longMode = false);
String stripAudioCues(const String &text);
String stripRobotTags(const String &text);
String normalizeFishAudioTags(const String &text);
String stripFishScopedTags(const String &text);
String getFishDocumentedCuesPromptList();
bool isFishDocumentedOrAliasedTag(const String &tagLower);
bool parseUrl(const String &url, String &host, String &path);
bool containsDevanagari(const String &s);
int countSpeakableLetters(const String &s);
String sarvamSttLangCode();
String whisperSttLangCode();
String cleanTranscribedQuestion(const String &rawQ);

extern int8_t b64_lookup[256];
