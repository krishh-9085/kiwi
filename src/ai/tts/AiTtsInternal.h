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

static constexpr size_t kMaxReplaySamples = 160000;
extern int16_t *s_replayPcm;
extern std::atomic<size_t> s_replayWrite;
extern std::atomic<bool> s_replayCapturing;

extern std::atomic<bool> s_turnStreamMode;
extern std::atomic<size_t> s_ringTotalPushed;

extern portMUX_TYPE s_emoMux;
extern TtsTimelineCue s_pendingTimeline[8];
extern int s_pendingTimelineCount;

void ttsQueueTurnEmotionAt(size_t atSample, Emotion emo);
void ttsRingPushSample(int16_t s);
bool ttsAsyncBeginSession();
void ttsAsyncWaitPrefetchWindow();
void ttsAsyncEndSession();
