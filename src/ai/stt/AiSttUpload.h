#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <stddef.h>
#include <stdint.h>

struct SttTlsSession {
  WiFiClientSecure client;
  String host;
  uint32_t lastUsedAt = 0;

  void reset() {
    client.stop();
    host = "";
    lastUsedAt = 0;
  }
};

extern SttTlsSession s_sttTls;

bool sttWriteChunk(WiFiClient &c, const uint8_t *p, size_t n);
SttCfg resolveStt();
bool sttResolveAlternate(const SttCfg &primary, SttCfg &altOut,
                         String &altHost, String &altPath);
String sttMakeBoundary();
void sttBuildMultipartParts(const SttCfg &cfg, const String &boundary,
                            String &part1, String &part2, String &ending);
int sttReadHttpResponse(WiFiClientSecure &client, const char *logTag,
                        String &responseOut, String &retryAfterOut,
                        bool keepAliveRequested = false,
                        bool *outKeptAlive = nullptr,
                        uint32_t firstByteTimeoutMs = 12000);
int sttUploadReplay(const SttCfg &cfg, const String &host, const String &path,
                    const int16_t *pcm, size_t count, String &responseOut,
                    String &retryAfterOut);
