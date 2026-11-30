#include "integrations/HyperHdrService.h"
#include "integrations/WledService.h"
#include "config/AppConfig.h"
#include "core/Timing.h"
#include "net/WifiManager.h"
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

static portMUX_TYPE s_hyperInitMux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_hyperMutex = NULL;
static inline void ensureHyperMutex() {
  if (s_hyperMutex)
    return;
  SemaphoreHandle_t created = xSemaphoreCreateMutex();
  portENTER_CRITICAL(&s_hyperInitMux);
  if (!s_hyperMutex) {
    s_hyperMutex = created;
    created = NULL;
  }
  portEXIT_CRITICAL(&s_hyperInitMux);
  if (created)
    vSemaphoreDelete(created);
}
static inline bool hyperLock(uint32_t ms = 100) {
  ensureHyperMutex();
  if (!s_hyperMutex)
    return false;
  return xSemaphoreTake(s_hyperMutex, pdMS_TO_TICKS(ms)) == pdTRUE;
}
static inline void hyperUnlock() {
  if (s_hyperMutex)
    xSemaphoreGive(s_hyperMutex);
}

static String escapeJsonValue(const String &s) {
  String out;
  out.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (c == '"' || c == '\\') {
      out += '\\';
      out += (char)c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\t') {
      out += "\\t";
    } else if (c >= 0x20 && c != 0x7F) {
      out += (char)c;
    }
  }
  return out;
}

static String s_discoveredHyperHdrIp = "";
static uint16_t s_discoveredHyperHdrPort = 8090;
static String s_manualHyperHdrIp = "";
static uint16_t s_manualHyperHdrPort = 8090;

static uint32_t s_lastHyperHdrDiscovery = 0;
static TaskHandle_t s_hyperHdrDiscoveryTaskHandle = NULL;
static volatile bool s_hyperHdrDiscoveryActive = false;
static bool s_screenSyncActive = true;

bool isHyperHdrDiscovered() {
  bool ok = false;
  if (hyperLock()) {
    ok = (s_manualHyperHdrIp.length() > 0) || (s_discoveredHyperHdrIp.length() > 0);
    hyperUnlock();
  }
  return ok;
}

String getHyperHdrIp() {
  String ip;
  if (hyperLock()) {
    ip = (s_manualHyperHdrIp.length() > 0) ? s_manualHyperHdrIp : s_discoveredHyperHdrIp;
    hyperUnlock();
  }
  return ip;
}

uint16_t getHyperHdrPort() {
  uint16_t p = 8090;
  if (hyperLock()) {
    p = (s_manualHyperHdrIp.length() > 0) ? s_manualHyperHdrPort : s_discoveredHyperHdrPort;
    hyperUnlock();
  }
  return p;
}

void setHyperHdrManualHost(const String &ip, uint16_t port) {
  String trimmed = ip;
  trimmed.trim();
  uint16_t p = (port > 0) ? port : 8090;
  if (hyperLock()) {
    s_manualHyperHdrIp = trimmed;
    s_manualHyperHdrPort = p;
    if (s_manualHyperHdrIp.length() > 0) {
      s_discoveredHyperHdrIp = s_manualHyperHdrIp;
      s_discoveredHyperHdrPort = s_manualHyperHdrPort;
    }
    hyperUnlock();
  }
  if (trimmed.length() > 0) {
    Serial.printf("[HYPERHDR] Manual host set: %s:%u\n", trimmed.c_str(), p);
  }
}

static void hyperHdrDiscoveryTask(void *param) {
  s_hyperHdrDiscoveryActive = true;
  Serial.println("[HYPERHDR] Auto-discovering HyperHDR in background via mDNS...");

  String foundIp = "";
  uint16_t foundPort = 8090;
  String foundHost = "";

  if (mdnsQueryLock(15000)) {
    // 1. Primary mDNS service query for HyperHDR
    int n = MDNS.queryService("hyperhdr-http", "tcp");
    if (n > 0) {
      foundIp = MDNS.address(0).toString();
      uint16_t p = MDNS.port(0);
      foundPort = (p > 0) ? p : 8090;
      foundHost = MDNS.hostname(0);
    } else {
      // 2. Fallback query for hyperiond-http
      n = MDNS.queryService("hyperiond-http", "tcp");
      if (n > 0) {
        foundIp = MDNS.address(0).toString();
        uint16_t p = MDNS.port(0);
        foundPort = (p > 0) ? p : 8090;
        foundHost = MDNS.hostname(0);
      } else {
        // 3. Fallback: Hostname query for 'hyperhdr.local'
        IPAddress hostIp = MDNS.queryHost("hyperhdr", 800);
        if (hostIp != INADDR_NONE && hostIp != IPAddress(0, 0, 0, 0)) {
          foundIp = hostIp.toString();
          foundPort = 8090;
          foundHost = "hyperhdr.local";
        }
      }
    }
    mdnsQueryUnlock();
  }

  if (foundIp.length() > 0) {
    if (hyperLock()) {
      s_discoveredHyperHdrIp = foundIp;
      s_discoveredHyperHdrPort = foundPort;
      hyperUnlock();
    }
    Serial.printf("[HYPERHDR] Found HyperHDR: %s:%u (%s)\n",
                  foundIp.c_str(), foundPort, foundHost.c_str());
    addTerminalLog("[HYPERHDR] Service found at " + foundIp + ":" +
                   String(foundPort));
  } else {
    Serial.println("[HYPERHDR] No HyperHDR server found on network (scan complete)");
  }

  s_hyperHdrDiscoveryActive = false;
  s_hyperHdrDiscoveryTaskHandle = NULL;
  vTaskDelete(NULL);
}

bool isHyperHdrDiscoveryRunning() {
  return s_hyperHdrDiscoveryActive;
}

bool discoverHyperHdrAsync(bool force) {
  if (WiFi.status() != WL_CONNECTED)
    return false;

  bool hasIp = false;
  bool isManual = false;
  if (hyperLock()) {
    if (s_manualHyperHdrIp.length() > 0) {
      s_discoveredHyperHdrIp = s_manualHyperHdrIp;
      s_discoveredHyperHdrPort = s_manualHyperHdrPort;
      isManual = true;
    }
    hasIp = s_discoveredHyperHdrIp.length() > 0;
    hyperUnlock();
  }

  if (isManual)
    return true;

  if (hasIp && !force)
    return true;

  if (s_hyperHdrDiscoveryActive)
    return true;

  if (!force && millis() - s_lastHyperHdrDiscovery < 15000)
    return false;
  s_lastHyperHdrDiscovery = millis();
  s_hyperHdrDiscoveryActive = true;

  BaseType_t res = xTaskCreate(hyperHdrDiscoveryTask, "hhdr_disc_task", 4096, NULL, 1, &s_hyperHdrDiscoveryTaskHandle);
  if (res != pdPASS) {
    Serial.println("[HYPERHDR] Failed to spawn discovery task");
    s_hyperHdrDiscoveryActive = false;
    s_hyperHdrDiscoveryTaskHandle = NULL;
    return false;
  }
  return true;
}

bool discoverHyperHdr(bool force) {
  discoverHyperHdrAsync(force);
  return isHyperHdrDiscovered();
}

struct HyperCmdItem {
  char jsonPayload[256];
};

static QueueHandle_t s_hyperCmdQueue = NULL;
static TaskHandle_t s_hyperCmdTaskHandle = NULL;

static bool sendHyperHdrJsonSync(const String &jsonPayload,
                                 String *outResponse) {
  if (WiFi.status() != WL_CONNECTED)
    return false;

  String ip = getHyperHdrIp();
  if (!ip.length())
    return false;

  uint16_t port = getHyperHdrPort();
  HTTPClient http;
  WiFiClient client;
  http.setConnectTimeout(400);
  http.setTimeout(800);

  String url = "http://" + ip + ":" + String(port) + "/json-rpc";
  if (!http.begin(client, url))
    return false;

  http.addHeader("Content-Type", "application/json");
  int code = http.POST(jsonPayload);
  bool ok = false;
  if (code == 200 || code == 201) {
    ok = true;
    if (outResponse) {
      *outResponse = http.getString();
    }
    Serial.printf("[HYPERHDR] Command OK (%d): %s\n", code, jsonPayload.c_str());
  } else {
    Serial.printf("[HYPERHDR] Command failed (%d) url=%s body=%s\n", code, url.c_str(), jsonPayload.c_str());
    if (hyperLock()) {
      // Respect 15s discovery cooldown after failure so retries do not freeze on mDNS
      s_lastHyperHdrDiscovery = millis();
      if (!s_manualHyperHdrIp.length()) {
        s_discoveredHyperHdrIp = ""; // allow re-scan after cooldown
      }
      hyperUnlock();
    }
  }
  http.end();
  client.stop();
  return ok;
}

static void hyperCmdWorkerTask(void *param) {
  (void)param;
  HyperCmdItem item;
  for (;;) {
    if (xQueueReceive(s_hyperCmdQueue, &item, portMAX_DELAY) == pdTRUE) {
      item.jsonPayload[sizeof(item.jsonPayload) - 1] = '\0';
      sendHyperHdrJsonSync(String(item.jsonPayload), nullptr);
    }
  }
}

static bool ensureHyperWorker() {
  if (s_hyperCmdQueue && s_hyperCmdTaskHandle)
    return true;

  if (!s_hyperCmdQueue) {
    QueueHandle_t q = xQueueCreate(12, sizeof(HyperCmdItem));
    portENTER_CRITICAL(&s_hyperInitMux);
    if (!s_hyperCmdQueue) {
      s_hyperCmdQueue = q;
      q = NULL;
    }
    portEXIT_CRITICAL(&s_hyperInitMux);
    if (q)
      vQueueDelete(q);
  }
  if (!s_hyperCmdQueue)
    return false;

  if (!s_hyperCmdTaskHandle) {
    TaskHandle_t handle = NULL;
    if (xTaskCreate(hyperCmdWorkerTask, "hhdr_cmd_task", 4096, NULL, 1, &handle) != pdPASS) {
      return false;
    }
    portENTER_CRITICAL(&s_hyperInitMux);
    if (!s_hyperCmdTaskHandle) {
      s_hyperCmdTaskHandle = handle;
      handle = NULL;
    }
    portEXIT_CRITICAL(&s_hyperInitMux);
    if (handle)
      vTaskDelete(handle);
  }
  return true;
}

bool sendHyperHdrJson(const String &jsonPayload, String *outResponse) {
  if (WiFi.status() != WL_CONNECTED)
    return false;

  String ip = getHyperHdrIp();
  if (!ip.length()) {
    discoverHyperHdrAsync(false);
    return false;
  }

  if (outResponse != nullptr) {
    return sendHyperHdrJsonSync(jsonPayload, outResponse);
  }

  if (jsonPayload.length() == 0 ||
      jsonPayload.length() >= sizeof(HyperCmdItem::jsonPayload)) {
    return false;
  }
  if (!ensureHyperWorker())
    return false;

  HyperCmdItem item;
  strlcpy(item.jsonPayload, jsonPayload.c_str(), sizeof(item.jsonPayload));
  if (xQueueSend(s_hyperCmdQueue, &item, 0) != pdTRUE) {
    Serial.println("[HYPERHDR] Command queue full");
    return false;
  }
  return true;
}

bool setHyperHdrComponentState(const String &component, bool state) {
  String body = "{\"command\":\"componentstate\",\"componentstate\":{\"component\":\"" +
                escapeJsonValue(component) + "\",\"state\":" +
                (state ? "true" : "false") + "}}";
  return sendHyperHdrJson(body);
}

bool setHyperHdrLedDevice(bool state) {
  return setHyperHdrComponentState("LEDDEVICE", state);
}

bool setHyperHdrPower(bool on) {
  if (on) {
    if (!setHyperHdrComponentState("ALL", true))
      return false;
    return setHyperHdrComponentState("LEDDEVICE", true);
  } else {
    clearHyperHdrPriority(50);
    return setHyperHdrComponentState("ALL", false);
  }
}

bool setHyperHdrScreenSync(bool enable) {
  if (enable) {
    clearHyperHdrPriority(50);
    if (!setHyperHdrComponentState("ALL", true))
      return false;
    if (!setHyperHdrComponentState("LEDDEVICE", true))
      return false;
    if (!setHyperHdrComponentState("SYSTEMGRABBER", true))
      return false;
    s_screenSyncActive = true;
    Serial.println("[HYPERHDR] Screen sync ENABLED");
    addTerminalLog("[HYPERHDR] Screen sync active");
    return true;
  } else {
    if (!setHyperHdrComponentState("SYSTEMGRABBER", false))
      return false;
    s_screenSyncActive = false;
    Serial.println("[HYPERHDR] Screen sync DISABLED");
    addTerminalLog("[HYPERHDR] Screen sync paused");
    return true;
  }
}

bool isHyperHdrScreenSyncActive() {
  return s_screenSyncActive;
}

bool setHyperHdrColor(uint8_t r, uint8_t g, uint8_t b, int priority, int durationMs) {
  if (!setHyperHdrComponentState("ALL", true))
    return false;
  if (!setHyperHdrComponentState("LEDDEVICE", true))
    return false;

  String body = "{\"command\":\"color\",\"priority\":" + String(priority) +
                ",\"color\":[" + String(r) + "," + String(g) + "," + String(b) + "]" +
                ",\"duration\":" + String(durationMs) +
                ",\"origin\":\"MyRobot\"}";
  s_screenSyncActive = false;
  return sendHyperHdrJson(body);
}

bool setHyperHdrEffect(const String &effectName, int priority, int durationMs) {
  if (!setHyperHdrComponentState("ALL", true))
    return false;
  if (!setHyperHdrComponentState("LEDDEVICE", true))
    return false;

  String body = "{\"command\":\"effect\",\"priority\":" + String(priority) +
                ",\"effect\":{\"name\":\"" + escapeJsonValue(effectName) + "\"}" +
                ",\"duration\":" + String(durationMs) +
                ",\"origin\":\"MyRobot\"}";
  s_screenSyncActive = false;
  return sendHyperHdrJson(body);
}

bool clearHyperHdrPriority(int priority) {
  String body = "{\"command\":\"clear\",\"priority\":" + String(priority) + "}";
  return sendHyperHdrJson(body);
}

bool setHyperHdrBrightness(uint8_t brightness) {
  int val = constrain((int)brightness, 0, 100);
  String body = "{\"command\":\"adjustment\",\"adjustment\":{\"brightness\":" + String(val) + "}}";
  return sendHyperHdrJson(body);
}

bool setHyperHdrHdr(bool enable) {
  String body = "{\"command\":\"hdr\",\"hdr\":" + String(enable ? 1 : 0) + "}";
  return sendHyperHdrJson(body);
}

bool executeUnifiedLightAction(const String &paramIn) {
  String p = paramIn;
  p.trim();
  p.toLowerCase();

  if (!p.length())
    return false;

  // 1. Explicit Screen Sync / Ambilight commands
  if (p == "screensync" || p == "sync" || p == "ambilight" || p == "pc" || p == "screen") {
    return setHyperHdrScreenSync(true);
  }
  if (p == "screensyncoff" || p == "syncoff" || p == "ambilightoff" || p == "standalone") {
    return setHyperHdrScreenSync(false);
  }
  if (p == "hdr on" || p == "hdr") {
    return setHyperHdrHdr(true);
  }
  if (p == "hdr off") {
    return setHyperHdrHdr(false);
  }

  // 2. Power On / Off
  if (p == "off" || p == "0" || p == "false" || p == "stop" || p == "band" || p == "turn off") {
    if (isHyperHdrDiscovered()) {
      clearHyperHdrPriority(50);
      setHyperHdrComponentState("ALL", false);
      setHyperHdrLedDevice(false);
    }
    return setWledPower(false);
  }

  if (p == "on" || p == "1" || p == "true" || p == "start" || p == "chalu" || p == "turn on") {
    if (isHyperHdrDiscovered()) {
      setHyperHdrPower(true);
      clearHyperHdrPriority(50);
    }
    return setWledPower(true);
  }

  // 3. Brightness
  if (p.startsWith("bri") || p.indexOf("brightness") >= 0 || p.endsWith("%") ||
      p == "dim" || p == "low" || p == "kam" || p == "full" || p == "tez" || p == "medium") {
    int val = 50;
    if (p == "dim" || p == "low" || p == "kam") val = 18;
    else if (p == "full" || p == "tez") val = 100;
    else if (p == "medium") val = 50;
    else {
      for (int i = 0; i < (int)p.length(); i++) {
        if (isdigit(p[i])) {
          int v = 0;
          while (i < (int)p.length() && isdigit(p[i])) {
            v = v * 10 + (p[i] - '0');
            i++;
          }
          val = constrain(v, 0, 100);
          break;
        }
      }
    }
    if (isHyperHdrDiscovered()) {
      setHyperHdrBrightness(val);
    }
    uint8_t wledBri = (uint8_t)((val * 255) / 100);
    return setWledBrightness(wledBri);
  }

  // 4. Colors - If HyperHDR is running, inject priority override so it displays immediately!
  uint8_t r = 0, g = 0, b = 0;
  bool isColor = false;
  if (p.indexOf("red") >= 0 || p.indexOf("laal") >= 0) { r = 255; g = 0; b = 0; isColor = true; }
  else if (p.indexOf("green") >= 0 || p.indexOf("hara") >= 0) { r = 0; g = 255; b = 0; isColor = true; }
  else if (p.indexOf("blue") >= 0 || p.indexOf("neela") >= 0) { r = 0; g = 80; b = 255; isColor = true; }
  else if (p.indexOf("yellow") >= 0 || p.indexOf("peela") >= 0) { r = 255; g = 200; b = 0; isColor = true; }
  else if (p.indexOf("orange") >= 0 || p.indexOf("narangi") >= 0) { r = 255; g = 90; b = 0; isColor = true; }
  else if (p.indexOf("pink") >= 0 || p.indexOf("gulabi") >= 0) { r = 255; g = 40; b = 140; isColor = true; }
  else if (p.indexOf("purple") >= 0 || p.indexOf("violet") >= 0 || p.indexOf("baingani") >= 0) { r = 160; g = 0; b = 255; isColor = true; }
  else if (p.indexOf("cyan") >= 0 || p.indexOf("aqua") >= 0 || p.indexOf("firozi") >= 0) { r = 0; g = 255; b = 255; isColor = true; }
  else if (p.indexOf("white") >= 0 || p.indexOf("safed") >= 0) { r = 255; g = 255; b = 255; isColor = true; }
  else if (p.indexOf("warm") >= 0) { r = 255; g = 160; b = 60; isColor = true; }
  else if (p.indexOf("cool") >= 0) { r = 200; g = 220; b = 255; isColor = true; }
  else {
    int tr = 0, tg = 0, tb = 0;
    if (sscanf(p.c_str(), "%d %d %d", &tr, &tg, &tb) == 3) {
      r = constrain(tr, 0, 255);
      g = constrain(tg, 0, 255);
      b = constrain(tb, 0, 255);
      isColor = true;
    }
  }

  if (isColor) {
    bool hOk = false;
    if (isHyperHdrDiscovered()) {
      hOk = setHyperHdrColor(r, g, b, 50);
    }
    bool wOk = setWledColor(r, g, b);
    return hOk || wOk;
  }

  // 5. Effects / Animations
  // Run WLED action first so unknown commands don't pause HyperHDR
  if (executeWledAction(p)) {
    if (isHyperHdrDiscovered()) {
      setHyperHdrLedDevice(false);
    }
    return true;
  }
  return false;
}

