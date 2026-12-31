#include "integrations/AqiService.h"
#include "core/NvsHelpers.h"
#include <time.h>
#include "power/PowerManager.h"
#include "ai/shared/AiTransport.h"
#include "ai/tts/AiTtsService.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/state/HungerEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/AiConfig.h"
#include "config/BehaviorConfig.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/emotions/FaceExpressions.h"
#include "integrations/WeatherService.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>
#include <stdlib.h>
#include <time.h>

extern std::atomic<bool> startRecording;
extern std::atomic<bool> busyProcessing;
extern std::atomic<bool> inCircadianSleep;
extern std::atomic<bool> manualSleep;
extern std::atomic<bool> bannerActive;
extern std::atomic<bool> showClockScreen;
extern std::atomic<bool> showWeatherScreen;
extern std::atomic<uint32_t> weatherScreenUntil;
extern std::atomic<bool> otaInProgress;
extern std::atomic<uint32_t> returnIdleAt;
extern bool aqiAlertsEnabled;

static constexpr size_t kMaxAqiPayloadBytes = 6144;
static constexpr size_t kAqiTaskStackBytes = 8192;
static constexpr uint32_t kAqiMaxAgeMs = 2UL * 3600000UL;        // 2 hours
static constexpr int64_t kAqiMaxAgeSec = 2LL * 3600LL;
static std::atomic<int64_t> s_aqiEpoch{0};
static std::atomic<bool> s_aqiNvsValid{false};
static constexpr uint32_t kAqiPendingExpireMs = 2UL * 3600000UL; // 2 hours
static constexpr size_t kAqiMinTlsHeapBytes = 32000;
static constexpr uint32_t kAqiLowHeapBackoffMs = 60UL * 1000UL;
static constexpr uint32_t kAqiLowHeapScreenBackoffMs = 30UL * 1000UL;
static constexpr int kAqiMaxHourlyPts = 64;
static constexpr int kAqiMinValidHours = 16;

static std::atomic<bool> s_aqiFetchRunning{false};
static std::atomic<bool> s_aqiFetchError{false};
static std::atomic<uint8_t> s_aqiFailures{0};
static std::atomic<uint32_t> s_aqiNextRetryAt{0};

static std::atomic<int> s_aqiValue{-1};
static std::atomic<float> s_pm25{NAN};
static std::atomic<float> s_pm10{NAN};
static std::atomic<float> s_pm25Now{NAN};
static std::atomic<uint32_t> s_lastAqiFetchAt{0};

// Category-cross alert tracking
static std::atomic<uint8_t> s_lastAnnouncedBand{AQI_BAND_UNKNOWN};
static std::atomic<bool> s_pendingAlert{false};
static std::atomic<uint32_t> s_pendingAlertSince{0};
static std::atomic<int> s_pendingAlertAqi{-1};

// Temporary LED override save/restore state
static std::atomic<bool> s_ledFlashActive{false};
static std::atomic<uint32_t> s_ledFlashUntil{0};
static bool s_savedLedOverride = false;
static uint8_t s_savedLedR = 0;
static uint8_t s_savedLedG = 0;
static uint8_t s_savedLedB = 0;

bool isAqiFetchRunning() { return s_aqiFetchRunning.load(); }
bool hasAqiFetchError() { return s_aqiFetchError.load(); }
int getAqiValue() { return s_aqiValue.load(); }
float getAqiPm25() { return s_pm25.load(); }
float getAqiPm10() { return s_pm10.load(); }
uint32_t getLastAqiFetchAt() { return s_lastAqiFetchAt.load(); }

static bool isAqiTimeSynced(time_t &outNow) {
  outNow = time(nullptr);
  return outNow >= 1700000000;
}

static void saveAqiCacheNvs(const String &lat, const String &lon, int64_t epoch,
                            int aqi, float pm25, float pm10, float pm25Now) {
  NvsTransaction tx("myrobot");
  if (!tx.isOpen())
    return;
  tx.syncU32("aqi_epoch", (epoch > 0) ? (uint32_t)epoch : 0U);
  tx.syncI32("aqi_val", aqi);
  if (isfinite(pm25)) tx.syncFloat("aqi_pm25", pm25);
  if (isfinite(pm10)) tx.syncFloat("aqi_pm10", pm10);
  if (isfinite(pm25Now)) tx.syncFloat("aqi_pm25now", pm25Now);
  tx.syncStr("env_lat", lat.c_str());
  tx.syncStr("env_lon", lon.c_str());
  tx.commit();
}

static void eraseAqiCacheNvs() {
  NvsTransaction tx("myrobot");
  if (!tx.isOpen())
    return;
  tx.eraseIfExists("aqi_epoch");
  tx.eraseIfExists("aqi_val");
  tx.eraseIfExists("aqi_pm25");
  tx.eraseIfExists("aqi_pm10");
  tx.eraseIfExists("aqi_pm25now");
  tx.commit();
}

static bool aqiReadFloat(nvs_handle_t h, const char *key, float &out) {
  float v = NAN;
  size_t sz = sizeof(v);
  if (nvs_get_blob(h, key, &v, &sz) == ESP_OK && sz == sizeof(float) &&
      isfinite(v)) {
    out = v;
    return true;
  }
  return false;
}

static bool aqiReadStr(nvs_handle_t h, const char *key, String &out) {
  size_t sz = 0;
  if (nvs_get_str(h, key, nullptr, &sz) != ESP_OK || sz == 0 || sz > 64)
    return false;
  char buf[64];
  if (nvs_get_str(h, key, buf, &sz) != ESP_OK)
    return false;
  out = String(buf);
  return true;
}

void loadAqiCacheFromNvs() {
  nvs_handle_t h = 0;
  if (nvs_open("myrobot", NVS_READONLY, &h) != ESP_OK)
    return;
  String savedLat, savedLon;
  bool locOk = aqiReadStr(h, "env_lat", savedLat) &&
               aqiReadStr(h, "env_lon", savedLon);
  uint32_t ep = 0;
  bool hasEp = (nvs_get_u32(h, "aqi_epoch", &ep) == ESP_OK);
  int32_t val = -1;
  bool hasVal = (nvs_get_i32(h, "aqi_val", &val) == ESP_OK);
  float pm25 = NAN, pm10 = NAN, pm25now = NAN;
  aqiReadFloat(h, "aqi_pm25", pm25);
  aqiReadFloat(h, "aqi_pm10", pm10);
  aqiReadFloat(h, "aqi_pm25now", pm25now);
  nvs_close(h);

  if (!locOk || savedLat != weatherLat || savedLon != weatherLon)
    return;
  if (!hasEp || !hasVal || val < 0 || val > 500)
    return;
  s_aqiValue.store(val);
  if (isfinite(pm25)) s_pm25.store(pm25);
  if (isfinite(pm10)) s_pm10.store(pm10);
  if (isfinite(pm25now)) s_pm25Now.store(pm25now);
  s_aqiEpoch.store((int64_t)ep);
  time_t nowSec = 0;
  bool stale = isAqiTimeSynced(nowSec) && ep > 0 &&
               ((int64_t)nowSec - (int64_t)ep) > kAqiMaxAgeSec;
  s_aqiNvsValid.store(!stale);
  Serial.printf("[AQI] Restored cached AQI (epoch=%lu, aqi=%ld%s)\n",
                (unsigned long)ep, (long)val, stale ? ", stale" : "");
}

int getAqiCacheAgeMinutes() {
  time_t nowSec = 0;
  int64_t ep = s_aqiEpoch.load();
  if (ep > 0 && isAqiTimeSynced(nowSec)) {
    int64_t diff = (int64_t)nowSec - ep;
    return (diff >= 0) ? (int)(diff / 60LL) : 0;
  }
  uint32_t ts = s_lastAqiFetchAt.load();
  if (ts != 0)
    return (int)((uint32_t)(millis() - ts) / 60000UL);
  return -1;
}

bool hasDisplayAqiData() { return s_aqiValue.load() >= 0; }

bool hasValidAqiData() {
  int v = s_aqiValue.load();
  if (v < 0)
    return false;
  time_t nowSec = 0;
  int64_t ep = s_aqiEpoch.load();
  if (isAqiTimeSynced(nowSec) && ep > 0) {
    int64_t age = (int64_t)nowSec - ep;
    if (age >= -300 && age <= kAqiMaxAgeSec)
      return true;
    s_aqiNvsValid.store(false);
    return false;
  }
  uint32_t ts = s_lastAqiFetchAt.load();
  if (ts != 0)
    return (uint32_t)(millis() - ts) <= kAqiMaxAgeMs;
  return s_aqiNvsValid.load();
}

bool shouldRefreshAqi(uint32_t maxAgeMs) {
  if (!hasValidAqiData())
    return true;
  time_t nowSec = 0;
  int64_t ep = s_aqiEpoch.load();
  if (isAqiTimeSynced(nowSec)) {
    if (ep <= 0)
      return true;
    return ((int64_t)nowSec - ep) > (int64_t)(maxAgeMs / 1000UL);
  }
  uint32_t ts = s_lastAqiFetchAt.load();
  if (ts == 0)
    return true;
  return (uint32_t)(millis() - ts) > maxAgeMs;
}

void invalidateAqiCache() {
  s_aqiNextRetryAt.store(0);
  s_aqiFailures.store(0);
  s_lastAqiFetchAt.store(0);
  s_aqiEpoch.store(0);
  s_aqiNvsValid.store(false);
  s_aqiValue.store(-1);
  s_pm25.store(NAN);
  s_pm10.store(NAN);
  s_pm25Now.store(NAN);
  eraseAqiCacheNvs();
}

static int computeSubIndex(float cp, const float *bpEdges, const float *aqiEdges,
                           int segCount) {
  if (!isfinite(cp) || cp < 0.0f)
    return -1;
  if (cp >= bpEdges[segCount])
    return 500;
  for (int i = 0; i < segCount; i++) {
    if (cp <= bpEdges[i + 1]) {
      float bLo = bpEdges[i];
      float bHi = bpEdges[i + 1];
      float iLo = aqiEdges[i];
      float iHi = aqiEdges[i + 1];
      float idx = ((iHi - iLo) / (bHi - bLo)) * (cp - bLo) + iLo;
      int res = (int)lroundf(idx);
      if (res < 0) res = 0;
      if (res > 500) res = 500;
      return res;
    }
  }
  return 500;
}

static int computeIndianAqi(float pm25, float pm10) {
  static const float kPm25Edges[7] = {0, 30, 60, 90, 120, 250, 500};
  static const float kPm10Edges[7] = {0, 50, 100, 250, 350, 430, 600};
  static const float kAqiEdges[7] = {0, 50, 100, 200, 300, 400, 500};
  int sub25 = computeSubIndex(pm25, kPm25Edges, kAqiEdges, 6);
  int sub10 = computeSubIndex(pm10, kPm10Edges, kAqiEdges, 6);
  int overall = max(sub25, sub10);
  if (overall > 500) overall = 500;
  return overall;
}

AqiBand getAqiBand(int aqi) {
  if (aqi < 0) return AQI_BAND_UNKNOWN;
  if (aqi <= 50) return AQI_BAND_GOOD;
  if (aqi <= 100) return AQI_BAND_SATISFACTORY;
  if (aqi <= 200) return AQI_BAND_MODERATE;
  if (aqi <= 300) return AQI_BAND_POOR;
  if (aqi <= 400) return AQI_BAND_VERY_POOR;
  return AQI_BAND_SEVERE;
}

const char *getAqiCategoryName(int aqi) {
  switch (getAqiBand(aqi)) {
  case AQI_BAND_GOOD:
    return "Good";
  case AQI_BAND_SATISFACTORY:
    return "Satisfactory";
  case AQI_BAND_MODERATE:
    return "Moderate";
  case AQI_BAND_POOR:
    return "Poor";
  case AQI_BAND_VERY_POOR:
    return "Very Poor";
  case AQI_BAND_SEVERE:
    return "Severe";
  default:
    return "Unknown";
  }
}

const char *getAqiCategoryShort(int aqi) {
  switch (getAqiBand(aqi)) {
  case AQI_BAND_GOOD:
    return "Good";
  case AQI_BAND_SATISFACTORY:
    return "Sat";
  case AQI_BAND_MODERATE:
    return "Mod";
  case AQI_BAND_POOR:
    return "Poor";
  case AQI_BAND_VERY_POOR:
    return "VPoor";
  case AQI_BAND_SEVERE:
    return "Sevr";
  default:
    return "--";
  }
}

String getAqiAdvice(int aqi, bool english) {
  switch (getAqiBand(aqi)) {
  case AQI_BAND_GOOD:
    return english
               ? "The air is clean, great day to step outside."
               : "Hawa saaf hai, bahar ghumne ka sahi din hai.";
  case AQI_BAND_SATISFACTORY:
    return english
               ? "Air quality is fine, nothing to worry about."
               : "Hawa theek hai, koi tension nahi.";
  case AQI_BAND_MODERATE:
    return english
               ? "Air is a bit poor, keep long outdoor exercise light."
               : "Hawa thodi kharab hai, lambi outdoor exercise kam rakho.";
  case AQI_BAND_POOR:
    return english
               ? "Air quality is poor, wear an N95 mask if going outside."
               : "Hawa kharab hai, bahar jao to N95 mask pehenna.";
  case AQI_BAND_VERY_POOR:
    return english
               ? "Air quality is very poor, exercise indoors and definitely wear a mask outside."
               : "Hawa bahut kharab hai, exercise ghar par hi karo, bahar jao to mask zaroor pehenna.";
  case AQI_BAND_SEVERE:
    return english
               ? "Air quality is toxic, avoid going outside unless necessary."
               : "Hawa zehreeli hai, bina zaroorat bahar mat jao.";
  default:
    return "";
  }
}

void getAqiLedColor(int aqi, uint8_t &r, uint8_t &g, uint8_t &b) {
  switch (getAqiBand(aqi)) {
  case AQI_BAND_GOOD:
    r = 0; g = 220; b = 60; // Green
    break;
  case AQI_BAND_SATISFACTORY:
    r = 140; g = 230; b = 40; // Light green
    break;
  case AQI_BAND_MODERATE:
    r = 255; g = 200; b = 0; // Yellow
    break;
  case AQI_BAND_POOR:
    r = 255; g = 110; b = 0; // Orange
    break;
  case AQI_BAND_VERY_POOR:
    r = 255; g = 25; b = 25; // Red
    break;
  case AQI_BAND_SEVERE:
    r = 140; g = 0; b = 25; // Maroon
    break;
  default:
    r = 0; g = 180; b = 255;
    break;
  }
}

static uint8_t s_flashLedR = 0, s_flashLedG = 0, s_flashLedB = 0;

void triggerAqiLedFlash(int aqi, uint32_t durationMs) {
  if (!rgbLedIsEnabled() || aqi < 0)
    return;
  if (!s_ledFlashActive.load()) {
    s_savedLedOverride = rgbLedGetOverride();
    rgbLedGetOverrideColor(s_savedLedR, s_savedLedG, s_savedLedB);
  }
  uint8_t r = 0, g = 0, b = 0;
  getAqiLedColor(aqi, r, g, b);
  s_flashLedR = r;
  s_flashLedG = g;
  s_flashLedB = b;
  rgbLedSetOverride(r, g, b);
  s_ledFlashUntil.store(millis() + durationMs);
  s_ledFlashActive.store(true);
}

void tickAqiLedRestore() {
  if (!s_ledFlashActive.load())
    return;
  if ((int32_t)(millis() - s_ledFlashUntil.load()) >= 0) {
    s_ledFlashActive.store(false);
    // W28: only restore if the user did not change the LED override mid-flash
    uint8_t curR = 0, curG = 0, curB = 0;
    bool curOvr = rgbLedGetOverride();
    rgbLedGetOverrideColor(curR, curG, curB);
    if (!curOvr || curR != s_flashLedR || curG != s_flashLedG || curB != s_flashLedB) {
      return;
    }
    if (s_savedLedOverride) {
      rgbLedSetOverride(s_savedLedR, s_savedLedG, s_savedLedB);
    } else {
      rgbLedClearOverride();
    }
  }
}

static bool extractJsonSectionAqi(const char *p, size_t len, const char *sectionKey,
                                  const char *&outPtr, size_t &outLen) {
  if (!p || !sectionKey || !sectionKey[0] || len == 0) return false;
  const char *endAll = p + len;
  size_t klen = strlen(sectionKey);
  const char *pos = strstr(p, sectionKey);
  while (pos && pos < endAll) {
    const char *q = pos + klen;
    while (q < endAll && isspace((unsigned char)*q)) q++;
    if (q < endAll && *q == ':') {
      q++;
      while (q < endAll && isspace((unsigned char)*q)) q++;
      if (q < endAll && *q == '{') {
        const char *start = q;
        int depth = 0;
        const char *end = nullptr;
        for (const char *cur = start; cur < endAll; cur++) {
          if (*cur == '{') depth++;
          else if (*cur == '}') {
            depth--;
            if (depth == 0) {
              end = cur;
              break;
            }
          }
        }
        if (end && end > start) {
          outPtr = start;
          outLen = (size_t)(end - start + 1);
          return true;
        }
      }
    }
    pos = strstr(pos + klen, sectionKey);
  }
  return false;
}

static bool extractJsonNumberAqi(const char *p, size_t len, const char *key,
                                 double &outVal) {
  if (!p || !key || !key[0] || len == 0) return false;
  const char *endAll = p + len;
  size_t klen = strlen(key);
  const char *scan = p;
  while (scan < endAll && (scan = strstr(scan, key)) != nullptr && scan < endAll) {
    if (scan > p && scan[-1] == '"' && (scan + klen) < endAll && scan[klen] == '"') {
      const char *q = scan + klen + 1;
      while (q < endAll && isspace((unsigned char)*q)) q++;
      if (q < endAll && *q == ':') {
        q++;
        while (q < endAll && isspace((unsigned char)*q)) q++;
        if (q < endAll) {
          char *endPtr = nullptr;
          double v = strtod(q, &endPtr);
          if (endPtr != q && endPtr <= endAll && isfinite(v)) {
            outVal = v;
            return true;
          }
        }
      }
    }
    scan += klen;
  }
  return false;
}

static bool parseCoordAqi(const String &raw, double minVal, double maxVal,
                          double &outVal) {
  String s = raw;
  s.trim();
  if (s.length() == 0 || s.length() > 24) return false;
  char *endPtr = nullptr;
  double val = strtod(s.c_str(), &endPtr);
  if (endPtr == s.c_str()) return false;
  while (*endPtr == ' ' || *endPtr == '\t') endPtr++;
  if (*endPtr != '\0' || !isfinite(val) || val < minVal || val > maxVal)
    return false;
  outVal = val;
  return true;
}

static const char *findJsonArrayStart(const char *p, size_t len, const char *key) {
  if (!p || !key || !key[0] || len == 0) return nullptr;
  const char *endAll = p + len;
  size_t klen = strlen(key);
  const char *scan = p;
  while (scan < endAll && (scan = strstr(scan, key)) != nullptr && scan < endAll) {
    if (scan > p && scan[-1] == '"' && (scan + klen) < endAll && scan[klen] == '"') {
      const char *q = scan + klen + 1;
      while (q < endAll && isspace((unsigned char)*q)) q++;
      if (q < endAll && *q == ':') {
        q++;
        while (q < endAll && isspace((unsigned char)*q)) q++;
        if (q < endAll && *q == '[') return q + 1;
      }
    }
    scan += klen;
  }
  return nullptr;
}

static int parseJsonTimeArray(const char *obj, size_t len, const char *key,
                              char out[][17], int maxCount) {
  const char *endAll = obj + len;
  const char *q = findJsonArrayStart(obj, len, key);
  if (!q) return 0;
  int count = 0;
  while (q < endAll && *q && *q != ']' && count < maxCount) {
    while (q < endAll && *q && (isspace((unsigned char)*q) || *q == ',')) q++;
    if (q >= endAll || *q == ']' || !*q) break;
    if (*q == '"') {
      q++;
      int i = 0;
      while (q < endAll && *q && *q != '"' && i < 16) {
        out[count][i++] = *q++;
      }
      out[count][i] = '\0';
      while (q < endAll && *q && *q != '"') q++;
      if (q < endAll && *q == '"') q++;
      count++;
    } else {
      while (q < endAll && *q && *q != ',' && *q != ']') q++;
    }
  }
  return count;
}

static int parseJsonFloatArray(const char *obj, size_t len, const char *key,
                               float *out, int maxCount) {
  const char *endAll = obj + len;
  const char *q = findJsonArrayStart(obj, len, key);
  if (!q) return 0;
  int count = 0;
  while (q < endAll && *q && *q != ']' && count < maxCount) {
    while (q < endAll && *q && (isspace((unsigned char)*q) || *q == ',')) q++;
    if (q >= endAll || *q == ']' || !*q) break;
    if ((size_t)(endAll - q) >= 4 && strncmp(q, "null", 4) == 0) {
      out[count++] = NAN;
      q += 4;
    } else {
      char *endPtr = nullptr;
      double v = strtod(q, &endPtr);
      if (endPtr != q && endPtr <= endAll) {
        out[count++] = isfinite(v) ? (float)v : NAN;
        q = endPtr;
      } else {
        out[count++] = NAN;
        while (q < endAll && *q && *q != ',' && *q != ']') q++;
      }
    }
  }
  return count;
}

static bool fetchAqiImpl() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[AQI] No Wi-Fi");
    return false;
  }
  // W10: non-blocking shared background TLS fetch gate
  if (!tryAcquireBgFetchSlot()) {
    Serial.println("[AQI] Shared fetch gate busy; skipping this poll");
    return false;
  }
  struct BgGateGuard {
    ~BgGateGuard() { releaseBgFetchSlot(); }
  } bgGate;

  time_t nowUtc = time(nullptr);
  if (nowUtc < 1700000000) {
    Serial.println("[AQI] Time not synced yet; skipping 24h average fetch");
    return false;
  }

  String latRaw = "28.6139";
  String lonRaw = "77.2090";
  char latBuf[32] = {0};
  char lonBuf[32] = {0};
  if (weatherStateLock(50)) {
    if (weatherLat.length() > 0 && weatherLon.length() > 0) {
      strncpy(latBuf, weatherLat.c_str(), sizeof(latBuf) - 1);
      strncpy(lonBuf, weatherLon.c_str(), sizeof(lonBuf) - 1);
    }
    weatherStateUnlock();
  }
  if (latBuf[0] != '\0' && lonBuf[0] != '\0') {
    latRaw = latBuf;
    lonRaw = lonBuf;
  }

  double latVal = 0.0, lonVal = 0.0;
  if (!parseCoordAqi(latRaw, -90.0, 90.0, latVal) ||
      !parseCoordAqi(lonRaw, -180.0, 180.0, lonVal)) {
    Serial.println("[AQI] Invalid coordinates configured");
    return false;
  }

  if (!hasBgFetchHeap(kAqiMinTlsHeapBytes)) {
    uint32_t backoffMs = showWeatherScreen ? kAqiLowHeapScreenBackoffMs
                                           : kAqiLowHeapBackoffMs;
    uint32_t nextAt = millis() + backoffMs;
    s_aqiNextRetryAt.store(nextAt == 0 ? 1 : nextAt);
    Serial.printf("[AQI] Low heap free=%u maxblk=%u, skipping TLS fetch (backoff %lus)\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                  (unsigned long)(backoffMs / 1000UL));
    return false;
  }

  Serial.printf("[AQI] Fetch attempt free=%u maxblk=%u payload=psram\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  if (!ensureDns("air-quality-api.open-meteo.com")) {
    Serial.println("[AQI] DNS lookup failed for air-quality-api.open-meteo.com");
    return false;
  }

  char urlBuf[256];
  snprintf(urlBuf, sizeof(urlBuf),
           "http://air-quality-api.open-meteo.com/v1/air-quality"
           "?latitude=%.6f&longitude=%.6f&hourly=pm2_5,pm10"
           "&timezone=auto&past_days=1&forecast_days=1",
           latVal, lonVal);

  if (!ensureDns("air-quality-api.open-meteo.com")) {
    Serial.println("[AQI] DNS resolution failed for air-quality-api.open-meteo.com");
    return false;
  }

  WiFiClient client;
  client.setTimeout(6000);

  HTTPClient http;
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.setConnectTimeout(6000);
  http.setTimeout(6000);

  int code = -1;
  if (http.begin(client, urlBuf)) {
    code = http.GET();
  } else {
    Serial.println("[AQI] Failed to begin HTTP");
  }

  if (code != 200) {
    Serial.printf("[AQI] HTTP error: %d (%s)\n", code,
                  code < 0 ? HTTPClient::errorToString(code).c_str() : "status");
    http.end();
    client.stop();
    return false;
  }

  int contentLen = http.getSize();
  if (contentLen > (int)kMaxAqiPayloadBytes) {
    Serial.printf("[AQI] Payload too large (%d B)\n", contentLen);
    http.end();
    client.stop();
    return false;
  }

  BoundedPsramStream sink(kMaxAqiPayloadBytes, "aqi_payload");
  if (!sink.ok()) {
    http.end();
    client.stop();
    Serial.println("[AQI] PSRAM payload alloc failed; aborting fetch");
    return false;
  }
  int written = http.writeToStream(&sink);
  http.end();
  client.stop();

  if (written <= 0 || sink.overflowed() || sink.length() == 0) {
    Serial.printf("[AQI] Body read failed: written=%d overflow=%d\n",
                  written, (int)sink.overflowed());
    return false;
  }

  const char *bodyPtr = sink.data();
  size_t bodyLen = sink.length();
  double utcOffSec = (double)tzOffsetMin * 60.0;
  double parsedOff = 0.0;
  if (extractJsonNumberAqi(bodyPtr, bodyLen, "utc_offset_seconds", parsedOff) &&
      parsedOff >= -50400.0 && parsedOff <= 50400.0) {
    utcOffSec = parsedOff;
  }

  time_t localNow = nowUtc + (time_t)lround(utcOffSec);
  struct tm localTm;
  gmtime_r(&localNow, &localTm);
  char curHourStr[17];
  snprintf(curHourStr, sizeof(curHourStr), "%04d-%02d-%02dT%02d:00",
           localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
           localTm.tm_hour);

  const char *hourlyPtr = nullptr;
  size_t hourlyLen = 0;
  if (!extractJsonSectionAqi(bodyPtr, bodyLen, "\"hourly\"", hourlyPtr, hourlyLen)) {
    Serial.println("[AQI] Missing 'hourly' section in response");
    return false;
  }

  struct AqiWorkBufs {
    char times[kAqiMaxHourlyPts][17];
    float pm25Arr[kAqiMaxHourlyPts];
    float pm10Arr[kAqiMaxHourlyPts];
  };
  AqiWorkBufs *wb = (AqiWorkBufs *)kiwiPsramAllocStrict(sizeof(AqiWorkBufs), "aqi_work_bufs");
  if (!wb) {
    Serial.println("[AQI] PSRAM work buffer alloc failed; aborting parse");
    return false;
  }
  struct AqiWorkGuard {
    AqiWorkBufs *p;
    ~AqiWorkGuard() { kiwiPsramFree(p); }
  } wbGuard{wb};

  int nTime = parseJsonTimeArray(hourlyPtr, hourlyLen, "time", wb->times, kAqiMaxHourlyPts);
  int n25 = parseJsonFloatArray(hourlyPtr, hourlyLen, "pm2_5", wb->pm25Arr, kAqiMaxHourlyPts);
  int n10 = parseJsonFloatArray(hourlyPtr, hourlyLen, "pm10", wb->pm10Arr, kAqiMaxHourlyPts);
  int n = min(nTime, max(n25, n10));
  if (n <= 0) {
    Serial.println("[AQI] Empty hourly arrays in response");
    return false;
  }

  // Find last index <= current local hour (never include future forecast hours)
  int curIdx = -1;
  for (int i = 0; i < n; i++) {
    if (strcmp(wb->times[i], curHourStr) <= 0) {
      curIdx = i;
    } else {
      break;
    }
  }
  if (curIdx < 0) {
    Serial.printf("[AQI] Could not locate current hour %s in hourly array\n",
                  curHourStr);
    return false;
  }

  int startIdx = (curIdx >= 23) ? (curIdx - 23) : 0;
  float sum25 = 0.0f, sum10 = 0.0f;
  int valid25 = 0, valid10 = 0;
  float pm25Now = NAN;

  for (int i = startIdx; i <= curIdx; i++) {
    if (i < n25 && isfinite(wb->pm25Arr[i]) && wb->pm25Arr[i] >= 0.0f &&
        wb->pm25Arr[i] <= 2000.0f) {
      sum25 += wb->pm25Arr[i];
      valid25++;
      pm25Now = wb->pm25Arr[i];
    }
    if (i < n10 && isfinite(wb->pm10Arr[i]) && wb->pm10Arr[i] >= 0.0f &&
        wb->pm10Arr[i] <= 2000.0f) {
      sum10 += wb->pm10Arr[i];
      valid10++;
    }
  }

  if (valid25 < kAqiMinValidHours && valid10 < kAqiMinValidHours) {
    Serial.printf("[AQI] Insufficient 24h samples (valid25=%d valid10=%d < %d)\n",
                  valid25, valid10, kAqiMinValidHours);
    return false;
  }

  float pm25Mean = (valid25 >= kAqiMinValidHours) ? (sum25 / (float)valid25) : NAN;
  float pm10Mean = (valid10 >= kAqiMinValidHours) ? (sum10 / (float)valid10) : NAN;
  int aqi = computeIndianAqi(pm25Mean, pm10Mean);
  if (aqi < 0)
    return false;

  // W28: drop stale AQI result if location changed while fetch was in flight
  if (weatherStateLock(100)) {
    bool locChanged = (weatherLat.length() > 0 && weatherLon.length() > 0) &&
                      (weatherLat != latRaw || weatherLon != lonRaw);
    weatherStateUnlock();
    if (locChanged) {
      Serial.println("[AQI] Location changed during fetch; discarding stale data");
      return false;
    }
  }

  AqiBand newBand = getAqiBand(aqi);
  AqiBand prevAnnounced = (AqiBand)s_lastAnnouncedBand.load();

  s_pm25.store(pm25Mean);
  s_pm10.store(pm10Mean);
  s_pm25Now.store(pm25Now);
  s_aqiValue.store(aqi);
  s_lastAqiFetchAt.store(millis());
  time_t nowSec = 0;
  int64_t ep = isAqiTimeSynced(nowSec) ? (int64_t)nowSec : 0;
  s_aqiEpoch.store(ep);
  s_aqiNvsValid.store(true);
  saveAqiCacheNvs(latRaw, lonRaw, ep, aqi, pm25Mean, pm10Mean, pm25Now);

  // Arm proactive alert only when crossing UP into Poor (201+) or higher band
  if (prevAnnounced == AQI_BAND_UNKNOWN) {
    // First valid reading after boot: record baseline without spamming
    s_lastAnnouncedBand.store((uint8_t)newBand);
  } else if (newBand >= AQI_BAND_POOR && newBand > prevAnnounced) {
    s_pendingAlertAqi.store(aqi);
    s_pendingAlertSince.store(millis());
    s_pendingAlert.store(true);
    Serial.printf("[AQI] Alert armed: crossed %u -> %u (aqi=%d)\n",
                  (unsigned)prevAnnounced, (unsigned)newBand, aqi);
  } else if (newBand < prevAnnounced) {
    // Improving air: update baseline silently (no spam)
    s_lastAnnouncedBand.store((uint8_t)newBand);
    s_pendingAlert.store(false);
  }

  Serial.printf(
      "[AQI] window=%s..%s n25=%d n10=%d pm25_24h=%.1f pm10_24h=%.1f pm25_now=%.1f aqi=%d cat=%s\n",
      wb->times[startIdx], wb->times[curIdx], valid25, valid10,
      isfinite(pm25Mean) ? pm25Mean : -1.0f,
      isfinite(pm10Mean) ? pm10Mean : -1.0f,
      isfinite(pm25Now) ? pm25Now : -1.0f,
      aqi, getAqiCategoryName(aqi));
  return true;
}

static void recordAqiOutcome(bool ok) {
  s_aqiFetchError.store(!ok);
  if (ok) {
    s_aqiFailures.store(0);
    s_aqiNextRetryAt.store(0);
    return;
  }
  uint8_t fails = s_aqiFailures.load();
  if (fails < 6) fails++;
  s_aqiFailures.store(fails);
  uint32_t backoffMs = 30000UL << (fails - 1);
  if (backoffMs > 600000UL) backoffMs = 600000UL;
  s_aqiNextRetryAt.store(millis() + backoffMs);
}

static bool canAttemptAqiFetch() {
  uint32_t retryAt = s_aqiNextRetryAt.load();
  return (retryAt == 0 || (int32_t)(millis() - retryAt) >= 0);
}

bool fetchAqi() {
  if (s_aqiFetchRunning.load() || !canAttemptAqiFetch())
    return false;
  bool expected = false;
  if (!s_aqiFetchRunning.compare_exchange_strong(expected, true))
    return false;
  bool ok = fetchAqiImpl();
  recordAqiOutcome(ok);
  s_aqiFetchRunning.store(false);
  return ok;
}

static void aqiFetchTask(void *param) {
  (void)param;
  bool ok = fetchAqiImpl();
  recordAqiOutcome(ok);
  s_aqiFetchRunning.store(false);
  vTaskDelete(nullptr);
}

bool fetchAqiAsync() {
  if (WiFi.status() != WL_CONNECTED || !canAttemptAqiFetch())
    return false;
  if (shouldDeferBgFetch())
    return false;
  if (!hasBgFetchHeap(kAqiMinTlsHeapBytes)) {
    uint32_t backoffMs = showWeatherScreen ? kAqiLowHeapScreenBackoffMs
                                           : kAqiLowHeapBackoffMs;
    uint32_t nextAt = millis() + backoffMs;
    s_aqiNextRetryAt.store(nextAt == 0 ? 1 : nextAt);
    Serial.printf("[AQI] Low heap free=%u maxblk=%u, skipping async fetch (backoff %lus)\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                  (unsigned long)(backoffMs / 1000UL));
    return false;
  }
  bool expected = false;
  if (!s_aqiFetchRunning.compare_exchange_strong(expected, true))
    return true;
  BaseType_t rc = xTaskCreatePinnedToCore(
      aqiFetchTask, "aqiFetch", kAqiTaskStackBytes, nullptr, 1, nullptr, 0);
  if (rc != pdPASS) {
    s_aqiFetchRunning.store(false);
    recordAqiOutcome(false);
    return false;
  }
  return true;
}

struct AqiSpeechTaskArgs {
  String line;
  bool ownsBusy;
};

static void aqiAlertSpeakTask(void *arg) {
  AqiSpeechTaskArgs *args = (AqiSpeechTaskArgs *)arg;
  if (args && args->line.length() > 0) {
    setEmotion(EMOTION_SPEAKING);
    speakText(args->line);
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
  }
  bool releaseBusy = args ? args->ownsBusy : false;
  delete args;
  if (releaseBusy) {
    busyProcessing.store(false, std::memory_order_release);
  }
  vTaskDelete(nullptr);
}

static bool startAqiSpeechAsync(const String &line, bool claimBusy) {
  if (claimBusy) {
    bool expectedBusy = false;
    if (!busyProcessing.compare_exchange_strong(expectedBusy, true,
                                                std::memory_order_acq_rel)) {
      return false;
    }
  }
  AqiSpeechTaskArgs *args = new (std::nothrow) AqiSpeechTaskArgs{line, claimBusy};
  if (!args ||
      xTaskCreatePinnedToCore(aqiAlertSpeakTask, "aqi_speech", 6144, args, 1,
                              nullptr, 0) != pdPASS) {
    delete args;
    if (claimBusy) {
      busyProcessing.store(false, std::memory_order_release);
    }
    Serial.println("[AQI] WARN: failed to spawn AQI speech task");
    return false;
  }
  return true;
}

void maybeSpeakMorningAqiLine(int hour) {
  if (!aqiAlertsEnabled)
    return;
  // Morning window only (05:00..11:59)
  if (hour < 5 || hour >= 12)
    return;
  if (!hasValidAqiData())
    return;
  if (WiFi.status() != WL_CONNECTED || speakerVolume <= 0 || audioIsMuted() ||
      !isTtsKeyConfigured(false))
    return;

  int aqi = getAqiValue();
  const char *cat = getAqiCategoryName(aqi);
  bool en = (replyLang == "en");
  String line;
  if (en) {
    line = "Today's AQI is " + String(aqi) + ", " + String(cat) + ". " +
           getAqiAdvice(aqi, true);
  } else {
    line = "Aaj ka AQI " + String(aqi) + " hai, " + String(cat) + ". " +
           getAqiAdvice(aqi, false);
  }

  Serial.printf("[AQI] Morning greeting line: %s\n", line.c_str());
  triggerAqiLedFlash(aqi, 5000UL);
  // Item 0: share non-blocking async speech helper (never block loop task)
  startAqiSpeechAsync(line, true);
}

void checkAqiAlert() {
  if (!s_pendingAlert.load())
    return;
  if (!aqiAlertsEnabled) {
    s_pendingAlert.store(false);
    return;
  }

  uint32_t now = millis();
  if ((uint32_t)(now - s_pendingAlertSince.load()) > kAqiPendingExpireMs) {
    Serial.println("[AQI] Pending alert expired (2h)");
    s_pendingAlert.store(false);
    return;
  }

  if (!hasValidAqiData())
    return;

  // Same conservative gates as greeting/boredom (never wake from sleep)
  if (isNightQuietTime() || inCircadianSleep || manualSleep ||
      busyProcessing || startRecording || otaInProgress ||
      bannerActive || showClockScreen || showWeatherScreen ||
      isRobotTimerRinging() || isReminderRinging()) {
    return;
  }
  if (WiFi.status() != WL_CONNECTED || speakerVolume <= 0 || audioIsMuted() ||
      !isTtsKeyConfigured(false))
    return;

  int aqi = s_pendingAlertAqi.load();
  if (aqi < 201) {
    s_pendingAlert.store(false);
    return;
  }

  const char *cat = getAqiCategoryName(aqi);
  bool en = (replyLang == "en");
  String line;
  if (en) {
    line = "Heads up, AQI has reached " + String(aqi) + ", " + String(cat) +
           ". " + getAqiAdvice(aqi, true);
  } else {
    line = "Dhyaan do, AQI " + String(aqi) + " ho gaya hai, " + String(cat) +
           ". " + getAqiAdvice(aqi, false);
  }

  Serial.printf("[AQI] Proactive alert: %s\n", line.c_str());
  s_pendingAlert.store(false);
  s_lastAnnouncedBand.store((uint8_t)getAqiBand(aqi));

  showClockScreen = false;
  showWeatherScreen = true;
  weatherScreenUntil.store(millis() + 8000UL);
  triggerAqiLedFlash(aqi, 5000UL);

  startAqiSpeechAsync(line, true);
}
