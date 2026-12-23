#pragma once
#include <Arduino.h>
#include "core/PsramUtils.h"
#include <atomic>
#include <stddef.h>
#include <stdint.h>

struct StreamSpeakerState {
  static constexpr size_t kMaxPendingBytes = 8192;
  std::atomic<bool> firstSpoken{false};
  std::atomic<bool> ttsFailed{false};
  std::atomic<bool> streamActive{false};
  PsramString pending;
  uint32_t questionStartedAt = 0;
  std::atomic<bool> anySpoken{false};
  bool heapDecided = false;
  bool heapOk = false;
  std::atomic<bool> ttsInProgress{false};

  void reset(uint32_t startedAt);
  void appendPending(const String &s);
  void setPending(const String &s);
  void clearPending();
  String takePending();
  size_t pendingLength() const;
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
