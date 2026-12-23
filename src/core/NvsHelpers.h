#pragma once
#include <Arduino.h>
#include <ctype.h>
#include <esp_rom_crc.h>
#include <math.h>
#include <nvs.h>
#include <stdlib.h>
#include <string.h>

inline uint32_t crcFeedStr(uint32_t crc, const String &s) {
  uint32_t len = (uint32_t)s.length();
  crc = esp_rom_crc32_le(crc, (const uint8_t *)&len, sizeof(len));
  if (len > 0)
    crc = esp_rom_crc32_le(crc, (const uint8_t *)s.c_str(), len);
  return crc;
}

inline int findTagNoCase(const String &hay, const char *needle,
                         int startPos = 0) {
  if (!needle)
    return -1;
  size_t nlen = strlen(needle);
  size_t hlen = hay.length();
  if (nlen == 0 || startPos < 0 || (size_t)startPos + nlen > hlen)
    return -1;
  const char *p = hay.c_str();
  for (size_t i = (size_t)startPos; i + nlen <= hlen; i++) {
    if (strncasecmp(p + i, needle, nlen) == 0)
      return (int)i;
  }
  return -1;
}

inline bool nvsOpenRw(const char *ns, nvs_handle_t &out) {
  return nvs_open(ns, NVS_READWRITE, &out) == ESP_OK;
}

inline void nvsSyncStr(nvs_handle_t h, const char *key, const char *val,
                       bool &ok, bool &wroteAny) {
  const char *target = val ? val : "";
  size_t targetLen = strlen(target);
  size_t curSize = 0;
  bool same = false;
  esp_err_t st = nvs_get_str(h, key, nullptr, &curSize);
  if (st == ESP_ERR_NVS_TYPE_MISMATCH) {
    Serial.printf("[NVS] WARN: type mismatch on key '%s'; overwriting as string\n", key);
  }
  if (st == ESP_OK && curSize == targetLen + 1) {
    if (curSize <= 192) {
      char buf[192];
      if (nvs_get_str(h, key, buf, &curSize) == ESP_OK &&
          strcmp(buf, target) == 0) {
        same = true;
      }
    } else {
      char *dyn = (char *)malloc(curSize);
      if (dyn) {
        if (nvs_get_str(h, key, dyn, &curSize) == ESP_OK &&
            strcmp(dyn, target) == 0) {
          same = true;
        }
        free(dyn);
      }
    }
  }
  if (!same) {
    if (nvs_set_str(h, key, target) != ESP_OK) {
      ok = false;
    } else {
      wroteAny = true;
    }
  }
}

inline void nvsSyncI32(nvs_handle_t h, const char *key, int32_t val, bool &ok,
                       bool &wroteAny) {
  int32_t cur = 0;
  esp_err_t st = nvs_get_i32(h, key, &cur);
  if (st == ESP_ERR_NVS_TYPE_MISMATCH) {
    Serial.printf("[NVS] WARN: type mismatch on key '%s'; overwriting as i32\n", key);
  }
  if (st != ESP_OK || cur != val) {
    if (nvs_set_i32(h, key, val) != ESP_OK) {
      ok = false;
    } else {
      wroteAny = true;
    }
  }
}

inline void nvsSyncU32(nvs_handle_t h, const char *key, uint32_t val, bool &ok,
                       bool &wroteAny) {
  uint32_t cur = 0;
  esp_err_t st = nvs_get_u32(h, key, &cur);
  if (st == ESP_ERR_NVS_TYPE_MISMATCH) {
    Serial.printf("[NVS] WARN: type mismatch on key '%s'; overwriting as u32\n", key);
  }
  if (st != ESP_OK || cur != val) {
    if (nvs_set_u32(h, key, val) != ESP_OK) {
      ok = false;
    } else {
      wroteAny = true;
    }
  }
}

inline void nvsSyncU8(nvs_handle_t h, const char *key, uint8_t val, bool &ok,
                      bool &wroteAny) {
  uint8_t cur = 0;
  if (nvs_get_u8(h, key, &cur) != ESP_OK || cur != val) {
    if (nvs_set_u8(h, key, val) != ESP_OK) {
      ok = false;
    } else {
      wroteAny = true;
    }
  }
}

// Matches Arduino Preferences::putFloat / getFloat blob format
inline void nvsSyncFloat(nvs_handle_t h, const char *key, float val, bool &ok,
                         bool &wroteAny) {
  if (isnan(val)) {
    ok = false;
    return;
  }
  float cur = NAN;
  size_t sz = sizeof(cur);
  bool same = (nvs_get_blob(h, key, &cur, &sz) == ESP_OK &&
               sz == sizeof(float) && !isnan(cur) && cur == val);
  if (!same) {
    if (nvs_set_blob(h, key, &val, sizeof(float)) != ESP_OK) {
      ok = false;
    } else {
      wroteAny = true;
    }
  }
}

inline void nvsEraseIfExists(nvs_handle_t h, const char *key, bool &wroteAny) {
  esp_err_t err = nvs_erase_key(h, key);
  if (err == ESP_OK) {
    wroteAny = true;
  } else if (err != ESP_ERR_NVS_NOT_FOUND) {
    Serial.printf("[NVS] ERROR: failed to erase key '%s' (err=0x%x)\n",
                  key ? key : "?", (unsigned)err);
  }
}

/**
 * RAII NVS write transaction: open -> sync -> commit, closing automatically
 * on scope exit if not yet committed.
 */
class NvsTransaction {
public:
  explicit NvsTransaction(const char *ns) {
    lastErr_ = nvs_open(ns, NVS_READWRITE, &h_);
    open_ = (lastErr_ == ESP_OK);
    ok_ = open_;
  }

  ~NvsTransaction() {
    if (open_) {
      nvs_close(h_);
      open_ = false;
    }
  }

  NvsTransaction(const NvsTransaction &) = delete;
  NvsTransaction &operator=(const NvsTransaction &) = delete;

  bool isOpen() const { return open_; }
  bool ok() const { return ok_; }
  bool wroteAny() const { return wroteAny_; }
  esp_err_t lastError() const { return lastErr_; }
  nvs_handle_t handle() const { return h_; }

  void syncStr(const char *key, const char *val) {
    if (open_)
      nvsSyncStr(h_, key, val, ok_, wroteAny_);
  }
  void syncI32(const char *key, int32_t val) {
    if (open_)
      nvsSyncI32(h_, key, val, ok_, wroteAny_);
  }
  void syncU32(const char *key, uint32_t val) {
    if (open_)
      nvsSyncU32(h_, key, val, ok_, wroteAny_);
  }
  void syncU8(const char *key, uint8_t val) {
    if (open_)
      nvsSyncU8(h_, key, val, ok_, wroteAny_);
  }
  void syncFloat(const char *key, float val) {
    if (open_)
      nvsSyncFloat(h_, key, val, ok_, wroteAny_);
  }
  void eraseIfExists(const char *key) {
    if (open_)
      nvsEraseIfExists(h_, key, wroteAny_);
  }

  bool commit() {
    if (!open_)
      return false;
    if (wroteAny_ && ok_) {
      lastErr_ = nvs_commit(h_);
      if (lastErr_ != ESP_OK) {
        ok_ = false;
      }
    }
    nvs_close(h_);
    open_ = false;
    return ok_;
  }

private:
  nvs_handle_t h_ = 0;
  bool open_ = false;
  bool ok_ = false;
  bool wroteAny_ = false;
  esp_err_t lastErr_ = ESP_FAIL;
};
