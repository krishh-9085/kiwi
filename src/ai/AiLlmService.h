#pragma once
#include <Arduino.h>
#include <functional>

typedef std::function<void(const String &sentence, bool isFinal)> SentenceCallback;

String askGemini(const String &prompt, SentenceCallback onSentence = nullptr, bool includeHistory = true);
String askGroq(const String &prompt, SentenceCallback onSentence = nullptr, bool includeHistory = true);
String askLLM(const String &prompt, SentenceCallback onSentence = nullptr,
              bool saveChatHistory = true, bool executeActions = true);
