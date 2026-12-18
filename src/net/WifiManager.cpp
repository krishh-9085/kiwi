#include "net/WifiManager.h"
#include "ai/llm/AiLlmService.h"
#include <Preferences.h>
#include "behavior/interaction/OfflineBrain.h"
#include "config/BehaviorConfig.h"
#include "config/NetworkConfig.h"
#include "config/ConfigManager.h"
#include "core/Timing.h"
#include "integrations/WeatherService.h"
#include "web/server/WebPortal.h"
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_sntp.h>
#include <time.h>

DNSServer dnsServer;

static const wifi_power_t WIFI_TX = WIFI_POWER_15dBm;
static bool wifiConnecting = false;
static uint32_t wifiConnectStartAt = 0;
static int netSuspendDepth = 0;
static bool originalApState = false;
static bool s_wifiBootFinalized = false;
static bool s_everConnected = false;
static bool s_fallbackApStarted = false;
static uint32_t s_disconnectSinceAt = 0;
static uint8_t s_reconnectFailures = 0;
static uint32_t s_lastReconnectTryAt = 0;
static uint8_t s_tryWifiSlot = 0;
static uint8_t s_slotsTried = 1;
static String s_lastSavedWifiSsid = "";

static uint8_t loadLastGoodWifiSlot() {
  if (wifiSavedCount <= 1)
    return 0;
  Preferences prefs;
  if (!prefs.begin("kiwi_wifi", true))
    return 0;
  String lastSsid = prefs.getString("lastSsid", "");
  uint8_t fallbackSlot = prefs.getUChar("lastSlot", 0);
  prefs.end();
  if (lastSsid.length() > 0) {
    for (int i = 0; i < wifiSavedCount; i++) {
      if (wifiSsidList[i] == lastSsid) {
        s_lastSavedWifiSsid = lastSsid;
        return (uint8_t)i;
      }
    }
  }
  return (fallbackSlot < wifiSavedCount) ? fallbackSlot : 0;
}

static void saveLastGoodWifiSsid(const String &ssid) {
  if (wifiSavedCount <= 1 || ssid.length() == 0)
    return;
  if (ssid == s_lastSavedWifiSsid)
    return;
  Preferences prefs;
  if (!prefs.begin("kiwi_wifi", false))
    return;
  prefs.putString("lastSsid", ssid);
  prefs.end();
  s_lastSavedWifiSsid = ssid;
  Serial.printf("[WIFI] Saved last-good Wi-Fi SSID (%s)\n", ssid.c_str());
}
static bool s_apPendingRetry = false;
static uint8_t s_apRetryCount = 0;
static uint32_t s_apNextRetryAt = 0;

void pumpDns() {
  if (apMode)
    dnsServer.processNextRequest();
}

// ============================================================
// mDNS RESPONDER
// ============================================================
void initMdns(const char *mode) {
  MDNS.end();
  String h = sanitizeHostname(mdnsHostname);
  if (h.length() == 0)
    h = "kiwi";
  if (!MDNS.begin(h.c_str())) {
    Serial.printf(
        "[MDNS] WARN: Failed to start mDNS responder for %s.local (%s)\n",
        h.c_str(), mode);
    return;
  }
  MDNS.addService("http", "tcp", 80);
  MDNS.addServiceTxt("http", "tcp", "path", "/");
  Serial.printf("[MDNS] %s responder active: http://%s.local\n", mode,
                h.c_str());
}

// ============================================================
// WIFI & AP MANAGEMENT
// ============================================================
void createAPName() {
  apSSID = "Kiwi";
}

static bool tryBringUpAp(wifi_mode_t mode, const char *logPrefix) {
  createAPName();
  WiFi.persistent(false);
  WiFi.mode(mode);
  WiFi.setTxPower(WIFI_TX);
  WiFi.softAPConfig(apIP, apIP, apMask);
  bool ok = WiFi.softAP(apSSID.c_str(), AP_PASSWORD, AP_CHANNEL, 0, 4);
  apMode = ok;
  if (ok) {
    s_apPendingRetry = false;
    s_apRetryCount = 0;
    dnsServer.start(53, "*", apIP);
    initMdns("AP");
    Serial.printf("%s AP up: %s -> http://192.168.4.1\n", logPrefix,
                  apSSID.c_str());
  }
  return ok;
}

static void stopSoftApIfActive() {
  if (apMode) {
    dnsServer.stop();
    WiFi.softAPdisconnect(true);
    apMode = false;
  }
  s_apPendingRetry = false;
  s_apRetryCount = 0;
  s_fallbackApStarted = false;
}

void startAP() {
  WiFi.persistent(false);
  WiFi.disconnect(true, false);
  if (!tryBringUpAp(WIFI_AP, "[AP]")) {
    s_apPendingRetry = true;
    s_apRetryCount = 1;
    s_apNextRetryAt = millis() + 300;
  }
}

void startAPParallel() {
  if (tryBringUpAp(WIFI_AP_STA, "[AP] Fallback")) {
    s_fallbackApStarted = true;
  }
}

void startConnectHomeAsync() {
  if (!wifiSSID.length() && wifiSavedCount <= 0) {
    wifiConnecting = false;
    return;
  }
  s_tryWifiSlot = loadLastGoodWifiSlot();
  s_slotsTried = 1;
  const char *targetSsid =
      (wifiSavedCount > 0) ? wifiSsidList[s_tryWifiSlot].c_str() : wifiSSID.c_str();
  const char *targetPass =
      (wifiSavedCount > 0) ? wifiPassList[s_tryWifiSlot].c_str() : wifiPassword.c_str();
  if (wifiSavedCount > 0 && s_tryWifiSlot < wifiSavedCount) {
    wifiSSID = wifiSsidList[s_tryWifiSlot];
    wifiPassword = wifiPassList[s_tryWifiSlot];
  }
  Serial.printf("[WIFI] Connecting to %s (slot #%u/%d, non-blocking)\n",
                targetSsid, (unsigned)(s_tryWifiSlot + 1), wifiSavedCount);
  WiFi.persistent(false);
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
  WiFi.begin(targetSsid, targetPass);
  WiFi.setTxPower(WIFI_TX);
  wifiConnecting = true;
  wifiConnectStartAt = millis();
  s_disconnectSinceAt = 0;
  s_reconnectFailures = 0;
}

bool isWifiConnecting() {
  if (!wifiConnecting)
    return false;
  if (WiFi.status() == WL_CONNECTED) {
    if (s_tryWifiSlot > 0 && s_tryWifiSlot < wifiSavedCount) {
      wifiSSID = wifiSsidList[s_tryWifiSlot];
      wifiPassword = wifiPassList[s_tryWifiSlot];
    }
    return false;
  }
  uint32_t perSlotMs = (wifiSavedCount > 1) ? 6000UL : 15000UL;
  if (millis() - wifiConnectStartAt >= perSlotMs) {
    if ((int)s_slotsTried < wifiSavedCount) {
      s_tryWifiSlot = (uint8_t)((s_tryWifiSlot + 1) % wifiSavedCount);
      s_slotsTried++;
      Serial.printf("[WIFI] Slot timed out -> auto-switching to saved Wi-Fi #%u: %s\n",
                    (unsigned)(s_tryWifiSlot + 1),
                    wifiSsidList[s_tryWifiSlot].c_str());
      WiFi.disconnect(true, false);
      WiFi.begin(wifiSsidList[s_tryWifiSlot].c_str(),
                 wifiPassList[s_tryWifiSlot].c_str());
      wifiConnectStartAt = millis();
      return true;
    }
    return false;
  }
  return true;
}

void finalizeWifiConnected() {
  saveLastGoodWifiSsid(WiFi.SSID());
  wifiConnecting = false;
  stopSoftApIfActive();
  WiFi.mode(WIFI_STA);
  s_wifiBootFinalized = true;
  s_everConnected = true;
  s_disconnectSinceAt = 0;
  s_reconnectFailures = 0;
  WiFi.setSleep(false);
  initMdns("STA");
  startNtpAsync();
  lastNtpTryAt = millis();
  invalidateWeatherCache();
  prewarmGeminiTlsAsync();
  Serial.printf("[WIFI] Connected! IP: %s\n",
                WiFi.localIP().toString().c_str());
}

void finalizeWifiOffline() {
  wifiConnecting = false;
  s_wifiBootFinalized = true;
  if (WiFi.status() != WL_CONNECTED && !apMode) {
    Serial.println(
        "[WIFI] Connect timed out or unavailable. Starting AP mode.");
    startAP();
    initOfflineBrain();
  }
}

void maintainWiFi() {
  static bool wasConnected = false;

  if (s_apPendingRetry && !apMode && (int32_t)(millis() - s_apNextRetryAt) >= 0) {
    if (tryBringUpAp(WIFI_AP, "[AP]") || s_apRetryCount >= 5) {
      s_apPendingRetry = false;
    } else {
      s_apRetryCount++;
      s_apNextRetryAt = millis() + 300;
    }
  }

  if (!wifiSSID.length() && wifiSavedCount <= 0)
    return;

  if (WiFi.status() == WL_CONNECTED) {
    String connSsid = WiFi.SSID();
    if (connSsid.length() > 0) {
      for (int i = 0; i < wifiSavedCount; i++) {
        if (wifiSsidList[i] == connSsid) {
          s_tryWifiSlot = (uint8_t)i;
          break;
        }
      }
      if (wifiSSID != connSsid && s_tryWifiSlot < wifiSavedCount) {
        wifiSSID = wifiSsidList[s_tryWifiSlot];
        wifiPassword = wifiPassList[s_tryWifiSlot];
      }
      saveLastGoodWifiSsid(connSsid);
    }
    s_disconnectSinceAt = 0;
    s_reconnectFailures = 0;
    s_lastReconnectTryAt = 0;

    if (!s_wifiBootFinalized) {
      wasConnected = true;
      finalizeWifiConnected();
    } else if (!wasConnected || s_fallbackApStarted) {
      wasConnected = true;
      if (s_fallbackApStarted) {
        Serial.println("[WIFI] STA restored; stopping temporary fallback SoftAP");
        stopSoftApIfActive();
        WiFi.mode(WIFI_STA);
      }
      WiFi.setSleep(false);
      initMdns("STA");
    }

    if (!timeSynced) {
      if (checkNtpSync()) {
        Serial.println("[NTP] Time Synced (background)");
      } else if (millis() - lastNtpTryAt > 20000) {
        lastNtpTryAt = millis();
        startNtpAsync();
      }
    } else if (ntpNeedsRefresh && millis() - lastNtpTryAt > 30000) {
      ntpNeedsRefresh = false;
      lastNtpTryAt = millis();
      startNtpAsync();
      Serial.println("[NTP] Refreshing SNTP after RTC wake/config change");
    } else {
      static uint32_t lastPeriodicNtpAt = 0;
      if (millis() - lastPeriodicNtpAt > 6UL * 3600UL * 1000UL) {
        lastPeriodicNtpAt = millis();
        startNtpAsync();
      }
    }
    static uint32_t lastWeatherAttempt = 0;
    uint32_t nowMs = millis();
    if (bootCompleted && !busyProcessing && !startRecording && nowMs > 8000) {
      uint32_t weatherRetryMs = showWeatherScreen ? 10000UL : 60000UL;
      if (lastWeatherAttempt == 0 ||
          (uint32_t)(nowMs - lastWeatherAttempt) > weatherRetryMs) {
        lastWeatherAttempt = nowMs;
        if (shouldRefreshWeather(30UL * 60UL * 1000UL)) {
          fetchWeatherAsync();
        }
      }
    }
    return;
  }

  wasConnected = false;
  if (!s_wifiBootFinalized && !s_everConnected && !isWifiConnecting() && !apMode) {
    finalizeWifiOffline();
  }

  uint32_t now = millis();
  if (s_disconnectSinceAt == 0) {
    s_disconnectSinceAt = now;
  }

  // Runtime SoftAP fallback if STA remains offline >= 90 s
  if (s_everConnected && !apMode && (now - s_disconnectSinceAt >= 90000UL)) {
    Serial.println("[WIFI] STA offline >90s; enabling temporary SoftAP fallback");
    startAPParallel();
  }

  uint8_t shift = (s_reconnectFailures > 4) ? 4 : s_reconnectFailures;
  uint32_t backoffMs = 15000UL << shift;
  if (backoffMs > 300000UL)
    backoffMs = 300000UL;
  if (s_lastReconnectTryAt != 0 && (now - s_lastReconnectTryAt < backoffMs))
    return;

  s_lastReconnectTryAt = now;
  if (s_reconnectFailures < 10)
    s_reconnectFailures++;
  if (wifiSavedCount > 1 && s_reconnectFailures >= 2) {
    s_tryWifiSlot = (uint8_t)((s_tryWifiSlot + 1) % wifiSavedCount);
    Serial.printf("[WIFI] Reconnecting via saved Wi-Fi #%u: %s (attempt %u)\n",
                  (unsigned)(s_tryWifiSlot + 1),
                  wifiSsidList[s_tryWifiSlot].c_str(),
                  (unsigned)s_reconnectFailures);
    WiFi.disconnect(true, false);
    WiFi.begin(wifiSsidList[s_tryWifiSlot].c_str(),
               wifiPassList[s_tryWifiSlot].c_str());
  } else {
    Serial.printf("[WIFI] Reconnecting (attempt %u, next backoff=%lus)\n",
                  (unsigned)s_reconnectFailures,
                  (unsigned long)(backoffMs / 1000UL));
    WiFi.reconnect();
  }
}

// ============================================================
// NTP TIME SYNC
// ============================================================
static void onNtpTimeSynced(struct timeval *tv) {
  (void)tv;
  timeSynced = true;
  timeApproxFromRtc = false;
  ntpNeedsRefresh = false;
}

void applyConfiguredTimezone() {
  char tzStr[16];
  int totalMin = tzOffsetMin;
  int absMin = abs(totalMin);
  snprintf(tzStr, sizeof(tzStr), "UTC%c%d:%02d", (totalMin >= 0) ? '-' : '+',
           absMin / 60, absMin % 60);
  setenv("TZ", tzStr, 1);
  tzset();
}

void startNtpAsync() {
  long offsetSec = (long)tzOffsetMin * 60L;
  if (WiFi.status() != WL_CONNECTED) {
    applyConfiguredTimezone();
    return;
  }
  sntp_set_time_sync_notification_cb(onNtpTimeSynced);
  Serial.printf("[NTP] Background SNTP configured (UTC%+d:%02d)\n",
                tzOffsetMin / 60, abs(tzOffsetMin) % 60);
  configTime(offsetSec, TZ_DST_SEC, NTP_SERVER_1, NTP_SERVER_2);
}

bool checkNtpSync() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  struct tm timeinfo;
  if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED &&
      getLocalTime(&timeinfo, 10)) {
    timeSynced = true;
    timeApproxFromRtc = false;
    ntpNeedsRefresh = false;
    Serial.printf("[NTP] Synced: %02d:%02d:%02d %02d/%02d/%04d\n",
                  timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec,
                  timeinfo.tm_mday, timeinfo.tm_mon + 1,
                  timeinfo.tm_year + 1900);
    return true;
  }
  return false;
}

bool syncTimeFromNTP() {
  if (WiFi.status() != WL_CONNECTED)
    return false;
  if (checkNtpSync())
    return true;
  startNtpAsync();
  struct tm timeinfo;
  for (int tries = 0; tries < 8; tries++) {
    if ((!timeApproxFromRtc ||
         sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) &&
        getLocalTime(&timeinfo, 100)) {
      timeSynced = true;
      if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        timeApproxFromRtc = false;
        ntpNeedsRefresh = false;
      }
      Serial.printf("[NTP] %02d:%02d:%02d %02d/%02d/%04d\n", timeinfo.tm_hour,
                    timeinfo.tm_min, timeinfo.tm_sec, timeinfo.tm_mday,
                    timeinfo.tm_mon + 1, timeinfo.tm_year + 1900);
      return true;
    }
    waitMs(50);
  }
  return false;
}

// ============================================================
// HEAP / SOFT-AP SUSPEND GUARDS FOR AI REQUESTS
// ============================================================
bool suspendLocalNet() {
  if (psramFound()) {
    return false;
  }
  if (netSuspendDepth++ == 0) {
    originalApState = apMode;
    if (originalApState) {
      dnsServer.stop();
      WiFi.softAPdisconnect(true);
      apMode = false;
      delay(20);
    }
  }
  return originalApState;
}

void restoreWebAndAP(bool apWasUp) {
  if (psramFound()) {
    return;
  }
  if (--netSuspendDepth <= 0) {
    netSuspendDepth = 0;
    if (apWasUp || originalApState)
      startAPParallel();
    startWeb();
    Serial.printf("[NET] Free heap: %u\n", (unsigned)ESP.getFreeHeap());
  }
}
