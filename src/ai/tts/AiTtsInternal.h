#pragma once
#include "ai/tts/AiTtsService.h"
#include "core/CoreTypes.h"
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stddef.h>
#include <stdint.h>

extern int16_t *ttsPrebuf;
extern uint8_t *ttsRbuf;
extern size_t ttsPrebufMax;
extern size_t ttsRbufMax;

extern std::atomic<bool> s_turnStreamMode;
extern std::atomic<size_t> s_ringTotalPushed;

extern portMUX_TYPE s_emoMux;
extern TtsTimelineCue s_pendingTimeline[8];
extern int s_pendingTimelineCount;

// TTS chunking limits (UTF-8 codepoints + hard byte safety ceiling)
static constexpr int KIWI_TTS_CHUNK_MAX_CHARS = 110;
static constexpr int KIWI_TTS_CHUNK_FIRST_MAX_CHARS = 64;
static constexpr int KIWI_TTS_CHUNK_MAX_BYTES = 448;

void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo);
bool ttsRingPushSample(int16_t s);
size_t ttsRingPushBlock(const int16_t *samples, size_t count,
                        uint32_t *outBlockedMs = nullptr);
void ttsRingResetChunkDropped();
uint32_t ttsRingTakeChunkDropped();
uint32_t ttsRingGetTotalDropped();
void ttsMarkFetchStart();
uint32_t ttsGetLastFetchMs();
void ttsAddDroppedBytes(uint32_t n);
uint32_t ttsGetDroppedBytes();
void ttsRecordRemainderRetry();
uint32_t ttsGetRemainderRetries();
void ttsSetCancelOnly(bool on);
bool ttsIsCancelOnly();
bool ttsIsAsyncPlayerAlive();
bool gnaniGateAcquire(const char *holder, uint32_t maxWaitMs = 15000UL);
void gnaniGateRelease(const char *holder);
void ttsProducerEnter();
void ttsProducerExit();
int ttsGetActiveSpeakProducers();
bool ttsTakeTurnFirstChunkFlag();
void ttsMarkQuestionStartedAt(uint32_t startedAt);
bool ttsIsFetchWorkerActive();
void ttsAsyncSetLongMode(bool longMode);
bool ttsAsyncBeginSession();
void ttsAsyncWaitPrefetchWindow();
void ttsAsyncEndSession();
String mapFishTagsToGnani(const String &text);
bool ttsAzureIsHealthy();
void ttsAzureMarkFailure();
void ttsAzureMarkCooldown(int httpStatus, uint32_t customCooldownMs);
void ttsAzureNoteFirstSample();
int ttsAzureStreamPost(const String &url, const String &ssml,
                       const String &apiKey, uint32_t reqStartMs,
                       int *outHttpStatus, bool *outQuotaError,
                       size_t *outBytesTotal, uint32_t *outFirstAudioMs,
                       uint32_t *outBlockedMs, uint32_t *outConnectMs,
                       bool *outReused);
