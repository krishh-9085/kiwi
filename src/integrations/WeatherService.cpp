#include "integrations/WeatherService.h"
#include "ai/shared/AiTransport.h"
#include "config/NetworkConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include <HTTPClient.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <atomic>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <math.h>
#include <stdlib.h>

static std::atomic<bool> s_weatherFetchRunning{false};
static std::atomic<bool> s_weatherFetchError{false};
static std::atomic<uint8_t> s_consecutiveFailures{0};
static std::atomic<uint32_t> s_nextRetryAt{0};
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

static constexpr uint32_t kWeatherMaxAgeMs = 3UL * 3600000UL; // 3 hours

bool hasValidWeatherData() {
  uint32_t now = millis();
  if (!displayLock(100)) {
    return lastWeatherFetchAt != 0 &&
           (uint32_t)(now - lastWeatherFetchAt) <= kWeatherMaxAgeMs &&
           weatherCode >= 0;
  }
  bool ok = (lastWeatherFetchAt != 0 &&
             (uint32_t)(now - lastWeatherFetchAt) <= kWeatherMaxAgeMs &&
             weatherCode >= 0 && weatherDesc.length() > 0);
  displayUnlock();
  return ok;
}

bool shouldRefreshWeather(uint32_t maxAgeMs) {
  if (!hasValidWeatherData())
    return true;
  return (uint32_t)(millis() - lastWeatherFetchAt) > maxAgeMs;
}

void invalidateWeatherCache() {
  s_nextRetryAt.store(0);
  s_consecutiveFailures.store(0);
  if (displayLock(100)) {
    lastWeatherFetchAt = 0;
    displayUnlock();
  } else {
    lastWeatherFetchAt = 0;
  }
}

static bool extractJsonSection(const String &payload, const char *sectionKey,
                               String &outObj) {
  const char *p = payload.c_str();
  size_t klen = strlen(sectionKey);
  const char *pos = strstr(p, sectionKey);
  while (pos) {
    const char *q = pos + klen;
    while (*q && isspace((unsigned char)*q)) {
      q++;
    }
    if (*q == ':') {
      q++;
      while (*q && isspace((unsigned char)*q)) {
        q++;
      }
      if (*q == '{') {
        int start = (int)(q - p);
        int depth = 0;
        int end = -1;
        for (int idx = start; idx < (int)payload.length(); idx++) {
          char c = payload[idx];
          if (c == '{') depth++;
          else if (c == '}') {
            depth--;
            if (depth == 0) {
              end = idx;
              break;
            }
          }
        }
        if (end > start) {
          outObj = payload.substring(start, end + 1);
          return true;
        }
      }
    }
    pos = strstr(pos + klen, sectionKey);
  }
  return false;
}

static bool extractJsonNumber(const String &obj, const char *key, double &outVal) {
  if (!key || !key[0])
    return false;
  const char *p = obj.c_str();
  size_t klen = strlen(key);
  const char *scan = p;
  while ((scan = strstr(scan, key)) != nullptr) {
    if (scan > p && scan[-1] == '"' && scan[klen] == '"') {
      const char *q = scan + klen + 1;
      while (*q && isspace((unsigned char)*q)) {
        q++;
      }
      if (*q == ':') {
        q++;
        while (*q && isspace((unsigned char)*q)) {
          q++;
        }
        if (*q == '[') {
          q++;
          while (*q && isspace((unsigned char)*q)) {
            q++;
          }
        }
        char *endPtr = nullptr;
        double v = strtod(q, &endPtr);
        if (endPtr != q && isfinite(v)) {
          outVal = v;
          return true;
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

  String latRaw;
  String lonRaw;
  String citySnap;
  float prevTemp = 0.0f;
  int prevHumidity = 0;
  int prevCode = -1;
  String prevDesc;
  float prevWind = 0.0f;

  if (!displayLock(250)) {
    Serial.println("[WEATHER] Could not lock display state; skipping fetch");
    return false;
  }
  weatherLat.trim();
  weatherLon.trim();
  if (weatherLat.length() == 0 || weatherLon.length() == 0) {
    weatherLat = "28.6139";
    weatherLon = "77.2090";
    if (weatherCity.length() == 0 || weatherCity == "Delhi") {
      weatherCity = "Delhi (default)";
    }
  }
  latRaw = weatherLat;
  lonRaw = weatherLon;
  citySnap = weatherCity;
  prevTemp = weatherTemp;
  prevHumidity = weatherHumidity;
  prevCode = weatherCode;
  prevDesc = weatherDesc;
  prevWind = weatherWind;
  displayUnlock();

  double latVal = 0.0;
  double lonVal = 0.0;
  if (!parseFiniteCoord(latRaw, -90.0, 90.0, latVal) ||
      !parseFiniteCoord(lonRaw, -180.0, 180.0, lonVal)) {
    Serial.println("[WEATHER] Invalid coordinates configured");
    return false;
  }

  if (!hasTlsFetchHeap(26000)) {
    Serial.printf("[WEATHER] Low heap (%u B), aborting HTTPS fetch\n",
                  (unsigned)ESP.getFreeHeap());
    return false;
  }

  if (!ensureDns("api.open-meteo.com")) {
    Serial.println("[WEATHER] DNS lookup failed for api.open-meteo.com");
    return false;
  }

  char urlBuf[280];
  snprintf(urlBuf, sizeof(urlBuf),
           "https://api.open-meteo.com/v1/forecast?latitude=%.6f&longitude=%.6f"
           "&current=temperature_2m,relative_humidity_2m,apparent_temperature,"
           "weather_code,wind_speed_10m"
           "&daily=temperature_2m_max,temperature_2m_min,"
           "precipitation_probability_max&forecast_days=1&timezone=auto",
           latVal, lonVal);
  // Privacy: log city name only, never raw GPS coordinates
  Serial.printf("[WEATHER] Fetching forecast for %s...\n", citySnap.c_str());

  WiFiClientSecure client;
  client.setCACert(kKiwiCloudRootCas);
  client.setTimeout(6000);
  client.setHandshakeTimeout(8);
  client.setNoDelay(true);

  HTTPClient http;
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  http.setConnectTimeout(5000);
  http.setTimeout(6000);
  if (!http.begin(client, urlBuf)) {
    Serial.println("[WEATHER] Failed to begin HTTPS");
    return false;
  }

  int code = http.GET();
  if (code != 200) {
    if (code < 0) {
      Serial.printf("[WEATHER] HTTP GET error: %d (%s)\n", code,
                    HTTPClient::errorToString(code).c_str());
    } else {
      Serial.printf("[WEATHER] HTTP response: %d\n", code);
    }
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

  String payload;
  payload.reserve(contentLen > 0
                      ? min(contentLen + 1, (int)kMaxWeatherPayloadBytes + 1)
                      : 1024);
  BoundedStringStream sink(payload, kMaxWeatherPayloadBytes);
  int written = http.writeToStream(&sink);
  http.end();
  client.stop();

  if (written <= 0 || sink.overflowed() || payload.length() == 0) {
    Serial.printf("[WEATHER] Body read failed: written=%d (%s), len=%u, overflow=%d\n",
                  written, HTTPClient::errorToString(written).c_str(),
                  (unsigned)payload.length(), sink.overflowed() ? 1 : 0);
    return false;
  }

  String cur;
  if (!extractJsonSection(payload, "\"current\"", cur)) {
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

  if (extractJsonNumber(cur, "temperature_2m", num) &&
      num >= -60.0 && num <= 65.0) {
    newTemp = (float)num;
    gotTemp = true;
  }
  if (extractJsonNumber(cur, "relative_humidity_2m", num) &&
      num >= 0.0 && num <= 100.0) {
    newHumidity = (int)lround(num);
  }
  if (extractJsonNumber(cur, "apparent_temperature", num) &&
      num >= -70.0 && num <= 75.0) {
    s_feelsLike.store((float)num);
  }
  if (extractJsonNumber(cur, "weather_code", num) &&
      num >= 0.0 && num <= 99.0) {
    newCode = (int)lround(num);
    newDesc = getWeatherCodeDescription(newCode);
    gotCode = true;
  }
  if (extractJsonNumber(cur, "wind_speed_10m", num) &&
      num >= 0.0 && num <= 250.0) {
    newWind = (float)num;
  }

  String daily;
  if (extractJsonSection(payload, "\"daily\"", daily)) {
    if (extractJsonNumber(daily, "temperature_2m_max", num) &&
        num >= -60.0 && num <= 65.0) {
      s_dailyMax.store((float)num);
    }
    if (extractJsonNumber(daily, "temperature_2m_min", num) &&
        num >= -60.0 && num <= 65.0) {
      s_dailyMin.store((float)num);
    }
    if (extractJsonNumber(daily, "precipitation_probability_max", num) &&
        num >= 0.0 && num <= 100.0) {
      s_rainChance.store((int)lround(num));
    }
  }

  if (!gotTemp && !gotCode) {
    Serial.println("[WEATHER] No valid weather fields parsed");
    return false;
  }

  if (!displayLock(1000)) {
    Serial.println(
        "[WEATHER] Failed to acquire displayLock; dropping stale update");
    return false;
  }
  // Drop stale result if user changed location while fetch was in flight
  if (weatherLat != latRaw || weatherLon != lonRaw) {
    displayUnlock();
    Serial.println("[WEATHER] Location changed during fetch; discarding stale data");
    return false;
  }
  if (gotTemp)
    weatherTemp = newTemp;
  weatherHumidity = newHumidity;
  if (gotCode) {
    weatherCode = newCode;
    weatherDesc = newDesc;
  }
  weatherWind = newWind;
  if (gotTemp && gotCode) {
    lastWeatherFetchAt = millis();
    if (lastWeatherFetchAt == 0)
      lastWeatherFetchAt = 1;
  }
  displayUnlock();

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
  waitMs(12500, []() -> bool {
    return !isWeatherFetchRunning() || (bool)cancelRequest;
  });
  return !isWeatherFetchRunning() && !hasWeatherFetchError() &&
         hasValidWeatherData();
}

static void weatherFetchTask(void *param) {
  (void)param;
  bool ok = fetchWeatherImpl();
  s_weatherFetchError.store(!ok);
  if (ok) {
    s_consecutiveFailures.store(0);
    s_nextRetryAt.store(0);
  } else {
    uint8_t fails = s_consecutiveFailures.load();
    if (fails < 5)
      fails++;
    s_consecutiveFailures.store(fails);
    uint32_t backoffMs = 30000UL << (fails - 1); // 30s, 60s, 120s, 240s, 480s
    uint32_t nextAt = millis() + backoffMs;
    s_nextRetryAt.store(nextAt == 0 ? 1 : nextAt);
  }
  s_weatherFetchRunning.store(false);
  vTaskDelete(NULL);
}

bool fetchWeatherAsync() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  uint32_t retryAt = s_nextRetryAt.load();
  if (retryAt != 0 && (int32_t)(millis() - retryAt) < 0) {
    return false;
  }
  if (!hasTlsFetchHeap(32000)) {
    Serial.printf("[WEATHER] Low heap (%u B), skipping async fetch\n",
                  (unsigned)ESP.getFreeHeap());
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
