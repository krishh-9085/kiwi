#include "face/FaceDisplay.h"
#include "commands/ActionExecutor.h"
#include "config/AppConfig.h"
#include "web/WebPortal.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
#include <math.h>
#include <new>

// ---- Tunables (override in AppConfig.h or build flags) ---------------------

// I2C clock used while pushing a frame. 400000 is the safe default; many
// SSD1306 panels also work at 800000 or 1000000 for a higher frame rate.
#ifndef FACE_I2C_CLK_DURING
#define FACE_I2C_CLK_DURING 400000UL
#endif
#ifndef FACE_I2C_CLK_AFTER
#define FACE_I2C_CLK_AFTER FACE_I2C_CLK_DURING
#endif

// SSD1306 oscillator / clock divide (0xF0 = fastest refresh, 0x80 = library
// default). A faster internal refresh reduces flicker and motion shimmer.
#ifndef FACE_OLED_OSC
#define FACE_OLED_OSC 0xF0
#endif

// Perceptual gamma for the brightness -> contrast mapping. ~2.2 matches typical
// perceived luminance. Raise it if low levels still look too bright.
#ifndef FACE_BRIGHTNESS_GAMMA
#define FACE_BRIGHTNESS_GAMMA 2.2f
#endif

// Lowest non-zero contrast so pixels remain visible at very low brightness.
#ifndef FACE_CONTRAST_MIN
#define FACE_CONTRAST_MIN 2
#endif

// VCOMH deselect level (0xDB). Higher = brighter, more usable contrast range.
#ifndef FACE_OLED_VCOMH
#define FACE_OLED_VCOMH 0x30
#endif

// Pre-charge period (0xD9). 0xF1 is recommended with the internal charge pump.
#ifndef FACE_OLED_PRECHARGE
#define FACE_OLED_PRECHARGE 0xF1
#endif

// Brightness used by setOledDim(true).
#ifndef FACE_OLED_DIM_PERCENT
#define FACE_OLED_DIM_PERCENT 10
#endif

// ---- State -----------------------------------------------------------------

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1,
                         FACE_I2C_CLK_DURING, FACE_I2C_CLK_AFTER);

bool oledOK = false;
std::atomic<bool> displayPowerState{true};
std::atomic<uint8_t> currentAppliedBrightness{80};

static bool brightnessKnown = false;
static uint32_t brightnessSentAt = 0;
static bool powerKnown = false;
static uint32_t powerSentAt = 0;

static uint32_t lastFrameHash = 0;
static bool frameHashValid = false;
static uint32_t lastPresentAt = 0;
static SemaphoreHandle_t s_displayMutex = NULL;
static portMUX_TYPE s_displayMuxCreateLock = portMUX_INITIALIZER_UNLOCKED;

static uint32_t s_activeI2cClockHz = FACE_I2C_CLK_DURING;
static uint8_t s_i2cFailCount = 0;
static std::atomic<int> s_pendingPower{-1};       // -1=none, 0=off, 1=on
static std::atomic<int> s_pendingBrightness{-1};  // -1=none, 0..100
static std::atomic<bool> s_pendingDim{false};
static std::atomic<bool> s_pendingModeSync{false};

static void recoverI2cBus();
static void setDisplayPowerLocked(bool on);
static void setDisplayBrightnessLocked(uint8_t percent);
static void updateDisplayBrightnessModeLocked();

uint32_t getDisplayI2cClockHz() { return s_activeI2cClockHz; }

static bool ensureDisplayMutex() {
  if (s_displayMutex)
    return true;
  portENTER_CRITICAL(&s_displayMuxCreateLock);
  if (!s_displayMutex) {
    s_displayMutex = xSemaphoreCreateRecursiveMutex();
  }
  portEXIT_CRITICAL(&s_displayMuxCreateLock);
  return s_displayMutex != NULL;
}

bool displayLock(uint32_t waitMs) {
  if (!ensureDisplayMutex())
    return false;
  return xSemaphoreTakeRecursive(s_displayMutex, pdMS_TO_TICKS(waitMs)) ==
         pdTRUE;
}

void displayUnlock() {
  if (s_displayMutex)
    xSemaphoreGiveRecursive(s_displayMutex);
}

void flushPendingDisplayControlsLocked() {
  if (!oledOK)
    return;
  int pwr = s_pendingPower.exchange(-1);
  if (pwr >= 0) {
    setDisplayPowerLocked(pwr != 0);
  }
  if (s_pendingModeSync.exchange(false)) {
    updateDisplayBrightnessModeLocked();
  }
  int br = s_pendingBrightness.exchange(-1);
  if (br >= 0) {
    setDisplayBrightnessLocked((uint8_t)br);
  }
  if (s_pendingDim.exchange(false) && displayPowerState.load()) {
    setDisplayBrightnessLocked(FACE_OLED_DIM_PERCENT);
  }
}

// ---- Frame presentation ----------------------------------------------------

void markDisplayDirty() { frameHashValid = false; }

bool presentDisplay(bool force) {
  if (!oledOK)
    return false;
  if (otaInProgress && !force)
    return false;

  DisplayLockGuard lock(50);
  if (!lock.locked())
    return false;

  flushPendingDisplayControlsLocked();
  if (!displayPowerState.load())
    return false;

  uint32_t now = millis();
  uint8_t *buf = display.getBuffer();
  if (!buf)
    return false;
  const size_t n = (size_t)SCREEN_WIDTH * (size_t)SCREEN_HEIGHT / 8;

  uint32_t hsh = 2166136261u; // FNV-1a
  for (size_t i = 0; i < n; i++) {
    hsh ^= buf[i];
    hsh *= 16777619u;
  }

  if (!force && frameHashValid && hsh == lastFrameHash &&
      (uint32_t)(now - lastPresentAt) < 1000)
    return false;

  // Keep SSD1306 vertical start line & display offset anchored at 0 so the
  // top rows can never wrap/scroll into the bottom area of the panel.
  display.ssd1306_command(SSD1306_SETSTARTLINE | 0x00);
  display.ssd1306_command(SSD1306_SETDISPLAYOFFSET);
  display.ssd1306_command(0x00);
  display.display();

  Wire.beginTransmission(OLED_ADDR);
  uint8_t err = Wire.endTransmission();
  if (err != 0) {
    s_i2cFailCount++;
    frameHashValid = false;
    Serial.printf("[OLED] I2C frame error (%u, streak=%u)\n", err,
                  s_i2cFailCount);
    if (s_i2cFailCount >= 3) {
      Serial.println("[OLED] Recovering I2C bus after repeated frame errors");
      recoverI2cBus();
      Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
      Wire.setTimeOut(50);
      Wire.setClock(s_activeI2cClockHz);
      s_i2cFailCount = 0;
      powerKnown = false;
      brightnessKnown = false;
    }
    return false;
  }

  s_i2cFailCount = 0;
  lastFrameHash = hsh;
  frameHashValid = true;
  lastPresentAt = now;
  return true;
}

// ---- Brightness and power --------------------------------------------------

// Convert a 0-100 perceived brightness into an SSD1306 contrast value (0-255).
static uint8_t percentToContrast(uint8_t percent) {
  if (percent == 0)
    return 0;

  float x = percent / 100.0f;
  float c = powf(x, FACE_BRIGHTNESS_GAMMA) * 255.0f;
  uint8_t out = (uint8_t)(c + 0.5f);

  if (out < FACE_CONTRAST_MIN)
    out = FACE_CONTRAST_MIN;
  return out;
}

static void setDisplayPowerLocked(bool on) {
  if (!oledOK)
    return;

  uint32_t now = millis();
  bool curPower = displayPowerState.load();
  if (powerKnown && on == curPower && (uint32_t)(now - powerSentAt) < 5000)
    return;

  displayPowerState.store(on);
  powerKnown = true;
  powerSentAt = now;
  display.ssd1306_command(on ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);

  if (on)
    markDisplayDirty();
}

static void setDisplayBrightnessLocked(uint8_t percent) {
  if (!oledOK)
    return;

  if (percent > 100)
    percent = 100;

  uint32_t now = millis();
  uint8_t curBr = currentAppliedBrightness.load();
  bool curPwr = displayPowerState.load();

  // 0% means fully black: turn the panel off rather than leaving pixels faintly
  // lit.
  if (percent == 0) {
    if (!(brightnessKnown && curBr == 0 && !curPwr &&
          (uint32_t)(now - brightnessSentAt) < 5000)) {
      currentAppliedBrightness.store(0);
      brightnessKnown = true;
      brightnessSentAt = now;
      setDisplayPowerLocked(false);
    }
    return;
  }

  // Non-zero brightness requires the panel to be on. This check comes before
  // the cache so a power-off is never left in place by a cached brightness.
  if (!curPwr)
    setDisplayPowerLocked(true);

  // Skip redundant I2C traffic; refresh every 5 s in case the panel reset.
  if (brightnessKnown && percent == curBr &&
      (uint32_t)(now - brightnessSentAt) < 5000)
    return;

  currentAppliedBrightness.store(percent);
  brightnessKnown = true;
  brightnessSentAt = now;

  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(percentToContrast(percent));
}

static void updateDisplayBrightnessModeLocked() {
  uint32_t now = millis();
  if (isRobotTimerRinging()) {
    setDisplayPowerLocked(true);
    setDisplayBrightnessLocked((uint8_t)displayBrightness);
    return;
  }
  uint32_t wakeUntil = circadianTempWakeUntil.load();
  bool isTemporarilyAwake =
      (wakeUntil > 0 && (int32_t)(wakeUntil - now) > 0);
  bool isNight =
      (inCircadianSleep.load() || manualSleep.load()) && !isTemporarilyAwake;

  if (isNight) {
    if (nightMode == NIGHT_SCREEN_OFF) {
      setDisplayPowerLocked(false);
      return;
    }

    setDisplayPowerLocked(true);

    if (nightMode == NIGHT_DIM) {
      setDisplayBrightnessLocked((uint8_t)nightBrightness);
    } else {
      setDisplayBrightnessLocked((uint8_t)displayBrightness);
    }
  } else {
    // Normal daytime or awake face: stays at full configured day brightness.
    setDisplayPowerLocked(true);
    setDisplayBrightnessLocked((uint8_t)displayBrightness);
  }
}

void setDisplayPower(bool on) {
  if (!oledOK)
    return;
  if (!on) {
    s_pendingBrightness.store(-1);
    s_pendingDim.store(false);
  }
  if (!displayLock(80)) {
    s_pendingPower.store(on ? 1 : 0);
    return;
  }
  s_pendingPower.store(-1);
  setDisplayPowerLocked(on);
  displayUnlock();
}

void setDisplayBrightness(uint8_t percent) {
  if (!oledOK)
    return;
  uint8_t clamped = (percent > 100) ? 100 : percent;
  s_pendingDim.store(false);
  if (!displayLock(80)) {
    s_pendingBrightness.store((int)clamped);
    return;
  }
  s_pendingBrightness.store(-1);
  setDisplayBrightnessLocked(clamped);
  displayUnlock();
}

void updateDisplayBrightnessMode() {
  if (!oledOK)
    return;
  s_pendingBrightness.store(-1);
  s_pendingDim.store(false);
  if (!displayLock(80)) {
    s_pendingModeSync.store(true);
    return;
  }
  s_pendingModeSync.store(false);
  s_pendingPower.store(-1);
  updateDisplayBrightnessModeLocked();
  displayUnlock();
}

// ---- Initialization --------------------------------------------------------

static void recoverI2cBus() {
  pinMode(PIN_OLED_SDA, INPUT_PULLUP);
  pinMode(PIN_OLED_SCL, INPUT_PULLUP);
  if (digitalRead(PIN_OLED_SDA) == LOW) {
    pinMode(PIN_OLED_SCL, OUTPUT_OPEN_DRAIN);
    for (int i = 0; i < 9 && digitalRead(PIN_OLED_SDA) == LOW; i++) {
      digitalWrite(PIN_OLED_SCL, LOW);
      delayMicroseconds(5);
      digitalWrite(PIN_OLED_SCL, HIGH);
      delayMicroseconds(5);
    }
    pinMode(PIN_OLED_SCL, INPUT_PULLUP);
  }
}

bool initDisplay() {
  ensureDisplayMutex();
  recoverI2cBus();
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setTimeOut(50);
  uint32_t targetClock = FACE_I2C_CLK_DURING;
  s_activeI2cClockHz = targetClock;
  Wire.setClock(targetClock);

  oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (oledOK && targetClock > 400000UL) {
    // Self-test first frame at high speed
    display.clearDisplay();
    display.display();
    Wire.beginTransmission(OLED_ADDR);
    if (Wire.endTransmission() != 0) {
      oledOK = false;
    }
  }

  if (!oledOK && targetClock > 400000UL) {
    Serial.printf("[OLED] %lu kHz failed, falling back to 400 kHz\n",
                  targetClock / 1000UL);
    display.~Adafruit_SSD1306();
    new (&display) Adafruit_SSD1306(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1,
                                    400000UL, FACE_I2C_CLK_AFTER);
    s_activeI2cClockHz = 400000UL;
    recoverI2cBus();
    Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
    Wire.setTimeOut(50);
    Wire.setClock(400000UL);
    oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
    if (oledOK) {
      Serial.println("[OLED] Fallback to 400 kHz succeeded");
    } else {
      Serial.println("[OLED] Fallback to 400 kHz also failed");
    }
  }

  s_i2cFailCount = 0;
  s_pendingPower.store(-1);
  s_pendingBrightness.store(-1);
  s_pendingDim.store(false);
  s_pendingModeSync.store(false);
  brightnessKnown = false;
  powerKnown = false;
  frameHashValid = false;

  if (oledOK) {
    display.ssd1306_command(SSD1306_SETDISPLAYCLOCKDIV);
    display.ssd1306_command(FACE_OLED_OSC);

    display.ssd1306_command(SSD1306_SETPRECHARGE);
    display.ssd1306_command(FACE_OLED_PRECHARGE);

    display.ssd1306_command(SSD1306_SETVCOMDETECT);
    display.ssd1306_command(FACE_OLED_VCOMH);

    updateDisplayBrightnessMode();
  }

  return oledOK;
}

void setOledDim(bool dim) {
  if (!oledOK)
    return;

  if (dim) {
    if (!displayPowerState.load())
      return;
    if (!displayLock(80)) {
      s_pendingDim.store(true);
      return;
    }
    s_pendingDim.store(false);
    if (displayPowerState.load()) {
      setDisplayBrightnessLocked(FACE_OLED_DIM_PERCENT);
    }
    displayUnlock();
  } else {
    updateDisplayBrightnessMode();
  }
}