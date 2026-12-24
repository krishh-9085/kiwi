#include "face/screens/BootWakeAnim.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "core/CoreTypes.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkins.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include <Preferences.h>
#include <math.h>

static BootWakeState bootState = BootWakeState::Idle;
static uint32_t bootStartMs = 0;
static uint32_t s_lastDrawAt = 0;
static uint32_t s_lastFrameSig = 0;
static EyeSkin wakeSkin = SKIN_KIWI;
static bool wakeShowMouth = true;
static bool s_bootShortMode = false;
static bool s_bootReducedMode = false;
static bool s_bootSoundAllowed = true;
static uint8_t s_bootCueFiredMask = 0;

// 0 = Variant A (default), 1 = Variant B
static constexpr uint8_t BOOT_SOUND_VARIANT = 0;

struct BootSoundCue {
  uint32_t tMs;
  Tone tone;
  bool isYawn;
};

// Variant A — repeat boot (3.2s)
static const BootSoundCue kBootCuesARepeat[] = {
    {450UL, {523.0f, 200, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.28f, 1}, false},
    {1050UL, {659.0f, 180, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.26f, 1}, false},
    {1500UL, {340.0f, 320, 540.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.26f, 2}, true},
    {1820UL, {540.0f, 280, 320.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.28f, 1}, true},
    {2150UL, {523.0f, 300, 784.0f, SHAPE_CHIRP, 0.0f, 0.0f, 0.30f, 1}, false},
    {2550UL, {880.0f, 140, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.30f, 1}, false},
    {2750UL, {1046.0f, 340, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.32f, 1}, false},
};

// Variant A — full first boot (4.8s)
static const BootSoundCue kBootCuesAFull[] = {
    {900UL, {523.0f, 200, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.28f, 1}, false},
    {2050UL, {659.0f, 180, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.26f, 1}, false},
    {2600UL, {340.0f, 420, 540.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.26f, 2}, true},
    {3020UL, {540.0f, 380, 320.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.28f, 1}, true},
    {3600UL, {523.0f, 300, 784.0f, SHAPE_CHIRP, 0.0f, 0.0f, 0.30f, 1}, false},
    {4200UL, {880.0f, 140, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.30f, 1}, false},
    {4420UL, {1046.0f, 340, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.32f, 1}, false},
};

// Variant A — reduced (0.8s)
static const BootSoundCue kBootCuesAReduced[] = {
    {100UL, {523.0f, 160, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.25f, 1}, false},
    {340UL, {784.0f, 300, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.28f, 1}, false},
};

#if BOOT_SOUND_VARIANT == 1
// Variant B — repeat boot (3.2s)
static const BootSoundCue kBootCuesBRepeat[] = {
    {350UL, {500.0f, 300, 850.0f, SHAPE_BREATH, 0.0f, 0.0f, 0.18f, 2}, false},
    {700UL, {392.0f, 350, 466.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.16f, 2}, false},
    {1150UL, {466.0f, 250, 392.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.14f, 1}, false},
    {1500UL, {650.0f, 280, 1150.0f, SHAPE_BREATH, 0.0f, 0.0f, 0.28f, 2}, true},
    {1780UL, {310.0f, 320, 500.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.24f, 2}, true},
    {2100UL, {500.0f, 380, 280.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.24f, 1}, true},
    {2550UL, {659.0f, 220, 880.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.20f, 1}, false},
    {2850UL, {880.0f, 300, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.18f, 1}, false},
};

// Variant B — full first boot (4.8s)
static const BootSoundCue kBootCuesBFull[] = {
    {800UL, {500.0f, 300, 850.0f, SHAPE_BREATH, 0.0f, 0.0f, 0.18f, 2}, false},
    {1500UL, {392.0f, 350, 466.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.16f, 2}, false},
    {2250UL, {466.0f, 250, 392.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.14f, 1}, false},
    {2600UL, {650.0f, 280, 1150.0f, SHAPE_BREATH, 0.0f, 0.0f, 0.28f, 2}, true},
    {2920UL, {310.0f, 320, 500.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.24f, 2}, true},
    {3350UL, {500.0f, 380, 280.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.24f, 1}, true},
    {4200UL, {659.0f, 220, 880.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.20f, 1}, false},
    {4500UL, {880.0f, 300, 0.0f, SHAPE_BELL, 0.0f, 0.0f, 0.18f, 1}, false},
};

// Variant B — reduced (0.8s)
static const BootSoundCue kBootCuesBReduced[] = {
    {80UL, {600.0f, 260, 900.0f, SHAPE_BREATH, 0.0f, 0.0f, 0.14f, 2}, false},
    {380UL, {440.0f, 320, 587.0f, SHAPE_WARM_VOCAL, 0.0f, 0.0f, 0.18f, 1}, false},
};
#endif

static void getActiveBootCues(const BootSoundCue *&outCues, size_t &outCount) {
#if BOOT_SOUND_VARIANT == 1
    if (s_bootReducedMode) {
      outCues = kBootCuesBReduced;
      outCount = sizeof(kBootCuesBReduced) / sizeof(kBootCuesBReduced[0]);
    } else if (s_bootShortMode) {
      outCues = kBootCuesBRepeat;
      outCount = sizeof(kBootCuesBRepeat) / sizeof(kBootCuesBRepeat[0]);
    } else {
      outCues = kBootCuesBFull;
      outCount = sizeof(kBootCuesBFull) / sizeof(kBootCuesBFull[0]);
    }
#else
    if (s_bootReducedMode) {
      outCues = kBootCuesAReduced;
      outCount = sizeof(kBootCuesAReduced) / sizeof(kBootCuesAReduced[0]);
    } else if (s_bootShortMode) {
      outCues = kBootCuesARepeat;
      outCount = sizeof(kBootCuesARepeat) / sizeof(kBootCuesARepeat[0]);
    } else {
      outCues = kBootCuesAFull;
      outCount = sizeof(kBootCuesAFull) / sizeof(kBootCuesAFull[0]);
    }
#endif
}

enum WakeEase : uint8_t { EASE_LINEAR = 0, EASE_IN_OUT = 1, EASE_OUT = 2 };

struct WakeKeyframe {
  uint32_t tMs;
  float open;
  WakeEase ease;
};

// Full first-boot choreography (~4.8s): slow outward line draw -> open -> squint -> yawn -> awake -> blink + gaze
static const WakeKeyframe kFullWakeKeys[] = {
    {0, 0.00f, EASE_LINEAR},
    {950, 0.00f, EASE_IN_OUT},   // 0..950ms: outward line draw
    {2150, 0.45f, EASE_IN_OUT},  // opening
    {2600, 0.22f, EASE_IN_OUT},  // squint
    {2950, 0.06f, EASE_OUT},     // yawn peak
    {3500, 0.38f, EASE_OUT},     // yawn out
    {4150, 1.00f, EASE_LINEAR},  // fully awake
    {4800, 1.00f, EASE_LINEAR},  // blink + left/right gaze + settle
};

// Subsequent-boot lively version (~3.2s): line draw -> slit -> squint -> yawn -> full open -> blink+gaze
static const WakeKeyframe kShortWakeKeys[] = {
    {0, 0.00f, EASE_LINEAR},
    {500, 0.00f, EASE_IN_OUT},   // 0..500ms: outward line draw
    {1100, 0.35f, EASE_IN_OUT},  // slit open
    {1500, 0.18f, EASE_IN_OUT},  // squint + slow blink
    {2100, 0.10f, EASE_OUT},     // yawn (mouth open, LED warm amber)
    {2600, 1.00f, EASE_OUT},     // full open ease-out
    {3200, 1.00f, EASE_LINEAR},  // blink-blink, gaze L->R->C, settle
};

// Reduced-motion mode (~0.80s): direct smooth open, no yawn/gaze
static const WakeKeyframe kReducedWakeKeys[] = {
    {0, 0.00f, EASE_LINEAR},
    {800, 1.00f, EASE_OUT},
};

static inline float easeOutCubic(float t) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  float f = 1.0f - t;
  return 1.0f - f * f * f;
}

static float applyEase(float t, WakeEase e) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  if (e == EASE_IN_OUT) return easeInOutCubic(t);
  if (e == EASE_OUT) return easeOutCubic(t);
  return t;
}

static void getActiveKeys(const WakeKeyframe *&keys, size_t &count) {
  if (s_bootReducedMode) {
    keys = kReducedWakeKeys;
    count = sizeof(kReducedWakeKeys) / sizeof(kReducedWakeKeys[0]);
  } else if (s_bootShortMode) {
    keys = kShortWakeKeys;
    count = sizeof(kShortWakeKeys) / sizeof(kShortWakeKeys[0]);
  } else {
    keys = kFullWakeKeys;
    count = sizeof(kFullWakeKeys) / sizeof(kFullWakeKeys[0]);
  }
}

static uint32_t getBootTotalMs() {
  const WakeKeyframe *keys = nullptr;
  size_t count = 0;
  getActiveKeys(keys, count);
  return keys[count - 1].tMs;
}

static float evalBootOpenness(uint32_t t) {
  const WakeKeyframe *keys = nullptr;
  size_t count = 0;
  getActiveKeys(keys, count);
  if (t >= keys[count - 1].tMs) return keys[count - 1].open;
  for (size_t i = 0; i + 1 < count; i++) {
    if (t < keys[i + 1].tMs) {
      uint32_t span = keys[i + 1].tMs - keys[i].tMs;
      float p = (span > 0) ? (float)(t - keys[i].tMs) / (float)span : 1.0f;
      return keys[i].open + (keys[i + 1].open - keys[i].open) * applyEase(p, keys[i].ease);
    }
  }
  return 1.0f;
}

void bootWakeStart() {
  wakeSkin = currentEyeSkin.load();
  wakeShowMouth = showMouth.load();
  s_bootReducedMode = reducedMotionEnabled.load();
  s_lastDrawAt = 0;
  s_lastFrameSig = 0;
  s_bootCueFiredMask = 0;
  extern bool suppressBootGreeting;
  extern bool wakeFromDeepSleepWakeAnim;
  s_bootSoundAllowed = !(inCircadianSleep || manualSleep ||
                         suppressBootGreeting || wakeFromDeepSleepWakeAnim);

  // Play full choreography on very first boot, then concise version on subsequent reboots
  Preferences prefs;
  if (prefs.begin("kiwi_boot", false)) {
    s_bootShortMode = prefs.getBool("seen", false);
    if (!s_bootShortMode) {
      prefs.putBool("seen", true);
    }
    prefs.end();
  } else {
    s_bootShortMode = false;
  }

  bootStartMs = millis();
  bootState = BootWakeState::Running;
  Serial.printf("[BOOT] Wake animation started: mode=%s total=%lums\n",
                s_bootReducedMode ? "reduced"
                                  : (s_bootShortMode ? "repeat" : "first"),
                (unsigned long)getBootTotalMs());
}

bool bootWakeTick() {
  return (bootState == BootWakeState::Running);
}

bool bootWakeDone() { return (bootState == BootWakeState::Done); }

void bootWakeForceDone() {
  bootState = BootWakeState::Done;
  s_bootCueFiredMask = 0xFF;
  cancelScheduledSounds();
  toneFadeOut(40);
  rgbLedClearOverride();
}

static void drawBootFrame(Adafruit_SSD1306 &d, uint32_t t, bool &outSkipped) {
  outSkipped = false;
  const uint32_t totalMs = getBootTotalMs();
  float o = evalBootOpenness(t);

  // Sync RGB LED gently with wake progression (warm amber during yawn)
  if (rgbLedIsEnabled()) {
    bool inYawn = s_bootReducedMode
                      ? false
                      : (s_bootShortMode ? (t >= 1500UL && t < 2100UL)
                                         : (t >= 2600UL && t < 3500UL));
    float bri = s_bootReducedMode ? 0.6f : (0.12f + 0.75f * o);
    if (inYawn) {
      rgbLedShow((uint8_t)(220 * bri), (uint8_t)(130 * bri), (uint8_t)(40 * bri));
    } else {
      rgbLedShow((uint8_t)(60 * bri), (uint8_t)(190 * bri), (uint8_t)(240 * bri));
    }
  }

  // Animation-synced boot sound cues (fire once on threshold; skip if busy, never queue late)
  if (s_bootSoundAllowed && speakerVolume > 0 && txHandle != nullptr) {
    const BootSoundCue *cues = nullptr;
    size_t cueCount = 0;
    getActiveBootCues(cues, cueCount);
    bool nightCap = inCircadianSleep || manualSleep;
    float gainScale = nightCap ? 0.35f : 0.50f;
    for (size_t i = 0; i < cueCount && i < 8; i++) {
      uint8_t bit = (uint8_t)(1U << i);
      if ((s_bootCueFiredMask & bit) == 0 && t >= cues[i].tMs) {
        s_bootCueFiredMask |= bit;
        if (cues[i].isYawn && !yawnSound)
          continue;
        if (!isTonePlaying()) {
          playToneQueue(&cues[i].tone, 1, false, gainScale);
          Serial.printf("[BOOT_SND] t=%lu cue=%u\n", (unsigned long)t,
                        (unsigned)i);
        }
      }
    }
  }

  float baseW, baseH, baseGap, baseY, baseR;
#if OLED_DRIVER_SH1106
  getIdleEyeScaledGeometry(true, baseW, baseH, baseGap, baseY, baseR);
#else
  getIdleEyeScaledGeometry(false, baseW, baseH, baseGap, baseY, baseR);
#endif
  const int cxBaseL = 64 - (int)lroundf(baseGap);
  const int cxBaseR = 64 + (int)lroundf(baseGap);
  const int cy = (int)lroundf(baseY);

  // Line-draw phase (outward: left eye R->L, right eye L->R)
  const uint32_t lineDur = s_bootReducedMode ? 0UL : (s_bootShortMode ? 500UL : 950UL);
  if (lineDur > 0 && t < lineDur) {
    const int fullLineW = (int)lroundf(baseW * 1.05f);
    float prog = easeOutCubic((float)t / (float)(lineDur - 40UL));
    int drawW = (int)lroundf((float)fullLineW * prog);
    uint32_t sig = 0x10000000UL | (uint32_t)drawW;
    if (sig == s_lastFrameSig) {
      outSkipped = true;
      return;
    }
    s_lastFrameSig = sig;
    d.clearDisplay();
    if (drawW > 0) {
      d.fillRect((cxBaseL - fullLineW / 2) + (fullLineW - drawW), cy - 1, drawW, 2,
                 SSD1306_WHITE);
      d.fillRect(cxBaseR - fullLineW / 2, cy - 1, drawW, 2, SSD1306_WHITE);
    }
    return;
  }

  // End-of-wake natural blink + subtle left/right look before settling
  int gazeDx = 0;
  float blinkScale = 1.0f;
  if (!s_bootReducedMode) {
    uint32_t postStart = s_bootShortMode ? 2600UL : 4150UL;
    if (t >= postStart && t < totalMs) {
      uint32_t pt = t - postStart;
      if (pt < 150UL) {
        float bp = (float)pt / 75.0f;
        blinkScale = (bp <= 1.0f) ? (1.0f - 0.9f * bp) : (0.1f + 0.9f * (bp - 1.0f));
      } else if (pt < 330UL) {
        gazeDx = -3;
      } else if (pt < 500UL) {
        gazeDx = 3;
      } else {
        gazeDx = 0;
      }
    }
  }

  int w = (int)lroundf(baseW * (1.0f + 0.05f * (1.0f - o)));
  int h = (int)lroundf(baseH * o * blinkScale);
  if (h < 2) h = 2;

  int r = (int)lroundf(baseR);
  if (r * 2 > h) r = h / 2;

  // Mouth geometry with smooth scale-in (no sudden 4x2 pop-in)
  int mw = 0, mh = 0;
  float mCurve = 0.0f;
  if (wakeShowMouth) {
    const uint32_t yawnStart = s_bootShortMode ? 1500UL : 2600UL;
    const uint32_t yawnEnd = s_bootShortMode ? 2100UL : 3500UL;
    const uint32_t smileStart = s_bootReducedMode ? 200UL : (s_bootShortMode ? 2600UL : 3500UL);
    if (!s_bootReducedMode && t >= yawnStart && t < yawnEnd) {
      uint32_t yawnSpan = yawnEnd - yawnStart;
      uint32_t riseSpan = yawnSpan * 40 / 100;
      float yp = (t < yawnStart + riseSpan)
                     ? easeInOutCubic((float)(t - yawnStart) / (float)riseSpan)
                     : (1.0f - easeOutCubic((float)(t - (yawnStart + riseSpan)) / (float)(yawnSpan - riseSpan)));
      mw = 1 + (int)lroundf(9.0f * yp);
      mh = 1 + (int)lroundf(7.0f * yp);
    } else if (t >= smileStart) {
      float mp = easeOutCubic((float)(t - smileStart) / (s_bootReducedMode ? 500.0f : 500.0f));
      mw = 2 + (int)lroundf(18.0f * mp);
      mh = (mp < 0.25f) ? 1 : 2;
      mCurve = 0.40f * mp;
    }
  }

  uint32_t sig = ((uint32_t)w << 24) ^ ((uint32_t)h << 16) ^
                 ((uint32_t)(gazeDx + 8) << 12) ^ ((uint32_t)mw << 6) ^
                 ((uint32_t)mh << 2) ^ (uint32_t)(mCurve * 20.0f);
  if (sig == s_lastFrameSig && t < totalMs) {
    outSkipped = true;
    return;
  }
  s_lastFrameSig = sig;

  d.clearDisplay();
  drawEyeWithSkin(wakeSkin, EMOTION_IDLE, PET_LOVE, cxBaseL + gazeDx, cy, w, h, r,
                  0, 0, 0, true, false);
  drawEyeWithSkin(wakeSkin, EMOTION_IDLE, PET_LOVE, cxBaseR + gazeDx, cy, w, h, r,
                  0, 0, 0, false, false);
  if (wakeShowMouth && mw > 0 && mh > 0) {
    drawBootMouth(64 + gazeDx / 2, 50, mw, mh, mCurve);
  }
}

void bootWakeDraw(Adafruit_SSD1306 &d) {
  if (!oledOK || bootState == BootWakeState::Idle)
    return;
  DisplayLockGuard lock;
  if (!lock.locked())
    return;
  bool skipped = false;
  uint32_t t = millis() - bootStartMs;
  drawBootFrame(d, t, skipped);
}

void bootAnimPump() {
  if (bootCompleted || bootWakeDone())
    return;

  if (!oledOK) {
    bootWakeForceDone();
    return;
  }

  if (touchT.state) {
    bootWakeForceDone();
    return;
  }

  uint32_t now = millis();
  uint32_t t = now - bootStartMs;
  const uint32_t totalMs = getBootTotalMs();
  const bool isFinal = (t >= totalMs);

  if (!isFinal && s_lastDrawAt != 0 && (now - s_lastDrawAt < 33UL))
    return;

  DisplayLockGuard lock(20);
  if (!lock.locked()) {
    s_lastDrawAt = millis();
    return;
  }

  bool skipped = false;
  drawBootFrame(display, isFinal ? totalMs : t, skipped);
  if (!skipped || isFinal) {
    presentDisplay(false); // Dirty-page push (only modified eye/mouth pages)
  }
  s_lastDrawAt = millis();

  if (isFinal) {
    bootState = BootWakeState::Done;
    rgbLedClearOverride();
  }

#if BOOT_TIMING_LOG
  static bool firstWakeLogged = false;
  if (!firstWakeLogged) {
    firstWakeLogged = true;
    Serial.printf("[BOOT_T] first_wake_frame t=%lu ms\n",
                  (unsigned long)(millis() - bootSetupEnterAt));
  }
#endif
}
