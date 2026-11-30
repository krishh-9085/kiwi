#include "integrations/WledService.h"
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include "config/AppConfig.h"
#include "core/Timing.h"
#include "net/WifiManager.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static constexpr size_t kMaxWledEffectsBytes = 8192;
static portMUX_TYPE s_wledInitMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_wledMutex = NULL;
static inline void ensureWledMutex() {
  if (s_wledMutex)
    return;
  SemaphoreHandle_t created = xSemaphoreCreateMutex();
  portENTER_CRITICAL(&s_wledInitMux);
  if (!s_wledMutex) {
    s_wledMutex = created;
    created = NULL;
  }
  portEXIT_CRITICAL(&s_wledInitMux);
  if (created)
    vSemaphoreDelete(created);
}
static inline bool wledLock(uint32_t ms = 100) {
  ensureWledMutex();
  if (!s_wledMutex)
    return false;
  return xSemaphoreTake(s_wledMutex, pdMS_TO_TICKS(ms)) == pdTRUE;
}
static inline void wledUnlock() {
  if (s_wledMutex)
    xSemaphoreGive(s_wledMutex);
}

static String discoveredWledIp = "";
static String manualWledIp = "";
static uint32_t lastDiscoveryAttempt = 0;
static String wledEffectsJson = "";
static TaskHandle_t s_wledDiscoveryTaskHandle = NULL;
static volatile bool s_wledDiscoveryActive = false;

struct WledStaticEffect {
  const char *name;
  int id;
};

// Standard WLED effect IDs fallback table (covers all 160+ effects)
static const WledStaticEffect STATIC_EFFECTS[] = {
  {"Solid", 0}, {"Blink", 1}, {"Breathe", 2}, {"Wipe", 3}, {"Wipe Random", 4},
  {"Random Colors", 5}, {"Sweep", 6}, {"Dynamic", 7}, {"Colorloop", 8}, {"Rainbow", 9},
  {"Scan", 10}, {"Dual Scan", 11}, {"Fade", 12}, {"Chase", 13}, {"Chase Rainbow", 14},
  {"Running", 15}, {"Saw", 16}, {"Twinkle", 17}, {"Dissolve", 18}, {"Dissolve Rnd", 19},
  {"Sparkle", 20}, {"Dark Sparkle", 21}, {"Sparkle+", 22}, {"Strobe", 23}, {"Strobe Rainbow", 24},
  {"Mega Strobe", 25}, {"Blink Rainbow", 26}, {"Android", 27}, {"Chase Flash", 28},
  {"Chase Flash Rnd", 29}, {"Rainbow Runner", 30}, {"Candle", 35}, {"Fireworks", 36},
  {"Fireworks 1D", 37}, {"Aurora", 38}, {"Fire 2012", 42}, {"Colorwaves", 43},
  {"Bpm", 44}, {"Fill Noise", 45}, {"Noise 1", 46}, {"Noise 2", 47}, {"Noise 3", 48},
  {"Noise 4", 49}, {"Colortwinkles", 50}, {"Lake", 51}, {"Meteor", 52}, {"Railway", 54},
  {"Ripple", 55}, {"Lighthouse", 57}, {"Heartbeat", 62}, {"PacMan", 65}, {"Percent", 66},
  {"Ripple Rainbow", 67}, {"TV Simulator", 70}, {"Twinklefox", 71}, {"Twinklecat", 72},
  {"Halloween Eyes", 73}, {"Twinkle", 74}, {"Pacifica", 75}, {"Candle Multi", 76},
  {"Solid Glitter", 77}, {"Sunrise", 78}, {"Phased", 79}, {"Oscillate", 80},
  {"Lightning", 81}, {"Drip", 82}, {"Plasma", 83}, {"Fireworks Starburst", 84},
  {"Popcorn", 85}, {"Fire Flicker", 86}, {"Rain", 88}, {"Tetrix", 89},
  {"ICU", 91}, {"Multi Comet", 92}, {"Stream", 93}, {"Glitter", 94},
  {"Washing Machine", 95}, {"Sinelon", 97}, {"Spots", 98}, {"Stream 2", 100},
  {"Police", 101}, {"Two Dots", 102}, {"Fairytwinkle", 103}, {"Fairy", 104},
  {"Waterfall", 105}, {"Blends", 115}, {"Flow", 116}, {"Chunchun", 117},
  {"Dancing Shadows", 118}, {"DJ Light", 119}, {"Rocktaves", 120}, {"Freqwave", 121},
  {"Freqmatrix", 122}, {"Freqpixels", 123}, {"Freqmap", 124}, {"Noisefire", 125},
  {"Noisemove", 126}, {"Noisemeter", 127}, {"Gravcenter", 128}, {"Gravcentric", 129},
  {"Gravfreq", 130}, {"Gravimeter", 131}, {"Matripix", 132}, {"Midnoise", 133},
  {"Pixelwave", 134}, {"Plasmoid", 135}, {"Puddles", 136}, {"Puddlepeak", 137},
  {"Ripple Peak", 138}, {"Rolling Balls", 139}, {"Shimmer", 140}, {"Sine", 141},
  {"Slow Transition", 142}, {"Spots Fade", 143}, {"Traffic Light", 144}, {"Tri Fade", 145},
  {"Tri Wipe", 146}, {"Twinkleup", 147}, {"Wavesins", 148}, {"Noise Pal", 149},
  {"Perlin Move", 150}, {"Phased Noise", 151}, {"Pixels", 152}, {"Color Clouds", 153},
  {"Colorful", 154}, {"Dynamic Smooth", 155}, {"Flow Stripe", 156}, {"Loading", 157},
  {"PS Fire 1D", 158}, {"PS Fireworks 1D", 159}, {"PS GEQ 1D", 160}, {"PS Hourglass", 161},
  {"PS Pinball", 162}, {"PS Sonic Boom", 163}, {"PS Sonic Stream", 164}, {"PS Sparkler", 165},
  {"PS Spray 1D", 166}, {"PS Springy", 167}, {"PS Starburst", 168}, {"PS 1D Balance", 169},
  {"PS Chase", 170}, {"PS Dancing Shadows", 171}, {"PS DripDrop", 172},
  {"Bouncing Balls", 173}, {"Blurz", 174},
  {nullptr, -1}
};

bool isWledDiscovered() {
  bool ok = false;
  if (wledLock()) {
    ok = discoveredWledIp.length() > 0 || manualWledIp.length() > 0;
    wledUnlock();
  }
  return ok;
}

String getWledIp() {
  String ip;
  if (wledLock()) {
    ip = (manualWledIp.length() > 0) ? manualWledIp : discoveredWledIp;
    wledUnlock();
  }
  return ip;
}

void setWledManualIp(const String &ip) {
  String trimmed = ip;
  trimmed.trim();
  if (wledLock()) {
    manualWledIp = trimmed;
    if (manualWledIp.length() > 0) {
      discoveredWledIp = manualWledIp;
    }
    wledUnlock();
  }
  if (trimmed.length() > 0) {
    Serial.printf("[WLED] Manual IP configured: %s\n", trimmed.c_str());
  }
}

bool fetchWledEffectsList() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  String ip = getWledIp();
  if (!ip.length())
    return false;

  HTTPClient http;
  WiFiClient client;
  http.setConnectTimeout(500);
  http.setTimeout(1000);
  String url = "http://" + ip + "/json/eff";
  if (!http.begin(client, url))
    return false;

  int code = http.GET();
  if (code == 200) {
    int sz = http.getSize();
    if (sz > (int)kMaxWledEffectsBytes) {
      Serial.printf("[WLED] Effects response too large (%d B), skipping\n", sz);
      http.end();
      client.stop();
      return false;
    }
    String body;
    body.reserve(sz > 0 ? min(sz + 1, (int)kMaxWledEffectsBytes + 1) : 1024);
    WiFiClient *stream = http.getStreamPtr();
    uint8_t chunk[256];
    uint32_t lastReadAt = millis();
    bool ok = true;
    while ((http.connected() || stream->available() > 0) &&
           (sz < 0 || body.length() < (size_t)sz)) {
      size_t avail = stream->available();
      if (avail > 0) {
        size_t want = avail > sizeof(chunk) ? sizeof(chunk) : avail;
        int n = stream->read(chunk, want);
        if (n > 0) {
          if (body.length() + (size_t)n > kMaxWledEffectsBytes) {
            Serial.println("[WLED] Effects JSON exceeded 8 KB cap; truncating");
            ok = false;
            break;
          }
          body.concat((const char *)chunk, (unsigned int)n);
          lastReadAt = millis();
        }
      } else {
        if (millis() - lastReadAt > 1000) {
          ok = false;
          break;
        }
        vTaskDelay(2 / portTICK_PERIOD_MS);
      }
    }
    http.end();
    client.stop();
    if (!ok || body.length() == 0)
      return false;

    size_t len = body.length();
    if (wledLock()) {
      wledEffectsJson = body;
      wledUnlock();
    }
    Serial.printf("[WLED] Synced %d bytes of effects from %s\n", (int)len, ip.c_str());
    return true;
  }
  http.end();
  client.stop();
  return false;
}

static void wledDiscoveryTask(void *param) {
  (void)param;
  s_wledDiscoveryActive = true;

  String mIp;
  if (wledLock()) {
    mIp = manualWledIp;
    wledUnlock();
  }

  if (mIp.length() > 0) {
    fetchWledEffectsList();
    s_wledDiscoveryActive = false;
    s_wledDiscoveryTaskHandle = NULL;
    vTaskDelete(NULL);
    return;
  }

  Serial.println("[WLED] Auto-discovering WLED in background via mDNS...");

  String foundIp = "";
  String foundHost = "";
  if (mdnsQueryLock(15000)) {
    // 1. Try discovering via standard WLED mDNS service '_wled._tcp'
    int n = MDNS.queryService("wled", "tcp");
    if (n > 0) {
      foundIp = MDNS.address(0).toString();
      foundHost = MDNS.hostname(0);
    } else {
      // 2. Fallback: Query default hostname 'wled.local' with short 800ms timeout
      IPAddress hostIp = MDNS.queryHost("wled", 800);
      if (hostIp != INADDR_NONE && hostIp != IPAddress(0, 0, 0, 0)) {
        foundIp = hostIp.toString();
        foundHost = "wled.local";
      }
    }
    mdnsQueryUnlock();
  }

  if (foundIp.length() > 0) {
    if (wledLock()) {
      discoveredWledIp = foundIp;
      wledUnlock();
    }
    Serial.printf("[WLED] Found WLED: %s (%s)\n", foundIp.c_str(),
                  foundHost.c_str());
    addTerminalLog("[WLED] Light found at " + foundIp);
    fetchWledEffectsList();
  } else {
    Serial.println("[WLED] No WLED light found on network (scan complete)");
  }

  s_wledDiscoveryActive = false;
  s_wledDiscoveryTaskHandle = NULL;
  vTaskDelete(NULL);
}

bool isWledDiscoveryRunning() {
  return s_wledDiscoveryActive;
}

bool discoverWledAsync(bool force) {
  if (WiFi.status() != WL_CONNECTED)
    return false;

  String mIp;
  String dIp;
  bool hasEff = false;
  if (wledLock()) {
    mIp = manualWledIp;
    if (mIp.length() > 0) {
      discoveredWledIp = mIp;
    }
    dIp = discoveredWledIp;
    hasEff = wledEffectsJson.length() > 0;
    wledUnlock();
  }

  if (mIp.length() > 0) {
    if (hasEff || s_wledDiscoveryActive)
      return true;
    s_wledDiscoveryActive = true;
    BaseType_t res = xTaskCreate(wledDiscoveryTask, "wled_disc_task", 4096, NULL,
                                 1, &s_wledDiscoveryTaskHandle);
    if (res != pdPASS) {
      s_wledDiscoveryActive = false;
      s_wledDiscoveryTaskHandle = NULL;
    }
    return true;
  }

  if (dIp.length() > 0 && !force)
    return true;

  if (s_wledDiscoveryActive)
    return true; // Already actively scanning in background

  // Rate-limit discovery attempts to avoid network congestion
  if (!force && millis() - lastDiscoveryAttempt < 15000)
    return false;
  lastDiscoveryAttempt = millis();

  s_wledDiscoveryActive = true;
  BaseType_t res = xTaskCreate(wledDiscoveryTask, "wled_disc_task", 4096, NULL, 1, &s_wledDiscoveryTaskHandle);
  if (res != pdPASS) {
    Serial.println("[WLED] Failed to spawn background discovery task");
    s_wledDiscoveryActive = false;
    s_wledDiscoveryTaskHandle = NULL;
    return false;
  }
  return true;
}

bool discoverWled(bool force) {
  discoverWledAsync(force);
  return isWledDiscovered();
}

struct WledCmdItem {
  char urlParams[164];
};

static QueueHandle_t s_wledCmdQueue = NULL;
static TaskHandle_t s_wledCmdTaskHandle = NULL;

static bool sendWledCommandSync(const char *urlParams) {
  if (WiFi.status() != WL_CONNECTED)
    return false;

  String ip = getWledIp();
  if (!ip.length())
    return false;

  HTTPClient http;
  WiFiClient client;
  http.setConnectTimeout(400);
  http.setTimeout(800);
  String url = "http://" + ip + "/win" + String(urlParams);

  if (!http.begin(client, url))
    return false;

  int code = http.GET();
  http.end();
  client.stop();

  if (code > 0) {
    Serial.printf("[WLED] Command OK (%d): %s\n", code, urlParams);
    return true;
  } else {
    Serial.printf("[WLED] Command failed (%d), will re-scan IP on next command\n", code);
    if (wledLock()) {
      if (!manualWledIp.length()) {
        discoveredWledIp = ""; // Allow re-discovery next time if IP changed
      }
      wledUnlock();
    }
    return false;
  }
}

static void wledCmdWorkerTask(void *param) {
  (void)param;
  WledCmdItem item;
  for (;;) {
    if (xQueueReceive(s_wledCmdQueue, &item, portMAX_DELAY) == pdTRUE) {
      item.urlParams[sizeof(item.urlParams) - 1] = '\0';
      sendWledCommandSync(item.urlParams);
    }
  }
}

static bool ensureWledWorker() {
  if (s_wledCmdQueue && s_wledCmdTaskHandle)
    return true;

  if (!s_wledCmdQueue) {
    QueueHandle_t q = xQueueCreate(8, sizeof(WledCmdItem));
    portENTER_CRITICAL(&s_wledInitMux);
    if (!s_wledCmdQueue) {
      s_wledCmdQueue = q;
      q = NULL;
    }
    portEXIT_CRITICAL(&s_wledInitMux);
    if (q)
      vQueueDelete(q);
  }
  if (!s_wledCmdQueue)
    return false;

  if (!s_wledCmdTaskHandle) {
    TaskHandle_t handle = NULL;
    if (xTaskCreate(wledCmdWorkerTask, "wled_cmd_task", 4096, NULL, 1, &handle) != pdPASS) {
      return false;
    }
    portENTER_CRITICAL(&s_wledInitMux);
    if (!s_wledCmdTaskHandle) {
      s_wledCmdTaskHandle = handle;
      handle = NULL;
    }
    portEXIT_CRITICAL(&s_wledInitMux);
    if (handle)
      vTaskDelete(handle);
  }
  return true;
}

bool sendWledCommand(const String &urlParams) {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  if (urlParams.length() == 0 || urlParams.length() >= sizeof(WledCmdItem::urlParams))
    return false;

  String ip = getWledIp();
  if (!ip.length()) {
    discoverWledAsync(false);
    return false;
  }

  if (!ensureWledWorker())
    return false;

  WledCmdItem item;
  strlcpy(item.urlParams, urlParams.c_str(), sizeof(item.urlParams));
  if (xQueueSend(s_wledCmdQueue, &item, 0) != pdTRUE) {
    Serial.println("[WLED] Command queue full, dropping oldest/new command");
    return false;
  }
  return true;
}

bool setWledPower(bool on) {
  return sendWledCommand(on ? "&T=1" : "&T=0");
}

bool setWledBrightness(uint8_t brightness) {
  return sendWledCommand("&T=1&A=" + String(brightness));
}

bool adjustWledBrightness(int delta) {
  return sendWledCommand("&T=1&A=~" + String(delta));
}

bool setWledColor(uint8_t r, uint8_t g, uint8_t b, int brightness) {
  String cmd = "&T=1&R=" + String(r) + "&G=" + String(g) + "&B=" + String(b) + "&FX=0";
  if (brightness >= 0) {
    cmd += "&A=" + String(constrain(brightness, 0, 255));
  }
  return sendWledCommand(cmd);
}

int findWledEffectId(const String &query, String *outMatchedName) {
  String q = query;
  q.toLowerCase();
  q.trim();

  // Clean filler words
  String cleanQ = q;
  cleanQ.replace("mode", "");
  cleanQ.replace("light", "");
  cleanQ.replace("lights", "");
  cleanQ.replace("batti", "");
  cleanQ.replace("bulb", "");
  cleanQ.replace("lamp", "");
  cleanQ.replace("effect", "");
  cleanQ.replace("kardo", "");
  cleanQ.replace("kar do", "");
  cleanQ.replace("lagao", "");
  cleanQ.replace("chalao", "");
  cleanQ.replace("dikhao", "");
  cleanQ.replace("chahiye", "");
  cleanQ.trim();

  if (!cleanQ.length())
    cleanQ = q;

  // If live JSON list has not been fetched yet, try fetching it
  String effectsSnap;
  if (wledLock()) {
    effectsSnap = wledEffectsJson;
    wledUnlock();
  }
  if (!effectsSnap.length() && WiFi.status() == WL_CONNECTED && getWledIp().length()) {
    discoverWledAsync(false);
  }

  // 1. If we have live JSON list from WLED device, parse dynamically!
  if (effectsSnap.length() > 0) {
    int currentId = 0;
    int p = 0;
    int bestId = -1;
    int bestScore = 0;
    String bestName = "";

    while (p < (int)effectsSnap.length()) {
      int startQ = effectsSnap.indexOf('"', p);
      if (startQ < 0) break;
      int endQ = effectsSnap.indexOf('"', startQ + 1);
      if (endQ < 0) break;

      String name = effectsSnap.substring(startQ + 1, endQ);
      p = endQ + 1;

      // In WLED 0.14, strip UI flags after '@' e.g. "Android@,!;" -> "Android"
      int atPos = name.indexOf('@');
      if (atPos >= 0) {
        name = name.substring(0, atPos);
      }
      name.trim();

      String norm = name;
      norm.toLowerCase();

      // Exact match with cleanQ or q
      if (norm == cleanQ || norm == q) {
        if (outMatchedName) *outMatchedName = name;
        return currentId;
      }

      // Substring match
      if (q.indexOf(norm) >= 0 || (norm.length() >= 3 && cleanQ.indexOf(norm) >= 0) ||
          (cleanQ.length() >= 4 && norm.indexOf(cleanQ) >= 0)) {
        int score = norm.length();
        if (score > bestScore) {
          bestScore = score;
          bestId = currentId;
          bestName = name;
        }
      }

      currentId++;
    }

    if (bestId >= 0) {
      if (outMatchedName) *outMatchedName = bestName;
      return bestId;
    }
  }

  // 2. Fallback to comprehensive static table (zero-heap scan until match)
  int bestStaticId = -1;
  int bestStaticScore = 0;
  const char *bestStaticName = nullptr;

  auto asciiEqLower = [](const char *raw, size_t rawLen, const String &lowerTarget) -> bool {
    if (rawLen != lowerTarget.length())
      return false;
    for (size_t j = 0; j < rawLen; j++) {
      char c = raw[j];
      if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
      if (c != lowerTarget[j])
        return false;
    }
    return true;
  };

  auto rawContainsLower = [](const char *hayRaw, size_t hayLen, const String &needleLower) -> bool {
    size_t nLen = needleLower.length();
    if (nLen == 0)
      return true;
    if (nLen > hayLen)
      return false;
    for (size_t start = 0; start <= hayLen - nLen; start++) {
      bool ok = true;
      for (size_t j = 0; j < nLen; j++) {
        char c = hayRaw[start + j];
        if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
        if (c != needleLower[j]) {
          ok = false;
          break;
        }
      }
      if (ok)
        return true;
    }
    return false;
  };

  auto lowerContainsRaw = [](const String &hayLower, const char *needleRaw, size_t needleLen) -> bool {
    size_t hLen = hayLower.length();
    if (needleLen == 0)
      return true;
    if (needleLen > hLen)
      return false;
    for (size_t start = 0; start <= hLen - needleLen; start++) {
      bool ok = true;
      for (size_t j = 0; j < needleLen; j++) {
        char c = needleRaw[j];
        if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
        if (hayLower[start + j] != c) {
          ok = false;
          break;
        }
      }
      if (ok)
        return true;
    }
    return false;
  };

  for (int i = 0; STATIC_EFFECTS[i].name != nullptr; i++) {
    const char *rawName = STATIC_EFFECTS[i].name;
    size_t rawLen = strlen(rawName);

    if (asciiEqLower(rawName, rawLen, cleanQ) || asciiEqLower(rawName, rawLen, q)) {
      if (outMatchedName) *outMatchedName = String(rawName);
      return STATIC_EFFECTS[i].id;
    }

    if (lowerContainsRaw(q, rawName, rawLen) ||
        (rawLen >= 3 && lowerContainsRaw(cleanQ, rawName, rawLen)) ||
        (cleanQ.length() >= 4 && rawContainsLower(rawName, rawLen, cleanQ))) {
      int score = (int)rawLen;
      if (score > bestStaticScore) {
        bestStaticScore = score;
        bestStaticId = STATIC_EFFECTS[i].id;
        bestStaticName = rawName;
      }
    }
  }

  if (bestStaticId >= 0) {
    if (outMatchedName) *outMatchedName = String(bestStaticName);
    return bestStaticId;
  }

  return -1;
}

bool setWledEffectById(int fxId, const String &effectName) {
  if (fxId < 0) return false;
  int speed = 128;
  int intensity = 128;

  // Custom tuning for common effects
  if (fxId == 9 || fxId == 8 || fxId == 14 || fxId == 26 || fxId == 30) {
    speed = 135; intensity = 140; // Rainbow / Colorloop variations
  } else if (fxId == 2) {
    speed = 85; intensity = 128; // Breathe
  } else if (fxId == 42 || fxId == 35 || fxId == 86) {
    speed = 120; intensity = 140; // Fire / Candle
  } else if (fxId == 23 || fxId == 24 || fxId == 25) {
    speed = 160; intensity = 128; // Strobe
  } else if (fxId == 101) {
    speed = 150; intensity = 200; // Police
  } else if (fxId == 38 || fxId == 75 || fxId == 90) {
    speed = 110; intensity = 135; // Aurora / Pacifica
  }

  Serial.printf("[WLED] Setting effect ID %d (%s)\n", fxId, effectName.c_str());
  addTerminalLog("[WLED] Effect: " + (effectName.length() ? effectName : String(fxId)));
  return sendWledCommand("&T=1&FX=" + String(fxId) + "&SX=" + String(speed) + "&IX=" + String(intensity));
}

bool setWledEffect(const String &effectName) {
  String matchedName = "";
  int fxId = findWledEffectId(effectName, &matchedName);
  if (fxId >= 0) {
    return setWledEffectById(fxId, matchedName);
  }
  // If a numeric effect ID was passed directly e.g. "42"
  int idVal = -1;
  if (sscanf(effectName.c_str(), "%d", &idVal) == 1 && idVal >= 0) {
    return setWledEffectById(idVal, "FX " + String(idVal));
  }
  return false;
}

bool setWledNextEffect() {
  return sendWledCommand("&T=1&FX=~1&SX=130&IX=140");
}

bool executeWledAction(const String &paramIn) {
  String p = paramIn;
  p.trim();
  p.toLowerCase();

  if (!p.length())
    return false;

  // 1. Power On / Off
  if (p == "on" || p == "1" || p == "true" || p == "start" || p == "chalu" || p == "turn on") {
    return setWledPower(true);
  }
  if (p == "off" || p == "0" || p == "false" || p == "stop" || p == "band" || p == "turn off") {
    return setWledPower(false);
  }

  // 2. Brightness
  // Check for brightness / bri / percent or number
  if (p.startsWith("bri") || p.indexOf("brightness") >= 0 || p.endsWith("%")) {
    int val = -1;
    for (int i = 0; i < (int)p.length(); i++) {
      if (isdigit(p[i])) {
        int v = 0;
        while (i < (int)p.length() && isdigit(p[i])) {
          v = v * 10 + (p[i] - '0');
          i++;
        }
        val = v;
        break;
      }
    }
    if (val >= 0) {
      val = constrain(val, 0, 100);
      uint8_t bri = (uint8_t)((val * 255) / 100);
      return setWledBrightness(bri);
    }
  }
  if (p == "dim" || p == "low" || p == "kam" || p == "dheemi") {
    return setWledBrightness(45); // ~18%
  }
  if (p == "full" || p == "tez" || p == "max" || p == "bright") {
    return setWledBrightness(255); // 100%
  }
  if (p == "medium" || p == "half" || p == "aadhi" || p == "med") {
    return setWledBrightness(128); // 50%
  }

  // 3. Effects / Modes
  if (p == "next" || p == "mode" || p == "next mode" || p == "change" || p == "cycle" || p == "random") {
    return setWledNextEffect();
  }

  // Try matching any of the 160+ effects
  String matchedFx = "";
  int fxId = findWledEffectId(p, &matchedFx);
  if (fxId >= 0) {
    return setWledEffectById(fxId, matchedFx);
  }

  // 4. Colors (Keeps current brightness intact!)
  if (p.indexOf("red") >= 0 || p.indexOf("laal") >= 0)
    return setWledColor(255, 0, 0);
  if (p.indexOf("green") >= 0 || p.indexOf("hara") >= 0)
    return setWledColor(0, 255, 0);
  if (p.indexOf("blue") >= 0 || p.indexOf("neela") >= 0)
    return setWledColor(0, 80, 255);
  if (p.indexOf("yellow") >= 0 || p.indexOf("peela") >= 0)
    return setWledColor(255, 200, 0);
  if (p.indexOf("orange") >= 0 || p.indexOf("narangi") >= 0)
    return setWledColor(255, 90, 0);
  if (p.indexOf("pink") >= 0 || p.indexOf("gulabi") >= 0)
    return setWledColor(255, 40, 140);
  if (p.indexOf("purple") >= 0 || p.indexOf("violet") >= 0 || p.indexOf("baingani") >= 0)
    return setWledColor(160, 0, 255);
  if (p.indexOf("cyan") >= 0 || p.indexOf("aqua") >= 0 || p.indexOf("firozi") >= 0)
    return setWledColor(0, 255, 255);
  if (p.indexOf("white") >= 0 || p.indexOf("safed") >= 0)
    return setWledColor(255, 255, 255);
  if (p.indexOf("warm") >= 0)
    return setWledColor(255, 160, 60);
  if (p.indexOf("cool") >= 0)
    return setWledColor(200, 220, 255);

  // Raw RGB e.g. "255 120 0"
  int r = 0, g = 0, b = 0;
  if (sscanf(p.c_str(), "%d %d %d", &r, &g, &b) == 3) {
    return setWledColor((uint8_t)constrain(r, 0, 255),
                        (uint8_t)constrain(g, 0, 255),
                        (uint8_t)constrain(b, 0, 255));
  }

  return false;
}
