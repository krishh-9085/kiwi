#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>
#include <atomic>

// ============================================================
// LLM TOOL / SMART ACTION EXECUTOR
// ============================================================

enum ActionSource : uint8_t {
  ACT_SRC_USER_VOICE = 0,
  ACT_SRC_WEB = 1,
  ACT_SRC_BOREDOM = 2,
  // slot 3 removed (was email)
};

extern int lastActionsExecuted;
extern bool pendingSleepAction;
extern std::atomic<bool> timerAlarmCancel;
void queuePendingSleepAction();
void clearPendingSleepAction();
void triggerPendingSleepAction(bool requirePending = true);

// Returns true if the bracket tag at [tagStart..tagEnd] is immediately wrapped
// in ASCII or curly quotes (ignoring intervening spaces).
bool isQuotedActionTag(const String &text, int tagStart, int tagEnd);

// Scans text for [ACTION: ...] tags, executes all requested robot actions,
// and removes the tags so speech/TTS and chat logs remain clean and natural.
// Returns count of executed actions.
int parseAndExecuteActions(String &text, bool expressiveOnly = false,
                           ActionSource src = ACT_SRC_USER_VOICE,
                           const String &userUtterance = "");

// Executes a single action command string, e.g. "volume 80", "skin cat", "timer 60 Study"
bool executeRobotAction(const String &actionCmd,
                        ActionSource src = ACT_SRC_USER_VOICE,
                        const String &userUtterance = "");

// Maps friendly skin name to EyeSkin enum
bool setEyeSkinByName(const String &nameIn);

// Controls onboard NeoPixel RGB LED (on/off/auto/brightness/color)
bool applyRgbLightAction(const String &paramIn, String *outHi = nullptr,
                         String *outEn = nullptr);

// Switches active personality mode ("friendly", "funny", "serious", "savage", "cute", "custom")
Emotion getPersonalityEmotion(const String &modeIn);
bool applyPersonalityMode(const String &modeIn, bool resetHistory = true,
                          bool save = true, bool withFeedback = true);

// Plays named sound effect (returns false if sound name is unknown)
bool triggerSoundByName(const String &nameIn);
void clearDeferredActionSound();
bool playDeferredActionSound();

// Performs Kiwi's Shinchan "Balle Balle Te Shava Shava" dance choreography
bool executeShinchanDanceAction();

// Countdown timer subsystem (multi-timer with names + snooze + undo)
void checkRobotTimer();
bool startRobotTimer(uint32_t seconds, const String &label = "Timer",
                     bool isHindi = false);
void cancelRobotTimer(const String &targetLabel = "");
bool undoLastTimerCancel();
void stopRobotTimerAlarm();
bool snoozeRobotTimer(uint32_t snoozeSec = 300);
bool isRobotTimerActive();
bool isRobotTimerRinging();
int getActiveTimerCount();
uint32_t getRobotTimerRingingDurationMs();
uint32_t getRobotTimerRemainingSec();
String getRobotTimerLabel();
