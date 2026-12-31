#include "ai/shared/AiTransport.h"
#include <atomic>
#include "core/KiwiLog.h"
#include "config/AiConfig.h"
#include "core/Timing.h"
#include "behavior/interaction/InteractionManager.h"
#include <esp_heap_caps.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <mbedtls/platform.h>

// ============================================================
// MBEDTLS PSRAM DYNAMIC ALLOCATOR
// Routes TLS handshake context, buffers, and cert tables to 2MB PSRAM
// ============================================================
static void *psram_mbedtls_calloc(size_t n, size_t size) {
  if (psramFound()) {
    void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) return p;
  }
  return heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static void psram_mbedtls_free(void *ptr) {
  heap_caps_free(ptr);
}

void initMbedTlsPsram() {
  if (psramFound()) {
    mbedtls_platform_set_calloc_free(psram_mbedtls_calloc, psram_mbedtls_free);
    Serial.printf("[TLS] MbedTLS PSRAM dynamic memory active (Free PSRAM: %u KB)\n",
                  (unsigned)(ESP.getFreePsram() / 1024));
  }
}

// ============================================================
bool hasTlsFetchHeap(uint32_t minNoPsramHeap) {
  uint32_t freeH = ESP.getFreeHeap();
  uint32_t maxBlk = ESP.getMaxAllocHeap();
  // F82: check contiguous max block alongside free heap so fragmented RAM skips TLS cleanly
  if (maxBlk < KIWI_BG_FETCH_MIN_MAXBLK) {
    static uint32_t s_lastFragLogAt = 0;
    uint32_t now = millis();
    if (s_lastFragLogAt == 0 || (uint32_t)(now - s_lastFragLogAt) >= 15000UL) {
      s_lastFragLogAt = now;
      Serial.printf("[TLS] Heap fragmented: free=%u maxblk=%u < %lu\n",
                    (unsigned)freeH, (unsigned)maxBlk,
                    (unsigned long)KIWI_BG_FETCH_MIN_MAXBLK);
    }
    return false;
  }
  if (psramFound() && ESP.getFreePsram() >= 65536) {
    return freeH >= 24000;
  }
  return freeH >= minNoPsramHeap;
}

bool hasBgFetchHeap(uint32_t minNoPsramHeap) {
  if (psramFound() && ESP.getFreePsram() >= KIWI_BG_FETCH_MIN_PSRAM_FREE) {
    uint32_t freeH = ESP.getFreeHeap();
    uint32_t maxBlk = ESP.getMaxAllocHeap();
    return (freeH >= KIWI_BG_FETCH_PSRAM_MIN_FREE &&
            maxBlk >= KIWI_BG_FETCH_PSRAM_MIN_MAXBLK);
  }
  return hasTlsFetchHeap(minNoPsramHeap);
}

bool httpReadLine(WiFiClient &c, String &line, uint32_t timeoutMs,
                  bool *outTruncated) {
  line = "";
  line.reserve(128);
  if (outTruncated)
    *outTruncated = false;
  bool truncated = false;
  char chunk[64];
  size_t chunkPos = 0;
  // F13: start tracks total line deadline; idleT0 tracks idle gap between bytes.
  uint32_t start = millis();
  uint32_t idleT0 = start;
  while ((uint32_t)(millis() - start) < timeoutMs) {
    if (cancelRequest)
      return false;
    int avail = c.available();
    if (avail > 0) {
      while (avail-- > 0) {
        int r = c.read();
        if (r < 0)
          break;
        char ch = (char)r;
        if (ch == '\n') {
          if (chunkPos > 0 && line.length() < 4096) {
            size_t room = 4096 - line.length();
            line.concat(chunk, (unsigned int)(chunkPos < room ? chunkPos : room));
            if (chunkPos > room)
              truncated = true;
          }
          if (truncated) {
            if (outTruncated)
              *outTruncated = true;
            Serial.println("[NET] WARN: httpReadLine truncated at 4096 bytes");
            return false;
          }
          line.trim();
          return true;
        }
        if (line.length() + chunkPos < 4096) {
          chunk[chunkPos++] = ch;
          if (chunkPos == sizeof(chunk)) {
            line.concat(chunk, (unsigned int)chunkPos);
            chunkPos = 0;
          }
        } else {
          truncated = true;
        }
      }
      if (chunkPos > 0) {
        line.concat(chunk, (unsigned int)chunkPos);
        chunkPos = 0;
      }
      idleT0 = millis();
    } else {
      if (!c.connected()) {
        if (chunkPos > 0) {
          line.concat(chunk, (unsigned int)chunkPos);
        }
        if (truncated && outTruncated)
          *outTruncated = true;
        return false;
      }
      if ((uint32_t)(millis() - idleT0) > timeoutMs)
        return false; // Idle gap limit aligned with caller timeout
      serviceUi();
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }
  if (truncated && outTruncated)
    *outTruncated = true;
  return false;
}

int httpReadBlock(HttpStream &s, uint8_t *buf, size_t maxLen) {
  if (s.finished)
    return -1;
  if (s.chunked && s.chunkLeft <= 0) {
    String line;
    do {
      if (!httpReadLine(*s.c, line, 10000)) {
        s.finished = true;
        return -1;
      }
    } while (line.length() == 0);
    // F14: validate hex chunk size strictly; malformed chunk size is an error, not clean EOF
    char *endPtr = nullptr;
    long parsedLen = strtol(line.c_str(), &endPtr, 16);
    while (endPtr && (*endPtr == ' ' || *endPtr == '\t')) {
      endPtr++;
    }
    if (!endPtr || endPtr == line.c_str() ||
        (*endPtr != '\0' && *endPtr != ';') || parsedLen < 0) {
      Serial.println("[NET] WARN: Malformed HTTP chunk size; aborting stream");
      s.finished = true;
      return -2;
    }
    s.chunkLeft = parsedLen;
    if (s.chunkLeft == 0) {
      // Drain trailing CRLF / optional trailers after "0\r\n" for clean keep-alive reuse
      String trailer;
      for (int t = 0; t < 16 && httpReadLine(*s.c, trailer, 80) && trailer.length() > 0; t++) {
      }
      s.finished = true;
      return -1;
    }
  }
  if (!s.chunked && s.contentLeft == 0) {
    s.finished = true;
    return -1;
  }
  size_t want = maxLen;
  if (s.chunked && (long)want > s.chunkLeft)
    want = s.chunkLeft;
  if (!s.chunked && s.contentLeft > 0 && (long)want > s.contentLeft)
    want = s.contentLeft;
  if (!s.c->available()) {
    if (!s.c->connected()) {
      s.finished = true;
      return -1;
    }
    return 0;
  }
  int n = s.c->read(buf, want);
  if (n < 0) {
    s.finished = true;
    return -1;
  }
  if (n == 0)
    return 0;
  if (s.chunked)
    s.chunkLeft -= n;
  else if (s.contentLeft > 0)
    s.contentLeft -= n;
  return n;
}

bool ensureDns(const String &host) {
  struct DnsCacheSlot {
    String host;
    IPAddress ip;
    uint32_t cachedAt;
    bool valid;
  };
  static DnsCacheSlot cache[4];
  static IPAddress s_lastLocalIp(0, 0, 0, 0);
  static portMUX_TYPE s_dnsInitMux = portMUX_INITIALIZER_UNLOCKED;
  static SemaphoreHandle_t s_dnsMux = nullptr;
  if (!s_dnsMux) {
    SemaphoreHandle_t created = xSemaphoreCreateMutex();
    if (created) {
      bool adopted = false;
      portENTER_CRITICAL(&s_dnsInitMux);
      if (!s_dnsMux) {
        s_dnsMux = created;
        adopted = true;
      }
      portEXIT_CRITICAL(&s_dnsInitMux);
      if (!adopted) {
        vSemaphoreDelete(created);
      }
    }
  }
  auto lockDns = [&]() -> bool {
    return s_dnsMux && xSemaphoreTake(s_dnsMux, pdMS_TO_TICKS(500)) == pdTRUE;
  };
  auto unlockDns = [&]() {
    if (s_dnsMux)
      xSemaphoreGive(s_dnsMux);
  };

  if (!host.length() || WiFi.status() != WL_CONNECTED) {
    if (lockDns()) {
      for (int i = 0; i < 4; i++)
        cache[i].valid = false;
      s_lastLocalIp = IPAddress(0, 0, 0, 0);
      unlockDns();
    }
    return false;
  }

  IPAddress curIp = WiFi.localIP();
  uint32_t now = millis();
  if (lockDns()) {
    if (curIp != s_lastLocalIp) {
      for (int i = 0; i < 4; i++)
        cache[i].valid = false;
      s_lastLocalIp = curIp;
    }
    for (int i = 0; i < 4; i++) {
      if (cache[i].valid && cache[i].host == host &&
          (now - cache[i].cachedAt) < 300000UL) {
        unlockDns();
        return true;
      }
    }
    unlockDns();
  }

  IPAddress ip;
  if (WiFi.hostByName(host.c_str(), ip) == 1) {
    KLOG_DEBUG("[DNS] %s -> %s\n", host.c_str(), ip.toString().c_str());
    if (lockDns()) {
      int slot = 0;
      uint32_t oldestAge = 0;
      for (int i = 0; i < 4; i++) {
        if (!cache[i].valid || cache[i].host == host) {
          slot = i;
          break;
        }
        uint32_t age = now - cache[i].cachedAt;
        if (age >= oldestAge) {
          oldestAge = age;
          slot = i;
        }
      }
      cache[slot] = {host, ip, now, true};
      unlockDns();
    }
    return true;
  }

  Serial.println("[DNS] Lookup failed; adding fallback DNS 8.8.8.8 / 1.1.1.1 without overriding DHCP");
  esp_netif_t *staNetif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (staNetif) {
    esp_netif_dns_info_t dnsInfo = {};
    dnsInfo.ip.type = ESP_IPADDR_TYPE_V4;
    if (WiFi.dnsIP(0) == IPAddress(0, 0, 0, 0)) {
      dnsInfo.ip.u_addr.ip4.addr = (uint32_t)IPAddress(8, 8, 8, 8);
      esp_netif_set_dns_info(staNetif, ESP_NETIF_DNS_MAIN, &dnsInfo);
    }
    dnsInfo.ip.u_addr.ip4.addr = (uint32_t)IPAddress(8, 8, 8, 8);
    esp_netif_set_dns_info(staNetif, ESP_NETIF_DNS_BACKUP, &dnsInfo);
    dnsInfo.ip.u_addr.ip4.addr = (uint32_t)IPAddress(1, 1, 1, 1);
    esp_netif_set_dns_info(staNetif, ESP_NETIF_DNS_FALLBACK, &dnsInfo);
  }
  waitMs(250, []() -> bool { return (bool)cancelRequest; });
  if (cancelRequest)
    return false;

  if (WiFi.hostByName(host.c_str(), ip) == 1) {
    Serial.printf("[DNS] %s -> %s (fallback)\n", host.c_str(),
                  ip.toString().c_str());
    if (lockDns()) {
      cache[0] = {host, ip, millis(), true};
      unlockDns();
    }
    return true;
  }
  Serial.println("[DNS] Still failing");
  return false;
}

struct Core0TlsConnectArgs {
  WiFiClientSecure *client;
  const char *host;
  uint32_t timeoutMs;
  std::atomic<bool> ok{false};
  SemaphoreHandle_t done;
};

static void core0TlsConnectTask(void *arg) {
  auto *a = (Core0TlsConnectArgs *)arg;
  bool res = a->client->connect(a->host, 443, a->timeoutMs);
  a->ok.store(res, std::memory_order_release);
  xSemaphoreGive(a->done);
  vTaskDelete(nullptr);
}

static bool tlsConnectOffload(WiFiClientSecure &c, const String &host,
                              uint32_t connectTimeoutMs) {
  // Already on Core 0 (WiFi/lwIP/prewarm tasks) -> run directly.
  if (xPortGetCoreID() == 0) {
    return c.connect(host.c_str(), 443, connectTimeoutMs);
  }
  SemaphoreHandle_t done = xSemaphoreCreateBinary();
  if (!done) {
    return c.connect(host.c_str(), 443, connectTimeoutMs);
  }
  Core0TlsConnectArgs args{&c, host.c_str(), connectTimeoutMs, {false}, done};
  BaseType_t rc = xTaskCreatePinnedToCore(core0TlsConnectTask, "tls_conn", 6144,
                                          &args, 2, nullptr, 0);
  if (rc != pdPASS) {
    vSemaphoreDelete(done);
    return c.connect(host.c_str(), 443, connectTimeoutMs);
  }
  // Keep Core 1 free for uiDisplayTask while Core 0 runs the TLS handshake.
  while (xSemaphoreTake(done, pdMS_TO_TICKS(15)) != pdTRUE) {
    serviceUi();
  }
  bool ok = args.ok.load(std::memory_order_acquire);
  vSemaphoreDelete(done);
  return ok;
}

bool tlsConnect(WiFiClientSecure &c, const String &host, const char *tag) {
  for (int attempt = 1; attempt <= 2; attempt++) {
    if (cancelRequest)
      return false;
    c.stop();
    serviceUi();
    Serial.printf("[%s] TLS connect %s try %d heap=%u maxblk=%u\n", tag,
                  host.c_str(), attempt, (unsigned)ESP.getFreeHeap(),
                  (unsigned)ESP.getMaxAllocHeap());
    uint32_t t0 = millis();
    uint32_t connectTimeoutMs = (attempt == 1) ? 3000 : 2500;
    bool ok = tlsConnectOffload(c, host, connectTimeoutMs);
    serviceUi();
    Serial.printf("[%s] connect()=%d after %lu ms\n", tag, ok ? 1 : 0,
                  (unsigned long)(millis() - t0));
    if (ok)
      return true;
    char err[100];
    err[0] = 0;
    int code = c.lastError(err, sizeof(err));
    Serial.printf("[%s] TLS error %d: %s\n", tag, code, err);
    if (cancelRequest)
      return false;
    waitMs(250, []() -> bool { return (bool)cancelRequest; });
  }
  return false;
}

// W10: Non-blocking shared background TLS fetch gate (prevents concurrent
// Weather/AQI TLS handshakes without ever blocking caller tasks).
static std::atomic<bool> s_bgTlsFetchActive{false};

bool tryAcquireBgFetchSlot() {
  bool expected = false;
  return s_bgTlsFetchActive.compare_exchange_strong(expected, true,
                                                    std::memory_order_acq_rel);
}

void releaseBgFetchSlot() {
  s_bgTlsFetchActive.store(false, std::memory_order_release);
}

bool clientWriteAll(WiFiClient &c, const uint8_t *p, size_t n) {
  size_t off = 0;
  uint32_t tIdle = millis();
  uint32_t tStart = tIdle;
  // F15: enforce both idle stall timeout (8s) and total deadline (25s) against slow-drip
  while (off < n) {
    if (cancelRequest || !c.connected())
      return false;
    uint32_t now = millis();
    if ((uint32_t)(now - tStart) > 25000UL) {
      Serial.println("[NET] Socket write total deadline exceeded (25s); aborting");
      return false;
    }
    int w = c.write(p + off, n - off);
    if (w < 0) {
      Serial.printf("[NET] Socket write error (%d); aborting upload\n", w);
      return false;
    }
    if (w == 0) {
      if ((uint32_t)(now - tIdle) > 8000UL)
        return false;
      serviceUi();
      vTaskDelay(2 / portTICK_PERIOD_MS);
      continue;
    }
    off += w;
    tIdle = now;
  }
  return true;
}
