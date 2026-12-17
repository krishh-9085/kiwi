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
                            bool longOrLoud = false) {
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
  // Subtle organic +/-3% pitch (+/-1.5% for bell) and +/-5% tempo per call
  float pitchMul = 0.97f + 0.06f * ((float)random(0, 101) / 100.0f);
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
  static const Tone t[] = {{380, 140, 580, SHAPE_WARM_VOCAL, 0, 0},
              {0, 25, 0, SHAPE_SINE, 0, 0},
              {720, 220, 480, SHAPE_WARM_VOCAL, 25, 14}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Cute Robot Tickle & Giggle (warm, playful chuckles)
void soundPetGiggle() {
  static const Tone t[] = {
      {540, 35, 680, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {600, 35, 740, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {660, 38, 820, SHAPE_WARM_VOCAL, 0, 0},   {0, 15, 0, SHAPE_SINE, 0, 0},
      {720, 42, 880, SHAPE_WARM_VOCAL, 0, 0},   {0, 18, 0, SHAPE_SINE, 0, 0},
      {780, 75, 960, SHAPE_WARM_VOCAL, 20, 14}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Tiny Bashful Squeak / Murmur
void soundPetShy() {
  static const Tone t[] = {{440, 95, 620, SHAPE_WARM_VOCAL, 0, 0},
              {620, 160, 400, SHAPE_WARM_VOCAL, 20, 14}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

// Gentle, soft marimba/glockenspiel sparkle chime without piercing screech
void soundPetSparkle() {
  static const Tone t[] = {
      {587.3f, 45, 0, SHAPE_BELL, 0, 0},   // D5
      {784.0f, 48, 0, SHAPE_BELL, 0, 0},   // G5
      {987.8f, 55, 0, SHAPE_BELL, 0, 0},   // B5
      {1174.7f, 130, 0, SHAPE_BELL, 8, 6}  // D6 soft warm ring
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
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
  playPresetTones(t, ARRAY_COUNT(t), false, 0.80f);
}

// Cute "Mwah / Squeak-Pop"
void soundPetKiss() {
  static const Tone t[] = {{480, 45, 860, SHAPE_WARM_VOCAL, 0, 0},
              {860, 50, 560, SHAPE_WARM_VOCAL, 0, 0}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.68f);
}

// Warm Purring Robot Kitten (harmonic-safe >=140Hz so tiny speaker reproduces cleanly)
void soundPetCuddle() {
  static const Tone t[] = {{145, 140, 165, SHAPE_PURR, 0, 0},
              {165, 160, 185, SHAPE_PURR, 0, 0},
              {480, 90, 780, SHAPE_WARM_VOCAL, 0, 0}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Wall-E / BB-8 Excited Warble ("Ta-da!")
void soundPetPlayful() {
  static const Tone t[] = {{490, 60, 640, SHAPE_WARM_VOCAL, 0, 0},
              {640, 85, 820, SHAPE_WARM_VOCAL, 22, 14},
              {820, 110, 960, SHAPE_WARM_VOCAL, 16, 12}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Cute Robot Yawn & Sigh
void soundPetSleepy() {
  static const Tone t[] = {{340, 220, 560, SHAPE_WARM_VOCAL, 0, 0},
              {560, 360, 220, SHAPE_WARM_VOCAL, 16, 10}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

// Chest-Puffed Robot Fanfare
void soundPetProud() {
  static const Tone t[] = {{440, 70, 554, SHAPE_WARM_VOCAL, 0, 0},
              {554, 70, 659, SHAPE_WARM_VOCAL, 0, 0},
              {659, 90, 880, SHAPE_WARM_VOCAL, 0, 0},
              {880, 190, 1046, SHAPE_WARM_VOCAL, 20, 12}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.74f);
}

// Wall-E Iconic "Whoooa?!"
void soundPetSurprised() {
  static const Tone t[] = {{360, 100, 860, SHAPE_WARM_VOCAL, 0, 0},
              {860, 90, 760, SHAPE_WARM_VOCAL, 25, 14}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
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
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, false);
}

// Wall-E Disappointed "Uh-Oh / Sad Wah"
void soundError() {
  static const Tone t[] = {{580, 110, 380, SHAPE_WARM_VOCAL, 0, 0},
              {0, 25, 0, SHAPE_SINE, 0, 0},
              {420, 180, 240, SHAPE_WARM_VOCAL, 25, 12}};
  playPresetTones(t, ARRAY_COUNT(t));
}

// Elegant Westminster Clock Chime (Classic 3-note antique clock bell motif)
void soundClock() {
  static const Tone t[] = {
      {392.0f, 110, 0, SHAPE_BELL, 0, 0}, // G4 (deep bell toll)
      {659.3f, 130, 0, SHAPE_BELL, 0, 0}, // E5 (high melodic bell)
      {523.3f, 260, 0, SHAPE_BELL, 6, 5}
      // C5 (warm home clock bell resolution with lingering ring-out)
  };
  playPresetTones(t, ARRAY_COUNT(t));
}

// Refreshing Morning Breeze & Wind-Chime (Atmospheric pentatonic weather chime)
void soundWeather() {
  static const Tone t[] = {
      {587.3f, 90, 0, SHAPE_BELL, 0, 0},  // D5 (gentle airy droplet)
      {784.0f, 110, 0, SHAPE_BELL, 0, 0}, // G5 (bright sunny sky)
      {880.0f, 240, 0, SHAPE_BELL, 14, 8}
      // A5 (fluttering wind chime in a gentle breeze)
  };
  playPresetTones(t, ARRAY_COUNT(t));
}

// Inquisitive Wall-E "Hm?"
void soundListening() {
  static const Tone t[] = {{440, 80, 640, SHAPE_WARM_VOCAL, 0, 0}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.65f);
}

// Soft, silky crystal water-drop tap on touch (gentle gain & warm bell decay)
void soundTouchBlip() {
  static const Tone t[] = {{620, 38, 880, SHAPE_BELL, 0, 0}};
  playPresetTones(t, ARRAY_COUNT(t), false, 0.40f, false);
}

// Smooth Marimba Volume Cues
void soundVolUp() {
  static const Tone t[] = {
      {440, 42, 0, SHAPE_BELL, 0, 0}, // A4
      {554, 58, 0, SHAPE_BELL, 0, 0}  // C#5
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.50f, false);
}

void soundVolDown() {
  static const Tone t[] = {
      {554, 42, 0, SHAPE_BELL, 0, 0}, // C#5
      {440, 58, 0, SHAPE_BELL, 0, 0}  // A4
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.50f, false);
}

// ============================================================
// INTERACTIVE SOUNDBOARD PRESETS
// ============================================================
void soundFart() {
  // Harmonic-shifted >=125Hz so tiny speaker reproduces rumble without distortion
  static const Tone t[] = {
      {210, 60, 155, SHAPE_PURR, 30, 15}, {165, 70, 135, SHAPE_PURR, 25, 12},
      {235, 40, 145, SHAPE_PURR, 20, 10}, {150, 90, 130, SHAPE_PURR, 35, 14},
      {180, 80, 125, SHAPE_PURR, 25, 10}, {145, 140, 120, SHAPE_PURR, 15, 8}};
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, true, true);
}

void soundLaser() {
  static const Tone t[] = {{1800, 65, 260, SHAPE_CHIRP, 0, 0}};
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, true, true);
}

void soundFanfare() {
  static const Tone t[] = {{440, 90, 440, SHAPE_WARM_VOCAL, 0, 0},
              {554, 90, 554, SHAPE_WARM_VOCAL, 0, 0},
              {659, 100, 659, SHAPE_WARM_VOCAL, 0, 0},
              {880, 260, 880, SHAPE_WARM_VOCAL, 25, 14}};
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, true, true);
}

// Soft, musical acoustic marimba chime for skin and face change
void soundCoin() {
  static const Tone t[] = {
      {523.3f, 65, 0, SHAPE_BELL, 0, 0},  // C5
      {784.0f, 160, 0, SHAPE_BELL, 10, 7} // G5 resonant chime
  };
  playPresetTones(t, ARRAY_COUNT(t));
}

// Short, non-blocking Chai sip cue (clink + airy sip + cozy "mmm", no 2s silence)
void soundChaiSip() {
  static const Tone t[] = {
      {1046.5f, 45, 1318.5f, SHAPE_BELL, 0, 0},       // Gentle cup clink
      {1150.0f, 280, 2150.0f, SHAPE_BREATH, 0, 0},    // Airy slurp
      {320.0f, 95, 210.0f, SHAPE_WARM_VOCAL, 0, 0},   // Swallow
      {360.0f, 220, 440.0f, SHAPE_WARM_VOCAL, 14, 7}, // Cozy "mmm"
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

// Short, non-blocking Cookie crunch cue (no 1-2s silence tones blocking queue)
void soundCookieMunch() {
  static const Tone t[] = {
      {2400.0f, 60, 850.0f, SHAPE_BREATH, 0, 0},
      {0, 18, 0, SHAPE_SINE, 0, 0},
      {1950.0f, 70, 700.0f, SHAPE_BREATH, 0, 0},
      {0, 90, 0, SHAPE_SINE, 0, 0},
      {290.0f, 60, 360.0f, SHAPE_WARM_VOCAL, 0, 0},
      {0, 60, 0, SHAPE_SINE, 0, 0},
      {784.0f, 130, 1046.5f, SHAPE_BELL, 10, 6},
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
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
  playPresetTones(t, ARRAY_COUNT(t), false, 0.72f);
}

void soundBubblePop() {
  static const Tone t[] = {
      {310.0f, 240, 680.0f, SHAPE_SINE, 0, 0},
      {0, 30, 0, SHAPE_SINE, 0, 0},
      {2200.0f, 38, 420.0f, SHAPE_BREATH, 0, 0},
      {0, 55, 0, SHAPE_SINE, 0, 0},
      {659.3f, 55, 880.0f, SHAPE_BELL, 8, 7}
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.58f);
}

void soundBookPage() {
  static const Tone t[] = {
      {2400.0f, 55, 1200.0f, SHAPE_BREATH, 0, 0},
      {0, 35, 0, SHAPE_SINE, 0, 0},
      {784.0f, 60, 0, SHAPE_BELL, 0, 0}
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.42f);
}

void soundLofiVibe() {
  static const Tone t[] = {
      {261.6f, 110, 0, SHAPE_BELL, 0, 0},
      {329.6f, 110, 0, SHAPE_BELL, 0, 0},
      {392.0f, 110, 0, SHAPE_BELL, 0, 0},
      {493.9f, 220, 0, SHAPE_BELL, 12, 6}
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.45f);
}

void soundStretch() {
  static const Tone t[] = {
      {260.0f, 300, 520.0f, SHAPE_WARM_VOCAL, 10, 5},
      {0, 40, 0, SHAPE_SINE, 0, 0},
      {640.0f, 240, 300.0f, SHAPE_BREATH, 0, 0}
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.54f);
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
  playPresetTones(t, ARRAY_COUNT(t), false, 0.56f);
}

void soundYawn() {
  // Soft human-like night yawn: gentle inhale -> slow 300->180 Hz glide -> soft "aaaaah" tail
  static const Tone t[] = {
      {240.0f, 220, 300.0f, SHAPE_BREATH, 0, 0},
      {300.0f, 1180, 180.0f, SHAPE_WARM_VOCAL, 8, 4},
      {180.0f, 450, 130.0f, SHAPE_BREATH, 0, 0}
  };
  playPresetTones(t, ARRAY_COUNT(t), false, 0.42f);
}

void soundSadViolin() {
  static const Tone t[] = {{659, 250, 620, SHAPE_WARM_VOCAL, 18, 8},
              {620, 250, 554, SHAPE_WARM_VOCAL, 18, 8},
              {554, 320, 494, SHAPE_WARM_VOCAL, 20, 8},
              {494, 450, 440, SHAPE_WARM_VOCAL, 25, 6}};
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, true, true);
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
  playPresetTones(t, ARRAY_COUNT(t), true, 0.88f, true, true);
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
  playPresetTones(t, ARRAY_COUNT(t), false, 1.0f, true, true);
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
  if (spkOwner.load() == SPK_SPEECH || isSpeechPlaying() || s_adpcmActive.load()) {
    return false;
  }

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
  wakeWordSuppressUntil(millis() + 1200UL);
  return !aborted && !cancelRequest && !startRecording;
}

bool playShinchanDanceAudio(bool (*onTick)(uint32_t elapsedMs, void *ctx),
                            void *ctx) {
  return playAdpcmClip(SHINCHAN_DANCE_ADPCM, sizeof(SHINCHAN_DANCE_ADPCM),
                       SHINCHAN_DANCE_SR, SHINCHAN_DANCE_SAMPLES, onTick, ctx);
}