#include "hardware/audio/AudioInternal.h"
#include "hardware/audio/AudioEngine.h"
#include "config/HardwareConfig.h"
#include "core/Timing.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "hardware/audio/shinchan_dance_audio.h"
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

// ---- Shared handles (defined in AudioI2sDriver.cpp) -------------------------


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
std::atomic<bool> tonePlaying{false};
static bool s_toneMoveMouth = false;
static float s_toneGainScale = 1.0f;
std::atomic<float> s_speechAmplitude{0.0f};
std::atomic<float> s_speechBrightness{0.3f};
std::atomic<float> s_speechStress{0.0f};
std::atomic<float> s_toneMouthAmplitude{0.0f};
std::atomic<float> s_tonePitchNorm{0.5f};
static float tonePhase = 0.0f;
static float vibPhase = 0.0f;
static float tremPhase = 0.0f;

static inline uint32_t toneMsToSamples(int ms) {
  if (ms <= 0)
    return 0;
  return (uint32_t)(((uint64_t)ms * (uint64_t)SAMPLE_RATE + 500ULL) / 1000ULL);
}

void clearTonePlayerState() {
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
  const float amp = 32767.0f * TONE_PEAK_FRACTION * audioVolumeGain() * s_toneGainScale;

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
      int32_t v = audioToFrame32(s);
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

