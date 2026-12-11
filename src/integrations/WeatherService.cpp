#include "integrations/WeatherService.h"
#include "ai/AiTransport.h"
#include "config/AppConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/FaceDisplay.h"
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
static constexpr size_t kMaxWeatherPayloadBytes = 16384;
static constexpr size_t kWeatherTaskStackBytes = 10240;

class BoundedStringStream final : public Stream {
public:
  BoundedStringStream(String &out, size_t maxBytes)
      : out_(out), maxBytes_(maxBytes) {}

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

  size_t write(uint8_t b) override { return write(&b, 1); }

  size_t write(const uint8_t *buf, size_t size) override {
    if (!buf || size == 0)
      return 0;
    if (out_.length() + size > maxBytes_) {
      overflowed_ = true;
      setWriteError(1);
      return 0;
    }
    out_.concat((const char *)buf, (unsigned int)size);
    return size;
  }

  bool overflowed() const { return overflowed_; }

private:
  String &out_;
  size_t maxBytes_;
  bool overflowed_ = false;
};

bool isWeatherFetchRunning() { return s_weatherFetchRunning.load(); }
bool hasWeatherFetchError() { return s_weatherFetchError.load(); }

bool hasValidWeatherData() {
  if (!displayLock(100)) {
    return lastWeatherFetchAt != 0 && weatherCode >= 0;
  }
  bool ok = (lastWeatherFetchAt != 0 && weatherCode >= 0 &&
             weatherDesc.length() > 0);
  displayUnlock();
  return ok;
}

bool shouldRefreshWeather(uint32_t maxAgeMs) {
  if (!hasValidWeatherData())
    return true;
  return (uint32_t)(millis() - lastWeatherFetchAt) > maxAgeMs;
}

static bool hasWeatherFetchHeap(uint32_t minNoPsramHeap) {
  if (psramFound() && ESP.getFreePsram() >= 65536) {
    return ESP.getFreeHeap() >= 24000;
  }
  return ESP.getFreeHeap() >= minNoPsramHeap;
}

static bool extractCurrentObject(const String &payload, String &outObj) {
  const char *p = payload.c_str();
  const char *needle = "\"current\"";
  const char *pos = strstr(p, needle);
  while (pos) {
    const char *q = pos + 9;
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
        int end = payload.indexOf('}', start + 1);
        if (end > start) {
          outObj = payload.substring(start, end + 1);
          return true;
        }
      }
    }
    pos = strstr(pos + 9, needle);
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
  case 61:
  case 63:
  case 65:
    return "Rainy";
  case 71:
  case 73:
  case 75:
    return "Snowy";
  case 80:
  case 81:
  case 82:
    return "Rain Showers";
  case 95:
  case 96:
  case 99:
    return "Thunderstorm";
  default:
    return "Pleasant";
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
  int prevCode = 0;
  String prevDesc;

  if (!displayLock(250)) {
    Serial.println("[WEATHER] Could not lock display state; skipping fetch");
    return false;
  }
  weatherLat.trim();
  weatherLon.trim();
  if (weatherLat.length() == 0 || weatherLon.length() == 0) {
    weatherLat = "28.6139";
    weatherLon = "77.2090";
  }
  latRaw = weatherLat;
  lonRaw = weatherLon;
  citySnap = weatherCity;
  prevTemp = weatherTemp;
  prevCode = weatherCode;
  prevDesc = weatherDesc;
  displayUnlock();

  double latVal = 0.0;
  double lonVal = 0.0;
  if (!parseFiniteCoord(latRaw, -90.0, 90.0, latVal) ||
      !parseFiniteCoord(lonRaw, -180.0, 180.0, lonVal)) {
    Serial.printf("[WEATHER] Invalid coordinates: lat='%s' lon='%s'\n",
                  latRaw.c_str(), lonRaw.c_str());
    return false;
  }

  if (!hasWeatherFetchHeap(26000)) {
    Serial.printf("[WEATHER] Low heap (%u B), aborting HTTPS fetch\n",
                  (unsigned)ESP.getFreeHeap());
    return false;
  }

  if (!ensureDns("api.open-meteo.com")) {
    Serial.println("[WEATHER] DNS lookup failed for api.open-meteo.com");
    return false;
  }

  char urlBuf[192];
  snprintf(urlBuf, sizeof(urlBuf),
           "https://api.open-meteo.com/v1/forecast?latitude=%.6f&longitude=%.6f"
           "&current=temperature_2m,relative_humidity_2m,weather_code,wind_"
           "speed_10m",
           latVal, lonVal);
  Serial.printf("[WEATHER] Fetching: %s\n", urlBuf);

  WiFiClientSecure client;
  client.setCACert(kKiwiTrustedRootCas);
  client.setTimeout(6000);

  HTTPClient http;
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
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
  if (!extractCurrentObject(payload, cur)) {
    Serial.println("[WEATHER] Current block missing");
    return false;
  }

  float newTemp = prevTemp;
  int newHumidity = 0;
  int newCode = prevCode;
  String newDesc = prevDesc;
  float newWind = 0.0f;
  double num = 0.0;
  bool gotCoreMetric = false;

  if (extractJsonNumber(cur, "temperature_2m", num)) {
    newTemp = (float)num;
    gotCoreMetric = true;
  }
  if (extractJsonNumber(cur, "relative_humidity_2m", num)) {
    newHumidity = (int)lround(num);
  }
  if (extractJsonNumber(cur, "weather_code", num)) {
    newCode = (int)lround(num);
    newDesc = getWeatherCodeDescription(newCode);
    gotCoreMetric = true;
  }
  if (extractJsonNumber(cur, "wind_speed_10m", num)) {
    newWind = (float)num;
  }

  if (!gotCoreMetric) {
    Serial.println("[WEATHER] No valid weather fields parsed");
    return false;
  }

  if (!displayLock(1000)) {
    Serial.println(
        "[WEATHER] Failed to acquire displayLock; dropping stale update");
    return false;
  }
  weatherTemp = newTemp;
  weatherHumidity = newHumidity;
  weatherCode = newCode;
  weatherDesc = newDesc;
  weatherWind = newWind;
  lastWeatherFetchAt = millis();
  if (lastWeatherFetchAt == 0)
    lastWeatherFetchAt = 1;
  displayUnlock();

  Serial.printf("[WEATHER] %s: %.1f C, %s, H:%d%%, Wind:%.1f km/h\n",
                citySnap.c_str(), newTemp, newDesc.c_str(), newHumidity,
                newWind);
  return true;
}

bool fetchWeather() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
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
  s_weatherFetchRunning.store(false);
  vTaskDelete(NULL);
}

bool fetchWeatherAsync() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  if (!hasWeatherFetchHeap(32000)) {
    Serial.printf("[WEATHER] Low heap (%u B), skipping async fetch\n",
                  (unsigned)ESP.getFreeHeap());
    return false;
  }
  bool expected = false;
  if (!s_weatherFetchRunning.compare_exchange_strong(expected, true))
    return true;
  BaseType_t ok = xTaskCreatePinnedToCore(weatherFetchTask, "wthr_task",
                                          kWeatherTaskStackBytes, NULL, 1, NULL, 1);
  if (ok != pdPASS) {
    s_weatherFetchError.store(true);
    s_weatherFetchRunning.store(false);
    Serial.println("[WEATHER] Failed to spawn async fetch task");
    return false;
  }
  return true;
}
