#include "ai/llm/AiChatHistory.h"
#include "ai/shared/AiTextTools.h"
#include "config/AiConfig.h"
#include <utility>

int maxChatHistory = 16;
ChatTurn chatHistory[MAX_CHAT_HISTORY];
int chatHistoryCount = 0;
static uint32_t lastChatTime = 0;
static uint32_t s_historyEpoch = 0;
static const uint32_t CHAT_HISTORY_TIMEOUT_MS =
    480000; // 8 minutes inactivity timeout

void clearConversationHistory() {
  for (int i = 0; i < MAX_CHAT_HISTORY; i++) {
    chatHistory[i].question.clear();
    chatHistory[i].answer.clear();
    chatHistory[i].persona.clear();
  }
  chatHistoryCount = 0;
  lastChatTime = 0;
  s_historyEpoch++;
  lastTranscribedQuestion = "";
  lastLlmAnswer = "";
  Serial.println("[CONVO] Conversation history & active context cleared.");
}

int getConversationHistoryCount() { return chatHistoryCount; }
uint32_t getConversationHistoryEpoch() { return s_historyEpoch; }

void checkChatHistoryTimeout() {
  if (chatHistoryCount > 0 && lastChatTime > 0) {
    if (millis() - lastChatTime > CHAT_HISTORY_TIMEOUT_MS) {
      Serial.printf("[CONVO] History timed out (%lu ms) -> reset\n",
                    (unsigned long)(millis() - lastChatTime));
      clearConversationHistory();
    }
  }
}

void addChatHistory(const String &q, const String &a) {
  if (q.length() == 0 || a.length() == 0)
    return;
  int limit = (maxChatHistory >= 1 && maxChatHistory <= MAX_CHAT_HISTORY)
                  ? maxChatHistory
                  : 16;
  if (chatHistoryCount >= limit) {
    int shift = (chatHistoryCount - limit) + 1;
    int keep = chatHistoryCount - shift;
    for (int i = 0; i < keep; i++) {
      chatHistory[i] = std::move(chatHistory[i + shift]);
    }
    for (int i = keep; i < MAX_CHAT_HISTORY; i++) {
      chatHistory[i].question.clear();
      chatHistory[i].answer.clear();
      chatHistory[i].persona.clear();
    }
    chatHistoryCount = keep;
  }
  chatHistory[chatHistoryCount].question = utf8Truncate(q, 300);
  chatHistory[chatHistoryCount].answer = utf8Truncate(a, 700);
  chatHistory[chatHistoryCount].persona =
      normalizePersonalityMode(personalityMode);
  chatHistoryCount++;
  lastChatTime = millis();
  Serial.printf("[CONVO] Stored turn %d/%d in PSRAM (persona=%s, Free heap: %u)\n",
                chatHistoryCount, limit,
                chatHistory[chatHistoryCount - 1].persona.c_str(),
                (unsigned)ESP.getFreeHeap());
}
