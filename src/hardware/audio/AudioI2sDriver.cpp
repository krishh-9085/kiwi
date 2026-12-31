#include "hardware/audio/AudioInternal.h"
#include "hardware/audio/AudioEngine.h"
#include "config/HardwareConfig.h"
#include "core/Timing.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "power/PowerManager.h"
#include <Preferences.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// ---- Tunables (override in AppConfig.h or build flags) ----------------------

// Tone peak level at maximum volume, as a fraction of full scale.
#ifndef TONE_PEAK_FRACTION
#if SPEAKER_COIN_8OHM_1W
#define TONE_PEAK_FRACTION                                                     \
  0.34f // Loud, clean chimes tuned for 20x30x5.5mm 8-ohm 2W + 3.60x gain
#else
// Calibrated for 4-ohm 3W / 8-ohm speakers: 0.35f provides a clear, warm
// acoustic presence
// (~4 dB below speech peaks), preventing piercing resonance and power rail
// brownouts on 5V.
#define TONE_PEAK_FRACTION 0.35f
#endif
#endif

// Samples generated per tone-synth block (stereo frames).
#ifndef TONE_BLOCK_FRAMES
#define TONE_BLOCK_FRAMES 256
#endif

// Speech/transmit frame buffer size (stereo frames).
#ifndef TX_FRAMES
#define TX_FRAMES 512
#endif

// ---- Shared handles ---------------------------------------------------------

i2s_chan_handle_t rxHandle = nullptr;
i2s_chan_handle_t txHandle = nullptr;


// ---- Speaker ownership ------------------------------------------------------
// Only one source may drive the I2S TX channel at a time. Tones and speech
// are never interleaved, which would produce garbled audio.

std::atomic<SpkOwner> spkOwner{SPK_NONE};
std::atomic<bool> s_adpcmActive{false};
std::atomic<uint32_t> s_lastSpeechPushAt{0};

// ---- Sample helpers ---------------------------------------------------------

// Soft-clip a sample given in int16 units and return a left-justified 32-bit
// I2S frame value. Under SPEAKER_COIN_8OHM_1W, a C1-continuous knee above 0.76f
// prevents coil buzz/square clipping on 1W coin speakers while staying linear
// below.
int32_t audioToFrame32(float x) {
  if (isnan(x))
    return 0;
  float n = x * (1.0f / 32768.0f);
#if SPEAKER_COIN_8OHM_1W
  constexpr float kKnee = 0.84f;
  constexpr float kCap = 0.98f;
  constexpr float kSpan = kCap - kKnee;
  if (n > kKnee) {
    float diff = n - kKnee;
    n = kKnee + kSpan * (diff / (kSpan + diff));
  } else if (n < -kKnee) {
    float diff = -n - kKnee;
    n = -(kKnee + kSpan * (diff / (kSpan + diff)));
  }
#else
  constexpr float kKnee = 0.80f;
  constexpr float kSpan = 0.20f;
  if (n > kKnee) {
    float diff = n - kKnee;
    n = kKnee + kSpan * (diff / (kSpan + diff));
  } else if (n < -kKnee) {
    float diff = -n - kKnee;
    n = -(kKnee + kSpan * (diff / (kSpan + diff)));
  }
#endif
  if (n > 1.0f)
    n = 1.0f;
  else if (n < -1.0f)
    n = -1.0f;
  int32_t s16 = (int32_t)(n * 32767.0f);
  return s16 * 65536; // equivalent to << 16 without shifting a negative value
}

#if SPEAKER_COIN_8OHM_1W
// 2nd-order Biquad EQ (350 Hz HPF + 450 Hz de-mud + 3.2 kHz crisp presence)
struct SpeechBiquad {
  float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
  float z1 = 0.0f, z2 = 0.0f;

  void setHpf(float freqHz, float fs) {
    const float w = 2.0f * (float)M_PI * freqHz / fs;
    const float cs = cosf(w), sn = sinf(w);
    const float alpha = sn / (2.0f * 0.70710678f);
    const float a0 = 1.0f + alpha;
    b0 = (1.0f + cs) * 0.5f / a0;
    b1 = -(1.0f + cs) / a0;
    b2 = b0;
    a1 = -2.0f * cs / a0;
    a2 = (1.0f - alpha) / a0;
  }

  void setPeaking(float freqHz, float q, float gainDb, float fs) {
    const float A = powf(10.0f, gainDb / 40.0f);
    const float w = 2.0f * (float)M_PI * freqHz / fs;
    const float cs = cosf(w), sn = sinf(w);
    const float alpha = sn / (2.0f * q);
    const float a0 = 1.0f + alpha / A;
    b0 = (1.0f + alpha * A) / a0;
    b1 = -2.0f * cs / a0;
    b2 = (1.0f - alpha * A) / a0;
    a1 = -2.0f * cs / a0;
    a2 = (1.0f - alpha / A) / a0;
  }

  void setLpf(float freqHz, float fs) {
    const float w = 2.0f * (float)M_PI * freqHz / fs;
    const float cs = cosf(w), sn = sinf(w);
    const float alpha = sn / (2.0f * 0.70710678f);
    const float a0 = 1.0f + alpha;
    b0 = (1.0f - cs) * 0.5f / a0;
    b1 = (1.0f - cs) / a0;
    b2 = b0;
    a1 = -2.0f * cs / a0;
    a2 = (1.0f - alpha) / a0;
  }

  inline float process(float x) {
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
  inline void reset() {
    z1 = 0.0f;
    z2 = 0.0f;
  }
};

static SpeechBiquad s_coinHpf;
static SpeechBiquad s_coinDeMud;
static SpeechBiquad s_coinPresence;
static SpeechBiquad s_coinLpf;
static float s_inAgcEnv = 0.0f;
static float s_outAgcEnv = 0.0f;
static bool s_coinDspReady = false;

static void initSpeechDsp() {
  if (s_coinDspReady)
    return;
  const float fs = (float)SAMPLE_RATE;

  // 420 Hz HPF eliminates wasted sub-excursion/buzz on 20x30x5.5mm micro-speaker
  s_coinHpf.setHpf(420.0f, fs);
  // +2.5 dB @ 1.2 kHz boosts core vocal loudness in driver's efficient band
  s_coinDeMud.setPeaking(1200.0f, 0.75f, 2.5f, fs);
  // +4.5 dB @ 3.0 kHz for crisp, clear speech intelligibility
  s_coinPresence.setPeaking(3000.0f, 0.80f, 4.5f, fs);
  // 6.5 kHz 2nd-order Butterworth LPF keeps top-end clean without metallic fizz
  s_coinLpf.setLpf(6500.0f, fs);

  s_coinDspReady = true;
}

static inline void resetSpeechDsp() {
  initSpeechDsp();
  s_coinHpf.reset();
  s_coinDeMud.reset();
  s_coinPresence.reset();
  s_coinLpf.reset();
  s_inAgcEnv = 0.0f;
  s_outAgcEnv = 0.0f;
}

static inline float processSpeechDsp(float x) {
  return s_coinLpf.process(
      s_coinPresence.process(s_coinDeMud.process(s_coinHpf.process(x))));
}

static std::atomic<bool> s_spkMusicMode{false};
static std::atomic<bool> s_spkWhisperMode{false};

void spkSetSpeechWhisperMode(bool enabled) {
  s_spkWhisperMode.store(enabled, std::memory_order_release);
}

// Crisp speech leveler + noise gate + clean limiter tuned for MAX98357A
// GAIN->GND (+15 dB): keeps quiet speech clear, suppresses pause hiss, and
// prevents clipping the 5V Class-D amp on transients.
static inline float levelAndLimitSpeechSample(float dspSample, float volGain) {
  if (volGain <= 0.0f)
    return 0.0f;

  float inMag = fabsf(dspSample) * (1.0f / 32768.0f);
  if (inMag > s_inAgcEnv) {
    s_inAgcEnv += (inMag - s_inAgcEnv) * 0.020f;
  } else {
    s_inAgcEnv += (inMag - s_inAgcEnv) * 0.0005f;
  }

  // Smooth downward noise gate suppresses low-level cloud TTS compression hiss
  const bool whisperMode = s_spkWhisperMode.load(std::memory_order_relaxed);
  float noiseGateMul = 1.0f;
  if (!whisperMode && s_inAgcEnv < 0.008f) {
    if (s_inAgcEnv <= 0.003f) {
      noiseGateMul = 0.35f;
    } else {
      noiseGateMul = 0.35f + 0.65f * ((s_inAgcEnv - 0.003f) / 0.005f);
    }
  }

  float effectiveGain = volGain;
  if (!whisperMode && s_inAgcEnv > 0.015f) {
    float volNorm = volGain / SPEAKER_MAX_GAIN;
    float desiredGain = (0.38f * volNorm) / s_inAgcEnv;
    float gate = (s_inAgcEnv - 0.015f) * 50.0f;
    if (gate > 1.0f)
      gate = 1.0f;
    float maxGain = volGain * 1.40f;
    if (desiredGain > maxGain)
      desiredGain = maxGain;
    if (desiredGain > volGain) {
      effectiveGain = volGain + gate * (desiredGain - volGain);
    }
  }

  float boosted = dspSample * (effectiveGain * noiseGateMul);
  // Instant sample-by-sample soft-knee limiter (zero AGC volume-ducking or
  // transient overshoot clipping)
  constexpr float kSoftKnee = 23593.0f; // 0.72 * 32768
  constexpr float kSoftCap = 27853.0f;  // 0.85 * 32768
  constexpr float kSoftSpan = kSoftCap - kSoftKnee;
  if (boosted > kSoftKnee) {
    float diff = boosted - kSoftKnee;
    boosted = kSoftKnee + kSoftSpan * (diff / (kSoftSpan + diff));
  } else if (boosted < -kSoftKnee) {
    float diff = -boosted - kSoftKnee;
    boosted = -(kSoftKnee + kSoftSpan * (diff / (kSoftSpan + diff)));
  }
  s_outAgcEnv = fabsf(boosted) * (1.0f / 32768.0f);
  return boosted;
}
#else
static inline void resetSpeechDsp() {}
static inline float processSpeechDsp(float x) { return x; }
static inline float levelAndLimitSpeechSample(float dspSample, float volGain) {
  return dspSample * volGain;
}
#endif

static std::atomic<bool> s_brownoutGainCap{false};
static std::atomic<bool> s_audioMuted{false};

void audioSetBrownoutGainCap(bool enabled) {
  s_brownoutGainCap.store(enabled, std::memory_order_release);
}

bool audioIsMuted() { return s_audioMuted.load(std::memory_order_acquire); }

void audioSetMuted(bool muted) {
  s_audioMuted.store(muted, std::memory_order_release);
}

bool audioToggleMute() {
  bool next = !s_audioMuted.load(std::memory_order_acquire);
  s_audioMuted.store(next, std::memory_order_release);
  return next;
}

// Perceptual volume curve: speakerVolume 0..100 -> gain 0..SPEAKER_MAX_GAIN.
// Cached atomically so 16kHz speech/tone loops never race across tasks.
float audioVolumeGain() {
  if (s_audioMuted.load(std::memory_order_acquire))
    return 0.0f;
  static std::atomic<int> s_lastVol{-1};
  static std::atomic<float> s_cachedGain{0.0f};
  int vol = speakerVolume;
  float g = 0.0f;
  if (vol != s_lastVol.load(std::memory_order_acquire)) {
    if (vol <= 0) {
      g = 0.0f;
    } else if (vol >= 100) {
      g = SPEAKER_MAX_GAIN;
    } else {
      float v = (float)vol * 0.01f;
#if SPEAKER_COIN_8OHM_1W
      g = powf(v, 1.10f) * SPEAKER_MAX_GAIN;
#else
      g = (v * sqrtf(v)) * SPEAKER_MAX_GAIN;
#endif
    }
    s_cachedGain.store(g, std::memory_order_release);
    s_lastVol.store(vol, std::memory_order_release);
  } else {
    g = s_cachedGain.load(std::memory_order_acquire);
  }
  return s_brownoutGainCap.load(std::memory_order_acquire) ? (g * 0.60f) : g;
}

// ----------
// TONE & SPEECH TX BUFFERING
// ----------
static_assert(TX_FRAMES >= TONE_BLOCK_FRAMES,
              "TX_FRAMES must be >= TONE_BLOCK_FRAMES");
int32_t txBuf[TX_FRAMES * 2];
int txPos = 0;


bool isSpeechPlaying() { return spkOwner.load() == SPK_SPEECH; }

bool kiwiIsOutputting() {
  if (spkOwner.load() == SPK_SPEECH || s_adpcmActive.load())
    return true;
  if (tonePlaying.load())
    return true;
  if (startRecording || (busyProcessing && !cancelRequest))
    return true;
  return false;
}

// Live speech & vocal-tone envelope followers for real-time lip sync
struct LipSyncFrame {
  float amp;
  float bright;
  float stress;
};
static constexpr int kLipRingSize = 32;
static LipSyncFrame s_lipRing[kLipRingSize];
static std::atomic<int> s_lipDelayActive{0};
static int s_lipWrite = 0;
static int s_lipCount = 0;
static int s_blkSamples = 0;
static float s_blkAbsSum = 0.0f;
static float s_blkPeak = 0.0f;
static float s_blkLowSum = 0.0f;
static float s_blkHighSum = 0.0f;
static float s_lpState = 0.0f;
static float s_envAmp = 0.0f;
static float s_envBright = 0.25f;
static float s_prevBlkEnv = 0.0f;
static float s_envStress = 0.0f;

void resetLipSyncState() {
  s_speechAmplitude = 0.0f;
  s_speechBrightness = 0.25f;
  s_speechStress = 0.0f;
  s_lipDelayActive.store(0, std::memory_order_relaxed);
  s_lipWrite = 0;
  s_lipCount = 0;
  s_blkSamples = 0;
  s_blkAbsSum = 0.0f;
  s_blkPeak = 0.0f;
  s_blkLowSum = 0.0f;
  s_blkHighSum = 0.0f;
  s_lpState = 0.0f;
  s_envAmp = 0.0f;
  s_envBright = 0.25f;
  s_prevBlkEnv = 0.0f;
  s_envStress = 0.0f;
}


// ============================================================
// I2S DRIVER INITIALIZATION & RX OWNERSHIP MUTEX
// ============================================================
static std::atomic<SemaphoreHandle_t> s_rxMutex{nullptr};
static portMUX_TYPE s_rxInitMux = portMUX_INITIALIZER_UNLOCKED;

static void ensureRxMutex() {
  if (s_rxMutex.load(std::memory_order_acquire))
    return;
  SemaphoreHandle_t created = xSemaphoreCreateRecursiveMutex();
  portENTER_CRITICAL(&s_rxInitMux);
  if (!s_rxMutex.load(std::memory_order_relaxed)) {
    s_rxMutex.store(created, std::memory_order_release);
    created = nullptr;
  }
  portEXIT_CRITICAL(&s_rxInitMux);
  if (created)
    vSemaphoreDelete(created);
}

bool audioRxLock(uint32_t waitMs) {
  ensureRxMutex();
  SemaphoreHandle_t m = s_rxMutex.load(std::memory_order_acquire);
  if (!m)
    return false;
  return xSemaphoreTakeRecursive(m, pdMS_TO_TICKS(waitMs)) == pdTRUE;
}

void audioRxUnlock() {
  SemaphoreHandle_t m = s_rxMutex.load(std::memory_order_acquire);
  if (m)
    xSemaphoreGiveRecursive(m);
}

void audioDrainRxDmaOnly() {
  if (!rxHandle || !audioRxLock(40))
    return;
  constexpr size_t DRAIN_FRAMES = 512;
  int32_t *heapBuf = (int32_t *)malloc(DRAIN_FRAMES * 2 * sizeof(int32_t));
  int32_t stackTmp[64 * 2];
  int32_t *buf = heapBuf ? heapBuf : stackTmp;
  size_t bufBytes =
      heapBuf ? (DRAIN_FRAMES * 2 * sizeof(int32_t)) : sizeof(stackTmp);
  int maxPasses = heapBuf ? 10 : 64;

  size_t br = 0;
  for (int pass = 0; pass < maxPasses; pass++) {
    esp_err_t e = i2s_channel_read(rxHandle, buf, bufBytes, &br, 0);
    if ((e != ESP_OK && e != ESP_ERR_TIMEOUT) || br == 0)
      break;
  }
  if (heapBuf)
    free(heapBuf);
  audioRxUnlock();
}

bool startAudio() {
  if (txHandle && rxHandle) {
    return true;
  }
  ensureRxMutex();
  i2s_chan_config_t chan =
      I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan.dma_desc_num = 12;  // 12 * 256 frames = 192 ms DMA ring (~4 KB extra internal DMA RAM)
  chan.dma_frame_num = 256;
  chan.auto_clear = true;
  if (i2s_new_channel(&chan, &txHandle, &rxHandle) != ESP_OK)
    return false;

  // TX (speaker): dout = amp pin, din unused
  i2s_std_config_t txCfg = {.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
                            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
                                I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
                            .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                                         .bclk = (gpio_num_t)PIN_I2S_BCLK,
                                         .ws = (gpio_num_t)PIN_I2S_WS,
                                         .dout = (gpio_num_t)PIN_AMP_DIN,
                                         .din = I2S_GPIO_UNUSED}};
  // RX (microphone): din = mic pin, dout unused
  i2s_std_config_t rxCfg = {.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
                            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
                                I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
                            .gpio_cfg = {.mclk = I2S_GPIO_UNUSED,
                                         .bclk = (gpio_num_t)PIN_I2S_BCLK,
                                         .ws = (gpio_num_t)PIN_I2S_WS,
                                         .dout = I2S_GPIO_UNUSED,
                                         .din = (gpio_num_t)PIN_MIC_SD}};
  auto failInit = [&](bool txEnabled, bool rxEnabled) -> bool {
    if (txEnabled && txHandle)
      i2s_channel_disable(txHandle);
    if (rxEnabled && rxHandle)
      i2s_channel_disable(rxHandle);
    if (txHandle) {
      i2s_del_channel(txHandle);
      txHandle = nullptr;
    }
    if (rxHandle) {
      i2s_del_channel(rxHandle);
      rxHandle = nullptr;
    }
    return false;
  };
  if (i2s_channel_init_std_mode(txHandle, &txCfg) != ESP_OK)
    return failInit(false, false);
  if (i2s_channel_init_std_mode(rxHandle, &rxCfg) != ESP_OK)
    return failInit(false, false);
  if (i2s_channel_enable(txHandle) != ESP_OK)
    return failInit(false, false);
  if (i2s_channel_enable(rxHandle) != ESP_OK)
    return failInit(true, false);
  return true;
}

// ============================================================
// MICROPHONE
// ============================================================
void drainMic() {
  if (!rxHandle)
    return;
  int32_t tmp[64];
  size_t br = 0;
  int guard = 0;
  while (guard < 300) {
    bool readAny = false;
    if (!audioRxLock(150))
      break;
    while (guard++ < 300 &&
           i2s_channel_read(rxHandle, tmp, sizeof(tmp), &br, 5) == ESP_OK &&
           br > 0) {
      readAny = true;
      if ((guard & 31) == 0)
        break;
    }
    audioRxUnlock();
    if (!readAny)
      break;
    pumpUI();
  }
}

static portMUX_TYPE s_micMux = portMUX_INITIALIZER_UNLOCKED;

static void saveMicSlot(int slot) {
  Preferences p;
  p.begin("myrobot", false);
  p.putInt("micslot", slot);
  p.putBool("micslot_lock", true);
  p.end();
}

bool setMicSlot(int slot, bool persist, bool force) {
  if (slot != 0 && slot != 1) {
    slot = 0;
  }
  portENTER_CRITICAL(&s_micMux);
  if (micSlotLocked && !force && !persist) {
    portEXIT_CRITICAL(&s_micMux);
    return false;
  }
  int oldSlot = micSlot;
  micSlot = slot;
  if (persist) {
    micSlotLocked = true;
  }
  portEXIT_CRITICAL(&s_micMux);

  if (persist) {
    saveMicSlot(slot);
    Serial.printf("[MIC] Slot locked to %d (saved to NVS)\n", slot);
  } else if (oldSlot != slot) {
    Serial.printf("[MIC] Auto-detected slot changed: %d -> %d (unlocked, not "
                  "saved to NVS)\n",
                  oldSlot, slot);
  }
  return true;
}

int getMicSlot() {
  portENTER_CRITICAL(&s_micMux);
  int slot = micSlot;
  portEXIT_CRITICAL(&s_micMux);
  return slot;
}

bool isMicSlotLocked() {
  portENTER_CRITICAL(&s_micMux);
  bool locked = micSlotLocked.load(std::memory_order_relaxed);
  portEXIT_CRITICAL(&s_micMux);
  return locked;
}

void setMicSlotLocked(bool locked) {
  portENTER_CRITICAL(&s_micMux);
  micSlotLocked.store(locked, std::memory_order_relaxed);
  portEXIT_CRITICAL(&s_micMux);
}

void detectMicSlot() {
  if (isMicSlotLocked() || !rxHandle)
    return;

  const size_t tmpSamples = AUDIO_FRAMES * 2;
  int32_t *tmp = (int32_t *)malloc(tmpSamples * sizeof(int32_t));
  if (!tmp) {
    Serial.println("[MIC] WARN: detectMicSlot malloc failed, keeping current slot");
    return;
  }
  float pL = 0, pR = 0, oL = 0, oR = 0;
  double sumL = 0, sumR = 0;
  uint32_t seen = 0, counted = 0;
  uint32_t t0 = millis();

  // H5: bounded 450ms detection with short 60ms RX lock so wakeword/STT are not starved
  while (counted < SAMPLE_RATE / 8 && (uint32_t)(millis() - t0) < 450UL) {
    size_t br = 0;
    esp_err_t readErr = ESP_FAIL;
    if (audioRxLock(60)) {
      readErr = i2s_channel_read(rxHandle, tmp, tmpSamples * sizeof(int32_t),
                                 &br, 60);
      audioRxUnlock();
    }
    if (readErr != ESP_OK || br == 0)
      break;

    int frames = br / (2 * sizeof(int32_t));
    for (int i = 0; i < frames; i++) {
      // High-pass filter each channel to remove DC offset before measuring.
      float xl = (float)(tmp[i * 2] >> 16);
      float xr = (float)(tmp[i * 2 + 1] >> 16);
      float yl = xl - pL + 0.995f * oL;
      pL = xl;
      oL = yl;
      float yr = xr - pR + 0.995f * oR;
      pR = xr;
      oR = yr;

      if (++seen > SAMPLE_RATE / 10) {
        sumL += fabsf(yl);
        sumR += fabsf(yr);
        counted++;
      }
    }
    pumpUI();
  }

  free(tmp);

  if (counted < 1000)
    return;

  float aL = (float)(sumL / counted);
  float aR = (float)(sumR / counted);
  Serial.printf("[MIC] slot energy L=%.1f R=%.1f\n", aL, aR);

  // H5: symmetric thresholds so right-slot INMP441 mics lock cleanly too
  if (aL > 2.0f && aL > 2.0f * aR) {
    setMicSlot(0, true, true);
    Serial.println("[MIC] Using LEFT slot 0 (locked & saved to NVS)");
  } else if (aR > 2.0f && aR > 2.0f * aL) {
    setMicSlot(1, true, true);
    Serial.println("[MIC] Using RIGHT slot 1 (locked & saved to NVS)");
  } else {
    setMicSlot(0, false, true);
    Serial.println("[MIC] WARN: Ambiguous mic slot; defaulting to LEFT slot 0 without locking");
  }
}

// ============================================================
// SPEAKER WRITE & SPEECH PATH
// ============================================================
// Gentle TTS amplitude envelope & zero-ramp state (prevents pops on
// start/abort)
constexpr uint16_t SPEECH_FADE_IN_SAMPLES = 4000;  // 250 ms @ 16 kHz
constexpr uint16_t SPEECH_FADE_OUT_SAMPLES = 192;  // 12 ms @ 16 kHz
constexpr uint16_t SPEECH_TAIL_ZERO_SAMPLES = 128; // 8 ms silence tail @ 16 kHz
static uint16_t s_speechFadeInIdx = 0;
static float s_lastSpeechOut = 0.0f;
static std::atomic<bool> s_spkSpeechContinuation{false};
// Compress only excessive leading/runaway silence while keeping natural comma/sentence pauses intact
constexpr int32_t TTS_SILENCE_THRESH = 40;          // ~ -58 dBFS
constexpr uint32_t TTS_LEADING_KEEP_SAMPLES = 640;  // 40 ms @ 16 kHz
constexpr uint32_t TTS_PAUSE_KEEP_SAMPLES = 9600;   // 600 ms @ 16 kHz
static bool s_ttsSpeechStarted = false;
static uint32_t s_ttsSilentRun = 0;
static std::atomic<uint32_t> s_spkDroppedBytes{0};
static std::atomic<uint32_t> s_ttsSilenceDroppedSamples{0};
static std::atomic<uint32_t> s_ttsMaxSilentRunSamples{0};

uint32_t spkGetDroppedBytes() {
  return s_spkDroppedBytes.load(std::memory_order_relaxed);
}
uint32_t spkGetSilenceDroppedSamples() {
  return s_ttsSilenceDroppedSamples.load(std::memory_order_relaxed);
}
uint32_t spkGetMaxSilentRunMs() {
  return (uint32_t)(((uint64_t)s_ttsMaxSilentRunSamples.load(std::memory_order_relaxed) * 1000ULL) / 16000ULL);
}

static void spkWriteRampToZero() {
  float startVal = s_lastSpeechOut;
  s_lastSpeechOut = 0.0f;
  if (!txHandle)
    return;

  const uint16_t rampLen =
      (fabsf(startVal) > 1.0f) ? SPEECH_FADE_OUT_SAMPLES : 0;
  const uint16_t totalFrames = rampLen + SPEECH_TAIL_ZERO_SAMPLES;
  for (uint16_t i = 0; i < rampLen; i++) {
    float t = (float)(i + 1) / (float)rampLen;
    float env = 0.5f * (1.0f + cosf((float)M_PI * t));
    int32_t v = audioToFrame32(startVal * env);
    txBuf[i * 2] = v;
    txBuf[i * 2 + 1] = v;
  }
  memset(&txBuf[rampLen * 2], 0,
         (size_t)SPEECH_TAIL_ZERO_SAMPLES * 2 * sizeof(int32_t));

  const uint8_t *p = (const uint8_t *)txBuf;
  size_t bytes = (size_t)totalFrames * 2 * sizeof(int32_t);
  size_t off = 0;
  int stalls = 0;
  while (off < bytes) {
    size_t w = 0;
    esp_err_t e = i2s_channel_write(txHandle, p + off, bytes - off, &w, 25);
    if (e != ESP_OK && e != ESP_ERR_TIMEOUT)
      break;
    off += w;
    if (w == 0 && ++stalls > 4)
      break;
  }
  txPos = 0;
}

static std::atomic<bool> s_audioSleepQuiesced{false};
static std::atomic<bool> s_sleepTxDisabled{false};
static std::atomic<bool> s_sleepRxDisabled{false};
static std::atomic<bool> s_sleepMicYieldOwned{false};

bool spkWriteAll(const void *data, size_t bytes) {
  if (!txHandle)
    return false;

  const uint8_t *p = (const uint8_t *)data;
  size_t off = 0;
  int stalls = 0;

  while (off < bytes) {
    // H6: cancel applies to all owners (speech + tones); bounded stall (20ms * 5 = 100ms)
    if (cancelRequest || s_audioSleepQuiesced.load(std::memory_order_acquire))
      return false;
    size_t w = 0;
    esp_err_t e = i2s_channel_write(txHandle, p + off, bytes - off, &w, 20);
    if (e != ESP_OK && e != ESP_ERR_TIMEOUT) {
      size_t dropped = bytes - off;
      s_spkDroppedBytes.fetch_add((uint32_t)dropped, std::memory_order_relaxed);
      Serial.printf("[AUDIO] WARN: speaker write dropped %u bytes\n",
                    (unsigned)dropped);
      return false;
    }
    off += w;
    if (w == 0 && ++stalls > 5) {
      size_t dropped = bytes - off;
      s_spkDroppedBytes.fetch_add((uint32_t)dropped, std::memory_order_relaxed);
      Serial.printf("[AUDIO] WARN: speaker write dropped %u bytes\n",
                    (unsigned)dropped);
      return false;
    }
  }
  return true;
}

bool spkFlush() {
  if (txPos > 0) {
    size_t bytes = (size_t)txPos * 2 * sizeof(int32_t);
    txPos = 0;
    s_lastSpeechPushAt.store(millis(), std::memory_order_relaxed);
    return spkWriteAll(txBuf, bytes);
  }
  return true;
}

// Call once before a speech stream starts. Speech takes priority over tones.
void spkBeginSpeech() {
  if (s_audioSleepQuiesced.load(std::memory_order_acquire))
    return;
  powerNotifyActivity();
  s_spkMusicMode.store(false, std::memory_order_relaxed);
  if (spkOwner.load() != SPK_SPEECH) {
    tonePlaying.store(false);
    s_toneMouthAmplitude.store(0.0f);
    resetLipSyncState();
    resetSpeechDsp();
    s_speechFadeInIdx = 0;
    s_lastSpeechOut = 0.0f;
    s_ttsSpeechStarted = false;
    s_ttsSilentRun = 0;
    s_spkDroppedBytes.store(0, std::memory_order_relaxed);
    s_ttsSilenceDroppedSamples.store(0, std::memory_order_relaxed);
    s_ttsMaxSilentRunSamples.store(0, std::memory_order_relaxed);
    txPos = 0;
    s_lastSpeechPushAt.store(millis());
    spkOwner.store(SPK_SPEECH);
  }
}

void spkBeginMusic() {
  spkBeginSpeech();
  s_spkMusicMode.store(true, std::memory_order_relaxed);
}

void spkSetSpeechContinuation(bool on) {
  s_spkSpeechContinuation.store(on, std::memory_order_relaxed);
}

bool spkTryClaimSpeechOwner() {
  SpkOwner expected = SPK_NONE;
  return spkOwner.compare_exchange_strong(expected, SPK_SPEECH,
                                          std::memory_order_acq_rel) ||
         spkOwner.load(std::memory_order_acquire) == SPK_SPEECH;
}

void spkReleaseSpeechOwner() {
  SpkOwner expected = SPK_SPEECH;
  spkOwner.compare_exchange_strong(expected, SPK_NONE,
                                   std::memory_order_acq_rel);
}

void toneStop() {
  clearTonePlayerState();
  if (spkOwner.load() == SPK_TONE) {
    spkOwner.store(SPK_NONE);
  }
}

float getSpeechAmplitude() { return s_speechAmplitude.load(); }

void decaySpeechAmplitude(float factor) {
  float a = s_speechAmplitude.load(std::memory_order_relaxed) * factor;
  if (a < 0.001f)
    a = 0.0f;
  s_speechAmplitude.store(a, std::memory_order_relaxed);
}

float getSpeechBrightness() { return s_speechBrightness.load(); }

float getSpeechStress() { return s_speechStress.load(); }

float getToneMouthAmplitude() { return s_toneMouthAmplitude.load(); }

float getTonePitchNorm() { return s_tonePitchNorm.load(); }

// Call when a speech stream ends. Flushes remaining samples (when not
// cancelled), smoothly ramps to zero, and releases the speaker so tones can
// play again.
void spkEndSpeech() {
  bool hadSpeech =
      (spkOwner.load() == SPK_SPEECH || fabsf(s_lastSpeechOut) > 1.0f);
  if (!cancelRequest && spkOwner.load() == SPK_SPEECH) {
    spkFlush();
  } else {
    txPos = 0;
  }
  if (hadSpeech) {
    int remSlots = s_lipDelayActive.load(std::memory_order_relaxed) - 1;
    spkWriteRampToZero();
    if (remSlots >= 0 && !cancelRequest && !startRecording && txHandle &&
        spkOwner.load() == SPK_SPEECH) {
      constexpr size_t kTailFrames = 256;
      const size_t tailBytes = kTailFrames * 2 * sizeof(int32_t);
      memset(txBuf, 0, tailBytes);
      const uint8_t *zPtr = (const uint8_t *)txBuf;
      const bool onUiCore = (xTaskGetCurrentTaskHandle() == loopTaskHandle);
      for (int s = remSlots; s >= 0; s--) {
        if (cancelRequest || startRecording)
          break;
        int remIdx = (s_lipWrite - 1 - s + kLipRingSize) & (kLipRingSize - 1);
        s_speechAmplitude = s_lipRing[remIdx].amp;
        s_speechBrightness = s_lipRing[remIdx].bright;
        size_t off = 0;
        int stalls = 0;
        while (off < tailBytes && !cancelRequest && !startRecording) {
          size_t w = 0;
          esp_err_t e =
              i2s_channel_write(txHandle, zPtr + off, tailBytes - off, &w, 25);
          if (e != ESP_OK && e != ESP_ERR_TIMEOUT)
            break;
          off += w;
          if (w == 0 && ++stalls > 2)
            break;
        }
        if (onUiCore) {
          serviceUi();
        }
      }
    }
  }
  resetLipSyncState();
  s_speechFadeInIdx = 0;
  s_lastSpeechOut = 0.0f;
  s_spkSpeechContinuation.store(false, std::memory_order_relaxed);
  s_spkMusicMode.store(false, std::memory_order_relaxed);
  s_spkWhisperMode.store(false, std::memory_order_relaxed);
  if (spkOwner.load() == SPK_SPEECH) {
    spkOwner.store(SPK_NONE);
  }
  if (hadSpeech) {
    wakeWordSuppressUntil(millis() + 400UL);
  }
}

// Cuts off speech with a short pop-free fade-out without flushing leftover
// buffer
void spkAbortSpeech() {
  bool hadSpeech =
      (spkOwner.load() == SPK_SPEECH || fabsf(s_lastSpeechOut) > 1.0f);
  txPos = 0;
  clearTonePlayerState();
  if (hadSpeech) {
    spkWriteRampToZero();
  }
  resetLipSyncState();
  s_speechFadeInIdx = 0;
  s_lastSpeechOut = 0.0f;
  s_spkSpeechContinuation.store(false, std::memory_order_relaxed);
  s_spkMusicMode.store(false, std::memory_order_relaxed);
  s_spkWhisperMode.store(false, std::memory_order_relaxed);
  spkOwner.store(SPK_NONE);
  if (hadSpeech) {
    wakeWordSuppressUntil(millis() + 400UL);
  }
}

static void audioSleepRollback(const char *reason) {
  if (s_sleepRxDisabled.load(std::memory_order_acquire) && rxHandle) {
    esp_err_t e = i2s_channel_enable(rxHandle);
    if (e == ESP_OK) {
      s_sleepRxDisabled.store(false, std::memory_order_release);
    } else {
      Serial.printf("[AUDIO] rollback i2s_channel_enable(rx) err=0x%x\n", e);
    }
  }
  if (s_sleepTxDisabled.load(std::memory_order_acquire) && txHandle) {
    esp_err_t e = i2s_channel_enable(txHandle);
    if (e == ESP_OK) {
      s_sleepTxDisabled.store(false, std::memory_order_release);
    } else {
      Serial.printf("[AUDIO] rollback i2s_channel_enable(tx) err=0x%x\n", e);
    }
  }
  if (s_sleepMicYieldOwned.exchange(false, std::memory_order_acq_rel)) {
    wakeWordReleaseMic();
  }
  cancelRequest = false;
  s_audioSleepQuiesced.store(false, std::memory_order_release);
  Serial.printf("[AUDIO] audioSleepPrepare rolled back: %s\n", reason);
}

// Prepares audio hardware for light or deep sleep: quiesces speech/tones,
// waits for the TX owner to go idle, and disables I2S TX and RX DMA channels.
bool audioSleepPrepare() {
  s_audioSleepQuiesced.store(true, std::memory_order_release);
  cancelRequest = true;
  spkEndSpeech();
  clearTonePlayerState();
  resetLipSyncState();

  uint32_t waitStart = millis();
  while ((spkOwner.load(std::memory_order_acquire) != SPK_NONE ||
          isTonePlaying()) &&
         (uint32_t)(millis() - waitStart) < 100UL) {
    delay(2);
  }
  if (spkOwner.load(std::memory_order_acquire) != SPK_NONE || isTonePlaying()) {
    audioSleepRollback("tx owner busy timeout");
    return false;
  }

  if (txHandle && !s_sleepTxDisabled.load(std::memory_order_acquire)) {
    esp_err_t txErr = i2s_channel_disable(txHandle);
    if (txErr != ESP_OK) {
      Serial.printf("[AUDIO] i2s_channel_disable(tx) err=0x%x\n", txErr);
      audioSleepRollback("tx disable failed");
      return false;
    }
    s_sleepTxDisabled.store(true, std::memory_order_release);
  }

  if (rxHandle && !s_sleepRxDisabled.load(std::memory_order_acquire)) {
    if (!wakeWordAcquireMic(150)) {
      // wakeWordAcquireMic sets the yield flag even on timeout; undo our own attempt.
      wakeWordReleaseMic();
      audioSleepRollback("wakeWordAcquireMic timeout");
      return false;
    }
    s_sleepMicYieldOwned.store(true, std::memory_order_release);
    if (!audioRxLock(150)) {
      audioSleepRollback("audioRxLock timeout");
      return false;
    }
    esp_err_t rxErr = i2s_channel_disable(rxHandle);
    audioRxUnlock();
    if (rxErr != ESP_OK) {
      Serial.printf("[AUDIO] i2s_channel_disable(rx) err=0x%x\n", rxErr);
      audioSleepRollback("rx disable failed");
      return false;
    }
    s_sleepRxDisabled.store(true, std::memory_order_release);
  }
  return true;
}

// Re-enables only the I2S channels that audioSleepPrepare() disabled.
void audioSleepWake() {
  bool txOk = true;
  bool rxOk = true;
  if (s_sleepTxDisabled.load(std::memory_order_acquire) && txHandle) {
    esp_err_t txErr = i2s_channel_enable(txHandle);
    if (txErr == ESP_OK) {
      s_sleepTxDisabled.store(false, std::memory_order_release);
    } else {
      txOk = false;
      Serial.printf("[AUDIO] i2s_channel_enable(tx) err=0x%x\n", txErr);
    }
  }
  if (s_sleepRxDisabled.load(std::memory_order_acquire) && rxHandle) {
    esp_err_t rxErr = i2s_channel_enable(rxHandle);
    if (rxErr == ESP_OK) {
      s_sleepRxDisabled.store(false, std::memory_order_release);
    } else {
      rxOk = false;
      Serial.printf("[AUDIO] i2s_channel_enable(rx) err=0x%x\n", rxErr);
    }
  }
  if (s_sleepMicYieldOwned.exchange(false, std::memory_order_acq_rel)) {
    wakeWordReleaseMic();
  }
  if (txOk && rxOk) {
    cancelRequest = false;
    s_audioSleepQuiesced.store(false, std::memory_order_release);
  }
}

extern bool ttsIsAsyncActive();

void spkPushSample(int16_t s) {
  if (cancelRequest || s_audioSleepQuiesced.load(std::memory_order_acquire))
    return;
  // H2: block-level timing updated in spkFlush(), not per-sample millis()
  if (spkOwner.load() != SPK_SPEECH)
    spkBeginSpeech();

  // Silence trimming is performed on the producer side (ttsRingPushSample) when
  // async ring streaming is active so ring_ms always equals real playable time.
  const bool musicMode = s_spkMusicMode.load(std::memory_order_relaxed);
  if (!musicMode && !ttsIsAsyncActive()) {
    int32_t absRaw = (s < 0) ? -(int32_t)s : (int32_t)s;
    if (!s_ttsSpeechStarted) {
      if (absRaw > TTS_SILENCE_THRESH) {
        s_ttsSpeechStarted = true;
        s_ttsSilentRun = 0;
      } else if (++s_ttsSilentRun > TTS_LEADING_KEEP_SAMPLES) {
        s_ttsSilenceDroppedSamples.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    } else if (absRaw <= TTS_SILENCE_THRESH) {
      if (++s_ttsSilentRun > s_ttsMaxSilentRunSamples.load(std::memory_order_relaxed)) {
        s_ttsMaxSilentRunSamples.store(s_ttsSilentRun, std::memory_order_relaxed);
      }
      if (s_ttsSilentRun > TTS_PAUSE_KEEP_SAMPLES) {
        s_ttsSilenceDroppedSamples.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    } else {
      s_ttsSilentRun = 0;
    }
  }

  // Delayed 2-band envelope tracking for DMA-aligned viseme lip sync
  float fs = (float)s * (1.0f / 32768.0f);
  float absSample = fabsf(fs);
  s_lpState =
      s_lpState * 0.82f + fs * 0.18f; // ~500 Hz crossover lowpass (DC gain = 1)
  float highDiff = fabsf(fs - s_lpState); // >500 Hz highpass complement

  s_blkAbsSum += absSample;
  if (absSample > s_blkPeak)
    s_blkPeak = absSample;
  s_blkLowSum += fabsf(s_lpState);
  s_blkHighSum += highDiff;

  if (++s_blkSamples >= 256) {
    float meanAmp = s_blkAbsSum * (1.0f / 256.0f);
    // Blend peak & mean so syllables punch open cleanly without clipping out
    // pauses
    float blkEnv = 0.55f * s_blkPeak + 0.45f * meanAmp;

    float lowMean = s_blkLowSum * (1.0f / 256.0f);
    float highMean = s_blkHighSum * (1.0f / 256.0f);
    float denom = lowMean + highMean + 0.002f;
    float rawBright = (highMean / denom - 0.34f) * 2.0f;
    if (rawBright < 0.0f)
      rawBright = 0.0f;
    if (rawBright > 1.0f)
      rawBright = 1.0f;

    if (blkEnv > s_envAmp) {
      s_envAmp = s_envAmp * 0.30f + blkEnv * 0.70f;
    } else {
      s_envAmp = s_envAmp * 0.45f + blkEnv * 0.55f;
    }
    s_envBright = s_envBright * 0.60f + rawBright * 0.40f;

    float dAmp = blkEnv - s_prevBlkEnv;
    if (dAmp < 0.0f)
      dAmp = 0.0f;
    s_prevBlkEnv = s_prevBlkEnv * 0.65f + blkEnv * 0.35f;
    float rawStress = dAmp * 4.8f + fmaxf(0.0f, blkEnv - 0.14f) * 2.1f;
    if (rawStress > 1.0f)
      rawStress = 1.0f;
    if (rawStress > s_envStress) {
      s_envStress = s_envStress * 0.35f + rawStress * 0.65f;
    } else {
      s_envStress = s_envStress * 0.82f + rawStress * 0.18f;
    }

    s_lipRing[s_lipWrite].amp = s_envAmp;
    s_lipRing[s_lipWrite].bright = s_envBright;
    s_lipRing[s_lipWrite].stress = s_envStress;
    s_lipWrite = (s_lipWrite + 1) & (kLipRingSize - 1);
    if (s_lipCount < kLipRingSize)
      s_lipCount++;

    // HI3: DMA ring = 8 * 256 / 16000Hz = 128ms; each lip slot = 256 samples = 16ms.
    // delaySlots = 11 -> 176ms (matches 192ms DMA cushion within 1 face frame).
    int delaySlots = 11;
    if (delaySlots >= s_lipCount)
      delaySlots = s_lipCount - 1;
    s_lipDelayActive.store(delaySlots, std::memory_order_relaxed);
    int readIdx =
        (s_lipWrite - 1 - delaySlots + kLipRingSize) & (kLipRingSize - 1);
    s_speechAmplitude = s_lipRing[readIdx].amp;
    s_speechBrightness = s_lipRing[readIdx].bright;
    s_speechStress = s_lipRing[readIdx].stress;

    s_blkSamples = 0;
    s_blkAbsSum = 0.0f;
    s_blkPeak = 0.0f;
    s_blkLowSum = 0.0f;
    s_blkHighSum = 0.0f;
  }

  float gain = audioVolumeGain();
  if (!s_spkSpeechContinuation.load(std::memory_order_relaxed) &&
      s_speechFadeInIdx < SPEECH_FADE_IN_SAMPLES) {
    float t = (float)s_speechFadeInIdx / (float)SPEECH_FADE_IN_SAMPLES;
    gain *= (t * t * (3.0f - 2.0f * t));
    s_speechFadeInIdx++;
  }
  float outSample;
  if (musicMode) {
    outSample = (float)s * gain;
    constexpr float kMusicKnee = 23593.0f; // 0.72 * 32768
    constexpr float kMusicCap = 27853.0f;  // 0.85 * 32768
    constexpr float kMusicSpan = kMusicCap - kMusicKnee;
    if (outSample > kMusicKnee) {
      float diff = outSample - kMusicKnee;
      outSample = kMusicKnee + kMusicSpan * (diff / (kMusicSpan + diff));
    } else if (outSample < -kMusicKnee) {
      float diff = -outSample - kMusicKnee;
      outSample = -(kMusicKnee + kMusicSpan * (diff / (kMusicSpan + diff)));
    }
    if (outSample > 32767.0f)
      outSample = 32767.0f;
    else if (outSample < -32768.0f)
      outSample = -32768.0f;
  } else {
    outSample = levelAndLimitSpeechSample(processSpeechDsp((float)s), gain);
  }
  s_lastSpeechOut = outSample;
  int32_t v = audioToFrame32(outSample);
  txBuf[txPos * 2] = v;
  txBuf[txPos * 2 + 1] = v;
  if (++txPos >= TX_FRAMES)
    spkFlush();
}

// ============================================================
// WAV HEADER
bool spkIsOwnerNone() { return spkOwner.load() == SPK_NONE; }

// ============================================================
void makeWavHeader(uint8_t *h, uint32_t dataSize) {
  memset(h, 0, 44);
  uint32_t fileSize = (dataSize == 0xFFFFFFFF) ? 0xFFFFFFFF : (dataSize + 36);
  uint32_t byteRate = SAMPLE_RATE * 2;

  memcpy(h, "RIFF", 4);
  h[4] = fileSize;
  h[5] = fileSize >> 8;
  h[6] = fileSize >> 16;
  h[7] = fileSize >> 24;
  memcpy(h + 8, "WAVE", 4);
  memcpy(h + 12, "fmt ", 4);
  h[16] = 16; // PCM chunk size
  h[20] = 1;  // PCM format
  h[22] = 1;  // mono
  h[24] = (uint8_t)(SAMPLE_RATE & 0xFF);
  h[25] = SAMPLE_RATE >> 8;
  h[26] = SAMPLE_RATE >> 16;
  h[27] = SAMPLE_RATE >> 24;
  h[28] = (uint8_t)(byteRate & 0xFF);
  h[29] = byteRate >> 8;
  h[30] = byteRate >> 16;
  h[31] = byteRate >> 24;
  h[32] = 2;  // block align
  h[34] = 16; // bits per sample
  memcpy(h + 36, "data", 4);
  h[40] = dataSize;
  h[41] = dataSize >> 8;
  h[42] = dataSize >> 16;
  h[43] = dataSize >> 24;
}

