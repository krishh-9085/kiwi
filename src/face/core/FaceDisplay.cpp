#include "face/core/FaceDisplay.h"
#include "core/KiwiLog.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "core/PsramUtils.h"
#include "web/server/WebPortal.h"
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

// Oscillator / clock divide (0x80 = nominal ~100Hz with full row charge time on SH1106, 0xF0 = fast SSD1306).
#ifndef FACE_OLED_OSC
#if OLED_DRIVER_SH1106
#define FACE_OLED_OSC 0x80
#else
#define FACE_OLED_OSC 0xF0
#endif
#endif

// Perceptual gamma for the brightness -> contrast mapping. SH1106 segment
// current tracks closer to ~1.45f perceptually, whereas SSD1306 uses ~2.2f.
#ifndef FACE_BRIGHTNESS_GAMMA
#if OLED_DRIVER_SH1106
#define FACE_BRIGHTNESS_GAMMA 1.45f
#else
#define FACE_BRIGHTNESS_GAMMA 2.2f
#endif
#endif

// Lowest non-zero contrast so dimmed pixels stay above the SH1106 diode knee
// without patchy shadows on wide solid eye rows.
#ifndef FACE_CONTRAST_MIN
#if OLED_DRIVER_SH1106
#define FACE_CONTRAST_MIN 22
#else
#define FACE_CONTRAST_MIN 2
#endif
#endif

// VCOMH deselect level (0xDB).
#ifndef FACE_OLED_VCOMH
#if OLED_DRIVER_SH1106
#define FACE_OLED_VCOMH 0x35
#else
#define FACE_OLED_VCOMH 0x30
#endif
#endif

// Pre-charge period (0xD9): 0xF2 = 2-DCLK discharge + 15-DCLK full pre-charge on SH1106
// (maximizes uniformity on wide white lower-eye rows without 0xF1 1-DCLK crosstalk).
#ifndef FACE_OLED_PRECHARGE
#if OLED_DRIVER_SH1106
#define FACE_OLED_PRECHARGE 0xF2
#else
#define FACE_OLED_PRECHARGE 0xF1
#endif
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
static std::atomic<bool> s_pendingI2cRecovery{false};
static std::atomic<uint8_t> s_i2cErrStreak{0};
static uint32_t s_lastI2cRecoveryAt = 0;
static uint32_t s_lastI2cLogAt = 0;
static std::atomic<uint32_t> s_i2cLoggedErrTotal{0};
static std::atomic<int> s_pendingPower{-1};       // -1=none, 0=off, 1=on
static std::atomic<int> s_pendingBrightness{-1};  // -1=none, 0..100
static std::atomic<bool> s_pendingDim{false};
static std::atomic<bool> s_pendingModeSync{false};
static portMUX_TYPE s_oledMirrorMux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t *s_oledMirrorBuf[2] = {nullptr, nullptr};
static uint8_t s_oledMirrorIdx = 0;
static uint32_t s_oledMirrorGen = 1;
static constexpr size_t kOledMirrorBytes =
    ((size_t)SCREEN_WIDTH * (size_t)SCREEN_HEIGHT) / 8;
static uint8_t *s_transOldBuf = nullptr;
static bool s_transActive = false;
static uint32_t s_transStartAt = 0;
static int8_t s_transDir = 1;
static constexpr uint32_t kScreenTransMs = 240UL;

static void recoverI2cBus();
static void setDisplayPowerLocked(bool on);
static void setDisplayBrightnessLocked(uint8_t percent);
static void updateDisplayBrightnessModeLocked();

#if OLED_DRIVER_SH1106
static uint8_t s_sh1106ShadowBuf[kOledMirrorBytes];
static bool s_sh1106ShadowValid = false;

static bool sh1106WriteCmdList(const uint8_t *cmds, size_t len) {
  size_t off = 0;
  while (off < len) {
    size_t chunk = len - off;
    if (chunk > 30)
      chunk = 30;
    Wire.beginTransmission(OLED_ADDR);
    Wire.write((uint8_t)0x00); // Co=0, D/C#=0 (command stream)
    Wire.write(cmds + off, chunk);
    if (Wire.endTransmission() != 0)
      return false;
    off += chunk;
  }
  return true;
}

static bool clearSh1106Gdram() {
  uint8_t zeros[66];
  memset(zeros, 0, sizeof(zeros));
  for (uint8_t page = 0; page < 8; page++) {
    const uint8_t posCmds[3] = {(uint8_t)(0xB0 | page), 0x00, 0x10};
    if (!sh1106WriteCmdList(posCmds, sizeof(posCmds)))
      return false;
    for (int half = 0; half < 2; half++) {
      Wire.beginTransmission(OLED_ADDR);
      Wire.write((uint8_t)0x40);
      Wire.write(zeros, sizeof(zeros)); // Clear all 132 SH1106 columns
      if (Wire.endTransmission() != 0)
        return false;
    }
  }
  s_sh1106ShadowValid = false;
  return true;
}

static bool initSh1106Panel() {
  const uint8_t initCmds[] = {
      0xAE,                                // Display OFF
      0xD5, (uint8_t)FACE_OLED_OSC,        // Display clock divide / oscillator
      0xA8, 0x3F,                          // Multiplex ratio = 64
      0xD3, 0x00,                          // Display offset = 0
      0x40,                                // Display start line = 0
      0xAD, 0x8B,                          // Internal DC-DC charge pump ON
      0x33,                                // Charge pump VPP 9.0V (prevents sag on wide solid eye rows)
      0xA1,                                // Segment remap (normal X)
      0xC8,                                // COM scan direction (normal Y)
      0xDA, 0x12,                          // COM pins hardware config (128x64)
      0x81, 0xCF,                          // Default contrast
      0xD9, (uint8_t)FACE_OLED_PRECHARGE,  // Pre-charge period
      0xDB, (uint8_t)FACE_OLED_VCOMH,      // VCOMH deselect level
      0xA4,                                // Resume display from RAM
      0xA6,                                // Normal (non-inverted) display
  };
  if (!sh1106WriteCmdList(initCmds, sizeof(initCmds)))
    return false;
  if (!clearSh1106Gdram())
    return false;
  const uint8_t onCmd = 0xAF; // Display ON
  return sh1106WriteCmdList(&onCmd, 1);
}

std::atomic<uint32_t> gPerfMaxTickFaceMs{0};
std::atomic<uint32_t> gPerfMaxRenderMs{0};
std::atomic<uint32_t> gPerfMaxPushMs{0};
std::atomic<uint32_t> gPerfMaxFrameGapMs{0};
std::atomic<uint32_t> gPerfLastRenderMs{0};
std::atomic<uint32_t> gPerfLastPushMs{0};
std::atomic<uint8_t> s_lastDirtyPages{0};
std::atomic<uint32_t> gPerfI2cErrTotal{0};
std::atomic<uint32_t> gPerfDisplayLockFails{0};
std::atomic<uint32_t> gPerfWakeConnectMaxGapMs{0};
std::atomic<uint32_t> gPerfWakeConnectMaxTickMs{0};

static bool pushSh1106Frame(const uint8_t *buf, bool forceFull) {
  if (!buf)
    return false;
  const uint8_t colLo = (uint8_t)(SH1106_COL_OFFSET & 0x0F);
  const uint8_t colHi = (uint8_t)(0x10 | ((SH1106_COL_OFFSET >> 4) & 0x0F));
  const uint8_t pages = (uint8_t)((SCREEN_HEIGHT + 7) / 8);
  bool anchored = false;
  uint8_t dirtyPages = 0;

  for (uint8_t page = 0; page < pages; page++) {
    const size_t pageOffset = (size_t)page * SCREEN_WIDTH;
    const uint8_t *row = buf + pageOffset;
    uint8_t *shadowRow = s_sh1106ShadowBuf + pageOffset;
    int first = 0;
    int last = SCREEN_WIDTH - 1;
    if (!forceFull && s_sh1106ShadowValid) {
      while (first < SCREEN_WIDTH && row[first] == shadowRow[first])
        first++;
      if (first >= SCREEN_WIDTH)
        continue;
      while (last > first && row[last] == shadowRow[last])
        last--;
    }
    dirtyPages++;
    if (!anchored) {
      const uint8_t anchorCmds[3] = {0x40, 0xD3, 0x00};
      if (!sh1106WriteCmdList(anchorCmds, sizeof(anchorCmds))) {
        s_sh1106ShadowValid = false;
        return false;
      }
      anchored = true;
    }

    const uint8_t colStart = (uint8_t)(SH1106_COL_OFFSET + first);
    const uint8_t posCmds[3] = {(uint8_t)(0xB0 | page),
                                (uint8_t)(colStart & 0x0F),
                                (uint8_t)(0x10 | ((colStart >> 4) & 0x0F))};
    if (!sh1106WriteCmdList(posCmds, sizeof(posCmds))) {
      s_sh1106ShadowValid = false;
      return false;
    }

    size_t off = (size_t)first;
    const size_t endOff = (size_t)last + 1;
    while (off < endOff) {
      size_t chunk = endOff - off;
      if (chunk > 64)
        chunk = 64;
      Wire.beginTransmission(OLED_ADDR);
      Wire.write((uint8_t)0x40); // Co=0, D/C#=1 (RAM data stream)
      Wire.write(row + off, chunk);
      if (Wire.endTransmission() != 0) {
        s_sh1106ShadowValid = false;
        return false;
      }
      off += chunk;
    }
    memcpy(shadowRow + first, row + first, endOff - (size_t)first);
  }
  s_lastDirtyPages.store(dirtyPages, std::memory_order_relaxed);
  s_sh1106ShadowValid = true;
  return true;
}
#endif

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

void markDisplayDirty() {
  frameHashValid = false;
#if OLED_DRIVER_SH1106
  s_sh1106ShadowValid = false;
#endif
}

static std::atomic<bool> s_i2cRecoveryActive{false};
static std::atomic<uint32_t> s_i2cRecoverySkipLogAt{0};

bool presentDisplay(bool force) {
  if (!oledOK)
    return false;
  if (otaInProgress && !force)
    return false;
  // Single-owner I2C bus discipline (H28): skip frame push while deferred recovery owns the bus.
  if (s_i2cRecoveryActive.load(std::memory_order_acquire)) {
    uint32_t nowMs = millis();
    uint32_t lastLog = s_i2cRecoverySkipLogAt.load(std::memory_order_relaxed);
    if ((uint32_t)(nowMs - lastLog) >= 1000UL) {
      s_i2cRecoverySkipLogAt.store(nowMs, std::memory_order_relaxed);
      kiwiLogPrint(LOG_LEVEL_WARN, "!", "OLED", "\x1b[33m",
                   "Frame skipped during I2C recovery");
    }
    return false;
  }

  DisplayLockGuard lock(20);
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

  if (s_transActive) {
    uint32_t el = now - s_transStartAt;
    if (force || bannerActive || el >= kScreenTransMs || !s_transOldBuf) {
      s_transActive = false;
    } else if (n == kOledMirrorBytes) {
      // Smooth horizontal smartwatch-style card slide (cubic ease-out)
      float t = (float)el / (float)kScreenTransMs;
      if (t < 0.0f)
        t = 0.0f;
      else if (t > 1.0f)
        t = 1.0f;
      float inv = 1.0f - t;
      float e = 1.0f - inv * inv * inv;
      int dx = (int)lroundf(e * (float)SCREEN_WIDTH);
      if (dx < 0)
        dx = 0;
      else if (dx > SCREEN_WIDTH)
        dx = SCREEN_WIDTH;

      uint8_t newRow[SCREEN_WIDTH];
      for (int p = 0; p < 8; p++) {
        size_t rowOff = (size_t)p * (size_t)SCREEN_WIDTH;
        uint8_t *dst = buf + rowOff;
        const uint8_t *oldRow = s_transOldBuf + rowOff;
        memcpy(newRow, dst, SCREEN_WIDTH);

        if (s_transDir >= 0) {
          int seam = SCREEN_WIDTH - dx;
          if (seam > 0)
            memcpy(dst, oldRow + dx, (size_t)seam);
          if (dx > 0)
            memcpy(dst + seam, newRow, (size_t)dx);
          if (seam > 1 && seam < SCREEN_WIDTH - 1) {
            dst[seam - 1] = 0x00;
            dst[seam] = 0x00;
          }
        } else {
          int seam = dx;
          if (seam > 0)
            memcpy(dst, newRow + (SCREEN_WIDTH - seam), (size_t)seam);
          if (SCREEN_WIDTH - seam > 0)
            memcpy(dst + seam, oldRow, (size_t)(SCREEN_WIDTH - seam));
          if (seam > 1 && seam < SCREEN_WIDTH - 1) {
            dst[seam - 1] = 0x00;
            dst[seam] = 0x00;
          }
        }
      }
    }
  }

#if FACE_SKIP_IDENTICAL_FRAMES
  uint32_t hsh = 2166136261u; // FNV-1a
  for (size_t i = 0; i < n; i++) {
    hsh ^= buf[i];
    hsh *= 16777619u;
  }

  bool unchanged = frameHashValid && (hsh == lastFrameHash);
  if (!force && !s_transActive && unchanged && (uint32_t)(now - lastPresentAt) < 1000)
    return false;
#else
  uint32_t hsh = 0;
#endif

#if OLED_DRIVER_SH1106
  // Only push full 8-page frame when forced or shadow invalid; unchanged
  // heartbeats use dirty-page comparison without re-sending all 1,024 B.
  bool fullRefresh = force || !s_sh1106ShadowValid;
  Wire.setClock(s_activeI2cClockHz);
  uint32_t pushStartMs = millis();
  bool i2cOk = pushSh1106Frame(buf, fullRefresh);
  uint32_t pushDur = (uint32_t)(millis() - pushStartMs);
  gPerfLastPushMs.store(pushDur, std::memory_order_relaxed);
  if (pushDur > gPerfMaxPushMs.load(std::memory_order_relaxed)) {
    gPerfMaxPushMs.store(pushDur, std::memory_order_relaxed);
  }
  if (pushDur > 100UL) {
    static uint32_t s_lastSlowPushWarnAt = 0;
    uint32_t nowW = millis();
    if ((uint32_t)(nowW - s_lastSlowPushWarnAt) >= 1000UL) {
      s_lastSlowPushWarnAt = nowW;
      Serial.printf("[OLED] WARN: slow frame push=%lums (cpu=%luMHz i2c=%luHz full=%d cause=i2c_or_preempt)\n",
                    (unsigned long)pushDur, (unsigned long)getCpuFrequencyMhz(),
                    (unsigned long)Wire.getClock(), fullRefresh ? 1 : 0);
    }
  }
  if (!i2cOk) {
    s_i2cFailCount++;
    s_i2cErrStreak.store(s_i2cFailCount, std::memory_order_relaxed);
    gPerfI2cErrTotal.fetch_add(1, std::memory_order_relaxed);
    frameHashValid = false;
    s_sh1106ShadowValid = false;
    if (s_i2cFailCount >= 3) {
      s_pendingI2cRecovery.store(true, std::memory_order_release);
    }
    return false;
  }
#else
  uint32_t pushStartMs = millis();
  // Keep SSD1306 vertical start line & display offset anchored at 0 so the
  // top rows can never wrap/scroll into the bottom area of the panel.
  display.ssd1306_command(SSD1306_SETSTARTLINE | 0x00);
  display.ssd1306_command(SSD1306_SETDISPLAYOFFSET);
  display.ssd1306_command(0x00);
  display.display();

  Wire.beginTransmission(OLED_ADDR);
  uint8_t err = Wire.endTransmission();
  uint32_t pushDur = (uint32_t)(millis() - pushStartMs);
  gPerfLastPushMs.store(pushDur, std::memory_order_relaxed);
  if (pushDur > gPerfMaxPushMs.load(std::memory_order_relaxed)) {
    gPerfMaxPushMs.store(pushDur, std::memory_order_relaxed);
  }
  if (err != 0) {
    s_i2cFailCount++;
    s_i2cErrStreak.store(s_i2cFailCount, std::memory_order_relaxed);
    gPerfI2cErrTotal.fetch_add(1, std::memory_order_relaxed);
    frameHashValid = false;
    if (s_i2cFailCount >= 3) {
      s_pendingI2cRecovery.store(true, std::memory_order_release);
    }
    return false;
  }
#endif

  s_i2cFailCount = 0;
  s_i2cErrStreak.store(0, std::memory_order_relaxed);
#if FACE_SKIP_IDENTICAL_FRAMES
  lastFrameHash = hsh;
  frameHashValid = true;
#else
  (void)hsh;
  frameHashValid = false;
#endif
  lastPresentAt = now;
  if (s_oledMirrorBuf[0] && s_oledMirrorBuf[1] && n == kOledMirrorBytes) {
    uint8_t curIdx = s_oledMirrorIdx;
    uint8_t nextIdx = curIdx ^ 1U;
    if (memcmp(s_oledMirrorBuf[curIdx], buf, kOledMirrorBytes) != 0) {
      memcpy(s_oledMirrorBuf[nextIdx], buf, kOledMirrorBytes);
      portENTER_CRITICAL(&s_oledMirrorMux);
      s_oledMirrorIdx = nextIdx;
      s_oledMirrorGen++;
      if (s_oledMirrorGen == 0)
        s_oledMirrorGen = 1;
      portEXIT_CRITICAL(&s_oledMirrorMux);
    }
  }
  return true;
}

bool copyOledMirrorFrame(uint8_t *dst, size_t maxLen, uint32_t *outGen,
                         uint32_t clientGen, bool *outUnchanged) {
  if (outUnchanged)
    *outUnchanged = false;
  if (!oledOK || !dst || maxLen < kOledMirrorBytes)
    return false;
  bool displayOn = displayPowerState.load();
  for (int attempt = 0; attempt < 2; attempt++) {
    portENTER_CRITICAL(&s_oledMirrorMux);
    uint8_t idx = s_oledMirrorIdx;
    uint32_t rawGen = s_oledMirrorGen;
    portEXIT_CRITICAL(&s_oledMirrorMux);

    uint32_t curGen = (rawGen << 1) | (displayOn ? 1U : 0U);
    if (curGen == 0)
      curGen = 1;
    if (outGen)
      *outGen = curGen;
    if (clientGen != 0 && clientGen == curGen) {
      if (outUnchanged)
        *outUnchanged = true;
      return true;
    }
    if (!displayOn || !s_oledMirrorBuf[idx]) {
      memset(dst, 0, kOledMirrorBytes);
      return true;
    }
    memcpy(dst, s_oledMirrorBuf[idx], kOledMirrorBytes);

    portENTER_CRITICAL(&s_oledMirrorMux);
    uint32_t checkGen = s_oledMirrorGen;
    portEXIT_CRITICAL(&s_oledMirrorMux);
    if (checkGen == rawGen) {
      return true;
    }
  }
  return false;
}

void oledServiceDeferredRecovery() {
  uint32_t now = millis();
  uint32_t total = gPerfI2cErrTotal.load(std::memory_order_relaxed);
  uint32_t prevLogged = s_i2cLoggedErrTotal.load(std::memory_order_relaxed);
  if (total != prevLogged && (uint32_t)(now - s_lastI2cLogAt) >= 1000UL) {
    s_lastI2cLogAt = now;
    s_i2cLoggedErrTotal.store(total, std::memory_order_relaxed);
    uint8_t streak = s_i2cErrStreak.load(std::memory_order_relaxed);
    kiwiLogPrint(LOG_LEVEL_WARN, "!", "OLED", "\x1b[33m",
                 "I2C frame error streak=%u total=%lu",
                 (unsigned)streak, (unsigned long)total);
  }

  if (!s_pendingI2cRecovery.load(std::memory_order_acquire))
    return;
  if (s_lastI2cRecoveryAt != 0 &&
      (uint32_t)(now - s_lastI2cRecoveryAt) < 5000UL)
    return;

  s_pendingI2cRecovery.store(false, std::memory_order_release);
  s_lastI2cRecoveryAt = now;
  // Single-owner I2C bus discipline (H28): block presentDisplay() for the entire recovery sequence.
  s_i2cRecoveryActive.store(true, std::memory_order_release);
  kiwiLogPrint(LOG_LEVEL_WARN, "!", "OLED", "\x1b[33m",
               "Recovering I2C bus (deferred)");

  // Bit-bang SCL and clear panel GDRAM while presentDisplay() is gated by s_i2cRecoveryActive
  recoverI2cBus();
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setTimeOut(12);
  Wire.setClock(s_activeI2cClockHz);
#if OLED_DRIVER_SH1106
  clearSh1106Gdram();
#endif

  // Brief locked slice (<10ms) only for final panel init commands and state reset
  if (displayLock(10)) {
#if OLED_DRIVER_SH1106
    const uint8_t initCmds[] = {
        0xAE, 0xD5, (uint8_t)FACE_OLED_OSC, 0xA8, 0x3F, 0xD3, 0x00, 0x40,
        0xAD, 0x8B, 0x33, 0xA1, 0xC8, 0xDA, 0x12, 0x81, 0xCF,
        0xD9, (uint8_t)FACE_OLED_PRECHARGE, 0xDB, (uint8_t)FACE_OLED_VCOMH,
        0xA4, 0xA6, 0xAF,
    };
    sh1106WriteCmdList(initCmds, sizeof(initCmds));
    s_sh1106ShadowValid = false;
#endif
    s_i2cFailCount = 0;
    s_i2cErrStreak.store(0, std::memory_order_relaxed);
    powerKnown = false;
    brightnessKnown = false;
    frameHashValid = false;
    // H29: immediately reapply desired power/brightness inside displayLock so night/dim mode holds
    updateDisplayBrightnessModeLocked();
    markDisplayDirty();
    displayUnlock();
    Serial.println("[OLED] I2C recovery done, brightness restored");
  }
  s_i2cRecoveryActive.store(false, std::memory_order_release);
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

  bool cmdOk = true;
#if OLED_DRIVER_SH1106
  if (on) {
    const uint8_t wakeCmds[4] = {0xAD, 0x8B, 0x33, 0xAF};
    cmdOk = sh1106WriteCmdList(wakeCmds, sizeof(wakeCmds));
  } else {
    const uint8_t offCmd = 0xAE;
    cmdOk = sh1106WriteCmdList(&offCmd, 1);
  }
#else
  display.ssd1306_command(on ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);
#endif

  if (cmdOk) {
    displayPowerState.store(on);
    powerKnown = true;
    powerSentAt = now;
    if (on)
      markDisplayDirty();
  } else {
    powerKnown = false;
  }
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

  bool cmdOk = true;
#if OLED_DRIVER_SH1106
  const uint8_t brCmds[2] = {0x81, percentToContrast(percent)};
  cmdOk = sh1106WriteCmdList(brCmds, sizeof(brCmds));
#else
  display.ssd1306_command(SSD1306_SETCONTRAST);
  display.ssd1306_command(percentToContrast(percent));
#endif
  if (cmdOk) {
    currentAppliedBrightness.store(percent);
    brightnessKnown = true;
    brightnessSentAt = now;
  } else {
    brightnessKnown = false;
  }
}

static void updateDisplayBrightnessModeLocked() {
  uint32_t now = millis();
  if (isRobotTimerRinging() || isReminderRinging() || showReminderScreen ||
      showWeatherScreen) {
    setDisplayPowerLocked(true);
    setDisplayBrightnessLocked((uint8_t)displayBrightness);
    return;
  }
  uint32_t wakeUntil = circadianTempWakeUntil.load();
  bool isTemporarilyAwake =
      (wakeUntil > 0 && (int32_t)(wakeUntil - now) > 0);
  bool isNight =
      (inCircadianSleep.load() || manualSleep.load()) && !isTemporarilyAwake;

  if (showClockScreen) {
    // H44: clock screen brightness handled here on open/close/mode transitions
    setDisplayPowerLocked(true);
    if (isNight) {
      int clkNight = (nightBrightness > 0) ? min((int)nightBrightness, 20) : 10;
      setDisplayBrightnessLocked((uint8_t)clkNight);
    } else {
      setDisplayBrightnessLocked((uint8_t)displayBrightness);
    }
    return;
  }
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
  Wire.setTimeOut(12);
  uint32_t targetClock = FACE_I2C_CLK_DURING;
  s_activeI2cClockHz = targetClock;
  Wire.setClock(targetClock);

  oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR, false, false);
#if OLED_DRIVER_SH1106
  if (oledOK) {
    display.clearDisplay();
    oledOK = initSh1106Panel();
  }
#else
  if (oledOK && targetClock > 400000UL) {
    // Self-test first frame at high speed
    display.clearDisplay();
    display.display();
    Wire.beginTransmission(OLED_ADDR);
    if (Wire.endTransmission() != 0) {
      oledOK = false;
    }
  }
#endif

  if (!oledOK && targetClock > 400000UL) {
    Serial.printf("[OLED] %lu kHz failed, falling back to 400 kHz\n",
                  targetClock / 1000UL);
    display.~Adafruit_SSD1306();
    new (&display) Adafruit_SSD1306(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1,
                                    400000UL, 400000UL);
    s_activeI2cClockHz = 400000UL;
    recoverI2cBus();
    Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
    Wire.setTimeOut(12);
    Wire.setClock(400000UL);
    oledOK = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR, false, false);
#if OLED_DRIVER_SH1106
    if (oledOK) {
      display.clearDisplay();
      oledOK = initSh1106Panel();
    }
#endif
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
#if OLED_DRIVER_SH1106
  s_sh1106ShadowValid = false;
#endif

  if (oledOK) {
    if (!s_oledMirrorBuf[0]) {
      s_oledMirrorBuf[0] = (uint8_t *)kiwiPsramCalloc(1, kOledMirrorBytes);
    }
    if (!s_oledMirrorBuf[1]) {
      s_oledMirrorBuf[1] = (uint8_t *)kiwiPsramCalloc(1, kOledMirrorBytes);
    }
    if (!s_transOldBuf) {
      s_transOldBuf = (uint8_t *)kiwiPsramCalloc(1, kOledMirrorBytes);
    }
#if !OLED_DRIVER_SH1106
    display.ssd1306_command(SSD1306_SETDISPLAYCLOCKDIV);
    display.ssd1306_command(FACE_OLED_OSC);

    display.ssd1306_command(SSD1306_SETPRECHARGE);
    display.ssd1306_command(FACE_OLED_PRECHARGE);

    display.ssd1306_command(SSD1306_SETVCOMDETECT);
    display.ssd1306_command(FACE_OLED_VCOMH);
#endif

    markDisplayDirty();
    updateDisplayBrightnessMode();
  }

  return oledOK;
}

void beginScreenTransition(int8_t dir) {
  if (!oledOK || !s_transOldBuf)
    return;
  markDisplayDirty();
  uint8_t *buf = display.getBuffer();
  if (!buf)
    return;
  memcpy(s_transOldBuf, buf, kOledMirrorBytes);
  s_transDir = (dir >= 0) ? 1 : -1;
  s_transStartAt = millis();
  s_transActive = true;
}

bool isScreenTransitionActive() {
  // H58: strictly side-effect-free query (no state mutation inside getter)
  if (!s_transActive)
    return false;
  return (uint32_t)(millis() - s_transStartAt) < kScreenTransMs;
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