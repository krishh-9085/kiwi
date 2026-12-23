#pragma once
#include <Arduino.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

struct HttpStream {
  WiFiClient *c = nullptr;
  bool chunked = false;
  long contentLeft = -1;
  long chunkLeft = 0;
  bool finished = false;
};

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

bool hasTlsFetchHeap(uint32_t minNoPsramHeap = 28000);
bool httpReadLine(WiFiClient &c, String &line, uint32_t timeoutMs = 5000,
                  bool *outTruncated = nullptr);
int httpReadBlock(HttpStream &s, uint8_t *dst, size_t maxLen);
bool ensureDns(const String &host);
bool tlsConnect(WiFiClientSecure &c, const String &host, const char *tag);
bool clientWriteAll(WiFiClient &c, const uint8_t *buf, size_t len);
void initMbedTlsPsram();
bool tryAcquireBgFetchSlot();
void releaseBgFetchSlot();
