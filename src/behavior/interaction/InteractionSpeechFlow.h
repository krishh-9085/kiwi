#pragma once
#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

struct StreamSpeakerState {
  static constexpr size_t kMaxPendingBytes = 4096;
  bool firstSpoken = false;
  bool ttsFailed = false;
  bool streamActive = false;
  String pending = "";
  uint32_t questionStartedAt = 0;
  bool anySpoken = false;
  bool heapDecided = false;
  bool heapOk = false;
  bool ttsInProgress = false;

  void reset(uint32_t startedAt);
  void appendPending(const String &s);
};

extern StreamSpeakerState streamSpk;
extern bool s_lastTurnEndedWithQuestion;

void resetInteractionTurnState();
void finishStreamSpeakerTurn();
String getTurnStreamAccumulated();
bool speakExpressiveSegments(const String &rawText,
                             bool holdFaceEmotion = false,
                             String *unspokenOut = nullptr,
                             bool *anySpokenOut = nullptr,
                             bool alreadyPreCleaned = false);
void streamSentenceCallback(const String &sentence, bool isFinal);
bool answerEndsWithQuestion(const String &raw);
