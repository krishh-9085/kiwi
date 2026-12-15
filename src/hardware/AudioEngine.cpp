#include "hardware/AudioEngine.h"
#include "config/HardwareConfig.h"
#include "core/Timing.h"
#include "hardware/WakeWordEngine.h"
#include "hardware/shinchan_dance_audio.h"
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

enum SpkOwner : uint8_t { SPK_NONE, SPK_TONE, SPK_SPEECH };
static std::atomic<SpkOwner> spkOwner{SPK_NONE};
static std::atomic<bool> s_adpcmActive{false};
static std::atomic<uint32_t> s_lastSpeechPushAt{0};

// ---- Sample helpers ---------------------------------------------------------

// Soft-clip a sample given in int16 units and return a left-justified 32-bit
// I2S frame value. Under SPEAKER_COIN_8OHM_1W, a C1-continuous knee above 0.76f
// prevents coil buzz/square clipping on 1W coin speakers while staying linear
// below.
static inline int32_t toFrame32(float x) {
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

// Fast quadratic sine approximation on radians (<0.001 max error, zero ROM calls)
static inline float fastSinRad(float x) {
  constexpr float kTwoPi = 6.28318530718f;
  constexpr float kInvTwoPi = 0.15915494309f;
  x -= floorf((x + (float)M_PI) * kInvTwoPi) * kTwoPi;
  float t = x * (1.0f / (float)M_PI);
  float y = 4.0f * t * (1.0f - fabsf(t));
  return 0.225f * (y * fabsf(y) - y) + y;
}

static inline float fastCosRad(float x) {
  return fastSinRad(x + 1.57079632679f);
}

static std::atomic<bool> s_spkMusicMode{false};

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
  float noiseGateMul = 1.0f;
  if (s_inAgcEnv < 0.012f) {
    if (s_inAgcEnv <= 0.003f) {
      noiseGateMul = 0.15f;
    } else {
      noiseGateMul = 0.15f + 0.85f * ((s_inAgcEnv - 0.003f) / 0.009f);
    }
  }

  float effectiveGain = volGain;
  if (s_inAgcEnv > 0.015f) {
    float volNorm = volGain / SPEAKER_MAX_GAIN;
    float desiredGain = (0.38f * volNorm) / s_inAgcEnv;
    float gate = (s_inAgcEnv - 0.015f) * 50.0f;
    if (gate > 1.0f)
      gate = 1.0f;
    float maxGain = volGain * 1.85f;
    if (desiredGain > maxGain)
      desiredGain = maxGain;
    if (desiredGain > volGain) {
      effectiveGain = volGain + gate * (desiredGain - volGain);
    }
  }

  float boosted = dspSample * (effectiveGain * noiseGateMul);
  // Instant sample-by-sample soft-knee limiter (zero AGC volume-ducking or
  // transient overshoot clipping)
  constexpr float kSoftKnee = 26870.0f; // 0.82 * 32768
  constexpr float kSoftCap = 31785.0f;  // 0.97 * 32768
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

// Perceptual volume curve: speakerVolume 0..100 -> gain 0..SPEAKER_MAX_GAIN.
// Cached so 16kHz speech/tone loops never recompute powf()/sqrtf() per sample.
static inline float volumeGain() {
  static int s_lastVol = -1;
  static float s_cachedGain = 0.0f;
  int vol = speakerVolume;
  if (vol != s_lastVol) {
    s_lastVol = vol;
    if (vol <= 0) {
      s_cachedGain = 0.0f;
    } else if (vol >= 100) {
      s_cachedGain = SPEAKER_MAX_GAIN;
    } else {
      float v = (float)vol * 0.01f;
#if SPEAKER_COIN_8OHM_1W
      s_cachedGain = powf(v, 1.10f) * SPEAKER_MAX_GAIN;
#else
      s_cachedGain = (v * sqrtf(v)) * SPEAKER_MAX_GAIN;
#endif
    }
  }
  return s_cachedGain;
}

// ----------
// TONE & SPEECH TX BUFFERING
// ----------
static_assert(TX_FRAMES >= TONE_BLOCK_FRAMES,
              "TX_FRAMES must be >= TONE_BLOCK_FRAMES");
static int32_t txBuf[TX_FRAMES * 2];
static int txPos = 0;

// ============================================================
// CUTE ROBOT VOCAL & TONE SYNTHESIZER (Wall-E / EMO Engine)
// ============================================================
static Tone toneQueue[32];
static int toneCount = 0;
static int toneIndex = 0;
static uint32_t toneStartTime = 0;
static uint32_t toneNoteSamplesWritten = 0;
static uint32_t toneNoteTotalSamples = 0;
static uint32_t toneTotalSamplesSent = 0;
static uint32_t toneTailUntilMs = 0;
static std::atomic<bool> tonePlaying{false};
static bool s_toneMoveMouth = false;
static float s_toneGainScale = 1.0f;
static std::atomic<float> s_speechAmplitude{0.0f};
static std::atomic<float> s_speechBrightness{0.3f};
static std::atomic<float> s_speechStress{0.0f};
static std::atomic<float> s_toneMouthAmplitude{0.0f};
static std::atomic<float> s_tonePitchNorm{0.5f};
static float tonePhase = 0.0f;
static float vibPhase = 0.0f;
static float tremPhase = 0.0f;

static inline uint32_t toneMsToSamples(int ms) {
  if (ms <= 0)
    return 0;
  return (uint32_t)(((uint64_t)ms * (uint64_t)SAMPLE_RATE + 500ULL) / 1000ULL);
}

static inline void clearTonePlayerState() {
  tonePlaying.store(false);
  toneCount = 0;
  toneIndex = 0;
  toneNoteSamplesWritten = 0;
  toneNoteTotalSamples = 0;
  toneTotalSamplesSent = 0;
  toneTailUntilMs = 0;
  s_toneMouthAmplitude.store(0.0f);
}

void playToneQueue(const Tone *tones, int count, bool lipSync, float gainScale) {
  powerNotifyActivity();
  if (spkOwner.load() == SPK_SPEECH) {
    bool speechRecentlyActive = busyProcessing ||
                                (millis() - s_lastSpeechPushAt.load() < 1000UL);
    if (!speechRecentlyActive) {
      // Auto-recover only if speech finished and lock was genuinely orphaned
      spkOwner.store(SPK_NONE);
    } else {
      return;
    }
  }
  if (count <= 0 || !tones)
    return;
  if (count > 32)
    count = 32;
  if (gainScale < 0.05f)
    gainScale = 0.05f;
  else if (gainScale > 1.0f)
    gainScale = 1.0f;
  for (int i = 0; i < count; i++)
    toneQueue[i] = tones[i];
  toneCount = count;
  toneIndex = 0;
  toneStartTime = millis();
  toneNoteSamplesWritten = 0;
  toneNoteTotalSamples = toneMsToSamples(toneQueue[0].ms);
  toneTotalSamplesSent = 0;
  toneTailUntilMs = 0;
  tonePhase = 0.0f;
  vibPhase = 0.0f;
  tremPhase = 0.0f;
  txPos = 0;
  s_toneMoveMouth = lipSync;
  s_toneGainScale = gainScale;
  if (!lipSync) {
    s_toneMouthAmplitude.store(0.0f);
  }
  tonePlaying.store(true);
  spkOwner.store(SPK_TONE);
}

bool isTonePlaying() { return tonePlaying.load(); }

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

static void resetLipSyncState() {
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

void updateTonePlayer() {
  if (!tonePlaying.load()) {
    s_toneMouthAmplitude.store(0.0f);
    return;
  }

  // Auto-recover if speaker owner changed or hardware was detached
  if (!txHandle || spkOwner.load() != SPK_TONE) {
    clearTonePlayerState();
    return;
  }

  uint32_t now = millis();

  // Wait cleanly for buffered DMA tail after final note samples were queued
  if (toneTailUntilMs != 0) {
    if ((int32_t)(now - toneTailUntilMs) >= 0) {
      tonePlaying.store(false);
      toneTailUntilMs = 0;
      spkOwner.store(SPK_NONE);
      s_toneMouthAmplitude.store(0.0f);
      if (!busyProcessing && !startRecording) {
        wakeWordSuppressUntil(now + 500UL);
      }
    }
    return;
  }

  // Pace synthesis cleanly inside the 96 ms (6 x 256) TX DMA ring.
  constexpr uint32_t lookaheadMs = 64UL;
  constexpr int maxBlocks = 4;
  uint32_t elapsedMs = now - toneStartTime;
  uint32_t sentMs = (uint32_t)(((uint64_t)toneTotalSamplesSent * 1000ULL) /
                               (uint64_t)SAMPLE_RATE);
  if (sentMs > elapsedMs + lookaheadMs) {
    return;
  }

  constexpr float kInvSampleRate = 1.0f / (float)SAMPLE_RATE;
  constexpr float kTwoPiOverSr = (2.0f * (float)M_PI) * kInvSampleRate;
  int32_t *const buf = txBuf;
  const size_t blockBytes = (size_t)TONE_BLOCK_FRAMES * 2 * sizeof(int32_t);
  const float amp = 32767.0f * TONE_PEAK_FRACTION * volumeGain() * s_toneGainScale;

  int cachedNoteIdx = -1;
  float noteDuration = 0.0f;
  float noteAttack = 0.0f;
  float noteRelease = 0.0f;
  float noteInvAttack = 0.0f;
  float noteInvRelease = 0.0f;
  float noteInvDuration = 0.0f;
  float noteBellAttack = 0.0f;
  float noteInvBellAttack = 0.0f;
  float noteInvDecayDur = 0.0f;
  float noteFreqSpan = 0.0f;
  float noteVibStep = 0.0f;
  bool noteHasSlide = false;
  bool noteHasVib = false;
  bool noteIsVocal = false;

  for (int blk = 0; blk < maxBlocks; blk++) {
    elapsedMs = millis() - toneStartTime;
    sentMs = (uint32_t)(((uint64_t)toneTotalSamplesSent * 1000ULL) /
                        (uint64_t)SAMPLE_RATE);
    if (sentMs > elapsedMs + lookaheadMs) {
      break;
    }

    while (toneIndex < toneCount && toneNoteTotalSamples == 0) {
      toneIndex++;
      toneNoteSamplesWritten = 0;
      if (toneIndex < toneCount) {
        toneNoteTotalSamples = toneMsToSamples(toneQueue[toneIndex].ms);
      }
    }
    if (toneIndex >= toneCount) {
      uint32_t remainMs = (sentMs > elapsedMs) ? (sentMs - elapsedMs) : 0;
      if (remainMs == 0) {
        tonePlaying.store(false);
        spkOwner.store(SPK_NONE);
        s_toneMouthAmplitude.store(0.0f);
        if (!busyProcessing && !startRecording) {
          wakeWordSuppressUntil(millis() + 500UL);
        }
      } else {
        toneTailUntilMs = millis() + remainMs;
      }
      return;
    }

    bool blockHasVocal = false;
    float blockEnvSum = 0.0f;
    float blockFreqMid = toneQueue[toneIndex].freq;
    int activeFrames = 0;

    for (int i = 0; i < TONE_BLOCK_FRAMES; i++) {
      while (toneIndex < toneCount &&
             toneNoteSamplesWritten >= toneNoteTotalSamples) {
        toneIndex++;
        toneNoteSamplesWritten = 0;
        tonePhase = 0.0f;
        vibPhase = 0.0f;
        if (toneIndex < toneCount) {
          toneNoteTotalSamples = toneMsToSamples(toneQueue[toneIndex].ms);
        }
      }
      if (toneIndex >= toneCount) {
        buf[i * 2] = 0;
        buf[i * 2 + 1] = 0;
        continue;
      }

      const Tone &cur = toneQueue[toneIndex];
      if (cachedNoteIdx != toneIndex) {
        cachedNoteIdx = toneIndex;
        noteDuration = (float)toneNoteTotalSamples * kInvSampleRate;
        noteAttack = fminf(0.015f, noteDuration * 0.25f);
        noteRelease = fminf(0.025f, noteDuration * 0.35f);
        noteInvAttack = (noteAttack > 0.001f) ? (1.0f / noteAttack) : 0.0f;
        noteInvRelease = (noteRelease > 0.001f) ? (1.0f / noteRelease) : 0.0f;
        noteInvDuration =
            (noteDuration > 0.0001f) ? (1.0f / noteDuration) : 0.0f;
        noteBellAttack = fminf(0.004f, noteDuration * 0.25f);
        noteInvBellAttack =
            (noteBellAttack > 0.0001f) ? (1.0f / noteBellAttack) : 0.0f;
        float decayDur = noteDuration - noteBellAttack;
        noteInvDecayDur = (decayDur > 0.0001f) ? (1.0f / decayDur) : 0.0f;
        noteHasSlide = (cur.endFreq > 1.0f);
        noteFreqSpan = noteHasSlide ? (cur.endFreq - cur.freq) : 0.0f;
        noteHasVib = (cur.vibDepth > 0.1f && cur.vibRate > 0.1f);
        noteVibStep = noteHasVib ? (kTwoPiOverSr * cur.vibRate) : 0.0f;
        noteIsVocal =
            s_toneMoveMouth &&
            (cur.shape == SHAPE_WARM_VOCAL || cur.shape == SHAPE_WARBLE ||
             cur.shape == SHAPE_CHIRP || cur.shape == SHAPE_PURR);
      }

      uint32_t sampleIdx = toneNoteSamplesWritten++;
      activeFrames++;

      // Silence / rest pause if freq <= 1.0f
      if (cur.freq <= 1.0f) {
        buf[i * 2] = 0;
        buf[i * 2 + 1] = 0;
        continue;
      }

      const float t = (float)sampleIdx * kInvSampleRate;

      // Smooth Hann-tapered envelope eliminates sharp digital click transients
      float env = 1.0f;
      if (cur.shape == SHAPE_BELL) {
        // Natural acoustic bell/chime percussive envelope
        if (noteInvBellAttack > 0.0f && t < noteBellAttack) {
          env = 0.5f * (1.0f - cosf((float)M_PI * (t * noteInvBellAttack)));
        } else {
          float decayProgress = (noteInvDecayDur > 0.0f)
                                    ? ((t - noteBellAttack) * noteInvDecayDur)
                                    : 1.0f;
          if (decayProgress < 0.0f)
            decayProgress = 0.0f;
          if (decayProgress > 1.0f)
            decayProgress = 1.0f;
          float d = 1.0f - decayProgress;
          env = d * d * (0.85f * d + 0.15f);
        }
      } else {
        if (noteInvAttack > 0.0f && t < noteAttack) {
          env = 0.5f * (1.0f - cosf((float)M_PI * (t * noteInvAttack)));
        } else if (noteInvRelease > 0.0f && t > noteDuration - noteRelease) {
          float rProg = (t - (noteDuration - noteRelease)) * noteInvRelease;
          if (rProg > 1.0f)
            rProg = 1.0f;
          env = 0.5f * (1.0f + fastCosRad((float)M_PI * rProg));
        }
      }
      if (env < 0.0f)
        env = 0.0f;
      else if (env > 1.0f)
        env = 1.0f;

      // Smooth pitch interpolation (glissando / slide)
      float instFreq = cur.freq;
      if (noteHasSlide) {
        float progress =
            (noteInvDuration > 0.0f) ? (t * noteInvDuration) : 1.0f;
        if (progress < 0.0f)
          progress = 0.0f;
        else if (progress > 1.0f)
          progress = 1.0f;
        instFreq += noteFreqSpan * progress;
      }

      // Vibrato / FM modulation
      if (noteHasVib) {
        instFreq += fastSinRad(vibPhase) * cur.vibDepth;
        vibPhase += noteVibStep;
        if (vibPhase >= 2.0f * (float)M_PI)
          vibPhase -= 2.0f * (float)M_PI;
      }

      // Phase step accumulator
      tonePhase += kTwoPiOverSr * instFreq;
      if (tonePhase >= 2.0f * (float)M_PI)
        tonePhase -= 2.0f * (float)M_PI;

      const bool needBaseSin =
          (cur.shape != SHAPE_WARBLE && cur.shape != SHAPE_BREATH);
      const float s1 = needBaseSin ? fastSinRad(tonePhase) : 0.0f;
      bool needSubHarm = false;
#if SPEAKER_COIN_8OHM_1W
      needSubHarm = needBaseSin && (instFreq < 220.0f);
#endif
      const bool needS2 =
          needBaseSin &&
          (needSubHarm ||
           (cur.shape == SHAPE_WARM_VOCAL || cur.shape == SHAPE_PURR ||
            cur.shape == SHAPE_CHIRP || cur.shape == SHAPE_BELL));
      const float s2 = needS2 ? (2.0f * s1 * fastCosRad(tonePhase)) : 0.0f;
      const bool needS3 =
          needBaseSin && (needSubHarm || (cur.shape == SHAPE_WARM_VOCAL));
      const float s3 = needS3 ? (s1 * (3.0f - 4.0f * s1 * s1)) : 0.0f;

      // Harmonic & timbre shaping
      float raw = 0.0f;
      switch (cur.shape) {
      case SHAPE_WARM_VOCAL:
        raw = s1 * 0.70f + s2 * 0.22f + s3 * 0.08f;
        break;
      case SHAPE_PURR: {
        tremPhase += kTwoPiOverSr * 25.0f;
        if (tremPhase >= 2.0f * (float)M_PI)
          tremPhase -= 2.0f * (float)M_PI;
        float tremolo = 0.55f + 0.45f * fastSinRad(tremPhase);
        raw = (s1 * 0.75f + s2 * 0.25f) * tremolo;
        break;
      }
      case SHAPE_CHIRP:
        raw = s1 * 0.82f + s2 * 0.18f;
        break;
      case SHAPE_WARBLE: {
        float fmMod = fastSinRad(tonePhase * 1.5f) * 1.6f;
        raw = fastSinRad(tonePhase + fmMod) * 0.85f;
        break;
      }
      case SHAPE_BELL:
        raw = s1 * 0.74f + s2 * 0.16f + fastSinRad(2.756f * tonePhase) * 0.10f;
        break;
      case SHAPE_BREATH: {
        // Fast xorshift32 noise -> 1-pole resonant air filter tuned by instFreq
        static uint32_t s_breathRng = 0x9E3779B9UL;
        static float s_breathLp = 0.0f;
        static float s_breathHpPrev = 0.0f;
        s_breathRng ^= s_breathRng << 13;
        s_breathRng ^= s_breathRng >> 17;
        s_breathRng ^= s_breathRng << 5;
        float wn = ((float)(int32_t)(s_breathRng & 0xFFFF) / 32768.0f) - 1.0f;
        float alpha = instFreq / 3800.0f;
        if (alpha < 0.06f) alpha = 0.06f;
        if (alpha > 0.85f) alpha = 0.85f;
        s_breathLp += alpha * (wn - s_breathLp);
        float airy = s_breathLp - 0.35f * s_breathHpPrev;
        s_breathHpPrev = s_breathLp;
        raw = airy * 0.78f + (s1 * 0.75f + s2 * 0.25f) * 0.22f;
        break;
      }
      default: // SHAPE_SINE
        raw = s1;
        break;
      }

#if SPEAKER_COIN_8OHM_1W
      // Shift low notes (< 220 Hz) cleanly onto 2nd/3rd harmonics without
      // exceeding unity peak so small coin speakers stay loud and buzz-free
      if (needSubHarm) {
        raw = raw * 0.42f + s2 * 0.40f + s3 * 0.18f;
      }
      // Gently soften piercing >950 Hz chimes on 8-ohm coin speakers
      if (instFreq > 950.0f) {
        float trim = (instFreq - 950.0f) / 2200.0f;
        if (trim > 0.28f)
          trim = 0.28f;
        raw *= (1.0f - trim);
      }
#endif

      if (noteIsVocal) {
        blockHasVocal = true;
        blockEnvSum += env;
        if (i == TONE_BLOCK_FRAMES / 2) {
          blockFreqMid = instFreq;
        }
      }

      float s = raw * amp * env;
      int32_t v = toFrame32(s);
      buf[i * 2] = v;
      buf[i * 2 + 1] = v;
    }

    if (blockHasVocal && activeFrames > 0) {
      float meanEnv = blockEnvSum / (float)activeFrames;
      float pNorm = (blockFreqMid - 200.0f) / 900.0f;
      if (pNorm < 0.0f)
        pNorm = 0.0f;
      if (pNorm > 1.0f)
        pNorm = 1.0f;
      s_toneMouthAmplitude.store(fminf(1.0f, meanEnv * 0.85f));
      s_tonePitchNorm.store(pNorm);
    } else {
      s_toneMouthAmplitude.store(0.0f);
    }

    if (!spkWriteAll(buf, blockBytes)) {
      tonePlaying.store(false);
      toneTailUntilMs = 0;
      spkOwner.store(SPK_NONE);
      s_toneMouthAmplitude.store(0.0f);
      return;
    }
    toneTotalSamplesSent += TONE_BLOCK_FRAMES;
  }
}

// ============================================================
// WALL-E / EMO ROBOT VOCAL PRESETS (Warm, Soft & Cute)
// ============================================================

// Affectionate Wall-E Coo ("Awww <3")
void soundPetLove() {
  static const Tone t[] = {{380, 140, 580, SHAPE_WARM_VOCAL, 0, 0},
              {0, 25, 0, SHAPE_SINE, 0, 0},
              {720, 220, 480, SHAPE_WARM_VOCAL, 25, 14}};
  playToneQueue(t, 3, false, 0.72f);
}

// Cute Robot Tickle & Giggle (warm, playful chuckles)
void soundPetGiggle() {
  static const Tone t[] = {
      {540, 35, 680, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {600, 35, 740, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {660, 38, 820, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {720, 42, 880, SHAPE_WARM_VOCAL, 0, 0},   {0, 18, 0, SHAPE_SINE, 0, 0},
      {780, 75, 960, SHAPE_WARM_VOCAL, 20, 14}};
  playToneQueue(t, 9, false, 0.72f);
}

// Tiny Bashful Squeak / Murmur
void soundPetShy() {
  static const Tone t[] = {{440, 95, 620, SHAPE_WARM_VOCAL, 0, 0},
              {620, 160, 400, SHAPE_WARM_VOCAL, 20, 14}};
  playToneQueue(t, 2, false, 0.68f);
}

// Gentle, soft marimba/glockenspiel sparkle chime without piercing screech
void soundPetSparkle() {
  static const Tone t[] = {
      {587.3f, 45, 0, SHAPE_BELL, 0, 0},   // D5
      {784.0f, 48, 0, SHAPE_BELL, 0, 0},   // G5
      {987.8f, 55, 0, SHAPE_BELL, 0, 0},   // B5
      {1174.7f, 130, 0, SHAPE_BELL, 8, 6}  // D6 soft warm ring
  };
  playToneQueue(t, 4, false, 0.68f);
}

// Combined non-blocking coin + sparkle chime when fed
void soundFeedHappy() {
  static const Tone t[] = {
      {523.3f, 65, 0, SHAPE_BELL, 0, 0},   // C5
      {784.0f, 115, 0, SHAPE_BELL, 10, 7}, // G5
      {587.3f, 45, 0, SHAPE_BELL, 0, 0},   // D5
      {784.0f, 48, 0, SHAPE_BELL, 0, 0},   // G5
      {987.8f, 55, 0, SHAPE_BELL, 0, 0},   // B5
      {1174.7f, 130, 0, SHAPE_BELL, 8, 6}  // D6
  };
  playToneQueue(t, 6, false, 0.80f);
}

// Cute "Mwah / Squeak-Pop"
void soundPetKiss() {
  static const Tone t[] = {{480, 45, 860, SHAPE_WARM_VOCAL, 0, 0},
              {860, 50, 560, SHAPE_WARM_VOCAL, 0, 0}};
  playToneQueue(t, 2, false, 0.68f);
}

// Warm Purring Robot Kitten (low motor rumble + coo)
void soundPetCuddle() {
  static const Tone t[] = {{105, 140, 115, SHAPE_PURR, 0, 0},
              {115, 160, 125, SHAPE_PURR, 0, 0},
              {480, 90, 780, SHAPE_WARM_VOCAL, 0, 0}};
  playToneQueue(t, 3, false, 0.72f);
}

// Wall-E / BB-8 Excited Warble ("Ta-da!")
void soundPetPlayful() {
  static const Tone t[] = {{490, 60, 640, SHAPE_WARM_VOCAL, 0, 0},
              {640, 85, 820, SHAPE_WARM_VOCAL, 22, 14},
              {820, 110, 960, SHAPE_WARM_VOCAL, 16, 12}};
  playToneQueue(t, 3, false, 0.72f);
}

// Cute Robot Yawn & Sigh
void soundPetSleepy() {
  static const Tone t[] = {{340, 220, 560, SHAPE_WARM_VOCAL, 0, 0},
              {560, 360, 220, SHAPE_WARM_VOCAL, 16, 10}};
  playToneQueue(t, 2, false, 0.65f);
}

// Chest-Puffed Robot Fanfare
void soundPetProud() {
  static const Tone t[] = {{440, 70, 554, SHAPE_WARM_VOCAL, 0, 0},
              {554, 70, 659, SHAPE_WARM_VOCAL, 0, 0},
              {659, 90, 880, SHAPE_WARM_VOCAL, 0, 0},
              {880, 190, 1046, SHAPE_WARM_VOCAL, 20, 12}};
  playToneQueue(t, 4, false, 0.74f);
}

// Wall-E Iconic "Whoooa?!"
void soundPetSurprised() {
  static const Tone t[] = {{360, 100, 860, SHAPE_WARM_VOCAL, 0, 0},
              {860, 90, 760, SHAPE_WARM_VOCAL, 25, 14}};
  playToneQueue(t, 2, false, 0.72f);
}

// Luxurious Ambient Robot Wakeup Chime (Warm F-Major-9 acoustic marimba/celesta
// arpeggio)
void playBootChime() {
  static const Tone t[] = {
      {349.2f, 90, 0, SHAPE_BELL, 0, 0},  // F4 (warm foundational root note)
      {440.0f, 95, 0, SHAPE_BELL, 0, 0},  // A4 (major third warmth)
      {523.3f, 110, 0, SHAPE_BELL, 0, 0}, // C5 (pure fifth clarity)
      {659.3f, 280, 0, SHAPE_BELL, 8, 6}
      // E5 (major seventh resolution with gentle acoustic ring-out)
  };
  playToneQueue(t, 4);
}

// Wall-E Disappointed "Uh-Oh / Sad Wah"
void soundError() {
  static const Tone t[] = {{580, 110, 380, SHAPE_WARM_VOCAL, 0, 0},
              {0, 25, 0, SHAPE_SINE, 0, 0},
              {420, 180, 240, SHAPE_WARM_VOCAL, 25, 12}};
  playToneQueue(t, 3);
}

// Elegant Westminster Clock Chime (Classic 3-note antique clock bell motif)
void soundClock() {
  static const Tone t[] = {
      {392.0f, 110, 0, SHAPE_BELL, 0, 0}, // G4 (deep bell toll)
      {659.3f, 130, 0, SHAPE_BELL, 0, 0}, // E5 (high melodic bell)
      {523.3f, 260, 0, SHAPE_BELL, 6, 5}
      // C5 (warm home clock bell resolution with lingering ring-out)
  };
  playToneQueue(t, 3);
}

// Refreshing Morning Breeze & Wind-Chime (Atmospheric pentatonic weather chime)
void soundWeather() {
  static const Tone t[] = {
      {587.3f, 90, 0, SHAPE_BELL, 0, 0},  // D5 (gentle airy droplet)
      {784.0f, 110, 0, SHAPE_BELL, 0, 0}, // G5 (bright sunny sky)
      {880.0f, 240, 0, SHAPE_BELL, 14, 8}
      // A5 (fluttering wind chime in a gentle breeze)
  };
  playToneQueue(t, 3);
}

// Inquisitive Wall-E "Hm?"
void soundListening() {
  static const Tone t[] = {{440, 80, 640, SHAPE_WARM_VOCAL, 0, 0}};
  playToneQueue(t, 1, false, 0.65f);
}

// Soft, silky crystal water-drop tap on touch (gentle gain & warm bell decay)
void soundTouchBlip() {
  static const Tone t[] = {{620, 38, 880, SHAPE_BELL, 0, 0}};
  playToneQueue(t, 1, false, 0.40f);
}

// Smooth Marimba Volume Cues
void soundVolUp() {
  static const Tone t[] = {
      {440, 42, 0, SHAPE_BELL, 0, 0}, // A4
      {554, 58, 0, SHAPE_BELL, 0, 0}  // C#5
  };
  playToneQueue(t, 2, false, 0.50f);
}

void soundVolDown() {
  static const Tone t[] = {
      {554, 42, 0, SHAPE_BELL, 0, 0}, // C#5
      {440, 58, 0, SHAPE_BELL, 0, 0}  // A4
  };
  playToneQueue(t, 2, false, 0.50f);
}

// ============================================================
// INTERACTIVE SOUNDBOARD PRESETS
// ============================================================
void soundFart() {
  static const Tone t[] = {
      {135, 60, 95, SHAPE_PURR, 30, 15}, {95, 70, 75, SHAPE_PURR, 25, 12},
      {150, 40, 85, SHAPE_PURR, 20, 10}, {85, 90, 65, SHAPE_PURR, 35, 14},
      {110, 80, 55, SHAPE_PURR, 25, 10}, {65, 140, 45, SHAPE_PURR, 15, 8}};
  playToneQueue(t, 6);
}

void soundLaser() {
  static const Tone t[] = {{1800, 65, 260, SHAPE_CHIRP, 0, 0}};
  playToneQueue(t, 1);
}

void soundFanfare() {
  static const Tone t[] = {{440, 90, 440, SHAPE_WARM_VOCAL, 0, 0},
              {554, 90, 554, SHAPE_WARM_VOCAL, 0, 0},
              {659, 100, 659, SHAPE_WARM_VOCAL, 0, 0},
              {880, 260, 880, SHAPE_WARM_VOCAL, 25, 14}};
  playToneQueue(t, 4);
}

// Soft, musical acoustic marimba chime for skin and face change
void soundCoin() {
  static const Tone t[] = {
      {523.3f, 65, 0, SHAPE_BELL, 0, 0},  // C5
      {784.0f, 160, 0, SHAPE_BELL, 10, 7} // G5 resonant chime
  };
  playToneQueue(t, 2);
}

// Cozy warm ascending chime + gentle satisfied "mmm" purr for Chai / Coffee Sip
void soundChaiSip() {
  // Synced to CAMEO_CHAI: cup clink -> Sip 1 (~1450ms) -> Sip 2 (~4350ms)
  static const Tone t[] = {
      {1046.5f, 45, 1318.5f, SHAPE_BELL, 0, 0},       // Gentle cup clink
      {0, 1380, 0, SHAPE_SINE, 0, 0},                 // Sniffing steam pause
      {1150.0f, 320, 2150.0f, SHAPE_BREATH, 0, 0},    // Sip 1 airy slurp!
      {320.0f, 100, 210.0f, SHAPE_WARM_VOCAL, 0, 0},  // Swallow
      {360.0f, 220, 440.0f, SHAPE_WARM_VOCAL, 14, 7}, // Cozy "mmm"
      {0, 2220, 0, SHAPE_SINE, 0, 0},                 // Pause before Sip 2
      {1200.0f, 340, 2250.0f, SHAPE_BREATH, 0, 0},    // Sip 2 airy slurp!
      {330.0f, 100, 220.0f, SHAPE_WARM_VOCAL, 0, 0},  // Swallow
      {440.0f, 260, 540.0f, SHAPE_WARM_VOCAL, 14, 7}, // Blissful "aaah~"
  };
  playToneQueue(t, 9, false, 0.72f);
}

void soundCookieMunch() {
  // Synced to CAMEO_COOKIE: Bite 1 (~1330ms), Bite 2 (~3030ms), Bite 3 (~4730ms)
  static const Tone t[] = {
      {659.3f, 45, 880.0f, SHAPE_BELL, 0, 0},         // Cookie appears!
      {0, 1280, 0, SHAPE_SINE, 0, 0},
      // Bite 1 CRUNCH + chew-chew
      {2400.0f, 65, 850.0f, SHAPE_BREATH, 0, 0},
      {0, 18, 0, SHAPE_SINE, 0, 0},
      {1950.0f, 75, 700.0f, SHAPE_BREATH, 0, 0},
      {0, 180, 0, SHAPE_SINE, 0, 0},
      {290.0f, 65, 360.0f, SHAPE_WARM_VOCAL, 0, 0},
      {0, 95, 0, SHAPE_SINE, 0, 0},
      {310.0f, 65, 390.0f, SHAPE_WARM_VOCAL, 0, 0},
      {0, 1140, 0, SHAPE_SINE, 0, 0},
      // Bite 2 CRUNCH + chew-chew
      {2500.0f, 65, 900.0f, SHAPE_BREATH, 0, 0},
      {0, 18, 0, SHAPE_SINE, 0, 0},
      {1850.0f, 75, 680.0f, SHAPE_BREATH, 0, 0},
      {0, 180, 0, SHAPE_SINE, 0, 0},
      {310.0f, 65, 390.0f, SHAPE_WARM_VOCAL, 0, 0},
      {0, 95, 0, SHAPE_SINE, 0, 0},
      {330.0f, 65, 420.0f, SHAPE_WARM_VOCAL, 0, 0},
      {0, 1140, 0, SHAPE_SINE, 0, 0},
      // Bite 3 CRUNCH + happy yum chime
      {2600.0f, 70, 880.0f, SHAPE_BREATH, 0, 0},
      {0, 20, 0, SHAPE_SINE, 0, 0},
      {2000.0f, 80, 720.0f, SHAPE_BREATH, 0, 0},
      {0, 160, 0, SHAPE_SINE, 0, 0},
      {784.0f, 150, 1046.5f, SHAPE_BELL, 10, 6},
  };
  playToneQueue(t, 23, false, 0.72f);
}

void soundSneeze() {
  // Organic human-like sneeze: soft breathy nasal inhales ("h-huh...") ->
  // suspense catch -> airy explosive "HAA-CHOOO!" -> cute soft sniff
  static const Tone t[] = {
      {480.0f, 110, 680.0f, SHAPE_BREATH, 0, 0},
      {0, 85, 0, SHAPE_SINE, 0, 0},
      {580.0f, 125, 920.0f, SHAPE_BREATH, 0, 0},
      {0, 140, 0, SHAPE_SINE, 0, 0},
      {720.0f, 55, 1950.0f, SHAPE_WARM_VOCAL, 0, 0},
      {2600.0f, 240, 520.0f, SHAPE_BREATH, 0, 0},
      {0, 140, 0, SHAPE_SINE, 0, 0},
      {780.0f, 65, 520.0f, SHAPE_BREATH, 0, 0}
  };
  playToneQueue(t, 8, false, 0.72f);
}

void soundBubblePop() {
  static const Tone t[] = {
      {310.0f, 240, 680.0f, SHAPE_SINE, 0, 0},
      {0, 30, 0, SHAPE_SINE, 0, 0},
      {2200.0f, 38, 420.0f, SHAPE_BREATH, 0, 0},
      {0, 55, 0, SHAPE_SINE, 0, 0},
      {659.3f, 55, 880.0f, SHAPE_BELL, 8, 7}
  };
  playToneQueue(t, 5, false, 0.58f);
}

void soundBookPage() {
  static const Tone t[] = {
      {2400.0f, 55, 1200.0f, SHAPE_BREATH, 0, 0},
      {0, 35, 0, SHAPE_SINE, 0, 0},
      {784.0f, 60, 0, SHAPE_BELL, 0, 0}
  };
  playToneQueue(t, 3, false, 0.42f);
}

void soundLofiVibe() {
  static const Tone t[] = {
      {261.6f, 110, 0, SHAPE_BELL, 0, 0},
      {329.6f, 110, 0, SHAPE_BELL, 0, 0},
      {392.0f, 110, 0, SHAPE_BELL, 0, 0},
      {493.9f, 220, 0, SHAPE_BELL, 12, 6}
  };
  playToneQueue(t, 4, false, 0.45f);
}

void soundStretch() {
  static const Tone t[] = {
      {260.0f, 300, 520.0f, SHAPE_WARM_VOCAL, 10, 5},
      {0, 40, 0, SHAPE_SINE, 0, 0},
      {640.0f, 240, 300.0f, SHAPE_BREATH, 0, 0}
  };
  playToneQueue(t, 3, false, 0.54f);
}

void soundWhistle() {
  static const Tone t[] = {
      {1380.0f, 260, 2080.0f, SHAPE_SINE, 18, 7},
      {0, 75, 0, SHAPE_SINE, 0, 0},
      {1820.0f, 160, 2240.0f, SHAPE_SINE, 14, 7},
      {2240.0f, 140, 1960.0f, SHAPE_SINE, 12, 6},
      {0, 65, 0, SHAPE_SINE, 0, 0},
      {1960.0f, 360, 2480.0f, SHAPE_SINE, 24, 7}
  };
  playToneQueue(t, 6, false, 0.56f);
}

void soundYawn() {
  // Soft human-like night yawn: gentle inhale -> slow 300->180 Hz glide -> soft "aaaaah" tail
  static const Tone t[] = {
      {240.0f, 220, 300.0f, SHAPE_BREATH, 0, 0},
      {300.0f, 1180, 180.0f, SHAPE_WARM_VOCAL, 8, 4},
      {180.0f, 450, 130.0f, SHAPE_BREATH, 0, 0}
  };
  playToneQueue(t, 3, false, 0.42f);
}

void soundSadViolin() {
  static const Tone t[] = {{659, 250, 620, SHAPE_WARM_VOCAL, 18, 8},
              {620, 250, 554, SHAPE_WARM_VOCAL, 18, 8},
              {554, 320, 494, SHAPE_WARM_VOCAL, 20, 8},
              {494, 450, 440, SHAPE_WARM_VOCAL, 25, 6}};
  playToneQueue(t, 4);
}

// Infant / Baby Crying Vocalization (~4.3s sobbing wails, breathy gasps & sniffles)
void soundCrying() {
  static const Tone t[] = {// Phase 1: Trembling gasp & initial wail ("Huh... Waaaah...")
              {440, 110, 660, SHAPE_WARM_VOCAL, 14, 10},
              {0, 45, 0, SHAPE_SINE, 0, 0},
              {740, 420, 520, SHAPE_WARM_VOCAL, 40, 13},
              {0, 60, 0, SHAPE_SINE, 0, 0},

              // Phase 2: Big dramatic wail ("UWAAAAAHHH!")
              {620, 110, 820, SHAPE_WARM_VOCAL, 20, 12},
              {820, 500, 540, SHAPE_WARM_VOCAL, 48, 14},
              {0, 75, 0, SHAPE_SINE, 0, 0},

              // Phase 3: Broken sobbing hiccups ("uh... uh... uh...")
              {560, 130, 430, SHAPE_WARM_VOCAL, 22, 11},
              {0, 70, 0, SHAPE_SINE, 0, 0},
              {520, 130, 390, SHAPE_WARM_VOCAL, 20, 10},
              {0, 75, 0, SHAPE_SINE, 0, 0},
              {470, 150, 340, SHAPE_WARM_VOCAL, 18, 9},
              {0, 110, 0, SHAPE_SINE, 0, 0},

              // Phase 4: Second sad crying wave ("Waaah... uwaah...")
              {520, 95, 760, SHAPE_WARM_VOCAL, 18, 12},
              {760, 450, 500, SHAPE_WARM_VOCAL, 42, 13},
              {0, 65, 0, SHAPE_SINE, 0, 0},
              {640, 360, 430, SHAPE_WARM_VOCAL, 32, 11},
              {0, 80, 0, SHAPE_SINE, 0, 0},

              // Phase 5: Soft trailing sniffle whimper ("hmmm... *hic*")
              {460, 160, 360, SHAPE_WARM_VOCAL, 18, 8},
              {0, 90, 0, SHAPE_SINE, 0, 0},
              {410, 220, 300, SHAPE_WARM_VOCAL, 14, 7},
              {0, 100, 0, SHAPE_SINE, 0, 0},
              {370, 240, 260, SHAPE_WARM_VOCAL, 12, 6}};
  playToneQueue(t, 23, true, 0.88f);
}

// Joyful Baby / Robot Giggle & Belly Laughter ("Hehe-haha-hahahaha-heee!")
void soundLaughing() {
  static const Tone t[] = {// Phase 1: Rising staccato giggles ("He-he-he-he!")
              {600, 35, 750, SHAPE_WARM_VOCAL, 0, 0},
              {0, 15, 0, SHAPE_SINE, 0, 0},
              {680, 38, 840, SHAPE_WARM_VOCAL, 0, 0},
              {0, 15, 0, SHAPE_SINE, 0, 0},
              {760, 42, 940, SHAPE_WARM_VOCAL, 0, 0},
              {0, 15, 0, SHAPE_SINE, 0, 0},
              {860, 45, 1060, SHAPE_WARM_VOCAL, 0, 0},
              {0, 18, 0, SHAPE_SINE, 0, 0},

              // Phase 2: Big melodic laugh burst ("Haaahaahaa!")
              {1120, 220, 920, SHAPE_WARM_VOCAL, 32, 16},
              {0, 25, 0, SHAPE_SINE, 0, 0},

              // Phase 3: Second chuckle roll ("He-he-he-hee!")
              {820, 40, 980, SHAPE_WARM_VOCAL, 0, 0},
              {0, 15, 0, SHAPE_SINE, 0, 0},
              {940, 42, 1120, SHAPE_WARM_VOCAL, 0, 0},
              {0, 15, 0, SHAPE_SINE, 0, 0},
              {1080, 50, 1280, SHAPE_WARM_VOCAL, 0, 0},
              {0, 20, 0, SHAPE_SINE, 0, 0},

              // Phase 4: Big joyful squeal & chuckles ("Heeeee-chuckle!")
              {1220, 240, 860, SHAPE_WARM_VOCAL, 35, 15},
              {0, 25, 0, SHAPE_SINE, 0, 0},
              {740, 60, 880, SHAPE_WARM_VOCAL, 0, 0},
              {0, 20, 0, SHAPE_SINE, 0, 0},
              {840, 85, 960, SHAPE_WARM_VOCAL, 20, 12}};
  playToneQueue(t, 21);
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
  ensureRxMutex();
  i2s_chan_config_t chan =
      I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan.dma_desc_num = 6;   // 6 * 256 frames = 96 ms DMA ring (saves 40KB internal DMA SRAM vs 8x512)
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
  if (!tmp)
    return;
  float pL = 0, pR = 0, oL = 0, oR = 0;
  double sumL = 0, sumR = 0;
  uint32_t seen = 0, counted = 0;
  uint32_t t0 = millis();

  while (counted < SAMPLE_RATE / 4 && millis() - t0 < 900) {
    size_t br = 0;
    esp_err_t readErr = ESP_FAIL;
    if (audioRxLock(200)) {
      readErr = i2s_channel_read(rxHandle, tmp, tmpSamples * sizeof(int32_t),
                                 &br, 200);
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

  if (aL > 1.2f && aL > 1.5f * aR) {
    setMicSlot(0, true, true);
    Serial.println("[MIC] Using LEFT slot 0 (locked & saved to NVS)");
  } else if (aR > 5.0f && aR > 2.5f * aL) {
    setMicSlot(1, true, true);
    Serial.println("[MIC] Using RIGHT slot 1 (locked & saved to NVS)");
  } else {
    // INMP441 standard is GND -> Left channel (slot 0)
    setMicSlot(0, false, true);
    Serial.println("[MIC] Ambiguous slot, defaulting to LEFT slot 0 (standard "
                   "INMP441 GND)");
  }
}

// ============================================================
// SPEAKER WRITE & SPEECH PATH
// ============================================================
// Gentle TTS amplitude envelope & zero-ramp state (prevents pops on
// start/abort)
constexpr uint16_t SPEECH_FADE_IN_SAMPLES = 240;   // 15 ms @ 16 kHz
constexpr uint16_t SPEECH_FADE_OUT_SAMPLES = 192;  // 12 ms @ 16 kHz
constexpr uint16_t SPEECH_TAIL_ZERO_SAMPLES = 128; // 8 ms silence tail @ 16 kHz
static uint16_t s_speechFadeInIdx = 0;
static float s_lastSpeechOut = 0.0f;
// Compress only excessive leading/runaway silence while keeping natural comma/sentence pauses intact
constexpr int32_t TTS_SILENCE_THRESH = 64;          // ~ -54 dBFS
constexpr uint32_t TTS_LEADING_KEEP_SAMPLES = 640;  // 40 ms @ 16 kHz
constexpr uint32_t TTS_PAUSE_KEEP_SAMPLES = 8000;   // 500 ms @ 16 kHz
static bool s_ttsSpeechStarted = false;
static uint32_t s_ttsSilentRun = 0;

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
    int32_t v = toFrame32(startVal * env);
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

bool spkWriteAll(const void *data, size_t bytes) {
  if (!txHandle)
    return false;

  const uint8_t *p = (const uint8_t *)data;
  size_t off = 0;
  int stalls = 0;

  while (off < bytes) {
    if (cancelRequest)
      return false;
    size_t w = 0;
    esp_err_t e = i2s_channel_write(txHandle, p + off, bytes - off, &w, 50);
    if (e != ESP_OK && e != ESP_ERR_TIMEOUT)
      return false;
    off += w;
    if (w == 0 && ++stalls > 8)
      return false;
  }
  return true;
}

bool spkFlush() {
  if (txPos > 0) {
    size_t bytes = (size_t)txPos * 2 * sizeof(int32_t);
    txPos = 0;
    return spkWriteAll(txBuf, bytes);
  }
  return true;
}

// Call once before a speech stream starts. Speech takes priority over tones.
void spkBeginSpeech() {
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
    txPos = 0;
    s_lastSpeechPushAt.store(millis());
    spkOwner.store(SPK_SPEECH);
  }
}

void spkBeginMusic() {
  spkBeginSpeech();
  s_spkMusicMode.store(true, std::memory_order_relaxed);
}

void toneStop() {
  clearTonePlayerState();
  if (spkOwner.load() == SPK_TONE) {
    spkOwner.store(SPK_NONE);
  }
}

float getSpeechAmplitude() { return s_speechAmplitude.load(); }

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
  s_spkMusicMode.store(false, std::memory_order_relaxed);
  if (spkOwner.load() == SPK_SPEECH) {
    spkOwner.store(SPK_NONE);
  }
  if (hadSpeech) {
    wakeWordSuppressUntil(millis() + 1200UL);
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
  s_spkMusicMode.store(false, std::memory_order_relaxed);
  spkOwner.store(SPK_NONE);
  if (hadSpeech) {
    wakeWordSuppressUntil(millis() + 900UL);
  }
}

// Prepares audio hardware for light or deep sleep: stops speech/tones,
// clears queues and disables I2S TX and RX DMA channels.
void audioSleepPrepare() {
  spkEndSpeech();
  clearTonePlayerState();
  resetLipSyncState();
  spkOwner.store(SPK_NONE);
  cancelRequest = false;
  if (txHandle) {
    esp_err_t txErr = i2s_channel_disable(txHandle);
    if (txErr != ESP_OK) {
      Serial.printf("[AUDIO] i2s_channel_disable(tx) err=0x%x\n", txErr);
    }
  }
  if (rxHandle) {
    bool yielded = wakeWordAcquireMic(150);
    if (!yielded) {
      Serial.println("[AUDIO] wakeWordAcquireMic timeout in audioSleepPrepare");
    }
    bool locked = audioRxLock(150);
    if (locked) {
      esp_err_t rxErr = i2s_channel_disable(rxHandle);
      if (rxErr != ESP_OK) {
        Serial.printf("[AUDIO] i2s_channel_disable(rx) err=0x%x\n", rxErr);
      }
      audioRxUnlock();
    } else {
      Serial.println("[AUDIO] audioRxLock timeout in audioSleepPrepare");
    }
    wakeWordReleaseMic();
  }
}

// Re-enables I2S TX and RX channels after waking from light sleep.
void audioSleepWake() {
  if (txHandle) {
    esp_err_t txErr = i2s_channel_enable(txHandle);
    if (txErr != ESP_OK) {
      Serial.printf("[AUDIO] i2s_channel_enable(tx) err=0x%x\n", txErr);
    }
  }
  if (rxHandle) {
    esp_err_t rxErr = i2s_channel_enable(rxHandle);
    if (rxErr != ESP_OK) {
      Serial.printf("[AUDIO] i2s_channel_enable(rx) err=0x%x\n", rxErr);
    }
  }
  wakeWordReleaseMic();
}

void spkPushSample(int16_t s) {
  if (cancelRequest)
    return;
  s_lastSpeechPushAt.store(millis());
  if (spkOwner.load() != SPK_SPEECH)
    spkBeginSpeech();

  const bool musicMode = s_spkMusicMode.load(std::memory_order_relaxed);
  if (!musicMode) {
    int32_t absRaw = (s < 0) ? -(int32_t)s : (int32_t)s;
    if (!s_ttsSpeechStarted) {
      if (absRaw > TTS_SILENCE_THRESH) {
        s_ttsSpeechStarted = true;
        s_ttsSilentRun = 0;
      } else if (++s_ttsSilentRun > TTS_LEADING_KEEP_SAMPLES) {
        return;
      }
    } else if (absRaw <= TTS_SILENCE_THRESH) {
      if (++s_ttsSilentRun > TTS_PAUSE_KEEP_SAMPLES) {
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
      s_envAmp = s_envAmp * 0.65f + blkEnv * 0.35f;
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

    int delaySlots = 5; // Matches 96 ms (6x256) TX DMA latency without excessive 240 ms delay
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

  float gain = volumeGain();
  if (s_speechFadeInIdx < SPEECH_FADE_IN_SAMPLES) {
    float t = (float)s_speechFadeInIdx / (float)SPEECH_FADE_IN_SAMPLES;
    gain *= (t * t * (3.0f - 2.0f * t));
    s_speechFadeInIdx++;
  }
  float outSample;
  if (musicMode) {
    outSample = (float)s * gain;
    constexpr float kMusicKnee = 26870.0f;
    constexpr float kMusicCap = 31785.0f;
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
  int32_t v = toFrame32(outSample);
  txBuf[txPos * 2] = v;
  txBuf[txPos * 2 + 1] = v;
  if (++txPos >= TX_FRAMES)
    spkFlush();
}

// ============================================================
// WAV HEADER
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

// ============================================================
// STREAMING IMA-ADPCM CLIP PLAYER (WITH LINEAR RESAMPLING)
// ============================================================
static const int8_t IMA_INDEX_TABLE[16] = {-1, -1, -1, -1, 2, 4, 6, 8,
                                           -1, -1, -1, -1, 2, 4, 6, 8};

static const uint16_t IMA_STEP_TABLE[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,
    19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
    337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
    876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
    5894,  6484,  7132,  7845,  8630,  9493,  10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

static inline int16_t decodeImaNibble(uint8_t nib, int32_t &pred,
                                      int32_t &idx) {
  int32_t step = (int32_t)IMA_STEP_TABLE[idx];
  int32_t diffq = step >> 3;
  if (nib & 4)
    diffq += step;
  if (nib & 2)
    diffq += (step >> 1);
  if (nib & 1)
    diffq += (step >> 2);
  if (nib & 8)
    pred -= diffq;
  else
    pred += diffq;
  if (pred > 32767)
    pred = 32767;
  else if (pred < -32768)
    pred = -32768;
  idx += IMA_INDEX_TABLE[nib & 0x0F];
  if (idx < 0)
    idx = 0;
  else if (idx > 88)
    idx = 88;
  return (int16_t)pred;
}

bool playAdpcmClip(const uint8_t *data, size_t byteLen, uint32_t sampleRate,
                   uint32_t totalSamples,
                   bool (*onTick)(uint32_t elapsedMs, void *ctx), void *ctx) {
  if (!data || byteLen == 0 || sampleRate == 0 || !txHandle)
    return false;

  uint32_t maxSamples = (uint32_t)byteLen * 2U;
  if (totalSamples == 0 || totalSamples > maxSamples)
    totalSamples = maxSamples;
  if (totalSamples == 0)
    return false;

  toneStop();
  s_adpcmActive.store(true);
  spkBeginSpeech();

  uint32_t phaseStep = (uint32_t)(((uint64_t)sampleRate << 16) / SAMPLE_RATE);
  if (phaseStep == 0)
    phaseStep = 1U << 16;

  uint32_t phase = 0;
  int32_t pred = 0;
  int32_t idx = 0;
  int32_t prevSample = decodeImaNibble(pgm_read_byte(data) & 0x0F, pred, idx);
  uint32_t outCount = 0;
  uint32_t startMs = millis();
  uint32_t lastTickMs = startMs;
  bool aborted = false;

  if (onTick && !onTick(0, ctx)) {
    aborted = true;
  }

  for (uint32_t sIdx = 1; sIdx < totalSamples && !aborted; ++sIdx) {
    uint8_t packed = pgm_read_byte(data + (sIdx >> 1));
    uint8_t nib = (sIdx & 1U) ? (packed >> 4) : (packed & 0x0FU);
    int32_t curSample = decodeImaNibble(nib, pred, idx);

    while (phase < 65536UL) {
      int64_t diff = (int64_t)curSample - (int64_t)prevSample;
      int32_t interp = prevSample + (int32_t)((diff * (int64_t)phase) >> 16);
      if (interp > 32767)
        interp = 32767;
      else if (interp < -32768)
        interp = -32768;
      spkPushSample((int16_t)interp);
      outCount++;
      if ((outCount & 255U) == 0) {
        serviceUi();
        if (cancelRequest || startRecording) {
          aborted = true;
          break;
        }
        uint32_t now = millis();
        if (onTick && (now - lastTickMs >= 30UL)) {
          lastTickMs = now;
          if (!onTick(now - startMs, ctx)) {
            aborted = true;
            break;
          }
        }
        yield();
      }
      phase += phaseStep;
    }
    phase -= 65536UL;
    prevSample = curSample;
  }

  if (aborted || cancelRequest || startRecording) {
    spkAbortSpeech();
  } else {
    spkEndSpeech();
  }
  s_adpcmActive.store(false);
  audioDrainRxDmaOnly();
  wakeWordSuppressUntil(millis() + 1200UL);
  return !aborted && !cancelRequest && !startRecording;
}

bool playShinchanDanceAudio(bool (*onTick)(uint32_t elapsedMs, void *ctx),
                            void *ctx) {
  return playAdpcmClip(SHINCHAN_DANCE_ADPCM, sizeof(SHINCHAN_DANCE_ADPCM),
                       SHINCHAN_DANCE_SR, SHINCHAN_DANCE_SAMPLES, onTick, ctx);
}