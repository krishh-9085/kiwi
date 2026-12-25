#include "hardware/audio/AudioInternal.h"
#include "hardware/audio/AudioEngine.h"
#include "config/HardwareConfig.h"
#include "core/KiwiLog.h"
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

// ---- Shared handles (defined in AudioI2sDriver.cpp) -------------------------


// ============================================================
// CUTE ROBOT VOCAL & TONE SYNTHESIZER (Wall-E / EMO Engine)
// ============================================================
static portMUX_TYPE s_toneMux = portMUX_INITIALIZER_UNLOCKED;
static Tone toneQueue[32];
static int toneCount = 0;
static int toneIndex = 0;
static uint32_t toneStartTime = 0;
// H8: monotonic queue generation counter (prevents same-ms playToneQueue() collision)
static uint32_t s_toneQueueGen = 0;
static uint32_t toneNoteSamplesWritten = 0;
static uint32_t toneNoteTotalSamples = 0;
static uint32_t toneTotalSamplesSent = 0;
static uint32_t toneTailUntilMs = 0;
std::atomic<bool> tonePlaying{false};
static std::atomic<uint32_t> s_toneFadeStartMs{0};
static std::atomic<uint32_t> s_toneFadeDurMs{0};
static bool s_toneMoveMouth = false;
static float s_toneGainScale = 1.0f;
std::atomic<float> s_speechAmplitude{0.0f};
std::atomic<float> s_speechBrightness{0.3f};
std::atomic<float> s_speechStress{0.0f};
std::atomic<float> s_toneMouthAmplitude{0.0f};
std::atomic<float> s_tonePitchNorm{0.5f};
static float tonePhase = 0.0f;
static float bellPhase = 0.0f;
static float vibPhase = 0.0f;
static float tremPhase = 0.0f;
static float s_breathLp = 0.0f;
static float s_breathHpPrev = 0.0f;
static std::atomic<bool> s_burstVocalOverlay{false};
static float s_burstVocalPhase = 0.0f;

static inline uint32_t toneMsToSamples(int ms) {
  if (ms <= 0)
    return 0;
  return (uint32_t)(((uint64_t)ms * (uint64_t)SAMPLE_RATE + 500ULL) / 1000ULL);
}

void clearTonePlayerState() {
  portENTER_CRITICAL(&s_toneMux);
  tonePlaying.store(false);
  toneCount = 0;
  toneIndex = 0;
  toneNoteSamplesWritten = 0;
  toneNoteTotalSamples = 0;
  toneTotalSamplesSent = 0;
  toneTailUntilMs = 0;
  s_toneFadeStartMs.store(0);
  s_toneFadeDurMs.store(0);
  s_burstVocalOverlay.store(false);
  portEXIT_CRITICAL(&s_toneMux);
  s_toneMouthAmplitude.store(0.0f);
}

void playToneQueue(const Tone *tones, int count, bool lipSync, float gainScale) {
  powerNotifyActivity();
  if (count <= 0 || !tones)
    return;
  if (count > 32) {
    Serial.printf("[TONE] WARN: tone count %d > 32, truncating\n", count);
    count = 32;
  }
  // Guard against NaN and out-of-range gainScale
  if (!(gainScale >= 0.05f))
    gainScale = 0.05f;
  else if (gainScale > 1.0f)
    gainScale = 1.0f;

  // Stage into local buffer before acquiring s_toneMux
  Tone staging[32];
  for (int i = 0; i < count; i++)
    staging[i] = tones[i];

  uint32_t now = millis();
  portENTER_CRITICAL(&s_toneMux);
  if (spkOwner.load() == SPK_SPEECH) {
    bool speechRecentlyActive = busyProcessing ||
                                (now - s_lastSpeechPushAt.load() < 1000UL);
    if (!speechRecentlyActive) {
      spkOwner.store(SPK_NONE);
    } else {
      portEXIT_CRITICAL(&s_toneMux);
      return;
    }
  }
  for (int i = 0; i < count; i++)
    toneQueue[i] = staging[i];
  toneCount = count;
  toneIndex = 0;
  toneStartTime = now;
  s_toneQueueGen++;
  if (s_toneQueueGen == 0)
    s_toneQueueGen = 1;
  toneNoteSamplesWritten = 0;
  toneNoteTotalSamples = toneMsToSamples(toneQueue[0].ms);
  toneTotalSamplesSent = 0;
  toneTailUntilMs = 0;
  s_toneFadeStartMs.store(0);
  s_toneFadeDurMs.store(0);
  tonePhase = 0.0f;
  bellPhase = 0.0f;
  vibPhase = 0.0f;
  tremPhase = 0.0f;
  s_breathLp = 0.0f;
  s_breathHpPrev = 0.0f;
  s_burstVocalOverlay.store(false);
  s_burstVocalPhase = 0.0f;
  txPos = 0;
  s_toneMoveMouth = lipSync;
  s_toneGainScale = gainScale;
  tonePlaying.store(true);
  spkOwner.store(SPK_TONE);
  portEXIT_CRITICAL(&s_toneMux);

  if (!lipSync) {
    s_toneMouthAmplitude.store(0.0f);
  }
  if (!startRecording) {
    wakeWordSuppressUntil(now + 400UL);
  }
}

void playSneezeBurstWithVoice(float gainScale) {
  // Layer 1: breath noise 3400->900Hz (~480ms, fast attack, exp decay)
  // Layer 2: warm vocal "achoo" body 620->360Hz with harmonics mixed at ~half noise gain
  static const Tone burstTone[] = {
      {3400.0f, 480, 900.0f, SHAPE_BREATH, 0, 0, 0.78f, 1}};
  playToneQueue(burstTone, 1, false, gainScale);
  s_burstVocalPhase = 0.0f;
  s_burstVocalOverlay.store(true);
}

bool isTonePlaying() { return tonePlaying.load(); }

void toneFadeOut(uint32_t fadeMs) {
  if (!tonePlaying.load())
    return;
  if (fadeMs == 0) {
    toneStop();
    return;
  }
  s_toneFadeDurMs.store(fadeMs);
  uint32_t now = millis();
  s_toneFadeStartMs.store(now == 0 ? 1 : now);
}


// Scheduled sound queue (max 8 entries, prio: 2=cameo, 1=emotion, 0=tap)
struct ScheduledSound {
  uint32_t atMs;
  void (*fn)();
  const char *tag;
  uint8_t prio;
  bool used;
};
static ScheduledSound s_schedQueue[8] = {};

void scheduleSoundAt(uint32_t atMs, void (*fn)(), const char *tag, uint8_t prio) {
  if (!fn)
    return;
  portENTER_CRITICAL(&s_toneMux);
  int slot = -1;
  for (int i = 0; i < 8; i++) {
    if (!s_schedQueue[i].used) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    // Evict lowest-priority slot (never evict cameo cue for emotion/tap)
    int best = -1;
    uint8_t lowPrio = prio;
    for (int i = 0; i < 8; i++) {
      if (s_schedQueue[i].prio <= lowPrio) {
        lowPrio = s_schedQueue[i].prio;
        best = i;
      }
    }
    slot = best;
  }
  if (slot >= 0) {
    s_schedQueue[slot].atMs = atMs;
    s_schedQueue[slot].fn = fn;
    s_schedQueue[slot].tag = tag ? tag : "cue";
    s_schedQueue[slot].prio = prio;
    s_schedQueue[slot].used = true;
  }
  portEXIT_CRITICAL(&s_toneMux);
}

void cancelScheduledSounds() {
  portENTER_CRITICAL(&s_toneMux);
  for (int i = 0; i < 8; i++) {
    s_schedQueue[i].used = false;
    s_schedQueue[i].fn = nullptr;
  }
  portEXIT_CRITICAL(&s_toneMux);
}

static void tickScheduledSounds() {
  // H9: fire up to 4 due cues per tick in time order, dropping stale cues (>1000ms late).
  // Stale drops do not consume the fired-cue budget; scan count is bounded to queue size (8).
  static constexpr int kMaxCuesPerTick = 4;
  static constexpr int kMaxScansPerTick = 8;
  static constexpr uint32_t kStaleCueAgeMs = 1000UL;
  int fired = 0;
  for (int scanned = 0; scanned < kMaxScansPerTick && fired < kMaxCuesPerTick;
       scanned++) {
    uint32_t now = millis();
    void (*toFire)() = nullptr;
    const char *fireTag = nullptr;
    uint32_t fireAt = 0;
    uint8_t firePrio = 0;
    int bestIdx = -1;

    portENTER_CRITICAL(&s_toneMux);
    for (int i = 0; i < 8; i++) {
      if (s_schedQueue[i].used && (int32_t)(now - s_schedQueue[i].atMs) >= 0) {
        if (bestIdx < 0 ||
            (int32_t)(s_schedQueue[i].atMs - s_schedQueue[bestIdx].atMs) < 0 ||
            (s_schedQueue[i].atMs == s_schedQueue[bestIdx].atMs &&
             s_schedQueue[i].prio > s_schedQueue[bestIdx].prio)) {
          bestIdx = i;
        }
      }
    }
    if (bestIdx >= 0) {
      toFire = s_schedQueue[bestIdx].fn;
      fireTag = s_schedQueue[bestIdx].tag;
      fireAt = s_schedQueue[bestIdx].atMs;
      firePrio = s_schedQueue[bestIdx].prio;
      s_schedQueue[bestIdx].used = false;
      s_schedQueue[bestIdx].fn = nullptr;
    }
    portEXIT_CRITICAL(&s_toneMux);

    if (!toFire)
      break;

    if ((uint32_t)(now - fireAt) > kStaleCueAgeMs) {
      Serial.printf("[SND] WARN: dropped stale cue=%s age=%lums\n",
                    fireTag ? fireTag : "cue", (unsigned long)(now - fireAt));
      continue;
    }
    if (firePrio <= 1 && (isSpeechPlaying() || spkOwner.load() == SPK_SPEECH)) {
      KLOG_DEBUG("[SND] skip speech cue=%s\n", fireTag);
      continue;
    }
    KLOG_DEBUG("[SND] cue=%s at=%lu fired=%lu\n", fireTag,
               (unsigned long)fireAt, (unsigned long)now);
    fired++;
    toFire();
  }
}

void updateTonePlayer() {
  tickScheduledSounds();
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
      clearTonePlayerState();
      spkOwner.store(SPK_NONE);
      if (!startRecording) {
        wakeWordSuppressUntil(now + 400UL);
      }
    }
    return;
  }

  // Keep wake word suppressed while tone audio is actively playing
  if (!startRecording) {
    wakeWordSuppressUntil(now + 400UL);
  }

  // H7: cap synthesis to 2 blocks (~32ms max) per call so touch/UI stay responsive.
  constexpr uint32_t lookaheadMs = 80UL;
  constexpr int maxBlocks = 2;
  uint32_t elapsedMs = now - toneStartTime;
  uint32_t sentMs = (uint32_t)(((uint64_t)toneTotalSamplesSent * 1000ULL) /
                               (uint64_t)SAMPLE_RATE);
  if (sentMs > elapsedMs + lookaheadMs) {
    return;
  }

  // Snapshot active queue safely under s_toneMux so concurrent playToneQueue()
  // never tears toneQueue mid-block.
  Tone localQueue[32];
  int localCount = 0;
  int localIdx = 0;
  uint32_t localStart = 0;
  uint32_t localGen = 0;
  uint32_t localNoteWritten = 0;
  uint32_t localNoteTotal = 0;
  uint32_t localTotalSent = 0;
  bool localMoveMouth = false;
  float localGainScale = 1.0f;
  portENTER_CRITICAL(&s_toneMux);
  if (!tonePlaying.load()) {
    portEXIT_CRITICAL(&s_toneMux);
    return;
  }
  localCount = toneCount;
  localIdx = toneIndex;
  localStart = toneStartTime;
  localGen = s_toneQueueGen;
  localNoteWritten = toneNoteSamplesWritten;
  localNoteTotal = toneNoteTotalSamples;
  localTotalSent = toneTotalSamplesSent;
  localMoveMouth = s_toneMoveMouth;
  localGainScale = s_toneGainScale;
  for (int qi = 0; qi < localCount && qi < 32; qi++) {
    localQueue[qi] = toneQueue[qi];
  }
  portEXIT_CRITICAL(&s_toneMux);

  constexpr float kInvSampleRate = 1.0f / (float)SAMPLE_RATE;
  constexpr float kTwoPiOverSr = (2.0f * (float)M_PI) * kInvSampleRate;
  int32_t *const buf = txBuf;
  const size_t blockBytes = (size_t)TONE_BLOCK_FRAMES * 2 * sizeof(int32_t);
  const float amp = 32767.0f * TONE_PEAK_FRACTION * audioVolumeGain() * localGainScale;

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
    elapsedMs = millis() - localStart;
    sentMs = (uint32_t)(((uint64_t)localTotalSent * 1000ULL) /
                        (uint64_t)SAMPLE_RATE);
    if (sentMs > elapsedMs + lookaheadMs) {
      break;
    }

    while (localIdx < localCount && localNoteTotal == 0) {
      localIdx++;
      localNoteWritten = 0;
      if (localIdx < localCount) {
        localNoteTotal = toneMsToSamples(localQueue[localIdx].ms);
      }
    }
    if (localIdx >= localCount) {
      uint32_t remainMs = (sentMs > elapsedMs) ? (sentMs - elapsedMs) : 0;
      if (remainMs == 0) {
        clearTonePlayerState();
        spkOwner.store(SPK_NONE);
        if (!startRecording) {
          wakeWordSuppressUntil(millis() + 400UL);
        }
      } else {
        portENTER_CRITICAL(&s_toneMux);
        if (s_toneQueueGen == localGen) {
          toneIndex = localIdx;
          toneNoteSamplesWritten = localNoteWritten;
          toneNoteTotalSamples = localNoteTotal;
          toneTotalSamplesSent = localTotalSent;
          toneTailUntilMs = millis() + remainMs;
        }
        portEXIT_CRITICAL(&s_toneMux);
      }
      return;
    }

    bool blockHasVocal = false;
    float blockSqSum = 0.0f;
    float blockFreqMid = localQueue[localIdx].freq;
    int activeFrames = 0;

    for (int i = 0; i < TONE_BLOCK_FRAMES; i++) {
      while (localIdx < localCount && localNoteWritten >= localNoteTotal) {
        bool prevWasSilence = (localQueue[localIdx].freq <= 1.0f);
        localIdx++;
        localNoteWritten = 0;
        if (localIdx < localCount) {
          localNoteTotal = toneMsToSamples(localQueue[localIdx].ms);
          bool nextIsSilence = (localQueue[localIdx].freq <= 1.0f);
          bool nextIsBell = (localQueue[localIdx].shape == SHAPE_BELL);
          // Legato: keep phase continuous across consecutive voiced/slide notes;
          // reset only after silence or before bell strikes.
          if (prevWasSilence || nextIsSilence || nextIsBell) {
            tonePhase = 0.0f;
            bellPhase = 0.0f;
            vibPhase = 0.0f;
            s_breathLp = 0.0f;
            s_breathHpPrev = 0.0f;
          }
        }
      }
      if (localIdx >= localCount) {
        buf[i * 2] = 0;
        buf[i * 2 + 1] = 0;
        continue;
      }

      const Tone &cur = localQueue[localIdx];
      if (cachedNoteIdx != localIdx) {
        cachedNoteIdx = localIdx;
        noteDuration = (float)localNoteTotal * kInvSampleRate;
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
            localMoveMouth &&
            (cur.shape == SHAPE_WARM_VOCAL || cur.shape == SHAPE_WARBLE ||
             cur.shape == SHAPE_CHIRP || cur.shape == SHAPE_PURR);
      }

      uint32_t sampleIdx = localNoteWritten++;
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
      if (cur.env == 1) {
        // Exponential decay: 4ms Hann attack, exp(-t/tau) with tau = dur/3.5, 10ms tail to 0
        float att = fminf(0.004f, noteDuration * 0.20f);
        float rel = fminf(0.010f, noteDuration * 0.25f);
        if (att > 0.0001f && t < att) {
          env = 0.5f * (1.0f - fastCosRad((float)M_PI * (t / att)));
        } else {
          float tau = fmaxf(0.005f, noteDuration / 3.5f);
          float x = (t - att) / tau;
          if (x < 0.0f) x = 0.0f;
          // H7: fast rational exp(-x) approximation (no per-sample expf)
          env = 1.0f / (1.0f + x * (1.0f + 0.5f * x + 0.1667f * x * x));
        }
        if (rel > 0.0001f && t > noteDuration - rel) {
          float rProg = (t - (noteDuration - rel)) / rel;
          if (rProg > 1.0f) rProg = 1.0f;
          env *= 0.5f * (1.0f + fastCosRad((float)M_PI * rProg));
        }
      } else if (cur.env == 2) {
        // Swell: Hann attack over 55% of duration, Hann release over remaining 45%
        float att = noteDuration * 0.55f;
        float rel = noteDuration - att;
        if (att > 0.0001f && t < att) {
          env = 0.5f * (1.0f - fastCosRad((float)M_PI * (t / att)));
        } else if (rel > 0.0001f) {
          float rProg = (t - att) / rel;
          if (rProg > 1.0f) rProg = 1.0f;
          env = 0.5f * (1.0f + fastCosRad((float)M_PI * rProg));
        }
      } else if (cur.shape == SHAPE_BELL) {
        // Natural acoustic bell/chime percussive envelope
        if (noteInvBellAttack > 0.0f && t < noteBellAttack) {
          env = 0.5f * (1.0f - fastCosRad((float)M_PI * (t * noteInvBellAttack)));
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
          env = 0.5f * (1.0f - fastCosRad((float)M_PI * (t * noteInvAttack)));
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
      float noteGain = cur.gain;
      if (!(noteGain >= 0.0f)) noteGain = 0.0f;
      else if (noteGain > 1.0f) noteGain = 1.0f;
      env *= noteGain;

      // Smooth pitch interpolation (glissando / slide)
      float instFreq = cur.freq;
      float noteProg = (noteInvDuration > 0.0f) ? (t * noteInvDuration) : 1.0f;
      if (noteProg < 0.0f)
        noteProg = 0.0f;
      else if (noteProg > 1.0f)
        noteProg = 1.0f;
      if (noteHasSlide) {
        instFreq += noteFreqSpan * noteProg;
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

      const bool needBaseSin = (cur.shape != SHAPE_WARBLE);
      const float s1 = needBaseSin ? fastSinRad(tonePhase) : 0.0f;
      bool needSubHarm = false;
#if SPEAKER_COIN_8OHM_1W
      needSubHarm = needBaseSin && (instFreq < 220.0f);
#endif
      const bool needS2 =
          needBaseSin &&
          (needSubHarm ||
           (cur.shape == SHAPE_WARM_VOCAL || cur.shape == SHAPE_PURR ||
            cur.shape == SHAPE_CHIRP || cur.shape == SHAPE_BELL ||
            cur.shape == SHAPE_BREATH));
      const float s2 = needS2 ? (2.0f * s1 * fastCosRad(tonePhase)) : 0.0f;
      const bool needS3 =
          needBaseSin && (needSubHarm || (cur.shape == SHAPE_WARM_VOCAL));
      const float s3 = needS3 ? (s1 * (3.0f - 4.0f * s1 * s1)) : 0.0f;

      // Harmonic & timbre shaping
      float raw = 0.0f;
      switch (cur.shape) {
      case SHAPE_WARM_VOCAL: {
        // Subtle "oo" -> "aa" vowel formant shift across note duration
        float vowelOpen = 0.5f - 0.5f * fastCosRad((float)M_PI * noteProg);
        float w1 = 0.74f - 0.12f * vowelOpen;
        float w2 = 0.18f + 0.10f * vowelOpen;
        float w3 = 0.08f + 0.04f * vowelOpen;
        raw = s1 * w1 + s2 * w2 + s3 * w3;
        break;
      }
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
      case SHAPE_BELL: {
        bellPhase += kTwoPiOverSr * (instFreq * 2.756f);
        if (bellPhase >= 2.0f * (float)M_PI)
          bellPhase -= 2.0f * (float)M_PI;
        raw = s1 * 0.74f + s2 * 0.16f + fastSinRad(bellPhase) * 0.10f;
        break;
      }
      case SHAPE_BREATH: {
        // Fast xorshift32 noise -> 1-pole resonant air filter + tonal body
        static uint32_t s_breathRng = 0x9E3779B9UL;
        s_breathRng ^= s_breathRng << 13;
        s_breathRng ^= s_breathRng >> 17;
        s_breathRng ^= s_breathRng << 5;
        float wn = ((float)(int32_t)(s_breathRng & 0xFFFF) / 32768.0f) - 1.0f;
        float alpha = instFreq / 6000.0f;
        if (alpha < 0.03f) alpha = 0.03f;
        if (alpha > 0.90f) alpha = 0.90f;
        s_breathLp += alpha * (wn - s_breathLp);
        float airy = s_breathLp - 0.55f * s_breathHpPrev;
        s_breathHpPrev = s_breathLp;
        raw = airy * 0.94f + (s1 * 0.75f + s2 * 0.25f) * 0.06f;
        if (s_burstVocalOverlay.load()) {
          // Layered vocal body ("achoo") falling 620 -> 360 Hz at ~half the breath gain
          float vFreq = 620.0f + (360.0f - 620.0f) * noteProg;
          s_burstVocalPhase += kTwoPiOverSr * vFreq;
          if (s_burstVocalPhase >= 2.0f * (float)M_PI)
            s_burstVocalPhase -= 2.0f * (float)M_PI;
          float vs1 = fastSinRad(s_burstVocalPhase);
          float vs2 = fastSinRad(2.0f * s_burstVocalPhase);
          float vs3 = vs1 * (3.0f - 4.0f * vs1 * vs1);
          float vocal = vs1 * 0.68f + vs2 * 0.22f + vs3 * 0.10f;
          // Fast attack (<15ms) + exponential decay matching breath burst
          float vEnv = (noteProg < 0.03f) ? (noteProg / 0.03f) : expf(-3.2f * (noteProg - 0.03f));
          raw = raw * 0.72f + vocal * 0.44f * vEnv;
        }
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

      float shaped = raw * env;
      if (noteIsVocal) {
        blockHasVocal = true;
        blockSqSum += shaped * shaped;
        if (i == TONE_BLOCK_FRAMES / 2) {
          blockFreqMid = instFreq;
        }
      }

      float s = shaped * amp;
      uint32_t fStart = s_toneFadeStartMs.load();
      if (fStart != 0) {
        uint32_t fDur = s_toneFadeDurMs.load();
        uint32_t fElapsed = (uint32_t)(millis() - fStart);
        if (fDur == 0 || fElapsed >= fDur) {
          clearTonePlayerState();
          if (spkOwner.load() == SPK_TONE)
            spkOwner.store(SPK_NONE);
          return;
        }
        s *= (1.0f - (float)fElapsed / (float)fDur);
      }
      int32_t v = audioToFrame32(s);
      buf[i * 2] = v;
      buf[i * 2 + 1] = v;
    }

    if (blockHasVocal && activeFrames > 0) {
      float rms = sqrtf(blockSqSum / (float)activeFrames);
      float pNorm = (blockFreqMid - 200.0f) / 900.0f;
      if (pNorm < 0.0f)
        pNorm = 0.0f;
      if (pNorm > 1.0f)
        pNorm = 1.0f;
      s_toneMouthAmplitude.store(fminf(1.0f, rms * 1.45f));
      s_tonePitchNorm.store(pNorm);
    } else {
      s_toneMouthAmplitude.store(0.0f);
    }

    if (!spkWriteAll(buf, blockBytes)) {
      clearTonePlayerState();
      spkOwner.store(SPK_NONE);
      return;
    }
    localTotalSent += TONE_BLOCK_FRAMES;
    portENTER_CRITICAL(&s_toneMux);
    if (s_toneQueueGen == localGen) {
      toneIndex = localIdx;
      toneNoteSamplesWritten = localNoteWritten;
      toneNoteTotalSamples = localNoteTotal;
      toneTotalSamplesSent = localTotalSent;
    } else {
      // A newer playToneQueue() preempted us; abort remaining blocks cleanly
      portEXIT_CRITICAL(&s_toneMux);
      return;
    }
    portEXIT_CRITICAL(&s_toneMux);
  }
}

