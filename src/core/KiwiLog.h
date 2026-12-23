#pragma once
#include "config/CoreConfig.h"
#include <Arduino.h>
#include <stdint.h>

// Central structured logger for Kiwi (English labels, ANSI colors, mutex-safe).
// Respects KIWI_DISABLE_SERIAL_LOGS=1 (compiles out completely).

void kiwiLogInit();
void kiwiLogSetDebug(bool enabled, bool persist = true);
bool kiwiLogIsDebug();
void kiwiLogSetColor(bool enabled, bool persist = true);
bool kiwiLogIsColor();

// Handles serial commands: "log debug", "log normal", "log color on/off", "log status".
// Returns true if the command was consumed.
bool kiwiLogProcessSerialCommand(const String &cmd);

// Core formatted line emitter (never called from ISR).
void kiwiLogPrint(LogLevel level, const char *icon, const char *stage,
                  const char *msgColor, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));

// Rate-limited low-heap warning (max 1 line per 60s, counts suppressed repeats).
void kiwiLogLowHeapWarn(uint32_t maxBlockBytes, uint32_t freeHeapBytes);

// Real telemetry slots shared across wake, LLM, and TTS (zero hardcoded 0s)
extern uint32_t gPerfWakeFirstFrameMs;
extern float gPerfWakeAvgProb;
extern const char *gPerfWakeModelName;
extern uint32_t gPerfSpeakFirstAudioMs;
extern uint32_t gPerfSpeakChunks;

// Structured NORMAL-mode turn/boot summary helpers (always English labels).
void kiwiLogBootHeader(const char *fwVersion);
void kiwiLogBootNet(const char *wifiStatus, const char *extraInfo);
void kiwiLogBootGreeting(const String &text);
void kiwiLogBootReady(const char *wakePhrase);

void kiwiLogWake(const char *modelName, float avgProb, uint32_t firstFrameMs,
                 uint32_t maxFrameGapMs);
void kiwiLogHeard(float recSec, float noiseFloor, float gate);
void kiwiLogYou(const String &transcript);
void kiwiLogThinking(const char *provider, uint32_t ttftMs, uint32_t totalMs,
                     size_t ansLen, const char *finishReason,
                     int continuations);
void kiwiLogSpeaking(uint32_t firstAudioMs, int chunks, uint32_t underruns,
                     uint32_t underrunMs);
void kiwiLogKiwi(const String &reply);
void kiwiLogTurnDone(uint32_t totalMs);

#if defined(KIWI_DISABLE_SERIAL_LOGS) && KIWI_DISABLE_SERIAL_LOGS
#define KLOG_INFO(stage, fmt, ...) ((void)0)
#define KLOG_OK(stage, fmt, ...) ((void)0)
#define KLOG_WARN(stage, fmt, ...) ((void)0)
#define KLOG_ERROR(stage, fmt, ...) ((void)0)
#define KLOG_DEBUG(fmt, ...) ((void)0)
#else
#define KLOG_INFO(stage, fmt, ...)                                             \
  kiwiLogPrint(LOG_LEVEL_INFO, "ℹ️", stage, "", fmt, ##__VA_ARGS__)
#define KLOG_OK(stage, fmt, ...)                                               \
  kiwiLogPrint(LOG_LEVEL_INFO, "✅", stage, "\x1b[32m", fmt, ##__VA_ARGS__)
#define KLOG_WARN(stage, fmt, ...)                                             \
  kiwiLogPrint(LOG_LEVEL_WARN, "⚠️", stage, "\x1b[33m", fmt, ##__VA_ARGS__)
#define KLOG_ERROR(stage, fmt, ...)                                            \
  kiwiLogPrint(LOG_LEVEL_ERROR, "❌", stage, "\x1b[31m", fmt, ##__VA_ARGS__)
#define KLOG_DEBUG(fmt, ...)                                                   \
  do {                                                                         \
    if (currentLogLevel >= LOG_LEVEL_DEBUG) {                                  \
      kiwiLogPrint(LOG_LEVEL_DEBUG, "·", "DEBUG", "\x1b[90m", fmt,             \
                   ##__VA_ARGS__);                                             \
    }                                                                          \
  } while (0)
#endif
