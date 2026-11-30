#include "web/WebPortal.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "face/AnimationEngine.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/dashboard_html_gz.h"
#include "web/icon.h"
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <esp_system.h>

WebServer server(80);
volatile int8_t pendingSound = -1;
volatile bool otaInProgress = false;
volatile uint32_t lastWebRequestAt = 0;
static bool webRoutesSet = false;
static bool s_webServerStarted = false;
static bool customAnimationUploadResult = false;
static bool customAnimationAuthRejected = false;
static String customAnimationError = "";
static String s_csrfToken = "";
static String s_manualOtaError = "";
static int s_manualOtaHttpCode = 500;
static bool s_manualOtaHeaderVerified = false;
static bool s_manualOtaBegan = false;
static size_t s_manualOtaMaxBytes = 0x1F0000UL;
static uint8_t s_manualOtaHdrBuf[16] = {};
static size_t s_manualOtaHdrLen = 0;
static size_t s_manualOtaYieldChunks = 0;

static const char *manualOtaHttpReason(int code) {
  switch (code) {
  case 400:
    return "Bad Request";
  case 403:
    return "Forbidden";
  case 413:
    return "Payload Too Large";
  case 503:
    return "Service Unavailable";
  default:
    return "Internal Server Error";
  }
}

static void abortManualOtaEarly(int code, const char *errMsg) {
  s_manualOtaError = errMsg ? errMsg : "Firmware upload rejected";
  s_manualOtaHttpCode = code;
  otaInProgress = false;
  busyProcessing = false;
  if (s_manualOtaBegan) {
    Update.abort();
    s_manualOtaBegan = false;
  }
  WiFiClient c = server.client();
  if (c && c.connected()) {
    String body = String("FAIL: ") + s_manualOtaError;
    c.printf("HTTP/1.1 %d %s\r\n"
             "Content-Type: text/plain\r\n"
             "Content-Length: %u\r\n"
             "Connection: close\r\n\r\n%s",
             code, manualOtaHttpReason(code), (unsigned)body.length(),
             body.c_str());
    c.flush();
    c.stop();
  }
}

void notifyWebRequest() {
  lastWebRequestAt = millis();
  powerNotifyActivity();
}

void pumpWeb() {
  pumpDns();
  server.handleClient();
}

static void ensureCsrfToken() {
  if (s_csrfToken.length() == 32)
    return;
  char buf[33];
  for (int i = 0; i < 4; i++) {
    uint32_t r = esp_random();
    snprintf(buf + i * 8, 9, "%08lx", (unsigned long)r);
  }
  buf[32] = '\0';
  s_csrfToken = String(buf);
}

const String &getPortalCsrfToken() {
  ensureCsrfToken();
  return s_csrfToken;
}

static String extractHostNoPort(String raw) {
  raw.trim();
  if (raw.length() == 0 || raw.equalsIgnoreCase("null"))
    return "";
  String lower = raw;
  lower.toLowerCase();
  if (lower.startsWith("http://")) {
    raw = raw.substring(7);
  } else if (lower.startsWith("https://")) {
    raw = raw.substring(8);
  } else if (lower.indexOf("://") >= 0) {
    return "";
  }
  int slash = raw.indexOf('/');
  if (slash >= 0)
    raw = raw.substring(0, slash);
  if (raw.startsWith("[")) {
    int rb = raw.indexOf(']');
    if (rb > 0)
      raw = raw.substring(1, rb);
  } else {
    int colon = raw.indexOf(':');
    if (colon >= 0)
      raw = raw.substring(0, colon);
  }
  raw.toLowerCase();
  return raw;
}

bool verifyPortalSameOrigin() {
  String hostHdr =
      server.hasHeader("Host") ? extractHostNoPort(server.header("Host")) : "";
  if (server.hasHeader("Origin")) {
    String origHost = extractHostNoPort(server.header("Origin"));
    if (origHost.length() == 0 || hostHdr.length() == 0 ||
        origHost != hostHdr) {
      return false;
    }
    return true;
  }
  if (server.hasHeader("Referer")) {
    String refHost = extractHostNoPort(server.header("Referer"));
    if (refHost.length() == 0 || hostHdr.length() == 0 || refHost != hostHdr) {
      return false;
    }
  }
  return true;
}

bool verifyPortalCsrfToken() {
  ensureCsrfToken();
  String tok = server.hasHeader("X-CSRF-Token")
                   ? server.header("X-CSRF-Token")
                   : (server.hasArg("_csrf") ? server.arg("_csrf") : "");
  tok.trim();
  if (tok.length() != s_csrfToken.length())
    return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < tok.length(); i++) {
    diff |= (uint8_t)(tok[i] ^ s_csrfToken[i]);
  }
  return diff == 0;
}

void sendPortalRejectOrigin() {
  server.sendHeader("Connection", "close");
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.send(403, "application/json",
              "{\"ok\":false,\"error\":\"Cross-origin request blocked\"}");
}

bool verifyPortalWriteRequest() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return false;
  }
  if (!verifyPortalCsrfToken()) {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
    server.send(403, "application/json",
                "{\"ok\":false,\"error\":\"Invalid or missing CSRF token\"}");
    return false;
  }
  return true;
}

// ============================================================
// SECRET MASKING HELPERS
// ============================================================
String maskSecret(const String &s) {
  if (s.length() == 0)
    return "";
  if (s.length() <= 4)
    return "****";
  return "****" + s.substring(s.length() - 4);
}

bool isMaskedSecret(const String &s) {
  return s.startsWith("****") || s.startsWith("••••");
}

// ============================================================
// SINGLE-PAGE PREACT DASHBOARD DELIVERY
// ============================================================
void handleRoot() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }

  bool forceFresh = server.hasArg("_r");
  String etag =
      "\"" + String(FIRMWARE_VER) + "-" + String(DASHBOARD_HTML_GZ_LEN) + "\"";

  server.sendHeader("Vary", "Accept-Encoding");
  server.sendHeader("X-CSRF-Token", getPortalCsrfToken());
  server.sendHeader("Cache-Control",
                    forceFresh ? "no-cache, no-store, must-revalidate"
                               : "public, max-age=3600, must-revalidate");
  server.sendHeader("ETag", etag);

  if (!forceFresh && server.hasHeader("If-None-Match")) {
    String reqEtag = server.header("If-None-Match");
    if (reqEtag == etag || reqEtag.indexOf(etag) >= 0 || reqEtag == "*") {
      server.send(304, "text/plain", "");
      return;
    }
  }

  server.sendHeader("Connection", "close");
  server.sendHeader("Content-Encoding", "gzip");
  server.send_P(200, "text/html; charset=utf-8",
                (const char *)DASHBOARD_HTML_GZ, DASHBOARD_HTML_GZ_LEN);
}

// ============================================================
// WEB SERVER ROUTING
// ============================================================
bool isWebServerStarted() { return s_webServerStarted; }

void startWeb() {
  ensureCsrfToken();
  if (!webRoutesSet) {
    const char *headers[] = {"Content-Length", "If-None-Match", "Host",
                             "Origin",         "Referer",       "X-CSRF-Token"};
    server.collectHeaders(headers, 6);

    // Apple Touch Icon & Favicon (Direct PROGMEM binary delivery)
    auto handleAppleIcon = []() {
      notifyWebRequest();
      server.sendHeader("Connection", "close");
      server.sendHeader("Content-Type", "image/png");
      server.sendHeader("Cache-Control", "public, max-age=86400");
      server.send_P(200, "image/png", (const char *)APPLE_ICON, APPLE_ICON_LEN);
    };
    server.on("/apple-touch-icon.png", HTTP_GET, handleAppleIcon);
    server.on("/apple-touch-icon-precomposed.png", HTTP_GET, handleAppleIcon);
    server.on("/favicon.ico", HTTP_GET, handleAppleIcon);
    server.on("/manifest.json", HTTP_GET, []() {
      notifyWebRequest();
      if (!verifyPortalSameOrigin()) {
        sendPortalRejectOrigin();
        return;
      }
      server.sendHeader("Cache-Control", "no-cache");
      server.send(200, "application/manifest+json",
                  "{\"name\":\"Kiwi "
                  "Robot\",\"short_name\":\"Kiwi\",\"start_url\":\"/"
                  "\",\"display\":\"standalone\",\"background_color\":\"#"
                  "0e1015\",\"theme_color\":\"#0e1015\",\"icons\":[{\"src\":\"/"
                  "apple-touch-icon.png?v=white\",\"sizes\":\"180x180\","
                  "\"type\":\"image/png\",\"purpose\":\"any maskable\"}]}");
    });

    server.on("/csrf", HTTP_GET, []() {
      notifyWebRequest();
      if (!verifyPortalSameOrigin()) {
        sendPortalRejectOrigin();
        return;
      }
      server.sendHeader("Connection", "close");
      server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
      server.send(200, "application/json",
                  "{\"csrf\":\"" + getPortalCsrfToken() + "\"}");
    });

    server.on("/", HTTP_GET, handleRoot);
    server.on("/faces", HTTP_GET, handleRoot);
    server.on("/update", HTTP_GET, handleRoot);
    server.on("/wiring", HTTP_GET, []() {
      notifyWebRequest();
      server.sendHeader("Location", "/", true);
      server.send(302, "text/plain", "");
    });

    server.on("/save", HTTP_POST, handleSave);

    server.on("/do", HTTP_GET, handleDoAction);
    server.on("/do", HTTP_POST, handleDoAction);

    server.on("/animations", HTTP_GET, []() {
      notifyWebRequest();
      if (!verifyPortalSameOrigin()) {
        sendPortalRejectOrigin();
        return;
      }
      server.send(200, "application/json", animationListJson());
    });

    server.on(
        "/animation-upload", HTTP_POST,
        []() {
          notifyWebRequest();
          if (customAnimationAuthRejected) {
            customAnimationAuthRejected = false;
            server.send(403, "application/json",
                        "{\"ok\":false,\"error\":\"CSRF or cross-origin check "
                        "failed\"}");
            return;
          }
          server.send(
              customAnimationUploadResult ? 200 : 400, "application/json",
              customAnimationUploadResult
                  ? "{\"ok\":true}"
                  : (customAnimationError.length()
                         ? ("{\"ok\":false,\"error\":\"" +
                            customAnimationError + "\"}")
                         : "{\"ok\":false,\"error\":\"Expected 1024 bitmap "
                           "bytes or all 3 custom slots full\"}"));
        },
        []() {
          notifyWebRequest();
          HTTPUpload &upload = server.upload();
          if (upload.status == UPLOAD_FILE_START) {
            customAnimationUploadResult = false;
            customAnimationError = "";
            customAnimationAuthRejected = false;
            if (!verifyPortalSameOrigin() || !verifyPortalCsrfToken()) {
              customAnimationAuthRejected = true;
              return;
            }
            if (server.hasHeader("Content-Length") &&
                server.header("Content-Length").toInt() > 16384) {
              customAnimationError = "Animation upload too large (max 16 KB)";
              return;
            }
            stopAnimation();
            beginCustomAnimationUpload(upload.filename, server.arg("name"));
          } else if (upload.status == UPLOAD_FILE_WRITE) {
            if (customAnimationAuthRejected ||
                customAnimationError.length() > 0)
              return;
            if (!writeCustomAnimationUpload(upload.buf, upload.currentSize)) {
              customAnimationUploadResult = false;
              if (customAnimationError.length() == 0)
                customAnimationError = "Invalid or oversized bitmap payload";
            }
          } else if (upload.status == UPLOAD_FILE_END) {
            if (customAnimationAuthRejected ||
                customAnimationError.length() > 0)
              return;
            customAnimationUploadResult = finishCustomAnimationUpload();
            if (!customAnimationUploadResult &&
                customAnimationError.length() == 0) {
              customAnimationError =
                  "Expected 1024 bitmap bytes or all 3 custom slots full";
            }
          } else if (upload.status == UPLOAD_FILE_ABORTED) {
            cancelCustomAnimationUpload();
            customAnimationUploadResult = false;
          }
        });

    server.on("/status", HTTP_GET, handleStatus);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/logs", HTTP_GET, handleLogs);
    server.on("/config", HTTP_GET, handleConfigApi);
    server.on("/scan", HTTP_GET, handleScanNetworks);

    server.on("/ota/status", HTTP_GET, handleOtaStatus);
    server.on("/ota/install", HTTP_POST, handleOtaInstall);
    server.on("/ota/rollback", HTTP_POST, handleOtaRollback);

    server.on(
        "/update", HTTP_POST,
        []() {
          notifyWebRequest();
          otaInProgress = false;
          busyProcessing = false;
          s_manualOtaHeaderVerified = false;
          s_manualOtaHdrLen = 0;
          server.sendHeader("Connection", "close");
          if (s_manualOtaError.length() > 0 || !s_manualOtaBegan ||
              Update.hasError()) {
            String errMsg = s_manualOtaError.length() > 0
                                ? s_manualOtaError
                                : String(Update.errorString());
            int code =
                (s_manualOtaError.length() > 0) ? s_manualOtaHttpCode : 500;
            if (s_manualOtaBegan) {
              Update.abort();
              s_manualOtaBegan = false;
            }
            s_manualOtaError = "";
            server.send(code, "text/plain", String("FAIL: ") + errMsg);
          } else {
            s_manualOtaBegan = false;
            s_manualOtaError = "";
            saveConfigImmediate();
            server.send(200, "text/plain", "OK");
            delay(500);
            ESP.restart();
          }
        },
        []() {
          notifyWebRequest();
          HTTPUpload &upload = server.upload();
          if (upload.status == UPLOAD_FILE_START) {
            s_manualOtaError = "";
            s_manualOtaHttpCode = 500;
            s_manualOtaHeaderVerified = false;
            s_manualOtaBegan = false;
            s_manualOtaHdrLen = 0;
            s_manualOtaYieldChunks = 0;
            if (!verifyPortalSameOrigin() || !verifyPortalCsrfToken()) {
              abortManualOtaEarly(403, "CSRF or cross-origin check failed");
              return;
            }
            if (busyProcessing || otaInProgress) {
              abortManualOtaEarly(
                  503,
                  "Robot is busy processing audio/AI or OTA is already active");
              return;
            }
            const esp_partition_t *nextPart =
                esp_ota_get_next_update_partition(NULL);
            s_manualOtaMaxBytes =
                nextPart ? (size_t)nextPart->size : 0x1F0000UL;
            if (server.hasHeader("Content-Length")) {
              long cl = server.header("Content-Length").toInt();
              if (cl <= 0 || (size_t)cl > (s_manualOtaMaxBytes + 8192UL)) {
                Serial.println(
                    "[OTA] Update rejected: upload size exceeds app partition");
                abortManualOtaEarly(
                    413, "Firmware upload exceeds OTA partition size");
                return;
              }
            }
            otaInProgress = true;
            busyProcessing = true;
            lastProgressAt = millis();
            Serial.printf("[OTA] Update: %s (max %u B)\n",
                          upload.filename.c_str(),
                          (unsigned)s_manualOtaMaxBytes);
          } else if (upload.status == UPLOAD_FILE_WRITE) {
            if (s_manualOtaError.length() > 0 || !otaInProgress) {
              return;
            }
            lastProgressAt = millis();
            if ((++s_manualOtaYieldChunks & 0x0F) == 0) {
              delay(1);
            }
            if (upload.totalSize + upload.currentSize > s_manualOtaMaxBytes) {
              Serial.println(
                  "[OTA] Update rejected: written size exceeds app partition");
              abortManualOtaEarly(
                  413, "Written firmware exceeds OTA partition capacity");
              return;
            }

            uint8_t *bufPtr = upload.buf;
            size_t len = upload.currentSize;
            if (!s_manualOtaHeaderVerified) {
              while (s_manualOtaHdrLen < sizeof(s_manualOtaHdrBuf) && len > 0) {
                s_manualOtaHdrBuf[s_manualOtaHdrLen++] = *bufPtr++;
                len--;
              }
              if (s_manualOtaHdrLen < sizeof(s_manualOtaHdrBuf)) {
                return;
              }
              uint16_t chipId = (uint16_t)s_manualOtaHdrBuf[12] |
                                ((uint16_t)s_manualOtaHdrBuf[13] << 8);
              if (s_manualOtaHdrBuf[0] != 0xE9 || s_manualOtaHdrBuf[1] == 0 ||
                  s_manualOtaHdrBuf[1] > 16 || chipId != 0x0009) {
                Serial.printf("[OTA] Update rejected: bad header magic=0x%02X "
                              "chip=0x%04X\n",
                              s_manualOtaHdrBuf[0], chipId);
                abortManualOtaEarly(400,
                                    "Invalid ESP32-S3 firmware image header");
                return;
              }
              if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
                String beginErr =
                    String("Update.begin failed: ") + Update.errorString();
                Update.printError(Serial);
                abortManualOtaEarly(500, beginErr.c_str());
                return;
              }
              s_manualOtaBegan = true;
              s_manualOtaHeaderVerified = true;
              if (Update.write(s_manualOtaHdrBuf, sizeof(s_manualOtaHdrBuf)) !=
                  sizeof(s_manualOtaHdrBuf)) {
                String hdrErr = String("Flash header write failed: ") +
                                Update.errorString();
                abortManualOtaEarly(500, hdrErr.c_str());
                return;
              }
            }

            if (len > 0 && Update.write(bufPtr, len) != len) {
              Update.printError(Serial);
              String writeErr =
                  String("Flash write failed: ") + Update.errorString();
              abortManualOtaEarly(500, writeErr.c_str());
            }
          } else if (upload.status == UPLOAD_FILE_END) {
            otaInProgress = false;
            busyProcessing = false;
            if (s_manualOtaError.length() > 0) {
              if (s_manualOtaBegan) {
                Update.abort();
                s_manualOtaBegan = false;
              }
              return;
            }
            if (!s_manualOtaHeaderVerified || upload.totalSize < 4096) {
              Serial.println(
                  "[OTA] Update aborted: rejected or truncated payload");
              s_manualOtaError = "Truncated firmware payload (<4 KB)";
              s_manualOtaHttpCode = 400;
              if (s_manualOtaBegan) {
                Update.abort();
                s_manualOtaBegan = false;
              }
            } else if (!Update.end(true)) {
              s_manualOtaError =
                  String("Update verify failed: ") + Update.errorString();
              s_manualOtaHttpCode = 500;
              Update.printError(Serial);
              s_manualOtaBegan = false;
            } else {
              Serial.printf("[OTA] Success: %u bytes\n",
                            (unsigned)upload.totalSize);
            }
          } else if (upload.status == UPLOAD_FILE_ABORTED) {
            otaInProgress = false;
            busyProcessing = false;
            if (s_manualOtaError.length() == 0) {
              s_manualOtaError = "Firmware upload aborted";
              s_manualOtaHttpCode = 400;
            }
            if (s_manualOtaBegan) {
              Update.abort();
              s_manualOtaBegan = false;
            }
          }
        });

    // Captive Portal probes redirect to root (192.168.4.1) for SoftAP clients
    auto handleCaptiveRedirect = []() {
      notifyWebRequest();
      server.sendHeader("Location", String("http://") + apIP.toString() + "/",
                        true);
      server.send(302, "text/plain", "");
    };
    server.on("/generate_204", HTTP_GET, handleCaptiveRedirect);
    server.on("/gen_204", HTTP_GET, handleCaptiveRedirect);
    server.on("/ncsi.txt", HTTP_GET, handleCaptiveRedirect);
    server.on("/hotspot-detect.html", HTTP_GET, handleCaptiveRedirect);
    server.on("/canonical.html", HTTP_GET, handleCaptiveRedirect);
    server.on("/connecttest.txt", HTTP_GET, handleCaptiveRedirect);

    server.onNotFound([]() {
      notifyWebRequest();
      if (apMode && server.client().localIP() == apIP) {
        server.sendHeader("Location", String("http://") + apIP.toString() + "/",
                          true);
        server.send(302, "text/plain", "");
        return;
      }
      server.send(404, "text/plain", "Not Found");
    });

    webRoutesSet = true;
  }
  server.begin();
  s_webServerStarted = true;
}
