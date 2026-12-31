#pragma once
#include <Arduino.h>
#include <functional>

typedef std::function<void(const String &sentence, bool isFinal)> SentenceCallback;

void initLlmService();
bool isLlmLongMode();
bool isLlmStoryMode();
bool isLlmStoredMode();
String askLLM(const String &prompt, SentenceCallback onSentence = nullptr,
              bool saveChatHistory = true, bool executeActions = true,
              bool allowFailover = true);
String getLastLlmError();
void prewarmGeminiTlsAsync();
void prewarmSelectedLlmOnWakeAsync();
void prewarmVoiceTlsSequentialAsync();
bool closeIdleGeminiTls();
void resetGeminiTlsCloseLatch();
bool isLlmStreamActive();
bool isGeminiTlsWarm();
bool isGeminiPrewarmInFlight();
void clearDeadLlmModels();
void releaseLlmTurnBuffers();
void invalidateLlmPromptCache();
bool isGnaniTtsSelected();
const char *getGnaniScriptRule();
