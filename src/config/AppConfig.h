#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>

// ============================================================
// FIRMWARE VERSION CONFIGURATION
// ============================================================
#define FIRMWARE_VERSION "v2.0"
extern const char *FIRMWARE_VER;

// ============================================================
// BOOT TIMING & DIAGNOSTICS
// ============================================================
#ifndef BOOT_SERIAL_WAIT_MS
#define BOOT_SERIAL_WAIT_MS 0 // set to 2000 when debugging over USB
#endif

#ifndef BOOT_TIMING_LOG
#define BOOT_TIMING_LOG 0
#endif

#if BOOT_TIMING_LOG
extern uint32_t bootSetupEnterAt;
#endif

// ============================================================
// HARDWARE PIN MAP (ESP32-S3 Super Mini)
// ============================================================
#define PIN_TOUCH_LEFT 4   // Old C3: 10 -> S3 Pin: 4
#define PIN_TOUCH_RIGHT 5  // Old C3: 20 -> S3 Pin: 5
#define PIN_TOUCH_TOP 12   // Old C3: 3  -> S3 Pin: 12 (RTC GPIO, deep sleep wakeup)
#define PIN_MIC_SD 13      // Old C3: 4  -> S3 Pin: 13
#define PIN_I2S_BCLK 43    // Old C3: 5  -> S3 TX (GPIO 43)
#define PIN_I2S_WS 44      // Old C3: 6  -> S3 RX (GPIO 44)
#define PIN_AMP_DIN 1      // Old C3: 7  -> S3 Pin: 1
#define PIN_OLED_SDA 2     // Old C3: 8  -> S3 Pin: 2
#define PIN_OLED_SCL 3     // Old C3: 9  -> S3 Pin: 3
#define PIN_RGB_LED 48     // Built-in WS2812 RGB LED on ESP32-S3

// 0 = Single Top Head sensor only (GPIO 12); disables polling of unplugged L/R cheek pins (GPIO 4/5)
#ifndef ENABLE_CHEEK_SENSORS
#define ENABLE_CHEEK_SENSORS 0
#endif

// ---------- Audio Amplifier & Speaker Profile ----------
// 1 = Coin-size 8-ohm 1W crisp-voice DSP (350 Hz HPF + 450 Hz de-mud + 3.2 kHz crisp boost, calibrated for MAX98357A +15dB)
// 0 = Original 4-ohm 3W full-range speaker profile (flat EQ, 2.6x gain, 0.35 tone peak)
#ifndef SPEAKER_COIN_8OHM_1W
#define SPEAKER_COIN_8OHM_1W 1
#endif

#ifndef SPEAKER_MAX_GAIN
#if SPEAKER_COIN_8OHM_1W
#define SPEAKER_MAX_GAIN 3.40f // Clean digital makeup gain calibrated for 8-ohm 1W + MAX98357A GAIN->GND (+15 dB) without rail clipping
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

// Standard 1.3" SH1106 maps 128 visible columns inside 132-col GDRAM starting at col 2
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

#define TZ_OFFSET_SEC (5 * 3600 + 30 * 60) // IST (UTC +5:30)
#define TZ_DST_SEC 0
extern const char *NTP_SERVER_1;
extern const char *NTP_SERVER_2;

#define SAMPLE_RATE 16000
#define RECORD_SECONDS 7
#define AUDIO_FRAMES 256
#define MIC_SLOT_OFFSET 0
#define MIC_GAIN 4.5f
#define UPLOAD_BATCH 1024
#define LLM_MAX_TOKENS 3072
#define TTS_MAX_CHARS 1200
#define NOISE_GATE_THRESHOLD 60
#define SOUND_REACT_ACTIVE_LEVEL 0.05f
#define SOUND_REACT_GAIN 1.0f
#define SOUND_REACT_MAX_OPEN 3

// ---------- Streaming TTS & Latency Optimization ----------
#ifndef LLM_STREAM_TTS
#define LLM_STREAM_TTS 1 // 1 = Overlapped PSRAM sentence-streaming TTS (1-2s first audio, 0ms chunk gap)
#endif
#ifndef STREAM_TTS_MIN_MAX_ALLOC
#define STREAM_TTS_MIN_MAX_ALLOC 16000 // ESP32-S3 dual-core optimized (was 45000)
#endif

// ============================================================
// TOUCH TIMING CONSTANTS
// ============================================================
constexpr uint32_t TOUCH_DEBOUNCE = 30;
constexpr uint32_t TOUCH_HOLD_MS = 1500;
constexpr uint32_t TOUCH_TAP_MAX_MS = TOUCH_HOLD_MS;
constexpr uint32_t TOUCH_CLOCK_MS = 1500;
constexpr uint32_t TOUCH_HOLD_TOP_MS = 1500;
constexpr uint32_t TICKLE_CHEEK_WINDOW_MS = 1000;
constexpr uint32_t TICKLE_COOLDOWN_MS = 6000;
constexpr uint32_t DUAL_CHEEK_HOLD_MS = 600;
constexpr uint32_t CIRCADIAN_TEMP_WAKE_MS = 120000;
constexpr uint32_t SLEEP_HOLD_MS = 4000;
constexpr uint32_t MANUAL_LIGHT_SLEEP_MAX_MIN = 15;
constexpr uint32_t FACE_FRAME_MS_ACTIVE = 25;
constexpr uint32_t FACE_FRAME_MS_IDLE = 50;

// ============================================================
// DEFAULT AI SERVICE ENDPOINTS & MODELS
// ============================================================
extern char apPasswordBuf[32];
extern const char *AP_PASSWORD;
extern const int AP_CHANNEL;
extern IPAddress apIP;
extern IPAddress apMask;

extern const char *DEFAULT_STT_URL;
extern const char *DEFAULT_STT_MODEL;
extern const char *DEFAULT_GROQ_STT_URL;
extern const char *DEFAULT_GROQ_STT_MODEL;

extern const char *DEFAULT_PROMPT;
extern const char *DEFAULT_LLM_URL;
extern const char *DEFAULT_LLM_MODEL;
extern const char *DEFAULT_GROQ_URL;
extern const char *DEFAULT_GROQ_MODEL;

extern const char *DEFAULT_TTS_URL;
extern const char *DEFAULT_TTS_MODEL;
extern const char *DEFAULT_TTS_VOICE;

extern const char *DEFAULT_FISH_TTS_URL;
extern const char *DEFAULT_FISH_TTS_MODEL;

extern const char *DEFAULT_GEMINI_TTS_URL;
extern const char *DEFAULT_GEMINI_TTS_MODEL;
extern const char *DEFAULT_GEMINI_TTS_VOICE;

// ============================================================
// GLOBAL CONFIGURATION VARIABLES (Shared Across Modules)
// ============================================================
extern String apSSID;
extern bool apMode;
extern String wifiSSID, wifiPassword;

extern String sttProvider;
extern String sttLang;
extern String sttEndpoint;
extern String sttKey;
extern String sttModel;
extern String groqSttEndpoint;
extern String groqSttKey;
extern String groqSttModel;

extern String systemPrompt;
extern String personalityMode;
extern String llmProvider;

String normalizePersonalityMode(const String &v);
const char *getPersonalityPrompt(const String &mode);
const char *getPersonalityLabel(const String &mode);
String getPersonalityStyleHint();
String getEffectiveSystemPrompt();
extern String llmEndpoint;
extern String llmModel;
extern String llmKey;
extern String groqEndpoint;
extern String groqModel;
extern String groqKey;

extern String ttsProvider;
extern String ttsEndpoint;
extern String ttsModel;
extern String ttsVoice;
extern String ttsKey;
extern String fishEndpoint;
extern String fishModel;
extern String fishVoice;
extern String fishKey;
extern String geminiTtsEndpoint;
extern String geminiTtsModel;
extern String geminiTtsVoice;
extern String geminiTtsKey;
bool isTtsKeyConfigured(bool strictActiveOnly = false);
extern String replyLang;
extern int speakerVolume;
extern float ttsPace;

// ---------- Touch Accessibility & Sensitivity ----------
extern int touchDebounceMs;
extern bool touchFeedbackSound;

// ---------- Touch Gesture Remapping ----------
extern TouchAction touchActTopTap;
extern TouchAction touchActTopDbl;
extern TouchAction touchActTopTpl;
extern TouchAction touchActTopHold;
#if ENABLE_CHEEK_SENSORS
extern TouchAction touchActLeftTap;
extern TouchAction touchActLeftDbl;
extern TouchAction touchActRightTap;
extern TouchAction touchActRightDbl;
extern TouchAction touchActLeftHold;
extern TouchAction touchActRightHold;
#endif

TouchAction parseTouchAction(const String &s, TouchAction def);
String touchActionToString(TouchAction a);

// ---------- Circadian Sleep & Display Brightness Mode ----------
enum NightMode { NIGHT_SAME_AS_DAY = 0, NIGHT_DIM = 1, NIGHT_SCREEN_OFF = 2 };
extern int displayBrightness; // Daytime display brightness (0-100%, default 40)
extern int nightMode;       // 0: Same as day, 1: Dim, 2: Screen off (default 1)
extern int nightBrightness; // Night display brightness (0-100%, default 10)
extern bool idleDimEnabled; // NVS: idle_dim (false = stay bright on direct power, true = dim after 60s idle)
extern bool circadianSleepEnabled;
extern bool ecoSleepEnabled;       // NVS: eco_slp (false = Desk Mode, true = Hardware Light/Deep Sleep)
extern int tzOffsetMin;            // NVS: tz_min (minutes from UTC, default 330 = IST +05:30)
extern bool greetingsEnabled;
extern bool hungerEnabled;         // NVS: hunger_en (default true)
extern std::atomic<bool> soundReactiveEnabled; // NVS: snd_react
extern std::atomic<bool> reducedMotionEnabled; // NVS: red_mot (disable sigh/yawn/tilt, slow blinks)
enum WakeWordModelType : uint8_t {
    WAKE_WORD_ALEXA = 0,
    WAKE_WORD_HEY_KIWI = 1
};
extern std::atomic<bool> wakeWordEnabled; // NVS: ww_en (default true)
extern bool followUpOnQuestion;   // NVS: fup_q (default true, 4s listen when reply ends with '?')
extern float wakeWordCutoff;      // NVS: ww_cutoff (default 0.96 for Hey Kiwi)
extern uint8_t wakeWordModel;     // NVS: ww_model (0=Alexa, 1=Hey Kiwi)
extern float wakeWordGain;        // NVS: ww_gain (default 8.0f)
extern bool wakeWordSpikeTrigger; // NVS: ww_spike (default false)
extern std::atomic<bool> rgbLedEnabled;        // NVS: rgb_en (default true)
extern std::atomic<uint8_t> rgbLedBrightness;  // NVS: rgb_bright (0-255, default 160)
extern std::atomic<bool> bootCompleted;
extern std::atomic<bool> uiTaskRunning; // True when display & LED are offloaded to dedicated Core 0 task
extern int circadianSleepStart;
extern int circadianSleepStartMin; // 0-59 (NVS: circ_smin, default 0)
extern int circadianSleepEnd;
extern int circadianSleepEndMin;   // 0-59 (NVS: circ_emin, default 0)
extern std::atomic<bool> inCircadianSleep;
extern std::atomic<bool> manualSleep;
extern std::atomic<bool> circadianSkipTonight;
extern std::atomic<uint32_t> circadianTempWakeUntil;

// ---------- Live Weather ----------
extern String weatherCity;
extern String weatherLat;
extern String weatherLon;
extern float weatherTemp;
extern int weatherCode;
extern int weatherHumidity;
extern float weatherWind;
extern String weatherDesc;
extern uint32_t lastWeatherFetchAt;
extern std::atomic<bool> showWeatherScreen;

// ---------- Gmail Bridge (Google Apps Script) ----------
extern String emailBridgeUrl;
extern String emailBridgeToken;
extern bool emailAlertsEnabled;
extern bool emailReadAloud;
extern int emailPollMinutes;
extern std::atomic<bool> showEmailScreen;

// ---------- System State Flags ----------

extern std::atomic<bool> showClockScreen;
extern bool timeSynced;
extern bool timeApproxFromRtc;
extern bool ntpNeedsRefresh;
extern uint32_t lastNtpTryAt;

extern std::atomic<bool> startRecording;
extern std::atomic<bool> busyProcessing;
extern std::atomic<bool> cancelRequest;
extern std::atomic<uint32_t> lastProgressAt;

extern int micSlot;
extern std::atomic<bool> micSlotLocked;
extern String sttFail;

// ---------- Face & Emotions State ----------
extern std::atomic<Emotion> currentEmotion;
extern std::atomic<PetMood> petMood;
extern std::atomic<Flourish> flourish;
extern std::atomic<uint32_t> returnIdleAt;
extern std::atomic<uint32_t> emotionAutoReturnAt;
extern std::atomic<uint32_t> lastEmotionChangeAt;
extern std::atomic<uint32_t> errorFaceUntil;
extern std::atomic<uint32_t> bootInfoUntil;
extern std::atomic<uint32_t> statusOverlayUntil;
extern std::atomic<uint32_t> gFaceFrameMs;
extern std::atomic<uint32_t> lastFaceDrawAt;

extern float gazeX, gazeY;
extern std::atomic<float> gazeTgtX, gazeTgtY;
extern std::atomic<uint32_t> gazeLockUntil;

// ---------- System Security & mDNS ----------
extern String mdnsHostname;

enum LogLevel {
  LOG_LEVEL_ERROR = 0,
  LOG_LEVEL_WARN = 1,
  LOG_LEVEL_INFO = 2,
  LOG_LEVEL_DEBUG = 3
};
extern LogLevel currentLogLevel;

// ---------- Autonomous Desk Quirks & Custom Banner ----------
extern bool boredomEnabled;
extern int boredomMinutes;
void resetBoredomInterval();
extern std::atomic<uint32_t> lastUserInteractionAt;
extern std::atomic<bool> bannerActive;
extern String bannerText;
extern int bannerScrollX;
extern int bannerLoops;

// ---------- STT Adaptive Endpointer Parameters ----------
// All exposed via NVS + Web UI; defaults match the original behaviour.
extern int   sttTrailingMs;    // NVS: stt_trail_ms  – trailing silence to cut (ms, default 380)
extern float sttNoiseK;        // NVS: stt_noise_k   – noise EMA multiplier for speech gate (default 2.2)
extern float sttRelK;          // NVS: stt_rel_k     – speech-peak fraction for silence (default 0.20)
extern int   sttMaxSilenceMs;  // NVS: stt_max_sil   – hard silence cap after speech (ms, default 1200)

// ---------- Custom OLED Eye Skins ----------
extern std::atomic<EyeSkin> currentEyeSkin;
extern std::atomic<bool> showMouth;

// ---------- Boot Diagnostics ----------
extern String bootResetReason;

// ---------- Live AI Interaction ----------
extern String lastTranscribedQuestion;
extern String lastLlmAnswer;
extern String robotStateDesc;
extern String webQueuedQuestion;
extern uint32_t lastLatRecMs;
extern uint32_t lastLatSttMs;
extern uint32_t lastLatLlmMs;
extern uint32_t lastLatTtsMs;
extern uint32_t lastLatTotalMs;
#define addTerminalLog(msg) ((void)0)

#if defined(KIWI_DISABLE_SERIAL_LOGS) && KIWI_DISABLE_SERIAL_LOGS
// Suppresses Serial.print/println/printf in release builds while keeping
// Serial.begin/available/read/flush working for USB CDC and command input.
inline decltype(Serial) &_kiwiRawSerialRef() { return Serial; }
struct KiwiNullSerial : public Print {
  decltype(Serial) &_raw;
  KiwiNullSerial(decltype(Serial) &raw) : _raw(raw) {}
  inline void begin(unsigned long baud = 115200) { _raw.begin(baud); }
  inline int available() { return _raw.available(); }
  inline int read() { return _raw.read(); }
  inline void flush() { _raw.flush(); }
  size_t write(uint8_t) override { return 1; }
  size_t write(const uint8_t *, size_t size) override { return size; }
  template <typename... Args> inline size_t print(Args &&...) { return 0; }
  template <typename... Args> inline size_t println(Args &&...) { return 0; }
  template <typename... Args> inline size_t printf(const char *, Args &&...) {
    return 0;
  }
  inline explicit operator bool() { return static_cast<bool>(_raw); }
};
extern KiwiNullSerial kiwiNullSerial;
#undef Serial
#define Serial kiwiNullSerial
#endif
