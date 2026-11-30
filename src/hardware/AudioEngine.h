#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <driver/i2s_std.h>

extern i2s_chan_handle_t rxHandle;
extern i2s_chan_handle_t txHandle;

// ---------- Hardware & Driver ----------
bool startAudio();
bool audioRxLock(uint32_t waitMs = 150);
void audioRxUnlock();
void audioDrainRxDmaOnly();
void drainMic();
void detectMicSlot();
bool setMicSlot(int slot, bool persist = false, bool force = false);
int getMicSlot();
bool isMicSlotLocked();
void setMicSlotLocked(bool locked);

// ---------- Speaker Output & DSP ----------
bool spkWriteAll(const void *data, size_t bytes);
bool spkFlush();
void spkPushSample(int16_t s);
void spkBeginSpeech();
void spkEndSpeech();
void spkAbortSpeech();
void audioSleepPrepare();
void audioSleepWake();
void makeWavHeader(uint8_t *h, uint32_t dataSize);

// ---------- Tone Synthesis Engine ----------
void playToneQueue(Tone *tones, int count, bool lipSync = false);
void updateTonePlayer();
void toneStop();
bool isTonePlaying();
bool isSpeechPlaying();
bool kiwiIsOutputting();
float getSpeechAmplitude();
float getSpeechBrightness();
float getToneMouthAmplitude();
float getTonePitchNorm();

// ---------- Robotic Sound Effects ----------
void soundPetLove();
void soundPetGiggle();
void soundPetShy();
void soundPetSparkle();
void soundFeedHappy();
void soundPetKiss();
void soundPetCuddle();
void soundPetPlayful();
void soundPetSleepy();
void soundPetProud();
void soundPetSurprised();
void playBootChime();
void soundError();
void soundClock();
void soundWeather();
void soundListening();
void soundTouchBlip();
void soundVolUp();
void soundVolDown();

// ---------- Interactive Soundboard FX ----------
void soundFart();
void soundLaser();
void soundFanfare();
void soundCoin();
void soundSadViolin();
void soundCrying();
void soundLaughing();
bool playAdpcmClip(const uint8_t *data, size_t byteLen, uint32_t sampleRate,
                   uint32_t totalSamples = 0,
                   bool (*onTick)(uint32_t elapsedMs, void *ctx) = nullptr,
                   void *ctx = nullptr);
bool playShinchanDanceAudio(bool (*onTick)(uint32_t elapsedMs, void *ctx) = nullptr,
                            void *ctx = nullptr);
