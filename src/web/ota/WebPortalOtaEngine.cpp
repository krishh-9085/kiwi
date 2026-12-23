#include "ai/shared/AiTextTools.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "config/RootCaBundle.h"
#include "core/PsramUtils.h"
#include "face/core/FaceDisplay.h"
#include "face/screens/FaceScreens.h"
#include "web/server/WebPortal.h"
#include <Arduino.h>

#ifndef KIWI_ENABLE_WEB_OTA
#define KIWI_ENABLE_WEB_OTA 1
#endif

#if KIWI_ENABLE_WEB_OTA
#include <HTTPClient.h>
#include <Update.h>
#include <WebServer.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>

enum OtaState {
  OTA_IDLE = 0,
  OTA_STARTING,
  OTA_DOWNLOADING,
  OTA_FLASHING,
  OTA_SUCCESS,
  OTA_ERROR
};

static const char *kDefaultOtaUrl =
    "https://github.com/krishh-9085/kiwi/releases/latest/download/KIWI_V1.2.bin";
static constexpr size_t kMinFirmwareBytes = 4096;
static constexpr size_t kOtaStreamBufSize = 1024;
static constexpr int kMaxOtaRedirects = 5;

static portMUX_TYPE s_otaStateMux = portMUX_INITIALIZER_UNLOCKED;
static volatile OtaState s_otaState = OTA_IDLE;
static volatile int s_otaProgress = 0;
static volatile size_t s_otaBytesRead = 0;
static volatile size_t s_otaBytesTotal = 0;
static char s_otaErrorBuf[160] = {0};
static char s_otaTargetUrlBuf[512] = {0};
static volatile bool s_otaTaskActive = false;
static volatile bool s_pendingOtaCommitReboot = false;
static TaskHandle_t s_otaTaskHandle = NULL;

/**
 * Thread-safe updater for OTA state, progress, and human-readable error message.
 */
static void setOtaStatus(OtaState state, int progress, const char *errMsg) {
  portENTER_CRITICAL(&s_otaStateMux);
  s_otaState = state;
  if (progress >= 0) {
    s_otaProgress = progress;
  }
  if (errMsg) {
    strlcpy(s_otaErrorBuf, errMsg, sizeof(s_otaErrorBuf));
  }
  portEXIT_CRITICAL(&s_otaStateMux);
}

static void releaseOtaBusyFlags() {
  portENTER_CRITICAL(&s_otaStateMux);
  s_otaTaskActive = false;
  portEXIT_CRITICAL(&s_otaStateMux);
  busyProcessing = false;
  otaInProgress = false;
}

static void otaShowOled(const char *l1, const char *l2) {
  if (displayLock(80)) {
    drawMessage(l1, l2);
    displayUnlock();
  }
}

/**
 * Parses a dotted numeric version (e.g. "v2.0", "2.1.3") into major/minor/patch.
 */
static bool parseSimpleVersion(const char *s, int &maj, int &min, int &pat) {
  if (!s)
    return false;
  while (*s == 'v' || *s == 'V' || *s == ' ')
    s++;
  if (!isdigit((unsigned char)*s))
    return false;
  maj = 0;
  min = 0;
  pat = 0;
  while (isdigit((unsigned char)*s)) {
    maj = maj * 10 + (*s - '0');
    s++;
  }
  if (*s == '.') {
    s++;
    if (!isdigit((unsigned char)*s))
      return false;
    while (isdigit((unsigned char)*s)) {
      min = min * 10 + (*s - '0');
      s++;
    }
  }
  if (*s == '.') {
    s++;
    if (!isdigit((unsigned char)*s))
      return false;
    while (isdigit((unsigned char)*s)) {
      pat = pat * 10 + (*s - '0');
      s++;
    }
  }
  return true;
}

static int compareVersions(int aMaj, int aMin, int aPat,
                           int bMaj, int bMin, int bPat) {
  if (aMaj != bMaj) return (aMaj < bMaj) ? -1 : 1;
  if (aMin != bMin) return (aMin < bMin) ? -1 : 1;
  if (aPat != bPat) return (aPat < bPat) ? -1 : 1;
  return 0;
}

static bool extractVersionFromUrl(const String &url, int &maj, int &min, int &pat) {
  for (int i = 0; i < (int)url.length() - 2; i++) {
    char c = url[i];
    if ((c == 'v' || c == 'V') && isdigit((unsigned char)url[i + 1])) {
      char prev = (i > 0) ? url[i - 1] : '/';
      if (prev == '/' || prev == '_' || prev == '-' || prev == ' ') {
        if (parseSimpleVersion(url.c_str() + i, maj, min, pat)) {
          return true;
        }
      }
    }
  }
  return false;
}

/**
 * Validates that an OTA URL strictly targets HTTPS on port 443 of the pinned
 * repository (krishh-9085/kiwi). Asset CDN hosts are permitted only during
 * redirect hops after starting from the pinned repo URL.
 */
static bool isAllowedGitHubOtaUrl(const String &rawUrl,
                                  String *outAuthPrefix = nullptr,
                                  bool allowRedirectAssetHost = false) {
  if (rawUrl.length() < 12 || rawUrl.length() > 511)
    return false;

  for (size_t i = 0; i < rawUrl.length(); i++) {
    uint8_t c = (uint8_t)rawUrl[i];
    if (c <= 0x20 || c >= 0x7F)
      return false;
  }

  String scheme = rawUrl.substring(0, 8);
  scheme.toLowerCase();
  if (scheme != "https://")
    return false;

  size_t authEnd = rawUrl.length();
  for (size_t i = 8; i < rawUrl.length(); i++) {
    char c = rawUrl[i];
    if (c == '/' || c == '?' || c == '#') {
      authEnd = i;
      break;
    }
  }

  // Require an explicit '/' path delimiter after authority.
  if (authEnd <= 8 || authEnd >= rawUrl.length() || rawUrl[authEnd] != '/')
    return false;

  String authority = rawUrl.substring(8, authEnd);
  if (authority.indexOf('@') != -1 || authority.indexOf('\\') != -1 ||
      authority.indexOf('[') != -1 || authority.indexOf(']') != -1) {
    return false;
  }

  String host = authority;
  int colonIdx = authority.indexOf(':');
  if (colonIdx != -1) {
    if (authority.substring(colonIdx) != ":443")
      return false;
    host = authority.substring(0, colonIdx);
  }

  host.toLowerCase();
  if (host.length() == 0 || host.endsWith("."))
    return false;

  String path = rawUrl.substring(authEnd);
  String pathLower = path;
  pathLower.toLowerCase();
  // Block path traversal tricks
  if (pathLower.indexOf("..") != -1)
    return false;

  bool hostAllowed = false;
  if (host == "github.com") {
    hostAllowed = pathLower.startsWith("/krishh-9085/kiwi/releases/");
  } else if (host == "api.github.com") {
    hostAllowed = pathLower.startsWith("/repos/krishh-9085/kiwi/releases/");
  } else if (allowRedirectAssetHost) {
    static const char *kAllowedAssetHosts[] = {
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com",
        "github-releases.githubusercontent.com",
    };
    for (size_t i = 0; i < sizeof(kAllowedAssetHosts) / sizeof(kAllowedAssetHosts[0]); i++) {
      if (host == kAllowedAssetHosts[i]) {
        hostAllowed = true;
        break;
      }
    }
  }
  if (!hostAllowed)
    return false;

  if (outAuthPrefix) {
    *outAuthPrefix = "https://" + authority;
  }
  return true;
}

static bool resolveOtaRedirectUrl(const String &currentUrl, String location,
                                  String &nextUrl) {
  location.trim();
  if (location.length() == 0)
    return false;

  String authPrefix;
  if (!isAllowedGitHubOtaUrl(currentUrl, &authPrefix, true))
    return false;

  if (location.startsWith("//")) {
    nextUrl = "https:" + location;
  } else if (location.startsWith("/")) {
    nextUrl = authPrefix + location;
  } else {
    nextUrl = location;
  }

  return isAllowedGitHubOtaUrl(nextUrl, nullptr, true);
}

static bool isValidEsp32S3Header(const uint8_t *hdr, size_t len) {
  if (len < 24)
    return false;
  uint16_t chipId = (uint16_t)hdr[12] | ((uint16_t)hdr[13] << 8);
  return hdr[0] == 0xE9 && hdr[1] >= 1 && hdr[1] <= 16 && chipId == 0x0009;
}

/**
 * Strictly parses an optional JSON payload for POST /ota/install.
 * Accepts "{}" (no keys -> default URL) or {"url":"https://..."}.
 */
static bool parseOtaInstallJson(const String &body, bool &hasUrlKey,
                                String &outUrl, String &errMsg) {
  hasUrlKey = false;
  outUrl = "";
  const size_t n = body.length();
  size_t i = 0;
  auto skipWs = [&]() {
    while (i < n && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' ||
                     body[i] == '\n')) {
      i++;
    }
  };
  auto parseJsonStr = [&](String &out) -> bool {
    if (i >= n || body[i] != '"')
      return false;
    i++;
    out = "";
    while (i < n) {
      char c = body[i++];
      if (c == '"')
        return true;
      if (c == '\\') {
        if (i >= n)
          return false;
        char esc = body[i++];
        if (esc == '"' || esc == '\\' || esc == '/')
          out += esc;
        else if (esc == 'n')
          out += '\n';
        else if (esc == 'r')
          out += '\r';
        else if (esc == 't')
          out += '\t';
        else
          return false;
      } else if ((uint8_t)c < 0x20) {
        return false;
      } else {
        out += c;
      }
    }
    return false;
  };

  skipWs();
  if (i >= n || body[i] != '{') {
    errMsg = "Expected JSON object";
    return false;
  }
  i++;
  skipWs();
  if (i < n && body[i] == '}') {
    i++;
    skipWs();
    if (i != n) {
      errMsg = "Trailing characters after JSON object";
      return false;
    }
    return true;
  }

  String key;
  if (!parseJsonStr(key)) {
    errMsg = "Malformed JSON key";
    return false;
  }
  skipWs();
  if (i >= n || body[i] != ':') {
    errMsg = "Expected ':' after JSON key";
    return false;
  }
  i++;
  skipWs();
  if (key != "url") {
    errMsg = "Unexpected JSON key";
    return false;
  }
  if (!parseJsonStr(outUrl)) {
    errMsg = "Field 'url' must be a JSON string";
    return false;
  }
  hasUrlKey = true;
  skipWs();
  if (i >= n || body[i] != '}') {
    errMsg = "Malformed JSON object";
    return false;
  }
  i++;
  skipWs();
  if (i != n) {
    errMsg = "Trailing characters after JSON object";
    return false;
  }
  return true;
}

static void otaDownloadTask(void *param) {
  (void)param;
  char urlCopy[512] = {0};
  portENTER_CRITICAL(&s_otaStateMux);
  strlcpy(urlCopy, s_otaTargetUrlBuf, sizeof(urlCopy));
  portEXIT_CRITICAL(&s_otaStateMux);
  String currentUrl = String(urlCopy);

  Serial.println("[OTA-URL] Starting verified HTTPS OTA");
  otaShowOled("OTA UPDATE", "Connecting...");

  WiFiClientSecure client;
  HTTPClient http;
  const char *redirectHeaders[] = {"Location"};

  int httpCode = -1;
  bool connectedOk = false;

  for (int hop = 0; hop <= kMaxOtaRedirects; hop++) {
    if (!isAllowedGitHubOtaUrl(currentUrl, nullptr, hop > 0)) {
      setOtaStatus(OTA_ERROR, -1, "Blocked disallowed OTA host or scheme");
      otaShowOled("OTA ERROR", "Blocked Host");
      break;
    }

    client.stop();
    client.setCACert(kKiwiCloudRootCas);
    client.setTimeout(25000);

    if (!http.begin(client, currentUrl)) {
      setOtaStatus(OTA_ERROR, -1, "Failed to begin verified TLS connection");
      Serial.println("[OTA-URL] http.begin failed");
      otaShowOled("OTA ERROR", "Connect Failed");
      break;
    }

    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setRedirectLimit(0);
    http.setConnectTimeout(10000);
    http.setTimeout(25000);
    http.setUserAgent("KiwiRobot-ESP32-OTA");
    http.collectHeaders(redirectHeaders, 1);

    lastProgressAt = millis();
    httpCode = http.GET();
    Serial.printf("[OTA-URL] Hop %d HTTP result: %d\n", hop, httpCode);

    if (httpCode == HTTP_CODE_MOVED_PERMANENTLY || httpCode == HTTP_CODE_FOUND ||
        httpCode == HTTP_CODE_SEE_OTHER ||
        httpCode == HTTP_CODE_TEMPORARY_REDIRECT ||
        httpCode == HTTP_CODE_PERMANENT_REDIRECT) {
      String location = http.header("Location");
      http.end();
      client.stop();

      if (hop == kMaxOtaRedirects) {
        setOtaStatus(OTA_ERROR, -1, "Too many OTA redirects");
        otaShowOled("OTA ERROR", "Too Many Redir");
        break;
      }

      String nextUrl;
      if (!resolveOtaRedirectUrl(currentUrl, location, nextUrl)) {
        setOtaStatus(OTA_ERROR, -1,
                     "Redirect blocked: untrusted host or scheme");
        Serial.printf("[OTA-URL] Blocked redirect: %s\n", location.c_str());
        otaShowOled("OTA ERROR", "Blocked Redir");
        break;
      }
      currentUrl = nextUrl;
      continue;
    }

    if (httpCode == HTTP_CODE_OK) {
      connectedOk = true;
      break;
    }

    String err =
        "HTTP error " + String(httpCode) + ": " + http.errorToString(httpCode);
    setOtaStatus(OTA_ERROR, -1, err.c_str());
    Serial.printf("[OTA-URL] %s\n", err.c_str());
    otaShowOled("OTA ERROR", ("HTTP " + String(httpCode)).c_str());
    http.end();
    client.stop();
    break;
  }

  if (!connectedOk) {
    releaseOtaBusyFlags();
    vTaskDelete(NULL);
    return;
  }

  const esp_partition_t *nextPart = esp_ota_get_next_update_partition(NULL);
  const size_t maxPartBytes = nextPart ? (size_t)nextPart->size : 0x1F0000UL;
  int totalLen = http.getSize();
  Serial.printf("[OTA-URL] Binary size: %d bytes (slot max %u)\n", totalLen,
                (unsigned)maxPartBytes);

  if (totalLen < (int)kMinFirmwareBytes || (size_t)totalLen > maxPartBytes) {
    char errBuf[160];
    snprintf(errBuf, sizeof(errBuf),
             "Invalid firmware size (%d B; allowed %u..%u B)", totalLen,
             (unsigned)kMinFirmwareBytes, (unsigned)maxPartBytes);
    setOtaStatus(OTA_ERROR, -1, errBuf);
    Serial.printf("[OTA-URL] %s\n", errBuf);
    otaShowOled("OTA ERROR", totalLen < (int)kMinFirmwareBytes ? "Bad Size"
                                                              : "File Too Large");
    http.end();
    client.stop();
    releaseOtaBusyFlags();
    vTaskDelete(NULL);
    return;
  }

  portENTER_CRITICAL(&s_otaStateMux);
  s_otaBytesTotal = (size_t)totalLen;
  s_otaState = OTA_DOWNLOADING;
  portEXIT_CRITICAL(&s_otaStateMux);

  size_t streamBufSize = psramFound() ? 4096 : kOtaStreamBufSize;
  uint8_t *buff = (uint8_t *)kiwiPsramAlloc(streamBufSize);
  if (!buff) {
    setOtaStatus(OTA_ERROR, -1,
                 "Out of memory allocating network stream buffer");
    http.end();
    client.stop();
    releaseOtaBusyFlags();
    vTaskDelete(NULL);
    return;
  }

  WiFiClient *stream = http.getStreamPtr();
  uint8_t hdrBuf[24];
  size_t hdrLen = 0;
  bool beganUpdate = false;
  bool aborted = false;
  size_t bytesReadTotal = 0;
  uint32_t lastDataTime = millis();
  uint32_t lastDisplayUpdate = 0;

  while ((http.connected() || stream->available() > 0) &&
         bytesReadTotal < (size_t)totalLen) {
    size_t avail = stream->available();
    if (avail > 0) {
      size_t remaining = (size_t)totalLen - bytesReadTotal;
      size_t want = avail > streamBufSize ? streamBufSize : avail;
      if (want > remaining) {
        want = remaining;
      }
      int n = stream->read(buff, want);
      if (n > 0) {
        lastDataTime = millis();
        lastProgressAt = lastDataTime;

        uint8_t *writePtr = buff;
        size_t writeLen = (size_t)n;

        if (!beganUpdate) {
          size_t need = sizeof(hdrBuf) - hdrLen;
          size_t take = writeLen < need ? writeLen : need;
          memcpy(hdrBuf + hdrLen, writePtr, take);
          hdrLen += take;
          writePtr += take;
          writeLen -= take;

          if (hdrLen == sizeof(hdrBuf)) {
            if (!isValidEsp32S3Header(hdrBuf, hdrLen)) {
              setOtaStatus(OTA_ERROR, -1,
                           "Invalid ESP32-S3 firmware image header");
              Serial.println("[OTA-URL] Rejected invalid ESP32-S3 binary header");
              otaShowOled("OTA ERROR", "Bad Firmware");
              aborted = true;
              break;
            }
            if (!Update.begin((size_t)totalLen, U_FLASH)) {
              String err = String("Update.begin failed: ") + Update.errorString();
              setOtaStatus(OTA_ERROR, -1, err.c_str());
              Serial.printf("[OTA-URL] %s\n", err.c_str());
              otaShowOled("OTA ERROR", Update.errorString());
              aborted = true;
              break;
            }
            beganUpdate = true;
            if (Update.write(hdrBuf, sizeof(hdrBuf)) != sizeof(hdrBuf)) {
              String err =
                  String("Flash header write failed: ") + Update.errorString();
              setOtaStatus(OTA_ERROR, -1, err.c_str());
              Serial.printf("[OTA-URL] %s\n", err.c_str());
              Update.abort();
              aborted = true;
              break;
            }
          }
        }

        if (beganUpdate && writeLen > 0) {
          size_t written = Update.write(writePtr, writeLen);
          if (written != writeLen) {
            String err = String("Flash write failed: ") + Update.errorString();
            setOtaStatus(OTA_ERROR, -1, err.c_str());
            Serial.printf("[OTA-URL] %s\n", err.c_str());
            Update.abort();
            aborted = true;
            break;
          }
        }

        bytesReadTotal += (size_t)n;
        int pct = (int)((bytesReadTotal * 100UL) / (size_t)totalLen);
        portENTER_CRITICAL(&s_otaStateMux);
        s_otaBytesRead = bytesReadTotal;
        s_otaProgress = pct;
        portEXIT_CRITICAL(&s_otaStateMux);

        if (millis() - lastDisplayUpdate >= 250) {
          lastDisplayUpdate = millis();
          char line2[32];
          snprintf(line2, sizeof(line2), "%d%% (%d KB)", pct,
                   (int)(bytesReadTotal / 1024));
          otaShowOled("OTA UPDATING", line2);
        }
      }
    } else {
      if (millis() - lastDataTime > 25000) {
        setOtaStatus(OTA_ERROR, -1,
                     "Network stream timeout while downloading firmware");
        Serial.println("[OTA-URL] Stream timeout");
        if (beganUpdate)
          Update.abort();
        aborted = true;
        break;
      }
      vTaskDelay(10 / portTICK_PERIOD_MS);
    }
  }

  kiwiPsramFree(buff);
  http.end();
  client.stop();

  if (!aborted && bytesReadTotal != (size_t)totalLen) {
    char errBuf[160];
    snprintf(errBuf, sizeof(errBuf),
             "Incomplete download: got %u of %d bytes",
             (unsigned)bytesReadTotal, totalLen);
    setOtaStatus(OTA_ERROR, -1, errBuf);
    Serial.printf("[OTA-URL] %s\n", errBuf);
    if (beganUpdate)
      Update.abort();
    otaShowOled("OTA ERROR", "Incomplete File");
    aborted = true;
  }

  if (!aborted && !beganUpdate) {
    setOtaStatus(OTA_ERROR, -1, "Firmware header incomplete");
    otaShowOled("OTA ERROR", "Bad Firmware");
    aborted = true;
  }

  if (!aborted) {
    setOtaStatus(OTA_FLASHING, -1, nullptr);
    otaShowOled("OTA VERIFYING", "Checking flash...");

    if (Update.end(false)) {
      Serial.printf("[OTA-URL] Flashed %u bytes successfully!\n",
                    (unsigned)bytesReadTotal);
      setOtaStatus(OTA_SUCCESS, 100, nullptr);
      otaShowOled("OTA COMPLETE", "Rebooting Kiwi...");
      // Give UI /ota/status polling a short window to observe "success"
      // before handing off NVS flush + ESP.restart() to Core 1 loop().
      vTaskDelay(1800 / portTICK_PERIOD_MS);
      portENTER_CRITICAL(&s_otaStateMux);
      s_pendingOtaCommitReboot = true;
      s_otaTaskActive = false;
      portEXIT_CRITICAL(&s_otaStateMux);
      vTaskDelete(NULL);
      return;
    } else {
      String err = String("Update.end failed: ") + Update.errorString();
      setOtaStatus(OTA_ERROR, -1, err.c_str());
      Serial.printf("[OTA-URL] %s\n", err.c_str());
      otaShowOled("OTA FAILED", Update.errorString());
    }
  }

  releaseOtaBusyFlags();
  vTaskDelete(NULL);
}

bool isOtaTaskActive() {
  portENTER_CRITICAL(&s_otaStateMux);
  bool active = s_otaTaskActive || s_pendingOtaCommitReboot;
  portEXIT_CRITICAL(&s_otaStateMux);
  return active;
}

void servicePendingOta() {
  bool shouldReboot = false;
  portENTER_CRITICAL(&s_otaStateMux);
  if (s_pendingOtaCommitReboot) {
    s_pendingOtaCommitReboot = false;
    shouldReboot = true;
  }
  portEXIT_CRITICAL(&s_otaStateMux);

  if (!shouldReboot)
    return;

  saveConfigImmediate();
  delay(200);
  ESP.restart();
}

void handleOtaStatus() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");

  OtaState state;
  int progress;
  size_t bytesRead;
  size_t bytesTotal;
  bool running;
  char errCopy[160];

  portENTER_CRITICAL(&s_otaStateMux);
  state = s_otaState;
  progress = s_otaProgress;
  bytesRead = s_otaBytesRead;
  bytesTotal = s_otaBytesTotal;
  running = s_otaTaskActive;
  strlcpy(errCopy, s_otaErrorBuf, sizeof(errCopy));
  portEXIT_CRITICAL(&s_otaStateMux);

  const char *stateStr = "idle";
  switch (state) {
  case OTA_STARTING:
    stateStr = "starting";
    break;
  case OTA_DOWNLOADING:
    stateStr = "downloading";
    break;
  case OTA_FLASHING:
    stateStr = "flashing";
    break;
  case OTA_SUCCESS:
    stateStr = "success";
    break;
  case OTA_ERROR:
    stateStr = "error";
    break;
  default:
    stateStr = "idle";
    break;
  }

  String json = "{";
  json += "\"state\":\"" + String(stateStr) + "\",";
  json += "\"progress\":" + String(progress) + ",";
  json += "\"bytes_read\":" + String((unsigned long)bytesRead) + ",";
  json += "\"bytes_total\":" + String((unsigned long)bytesTotal) + ",";
  json += "\"running\":" + String(running ? "true" : "false") + ",";
  json += "\"error\":\"";
  appendJsonEscaped(json, errCopy);
  json += "\"}";

  server.send(200, "application/json", json);
}

void handleOtaInstall() {
  if (!verifyPortalWriteRequest())
    return;

  if (server.hasHeader("Content-Length")) {
    long cl = server.header("Content-Length").toInt();
    if (cl < 0 || cl > 1024) {
      server.send(413, "application/json",
                  "{\"ok\":false,\"error\":\"OTA request body too large\"}");
      return;
    }
  }

  String url = "";
  if (server.hasArg("url")) {
    url = server.arg("url");
    url.trim();
    if (url.length() == 0) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"Empty OTA URL parameter\"}");
      return;
    }
  } else if (server.hasArg("plain")) {
    String plain = server.arg("plain");
    if (plain.length() > 1024) {
      server.send(413, "application/json",
                  "{\"ok\":false,\"error\":\"OTA request body too large\"}");
      return;
    }
    plain.trim();
    if (plain.length() > 0) {
      bool hasUrlKey = false;
      String parsedUrl;
      String jsonErr;
      if (!parseOtaInstallJson(plain, hasUrlKey, parsedUrl, jsonErr)) {
        server.send(400, "application/json",
                    "{\"ok\":false,\"error\":\"" + jsonErr + "\"}");
        return;
      }
      if (hasUrlKey) {
        parsedUrl.trim();
        if (parsedUrl.length() == 0) {
          server.send(400, "application/json",
                      "{\"ok\":false,\"error\":\"Field 'url' cannot be empty\"}");
          return;
        }
        url = parsedUrl;
      }
    }
  }

  if (url.length() == 0) {
    url = kDefaultOtaUrl;
  }

  if (!isAllowedGitHubOtaUrl(url, nullptr, false)) {
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"Invalid OTA URL. Only official krishh-9085/kiwi GitHub releases over HTTPS are allowed.\"}");
    return;
  }

  int curMaj = 0, curMin = 0, curPat = 0;
  int newMaj = 0, newMin = 0, newPat = 0;
  if (parseSimpleVersion(FIRMWARE_VER, curMaj, curMin, curPat) &&
      extractVersionFromUrl(url, newMaj, newMin, newPat) &&
      compareVersions(newMaj, newMin, newPat, curMaj, curMin, curPat) < 0) {
    Serial.println("[OTA] OTA rejected: downgrade");
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"OTA rejected: downgrade is not allowed.\"}");
    return;
  }

  portENTER_CRITICAL(&s_otaStateMux);
  if (busyProcessing || otaInProgress || s_otaTaskActive ||
      s_pendingOtaCommitReboot) {
    portEXIT_CRITICAL(&s_otaStateMux);
    server.send(409, "application/json",
                "{\"ok\":false,\"error\":\"Robot is currently busy or OTA is already running.\"}");
    return;
  }
  strlcpy(s_otaTargetUrlBuf, url.c_str(), sizeof(s_otaTargetUrlBuf));
  s_otaState = OTA_STARTING;
  s_otaProgress = 0;
  s_otaBytesRead = 0;
  s_otaBytesTotal = 0;
  s_otaErrorBuf[0] = '\0';
  s_pendingOtaCommitReboot = false;
  s_otaTaskActive = true;
  otaInProgress = true;
  busyProcessing = true;
  lastProgressAt = millis();
  portEXIT_CRITICAL(&s_otaStateMux);

  BaseType_t res = xTaskCreate(otaDownloadTask, "ota_url_task", 10240, NULL, 1,
                               &s_otaTaskHandle);
  if (res != pdPASS) {
    portENTER_CRITICAL(&s_otaStateMux);
    s_otaState = OTA_ERROR;
    strlcpy(s_otaErrorBuf, "Failed to create FreeRTOS OTA background task",
            sizeof(s_otaErrorBuf));
    s_otaTaskActive = false;
    portEXIT_CRITICAL(&s_otaStateMux);
    otaInProgress = false;
    busyProcessing = false;
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"Failed to create OTA task\"}");
    return;
  }

  server.send(200, "application/json",
              "{\"ok\":true,\"message\":\"OTA update initiated\"}");
}

void handleOtaRollback() {
  if (!verifyPortalWriteRequest())
    return;

  if (busyProcessing || otaInProgress || isOtaTaskActive()) {
    server.send(409, "application/json",
                "{\"ok\":false,\"error\":\"Robot is busy or OTA in progress.\"}");
    return;
  }

  if (!esp_ota_check_rollback_is_possible()) {
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"No valid previous firmware partition available for rollback.\"}");
    return;
  }

  saveConfigImmediate();
  server.sendHeader("Connection", "close");
  server.send(200, "application/json",
              "{\"ok\":true,\"message\":\"Rolling back to previous firmware...\"}");
  server.client().flush();
  delay(250);
  if (esp_ota_mark_app_invalid_rollback_and_reboot() != ESP_OK) {
    Serial.println("[OTA] Rollback call failed!");
  }
}

#else // !KIWI_ENABLE_WEB_OTA (single-app USB partition layout)

#include <WebServer.h>

bool isOtaTaskActive() { return false; }
void servicePendingOta() {}

void handleOtaStatus() {
  notifyWebRequest();
  if (!verifyPortalSameOrigin()) {
    sendPortalRejectOrigin();
    return;
  }
  server.send(200, "application/json",
              "{\"state\":\"error\",\"progress\":0,\"bytes_read\":0,"
              "\"bytes_total\":0,\"running\":false,\"disabled\":true,"
              "\"error\":\"Web OTA is disabled in USB single-app layout. Flash via USB.\"}");
}

void handleOtaInstall() {
  if (!verifyPortalWriteRequest())
    return;
  Serial.println("[OTA] Rejected: Web OTA is disabled in USB single-app layout");
  server.send(501, "application/json",
              "{\"ok\":false,\"error\":\"Web OTA is disabled in USB single-app layout. Please flash firmware via USB.\"}");
}

void handleOtaRollback() {
  if (!verifyPortalWriteRequest())
    return;
  server.send(501, "application/json",
              "{\"ok\":false,\"error\":\"OTA rollback is unavailable in USB single-app layout.\"}");
}

#endif // KIWI_ENABLE_WEB_OTA
