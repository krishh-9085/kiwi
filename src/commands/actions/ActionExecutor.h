#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>

// ============================================================
// LLM TOOL / SMART ACTION EXECUTOR
// ============================================================

extern int lastActionsExecuted;
extern bool pendingSleepAction;
void triggerPendingSleepAction();

// Scans text for [ACTION: ...] tags, executes all requested robot actions,
// and removes the tags so speech/TTS and chat logs remain clean and natural.
// Returns count of executed actions.
int parseAndExecuteActions(String &text, bool expressiveOnly = false);

// Executes a single action command string, e.g. "volume 80", "skin cat", "timer 60 Study"
bool executeRobotAction(const String &actionCmd);

// Maps friendly skin name to EyeSkin enum
bool setEyeSkinByName(const String &nameIn);

// Controls onboard NeoPixel RGB LED (on/off/auto/brightness/color)
bool applyRgbLightAction(const String &paramIn, String *outHi = nullptr,
                         String *outEn = nullptr);

// Switches active personality mode ("friendly", "funny", "serious", "savage", "cute", "custom")
Emotion getPersonalityEmotion(const String &modeIn);
bool applyPersonalityMode(const String &modeIn, bool resetHistory = true,
                          bool save = true, bool withFeedback = true);

// Plays named sound effect
void triggerSoundByName(const String &nameIn);
void clearDeferredActionSound();
bool playDeferredActionSound();

// Performs Kiwi's Shinchan "Balle Balle Te Shava Shava" dance choreography
bool executeShinchanDanceAction();

// Countdown timer subsystem (multi-timer with names + snooze)
void checkRobotTimer();
void startRobotTimer(uint32_t seconds, const String &label = "Timer",
                     bool isHindi = false);
void cancelRobotTimer();
void stopRobotTimerAlarm();
bool snoozeRobotTimer(uint32_t snoozeSec = 300);
bool isRobotTimerActive();
bool isRobotTimerRinging();
int getActiveTimerCount();
uint32_t getRobotTimerRingingDurationMs();
uint32_t getRobotTimerRemainingSec();
String getRobotTimerLabel();
