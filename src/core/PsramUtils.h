#pragma once
#include <Arduino.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

inline std::atomic<uint32_t> &kiwiPsramFallbackCountRef() {
  static std::atomic<uint32_t> count{0};
  return count;
}

inline std::atomic<size_t> &kiwiPsramFallbackBytesRef() {
  static std::atomic<size_t> bytes{0};
  return bytes;
}

inline uint32_t kiwiPsramFallbackCount() {
  return kiwiPsramFallbackCountRef().load(std::memory_order_relaxed);
}

inline size_t kiwiPsramFallbackBytes() {
  return kiwiPsramFallbackBytesRef().load(std::memory_order_relaxed);
}

inline void kiwiRecordSramFallback(size_t bytes, bool psramWasExpected) {
  uint32_t cnt =
      kiwiPsramFallbackCountRef().fetch_add(1, std::memory_order_relaxed) + 1;
  kiwiPsramFallbackBytesRef().fetch_add(bytes, std::memory_order_relaxed);
  if (psramWasExpected && (cnt <= 5 || (cnt % 25) == 0)) {
    Serial.printf(
        "[PSRAM] WARN: SPIRAM alloc failed (%u bytes), fell back to internal SRAM (count=%lu)\n",
        (unsigned)bytes, (unsigned long)cnt);
  }
}

/**
 * Allocates raw bytes in external 2MB PSRAM when available, falling back
 * cleanly to internal heap so non-PSRAM targets remain safe.
 */
inline void *kiwiPsramAlloc(size_t bytes, bool *outInPsram = nullptr) {
  if (outInPsram)
    *outInPsram = false;
  if (bytes == 0)
    return nullptr;
  bool hasPsram = psramFound();
  if (hasPsram) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      if (outInPsram)
        *outInPsram = true;
      return p;
    }
  }
  if (bytes >= 4096U) {
    Serial.printf("[HEAP] psram alloc fail bytes=%u action=disabled\n",
                  (unsigned)bytes);
    return nullptr;
  }
  Serial.printf("[HEAP] psram alloc fail bytes=%u action=fallback_internal\n",
                (unsigned)bytes);
  void *p = malloc(bytes);
  if (p) {
    kiwiRecordSramFallback(bytes, hasPsram);
  }
  return p;
}

inline void *kiwiPsramCalloc(size_t count, size_t size,
                             bool *outInPsram = nullptr) {
  if (outInPsram)
    *outInPsram = false;
  if (count == 0 || size == 0)
    return nullptr;
  if (count > SIZE_MAX / size)
    return nullptr;
  bool hasPsram = psramFound();
  if (hasPsram) {
    void *p =
        heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      if (outInPsram)
        *outInPsram = true;
      return p;
    }
  }
  void *p = calloc(count, size);
  if (p) {
    kiwiRecordSramFallback(count * size, hasPsram);
  }
  return p;
}

/**
 * Strict PSRAM allocation with NO silent internal SRAM fallback.
 * Logs "[HEAP] WARN: PSRAM alloc failed, <what>, <bytes>" on failure.
 */
inline void *kiwiPsramAllocStrict(size_t bytes, const char *what) {
  if (bytes == 0)
    return nullptr;
  if (psramFound()) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
      return p;
  }
  Serial.printf("[HEAP] WARN: PSRAM alloc failed, %s, %u\n",
                what ? what : "unknown", (unsigned)bytes);
  return nullptr;
}

inline void kiwiPsramFree(void *ptr) {
  if (ptr)
    heap_caps_free(ptr);
}

/**
 * Lightweight PSRAM-backed string buffer so long conversation turns and caches
 * consume zero internal SRAM while resting in memory.
 * W41: single-owner / caller-locked (all shared AiChatHistory uses hold s_chatHistMux).
 */
class PsramString {
public:
  PsramString() = default;
  ~PsramString() { clear(); }

  PsramString(const PsramString &other) { set(other.c_str(), other.len_); }
  PsramString &operator=(const PsramString &other) {
    if (this != &other)
      set(other.c_str(), other.len_);
    return *this;
  }

  PsramString(PsramString &&other) noexcept
      : data_(other.data_), len_(other.len_), cap_(other.cap_) {
    other.data_ = nullptr;
    other.len_ = 0;
    other.cap_ = 0;
  }
  PsramString &operator=(PsramString &&other) noexcept {
    if (this != &other) {
      clear();
      data_ = other.data_;
      len_ = other.len_;
      cap_ = other.cap_;
      other.data_ = nullptr;
      other.len_ = 0;
      other.cap_ = 0;
    }
    return *this;
  }

  void clear() {
    kiwiPsramFree(data_);
    data_ = nullptr;
    len_ = 0;
    cap_ = 0;
  }

  void shrinkToFit() {
    if (!data_)
      return;
    if (len_ == 0) {
      clear();
      return;
    }
    if (cap_ <= len_ + 1)
      return;
    char *buf = (char *)kiwiPsramAlloc(len_ + 1);
    if (!buf)
      return;
    memcpy(buf, data_, len_ + 1);
    kiwiPsramFree(data_);
    data_ = buf;
    cap_ = len_ + 1;
  }

  bool set(const char *s, size_t n) {
    if (!s || n == 0) {
      if (data_) {
        if (cap_ > 512) {
          clear();
          lastAssignOk_ = true;
          return true;
        }
        data_[0] = '\0';
      }
      len_ = 0;
      lastAssignOk_ = true;
      return true;
    }
    if (n == SIZE_MAX) {
      lastAssignOk_ = false;
      Serial.println("[PSRAM] WARN: PsramString assign size overflow, keeping previous value");
      return false;
    }
    // Reuse existing buffer when capacity fits, handling self-overlap safely
    if (data_ && n + 1 <= cap_) {
      if (s != data_) {
        memmove(data_, s, n);
      }
      data_[n] = '\0';
      len_ = n;
      lastAssignOk_ = true;
      return true;
    }
    char *buf = (char *)kiwiPsramAlloc(n + 1);
    if (!buf) {
      // Preserve existing content on allocation failure and log warning
      lastAssignOk_ = false;
      Serial.printf("[PSRAM] WARN: PsramString assign failed (%u bytes), keeping previous value\n",
                    (unsigned)(n + 1));
      return false;
    }
    memcpy(buf, s, n);
    buf[n] = '\0';
    kiwiPsramFree(data_);
    data_ = buf;
    len_ = n;
    cap_ = n + 1;
    lastAssignOk_ = true;
    return true;
  }

  bool setStrict(const char *s, size_t n, const char *what) {
    if (!s || n == 0) {
      if (data_) {
        if (cap_ > 512) {
          clear();
          lastAssignOk_ = true;
          return true;
        }
        data_[0] = '\0';
      }
      len_ = 0;
      lastAssignOk_ = true;
      return true;
    }
    if (n == SIZE_MAX) {
      lastAssignOk_ = false;
      Serial.printf("[HEAP] WARN: PSRAM alloc failed, %s, overflow\n",
                    what ? what : "PsramString");
      return false;
    }
    if (data_ && n + 1 <= cap_) {
      if (s != data_) {
        memmove(data_, s, n);
      }
      data_[n] = '\0';
      len_ = n;
      lastAssignOk_ = true;
      return true;
    }
    char *buf = (char *)kiwiPsramAllocStrict(n + 1, what ? what : "PsramString");
    if (!buf) {
      lastAssignOk_ = false;
      return false;
    }
    memcpy(buf, s, n);
    buf[n] = '\0';
    kiwiPsramFree(data_);
    data_ = buf;
    len_ = n;
    cap_ = n + 1;
    lastAssignOk_ = true;
    return true;
  }

  bool setStrict(const String &s, const char *what) {
    return setStrict(s.c_str(), s.length(), what);
  }

  bool appendStrict(const char *s, size_t n, const char *what, size_t maxBytes = 0) {
    if (!s || n == 0) {
      lastAssignOk_ = true;
      return true;
    }
    if (maxBytes > 0) {
      if (len_ >= maxBytes) {
        lastAssignOk_ = true;
        return true;
      }
      if (n > maxBytes - len_) {
        n = maxBytes - len_;
      }
    }
    size_t newLen = len_ + n;
    if (data_ && newLen + 1 <= cap_) {
      memcpy(data_ + len_, s, n);
      data_[newLen] = '\0';
      len_ = newLen;
      lastAssignOk_ = true;
      return true;
    }
    size_t newCap = (cap_ > 0) ? (cap_ * 2) : 256;
    if (newCap < newLen + 1)
      newCap = newLen + 1;
    if (maxBytes > 0 && newCap > maxBytes + 1)
      newCap = maxBytes + 1;
    char *buf = (char *)kiwiPsramAllocStrict(newCap, what ? what : "PsramString_append");
    if (!buf) {
      lastAssignOk_ = false;
      return false;
    }
    if (data_ && len_ > 0)
      memcpy(buf, data_, len_);
    memcpy(buf + len_, s, n);
    buf[newLen] = '\0';
    kiwiPsramFree(data_);
    data_ = buf;
    len_ = newLen;
    cap_ = newCap;
    lastAssignOk_ = true;
    return true;
  }

  bool lastAssignOk() const { return lastAssignOk_; }

  bool set(const String &s) { return set(s.c_str(), s.length()); }

  PsramString &operator=(const String &s) {
    set(s);
    return *this;
  }

  PsramString &operator=(const char *s) {
    set(s, s ? strlen(s) : 0);
    return *this;
  }

  const char *c_str() const { return data_ ? data_ : ""; }
  size_t length() const { return len_; }
  size_t capacity() const { return cap_; }
  bool isEmpty() const { return len_ == 0; }

  bool equals(const String &s) const {
    return len_ == s.length() &&
           (len_ == 0 || memcmp(c_str(), s.c_str(), len_) == 0);
  }

  bool operator!=(const String &s) const { return !equals(s); }
  bool operator==(const String &s) const { return equals(s); }

  String toString() const { return data_ ? String(data_) : String(""); }
  operator String() const { return toString(); }

private:
  char *data_ = nullptr;
  size_t len_ = 0;
  size_t cap_ = 0;
  bool lastAssignOk_ = true;
};
