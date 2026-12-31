#pragma once
#include <Arduino.h>
#include "core/CoreTypes.h"

enum TtsPlayResult : int {
  TTS_NONE = 0,
  TTS_COMPLETE = 1,
  TTS_PARTIAL = 2
};

void initTtsBuffers();
void initTtsTlsMutex();
void prewarmSelectedTtsTlsAsync();
void closeIdleTtsTls();
void closeTtsTlsIfLowHeap();
bool isSelectedTtsTlsWarm();
void prewarmFishTlsAsync();
void closeIdleFishTls();
void closeFishTlsIfLowHeap();
bool isFishTlsWarm();
void ttsMarkEndOfSpeech(uint32_t ms);
void clearDeadTtsModels();
void clearTtsProviderCooldowns();
bool speakText(const String &text, bool alreadyCleaned = false,
               size_t *outSpokenOffset = nullptr);
int ttsSarvam(const String &text);
int ttsGnani(const String &text);
int ttsGnaniRealtime(const String &text);
void gnaniRtPrewarmAsync();
void gnaniRtPrewarmOnWakeAsync();
bool gnaniRtIsWarm();
bool gnaniRtIsPrewarmInFlight();
void gnaniRtCloseIdle();
void gnaniRtCloseIfLowHeap();
void gnaniRtClearCooldown();
bool gnaniRtIsHealthy();
String gnaniTagPreview(const String &rawTagToken);
int ttsAzure(const String &text);
String azureBuildHost(const String &region);
String azureBuildEndpointUrl(const String &region);
bool azureIsValidVoice(const String &voice);
int ttsFishAudio(const String &text, uint32_t maxPlayMs = 0,
                 Emotion playEmotion = EMOTION_SPEAKING);
int ttsGemini(const String &text);
int ttsOpenRouter(const String &text);

bool ttsIsAsyncActive();

// Overlapped PSRAM turn streaming (keeps audio ring open across streamed sentences)
void ttsTurnStreamBegin();
void ttsTurnStreamEnd();
bool ttsIsTurnStreamOpen();
uint32_t ttsTurnBufferedMs();
void ttsQueueTurnEmotion(Emotion emo);

struct TtsTimelineCue {
  float progress01;
  Emotion emo;
};
void ttsSetPendingTimelineCues(const TtsTimelineCue *cues, int count);

// API-layer TTS prosody hook (rate 0.90..1.15, pitch +/- semitones; no-op on unsupported providers)
struct TtsProsody {
  float rateScale = 1.0f;
  float pitchSemitones = 0.0f;
};
TtsProsody ttsComputeProsodyForMood(Emotion e, float valence, float arousal);
TtsProsody ttsGetCurrentProsody();
