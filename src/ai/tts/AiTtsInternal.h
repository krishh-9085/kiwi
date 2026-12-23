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

void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo);
bool ttsRingPushSample(int16_t s);
void ttsRingResetChunkDropped();
uint32_t ttsRingTakeChunkDropped();
uint32_t ttsRingGetTotalDropped();
void ttsProducerEnter();
void ttsProducerExit();
int ttsGetActiveSpeakProducers();
bool ttsTakeTurnFirstChunkFlag();
void ttsMarkQuestionStartedAt(uint32_t startedAt);
bool ttsIsFetchWorkerActive();
bool ttsAsyncBeginSession();
void ttsAsyncWaitPrefetchWindow();
void ttsAsyncEndSession();
