#pragma once
#include <Arduino.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "core/PsramUtils.h"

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

class BoundedPsramStream final : public Stream {
public:
  BoundedPsramStream(size_t maxBytes, const char *tag) : maxBytes_(maxBytes) {
    buf_ = (char *)kiwiPsramAllocStrict(maxBytes_ + 1, tag);
    if (buf_) {
      buf_[0] = '\0';
    }
  }
  ~BoundedPsramStream() override { kiwiPsramFree(buf_); }

  BoundedPsramStream(const BoundedPsramStream &) = delete;
  BoundedPsramStream &operator=(const BoundedPsramStream &) = delete;

  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

  size_t write(uint8_t b) override { return write(&b, 1); }

  size_t write(const uint8_t *buf, size_t size) override {
    if (!buf_ || !buf || size == 0)
      return 0;
    if (len_ + size > maxBytes_) {
      overflowed_ = true;
      setWriteError(1);
      return 0;
    }
    memcpy(buf_ + len_, buf, size);
    len_ += size;
    buf_[len_] = '\0';
    return size;
  }

  bool ok() const { return buf_ != nullptr; }
  const char *data() const { return buf_ ? buf_ : ""; }
  size_t length() const { return len_; }
  bool overflowed() const { return overflowed_; }

private:
  char *buf_ = nullptr;
  size_t maxBytes_ = 0;
  size_t len_ = 0;
  bool overflowed_ = false;
};

bool hasTlsFetchHeap(uint32_t minNoPsramHeap = 28000);
bool hasBgFetchHeap(uint32_t minNoPsramHeap = 32000);
bool httpReadLine(WiFiClient &c, String &line, uint32_t timeoutMs = 5000,
                  bool *outTruncated = nullptr);
int httpReadBlock(HttpStream &s, uint8_t *dst, size_t maxLen);
bool ensureDns(const String &host);
bool tlsConnect(WiFiClientSecure &c, const String &host, const char *tag);
bool clientWriteAll(WiFiClient &c, const uint8_t *buf, size_t len);
void initMbedTlsPsram();
bool tryAcquireBgFetchSlot();
void releaseBgFetchSlot();
