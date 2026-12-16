#pragma once
#include "hardware/audio/AudioEngine.h"
#include "config/HardwareConfig.h"
#include "core/Timing.h"
#include <atomic>
#include <math.h>
#include <stdint.h>

#ifndef TONE_PEAK_FRACTION
#if SPEAKER_COIN_8OHM_1W
#define TONE_PEAK_FRACTION 0.34f
#else
#define TONE_PEAK_FRACTION 0.35f
#endif
#endif

#ifndef TONE_BLOCK_FRAMES
#define TONE_BLOCK_FRAMES 256
#endif

#ifndef TX_FRAMES
#define TX_FRAMES 512
#endif

enum SpkOwner : uint8_t { SPK_NONE, SPK_TONE, SPK_SPEECH };
extern std::atomic<SpkOwner> spkOwner;
extern std::atomic<bool> s_adpcmActive;
extern std::atomic<uint32_t> s_lastSpeechPushAt;
extern std::atomic<bool> tonePlaying;
extern std::atomic<float> s_speechAmplitude;
extern std::atomic<float> s_speechBrightness;
extern std::atomic<float> s_speechStress;
extern std::atomic<float> s_toneMouthAmplitude;
extern std::atomic<float> s_tonePitchNorm;
extern int32_t txBuf[TX_FRAMES * 2];
extern int txPos;

void resetLipSyncState();
void clearTonePlayerState();
float audioVolumeGain();
int32_t audioToFrame32(float x);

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
