#include "ai/llm/AiChatHistory.h"
#include "ai/shared/AiTextTools.h"
#include "config/AiConfig.h"
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <utility>

int maxChatHistory = 16;
ChatTurn chatHistory[MAX_CHAT_HISTORY];
int chatHistoryCount = 0;
static uint32_t lastChatTime = 0;
static std::atomic<uint32_t> s_historyEpoch{0};
static SemaphoreHandle_t s_chatHistMux = nullptr;
static const uint32_t CHAT_HISTORY_TIMEOUT_MS =
    480000; // 8 minutes inactivity timeout
static constexpr TickType_t kHistLockWaitTicks = pdMS_TO_TICKS(100);

static bool lockChatHistory() {
  if (!s_chatHistMux) {
    s_chatHistMux = xSemaphoreCreateMutex();
  }
  if (!s_chatHistMux)
    return false;
  if (xSemaphoreTake(s_chatHistMux, kHistLockWaitTicks) != pdTRUE) {
    Serial.println("[CONVO] WARN: chat history mutex timeout (100ms)");
    return false;
  }
  return true;
}

static void unlockChatHistory() {
  if (s_chatHistMux) {
    xSemaphoreGive(s_chatHistMux);
  }
}

static void clearConversationHistoryLocked() {
  for (int i = 0; i < MAX_CHAT_HISTORY; i++) {
    chatHistory[i].question.clear();
    chatHistory[i].answer.clear();
    chatHistory[i].persona.clear();
  }
  chatHistoryCount = 0;
  lastChatTime = 0;
  s_historyEpoch.fetch_add(1, std::memory_order_acq_rel);
}

void clearConversationHistory() {
  if (!lockChatHistory())
    return;
  clearConversationHistoryLocked();
  unlockChatHistory();
  lastTranscribedQuestion = "";
  lastLlmAnswer = "";
  Serial.println("[CONVO] Conversation history & active context cleared.");
}

int getConversationHistoryCount() {
  if (!lockChatHistory())
    return 0;
  int n = chatHistoryCount;
  unlockChatHistory();
  return n;
}

uint32_t getConversationHistoryEpoch() {
  return s_historyEpoch.load(std::memory_order_acquire);
}

void checkChatHistoryTimeout() {
  if (!lockChatHistory())
    return;
  uint32_t elapsed = 0;
  bool expired = false;
  if (chatHistoryCount > 0 && lastChatTime > 0) {
    elapsed = (uint32_t)(millis() - lastChatTime);
    if (elapsed > CHAT_HISTORY_TIMEOUT_MS) {
      clearConversationHistoryLocked();
      expired = true;
    }
  }
  unlockChatHistory();
  if (expired) {
    lastTranscribedQuestion = "";
    lastLlmAnswer = "";
    Serial.printf("[CONVO] History timed out (%lu ms) -> reset\n",
                  (unsigned long)elapsed);
  }
}

void addChatHistory(const String &q, const String &a) {
  if (q.length() == 0 || a.length() == 0)
    return;
  String qTrunc = utf8Truncate(q, 300);
  String aTrunc = utf8Truncate(a, 700);
  String normPersona = normalizePersonalityMode(personalityMode);
  int limit = (maxChatHistory >= 1 && maxChatHistory <= MAX_CHAT_HISTORY)
                  ? maxChatHistory
                  : 16;
  if (!lockChatHistory())
    return;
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
  chatHistory[chatHistoryCount].question = qTrunc;
  chatHistory[chatHistoryCount].answer = aTrunc;
  chatHistory[chatHistoryCount].persona = normPersona;
  chatHistoryCount++;
  int storedCount = chatHistoryCount;
  lastChatTime = millis();
  unlockChatHistory();
  Serial.printf("[CONVO] Stored turn %d/%d in PSRAM (persona=%s, Free heap: %u)\n",
                storedCount, limit, normPersona.c_str(),
                (unsigned)ESP.getFreeHeap());
}

int snapshotRecentChatHistory(ChatTurnSnapshot *out, int maxTurns,
                              size_t maxTotalChars,
                              const String &activePersona) {
  if (!out || maxTurns <= 0)
    return 0;
  if (!lockChatHistory())
    return 0;
  int rev[MAX_CHAT_HISTORY];
  int count = 0;
  size_t totalChars = 0;
  for (int i = chatHistoryCount - 1; i >= 0 && count < maxTurns; i--) {
    if (chatHistory[i].persona.length() > 0 &&
        chatHistory[i].persona != activePersona) {
      continue;
    }
    size_t turnLen =
        chatHistory[i].question.length() + chatHistory[i].answer.length();
    if (count > 0 && totalChars + turnLen > maxTotalChars)
      break;
    rev[count++] = i;
    totalChars += turnLen;
  }
  for (int k = 0; k < count; k++) {
    int idx = rev[count - 1 - k];
    out[k].question = chatHistory[idx].question.toString();
    out[k].answer = chatHistory[idx].answer.toString();
    out[k].persona = chatHistory[idx].persona.toString();
  }
  unlockChatHistory();
  return count;
}
