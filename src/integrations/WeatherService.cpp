#include "integrations/WeatherService.h"
#include "power/PowerManager.h"
#include "ai/shared/AiTransport.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "core/NvsHelpers.h"
#include "core/Timing.h"
#include <time.h>
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include <HTTPClient.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>
#include <stdlib.h>

extern std::atomic<bool> busyProcessing;
extern std::atomic<bool> startRecording;

static std::atomic<bool> s_weatherFetchRunning{false};
static std::atomic<bool> s_weatherFetchError{false};
static std::atomic<uint8_t> s_consecutiveFailures{0};
static std::atomic<uint32_t> s_nextRetryAt{0};
static SemaphoreHandle_t s_weatherStateMutex = nullptr;
static portMUX_TYPE s_weatherMuxInit = portMUX_INITIALIZER_UNLOCKED;

bool weatherStateLock(uint32_t waitMs) {
  if (!s_weatherStateMutex) {
    SemaphoreHandle_t created = xSemaphoreCreateMutex();
    if (!created)
      return false;
    bool adopted = false;
    portENTER_CRITICAL(&s_weatherMuxInit);
    if (!s_weatherStateMutex) {
      s_weatherStateMutex = created;
      adopted = true;
    }
    portEXIT_CRITICAL(&s_weatherMuxInit);
    if (!adopted) {
      vSemaphoreDelete(created);
    }
  }
  if (!s_weatherStateMutex)
    return false;
  return xSemaphoreTake(s_weatherStateMutex, pdMS_TO_TICKS(waitMs)) == pdTRUE;
}

void weatherStateUnlock() {
  if (s_weatherStateMutex)
    xSemaphoreGive(s_weatherStateMutex);
}
static std::atomic<float> s_feelsLike{NAN};
static std::atomic<float> s_dailyMin{NAN};
static std::atomic<float> s_dailyMax{NAN};
static std::atomic<int> s_rainChance{-1};
static constexpr size_t kMaxWeatherPayloadBytes = 16384;
static constexpr size_t kWeatherTaskStackBytes = 10240;

bool isWeatherFetchRunning() { return s_weatherFetchRunning.load(); }
bool hasWeatherFetchError() { return s_weatherFetchError.load(); }
float getWeatherFeelsLike() { return s_feelsLike.load(); }
float getWeatherDailyMin() { return s_dailyMin.load(); }
float getWeatherDailyMax() { return s_dailyMax.load(); }
int getWeatherRainChance() { return s_rainChance.load(); }

String getWeatherAdvice() {
  if (!hasValidWeatherData())
    return "";
  int rc = s_rainChance.load();
  if (rc >= 50 || (weatherCode >= 51 && weatherCode <= 86) || weatherCode >= 95) {
    return "Carry an umbrella!";
  }
  float t = isfinite(s_feelsLike.load()) ? s_feelsLike.load() : weatherTemp;
  if (t <= 14.0f) {
    return "Wear a warm jacket!";
  }
  if (t >= 35.0f) {
    return "Stay hydrated, it's hot!";
  }
  return "";
}

static constexpr uint32_t kWeatherMaxAgeMs = 2UL * 3600000UL; // 2 hours
static constexpr int64_t kWeatherMaxAgeSec = 2LL * 3600LL;
static std::atomic<int64_t> s_weatherEpoch{0};
static std::atomic<bool> s_weatherNvsValid{false};

static bool isWeatherTimeSynced(time_t &outNow) {
  outNow = time(nullptr);
  return outNow >= 1700000000;
}

static void saveWeatherCacheNvs(const String &lat, const String &lon,
                                int64_t epoch, float temp, float feels,
                                float dmin, float dmax, int hum, int code,
                                float wind, int rain) {
  NvsTransaction tx("myrobot");
  if (!tx.isOpen())
    return;
  tx.syncU32("wx_epoch", (epoch > 0) ? (uint32_t)epoch : 0U);
  if (isfinite(temp)) tx.syncFloat("wx_temp", temp);
  if (isfinite(feels)) tx.syncFloat("wx_feels", feels);
  if (isfinite(dmin)) tx.syncFloat("wx_dmin", dmin);
  if (isfinite(dmax)) tx.syncFloat("wx_dmax", dmax);
  tx.syncI32("wx_hum", hum);
  tx.syncI32("wx_code", code);
  if (isfinite(wind)) tx.syncFloat("wx_wind", wind);
  tx.syncI32("wx_rain", rain);
  tx.syncStr("env_lat", lat.c_str());
  tx.syncStr("env_lon", lon.c_str());
  tx.commit();
}

static void eraseWeatherCacheNvs() {
  NvsTransaction tx("myrobot");
  if (!tx.isOpen())
    return;
  tx.eraseIfExists("wx_epoch");
  tx.eraseIfExists("wx_temp");
  tx.eraseIfExists("wx_feels");
  tx.eraseIfExists("wx_dmin");
  tx.eraseIfExists("wx_dmax");
  tx.eraseIfExists("wx_hum");
  tx.eraseIfExists("wx_code");
  tx.eraseIfExists("wx_wind");
  tx.eraseIfExists("wx_rain");
  tx.commit();
}

static bool nvsReadFloat(nvs_handle_t h, const char *key, float &out) {
  float v = NAN;
  size_t sz = sizeof(v);
  if (nvs_get_blob(h, key, &v, &sz) == ESP_OK && sz == sizeof(float) &&
      isfinite(v)) {
    out = v;
    return true;
  }
  return false;
}

static bool nvsReadStr(nvs_handle_t h, const char *key, String &out) {
  size_t sz = 0;
  if (nvs_get_str(h, key, nullptr, &sz) != ESP_OK || sz == 0 || sz > 64)
    return false;
  char buf[64];
  if (nvs_get_str(h, key, buf, &sz) != ESP_OK)
    return false;
  out = String(buf);
  return true;
}

void loadWeatherCacheFromNvs() {
  nvs_handle_t h = 0;
  if (nvs_open("myrobot", NVS_READONLY, &h) != ESP_OK)
    return;
  String savedLat, savedLon;
  bool locOk = nvsReadStr(h, "env_lat", savedLat) &&
               nvsReadStr(h, "env_lon", savedLon);
  uint32_t ep = 0;
  bool hasEp = (nvs_get_u32(h, "wx_epoch", &ep) == ESP_OK);
  int32_t code = -1, hum = -1, rain = -1;
  bool hasCode = (nvs_get_i32(h, "wx_code", &code) == ESP_OK);
  nvs_get_i32(h, "wx_hum", &hum);
  nvs_get_i32(h, "wx_rain", &rain);
  float temp = NAN, feels = NAN, dmin = NAN, dmax = NAN, wind = NAN;
  bool hasTemp = nvsReadFloat(h, "wx_temp", temp);
  nvsReadFloat(h, "wx_feels", feels);
  nvsReadFloat(h, "wx_dmin", dmin);
  nvsReadFloat(h, "wx_dmax", dmax);
  nvsReadFloat(h, "wx_wind", wind);
  nvs_close(h);

  if (!locOk || savedLat != weatherLat || savedLon != weatherLon) {
    return;
  }
  if (!hasEp || !hasCode || !hasTemp || code < 0 || code > 99 ||
      temp < -60.0f || temp > 70.0f || hum < 0 || hum > 100) {
    return;
  }
  if (!weatherStateLock(50))
    return;
  weatherTemp = temp;
  weatherHumidity = hum;
  weatherCode = code;
  weatherDesc = getWeatherCodeDescription(code);
  weatherWind = isfinite(wind) ? wind : 0.0f;
  if (isfinite(feels)) s_feelsLike.store(feels);
  if (isfinite(dmin)) s_dailyMin.store(dmin);
  if (isfinite(dmax)) s_dailyMax.store(dmax);
  if (rain >= 0 && rain <= 100) s_rainChance.store(rain);
  s_weatherEpoch.store((int64_t)ep);
  time_t nowSec = 0;
  bool stale = isWeatherTimeSynced(nowSec) && ep > 0 &&
               ((int64_t)nowSec - (int64_t)ep) > kWeatherMaxAgeSec;
  s_weatherNvsValid.store(!stale);
  // Do NOT set lastWeatherFetchAt = millis() so unsynced/stale cache refreshes promptly.
  weatherStateUnlock();
  Serial.printf("[WEATHER] Restored cached weather (epoch=%lu, %.1f C, code=%ld%s)\n",
                (unsigned long)ep, temp, (long)code, stale ? ", stale" : "");
}

int getWeatherCacheAgeMinutes() {
  time_t nowSec = 0;
  int64_t ep = s_weatherEpoch.load();
  if (ep > 0 && isWeatherTimeSynced(nowSec)) {
    int64_t diff = (int64_t)nowSec - ep;
    return (diff >= 0) ? (int)(diff / 60LL) : 0;
  }
  if (lastWeatherFetchAt != 0) {
    return (int)((uint32_t)(millis() - lastWeatherFetchAt) / 60000UL);
  }
  return -1;
}

void resetWeatherRetryState() {
  s_nextRetryAt.store(0);
  s_consecutiveFailures.store(0);
}

bool hasDisplayWeatherData() {
  if (!weatherStateLock(20))
    return weatherCode >= 0;
  bool ok = (weatherCode >= 0 && weatherDesc.length() > 0);
  weatherStateUnlock();
  return ok;
}

bool hasValidWeatherData() {
  time_t nowSec = 0;
  bool synced = isWeatherTimeSynced(nowSec);
  int64_t ep = s_weatherEpoch.load();
  bool epochOk = false;
  if (synced && ep > 0) {
    int64_t age = (int64_t)nowSec - ep;
    epochOk = (age >= -300 && age <= kWeatherMaxAgeSec);
    if (!epochOk) {
      s_weatherNvsValid.store(false);
    }
  } else if (lastWeatherFetchAt != 0) {
    epochOk = (uint32_t)(millis() - lastWeatherFetchAt) <= kWeatherMaxAgeMs;
  } else if (s_weatherNvsValid.load()) {
    epochOk = true; // Provisional until NTP syncs
  }
  if (!epochOk)
    return false;
  if (!weatherStateLock(20))
    return weatherCode >= 0;
  bool ok = (weatherCode >= 0 && weatherDesc.length() > 0);
  weatherStateUnlock();
  return ok;
}

bool shouldRefreshWeather(uint32_t maxAgeMs) {
  if (!hasValidWeatherData())
    return true;
  time_t nowSec = 0;
  int64_t ep = s_weatherEpoch.load();
  if (isWeatherTimeSynced(nowSec)) {
    if (ep <= 0)
      return true;
    return ((int64_t)nowSec - ep) > (int64_t)(maxAgeMs / 1000UL);
  }
  if (lastWeatherFetchAt == 0)
    return true;
  return (uint32_t)(millis() - lastWeatherFetchAt) > maxAgeMs;
}

void invalidateWeatherCache() {
  s_nextRetryAt.store(0);
  s_consecutiveFailures.store(0);
  s_weatherEpoch.store(0);
  s_weatherNvsValid.store(false);
  if (weatherStateLock(20)) {
    lastWeatherFetchAt = 0;
    weatherCode = -1;
    weatherDesc = "";
    weatherStateUnlock();
  } else {
    lastWeatherFetchAt = 0;
  }
  eraseWeatherCacheNvs();
}

static bool extractJsonSection(const char *p, size_t len, const char *sectionKey,
                               const char *&outPtr, size_t &outLen) {
  if (!p || !sectionKey || !sectionKey[0] || len == 0)
    return false;
  const char *endAll = p + len;
  size_t klen = strlen(sectionKey);
  const char *pos = strstr(p, sectionKey);
  while (pos && pos < endAll) {
    const char *q = pos + klen;
    while (q < endAll && isspace((unsigned char)*q)) {
      q++;
    }
    if (q < endAll && *q == ':') {
      q++;
      while (q < endAll && isspace((unsigned char)*q)) {
        q++;
      }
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

static bool extractJsonNumber(const char *p, size_t len, const char *key,
                              double &outVal) {
  if (!p || !key || !key[0] || len == 0)
    return false;
  const char *endAll = p + len;
  size_t klen = strlen(key);
  const char *scan = p;
  while (scan < endAll && (scan = strstr(scan, key)) != nullptr && scan < endAll) {
    if (scan > p && scan[-1] == '"' && (scan + klen) < endAll && scan[klen] == '"') {
      const char *q = scan + klen + 1;
      while (q < endAll && isspace((unsigned char)*q)) {
        q++;
      }
      if (q < endAll && *q == ':') {
        q++;
        while (q < endAll && isspace((unsigned char)*q)) {
          q++;
        }
        if (q < endAll && *q == '[') {
          q++;
          while (q < endAll && isspace((unsigned char)*q)) {
            q++;
          }
        }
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

String getWeatherCodeDescription(int code) {
  switch (code) {
  case 0:
    return "Clear Sky";
  case 1:
    return "Mainly Clear";
  case 2:
    return "Partly Cloudy";
  case 3:
    return "Overcast";
  case 45:
  case 48:
    return "Foggy";
  case 51:
  case 53:
  case 55:
    return "Drizzle";
  case 56:
  case 57:
    return "Freezing Drizzle";
  case 61:
  case 63:
  case 65:
    return "Rainy";
  case 66:
  case 67:
    return "Freezing Rain";
  case 71:
  case 73:
  case 75:
    return "Snowy";
  case 77:
    return "Snow Grains";
  case 80:
  case 81:
  case 82:
    return "Rain Showers";
  case 85:
  case 86:
    return "Snow Showers";
  case 95:
  case 96:
  case 99:
    return "Thunderstorm";
  default:
    return "Unknown";
  }
}

static bool parseFiniteCoord(const String &raw, double minVal, double maxVal,
                             double &outVal) {
  String s = raw;
  s.trim();
  if (s.length() == 0 || s.length() > 24)
    return false;
  char *endPtr = nullptr;
  double val = strtod(s.c_str(), &endPtr);
  if (endPtr == s.c_str())
    return false;
  while (*endPtr == ' ' || *endPtr == '\t') {
    endPtr++;
  }
  if (*endPtr != '\0')
    return false;
  if (!isfinite(val) || val < minVal || val > maxVal)
    return false;
  outVal = val;
  return true;
}

static bool fetchWeatherImpl() {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WEATHER] No Wi-Fi");
    return false;
  }
  // W10: non-blocking shared background TLS fetch gate
  if (!tryAcquireBgFetchSlot()) {
    Serial.println("[WEATHER] Shared fetch gate busy; skipping this poll");
    return false;
  }
  struct BgGateGuard {
    ~BgGateGuard() { releaseBgFetchSlot(); }
  } bgGate;

  String latRaw;
  String lonRaw;
  String citySnap;
  float prevTemp = 0.0f;
  int prevHumidity = 0;
  int prevCode = -1;
  String prevDesc;
  float prevWind = 0.0f;

  if (!weatherStateLock(50)) {
    Serial.println("[WEATHER] Could not lock weather state; skipping fetch");
    return false;
  }
  char latBuf[32] = {0};
  char lonBuf[32] = {0};
  char cityBuf[64] = {0};
  strncpy(latBuf, weatherLat.c_str(), sizeof(latBuf) - 1);
  strncpy(lonBuf, weatherLon.c_str(), sizeof(lonBuf) - 1);
  strncpy(cityBuf, weatherCity.c_str(), sizeof(cityBuf) - 1);
  prevTemp = weatherTemp;
  prevHumidity = weatherHumidity;
  prevCode = weatherCode;
  prevDesc = weatherDesc;
  prevWind = weatherWind;
  weatherStateUnlock();

  latRaw = latBuf;
  lonRaw = lonBuf;
  latRaw.trim();
  lonRaw.trim();
  citySnap = cityBuf;
  if (latRaw.length() == 0 || lonRaw.length() == 0) {
    latRaw = "28.6139";
    lonRaw = "77.2090";
    if (citySnap.length() == 0 || citySnap == "Delhi") {
      citySnap = "Delhi (default)";
    }
    if (weatherStateLock(50)) {
      weatherLat = latRaw;
      weatherLon = lonRaw;
      weatherCity = citySnap;
      weatherStateUnlock();
    }
  }

  double latVal = 0.0;
  double lonVal = 0.0;
  if (!parseFiniteCoord(latRaw, -90.0, 90.0, latVal) ||
      !parseFiniteCoord(lonRaw, -180.0, 180.0, lonVal)) {
    Serial.println("[WEATHER] Invalid coordinates configured");
    return false;
  }

  if (!hasBgFetchHeap(26000)) {
    uint32_t backoffMs = showWeatherScreen ? 30000UL : 60000UL;
    uint32_t nextAt = millis() + backoffMs;
    s_nextRetryAt.store(nextAt == 0 ? 1 : nextAt);
    Serial.printf("[WEATHER] Low heap free=%u maxblk=%u, skipping HTTPS fetch (backoff %lus)\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                  (unsigned long)(backoffMs / 1000UL));
    return false;
  }

  Serial.printf("[WEATHER] Fetch attempt free=%u maxblk=%u payload=psram\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  if (!ensureDns("api.open-meteo.com")) {
    Serial.println("[WEATHER] DNS lookup failed for api.open-meteo.com");
    return false;
  }

  char urlBuf[280];
  snprintf(urlBuf, sizeof(urlBuf),
           "http://api.open-meteo.com/v1/forecast?latitude=%.6f&longitude=%.6f"
           "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
           "weather_code,wind_speed_10m"
           "&daily=temperature_2m_max,temperature_2m_min,"
           "precipitation_probability_max&forecast_days=1&timezone=auto",
           latVal, lonVal);
  // Privacy: log city name only, never raw GPS coordinates
  Serial.printf("[WEATHER] Fetching forecast for %s...\n", citySnap.c_str());

  if (!ensureDns("api.open-meteo.com")) {
    Serial.println("[WEATHER] DNS resolution failed for api.open-meteo.com");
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
    Serial.println("[WEATHER] Failed to begin HTTP");
  }

  if (code != 200) {
    Serial.printf("[WEATHER] HTTP error: %d (%s)\n", code,
                  code < 0 ? HTTPClient::errorToString(code).c_str() : "status");
    http.end();
    client.stop();
    return false;
  }

  int contentLen = http.getSize();
  if (contentLen > (int)kMaxWeatherPayloadBytes) {
    Serial.printf("[WEATHER] Payload too large (%d B)\n", contentLen);
    http.end();
    client.stop();
    return false;
  }

  BoundedPsramStream sink(kMaxWeatherPayloadBytes, "weather_payload");
  if (!sink.ok()) {
    http.end();
    client.stop();
    Serial.println("[WEATHER] PSRAM payload alloc failed; aborting fetch");
    return false;
  }
  int written = http.writeToStream(&sink);
  http.end();
  client.stop();

  if (written <= 0 || sink.overflowed() || sink.length() == 0) {
    Serial.printf("[WEATHER] Body read failed: written=%d (%s), len=%u, overflow=%d\n",
                  written, HTTPClient::errorToString(written).c_str(),
                  (unsigned)sink.length(), sink.overflowed() ? 1 : 0);
    return false;
  }

  const char *bodyPtr = sink.data();
  size_t bodyLen = sink.length();
  const char *curPtr = nullptr;
  size_t curLen = 0;
  if (!extractJsonSection(bodyPtr, bodyLen, "\"current\"", curPtr, curLen)) {
    Serial.println("[WEATHER] Current block missing");
    return false;
  }

  float newTemp = prevTemp;
  int newHumidity = prevHumidity;
  int newCode = prevCode;
  String newDesc = prevDesc;
  float newWind = prevWind;
  double num = 0.0;
  bool gotTemp = false;
  bool gotCode = false;

  float newFeelsLike = NAN;
  bool gotFeelsLike = false;
  float newDailyMax = NAN;
  bool gotDailyMax = false;
  float newDailyMin = NAN;
  bool gotDailyMin = false;
  int newRainChance = -1;
  bool gotRainChance = false;

  if (extractJsonNumber(curPtr, curLen, "temperature_2m", num) &&
      num >= -60.0 && num <= 65.0) {
    newTemp = (float)num;
    gotTemp = true;
  }
  if (extractJsonNumber(curPtr, curLen, "relative_humidity_2m", num) &&
      num >= 0.0 && num <= 100.0) {
    newHumidity = (int)lround(num);
  }
  if (extractJsonNumber(curPtr, curLen, "apparent_temperature", num) &&
      num >= -70.0 && num <= 75.0) {
    newFeelsLike = (float)num;
    gotFeelsLike = true;
  }
  if (extractJsonNumber(curPtr, curLen, "weather_code", num) &&
      num >= 0.0 && num <= 99.0) {
    newCode = (int)lround(num);
    newDesc = getWeatherCodeDescription(newCode);
    gotCode = true;
  }
  if (extractJsonNumber(curPtr, curLen, "wind_speed_10m", num) &&
      num >= 0.0 && num <= 250.0) {
    newWind = (float)num;
  }

  const char *dailyPtr = nullptr;
  size_t dailyLen = 0;
  if (extractJsonSection(bodyPtr, bodyLen, "\"daily\"", dailyPtr, dailyLen)) {
    if (extractJsonNumber(dailyPtr, dailyLen, "temperature_2m_max", num) &&
        num >= -60.0 && num <= 65.0) {
      newDailyMax = (float)num;
      gotDailyMax = true;
    }
    if (extractJsonNumber(dailyPtr, dailyLen, "temperature_2m_min", num) &&
        num >= -60.0 && num <= 65.0) {
      newDailyMin = (float)num;
      gotDailyMin = true;
    }
    if (extractJsonNumber(dailyPtr, dailyLen, "precipitation_probability_max", num) &&
        num >= 0.0 && num <= 100.0) {
      newRainChance = (int)lround(num);
      gotRainChance = true;
    }
  }

  // W27: require both temp and code before committing any field (no stale/new mixing)
  if (!gotTemp || !gotCode) {
    Serial.println("[WEATHER] Incomplete weather fields parsed; keeping previous data");
    return false;
  }

  if (!weatherStateLock(200)) {
    Serial.println(
        "[WEATHER] Failed to acquire weatherStateLock; dropping stale update");
    return false;
  }
  // Drop stale result if user changed location while fetch was in flight
  if (weatherLat != latRaw || weatherLon != lonRaw) {
    weatherStateUnlock();
    Serial.println("[WEATHER] Location changed during fetch; discarding stale data");
    return false;
  }
  weatherTemp = newTemp;
  weatherHumidity = newHumidity;
  weatherCode = newCode;
  weatherDesc = newDesc;
  weatherWind = newWind;
  if (gotFeelsLike)
    s_feelsLike.store(newFeelsLike);
  if (gotDailyMax)
    s_dailyMax.store(newDailyMax);
  if (gotDailyMin)
    s_dailyMin.store(newDailyMin);
  if (gotRainChance)
    s_rainChance.store(newRainChance);
  lastWeatherFetchAt = millis();
  if (lastWeatherFetchAt == 0)
    lastWeatherFetchAt = 1;
  time_t nowSec = 0;
  int64_t ep = isWeatherTimeSynced(nowSec) ? (int64_t)nowSec : 0;
  s_weatherEpoch.store(ep);
  s_weatherNvsValid.store(true);
  weatherStateUnlock();
  saveWeatherCacheNvs(latRaw, lonRaw, ep, newTemp,
                      s_feelsLike.load(), s_dailyMin.load(), s_dailyMax.load(),
                      newHumidity, newCode, newWind, s_rainChance.load());

  Serial.printf("[WEATHER] %s: %.1f C, %s, H:%d%%, Wind:%.1f km/h\n",
                citySnap.c_str(), newTemp, newDesc.c_str(), newHumidity,
                newWind);
  return true;
}

bool fetchWeather() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  // Stale-while-revalidate: if we already have cached weather, refresh in background
  // without blocking voice/UI for 12.5s.
  if (hasValidWeatherData()) {
    if (shouldRefreshWeather(600000UL) && !isWeatherFetchRunning()) {
      fetchWeatherAsync();
    }
    return true;
  }
  if (!isWeatherFetchRunning()) {
    if (!fetchWeatherAsync()) {
      return false;
    }
  }
  waitMs(6000, []() -> bool {
    return !isWeatherFetchRunning() || (bool)cancelRequest;
  });
  return !isWeatherFetchRunning() && !hasWeatherFetchError() &&
         hasValidWeatherData();
}

static std::atomic<bool> s_bootFetchPending{false};

void setWeatherBootFetchPending(bool pending) {
  s_bootFetchPending.store(pending, std::memory_order_release);
}

bool isWeatherBootFetchPending() {
  return s_bootFetchPending.load(std::memory_order_acquire);
}

static void weatherFetchTask(void *param) {
  (void)param;
  bool ok = fetchWeatherImpl();
  s_weatherFetchError.store(!ok);
  if (ok) {
    s_consecutiveFailures.store(0);
    s_nextRetryAt.store(0);
    if (s_bootFetchPending.exchange(false, std::memory_order_acq_rel)) {
      Serial.println("[WEATHER] Boot fetch done");
    }
  } else {
    uint8_t fails = s_consecutiveFailures.load();
    if (fails < 5)
      fails++;
    s_consecutiveFailures.store(fails);
    uint32_t backoffMs = 30000UL << (fails - 1); // 30s, 60s, 120s, 240s, 480s
    if (s_bootFetchPending.load(std::memory_order_acquire) &&
        backoffMs > 15000UL) {
      backoffMs = 15000UL;
    }
    uint32_t nextAt = millis() + backoffMs;
    s_nextRetryAt.store(nextAt == 0 ? 1 : nextAt);
  }
  s_weatherFetchRunning.store(false);
  vTaskDelete(NULL);
}

static constexpr uint32_t kWeatherLowHeapBackoffMs = 60UL * 1000UL;
static constexpr uint32_t kWeatherLowHeapScreenBackoffMs = 30UL * 1000UL;

static bool extractJsonString(const char *p, size_t len, const char *key,
                              String &outVal) {
  if (!p || !key || !key[0] || len == 0)
    return false;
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
        if (q < endAll && *q == '"') {
          q++;
          const char *start = q;
          while (q < endAll && *q != '"') q++;
          if (q > start && q < endAll) {
            outVal = "";
            outVal.concat(start, (unsigned int)(q - start));
            return true;
          }
        }
      }
    }
    scan += klen;
  }
  return false;
}

static String urlEncodeParam(const String &s) {
  static const char *kHex = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() * 2);
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else if (c == ' ') {
      out += "%20";
    } else {
      out += '%';
      out += kHex[(c >> 4) & 0x0F];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

bool fetchWeatherForCity(const String &cityQuery, String &outCityName,
                         float &outTemp, String &outDesc) {
  String trimmed = cityQuery;
  trimmed.trim();
  if (trimmed.length() < 2 || WiFi.status() != WL_CONNECTED)
    return false;

  if (!ensureDns("geocoding-api.open-meteo.com")) {
    Serial.println("[WEATHER] Geocoding DNS failed");
    return false;
  }

  String enc = urlEncodeParam(trimmed);
  char geoUrl[220];
  snprintf(geoUrl, sizeof(geoUrl),
           "http://geocoding-api.open-meteo.com/v1/search?name=%s&count=1&format=json",
           enc.c_str());

  WiFiClient client;
  client.setTimeout(6000);
  HTTPClient http;
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.setConnectTimeout(6000);
  http.setTimeout(6000);
  if (!http.begin(client, geoUrl))
    return false;

  int code = http.GET();
  if (code != 200) {
    Serial.printf("[WEATHER] Geocode error for '%s': %d\n", trimmed.c_str(), code);
    http.end();
    client.stop();
    return false;
  }

  BoundedPsramStream geoSink(2048, "weather_geo");
  if (!geoSink.ok()) {
    http.end();
    client.stop();
    return false;
  }
  int gw = http.writeToStream(&geoSink);
  http.end();
  client.stop();
  if (gw <= 0 || geoSink.length() == 0)
    return false;

  double lat = 0.0, lon = 0.0;
  if (!extractJsonNumber(geoSink.data(), geoSink.length(), "latitude", lat) ||
      !extractJsonNumber(geoSink.data(), geoSink.length(), "longitude", lon)) {
    Serial.printf("[WEATHER] City not found in geocoding: '%s'\n", trimmed.c_str());
    return false;
  }

  String resolvedName = trimmed;
  extractJsonString(geoSink.data(), geoSink.length(), "name", resolvedName);

  if (!ensureDns("api.open-meteo.com"))
    return false;

  char urlBuf[200];
  snprintf(urlBuf, sizeof(urlBuf),
           "http://api.open-meteo.com/v1/forecast?latitude=%.5f&longitude=%.5f"
           "&current=temperature_2m,weather_code&timezone=auto",
           lat, lon);

  WiFiClient wxClient;
  wxClient.setTimeout(6000);
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.setConnectTimeout(6000);
  http.setTimeout(6000);
  if (!http.begin(wxClient, urlBuf))
    return false;

  code = http.GET();
  if (code != 200) {
    Serial.printf("[WEATHER] City fetch error for '%s': %d\n",
                  resolvedName.c_str(), code);
    http.end();
    wxClient.stop();
    return false;
  }

  BoundedPsramStream wxSink(1536, "weather_city");
  if (!wxSink.ok()) {
    http.end();
    wxClient.stop();
    return false;
  }
  int ww = http.writeToStream(&wxSink);
  http.end();
  wxClient.stop();
  if (ww <= 0 || wxSink.length() == 0)
    return false;

  const char *curPtr = nullptr;
  size_t curLen = 0;
  if (!extractJsonSection(wxSink.data(), wxSink.length(), "\"current\"", curPtr, curLen))
    return false;

  double tempVal = 0.0, codeVal = 0.0;
  if (!extractJsonNumber(curPtr, curLen, "temperature_2m", tempVal))
    return false;
  extractJsonNumber(curPtr, curLen, "weather_code", codeVal);

  outCityName = resolvedName;
  outTemp = (float)tempVal;
  outDesc = getWeatherCodeDescription((int)round(codeVal));
  Serial.printf("[WEATHER] City query %s: %.1f C, %s\n",
                outCityName.c_str(), outTemp, outDesc.c_str());
  return true;
}

bool fetchWeatherAsync() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  if (shouldDeferBgFetch())
    return false;
  uint32_t retryAt = s_nextRetryAt.load();
  if (retryAt != 0 && (int32_t)(millis() - retryAt) < 0) {
    return false;
  }
  if (!hasBgFetchHeap(32000)) {
    uint32_t backoffMs = showWeatherScreen ? kWeatherLowHeapScreenBackoffMs
                                           : kWeatherLowHeapBackoffMs;
    uint32_t nextAt = millis() + backoffMs;
    s_nextRetryAt.store(nextAt == 0 ? 1 : nextAt);
    Serial.printf("[WEATHER] Low heap free=%u maxblk=%u, skipping async fetch (backoff %lus)\n",
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                  (unsigned long)(backoffMs / 1000UL));
    return false;
  }
  bool expected = false;
  if (!s_weatherFetchRunning.compare_exchange_strong(expected, true))
    return true;
  // Pin background TLS/JSON fetch to Core 0 so Core 1 loopTask doesn't contend
  BaseType_t ok = xTaskCreatePinnedToCore(weatherFetchTask, "wthr_task",
                                          kWeatherTaskStackBytes, NULL, 1, NULL, 0);
  if (ok != pdPASS) {
    s_weatherFetchError.store(true);
    s_weatherFetchRunning.store(false);
    Serial.println("[WEATHER] Failed to spawn async fetch task");
    return false;
  }
  return true;
}
