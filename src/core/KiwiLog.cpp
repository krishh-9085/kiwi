#include "core/KiwiLog.h"
#include <Preferences.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static std::atomic<bool> s_colorEnabled{true};
static SemaphoreHandle_t s_logMutex = nullptr;
static portMUX_TYPE s_logInitMux = portMUX_INITIALIZER_UNLOCKED;

static std::atomic<uint32_t> s_logDropCount{0};
static uint32_t s_lastHeapWarnAt = 0;
static uint32_t s_suppressedHeapWarns = 0;

static constexpr const char *kReset = "\x1b[0m";
static constexpr const char *kGrey = "\x1b[90m";
static constexpr const char *kCyan = "\x1b[36m";
static constexpr const char *kBoldWhite = "\x1b[1;37m";
static constexpr const char *kLightGreen = "\x1b[92m";
static constexpr const char *kGreen = "\x1b[32m";
static constexpr const char *kYellow = "\x1b[33m";
static constexpr const char *kRed = "\x1b[31m";

static SemaphoreHandle_t getLogMutex() {
  if (!s_logMutex) {
    SemaphoreHandle_t created = xSemaphoreCreateMutex();
    if (!created)
      return nullptr;
    bool adopted = false;
    portENTER_CRITICAL(&s_logInitMux);
    if (!s_logMutex) {
      s_logMutex = created;
      adopted = true;
    }
    portEXIT_CRITICAL(&s_logInitMux);
    if (!adopted) {
      vSemaphoreDelete(created);
    }
  }
  return s_logMutex;
}

static void formatTimestamp(char *out, size_t outSize) {
  time_t nowEp = time(nullptr);
  if (nowEp > 1700000000L) {
    struct tm ti;
    localtime_r(&nowEp, &ti);
    snprintf(out, outSize, "%02d:%02d:%02d", ti.tm_hour, ti.tm_min, ti.tm_sec);
  } else {
    uint32_t sec = millis() / 1000UL;
    snprintf(out, outSize, "%02lu:%02lu", (unsigned long)(sec / 60UL),
             (unsigned long)(sec % 60UL));
  }
}

void kiwiLogInit() {
  getLogMutex();
  Preferences p;
  if (p.begin("myrobot", true)) {
    bool dbg = p.getBool("log_debug", false);
    bool col = p.getBool("log_color", true);
    p.end();
    currentLogLevel = dbg ? LOG_LEVEL_DEBUG : LOG_LEVEL_INFO;
    s_colorEnabled.store(col, std::memory_order_relaxed);
  } else {
    currentLogLevel = LOG_LEVEL_INFO;
    s_colorEnabled.store(true, std::memory_order_relaxed);
  }
}

void kiwiLogSetDebug(bool enabled, bool persist) {
  currentLogLevel = enabled ? LOG_LEVEL_DEBUG : LOG_LEVEL_INFO;
  if (persist) {
    Preferences p;
    if (p.begin("myrobot", false)) {
      p.putBool("log_debug", enabled);
      p.end();
    }
  }
  kiwiLogPrint(LOG_LEVEL_INFO, "🛠️", "Log", kCyan, "level=%s",
               enabled ? "DEBUG" : "NORMAL");
}

bool kiwiLogIsDebug() { return currentLogLevel >= LOG_LEVEL_DEBUG; }

void kiwiLogSetColor(bool enabled, bool persist) {
  s_colorEnabled.store(enabled, std::memory_order_relaxed);
  if (persist) {
    Preferences p;
    if (p.begin("myrobot", false)) {
      p.putBool("log_color", enabled);
      p.end();
    }
  }
  kiwiLogPrint(LOG_LEVEL_INFO, "🎨", "Log", kCyan, "color=%s",
               enabled ? "on" : "off");
}

bool kiwiLogIsColor() { return s_colorEnabled.load(std::memory_order_relaxed); }

bool kiwiLogProcessSerialCommand(const String &cmdIn) {
  String c = cmdIn;
  c.trim();
  c.toLowerCase();
  if (c == "log debug") {
    kiwiLogSetDebug(true, true);
    return true;
  }
  if (c == "log normal" || c == "log info") {
    kiwiLogSetDebug(false, true);
    return true;
  }
  if (c == "log color on") {
    kiwiLogSetColor(true, true);
    return true;
  }
  if (c == "log color off") {
    kiwiLogSetColor(false, true);
    return true;
  }
  if (c == "log status") {
    kiwiLogPrint(LOG_LEVEL_INFO, "ℹ️", "Log", kCyan,
                 "level=%s color=%s", kiwiLogIsDebug() ? "DEBUG" : "NORMAL",
                 kiwiLogIsColor() ? "on" : "off");
    return true;
  }
  return false;
}

void kiwiLogPrint(LogLevel level, const char *icon, const char *stage,
                  const char *msgColor, const char *fmt, ...) {
#if defined(KIWI_DISABLE_SERIAL_LOGS) && KIWI_DISABLE_SERIAL_LOGS
  (void)level;
  (void)icon;
  (void)stage;
  (void)msgColor;
  (void)fmt;
  return;
#else
  if (xPortInIsrContext())
    return;
  if (!serialLogsEnabled.load(std::memory_order_relaxed))
    return;
  if (level == LOG_LEVEL_DEBUG && currentLogLevel < LOG_LEVEL_DEBUG)
    return;

  char msgBuf[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(msgBuf, sizeof(msgBuf), fmt, args);
  va_end(args);

  char ts[12];
  formatTimestamp(ts, sizeof(ts));
  const bool useColor = s_colorEnabled.load(std::memory_order_relaxed);
  const char *stageCol = kCyan;
  if (level == LOG_LEVEL_WARN)
    stageCol = kYellow;
  else if (level == LOG_LEVEL_ERROR)
    stageCol = kRed;

  char lineBuf[384];
  if (useColor) {
    snprintf(lineBuf, sizeof(lineBuf),
             "%s%s%s  %s  %s%-11s%s %s%s%s\n", kGrey, ts, kReset,
             icon ? icon : "·", stageCol, stage ? stage : "", kReset,
             (msgColor && msgColor[0]) ? msgColor : "", msgBuf, kReset);
  } else {
    snprintf(lineBuf, sizeof(lineBuf), "%s  %s  %-11s %s\n", ts,
             icon ? icon : "·", stage ? stage : "", msgBuf);
  }

  SemaphoreHandle_t mux = getLogMutex();
  if (mux && xSemaphoreTake(mux, pdMS_TO_TICKS(5)) == pdTRUE) {
    Serial.print(lineBuf);
    xSemaphoreGive(mux);
  } else {
    s_logDropCount.fetch_add(1, std::memory_order_relaxed);
  }
#endif
}

void kiwiLogLowHeapWarn(uint32_t maxBlockBytes, uint32_t freeHeapBytes) {
  uint32_t now = millis();
  if (s_lastHeapWarnAt != 0 && (uint32_t)(now - s_lastHeapWarnAt) < 60000UL) {
    s_suppressedHeapWarns++;
    return;
  }
  uint32_t rep = s_suppressedHeapWarns;
  s_suppressedHeapWarns = 0;
  s_lastHeapWarnAt = now;
  if (rep > 0) {
    kiwiLogPrint(LOG_LEVEL_WARN, "⚠️", "WARN", kYellow,
                 "low heap · max block %luKB (free %luKB) · x%lu in 1m",
                 (unsigned long)(maxBlockBytes / 1024UL),
                 (unsigned long)(freeHeapBytes / 1024UL),
                 (unsigned long)(rep + 1));
  } else {
    kiwiLogPrint(LOG_LEVEL_WARN, "⚠️", "WARN", kYellow,
                 "low heap · max block %luKB (free %luKB)",
                 (unsigned long)(maxBlockBytes / 1024UL),
                 (unsigned long)(freeHeapBytes / 1024UL));
  }
}

static void flattenPreview(const String &src, char *out, size_t outCap,
                           size_t maxChars, bool &truncated) {
  size_t n = src.length();
  truncated = false;
  size_t w = 0;
  bool lastSpace = false;
  for (size_t i = 0; i < n && w + 1 < outCap; i++) {
    char c = src[i];
    if (c == '\r' || c == '\n' || c == '\t')
      c = ' ';
    if (c == ' ') {
      if (lastSpace || w == 0)
        continue;
      lastSpace = true;
    } else {
      lastSpace = false;
    }
    if (w >= maxChars) {
      // Avoid cutting inside UTF-8 continuation bytes
      while (w > 0 && (((uint8_t)out[w - 1] & 0xC0) == 0x80))
        w--;
      if (w > 0 && (((uint8_t)out[w - 1] & 0x80) != 0) &&
          (((uint8_t)out[w - 1] & 0xC0) != 0x80)) {
        // leave safe boundary
      }
      truncated = true;
      break;
    }
    out[w++] = c;
  }
  while (w > 0 && out[w - 1] == ' ')
    w--;
  out[w] = '\0';
}

void kiwiLogBootHeader(const char *fwVersion) {
  uint32_t heapKb = ESP.getFreeHeap() / 1024UL;
  uint32_t psramKb = psramFound() ? (ESP.getFreePsram() / 1024UL) : 0;
  kiwiLogPrint(LOG_LEVEL_INFO, "🥝", "Kiwi boot", kCyan,
               "%s · heap %luKB · PSRAM %luKB · log %s", fwVersion ? fwVersion : "v2",
               (unsigned long)heapKb, (unsigned long)psramKb,
               kiwiLogIsDebug() ? "DEBUG" : "NORMAL");
}

void kiwiLogBootNet(const char *wifiStatus, const char *extraInfo) {
  if (extraInfo && extraInfo[0]) {
    kiwiLogPrint(LOG_LEVEL_INFO, "📶", "WiFi", "", "%s · %s",
                 wifiStatus ? wifiStatus : "disconnected", extraInfo);
  } else {
    kiwiLogPrint(LOG_LEVEL_INFO, "📶", "WiFi", "", "%s",
                 wifiStatus ? wifiStatus : "disconnected");
  }
}

void kiwiLogBootGreeting(const String &text) {
  char prev[180];
  bool trunc = false;
  flattenPreview(text, prev, sizeof(prev), 140, trunc);
  kiwiLogPrint(LOG_LEVEL_INFO, "👋", "Greeting", kLightGreen, "\"%s%s\"", prev,
               trunc ? "..." : "");
}

void kiwiLogBootReady(const char *wakePhrase) {
  kiwiLogPrint(LOG_LEVEL_INFO, "✅", "Ready", kGreen,
               "listening for \"%s\"", wakePhrase ? wakePhrase : "Hey Kiwi");
}

uint32_t gPerfWakeFirstFrameMs = 0;
float gPerfWakeAvgProb = 0.0f;
const char *gPerfWakeModelName = "Hey Kiwi";
uint32_t gPerfSpeakFirstAudioMs = 0;
uint32_t gPerfSpeakChunks = 0;

void kiwiLogWake(const char *modelName, float avgProb, uint32_t firstFrameMs,
                 uint32_t maxFrameGapMs) {
  char extra[80] = "";
  size_t pos = 0;
  if (firstFrameMs > 0) {
    pos += (size_t)snprintf(extra + pos, sizeof(extra) - pos,
                            " · face %lums", (unsigned long)firstFrameMs);
  }
  if (maxFrameGapMs > 0) {
    pos += (size_t)snprintf(extra + pos, sizeof(extra) - pos,
                            " · frame gap %lums", (unsigned long)maxFrameGapMs);
  }
  kiwiLogPrint(LOG_LEVEL_INFO, "🎙", "Wake", kCyan,
               "\"%s\" avg %.3f%s",
               modelName ? modelName : "Hey Kiwi", (double)avgProb, extra);
}

void kiwiLogHeard(float recSec, float noiseFloor, float gate) {
  kiwiLogPrint(LOG_LEVEL_INFO, "👂", "Heard", "",
               "%.1fs · noise %.0f · gate %.0f", (double)recSec,
               (double)noiseFloor, (double)gate);
}

void kiwiLogYou(const String &transcript) {
  char prev[200];
  bool trunc = false;
  flattenPreview(transcript, prev, sizeof(prev), 150, trunc);
  kiwiLogPrint(LOG_LEVEL_INFO, "💬", "You", kBoldWhite, "\"%s%s\"", prev,
               trunc ? "..." : "");
}

void kiwiLogThinking(const char *provider, uint32_t ttftMs, uint32_t totalMs,
                     size_t ansLen, const char *finishReason,
                     int continuations) {
  char ttftPart[32] = "";
  if (ttftMs > 0) {
    snprintf(ttftPart, sizeof(ttftPart), " ttft %lums ·", (unsigned long)ttftMs);
  } else {
    snprintf(ttftPart, sizeof(ttftPart), " ");
  }
  if (continuations > 0) {
    kiwiLogPrint(LOG_LEVEL_INFO, "🧠", "Thinking", "",
                 "%s%s total %.1fs · %u chars · finish=%s · cont=%d",
                 provider ? provider : "LLM", ttftPart,
                 (double)totalMs / 1000.0, (unsigned)ansLen,
                 finishReason ? finishReason : "stop", continuations);
  } else {
    kiwiLogPrint(LOG_LEVEL_INFO, "🧠", "Thinking", "",
                 "%s%s total %.1fs · %u chars · finish=%s",
                 provider ? provider : "LLM", ttftPart,
                 (double)totalMs / 1000.0, (unsigned)ansLen,
                 finishReason ? finishReason : "stop");
  }
}

void kiwiLogSpeaking(uint32_t firstAudioMs, int chunks, uint32_t underruns,
                     uint32_t underrunMs) {
  char parts[128] = "";
  size_t pos = 0;
  if (firstAudioMs > 0) {
    pos += (size_t)snprintf(parts + pos, sizeof(parts) - pos,
                            "first audio in %.1fs",
                            (double)firstAudioMs / 1000.0);
  }
  if (chunks > 0) {
    pos += (size_t)snprintf(parts + pos, sizeof(parts) - pos,
                            "%s%d chunk%s", pos > 0 ? " · " : "", chunks,
                            chunks == 1 ? "" : "s");
  }
  if (underruns > 0) {
    snprintf(parts + pos, sizeof(parts) - pos,
             "%sunderrun %lu (%lums)", pos > 0 ? " · " : "",
             (unsigned long)underruns, (unsigned long)underrunMs);
  } else {
    snprintf(parts + pos, sizeof(parts) - pos,
             "%sunderrun 0", pos > 0 ? " · " : "");
  }
  kiwiLogPrint(LOG_LEVEL_INFO, "🔊", "Speaking", "", "%s", parts);
}

void kiwiLogKiwi(const String &reply) {
  char prev[220];
  bool trunc = false;
  flattenPreview(reply, prev, sizeof(prev), 170, trunc);
  if (trunc) {
    size_t extra = (reply.length() > 170) ? (reply.length() - 170) : 0;
    kiwiLogPrint(LOG_LEVEL_INFO, "🤖", "Kiwi", kLightGreen,
                 "\"%s...\" (+%u chars)", prev, (unsigned)extra);
  } else {
    kiwiLogPrint(LOG_LEVEL_INFO, "🤖", "Kiwi", kLightGreen, "\"%s\"", prev);
  }
}

void kiwiLogTurnDone(uint32_t totalMs) {
  uint32_t heapKb = ESP.getFreeHeap() / 1024UL;
  uint32_t psramKb = psramFound() ? (ESP.getFreePsram() / 1024UL) : 0;
  kiwiLogPrint(LOG_LEVEL_INFO, "✅", "Turn done", kGreen,
               "total %.1fs · heap %luKB · PSRAM %luKB",
               (double)totalMs / 1000.0, (unsigned long)heapKb,
               (unsigned long)psramKb);
}
