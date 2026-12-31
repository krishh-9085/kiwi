#pragma once
#include "config/CoreConfig.h"

// ============================================================
// AI STREAMING, BATCHING & DEFAULT ENDPOINTS
// ============================================================
#define UPLOAD_BATCH 512
#define LLM_MAX_TOKENS 3072
#define LLM_MAX_TOKENS_LONG 8192
#define TTS_MAX_CHARS 1200

#ifndef KIWI_VOICE_MIN_MAXBLK
#define KIWI_VOICE_MIN_MAXBLK 12000UL    // voice path heap floor
#endif
#ifndef KIWI_KEEP_WARM_MIN_FREE
#define KIWI_KEEP_WARM_MIN_FREE 20000UL  // keep-warm free-heap floor
#endif
#ifndef KIWI_BG_FETCH_MIN_MAXBLK
#define KIWI_BG_FETCH_MIN_MAXBLK 14000UL // background fetch only, unchanged value
#endif
#ifndef KIWI_BG_FETCH_PSRAM_MIN_FREE
#define KIWI_BG_FETCH_PSRAM_MIN_FREE 16000UL // idle PSRAM-backed weather/AQI free-heap floor
#endif
#ifndef KIWI_BG_FETCH_PSRAM_MIN_MAXBLK
#define KIWI_BG_FETCH_PSRAM_MIN_MAXBLK 7000UL // idle PSRAM-backed weather/AQI maxblk floor
#endif
#ifndef KIWI_BG_FETCH_MIN_PSRAM_FREE
#define KIWI_BG_FETCH_MIN_PSRAM_FREE 65536UL
#endif
#ifndef KIWI_TTS_FIRST_CHUNK_CHARS
#define KIWI_TTS_FIRST_CHUNK_CHARS 100
#endif
#ifndef KIWI_TTS_CHUNK_CHARS
#define KIWI_TTS_CHUNK_CHARS 150
#endif
#ifndef KIWI_TLS_REUSE_WINDOW_MS
#define KIWI_TLS_REUSE_WINDOW_MS 45000UL
#endif
#ifndef KIWI_GNANI_TLS_IDLE_REFRESH_MS
#define KIWI_GNANI_TLS_IDLE_REFRESH_MS 15000UL
#endif
#ifndef KIWI_GNANI_PREWARM_FRESH_MS
#define KIWI_GNANI_PREWARM_FRESH_MS 2500UL
#endif

#ifndef LLM_STREAM_TTS
#define LLM_STREAM_TTS 1
#endif
#ifndef STREAM_TTS_MIN_MAX_ALLOC
#define STREAM_TTS_MIN_MAX_ALLOC KIWI_VOICE_MIN_MAXBLK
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
const String &getEffectiveSystemPrompt();

extern String llmEndpoint;
extern String llmModel;
extern String llmKey;
extern String groqEndpoint;
extern String groqModel;
extern String groqKey;
extern String openrouterEndpoint;
extern String openrouterModel;
extern String openrouterKey;
extern bool gnaniThinking;

extern String ttsProvider;
extern String ttsEndpoint;
extern String ttsModel;
extern String ttsVoice;
extern String ttsKey;
extern String fishEndpoint;
extern String fishModel;
extern String fishVoice;
extern String fishKey;
extern String gnaniApiKey;
extern String gnaniVoice;
extern String azureApiKey;
extern String azureRegion;
extern String azureVoice;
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
bool enqueueWebQuestion(const String &q);
bool dequeueWebQuestion(String &out);
extern uint32_t lastLatRecMs;
extern uint32_t lastLatSttMs;
extern uint32_t lastLatLlmMs;
extern uint32_t lastLatTtsMs;
extern uint32_t lastLatTotalMs;
