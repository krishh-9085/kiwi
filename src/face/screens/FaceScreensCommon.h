#pragma once
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include <Arduino.h>

static inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static inline float smooth01(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

// Trims a string with ".." so it never runs off the 128px panel.
static String fitText(const String &in, int maxPx) {
  String s = in;
  if (s.length() * 6 <= (unsigned)maxPx)
    return s;
  int maxChars = maxPx / 6 - 2;
  if (maxChars < 1)
    maxChars = 1;
  return s.substring(0, maxChars) + "..";
}

static void printCentered(const String &s, int y, int shiftX = 0) {
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(s, 0, 0, &x1, &y1, &tw, &th);
  display.setCursor((SCREEN_WIDTH - (int)tw) / 2 + shiftX, y);
  display.print(s);
}
