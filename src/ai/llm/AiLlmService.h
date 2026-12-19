#pragma once
#include <Arduino.h>
#include <functional>

typedef std::function<void(const String &sentence, bool isFinal)> SentenceCallback;

void initLlmService();
String askLLM(const String &prompt, SentenceCallback onSentence = nullptr,
              bool saveChatHistory = true, bool executeActions = true,
              bool allowFailover = true);
String getLastLlmError();
void prewarmGeminiTlsAsync();
void clearDeadLlmModels();
