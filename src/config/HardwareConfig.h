#pragma once
#include "config/CoreConfig.h"

// ============================================================
// HARDWARE PIN MAP (ESP32-S3 Super Mini)
// ============================================================
#define PIN_TOUCH_TOP 12   // RTC GPIO, deep sleep wakeup
#define PIN_TOUCH_LEFT 10   // Left touch sensor, tap/multi-tap/hold
#define PIN_TOUCH_RIGHT 11  // Right touch sensor, tap/multi-tap/hold
#define PIN_MIC_SD 13
// HI1 NOTE: GPIO43 (U0TXD) and GPIO44 (U0RXD) are ESP32-S3 hardware UART0 pins.
// USB-CDC serial is unaffected, but raw UART0 ROM/boot logs share these pins and
// may garble/vanish. Do NOT rewire in firmware without user hardware decision.
#define PIN_I2S_BCLK 43
#define PIN_I2S_WS 44
#define PIN_AMP_DIN 1
#define PIN_OLED_SDA 2
// HI2 NOTE: GPIO3 is an ESP32-S3 JTAG source strapping pin (sampled at reset).
// Factory default eFuse ignores GPIO3 (uses USB-Serial/JTAG); risk only applies if
// EFUSE_STRAP_JTAG_SEL is burned. Do NOT rewire in firmware without user hardware decision.
#define PIN_OLED_SCL 3
#define PIN_RGB_LED 48     // Built-in WS2812 RGB LED on ESP32-S3

// ---------- Audio Amplifier & Speaker Profile ----------
// 1 = 20x30x5.5mm 8-ohm 2W micro-speaker DSP (420 Hz HPF + 1.2 kHz loudness + 3.0 kHz crisp boost, MAX98357A +15dB)
// 0 = Original 4-ohm 3W full-range speaker profile (flat EQ, 2.6x gain, 0.35 tone peak)
#ifndef SPEAKER_COIN_8OHM_1W
#define SPEAKER_COIN_8OHM_1W 1
#endif

#ifndef SPEAKER_MAX_GAIN
#if SPEAKER_COIN_8OHM_1W
#define SPEAKER_MAX_GAIN 3.60f // Loud crisp output tuned for 20x30x5.5mm 8-ohm 2W + MAX98357A (+15 dB)
#else
#define SPEAKER_MAX_GAIN 2.6f // Master digital makeup gain for 4-ohm 3W / MAX98357A (2.6x = +8.3 dB)
#endif
#endif

// ============================================================
// DISPLAY & AUDIO SPECIFICATIONS
// ============================================================
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C

// 1 = 1.3" SH1106 I2C OLED (page addressing + col offset 2), 0 = 0.96" SSD1306 OLED
#ifndef OLED_DRIVER_SH1106
#define OLED_DRIVER_SH1106 1
#endif

#ifndef SH1106_COL_OFFSET
#define SH1106_COL_OFFSET 2
#endif

#ifndef FACE_I2C_CLK_DURING
#if OLED_DRIVER_SH1106
#define FACE_I2C_CLK_DURING 400000UL
#else
#define FACE_I2C_CLK_DURING 800000UL
#endif
#endif

#define FACE_TWEEN_MS 220
extern std::atomic<int> faceTweenMs;

#define SAMPLE_RATE 16000
#define RECORD_SECONDS 15
#define AUDIO_FRAMES 256
#define MIC_SLOT_OFFSET 0
#define MIC_GAIN 6.5f
#define NOISE_GATE_THRESHOLD 60
constexpr uint32_t TOUCH_BUSY_DISMISS_MIN_MS = 300;

extern int speakerVolume;
extern int micSlot;
extern std::atomic<bool> micSlotLocked;

// ---------- Display Brightness & Eye Skins ----------
enum NightMode { NIGHT_SAME_AS_DAY = 0, NIGHT_DIM = 1, NIGHT_SCREEN_OFF = 2 };
extern int displayBrightness;
extern int nightMode;
extern int nightBrightness;
extern bool idleDimEnabled;
extern std::atomic<EyeSkin> currentEyeSkin;
extern std::atomic<bool> showMouth;

// ---------- RGB LED Settings ----------
extern std::atomic<bool> rgbLedEnabled;
extern std::atomic<uint8_t> rgbLedBrightness;

// ---------- Wake Word Settings ----------
enum WakeWordModelType : uint8_t {
  WAKE_WORD_ALEXA = 0,
  WAKE_WORD_HEY_KIWI = 1,
  WAKE_WORD_KIWI = 2,
  WAKE_WORD_HEY_KIWI_V4 = 3,
  WAKE_WORD_HEY_KIWI_V6 = 4
};
extern std::atomic<bool> wakeWordEnabled;
extern float wakeWordCutoff;
extern uint8_t wakeWordModel;
extern float wakeWordGain;
extern bool wakeWordSpikeTrigger;

// ============================================================
// TOUCH TIMING & GESTURE MAPPING
// ============================================================
constexpr uint32_t TOUCH_DEBOUNCE = 30;
constexpr uint32_t TOUCH_TOP_MIN_DEBOUNCE_MS = 65; // Minimum effective press debounce on PIN_TOUCH_TOP (RF/amp glitch guard)
constexpr uint32_t TOUCH_LEFT_DEFAULT_DEBOUNCE_MS = 65;
constexpr uint32_t TOUCH_RIGHT_DEFAULT_DEBOUNCE_MS = 50; // Right sensor is physically less sensitive; keep <= centre
constexpr uint32_t TOUCH_DEBOUNCE_MAX_MS = 200;
constexpr uint32_t TOUCH_CLOCK_MS = 1500;
constexpr uint32_t TOUCH_HOLD_TOP_MS = 1000;
constexpr uint32_t TICKLE_COOLDOWN_MS = 6000;
constexpr uint32_t CIRCADIAN_TEMP_WAKE_MS = 120000;
constexpr uint32_t SLEEP_HOLD_MS = 5000;
constexpr uint32_t POWER_OFF_HOLD_MS = 8000;
constexpr uint32_t POWER_ON_HOLD_MS = 2500;
constexpr uint32_t POWER_ON_RELEASE_GRACE_MS = 100;
constexpr uint32_t POWER_OFF_RELEASE_WAIT_MAX_MS = 30000;
constexpr uint32_t MANUAL_LIGHT_SLEEP_MAX_MIN = 15;
constexpr uint32_t FACE_FRAME_MS_ACTIVE = 25;
constexpr uint32_t FACE_FRAME_MS_IDLE = 50;

extern int touchDebounceMs;
extern int touchLeftDebounceMs;
extern int touchRightDebounceMs;
extern bool touchTopEnabled;
extern bool touchLeftEnabled;
extern bool touchRightEnabled;
extern int touchDoubleTapWindowMs;
extern bool touchFeedbackSound;
extern bool yawnSound;
extern TouchAction touchActTopTap;
extern TouchAction touchActTopDbl;
extern TouchAction touchActTopTpl;
extern TouchAction touchActTopHold;
extern TouchAction touchActLeftTap;
extern TouchAction touchActLeftDbl;
extern TouchAction touchActLeftTpl;
extern TouchAction touchActLeftHold;
extern TouchAction touchActRightTap;
extern TouchAction touchActRightDbl;
extern TouchAction touchActRightTpl;
extern TouchAction touchActRightHold;

TouchAction parseTouchAction(const String &s, TouchAction def);
String touchActionToString(TouchAction a);
