#pragma once
#include <Arduino.h>
#include <atomic>
#include <atomic>

class Adafruit_SSD1306;

extern Adafruit_SSD1306 display;
extern bool oledOK;

bool initDisplay();
void setOledDim(bool dim);
void setDisplayBrightness(uint8_t percent);
void setDisplayPower(bool on);
void updateDisplayBrightnessMode();

// Pushes the framebuffer to the OLED. Identical consecutive frames are skipped
// (saves I2C time, which keeps animation and audio smoother). Pass force=true
// for one-shot screens. A safety refresh is still sent about once per second.
bool presentDisplay(bool force = false);

// Call when something other than presentDisplay() has drawn to the panel
// (e.g. the animation engine) so the next frame is always sent.
void markDisplayDirty();

bool displayLock(uint32_t waitMs = 50);
void displayUnlock();
void flushPendingDisplayControlsLocked();
uint32_t getDisplayI2cClockHz();
extern std::atomic<uint32_t> gPerfMaxTickFaceMs;
extern std::atomic<uint32_t> gPerfMaxRenderMs;
extern std::atomic<uint32_t> gPerfMaxPushMs;
extern std::atomic<uint32_t> gPerfMaxFrameGapMs;
extern std::atomic<uint32_t> gPerfLastRenderMs;
extern std::atomic<uint32_t> gPerfLastPushMs;
extern std::atomic<uint8_t> s_lastDirtyPages;
extern std::atomic<uint32_t> gPerfI2cErrTotal;
extern std::atomic<uint32_t> gPerfDisplayLockFails;
extern std::atomic<uint32_t> gPerfWakeConnectMaxGapMs;
extern std::atomic<uint32_t> gPerfWakeConnectMaxTickMs;
void oledServiceDeferredRecovery();
bool copyOledMirrorFrame(uint8_t *dst, size_t maxLen, uint32_t *outGen = nullptr,
                         uint32_t clientGen = 0, bool *outUnchanged = nullptr);
void beginScreenTransition(int8_t dir = 1);
bool isScreenTransitionActive();

class DisplayLockGuard {
public:
  explicit DisplayLockGuard(uint32_t waitMs = 80)
      : locked_(displayLock(waitMs)) {}
  ~DisplayLockGuard() {
    if (locked_)
      displayUnlock();
  }
  DisplayLockGuard(const DisplayLockGuard &) = delete;
  DisplayLockGuard &operator=(const DisplayLockGuard &) = delete;
  bool locked() const { return locked_; }

private:
  bool locked_;
};

extern std::atomic<bool> displayPowerState;
extern std::atomic<uint8_t> currentAppliedBrightness;