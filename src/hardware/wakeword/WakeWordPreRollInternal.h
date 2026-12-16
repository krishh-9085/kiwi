#pragma once
#include <atomic>
#include <stddef.h>
#include <stdint.h>

extern std::atomic<bool> s_preWakeBridgeActive;
extern std::atomic<bool> s_bridgeInRead;
extern std::atomic<bool> s_sttMicYield;
extern std::atomic<bool> s_wwInRxRead;
extern std::atomic<uint32_t> s_bridgeStartAt;

bool ensurePreWakeMutex();
bool preWakeLock(uint32_t waitMs = 100);
void preWakeUnlock();
void preWakePushLocked(const int16_t *samples, size_t count);
