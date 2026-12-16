#include "face/screens/BootWakeAnim.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "core/CoreTypes.h"
#include "face/core/FaceDisplay.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkins.h"
#include <math.h>

static BootWakeState bootState = BootWakeState::Idle;
static uint32_t bootStartMs = 0;
static EyeSkin wakeSkin = SKIN_KIWI;

static inline float easeOutCubic(float t) {
  if (t <= 0.0f)
    return 0.0f;
  if (t >= 1.0f)
    return 1.0f;
  float f = 1.0f - t;
  return 1.0f - f * f * f;
}

void bootWakeStart() {
  wakeSkin = currentEyeSkin;
  bootStartMs = millis();
  bootState = BootWakeState::Running;
}

bool bootWakeTick() {
  if (bootState != BootWakeState::Running) {
    return false;
  }
  uint32_t elapsed = millis() - bootStartMs;
  if (elapsed >= 3600UL) {
    bootState = BootWakeState::Done;
    return false;
  }
  return true;
}

bool bootWakeDone() { return (bootState == BootWakeState::Done); }

void bootWakeForceDone() { bootState = BootWakeState::Done; }

void bootWakeDraw(Adafruit_SSD1306 &d) {
  if (!oledOK || bootState == BootWakeState::Idle)
    return;

  uint32_t now = millis();
  uint32_t t = now - bootStartMs;
  float o = 0.0f;

  if (t >= 3600UL) {
    bootState = BootWakeState::Done;
    o = 1.0f;
  } else if (t < 350UL) {
    // 0 to 350 ms: asleep (o = 0.0)
    o = 0.0f;
  } else if (t < 1500UL) {
    // 350 to 1500 ms: opening (0.0 -> 0.45, easeInOutCubic)
    float prog = (float)(t - 350UL) / 1150.0f;
    o = 0.45f * easeInOutCubic(prog);
  } else if (t < 1900UL) {
    // 1500 to 1900 ms: squint (0.45 -> 0.22, easeInOutCubic)
    float prog = (float)(t - 1500UL) / 400.0f;
    o = 0.45f - 0.23f * easeInOutCubic(prog);
  } else if (t < 2200UL) {
    // 1900 to 2200 ms: ease into yawn peak at 2200 ms (0.22 -> 0.06)
    float prog = (float)(t - 1900UL) / 300.0f;
    o = 0.22f - 0.16f * easeInOutCubic(prog);
  } else if (t < 2700UL) {
    // 2200 to 2700 ms: yawn out (0.06 -> 0.38, easeOutCubic)
    float prog = (float)(t - 2200UL) / 500.0f;
    o = 0.06f + 0.32f * easeOutCubic(prog);
  } else if (t < 3300UL) {
    // 2700 to 3300 ms: awake (0.38 -> 1.0, easeOutCubic)
    float prog = (float)(t - 2700UL) / 600.0f;
    o = 0.38f + 0.62f * easeOutCubic(prog);
  } else {
    // 3300 to 3600 ms: awake hold / settle into live face
    o = 1.0f;
  }

#if OLED_DRIVER_SH1106
  // Exact EMOTION_IDLE geometry after SH1106 1.3" scaling (FaceExpressions.cpp):
  // w=37.74, h=35.20, gap=32 -> cxL=32, cxR=96, cy=27, r=7
  const int cxL = 32;
  const int cxR = 96;
  const int cy = 27;
  const int baseR = 7;
  const float baseW = 37.74f;
  const float baseH = 35.20f;
#else
  const int cxL = 34;
  const int cxR = 94;
  const int cy = 29;
  const int baseR = 6;
  const float baseW = 34.0f;
  const float baseH = 32.0f;
#endif

  int w = (int)lroundf(baseW * (1.0f + 0.05f * (1.0f - o)));
  int h = (int)lroundf(baseH * o);
  if (h < 2)
    h = 2;

  // Corner radius clamped to eye bounds
  int r = baseR;
  if (r * 2 > h)
    r = h / 2;

  d.clearDisplay();

  // Draw strictly with wakeSkin captured at animation start without mutating global currentEyeSkin.
  // EMOTION_IDLE has glint = 0 so passing false matches the first live frame pixel-for-pixel.
  drawEyeWithSkin(wakeSkin, EMOTION_IDLE, PET_LOVE, cxL, cy, w, h, r, 0, 0, 0,
                  true, false);
  drawEyeWithSkin(wakeSkin, EMOTION_IDLE, PET_LOVE, cxR, cy, w, h, r, 0, 0, 0,
                  false, false);

  // Smooth mouth progression: cute wake-up yawn (1900..2700ms) -> smile grows in
  // cleanly (2700..3450ms) to match EMOTION_IDLE (20x2, curve 0.40 at (64, 50)).
  if (showMouth) {
    if (t >= 1900UL && t < 2700UL) {
      float yp = (t < 2200UL)
                     ? easeInOutCubic((float)(t - 1900UL) / 300.0f)
                     : (1.0f - easeOutCubic((float)(t - 2200UL) / 500.0f));
      int mw = 4 + (int)lroundf(6.0f * yp);
      int mh = 2 + (int)lroundf(6.0f * yp);
      drawBootMouth(64, 50, mw, mh, 0.0f);
    } else if (t >= 2700UL) {
      float mp = easeOutCubic((float)(t - 2700UL) / 750.0f);
      int mw = 4 + (int)lroundf(16.0f * mp);
      float mCurve = 0.40f * mp;
      drawBootMouth(64, 50, mw, 2, mCurve);
    }
  }
}

void bootAnimPump() {
  if (bootCompleted || !oledOK || bootWakeDone())
    return;

  if (!bootWakeTick())
    return;

  static uint32_t lastDrawAt = 0;
  uint32_t now = millis();
  if (now - lastDrawAt >= 25) {
    DisplayLockGuard lock(20);
    if (!lock.locked())
      return;
    lastDrawAt = now;
    bootWakeDraw(display);
    presentDisplay(true);
#if BOOT_TIMING_LOG
    static bool firstWakeLogged = false;
    if (!firstWakeLogged) {
      firstWakeLogged = true;
      Serial.printf("[BOOT_T] first_wake_frame t=%lu ms\n",
                    (unsigned long)(millis() - bootSetupEnterAt));
    }
#endif
  }
}
