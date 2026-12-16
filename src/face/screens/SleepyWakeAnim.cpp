#include "face/screens/SleepyWakeAnim.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "core/CoreTypes.h"
#include "face/core/FaceDisplay.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkins.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include <freertos/FreeRTOS.h>
#include <math.h>

static portMUX_TYPE s_sleepyMux = portMUX_INITIALIZER_UNLOCKED;
static bool s_sleepyWakeActive = false;
static uint32_t s_sleepyWakeStartAt = 0;

static bool s_sleepyFallAsleepActive = false;
static uint32_t s_sleepyFallAsleepStartAt = 0;
static bool s_dimmedThisTransition = false;

static const float PI_F = 3.1415927f;

// ---------------------------------------------------------------------------
// Sleepy Wake Animation (Waking up smoothly from Sleep Mode)
// ---------------------------------------------------------------------------

void sleepyWakeStart() {
  // Clear EMOTION_SLEEPING before activating wake animation so RGB LED
  // leaves night ember state cleanly across the 7.2s wake sequence.
  if (currentEmotion.load() == EMOTION_SLEEPING) {
    setEmotion(EMOTION_IDLE);
  }
  uint32_t now = millis();
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyFallAsleepActive = false;
  s_dimmedThisTransition = false;
  s_sleepyWakeActive = true;
  s_sleepyWakeStartAt = now;
  portEXIT_CRITICAL(&s_sleepyMux);
  soundPetSleepy();
}

bool sleepyWakeIsActive() {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyWakeActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  return active;
}

void sleepyWakeCancel() {
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyWakeActive = false;
  portEXIT_CRITICAL(&s_sleepyMux);
}

void sleepyWakeDraw(Adafruit_SSD1306 &d, uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyWakeActive;
  uint32_t startAt = s_sleepyWakeStartAt;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (!oledOK || !active || !displayPowerState.load())
    return;

  uint32_t t = now - startAt;

  // Timeline:
  // 0 .. 300 ms: Asleep stirring (o = 0.0, h = 3, w = 30)
  // 300 .. 1600 ms: Slowly opening eyes to half-open (0.0 -> 0.45, easeInOutCubic)
  // 1600 .. 2200 ms: Drowsy squint / flutter against the light (0.45 -> 0.32 -> 0.45)
  // 2200 .. 6000 ms: Settled in adorable sleepy face (o = 0.45, h = 14, lazy gaze, heavy lids)
  // 6000 .. 7200 ms: Smooth transition stretching into normal awake idle (0.45 -> 1.0)
  // >= 7200 ms: Done! Hand off to EMOTION_IDLE.

  if (t >= 7200UL) {
    sleepyWakeCancel();
    setEmotion(EMOTION_IDLE);
    return;
  }

  float o = 0.0f;
  float lidInF = 0.0f;
  float lidOutF = 0.0f;
  float mouthWF = 0.0f;
  float gazeX = 0.0f;
  float gazeY = 0.0f;
#if OLED_DRIVER_SH1106
  const float wakeBaseW = 40.0f;
  const float wakeBaseH = 36.0f;
  const int wakeCxL = 32;
  const int wakeCxR = 97;
  const int wakeCy = 27;
  const int sleepW = 35;
  const int sleepCxL = 33;
  const int sleepCxR = 95;
  const int sleepCy = 30;
#else
  const float wakeBaseW = 34.0f;
  const float wakeBaseH = 32.0f;
  const int wakeCxL = 34;
  const int wakeCxR = 94;
  const int wakeCy = 29;
  const int sleepW = 30;
  const int sleepCxL = 36;
  const int sleepCxR = 92;
  const int sleepCy = 32;
#endif
  int cy = sleepCy;
  int w = (int)wakeBaseW;
  int cxL = wakeCxL;
  int cxR = wakeCxR;

  if (t < 300UL) {
    o = 0.0f;
    cy = sleepCy;
    w = sleepW;
    cxL = sleepCxL;
    cxR = sleepCxR;
  } else if (t < 1600UL) {
    float prog = (float)(t - 300UL) / 1300.0f;
    float k = easeInOutCubic(prog);
    o = 0.45f * k;
    w = sleepW + (int)lroundf((wakeBaseW - (float)sleepW) * k);
    cy = sleepCy - (int)lroundf(((float)sleepCy - (float)(wakeCy + 1)) * k);
    cxL = sleepCxL + (int)lroundf((float)(wakeCxL - sleepCxL) * k);
    cxR = sleepCxR + (int)lroundf((float)(wakeCxR - sleepCxR) * k);
    lidInF = 4.0f * k;
    lidOutF = 6.0f * k;
    mouthWF = 14.0f * k;
  } else if (t < 2200UL) {
    float prog = (float)(t - 1600UL) / 600.0f;
    float squint = sinf(prog * PI_F);
    o = 0.45f - 0.13f * squint;
    w = (int)wakeBaseW;
    cy = wakeCy + 1;
    lidInF = 4.0f + 3.0f * squint;
    lidOutF = 6.0f + 3.0f * squint;
    mouthWF = 14.0f;
  } else if (t < 6000UL) {
    o = 0.45f;
    w = (int)wakeBaseW;
    cy = wakeCy + 1;
    lidInF = 4.0f;
    lidOutF = 5.0f;
    mouthWF = 14.0f;

    gazeX = sinf((float)(t - 2200UL) / 800.0f) * 2.5f;
    gazeY = 1.5f + cosf((float)(t - 2200UL) / 1000.0f) * 1.0f;

    if (t >= 3800UL && t < 4400UL) {
      float bp = sinf((float)(t - 3800UL) / 600.0f * PI_F);
      o -= 0.35f * bp;
    }
  } else {
    float prog = (float)(t - 6000UL) / 1200.0f;
    float k = easeInOutCubic(prog);
    o = 0.45f + 0.55f * k;
    w = (int)wakeBaseW;
    cy = (wakeCy + 1) - (int)lroundf(1.0f * k);
    lidInF = 4.0f * (1.0f - k);
    lidOutF = 5.0f * (1.0f - k);
    mouthWF = 14.0f + 6.0f * k;
  }

  const int baseR = 6;

  // Scaled height:
  int h = (int)lroundf(wakeBaseH * o);
  if (h < 3)
    h = 3;

  int r = baseR;
  if (r * 2 > h)
    r = h / 2;
  if (r < 1)
    r = 1;

  int lidIn = (int)lroundf(lidInF);
  int lidOut = (int)lroundf(lidOutF);

  d.clearDisplay();

  // Draw eyes with active skin
  int gx = (int)lroundf(gazeX);
  int gy = (int)lroundf(gazeY);
  drawEye(cxL + gx, cy + gy, w, h, r, lidIn, lidOut, 0, true, false);
  drawEye(cxR + gx, cy + gy, w, h, r, lidIn, lidOut, 0, false, false);

  // Draw cute sleepy mouth line
  if (showMouth && mouthWF >= 4.0f) {
    int mw = (int)lroundf(mouthWF);
    d.drawFastHLine(64 - mw / 2, 53, mw, SSD1306_WHITE);
  }

  presentDisplay();
}

// ---------------------------------------------------------------------------
// Sleepy Fall Asleep Animation (Smooth transition from Normal to Sleep Mode)
// ---------------------------------------------------------------------------

void sleepyFallAsleepStart() {
  uint32_t now = millis();
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyWakeActive = false;
  s_sleepyFallAsleepActive = true;
  s_sleepyFallAsleepStartAt = now;
  s_dimmedThisTransition = false;
  portEXIT_CRITICAL(&s_sleepyMux);
  soundPetSleepy();
}

bool sleepyFallAsleepIsActive() {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyFallAsleepActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  return active;
}

void sleepyFallAsleepCancel() {
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyFallAsleepActive = false;
  s_dimmedThisTransition = false;
  portEXIT_CRITICAL(&s_sleepyMux);
}

void sleepyFallAsleepDraw(Adafruit_SSD1306 &d, uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyFallAsleepActive;
  uint32_t startAt = s_sleepyFallAsleepStartAt;
  bool dimmedAlready = s_dimmedThisTransition;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (!oledOK || !active)
    return;

  uint32_t t = now - startAt;

  // Timeline:
  // 0 .. 1400 ms: Drowsiness sets in (o = 1.0 -> 0.48, heavy lids droop, mouth relaxes)
  // 1400 .. 2400 ms: Sleepy nod-off (head dips down, eyes drop nearly closed: 0.48 -> 0.12)
  // 2400 .. 3400 ms: Lazy drowsy recovery & sway (gaze drifts, eyelids flutter at half-mast)
  // 3400 .. 4800 ms: Final surrender into sleep (eyes gently glide shut: 0.44 -> 0.0, bars morph)
  // 4800 .. 5800 ms: Settled in deep sleep (breathing rise, first baby Z glyph, display dims)
  // >= 5800 ms: Seamless handoff to EMOTION_SLEEPING (drawSleepingFace).

  if (t >= 5800UL) {
    sleepyFallAsleepCancel();
    setEmotion(EMOTION_SLEEPING);
    updateDisplayBrightnessMode();
    return;
  }
  if (t >= 5000UL && !dimmedAlready) {
    portENTER_CRITICAL(&s_sleepyMux);
    s_dimmedThisTransition = true;
    portEXIT_CRITICAL(&s_sleepyMux);
    updateDisplayBrightnessMode();
  }
  if (!displayPowerState.load())
    return;

  float o = 1.0f;
  float lidInF = 0.0f;
  float lidOutF = 0.0f;
  float mouthWF = 20.0f;
  float gazeX = 0.0f;
  float gazeY = 0.0f;
  int cy = 29;
  int w = 34;
#if OLED_DRIVER_SH1106
  const float baseW = 40.0f;
  const float baseH = 36.0f;
  const int wakeCxL = 32;
  const int wakeCxR = 97;
  const int wakeCy = 27;
  const int sleepW = 35;
  const int sleepCxL = 33;
  const int sleepCxR = 95;
  const int sleepCy = 30;
#else
  const float baseW = 34.0f;
  const float baseH = 32.0f;
  const int wakeCxL = 34;
  const int wakeCxR = 94;
  const int wakeCy = 29;
  const int sleepW = 30;
  const int sleepCxL = 36;
  const int sleepCxR = 92;
  const int sleepCy = 32;
#endif
  int cxL = wakeCxL;
  int cxR = wakeCxR;

  if (t < 1400UL) {
    float prog = (float)t / 1400.0f;
    float k = easeInOutCubic(prog);
    o = 1.0f - 0.52f * k;
    w = (int)baseW;
    cy = wakeCy + (int)lroundf(1.0f * k);
    lidInF = 4.0f * k;
    lidOutF = 5.5f * k;
    mouthWF = 20.0f - 6.0f * k;
    gazeY = 1.0f * k;
  } else if (t < 3400UL) {
    if (t < 2400UL) {
      float np = (float)(t - 1400UL) / 1000.0f;
      float nod = sinf(np * PI_F);
      o = 0.48f - 0.36f * nod;
      gazeY = 1.0f + 2.0f * nod;
      cy = wakeCy + 1 + (int)lroundf(1.5f * nod);
      lidInF = 4.0f + 2.0f * nod;
      lidOutF = 5.5f + 1.5f * nod;
      mouthWF = 14.0f - 3.0f * nod;
    } else {
      float sp = (float)(t - 2400UL) / 1000.0f;
      float sway = sinf(sp * PI_F);
      o = 0.48f - 0.06f * sway;
      gazeX = sinf(sp * PI_F * 2.0f) * 1.8f;
      gazeY = 1.2f + 0.4f * sway;
      cy = wakeCy + 1;
      lidInF = 4.0f + 0.5f * sway;
      lidOutF = 5.5f;
      mouthWF = 13.0f;
    }
    w = (int)baseW;
  } else if (t < 4800UL) {
    float prog = (float)(t - 3400UL) / 1400.0f;
    float k = easeInOutCubic(prog);
    o = 0.44f * (1.0f - k);
    w = (int)baseW - (int)lroundf((baseW - (float)sleepW) * k);
    cy = (wakeCy + 1) + (int)lroundf((float)(sleepCy - (wakeCy + 1)) * k);
    cxL = wakeCxL + (int)lroundf((float)(sleepCxL - wakeCxL) * k);
    cxR = wakeCxR + (int)lroundf((float)(sleepCxR - wakeCxR) * k);
    lidInF = 4.0f * (1.0f - k);
    lidOutF = 5.5f * (1.0f - k);
    mouthWF = 12.0f * (1.0f - k);
    gazeX = 0.0f;
    gazeY = 0.0f;
  } else {
    o = 0.0f;
    w = sleepW;
    cy = sleepCy;
    cxL = sleepCxL;
    cxR = sleepCxR;
    lidInF = 0.0f;
    lidOutF = 0.0f;
    mouthWF = 0.0f;
    gazeX = 0.0f;
    gazeY = 0.0f;

    float bp = (float)(t - 4800UL) / 1000.0f;
    int by = (int)lroundf(sinf(bp * PI_F) * 1.5f);
    cy += by;
  }

  const int baseR = 6;
  int h = (int)lroundf(baseH * o);
  if (h < 3)
    h = 3;

  int r = baseR;
  if (r * 2 > h)
    r = h / 2;
  if (r < 1)
    r = 1;

  int lidIn = (int)lroundf(lidInF);
  int lidOut = (int)lroundf(lidOutF);

  d.clearDisplay();

  // Draw eyes with active skin
  int gx = (int)lroundf(gazeX);
  int gy = (int)lroundf(gazeY);
  drawEye(cxL + gx, cy + gy, w, h, r, lidIn, lidOut, 0, true, false);
  drawEye(cxR + gx, cy + gy, w, h, r, lidIn, lidOut, 0, false, false);

  // Draw cute sleepy mouth line while awake/drowsy
  if (showMouth && mouthWF >= 4.0f) {
    int mw = (int)lroundf(mouthWF);
    d.drawFastHLine(64 - mw / 2, 53, mw, SSD1306_WHITE);
  }

  // First gentle baby Z rises from right eye corner in the final moments
  if (t >= 5100UL) {
    float zp = (float)(t - 5100UL) / 700.0f;
    int zx = 106 + (int)lroundf(zp * 5.0f);
    int zy = 24 - (int)lroundf(zp * 8.0f);
    if (zy >= 2 && zy <= 30 && zx <= 120) {
      drawCrispZ(zx, zy, 5);
    }
  }

  presentDisplay();
}
