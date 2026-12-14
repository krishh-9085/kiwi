#pragma once
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <stdlib.h>
#include <string.h>

/**
 * Allocates raw bytes in external 2MB PSRAM when available, falling back
 * cleanly to internal heap so non-PSRAM targets remain safe.
 */
inline void *kiwiPsramAlloc(size_t bytes) {
  if (bytes == 0)
    return nullptr;
  if (psramFound()) {
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
      return p;
  }
  return malloc(bytes);
}

inline void *kiwiPsramCalloc(size_t count, size_t size) {
  if (count == 0 || size == 0)
    return nullptr;
  if (psramFound()) {
    void *p =
        heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
      return p;
  }
  return calloc(count, size);
}

inline void kiwiPsramFree(void *ptr) {
  if (ptr)
    heap_caps_free(ptr);
}

/**
 * Lightweight PSRAM-backed string buffer so long conversation turns and caches
 * consume zero internal SRAM while resting in memory.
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

  void set(const char *s, size_t n) {
    if (!s || n == 0) {
      if (data_) {
        data_[0] = '\0';
      }
      len_ = 0;
      return;
    }
    // Reuse existing buffer when capacity fits, handling self-overlap safely
    if (data_ && n + 1 <= cap_) {
      if (s != data_) {
        memmove(data_, s, n);
      }
      data_[n] = '\0';
      len_ = n;
      return;
    }
    char *buf = (char *)kiwiPsramAlloc(n + 1);
    if (!buf) {
      clear();
      return;
    }
    memcpy(buf, s, n);
    buf[n] = '\0';
    kiwiPsramFree(data_);
    data_ = buf;
    len_ = n;
    cap_ = n + 1;
  }

  void set(const String &s) { set(s.c_str(), s.length()); }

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
};
