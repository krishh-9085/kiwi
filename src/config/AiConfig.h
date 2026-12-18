#pragma once
#include "config/CoreConfig.h"

// ============================================================
// AI STREAMING, BATCHING & DEFAULT ENDPOINTS
// ============================================================
#define UPLOAD_BATCH 1024
#define LLM_MAX_TOKENS 3072
#define TTS_MAX_CHARS 1200

#ifndef LLM_STREAM_TTS
#define LLM_STREAM_TTS 1
#endif
#ifndef STREAM_TTS_MIN_MAX_ALLOC
#define STREAM_TTS_MIN_MAX_ALLOC 16000
#endif

extern const char *DEFAULT_STT_URL;
extern const char *DEFAULT_STT_MODEL;
extern const char *DEFAULT_GROQ_STT_URL;
extern const char *DEFAULT_GROQ_STT_MODEL;

extern const char *DEFAULT_PROMPT;
extern const char *DEFAULT_LLM_URL;
extern const char *DEFAULT_LLM_MODEL;
extern const char *DEFAULT_GROQ_URL;
extern const char *DEFAULT_GROQ_MODEL;
extern const char *DEFAULT_OPENROUTER_URL;
extern const char *DEFAULT_OPENROUTER_MODEL;

extern const char *DEFAULT_TTS_URL;
extern const char *DEFAULT_TTS_MODEL;
extern const char *DEFAULT_TTS_VOICE;

extern const char *DEFAULT_FISH_TTS_URL;
extern const char *DEFAULT_FISH_TTS_MODEL;

extern const char *DEFAULT_GEMINI_TTS_URL;
extern const char *DEFAULT_GEMINI_TTS_MODEL;
extern const char *DEFAULT_GEMINI_TTS_VOICE;
extern const char *DEFAULT_OPENROUTER_TTS_URL;
extern const char *DEFAULT_OPENROUTER_TTS_MODEL;
extern const char *DEFAULT_OPENROUTER_TTS_VOICE;

// ============================================================
// STT, LLM, TTS & PERSONALITY CONFIGURATION
// ============================================================
extern String sttProvider;
extern String sttLang;
extern String sttEndpoint;
extern String sttKey;
extern String sttModel;
extern String groqSttEndpoint;
extern String groqSttKey;
extern String groqSttModel;
extern String sttFail;

extern int sttTrailingMs;
extern float sttNoiseK;
extern float sttRelK;
extern int sttMaxSilenceMs;

extern String systemPrompt;
extern String personalityMode;
extern String llmProvider;

String normalizePersonalityMode(const String &v);
const char *getPersonalityPrompt(const String &mode);
const char *getPersonalityLabel(const String &mode);
String getPersonalityStyleHint();
String getEffectiveSystemPrompt();

extern String llmEndpoint;
extern String llmModel;
extern String llmKey;
extern String groqEndpoint;
extern String groqModel;
extern String groqKey;
extern String openrouterEndpoint;
extern String openrouterModel;
extern String openrouterKey;

extern String ttsProvider;
extern String ttsEndpoint;
extern String ttsModel;
extern String ttsVoice;
extern String ttsKey;
extern String fishEndpoint;
extern String fishModel;
extern String fishVoice;
extern String fishKey;
extern String geminiTtsEndpoint;
extern String geminiTtsModel;
extern String geminiTtsVoice;
extern String geminiTtsKey;
extern String openrouterTtsEndpoint;
extern String openrouterTtsModel;
extern String openrouterTtsVoice;
bool isTtsKeyConfigured(bool strictActiveOnly = false);

extern String replyLang;
extern float ttsPace;
extern bool followUpOnQuestion;

// ============================================================
// LIVE AI INTERACTION & LATENCY TELEMETRY
// ============================================================
extern String lastTranscribedQuestion;
extern String lastLlmAnswer;
extern String robotStateDesc;
extern String webQueuedQuestion;
extern uint32_t lastLatRecMs;
extern uint32_t lastLatSttMs;
extern uint32_t lastLatLlmMs;
extern uint32_t lastLatTtsMs;
extern uint32_t lastLatTotalMs;
