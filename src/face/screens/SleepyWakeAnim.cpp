#include "face/screens/SleepyWakeAnim.h"
#include "behavior/state/CircadianEngine.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "core/CoreTypes.h"
#include "face/FaceEngine.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkins.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include <freertos/FreeRTOS.h>
#include <math.h>

static portMUX_TYPE s_sleepyMux = portMUX_INITIALIZER_UNLOCKED;

static bool s_sleepyWakeActive = false;
static uint32_t s_sleepyWakeStartAt = 0;
static uint32_t s_wakeGen = 0;
static bool s_wakeShortMode = false;
static bool s_wakeReduced = false;
static EyeSkin s_wakeSkin = SKIN_KIWI;
static bool s_wakeShowMouth = true;
static uint32_t s_wakeLastDrawAt = 0;
static uint32_t s_wakeLastSig = 0;

static bool s_sleepyFallAsleepActive = false;
static uint32_t s_sleepyFallAsleepStartAt = 0;
static uint32_t s_fallGen = 0;
static bool s_fallReduced = false;
static bool s_dimmedThisTransition = false;
static EyeSkin s_fallSkin = SKIN_KIWI;
static bool s_fallShowMouth = true;
static uint32_t s_fallLastDrawAt = 0;
static uint32_t s_fallLastSig = 0;

static const float PI_F = 3.1415927f;
static const float HALF_PI_LOCAL = 1.5707963f;

enum SleepEase : uint8_t { SE_LINEAR = 0, SE_IN_OUT = 1, SE_OUT = 2 };

struct SleepKeyframe {
  uint32_t tMs;
  float open;
  float lidIn;
  float lidOut;
  float mouthW;
  SleepEase ease;
};

static inline float easeOutLocal(float t) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  float f = 1.0f - t;
  return 1.0f - f * f * f;
}

static float applySleepEase(float t, SleepEase e) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  if (e == SE_IN_OUT) return easeInOutCubic(t);
  if (e == SE_OUT) return easeOutLocal(t);
  return t;
}

static void evalKeyframes(const SleepKeyframe *keys, size_t count, uint32_t t,
                          float &open, float &lidIn, float &lidOut,
                          float &mouthW) {
  if (t >= keys[count - 1].tMs) {
    open = keys[count - 1].open;
    lidIn = keys[count - 1].lidIn;
    lidOut = keys[count - 1].lidOut;
    mouthW = keys[count - 1].mouthW;
    return;
  }
  for (size_t i = 0; i + 1 < count; i++) {
    if (t < keys[i + 1].tMs) {
      uint32_t span = keys[i + 1].tMs - keys[i].tMs;
      float p = (span > 0) ? (float)(t - keys[i].tMs) / (float)span : 1.0f;
      float k = applySleepEase(p, keys[i].ease);
      open = keys[i].open + (keys[i + 1].open - keys[i].open) * k;
      lidIn = keys[i].lidIn + (keys[i + 1].lidIn - keys[i].lidIn) * k;
      lidOut = keys[i].lidOut + (keys[i + 1].lidOut - keys[i].lidOut) * k;
      mouthW = keys[i].mouthW + (keys[i + 1].mouthW - keys[i].mouthW) * k;
      return;
    }
  }
}

// ---------------------------------------------------------------------------
// Keyframe Tables (Continuous, zero-jump transitions)
// ---------------------------------------------------------------------------
static const SleepKeyframe kWakeFullKeys[] = {
    {0, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
    {300, 0.00f, 0.0f, 0.0f, 6.0f, SE_IN_OUT},
    {1600, 0.45f, 4.0f, 5.0f, 14.0f, SE_IN_OUT},
    {1900, 0.32f, 6.5f, 7.5f, 14.0f, SE_IN_OUT},
    {2200, 0.45f, 4.0f, 5.0f, 14.0f, SE_LINEAR},
    {6000, 0.45f, 4.0f, 5.0f, 14.0f, SE_IN_OUT},
    {7200, 1.00f, 0.0f, 0.0f, 20.0f, SE_LINEAR},
};

static const SleepKeyframe kWakeShortKeys[] = {
    {0, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
    {200, 0.00f, 0.0f, 0.0f, 6.0f, SE_IN_OUT},
    {1300, 0.55f, 3.0f, 4.0f, 15.0f, SE_IN_OUT},
    {2500, 1.00f, 0.0f, 0.0f, 20.0f, SE_LINEAR},
};

static const SleepKeyframe kWakeReducedKeys[] = {
    {0, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
    {800, 1.00f, 0.0f, 0.0f, 20.0f, SE_OUT},
};

static const SleepKeyframe kFallKeys[] = {
    {0, 1.00f, 0.0f, 0.0f, 20.0f, SE_IN_OUT},
    {1400, 0.48f, 4.0f, 5.5f, 14.0f, SE_LINEAR},
    {2400, 0.48f, 4.0f, 5.5f, 14.0f, SE_IN_OUT},
    {3400, 0.44f, 4.0f, 5.5f, 12.0f, SE_IN_OUT},
    {4800, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
    {5800, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
};

static const SleepKeyframe kFallReducedKeys[] = {
    {0, 1.00f, 0.0f, 0.0f, 20.0f, SE_OUT},
    {800, 0.00f, 0.0f, 0.0f, 6.0f, SE_LINEAR},
};

static uint32_t getWakeTotalMs(bool shortMode, bool reduced) {
  if (reduced) return 800UL;
  return shortMode ? 2500UL : 7200UL;
}

static uint32_t getFallTotalMs(bool reduced) {
  return reduced ? 800UL : 5800UL;
}

static void getSharedGeometry(float &wakeW, float &wakeH, int &wakeCxL,
                              int &wakeCxR, int &wakeCy, float &wakeR,
                              int &sleepW, int &sleepCxL, int &sleepCxR,
                              int &sleepCy) {
  float gap, y;
#if OLED_DRIVER_SH1106
  getIdleEyeScaledGeometry(true, wakeW, wakeH, gap, y, wakeR);
#else
  getIdleEyeScaledGeometry(false, wakeW, wakeH, gap, y, wakeR);
#endif
  wakeCxL = 64 - (int)lroundf(gap);
  wakeCxR = 64 + (int)lroundf(gap);
  wakeCy = (int)lroundf(y);

  // Exact match with drawSleepingFace() in FaceSpecialEyes.cpp
  sleepW = 35;
  sleepCxL = 33;
  sleepCxR = 95;
  sleepCy = 30;
}

static int evalSleepingBreathY(uint32_t now) {
  static constexpr uint32_t kSleepCycleMs = 3800UL;
  float phase = (float)(now % kSleepCycleMs) / (float)kSleepCycleMs;
  float breath = (phase < 0.38f)
                     ? sinf((phase / 0.38f) * HALF_PI_LOCAL)
                     : cosf(((phase - 0.38f) / 0.62f) * HALF_PI_LOCAL);
  return (int)lroundf(breath * 2.0f);
}

// ---------------------------------------------------------------------------
// Sleepy Wake Animation
// ---------------------------------------------------------------------------
void sleepyWakeStart(bool shortUserWake) {
  bool alreadyActive = false;
  portENTER_CRITICAL(&s_sleepyMux);
  alreadyActive = s_sleepyWakeActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (alreadyActive)
    return;

  if (currentEmotion.load() == EMOTION_SLEEPING) {
    setEmotion(EMOTION_IDLE);
  }
  updateDisplayBrightnessMode();

  uint32_t now = millis();
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyFallAsleepActive = false;
  s_dimmedThisTransition = false;
  s_sleepyWakeActive = true;
  s_sleepyWakeStartAt = now;
  s_wakeGen++;
  s_wakeShortMode = shortUserWake || isCircadianTempWakeActive();
  s_wakeReduced = reducedMotionEnabled.load();
  s_wakeSkin = currentEyeSkin.load();
  s_wakeShowMouth = showMouth.load();
  s_wakeLastDrawAt = 0;
  s_wakeLastSig = 0;
  bool shortM = s_wakeShortMode;
  bool redM = s_wakeReduced;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (redM) {
    scheduleSoundAt(now + 250UL, soundWakeBell, "wake_bell", 2);
  } else if (shortM) {
    if (yawnSound) {
      scheduleSoundAt(now + 200UL, soundYawn, "wake_yawn", 2);
    }
    scheduleSoundAt(now + 1850UL, soundWakeBell, "wake_bell", 2);
  } else {
    if (yawnSound) {
      scheduleSoundAt(now + 300UL, soundYawn, "wake_yawn", 2);
    }
    scheduleSoundAt(now + 6500UL, soundWakeBell, "wake_bell", 2);
  }
}

bool sleepyWakeIsActive() {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyWakeActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  return active;
}

void sleepyWakeCancel() {
  bool wasActive = false;
  portENTER_CRITICAL(&s_sleepyMux);
  wasActive = s_sleepyWakeActive;
  s_sleepyWakeActive = false;
  s_wakeGen++;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (wasActive) {
    cancelScheduledSounds();
    rgbLedClearOverride();
    updateDisplayBrightnessMode();
  }
}

bool sleepyWakeTick(uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyWakeActive;
  uint32_t startAt = s_sleepyWakeStartAt;
  uint32_t gen = s_wakeGen;
  bool shortM = s_wakeShortMode;
  bool redM = s_wakeReduced;
  portEXIT_CRITICAL(&s_sleepyMux);

  if (!active)
    return false;

  if (touchT.state) {
    sleepyWakeCancel();
    return false;
  }

  uint32_t totalMs = getWakeTotalMs(shortM, redM);
  if ((uint32_t)(now - startAt) >= totalMs) {
    bool finished = false;
    portENTER_CRITICAL(&s_sleepyMux);
    if (s_sleepyWakeActive && s_wakeGen == gen) {
      s_sleepyWakeActive = false;
      finished = true;
    }
    portEXIT_CRITICAL(&s_sleepyMux);
    if (finished) {
      rgbLedClearOverride();
      setEmotion(EMOTION_IDLE);
      updateDisplayBrightnessMode();
    }
    return false;
  }
  return true;
}

void sleepyWakeDraw(Adafruit_SSD1306 &d, uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyWakeActive;
  uint32_t startAt = s_sleepyWakeStartAt;
  bool shortM = s_wakeShortMode;
  bool redM = s_wakeReduced;
  EyeSkin skin = s_wakeSkin;
  bool showM = s_wakeShowMouth;
  uint32_t lastDraw = s_wakeLastDrawAt;
  uint32_t lastSig = s_wakeLastSig;
  portEXIT_CRITICAL(&s_sleepyMux);

  if (!active || !oledOK || !displayPowerState.load())
    return;

  if (lastDraw != 0 && (uint32_t)(now - lastDraw) < 33UL)
    return;

  uint32_t t = now - startAt;
  uint32_t totalMs = getWakeTotalMs(shortM, redM);
  if (t > totalMs) t = totalMs;

  float o = 0.0f, lidInF = 0.0f, lidOutF = 0.0f, mouthWF = 6.0f;
  if (redM) {
    evalKeyframes(kWakeReducedKeys, sizeof(kWakeReducedKeys) / sizeof(kWakeReducedKeys[0]),
                  t, o, lidInF, lidOutF, mouthWF);
  } else if (shortM) {
    evalKeyframes(kWakeShortKeys, sizeof(kWakeShortKeys) / sizeof(kWakeShortKeys[0]),
                  t, o, lidInF, lidOutF, mouthWF);
  } else {
    evalKeyframes(kWakeFullKeys, sizeof(kWakeFullKeys) / sizeof(kWakeFullKeys[0]),
                  t, o, lidInF, lidOutF, mouthWF);
  }

  // Smooth blink + continuous zero-jump gaze in full wake settled phase (2200..6000ms)
  float gazeX = 0.0f, gazeY = 0.0f;
  if (!redM && !shortM && t >= 2200UL && t < 6000UL) {
    float span = 3800.0f;
    float p = (float)(t - 2200UL) / span;
    float env = sinf(p * PI_F); // 0 at 2200, 1 mid, 0 at 6000 -> zero jump!
    gazeX = sinf(p * PI_F * 2.0f) * 2.5f * env;
    gazeY = 2.0f * env;
    if (t >= 3800UL && t < 4400UL) {
      o -= 0.35f * sinf((float)(t - 3800UL) / 600.0f * PI_F);
      if (o < 0.05f) o = 0.05f;
    }
  }

  // Gradual RGB LED ramp from warm night ember -> normal cyan
  if (rgbLedIsEnabled()) {
    float k = (float)t / (float)totalMs;
    uint8_t rCol = (uint8_t)(180.0f * (1.0f - k) + 50.0f * k);
    uint8_t gCol = (uint8_t)(80.0f * (1.0f - k) + 185.0f * k);
    uint8_t bCol = (uint8_t)(25.0f * (1.0f - k) + 235.0f * k);
    rgbLedShow(rCol, gCol, bCol);
  }

  float wakeW, wakeH, wakeR;
  int wakeCxL, wakeCxR, wakeCy, sleepW, sleepCxL, sleepCxR, sleepCy;
  getSharedGeometry(wakeW, wakeH, wakeCxL, wakeCxR, wakeCy, wakeR, sleepW,
                    sleepCxL, sleepCxR, sleepCy);

  float geomBlend = (o >= 0.45f) ? 1.0f : (o / 0.45f);
  int w = sleepW + (int)lroundf((wakeW - (float)sleepW) * geomBlend);
  int cxL = sleepCxL + (int)lroundf((float)(wakeCxL - sleepCxL) * geomBlend);
  int cxR = sleepCxR + (int)lroundf((float)(wakeCxR - sleepCxR) * geomBlend);
  int cy = sleepCy + (int)lroundf((float)(wakeCy - sleepCy) * geomBlend);
  int h = (int)lroundf(wakeH * o);
  if (h < 3) h = 3;
  int r = (int)lroundf(wakeR);
  if (r * 2 > h) r = h / 2;
  if (r < 1) r = 1;

  int lidIn = (int)lroundf(lidInF);
  int lidOut = (int)lroundf(lidOutF);
  int gx = (int)lroundf(gazeX);
  int gy = (int)lroundf(gazeY);
  int mw = (int)lroundf(mouthWF);
  int my = 49 + (int)lroundf(geomBlend * 1.0f); // 49 (sleep) -> 50 (idle)

  uint32_t sig = ((uint32_t)w << 24) ^ ((uint32_t)h << 16) ^
                 ((uint32_t)(gx + 8) << 12) ^ ((uint32_t)(gy + 8) << 8) ^
                 ((uint32_t)lidIn << 4) ^ (uint32_t)mw;
  if (sig == lastSig && t < totalMs)
    return;

  d.clearDisplay();
  drawEyeWithSkin(skin, EMOTION_IDLE, PET_LOVE, cxL + gx, cy + gy, w, h, r,
                  lidIn, lidOut, 0, true, false);
  drawEyeWithSkin(skin, EMOTION_IDLE, PET_LOVE, cxR + gx, cy + gy, w, h, r,
                  lidIn, lidOut, 0, false, false);
  if (showM && mw >= 4) {
    d.drawFastHLine(64 - mw / 2, my, mw, SSD1306_WHITE);
  }
  presentDisplay(false);

  portENTER_CRITICAL(&s_sleepyMux);
  s_wakeLastDrawAt = millis();
  s_wakeLastSig = sig;
  portEXIT_CRITICAL(&s_sleepyMux);
}

// ---------------------------------------------------------------------------
// Sleepy Fall Asleep Animation
// ---------------------------------------------------------------------------
void sleepyFallAsleepStart() {
  bool alreadyActive = false;
  portENTER_CRITICAL(&s_sleepyMux);
  alreadyActive = s_sleepyFallAsleepActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (alreadyActive)
    return;

  uint32_t now = millis();
  portENTER_CRITICAL(&s_sleepyMux);
  s_sleepyWakeActive = false;
  s_sleepyFallAsleepActive = true;
  s_sleepyFallAsleepStartAt = now;
  s_fallGen++;
  s_fallReduced = reducedMotionEnabled.load();
  s_dimmedThisTransition = false;
  s_fallSkin = currentEyeSkin.load();
  s_fallShowMouth = showMouth.load();
  s_fallLastDrawAt = 0;
  s_fallLastSig = 0;
  portEXIT_CRITICAL(&s_sleepyMux);
}

bool sleepyFallAsleepIsActive() {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyFallAsleepActive;
  portEXIT_CRITICAL(&s_sleepyMux);
  return active;
}

void sleepyFallAsleepCancel() {
  bool wasActive = false;
  portENTER_CRITICAL(&s_sleepyMux);
  wasActive = s_sleepyFallAsleepActive;
  s_sleepyFallAsleepActive = false;
  s_dimmedThisTransition = false;
  s_fallGen++;
  portEXIT_CRITICAL(&s_sleepyMux);
  if (wasActive) {
    cancelScheduledSounds();
    rgbLedClearOverride();
    updateDisplayBrightnessMode();
  }
}

bool sleepyFallAsleepTick(uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyFallAsleepActive;
  uint32_t startAt = s_sleepyFallAsleepStartAt;
  uint32_t gen = s_fallGen;
  bool redM = s_fallReduced;
  bool dimmed = s_dimmedThisTransition;
  portEXIT_CRITICAL(&s_sleepyMux);

  if (!active)
    return false;

  uint32_t t = now - startAt;
  uint32_t dimAt = redM ? 400UL : 5000UL;
  if (t >= dimAt && !dimmed) {
    portENTER_CRITICAL(&s_sleepyMux);
    if (s_sleepyFallAsleepActive && s_fallGen == gen) {
      s_dimmedThisTransition = true;
    }
    portEXIT_CRITICAL(&s_sleepyMux);
    updateDisplayBrightnessMode();
  }

  uint32_t totalMs = getFallTotalMs(redM);
  if (t >= totalMs) {
    bool finished = false;
    portENTER_CRITICAL(&s_sleepyMux);
    if (s_sleepyFallAsleepActive && s_fallGen == gen) {
      s_sleepyFallAsleepActive = false;
      finished = true;
    }
    portEXIT_CRITICAL(&s_sleepyMux);
    if (finished) {
      rgbLedClearOverride();
      setEmotion(EMOTION_SLEEPING);
      updateDisplayBrightnessMode();
    }
    return false;
  }
  return true;
}

void sleepyFallAsleepDraw(Adafruit_SSD1306 &d, uint32_t now) {
  portENTER_CRITICAL(&s_sleepyMux);
  bool active = s_sleepyFallAsleepActive;
  uint32_t startAt = s_sleepyFallAsleepStartAt;
  bool redM = s_fallReduced;
  EyeSkin skin = s_fallSkin;
  bool showM = s_fallShowMouth;
  uint32_t lastDraw = s_fallLastDrawAt;
  uint32_t lastSig = s_fallLastSig;
  portEXIT_CRITICAL(&s_sleepyMux);

  if (!active || !oledOK || !displayPowerState.load())
    return;

  if (lastDraw != 0 && (uint32_t)(now - lastDraw) < 33UL)
    return;

  uint32_t t = now - startAt;
  uint32_t totalMs = getFallTotalMs(redM);
  if (t > totalMs) t = totalMs;

  float o = 1.0f, lidInF = 0.0f, lidOutF = 0.0f, mouthWF = 20.0f;
  if (redM) {
    evalKeyframes(kFallReducedKeys, sizeof(kFallReducedKeys) / sizeof(kFallReducedKeys[0]),
                  t, o, lidInF, lidOutF, mouthWF);
  } else {
    evalKeyframes(kFallKeys, sizeof(kFallKeys) / sizeof(kFallKeys[0]),
                  t, o, lidInF, lidOutF, mouthWF);
  }

  // Smooth nod-off (1400..2400ms) & sway (2400..3400ms) with zero jumps at boundaries
  float gazeX = 0.0f, gazeY = 0.0f;
  if (!redM) {
    if (t >= 1400UL && t < 2400UL) {
      float nod = sinf((float)(t - 1400UL) / 1000.0f * PI_F);
      o -= 0.36f * nod;
      gazeY = 2.0f * nod;
      lidInF += 2.0f * nod;
      lidOutF += 1.5f * nod;
      mouthWF -= 2.0f * nod;
    } else if (t >= 2400UL && t < 3400UL) {
      float sp = (float)(t - 2400UL) / 1000.0f;
      float sway = sinf(sp * PI_F);
      gazeX = sinf(sp * PI_F * 2.0f) * 1.8f;
      gazeY = 0.8f * sway; // 0 at 2400 and 0 at 3400!
      lidInF += 0.5f * sway;
    }
  }

  // Gradual RGB LED fade from cyan -> warm night ember
  if (rgbLedIsEnabled()) {
    float k = (float)t / (float)totalMs;
    uint8_t rCol = (uint8_t)(50.0f * (1.0f - k) + 140.0f * k);
    uint8_t gCol = (uint8_t)(185.0f * (1.0f - k) + 55.0f * k);
    uint8_t bCol = (uint8_t)(235.0f * (1.0f - k) + 20.0f * k);
    rgbLedShow(rCol, gCol, bCol);
  }

  float wakeW, wakeH, wakeR;
  int wakeCxL, wakeCxR, wakeCy, sleepW, sleepCxL, sleepCxR, sleepCy;
  getSharedGeometry(wakeW, wakeH, wakeCxL, wakeCxR, wakeCy, wakeR, sleepW,
                    sleepCxL, sleepCxR, sleepCy);

  float geomBlend = (o >= 0.44f) ? 1.0f : (o / 0.44f);
  int w = sleepW + (int)lroundf((wakeW - (float)sleepW) * geomBlend);
  int cxL = sleepCxL + (int)lroundf((float)(wakeCxL - sleepCxL) * geomBlend);
  int cxR = sleepCxR + (int)lroundf((float)(wakeCxR - sleepCxR) * geomBlend);
  int cy = sleepCy + (int)lroundf((float)(wakeCy - sleepCy) * geomBlend);

  // Sync breathing phase with drawSleepingFace() during final settle (t >= 4800ms)
  if (!redM && t >= 4800UL) {
    cy += evalSleepingBreathY(now);
  }

  int h = (int)lroundf(wakeH * o);
  if (h < 3) h = 3;
  int r = (int)lroundf(wakeR);
  if (r * 2 > h) r = h / 2;
  if (r < 1) r = 1;

  int lidIn = (int)lroundf(lidInF);
  int lidOut = (int)lroundf(lidOutF);
  int gx = (int)lroundf(gazeX);
  int gy = (int)lroundf(gazeY);
  int mw = (int)lroundf(mouthWF);
  int my = 49 + (int)lroundf(geomBlend * 1.0f);

  uint8_t zSize = 0;
  int zx = 0, zy = 0;
  if (!redM && t >= 5100UL) {
    float zp = (float)(t - 5100UL) / 700.0f;
    zSize = (uint8_t)(2 + (int)lroundf(3.0f * zp)); // smooth scale-in 2 -> 5
    zx = 106 + (int)lroundf(zp * 5.0f);
    zy = 24 - (int)lroundf(zp * 8.0f);
  }

  uint32_t sig = ((uint32_t)w << 24) ^ ((uint32_t)h << 16) ^
                 ((uint32_t)(gx + 8) << 12) ^ ((uint32_t)cy << 6) ^
                 ((uint32_t)mw << 2) ^ (uint32_t)zSize ^ ((uint32_t)zy << 20);
  if (sig == lastSig && t < totalMs)
    return;

  d.clearDisplay();
  drawEyeWithSkin(skin, EMOTION_IDLE, PET_LOVE, cxL + gx, cy + gy, w, h, r,
                  lidIn, lidOut, 0, true, false);
  drawEyeWithSkin(skin, EMOTION_IDLE, PET_LOVE, cxR + gx, cy + gy, w, h, r,
                  lidIn, lidOut, 0, false, false);
  if (showM && mw >= 4) {
    d.drawFastHLine(64 - mw / 2, my, mw, SSD1306_WHITE);
  }
  if (zSize >= 2 && zy >= 2 && zy <= 30 && zx <= 120) {
    drawCrispZ(zx, zy, zSize);
  }
  presentDisplay(false);

  portENTER_CRITICAL(&s_sleepyMux);
  s_fallLastDrawAt = millis();
  s_fallLastSig = sig;
  portEXIT_CRITICAL(&s_sleepyMux);
}
