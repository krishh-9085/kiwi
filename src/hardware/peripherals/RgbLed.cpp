#include "hardware/peripherals/RgbLed.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "integrations/MusicStreamService.h"
#include <Preferences.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <math.h>

static StaticSemaphore_t s_rgbMutexBuf;
static SemaphoreHandle_t s_rgbMutex = NULL;
static portMUX_TYPE s_rgbMuxInitLock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_rgbStateMux = portMUX_INITIALIZER_UNLOCKED;

static inline bool ensureRgbMutex() {
  if (s_rgbMutex)
    return true;
  portENTER_CRITICAL(&s_rgbMuxInitLock);
  if (!s_rgbMutex) {
    s_rgbMutex = xSemaphoreCreateMutexStatic(&s_rgbMutexBuf);
  }
  portEXIT_CRITICAL(&s_rgbMuxInitLock);
  return s_rgbMutex != NULL;
}

static inline bool rgbLock(uint32_t waitMs = 50) {
  if (!ensureRgbMutex())
    return false;
  return xSemaphoreTake(s_rgbMutex, pdMS_TO_TICKS(waitMs)) == pdTRUE;
}

static inline void rgbUnlock() {
  if (s_rgbMutex)
    xSemaphoreGive(s_rgbMutex);
}

// Current smoothed RGB output (owned by s_rgbMutex)
static float s_currR = 0.0f;
static float s_currG = 0.0f;
static float s_currB = 0.0f;
static float s_ditherErrR = 0.0f;
static float s_ditherErrG = 0.0f;
static float s_ditherErrB = 0.0f;

// Master brightness factor (0 - 255, default ~160 to avoid eye glare)
static std::atomic<uint8_t> s_brightness{160};

// Manual override state (protected across cores by s_rgbStateMux)
static bool s_overrideActive = false;
static uint8_t s_overrideR = 0;
static uint8_t s_overrideG = 0;
static uint8_t s_overrideB = 0;

static uint32_t s_lastUpdate = 0;
static uint8_t s_lastSentR = 0;
static uint8_t s_lastSentG = 0;
static uint8_t s_lastSentB = 0;
static bool s_hasSentRgb = false;

static inline float periodicSin(uint32_t now, uint32_t periodMs) {
  const float TWO_PI_F = 6.2831853f;
  uint32_t phaseMs = now % periodMs;
  return sinf(TWO_PI_F * (float)phaseMs / (float)periodMs);
}

static inline uint8_t ditherQuantize(float val, float &err) {
  if (!isfinite(val) || val <= 0.0f) {
    err = 0.0f;
    return 0;
  }
  float sum = val + err;
  float q = floorf(sum + 0.5f);
  err = fminf(fmaxf(sum - q, -0.5f), 0.5f);
  if (q < 0.0f)
    return 0;
  if (q > 255.0f)
    return 255;
  return (uint8_t)q;
}

static inline void rgbWriteIfChangedLocked(uint8_t r, uint8_t g, uint8_t b) {
  if (!s_hasSentRgb || r != s_lastSentR || g != s_lastSentG || b != s_lastSentB) {
    s_lastSentR = r;
    s_lastSentG = g;
    s_lastSentB = b;
    s_hasSentRgb = true;
    rgbLedWrite(PIN_RGB_LED, r, g, b);
  }
}

void rgbLedInit() {
  ensureRgbMutex();
  pinMode(PIN_RGB_LED, OUTPUT);
  Preferences prefs;
  if (prefs.begin("kiwi_led", true)) {
    uint8_t savedBr = prefs.getUChar("br", 160);
    s_brightness.store(savedBr);
    prefs.end();
  }
  // Turn off initially
  rgbLedShow(0, 0, 0);
  Serial.printf("[RGB] Onboard WS2812 initialized on GPIO %d (enabled: %d, br: %u)\n",
                PIN_RGB_LED, (int)rgbLedEnabled.load(),
                (unsigned)s_brightness.load());
}

static std::atomic<uint32_t> s_pendingBrSaveAt{0};

void rgbLedSetEnabled(bool en) {
  rgbLedEnabled = en;
  if (!en) {
    // H26: clear stale override color on disable so re-enable resumes normal color
    portENTER_CRITICAL(&s_rgbStateMux);
    s_overrideActive = false;
    s_overrideR = s_overrideG = s_overrideB = 0;
    portEXIT_CRITICAL(&s_rgbStateMux);
    rgbLedShow(0, 0, 0);
  }
}

bool rgbLedIsEnabled() {
  return rgbLedEnabled.load();
}

void rgbLedSetBrightness(uint8_t b) {
  uint8_t prev = s_brightness.exchange(b);
  if (prev != b) {
    // H26: defer NVS write by 3s to prevent flash wear/stall on slider spam
    uint32_t saveAt = millis() + 3000UL;
    s_pendingBrSaveAt.store(saveAt == 0 ? 1 : saveAt, std::memory_order_release);
  }
}

uint8_t rgbLedGetBrightness() {
  return s_brightness.load();
}

void rgbLedSetOverride(uint8_t r, uint8_t g, uint8_t b) {
  portENTER_CRITICAL(&s_rgbStateMux);
  s_overrideActive = true;
  s_overrideR = r;
  s_overrideG = g;
  s_overrideB = b;
  portEXIT_CRITICAL(&s_rgbStateMux);

  if (!rgbLock(2))
    return;
  uint8_t br = s_brightness.load();
  bool en = rgbLedEnabled.load();
  uint8_t sr = en ? (uint8_t)(((uint16_t)r * br) / 255) : 0;
  uint8_t sg = en ? (uint8_t)(((uint16_t)g * br) / 255) : 0;
  uint8_t sb = en ? (uint8_t)(((uint16_t)b * br) / 255) : 0;
  s_currR = (float)sr;
  s_currG = (float)sg;
  s_currB = (float)sb;
  s_ditherErrR = s_ditherErrG = s_ditherErrB = 0.0f;
  rgbWriteIfChangedLocked(sr, sg, sb);
  rgbUnlock();
}

void rgbLedClearOverride() {
  portENTER_CRITICAL(&s_rgbStateMux);
  s_overrideActive = false;
  portEXIT_CRITICAL(&s_rgbStateMux);
}

bool rgbLedGetOverride() {
  portENTER_CRITICAL(&s_rgbStateMux);
  bool active = s_overrideActive;
  portEXIT_CRITICAL(&s_rgbStateMux);
  return active;
}

void rgbLedGetOverrideColor(uint8_t &r, uint8_t &g, uint8_t &b) {
  portENTER_CRITICAL(&s_rgbStateMux);
  r = s_overrideR;
  g = s_overrideG;
  b = s_overrideB;
  portEXIT_CRITICAL(&s_rgbStateMux);
}

void rgbLedShow(uint8_t r, uint8_t g, uint8_t b) {
  if (!rgbLock(2))
    return;
  uint8_t br = s_brightness.load();
  bool en = rgbLedEnabled.load();
  uint8_t sr = en ? (uint8_t)(((uint16_t)r * br) / 255U) : 0;
  uint8_t sg = en ? (uint8_t)(((uint16_t)g * br) / 255U) : 0;
  uint8_t sb = en ? (uint8_t)(((uint16_t)b * br) / 255U) : 0;
  s_currR = (float)sr;
  s_currG = (float)sg;
  s_currB = (float)sb;
  s_ditherErrR = s_ditherErrG = s_ditherErrB = 0.0f;
  rgbWriteIfChangedLocked(sr, sg, sb);
  rgbUnlock();
}

void rgbLedUpdate() {
  // H26: flush deferred RGB brightness save outside rgbLock
  uint32_t brSaveAt = s_pendingBrSaveAt.load(std::memory_order_acquire);
  if (brSaveAt != 0 && (int32_t)(millis() - brSaveAt) >= 0) {
    s_pendingBrSaveAt.store(0, std::memory_order_release);
    Preferences prefs;
    if (prefs.begin("kiwi_led", false)) {
      if (prefs.putUChar("br", s_brightness.load()) != 1) {
        Serial.println("[NVS] WARN: rgb brightness save failed");
      }
      prefs.end();
    } else {
      Serial.println("[NVS] WARN: kiwi_led open failed for brightness save");
    }
  }
  if (!rgbLock(0))
    return;
  if (!rgbLedEnabled.load()) {
    if (s_currR > 0.0f || s_currG > 0.0f || s_currB > 0.0f || !s_hasSentRgb ||
        s_lastSentR != 0 || s_lastSentG != 0 || s_lastSentB != 0) {
      s_currR = 0.0f;
      s_currG = 0.0f;
      s_currB = 0.0f;
      s_ditherErrR = s_ditherErrG = s_ditherErrB = 0.0f;
      rgbWriteIfChangedLocked(0, 0, 0);
    }
    rgbUnlock();
    return;
  }

  uint32_t now = millis();
  // 50Hz update rate (every 20ms) is ideal for butter-smooth animation without CPU load
  if ((uint32_t)(now - s_lastUpdate) < 20) {
    rgbUnlock();
    return;
  }
  s_lastUpdate = now;

  bool ovrActive = false;
  uint8_t ovrR = 0, ovrG = 0, ovrB = 0;
  portENTER_CRITICAL(&s_rgbStateMux);
  ovrActive = s_overrideActive;
  ovrR = s_overrideR;
  ovrG = s_overrideG;
  ovrB = s_overrideB;
  portEXIT_CRITICAL(&s_rgbStateMux);

  const Emotion emSnapshot = currentEmotion.load();
  const bool sleepState =
      inCircadianSleep.load() || manualSleep.load() ||
      (emSnapshot == EMOTION_SLEEPING);

  float targetR = 0.0f;
  float targetG = 0.0f;
  float targetB = 0.0f;
  float breathScale = 1.0f;

  static uint32_t s_errorStartedAt = 0;
  bool isErrorNow = (!ovrActive && !sleepState && emSnapshot == EMOTION_ERROR);
  if (isErrorNow) {
    if (s_errorStartedAt == 0)
      s_errorStartedAt = now;
  } else {
    s_errorStartedAt = 0;
  }

  if (ovrActive) {
    targetR = (float)ovrR;
    targetG = (float)ovrG;
    targetB = (float)ovrB;
  } else if (isRobotTimerRinging() || isReminderRinging()) {
    // Crisp amber/gold double-blink alert for active alarm/reminder
    targetR = 255.0f;
    targetG = 140.0f;
    targetB = 0.0f;
    uint32_t phase = now % 800UL;
    breathScale = (phase < 160UL || (phase >= 260UL && phase < 420UL)) ? 1.0f : 0.12f;
  } else if (sleepState) {
    // Night / Sleep mode: visible warm ember without 50Hz dither flicker
    targetR = 16.0f;
    targetG = 4.0f;
    targetB = 0.0f;
    float w = 0.5f + 0.5f * periodicSin(now, 4189UL); // ~4.2s respiration
    breathScale = 0.35f + 0.65f * w;
  } else {
    // Preserve expressive emotional LED tint while speaking; use emerald green
    // only for neutral/thinking/default speech states.
    Emotion em = emSnapshot;
    const bool speaking = isSpeechPlaying();
    if (speaking && em != EMOTION_LISTENING &&
        (em == EMOTION_IDLE || em == EMOTION_THINKING ||
         em == EMOTION_SPEAKING)) {
      em = EMOTION_SPEAKING;
    }

    switch (em) {
      case EMOTION_LISTENING: {
        // Glowing Siri / Alexa Cyan pulse with live user voice reaction
        targetR = 0.0f;
        targetG = 220.0f;
        targetB = 255.0f;
        float micLvl = soundLevelGetListening();
        float dynamicBoost = (micLvl > 0.03f) ? (micLvl * 2.2f) : 0.0f;
        if (dynamicBoost > 0.42f) dynamicBoost = 0.42f;
        uint32_t periodMs = soundLevelIsSpeechLocked() ? 571UL : 1047UL;
        breathScale = 0.40f + 0.18f * periodicSin(now, periodMs) + dynamicBoost;
        break;
      }

      case EMOTION_SPEAKING: {
        // Vibrant Emerald Green answering glow reacting in real-time to speech amplitude
        targetR = 15.0f;
        targetG = 255.0f;
        targetB = 70.0f;
        float spk = getSpeechAmplitude();
        float spkBoost = (spk > 0.02f) ? (spk * 2.2f) : 0.0f;
        if (spkBoost > 0.45f) spkBoost = 0.45f;
        breathScale = 0.40f + 0.15f * periodicSin(now, 1257UL) + spkBoost;
        break;
      }

      case EMOTION_THINKING:
        // Deep Mystical Violet / Purple breathing
        targetR = 180.0f;
        targetG = 25.0f;
        targetB = 255.0f;
        breathScale = 0.60f + 0.40f * periodicSin(now, 1571UL);
        break;

      case EMOTION_HAPPY:
      case EMOTION_EXCITED:
      case EMOTION_PARTY:
      case EMOTION_PROUD:
      case EMOTION_SMUG:
        // Sunny Warm Gold / Yellow
        targetR = 255.0f;
        targetG = 180.0f;
        targetB = 0.0f;
        breathScale = 0.75f + 0.25f * periodicSin(now, 1257UL);
        break;

      case EMOTION_SINGING: {
        // Music Beat-Reactive Rainbow / Hue-Shift Effect
        static float s_musicHue = 190.0f;
        static float s_ledSongAvg = 0.05f;
        static uint32_t s_lastBeatJumpAt = 0;

        float spk = getSpeechAmplitude();
        float stress = getSpeechStress();
        float bright = getSpeechBrightness();
        s_ledSongAvg += (spk - s_ledSongAvg) * 0.04f;
        float relBeat = (spk - s_ledSongAvg * 0.55f) * 7.2f;
        if (relBeat < 0.0f) relBeat = 0.0f;
        float beat = relBeat + stress * 0.55f;
        if (beat > 1.0f) beat = 1.0f;

        s_musicHue += 0.45f + bright * 0.9f;
        if (stress > 0.42f && (now - s_lastBeatJumpAt >= 180UL)) {
          s_musicHue += 42.0f;
          s_lastBeatJumpAt = now;
        }
        while (s_musicHue >= 360.0f)
          s_musicHue -= 360.0f;

        // HSV -> RGB (S = 1.0, V = 1.0 scaled by beat breathScale below)
        float h = s_musicHue / 60.0f;
        int sec = (int)h % 6;
        float frac = h - floorf(h);
        float q = 255.0f * (1.0f - frac);
        float t = 255.0f * frac;
        switch (sec) {
          case 0: targetR = 255.0f; targetG = t;      targetB = 0.0f;   break;
          case 1: targetR = q;      targetG = 255.0f; targetB = 0.0f;   break;
          case 2: targetR = 0.0f;   targetG = 255.0f; targetB = t;      break;
          case 3: targetR = 0.0f;   targetG = q;      targetB = 255.0f; break;
          case 4: targetR = t;      targetG = 0.0f;   targetB = 255.0f; break;
          default:targetR = 255.0f; targetG = 0.0f;   targetB = q;      break;
        }
        breathScale = speaking ? (0.22f + 0.78f * beat)
                               : (0.45f + 0.55f * periodicSin(now, 640UL));
        break;
      }

      case EMOTION_HEARTS:
      case EMOTION_CUTE:
      case EMOTION_SHY:
      case EMOTION_CARING:
        // Sweet Rose Pink
        targetR = 255.0f;
        targetG = 30.0f;
        targetB = 140.0f;
        breathScale = 0.70f + 0.30f * periodicSin(now, 1396UL);
        break;
      case EMOTION_WHISPER:
      case EMOTION_CALM:
        // Soft Warm Cyan-Lavender
        targetR = 40.0f;
        targetG = 140.0f;
        targetB = 220.0f;
        breathScale = 0.40f + 0.25f * periodicSin(now, 2400UL);
        break;
      case EMOTION_TIRED:
        // Dim Warm Amber
        targetR = 120.0f;
        targetG = 55.0f;
        targetB = 10.0f;
        breathScale = 0.35f + 0.20f * periodicSin(now, 2800UL);
        break;
      case EMOTION_SHIVER: {
        // Pale blue with soft fast flicker
        float flick = 0.72f + 0.28f * sinf((float)(now % 60000UL) * 0.042f);
        targetR = 110.0f * flick;
        targetG = 175.0f * flick;
        targetB = 255.0f * flick;
        breathScale = 0.85f + 0.15f * flick;
        break;
      }

      case EMOTION_ANGRY:
      case EMOTION_EVIL:
        // Fiery Crimson Red
        targetR = 255.0f;
        targetG = 12.0f;
        targetB = 10.0f;
        breathScale = 0.75f + 0.25f * periodicSin(now, 1047UL);
        break;

      case EMOTION_SAD:
      case EMOTION_CRYING:
        // Deep Melancholy Ocean Blue
        targetR = 10.0f;
        targetG = 60.0f;
        targetB = 255.0f;
        breathScale = 0.60f + 0.40f * periodicSin(now, 2513UL);
        break;

      case EMOTION_CONFUSED:
      case EMOTION_CURIOUS:
      case EMOTION_SURPRISED:
      case EMOTION_NERVOUS:
        // Warm Orange / Amber
        targetR = 255.0f;
        targetG = 110.0f;
        targetB = 5.0f;
        breathScale = 0.70f + 0.30f * periodicSin(now, 1571UL);
        break;

      case EMOTION_ERROR: {
        // 3 quick blinks (1.2s) then steady red (seizure-friendly)
        targetR = 255.0f;
        targetG = 0.0f;
        targetB = 0.0f;
        uint32_t errElapsed = (uint32_t)(now - s_errorStartedAt);
        if (errElapsed < 1200UL) {
          breathScale = ((errElapsed / 200UL) % 2 == 0) ? 1.0f : 0.08f;
        } else {
          breathScale = 0.80f;
        }
        break;
      }

      case EMOTION_IDLE:
      default:
        if (isRobotTimerActive()) {
          // Subtle warm amber-teal tint while a timer is running
          targetR = 70.0f;
          targetG = 140.0f;
          targetB = 85.0f;
        } else {
          // Gentle soothing Teal / Warm Cyan ambient breath
          targetR = 15.0f;
          targetG = 130.0f;
          targetB = 110.0f;
        }
        breathScale = 0.70f + 0.30f * periodicSin(now, 2513UL);
        break;
    }

    if (speaking && em != EMOTION_SPEAKING && em != EMOTION_LISTENING &&
        em != EMOTION_SINGING && em != EMOTION_ERROR) {
      float spk = getSpeechAmplitude();
      float spkBoost = (spk > 0.02f) ? (spk * 2.8f) : 0.0f;
      if (spkBoost > 0.65f) spkBoost = 0.65f;
      breathScale = (breathScale * 0.55f) + spkBoost;
    }
  }

  // Clamp breathScale to [0, 1] to preserve hue, then apply perceptual gamma
  if (!(breathScale >= 0.0f))
    breathScale = 0.0f;
  else if (breathScale > 1.0f)
    breathScale = 1.0f;
  if (!ovrActive && !isErrorNow) {
    breathScale = powf(breathScale, 1.8f);
  }

  // Apply master brightness limit and breathing modulation
  float masterFactor = ((float)s_brightness.load() / 255.0f) * breathScale;
  targetR *= masterFactor;
  targetG *= masterFactor;
  targetB *= masterFactor;

  // Crisp snap on error blink/alert; faster beat snap on singing; smooth ease otherwise
  float lerpStep = (isErrorNow || isRobotTimerRinging() || isReminderRinging())
                       ? 0.85f
                       : ((!ovrActive && emSnapshot == EMOTION_SINGING) ? 0.42f : 0.18f);
  s_currR += (targetR - s_currR) * lerpStep;
  s_currG += (targetG - s_currG) * lerpStep;
  s_currB += (targetB - s_currB) * lerpStep;

  uint8_t outR, outG, outB;
  if (ovrActive) {
    s_ditherErrR = s_ditherErrG = s_ditherErrB = 0.0f;
    outR = (uint8_t)fminf(fmaxf(roundf(s_currR), 0.0f), 255.0f);
    outG = (uint8_t)fminf(fmaxf(roundf(s_currG), 0.0f), 255.0f);
    outB = (uint8_t)fminf(fmaxf(roundf(s_currB), 0.0f), 255.0f);
  } else {
    outR = ditherQuantize(s_currR, s_ditherErrR);
    outG = ditherQuantize(s_currG, s_ditherErrG);
    outB = ditherQuantize(s_currB, s_ditherErrB);
  }

  rgbWriteIfChangedLocked(outR, outG, outB);
  rgbUnlock();
}

