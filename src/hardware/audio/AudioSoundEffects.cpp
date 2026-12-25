#include "hardware/audio/AudioInternal.h"
#include "hardware/audio/AudioEngine.h"
#include "config/BehaviorConfig.h"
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

// ---- Shared helpers --------------------------------------------------------
#define ARRAY_COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static void playPresetTones(const Tone *tones, int count, bool lipSync = false,
                            float gainScale = 1.0f, bool allowVariation = true,
                            bool longOrLoud = false,
                            float pitchSpread = 0.03f) {
  if (!tones || count <= 0)
    return;
  if (count > 32)
    count = 32;

  // Night-mode global volume cap so long/loud presets don't wake the house
  bool nightCap = inCircadianSleep || manualSleep;
  if (nightCap) {
    float cap = longOrLoud ? 0.35f : 0.48f;
    if (gainScale > cap)
      gainScale = cap;
  }

  if (!allowVariation) {
    playToneQueue(tones, count, lipSync, gainScale);
    return;
  }

  Tone varied[32];
  // Organic pitch variation (default +/-3%, +/-1.5% for bell; tap uses +/-8%) & +/-5% tempo
  float pitchMul = (1.0f - pitchSpread) + (2.0f * pitchSpread) * ((float)random(0, 101) / 100.0f);
  float bellMul = 0.985f + 0.03f * ((float)random(0, 101) / 100.0f);
  float tempoMul = 0.95f + 0.10f * ((float)random(0, 101) / 100.0f);

  for (int i = 0; i < count; i++) {
    varied[i] = tones[i];
    if (varied[i].freq > 0.0f) {
      float pm = (varied[i].shape == SHAPE_BELL) ? bellMul : pitchMul;
      varied[i].freq *= pm;
      if (varied[i].endFreq > 0.0f) {
        varied[i].endFreq *= pm;
      }
    }
    if (varied[i].ms > 0) {
      uint32_t m = (uint32_t)lroundf((float)varied[i].ms * tempoMul);
      varied[i].ms = (uint16_t)(m < 10 ? 10 : (m > 60000 ? 60000 : m));
    }
  }
  playToneQueue(varied, count, lipSync, gainScale);
}

// ============================================================
// WALL-E / EMO ROBOT VOCAL PRESETS (Warm, Soft & Cute)
// ============================================================

// Affectionate Wall-E Coo ("Awww <3")
void soundPetLove() {
  static const Tone t[] = {
      {380.0f, 140, 580.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 2},
      {0, 25, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {720.0f, 240, 480.0f, SHAPE_WARM_VOCAL, 25, 14, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Cute Robot Tickle & Giggle (5 decaying chuckle pulses)
void soundPetGiggle() {
  static const Tone t[] = {
      {540.0f, 35, 680.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 15, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {600.0f, 35, 740.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 15, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {660.0f, 38, 820.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 15, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {720.0f, 42, 880.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 18, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {780.0f, 90, 960.0f, SHAPE_WARM_VOCAL, 20, 14, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Tiny Bashful Squeak / Murmur
void soundPetShy() {
  static const Tone t[] = {
      {440.0f, 95, 620.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 2},
      {620.0f, 180, 400.0f, SHAPE_WARM_VOCAL, 20, 14, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f);
}

// Gentle, soft marimba/glockenspiel sparkle chime (single-tap smile)
void soundPetSparkle() {
  static const Tone t[] = {
      {587.0f, 45, 0, SHAPE_BELL, 0, 0, 0.40f, 1},
      {784.0f, 48, 0, SHAPE_BELL, 0, 0, 0.40f, 1},
      {988.0f, 55, 0, SHAPE_BELL, 0, 0, 0.38f, 1},
      {1175.0f, 160, 0, SHAPE_BELL, 8, 6, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Combined non-blocking nom-nom + happy bell when fed
void soundFeedHappy() {
  static const Tone t[] = {
      {300.0f, 80, 380.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {320.0f, 80, 400.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {523.0f, 90, 0, SHAPE_BELL, 0, 0, 0.45f, 1},
      {784.0f, 220, 1046.0f, SHAPE_BELL, 0, 0, 0.48f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Cute "Mwah / Squeak-Pop"
void soundPetKiss() {
  static const Tone t[] = {
      {480.0f, 45, 860.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {860.0f, 70, 560.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f);
}

// Warm Purring Robot Kitten (harmonic-safe >=140Hz so tiny speaker reproduces cleanly)
void soundPetCuddle() {
  static const Tone t[] = {
      {145.0f, 140, 165.0f, SHAPE_PURR, 0, 0, 0.40f, 2},
      {165.0f, 160, 185.0f, SHAPE_PURR, 0, 0, 0.40f, 0},
      {480.0f, 110, 780.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Wall-E / BB-8 Excited Warble ("Ta-da!")
void soundPetPlayful() {
  static const Tone t[] = {
      {490.0f, 60, 640.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {640.0f, 85, 820.0f, SHAPE_WARM_VOCAL, 22, 14, 0.45f, 0},
      {820.0f, 130, 960.0f, SHAPE_WARM_VOCAL, 16, 12, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Cute Robot Yawn & Sigh (pet sleepy mood only)
void soundPetSleepy() {
  static const Tone t[] = {
      {340.0f, 220, 560.0f, SHAPE_WARM_VOCAL, 0, 0, 0.38f, 2},
      {560.0f, 380, 220.0f, SHAPE_WARM_VOCAL, 16, 10, 0.38f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.52f);
}

// Chest-Puffed Robot Fanfare
void soundPetProud() {
  static const Tone t[] = {
      {440.0f, 70, 554.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {554.0f, 70, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {659.0f, 90, 880.0f, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 0},
      {880.0f, 190, 1046.0f, SHAPE_WARM_VOCAL, 20, 12, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Wall-E Iconic "Whoooa?!"
void soundPetSurprised() {
  static const Tone t[] = {
      {360.0f, 100, 860.0f, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 0},
      {860.0f, 120, 760.0f, SHAPE_WARM_VOCAL, 25, 14, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// (playBootChime removed — boot uses animation-synced cues in BootWakeAnim.cpp)

// Disappointed "Uh-Oh" low buzz
void soundError() {
  static const Tone t[] = {
      {440.0f, 130, 415.0f, SHAPE_PURR, 0, 0, 0.45f, 0},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {349.0f, 260, 311.0f, SHAPE_PURR, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.75f);
}

// Distinct expressive emotion voices
void soundHappy() {
  static const Tone t[] = {
      {523.0f, 90, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 0},
      {659.0f, 90, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 0},
      {784.0f, 170, 1046.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.78f);
}

void soundSad() {
  static const Tone t[] = {
      {494.0f, 200, 440.0f, SHAPE_WARM_VOCAL, 6, 14, 0.45f, 0},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {392.0f, 340, 311.0f, SHAPE_WARM_VOCAL, 5, 14, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

void soundSurprised() {
  static const Tone t[] = {
      {900.0f, 90, 2200.0f, SHAPE_BREATH, 0, 0, 0.18f, 2},
      {500.0f, 150, 1180.0f, SHAPE_WARM_VOCAL, 0, 0, 0.55f, 0},
      {1180.0f, 110, 980.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.78f);
}

void soundAngry() {
  static const Tone t[] = {
      {196.0f, 160, 175.0f, SHAPE_PURR, 0, 0, 0.50f, 0},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {175.0f, 240, 147.0f, SHAPE_PURR, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.78f);
}

void soundCute() {
  static const Tone t[] = {
      {880.0f, 70, 1175.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1},
      {0, 45, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1046.0f, 130, 1568.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.75f);
}

// Unique presets for every remaining emotion
void soundExcited() {
  static const Tone t[] = {
      {659.0f, 70, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 0},
      {784.0f, 70, 988.0f, SHAPE_WARM_VOCAL, 0, 0, 0.55f, 0},
      {988.0f, 90, 1319.0f, SHAPE_WARM_VOCAL, 0, 0, 0.60f, 0},
      {1319.0f, 200, 0, SHAPE_BELL, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

void soundConfused() {
  static const Tone t[] = {
      {440.0f, 130, 415.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {466.0f, 180, 622.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundWink() {
  static const Tone t[] = {
      {988.0f, 60, 1319.0f, SHAPE_SINE, 0, 0, 0.45f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1319.0f, 90, 988.0f, SHAPE_SINE, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f);
}

void soundSmug() {
  static const Tone t[] = {
      {587.0f, 120, 523.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 0},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {523.0f, 200, 440.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundCurious() {
  static const Tone t[] = {
      {523.0f, 90, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 0},
      {0, 45, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {659.0f, 160, 880.0f, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundBored() {
  static const Tone t[] = {
      {392.0f, 220, 370.0f, SHAPE_WARM_VOCAL, 0, 0, 0.38f, 2},
      {0, 80, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {370.0f, 300, 330.0f, SHAPE_WARM_VOCAL, 0, 0, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundScared() {
  static const Tone t[] = {
      {1200.0f, 70, 1800.0f, SHAPE_BREATH, 0, 0, 0.25f, 2},
      {880.0f, 110, 1320.0f, SHAPE_WARM_VOCAL, 0, 0, 0.55f, 0},
      {1320.0f, 130, 1046.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

void soundSuspicious() {
  static const Tone t[] = {
      {330.0f, 110, 0, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 0},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {311.0f, 110, 0, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 0},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {349.0f, 190, 294.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundDizzy() {
  static const Tone t[] = {
      {880.0f, 180, 660.0f, SHAPE_CHIRP, 0, 0, 0.42f, 0},
      {660.0f, 180, 880.0f, SHAPE_CHIRP, 0, 0, 0.42f, 0},
      {880.0f, 260, 587.0f, SHAPE_CHIRP, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundEvil() {
  static const Tone t[] = {
      {262.0f, 170, 247.0f, SHAPE_PURR, 0, 0, 0.50f, 0},
      {0, 45, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {247.0f, 300, 196.0f, SHAPE_PURR, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundHearts() {
  static const Tone t[] = {
      {523.0f, 110, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 2},
      {784.0f, 190, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {659.0f, 110, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 2},
      {880.0f, 210, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundDead() {
  static const Tone t[] = {
      {784.0f, 260, 392.0f, SHAPE_CHIRP, 0, 0, 0.45f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {196.0f, 320, 131.0f, SHAPE_SINE, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

void soundCool() {
  static const Tone t[] = {
      {440.0f, 90, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {587.0f, 90, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {880.0f, 240, 0, SHAPE_BELL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundSinging() {
  static const Tone t[] = {
      {523.0f, 110, 0, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {659.0f, 110, 0, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {784.0f, 110, 0, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 0},
      {1046.0f, 280, 988.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundParty() {
  static const Tone t[] = {
      {523.0f, 80, 0, SHAPE_BELL, 0, 0, 0.50f, 1},
      {659.0f, 80, 0, SHAPE_BELL, 0, 0, 0.50f, 1},
      {784.0f, 80, 0, SHAPE_BELL, 0, 0, 0.50f, 1},
      {1046.0f, 110, 0, SHAPE_BELL, 0, 0, 0.50f, 1},
      {784.0f, 80, 0, SHAPE_BELL, 0, 0, 0.50f, 1},
      {1046.0f, 260, 1319.0f, SHAPE_BELL, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

void soundNervous() {
  static const Tone t[] = {
      {740.0f, 70, 700.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {740.0f, 70, 700.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 140, 698.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundWhisper() {
  static const Tone t[] = {
      {1800.0f, 240, 2600.0f, SHAPE_BREATH, 0, 0, 0.16f, 2},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {2200.0f, 200, 1600.0f, SHAPE_BREATH, 0, 0, 0.13f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.40f);
}

void soundCalm() {
  static const Tone t[] = {
      {392.0f, 260, 0, SHAPE_BELL, 0, 0, 0.30f, 2},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {523.0f, 340, 0, SHAPE_BELL, 0, 0, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.45f);
}

void soundTired() {
  static const Tone t[] = {
      {440.0f, 240, 392.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 2},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {392.0f, 380, 294.0f, SHAPE_WARM_VOCAL, 0, 0, 0.38f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundShy() {
  static const Tone t[] = {
      {659.0f, 80, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.36f, 2},
      {0, 90, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {587.0f, 150, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.34f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundCaring() {
  static const Tone t[] = {
      {440.0f, 170, 523.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 2},
      {523.0f, 260, 440.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f);
}

// Short teeth-chatter shiver sound (~250ms, 7 tiny pulses ~25ms apart)
void soundShiver() {
  static const Tone t[] = {
      {1800.0f, 14, 900.0f, SHAPE_BREATH, 0, 0, 0.34f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1950.0f, 14, 950.0f, SHAPE_BREATH, 0, 0, 0.38f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1700.0f, 14, 850.0f, SHAPE_BREATH, 0, 0, 0.34f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1900.0f, 14, 920.0f, SHAPE_BREATH, 0, 0, 0.36f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1750.0f, 14, 880.0f, SHAPE_BREATH, 0, 0, 0.32f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1650.0f, 14, 820.0f, SHAPE_BREATH, 0, 0, 0.28f, 1},
      {0, 22, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1600.0f, 14, 800.0f, SHAPE_BREATH, 0, 0, 0.22f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.50f);
}

void soundSleeping() {
  static const Tone t[] = {
      {700.0f, 420, 1100.0f, SHAPE_BREATH, 0, 0, 0.34f, 2},
      {1100.0f, 520, 600.0f, SHAPE_BREATH, 0, 0, 0.28f, 1},
      {0, 160, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {180.0f, 300, 150.0f, SHAPE_PURR, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f, false);
}

void soundThinking() {
  static const Tone t[] = {
      {392.0f, 140, 440.0f, SHAPE_WARM_VOCAL, 0, 0, 0.34f, 2},
      {0, 110, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {440.0f, 190, 415.0f, SHAPE_WARM_VOCAL, 0, 0, 0.32f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.40f);
}

// Unique system presets
void soundReminderSet() {
  static const Tone t[] = {
      {880.0f, 80, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1175.0f, 200, 0, SHAPE_BELL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundReminderAlarm() {
  static const Tone t[] = {
      {1046.0f, 140, 0, SHAPE_BELL, 0, 0, 0.55f, 1},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1046.0f, 140, 0, SHAPE_BELL, 0, 0, 0.55f, 1},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1319.0f, 300, 0, SHAPE_BELL, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.85f, true, true);
}

void soundTimerDone() {
  static const Tone t[] = {
      {784.0f, 110, 0, SHAPE_BELL, 0, 0, 0.52f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 110, 0, SHAPE_BELL, 0, 0, 0.52f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1046.0f, 340, 0, SHAPE_BELL, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.85f, true, true);
}

void soundGreeting() {
  static const Tone t[] = {
      {523.0f, 120, 659.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 2},
      {659.0f, 220, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundSuccess() {
  static const Tone t[] = {
      {659.0f, 80, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {880.0f, 260, 0, SHAPE_BELL, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundDismiss() {
  static const Tone t[] = {
      {587.0f, 150, 440.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundWakeDetect() {
  static const Tone t[] = {
      {784.0f, 90, 1046.0f, SHAPE_SINE, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.45f);
}

// Wake-from-sleep bell chime (distinct from boot A/B cues, fixed timing)
void soundWakeBell() {
  static const Tone t[] = {
      {392.0f, 110, 0, SHAPE_BELL, 0, 0, 0.40f, 1},
      {523.0f, 110, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {659.0f, 110, 0, SHAPE_BELL, 0, 0, 0.44f, 1},
      {784.0f, 320, 0, SHAPE_BELL, 0, 0, 0.46f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f, false);
}

void soundMusicStart() {
  static const Tone t[] = {
      {392.0f, 100, 523.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 0},
      {587.0f, 220, 784.0f, SHAPE_WARM_VOCAL, 0, 0, 0.48f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundMusicStop() {
  static const Tone t[] = {
      {784.0f, 120, 587.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1},
      {523.0f, 220, 392.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundLowBattery() {
  static const Tone t[] = {
      {440.0f, 160, 415.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1},
      {0, 80, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {415.0f, 280, 349.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundOta() {
  static const Tone t[] = {
      {523.0f, 90, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {659.0f, 90, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {784.0f, 90, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {1046.0f, 320, 0, SHAPE_BELL, 0, 0, 0.46f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

// Tick-tick-tick + bell toll clock chime
void soundClock() {
  static const Tone t[] = {
      {1568.0f, 35, 0, SHAPE_SINE, 0, 0, 0.40f, 1},
      {0, 165, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1175.0f, 35, 0, SHAPE_SINE, 0, 0, 0.34f, 1},
      {0, 165, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1568.0f, 35, 0, SHAPE_SINE, 0, 0, 0.40f, 1},
      {0, 120, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 320, 0, SHAPE_BELL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

// Breeze sweep + wind-chime weather cue
void soundWeather() {
  static const Tone t[] = {
      {500.0f, 520, 1100.0f, SHAPE_BREATH, 0, 0, 0.22f, 2},
      {587.0f, 120, 0, SHAPE_BELL, 0, 0, 0.34f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 150, 0, SHAPE_BELL, 0, 0, 0.32f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {880.0f, 260, 0, SHAPE_BELL, 0, 0, 0.34f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

// Soft attentive blip for listening mode
void soundListening() {
  static const Tone t[] = {
      {520.0f, 90, 660.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 2},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {660.0f, 110, 580.0f, SHAPE_WARM_VOCAL, 0, 0, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f);
}

// Soft organic pop tap on touch (falling pitch + +/-8% pitch variation)
void soundTouchBlip() {
  static const Tone t[] = {{720.0f, 70, 400.0f, SHAPE_SINE, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.50f, true, false, 0.08f);
}

// Smooth Marimba Volume Cues
void soundVolUp() {
  static const Tone t[] = {
      {660.0f, 70, 0, SHAPE_BELL, 0, 0, 0.40f, 1},
      {880.0f, 120, 0, SHAPE_BELL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f, false);
}

void soundVolDown() {
  static const Tone t[] = {
      {880.0f, 70, 0, SHAPE_BELL, 0, 0, 0.40f, 1},
      {660.0f, 120, 0, SHAPE_BELL, 0, 0, 0.42f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.55f, false);
}

// ============================================================
// INTERACTIVE SOUNDBOARD PRESETS
// ============================================================
void soundFart() {
  // Softened raspberry pulses with decay envelope (per-note gain <= 0.55)
  static const Tone t[] = {
      {210.0f, 65, 155.0f, SHAPE_PURR, 28, 15, 0.48f, 1},
      {165.0f, 75, 135.0f, SHAPE_PURR, 24, 12, 0.52f, 1},
      {235.0f, 45, 145.0f, SHAPE_BREATH, 0, 0, 0.36f, 1},
      {150.0f, 95, 130.0f, SHAPE_PURR, 30, 14, 0.50f, 1},
      {180.0f, 80, 125.0f, SHAPE_PURR, 22, 10, 0.46f, 1},
      {145.0f, 150, 120.0f, SHAPE_PURR, 14, 8, 0.44f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, true, true);
}

void soundLaser() {
  static const Tone t[] = {
      {1400.0f, 220, 300.0f, SHAPE_CHIRP, 0, 0, 0.45f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f, true, true);
}

void soundFanfare() {
  static const Tone t[] = {
      {523.0f, 100, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {659.0f, 100, 0, SHAPE_BELL, 0, 0, 0.44f, 1},
      {784.0f, 110, 0, SHAPE_BELL, 0, 0, 0.46f, 1},
      {1046.0f, 320, 0, SHAPE_BELL, 0, 0, 0.48f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, true, true);
}

// Crisp coin / skin-cycle chime
void soundCoin() {
  static const Tone t[] = {
      {988.0f, 60, 0, SHAPE_BELL, 0, 0, 0.42f, 1},
      {1318.0f, 180, 0, SHAPE_BELL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

// Clink + slurp + swallow + cozy "mmm" chai cue
void soundChaiSip() {
  static const Tone t[] = {
      {1319.0f, 45, 1568.0f, SHAPE_BELL, 0, 0, 0.36f, 1},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1000.0f, 340, 2200.0f, SHAPE_BREATH, 0, 0, 0.40f, 2},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {330.0f, 110, 220.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {392.0f, 300, 466.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

// 3 crunch bursts + nom + bell cookie cue
void soundCookieMunch() {
  static const Tone t[] = {
      {2600.0f, 70, 900.0f, SHAPE_BREATH, 0, 0, 0.55f, 1},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {2100.0f, 80, 750.0f, SHAPE_BREATH, 0, 0, 0.50f, 1},
      {0, 110, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {300.0f, 90, 380.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {2400.0f, 70, 850.0f, SHAPE_BREATH, 0, 0, 0.50f, 1},
      {0, 90, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 180, 1046.0f, SHAPE_BELL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundSneeze() {
  // Full preset matches the keyframe-synced split cues:
  // inhale1 (80ms, 260ms) -> inhale2 (430ms, 320ms) -> catch (90ms) -> burst (910ms, 480ms) -> puff (1400ms, 240ms) -> sniff (1750ms, 300ms)
  soundSneezeInhale1();
  uint32_t t0 = millis();
  scheduleSoundAt(t0 + 350UL, soundSneezeInhale2, "snz_in2", 2);
  scheduleSoundAt(t0 + 830UL, soundSneezeBurst,   "snz_bst", 2);
  scheduleSoundAt(t0 + 1320UL, soundSneezePuff,   "snz_puf", 2);
  scheduleSoundAt(t0 + 1670UL, soundSneezeSniff,  "snz_snf", 2);
}

void soundBubblePop() {
  static const Tone t[] = {
      {420.0f, 300, 760.0f, SHAPE_SINE, 0, 0, 0.34f, 2},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1500.0f, 90, 300.0f, SHAPE_SINE, 0, 0, 0.60f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundBookPage() {
  static const Tone t[] = {
      {2200.0f, 180, 900.0f, SHAPE_BREATH, 0, 0, 0.34f, 2},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1600.0f, 160, 800.0f, SHAPE_BREATH, 0, 0, 0.30f, 1},
      {0, 40, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {659.0f, 160, 0, SHAPE_BELL, 0, 0, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundLofiVibe() {
  static const Tone t[] = {
      {262.0f, 180, 0, SHAPE_BELL, 0, 0, 0.36f, 1},
      {330.0f, 180, 0, SHAPE_BELL, 0, 0, 0.34f, 1},
      {392.0f, 180, 0, SHAPE_BELL, 0, 0, 0.34f, 1},
      {494.0f, 360, 440.0f, SHAPE_BELL, 0, 0, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f);
}

void soundStretch() {
  static const Tone t[] = {
      {262.0f, 340, 392.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 2},
      {392.0f, 260, 523.0f, SHAPE_WARM_VOCAL, 0, 0, 0.45f, 2},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {900.0f, 300, 500.0f, SHAPE_BREATH, 0, 0, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

void soundWhistle() {
  static const Tone t[] = {
      {1568.0f, 240, 2093.0f, SHAPE_SINE, 0, 0, 0.40f, 2},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {2093.0f, 170, 1760.0f, SHAPE_SINE, 0, 0, 0.38f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1760.0f, 320, 2349.0f, SHAPE_SINE, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f);
}

void soundYawn() {
  // Realistic concise yawn (~1.44s): gentle inhale -> rising vocal -> falling exhale
  static const Tone t[] = {
      {600.0f, 260, 1100.0f, SHAPE_BREATH, 0, 0, 0.14f, 2},
      {330.0f, 420, 520.0f, SHAPE_WARM_VOCAL, 6, 4, 0.34f, 2},
      {520.0f, 760, 210.0f, SHAPE_WARM_VOCAL, 8, 4, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.50f);
}

void soundSadViolin() {
  static const Tone t[] = {
      {659.0f, 250, 620.0f, SHAPE_WARM_VOCAL, 18, 8, 0.42f, 2},
      {620.0f, 250, 554.0f, SHAPE_WARM_VOCAL, 18, 8, 0.40f, 0},
      {554.0f, 320, 494.0f, SHAPE_WARM_VOCAL, 20, 8, 0.42f, 2},
      {494.0f, 450, 440.0f, SHAPE_WARM_VOCAL, 25, 6, 0.44f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f, true, true);
}

// Infant / Baby Crying Vocalization (~4.3s sobbing wails, breathy gasps & sniffles)
void soundCrying() {
  static const Tone t[] = {
      // Phase 1: Trembling gasp & initial wail
      {440.0f, 110, 660.0f, SHAPE_WARM_VOCAL, 14, 10, 0.42f, 2},
      {0, 45, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {740.0f, 420, 520.0f, SHAPE_WARM_VOCAL, 40, 13, 0.48f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},

      // Phase 2: Big dramatic wail
      {620.0f, 110, 820.0f, SHAPE_WARM_VOCAL, 20, 12, 0.46f, 2},
      {820.0f, 500, 540.0f, SHAPE_WARM_VOCAL, 48, 14, 0.50f, 1},
      {0, 75, 0, SHAPE_SINE, 0, 0, 0.0f, 0},

      // Phase 3: Broken sobbing hiccups
      {560.0f, 130, 430.0f, SHAPE_WARM_VOCAL, 22, 11, 0.40f, 1},
      {0, 70, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {520.0f, 130, 390.0f, SHAPE_WARM_VOCAL, 20, 10, 0.38f, 1},
      {0, 75, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {470.0f, 150, 340.0f, SHAPE_WARM_VOCAL, 18, 9, 0.36f, 1},
      {0, 110, 0, SHAPE_SINE, 0, 0, 0.0f, 0},

      // Phase 4: Second sad crying wave
      {520.0f, 95, 760.0f, SHAPE_WARM_VOCAL, 18, 12, 0.44f, 2},
      {760.0f, 450, 500.0f, SHAPE_WARM_VOCAL, 42, 13, 0.46f, 1},
      {0, 65, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {640.0f, 360, 430.0f, SHAPE_WARM_VOCAL, 32, 11, 0.42f, 1},
      {0, 80, 0, SHAPE_SINE, 0, 0, 0.0f, 0},

      // Phase 5: Soft trailing sniffle whimper
      {460.0f, 160, 360.0f, SHAPE_WARM_VOCAL, 18, 8, 0.36f, 2},
      {0, 90, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {410.0f, 220, 300.0f, SHAPE_WARM_VOCAL, 14, 7, 0.34f, 1},
      {0, 100, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {370.0f, 240, 260.0f, SHAPE_WARM_VOCAL, 12, 6, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), true, 0.68f, true, true);
}

// Concise natural 5-pulse laugh (~0.75s, descending pitch)
void soundLaughing() {
  static const Tone t[] = {
      {760.0f, 95, 625.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1},
      {0, 55, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {720.0f, 95, 590.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1},
      {0, 55, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {680.0f, 95, 558.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1},
      {0, 55, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {640.0f, 95, 525.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1},
      {0, 55, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {600.0f, 95, 492.0f, SHAPE_WARM_VOCAL, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.80f, true, true);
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
  if (!data || byteLen == 0 || sampleRate < 4000U ||
      sampleRate > (uint32_t)SAMPLE_RATE * 2U || !txHandle)
    return false;
  if (spkOwner.load() == SPK_SPEECH || isSpeechPlaying()) {
    return false;
  }
  bool expected = false;
  if (!s_adpcmActive.compare_exchange_strong(expected, true,
                                             std::memory_order_acq_rel)) {
    return false;
  }

  uint32_t maxSamples = (uint32_t)byteLen * 2U;
  if (totalSamples == 0 || totalSamples > maxSamples)
    totalSamples = maxSamples;
  if (totalSamples == 0) {
    s_adpcmActive.store(false, std::memory_order_release);
    return false;
  }

  toneStop();
  spkBeginSpeech();

  uint32_t phaseStep = (uint32_t)(((uint64_t)sampleRate << 16) / SAMPLE_RATE);
  if (phaseStep == 0)
    phaseStep = 1U;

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

  // Smooth 64-sample fade-out tail to avoid DC step click at clip end
  if (!aborted && !cancelRequest && !startRecording && prevSample != 0) {
    constexpr int kFadeSamples = 64;
    for (int f = kFadeSamples - 1; f >= 0; --f) {
      int32_t s = (prevSample * f) / kFadeSamples;
      spkPushSample((int16_t)s);
    }
  }

  if (aborted || cancelRequest || startRecording) {
    spkAbortSpeech();
  } else {
    spkEndSpeech();
  }
  s_adpcmActive.store(false);
  audioDrainRxDmaOnly();
  wakeWordSuppressUntil(millis() + 400UL);
  return !aborted && !cancelRequest && !startRecording;
}

bool playShinchanDanceAudio(bool (*onTick)(uint32_t elapsedMs, void *ctx),
                            void *ctx) {
  return playAdpcmClip(SHINCHAN_DANCE_ADPCM, sizeof(SHINCHAN_DANCE_ADPCM),
                       SHINCHAN_DANCE_SR, SHINCHAN_DANCE_SAMPLES, onTick, ctx);
}

// ============================================================
// KEYFRAME-SYNCED CAMEO CUE PIECES (allowVariation = false)
// Exact same recipes split into individual beats for visual sync
// ============================================================
void soundSneezeInhale1() {
  static const Tone t[] = {{750.0f, 260, 1650.0f, SHAPE_BREATH, 0, 0, 0.28f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.85f, false);
}
void soundSneezeInhale2() {
  static const Tone t[] = {{950.0f, 320, 2300.0f, SHAPE_BREATH, 0, 0, 0.42f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.85f, false);
}
void soundSneezeBurst() {
  if (!audioIsMuted()) {
    playSneezeBurstWithVoice(0.85f);
  }
}
void soundSneezePuff() {
  static const Tone t[] = {{2200.0f, 240, 1000.0f, SHAPE_BREATH, 0, 0, 0.38f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.80f, false);
}
void soundSneezeSniff() {
  static const Tone t[] = {{1600.0f, 300, 800.0f, SHAPE_BREATH, 0, 0, 0.22f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.85f, false);
}
void soundBubbleInflate() {
  // Continuous rising swell covering the entire grow (700->3400ms) + strain (3400->3900ms)
  static const Tone t[] = {
      {340.0f, 950, 500.0f, SHAPE_SINE, 0, 0, 0.16f, 2},
      {500.0f, 950, 680.0f, SHAPE_SINE, 0, 0, 0.21f, 2},
      {680.0f, 800, 860.0f, SHAPE_SINE, 0, 0, 0.25f, 2},
      {860.0f, 500, 1120.0f, SHAPE_SINE, 0, 0, 0.28f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundBubblePopOnly() {
  static const Tone t[] = {{1500.0f, 90, 300.0f, SHAPE_SINE, 0, 0, 0.60f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundBubbleWink() {
  soundWink();
}
void soundChaiClink() {
  static const Tone t[] = {{1319.0f, 45, 1568.0f, SHAPE_BELL, 0, 0, 0.36f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundChaiSlurp() {
  static const Tone t[] = {{1000.0f, 340, 2200.0f, SHAPE_BREATH, 0, 0, 0.40f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundChaiMmm() {
  static const Tone t[] = {
      {330.0f, 110, 220.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 1},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {392.0f, 300, 466.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundCookieCrunch1() {
  static const Tone t[] = {{2600.0f, 70, 900.0f, SHAPE_BREATH, 0, 0, 0.55f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundCookieCrunch2() {
  static const Tone t[] = {{2100.0f, 80, 750.0f, SHAPE_BREATH, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundCookieCrunch3() {
  static const Tone t[] = {{2400.0f, 70, 850.0f, SHAPE_BREATH, 0, 0, 0.50f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundCookieNom() {
  static const Tone t[] = {
      {300.0f, 90, 380.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1},
      {0, 60, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {784.0f, 180, 1046.0f, SHAPE_BELL, 0, 0, 0.40f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f, false);
}
void soundStretchSweep() {
  static const Tone t[] = {
      {262.0f, 950, 392.0f, SHAPE_WARM_VOCAL, 0, 0, 0.36f, 2},
      {392.0f, 850, 523.0f, SHAPE_WARM_VOCAL, 0, 0, 0.40f, 2}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f, false);
}
void soundStretchSigh() {
  static const Tone t[] = {{900.0f, 360, 500.0f, SHAPE_BREATH, 0, 0, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.62f, false);
}
void soundBookSwish() {
  static const Tone t[] = {
      {2200.0f, 180, 900.0f, SHAPE_BREATH, 0, 0, 0.34f, 2},
      {0, 50, 0, SHAPE_SINE, 0, 0, 0.0f, 0},
      {1600.0f, 160, 800.0f, SHAPE_BREATH, 0, 0, 0.30f, 1}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.60f, false);
}