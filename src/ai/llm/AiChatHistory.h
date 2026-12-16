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

void clearConversationHistory();
int getConversationHistoryCount();
uint32_t getConversationHistoryEpoch();
void checkChatHistoryTimeout();
void addChatHistory(const String &q, const String &a);
extern ChatTurn chatHistory[MAX_CHAT_HISTORY];
extern int chatHistoryCount;
