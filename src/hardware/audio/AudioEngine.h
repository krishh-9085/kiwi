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
void spkBeginMusic();
void spkEndSpeech();
void spkAbortSpeech();
void spkSetSpeechWhisperMode(bool enabled);
void spkSetSpeechContinuation(bool on);
bool spkTryClaimSpeechOwner();
void spkReleaseSpeechOwner();
void audioSetBrownoutGainCap(bool enabled);
bool audioSleepPrepare();
void audioSleepWake();
void makeWavHeader(uint8_t *h, uint32_t dataSize);

// ---------- Tone Synthesis Engine ----------
void playToneQueue(const Tone *tones, int count, bool lipSync = false,
                   float gainScale = 1.0f);
void playSneezeBurstWithVoice(float gainScale = 0.85f);
void scheduleSoundAt(uint32_t atMs, void (*fn)(), const char *tag = nullptr,
                     uint8_t prio = 1);
void cancelScheduledSounds();
void updateTonePlayer();
void toneStop();
void toneFadeOut(uint32_t fadeMs = 40);
bool isTonePlaying();
bool isSpeechPlaying();
bool spkIsOwnerNone();
bool kiwiIsOutputting();
bool audioIsMuted();
void audioSetMuted(bool muted);
bool audioToggleMute();
float getSpeechAmplitude();
void decaySpeechAmplitude(float factor);
float getSpeechBrightness();
float getSpeechStress();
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
void soundChaiSip();
void soundCookieMunch();
void soundSneeze();
void soundBubblePop();
void soundBookPage();
void soundLofiVibe();
void soundStretch();
void soundWhistle();
void soundYawn();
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
void soundHappy();
void soundSad();
void soundSurprised();
void soundAngry();
void soundCute();
void soundExcited();
void soundConfused();
void soundWink();
void soundSmug();
void soundCurious();
void soundBored();
void soundScared();
void soundSuspicious();
void soundDizzy();
void soundEvil();
void soundHearts();
void soundDead();
void soundCool();
void soundSinging();
void soundParty();
void soundNervous();
void soundWhisper();
void soundCalm();
void soundTired();
void soundShy();
void soundCaring();
void soundShiver();
void soundSleeping();
void soundThinking();
void soundReminderSet();
void soundReminderAlarm();
void soundTimerDone();
void soundGreeting();
void soundSuccess();
void soundDismiss();
void soundWakeDetect();
void soundWakeBell();
void soundMusicStart();
void soundMusicStop();
void soundLowBattery();
void soundOta();

// ---------- Keyframe-Synced Cameo Cue Pieces ----------
void soundSneezeInhale1();
void soundSneezeInhale2();
void soundSneezeBurst();
void soundSneezePuff();
void soundSneezeSniff();
void soundBubbleInflate();
void soundBubblePopOnly();
void soundBubbleWink();
void soundChaiClink();
void soundChaiSlurp();
void soundChaiMmm();
void soundCookieCrunch1();
void soundCookieCrunch2();
void soundCookieCrunch3();
void soundCookieNom();
void soundStretchSweep();
void soundStretchSigh();
void soundBookSwish();
bool playShinchanDanceAudio(bool (*onTick)(uint32_t elapsedMs, void *ctx) = nullptr,
                            void *ctx = nullptr);
