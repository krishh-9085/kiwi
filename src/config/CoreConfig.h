#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>

// ============================================================
// FIRMWARE VERSION & BOOT DIAGNOSTICS
// ============================================================
#define FIRMWARE_VERSION "v2.0"
extern const char *FIRMWARE_VER;

#ifndef BOOT_SERIAL_WAIT_MS
#define BOOT_SERIAL_WAIT_MS 0 // set to 2000 when debugging over USB
#endif

#ifndef BOOT_TIMING_LOG
#define BOOT_TIMING_LOG 0
#endif

#if BOOT_TIMING_LOG
extern uint32_t bootSetupEnterAt;
#endif

// ============================================================
// TIME & NTP CONFIGURATION
// ============================================================
#define TZ_OFFSET_SEC (5 * 3600 + 30 * 60) // IST (UTC +5:30)
#define TZ_DST_SEC 0
extern const char *NTP_SERVER_1;
extern const char *NTP_SERVER_2;
extern int tzOffsetMin; // NVS: tz_min (minutes from UTC, default 330)

// ============================================================
// CORE SYSTEM STATE FLAGS
// ============================================================
extern std::atomic<bool> bootCompleted;
extern std::atomic<bool> uiTaskRunning;
extern std::atomic<bool> showClockScreen;
extern std::atomic<bool> timeSynced;
extern std::atomic<bool> timeApproxFromRtc;
extern std::atomic<bool> ntpNeedsRefresh;
extern uint32_t lastNtpTryAt;

extern std::atomic<bool> startRecording;
extern std::atomic<bool> busyProcessing;
extern std::atomic<bool> cancelRequest;
extern std::atomic<uint32_t> lastProgressAt;
extern String bootResetReason;

// ============================================================
// LOGGING & RELEASE SERIAL SUPPRESSION
// ============================================================
enum LogLevel {
  LOG_LEVEL_ERROR = 0,
  LOG_LEVEL_WARN = 1,
  LOG_LEVEL_INFO = 2,
  LOG_LEVEL_DEBUG = 3
};
extern LogLevel currentLogLevel;
extern std::atomic<bool> serialLogsEnabled;
#define addTerminalLog(msg) ((void)0)

#if defined(KIWI_DISABLE_SERIAL_LOGS) && KIWI_DISABLE_SERIAL_LOGS
// Suppresses Serial.print/println/printf in release builds while keeping
// Serial.begin/available/read/flush working for USB CDC and command input.
inline decltype(Serial) &_kiwiRawSerialRef() { return Serial; }
struct KiwiNullSerial : public Print {
  decltype(Serial) &_raw;
  KiwiNullSerial(decltype(Serial) &raw) : _raw(raw) {}
  inline void begin(unsigned long baud = 115200) { _raw.begin(baud); }
  inline int available() { return _raw.available(); }
  inline int read() { return _raw.read(); }
  inline void flush() { _raw.flush(); }
  size_t write(uint8_t) override { return 1; }
  size_t write(const uint8_t *, size_t size) override { return size; }
  template <typename... Args> inline size_t print(Args &&...) { return 0; }
  template <typename... Args> inline size_t println(Args &&...) { return 0; }
  template <typename... Args> inline size_t printf(const char *, Args &&...) {
    return 0;
  }
  inline explicit operator bool() { return static_cast<bool>(_raw); }
};
extern KiwiNullSerial kiwiNullSerial;
#undef Serial
#define Serial kiwiNullSerial
#endif
