#pragma once
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include <Arduino.h>

static inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static inline float smooth01(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

// H41: Zero-allocation UTF-8-safe text truncation into fixed buffer.
static inline void fitTextBuf(const char *in, int maxPx, char *out,
                              size_t outSize) {
  if (!out || outSize == 0)
    return;
  if (!in || !in[0]) {
    out[0] = '\0';
    return;
  }
  size_t len = strlen(in);
  int maxChars = maxPx / 6;
  if (maxChars < 1)
    maxChars = 1;
  if ((int)len <= maxChars && len + 1 <= outSize) {
    memcpy(out, in, len + 1);
    return;
  }
  int keep = maxChars - 2;
  if (keep < 1)
    keep = 1;
  if ((size_t)keep + 3 > outSize)
    keep = (outSize > 3) ? (int)(outSize - 3) : 0;
  while (keep > 0 && (((uint8_t)in[keep] & 0xC0) == 0x80)) {
    keep--;
  }
  if (keep > 0)
    memcpy(out, in, (size_t)keep);
  if ((size_t)keep + 2 < outSize) {
    out[keep] = '.';
    out[keep + 1] = '.';
    out[keep + 2] = '\0';
  } else {
    out[keep] = '\0';
  }
}

// Trims a string with ".." so it never runs off the 128px panel.
static String fitText(const String &in, int maxPx) {
  char buf[64];
  fitTextBuf(in.c_str(), maxPx, buf, sizeof(buf));
  return String(buf);
}

static inline void printCenteredBuf(const char *s, int y, int shiftX = 0) {
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(s, 0, 0, &x1, &y1, &tw, &th);
  display.setCursor((SCREEN_WIDTH - (int)tw) / 2 + shiftX, y);
  display.print(s);
}

static void printCentered(const String &s, int y, int shiftX = 0) {
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(s, 0, 0, &x1, &y1, &tw, &th);
  display.setCursor((SCREEN_WIDTH - (int)tw) / 2 + shiftX, y);
  display.print(s);
}
