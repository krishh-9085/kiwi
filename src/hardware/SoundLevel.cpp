#include "hardware/SoundLevel.h"
#include "config/AppConfig.h"
#include "hardware/AudioEngine.h"
#include "hardware/WakeWordEngine.h"
#include <atomic>
#include <driver/i2s_std.h>
#include <math.h>

static std::atomic<float> s_smoothedLevel{0.0f};
static float s_prevIn = 0.0f;
static float s_prevOut = 0.0f;
static std::atomic<uint32_t> s_lastOutputAt{0};

static std::atomic<float> s_listenLevel{0.0f};
static std::atomic<bool> s_listenSpeechLocked{false};

void soundLevelResetListening() {
  s_listenLevel.store(0.0f, std::memory_order_relaxed);
  s_listenSpeechLocked.store(false, std::memory_order_relaxed);
}

void soundLevelUpdateListening(float batchMeanAbs, bool speechLocked) {
  s_listenSpeechLocked.store(speechLocked, std::memory_order_relaxed);
  float net = batchMeanAbs - 140.0f;
  if (net < 0.0f)
    net = 0.0f;
  float raw = net / 5200.0f;
  if (raw > 1.0f)
    raw = 1.0f;

  float cur = s_listenLevel.load(std::memory_order_relaxed);
  if (raw > cur) {
    cur += 0.55f * (raw - cur);
  } else {
    cur += 0.18f * (raw - cur);
  }
  if (cur < 0.005f)
    cur = 0.0f;
  s_listenLevel.store(cur, std::memory_order_relaxed);
}

float soundLevelGetListening() {
  return s_listenLevel.load(std::memory_order_relaxed);
}

bool soundLevelIsSpeechLocked() {
  return s_listenSpeechLocked.load(std::memory_order_relaxed);
}

float soundLevelGet() { return s_smoothedLevel.load(std::memory_order_relaxed); }

void soundLevelTick() {
  uint32_t now = millis();
  bool outputting = kiwiIsOutputting();
  if (outputting) {
    s_lastOutputAt.store(now, std::memory_order_relaxed);
  }
  bool gateClosed =
      outputting || (now - s_lastOutputAt.load(std::memory_order_relaxed) < 400);

  if (!soundReactiveEnabled || gateClosed || !rxHandle || !isMicSlotLocked()) {
    s_smoothedLevel.store(0.0f, std::memory_order_relaxed);
    s_prevIn = 0.0f;
    s_prevOut = 0.0f;
    return;
  }

  // Never compete with the wake-word engine, STT recording, or pre-wake bridge
  // for I2S RX ownership. When wake word is enabled, Core 0 feeds SoundLevel.
  if (wakeWordIsEnabled() || wakeWordIsListening() || preWakeIsBridgeActive() ||
      busyProcessing || startRecording) {
    return;
  }

  int32_t buf[64 * 2];
  size_t br = 0;
  if (!audioRxLock(0)) {
    return;
  }
  esp_err_t err = ESP_FAIL;
  if (!wakeWordIsEnabled() && !wakeWordIsListening() &&
      !preWakeIsBridgeActive() && !busyProcessing && !startRecording &&
      rxHandle) {
    err = i2s_channel_read(rxHandle, buf, sizeof(buf), &br, 0);
  }
  audioRxUnlock();
  if ((err != ESP_OK && err != ESP_ERR_TIMEOUT) || br == 0) {
    return;
  }

  int frames = (int)(br / (2 * sizeof(int32_t)));
  if (frames <= 0) {
    return;
  }

  int slot = getMicSlot();
  float sumAbs = 0.0f;
  for (int i = 0; i < frames; i++) {
    int32_t s32 = buf[i * 2 + slot];
    float x = (float)(s32 >> 8) / 256.0f;
    float y = x - s_prevIn + 0.995f * s_prevOut;
    s_prevIn = x;
    s_prevOut = y;
    sumAbs += fabsf(y);
  }

  float meanAbs = sumAbs / (float)frames;
  float scaled = meanAbs * MIC_GAIN * SOUND_REACT_GAIN;

  // Subtract noise floor
  float net = scaled - (float)NOISE_GATE_THRESHOLD;
  if (net < 0.0f) {
    net = 0.0f;
  }

  // Normalize against fixed full-scale reference (16000.0f) and clamp 0.0..1.0
  float rawLevel = net / 16000.0f;
  if (rawLevel < 0.0f) {
    rawLevel = 0.0f;
  } else if (rawLevel > 1.0f) {
    rawLevel = 1.0f;
  }

  // Smooth with attack and release: rise quickly (alpha 0.5) and fall slowly
  // (alpha 0.08)
  float smoothed = s_smoothedLevel.load(std::memory_order_relaxed);
  if (rawLevel > smoothed) {
    smoothed += 0.5f * (rawLevel - smoothed);
  } else {
    smoothed += 0.08f * (rawLevel - smoothed);
  }

  if (smoothed < 0.001f) {
    smoothed = 0.0f;
  }
  s_smoothedLevel.store(smoothed, std::memory_order_relaxed);
}

void soundLevelFeedSamples(const int16_t *pcm, int count) {
  if (!soundReactiveEnabled || count <= 0 || !pcm) {
    return;
  }
  uint32_t now = millis();
  bool outputting = kiwiIsOutputting();
  if (outputting) {
    s_lastOutputAt.store(now, std::memory_order_relaxed);
  }
  if (outputting ||
      (now - s_lastOutputAt.load(std::memory_order_relaxed) < 400)) {
    s_smoothedLevel.store(0.0f, std::memory_order_relaxed);
    return;
  }

  float sumAbs = 0.0f;
  for (int i = 0; i < count; i++) {
    sumAbs += fabsf((float)pcm[i]);
  }
  float meanAbs = sumAbs / (float)count;
  float scaled = meanAbs * SOUND_REACT_GAIN;
  float net = scaled - (float)NOISE_GATE_THRESHOLD;
  if (net < 0.0f)
    net = 0.0f;
  float rawLevel = net / 16000.0f;
  if (rawLevel < 0.0f)
    rawLevel = 0.0f;
  else if (rawLevel > 1.0f)
    rawLevel = 1.0f;

  float smoothed = s_smoothedLevel.load(std::memory_order_relaxed);
  if (rawLevel > smoothed) {
    smoothed += 0.5f * (rawLevel - smoothed);
  } else {
    smoothed += 0.08f * (rawLevel - smoothed);
  }
  if (smoothed < 0.001f) {
    smoothed = 0.0f;
  }
  s_smoothedLevel.store(smoothed, std::memory_order_relaxed);
}
