#pragma once
#include "core/PsramUtils.h"
#include <Arduino.h>

static const int MAX_CHAT_HISTORY = 24;
extern int maxChatHistory;

struct ChatTurn {
  PsramString question;
  PsramString answer;
  PsramString persona;
};

struct ChatTurnSnapshot {
  String question;
  String answer;
  String persona;
};

void clearConversationHistory();
int getConversationHistoryCount();
uint32_t getConversationHistoryEpoch();
void checkChatHistoryTimeout();
void addChatHistory(const String &q, const String &a);
// F22: thread-safe snapshot copy of recent matching history turns (bounded lock wait)
int snapshotRecentChatHistory(ChatTurnSnapshot *out, int maxTurns,
                              size_t maxTotalChars,
                              const String &activePersona);
extern ChatTurn chatHistory[MAX_CHAT_HISTORY];
extern int chatHistoryCount;
