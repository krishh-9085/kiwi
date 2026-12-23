#pragma once
#include <Arduino.h>

void powerInit();      // call from setup() after loadConfig() and before initDisplay()
void powerUpdate();    // call from loop(), once per iteration
bool powerIsSleepRequested();
void powerMarkVoiceTurnEnded();
bool shouldDeferBgFetch();
bool powerOffNow();          // false = blocked by a guard
void powerOffWakeGateEarly(); // call first in setup(), may re-sleep

void powerNotifyActivity();
void powerSetCpuFreq(uint32_t mhz);
void powerRequestCpuFreq(uint32_t mhz);
void powerApplyPendingCpuFreq();
uint32_t powerGetCpuFreq();
bool powerIsHardwareSleeping();
void initOtaPendingCache();
bool isOtaPendingVerify();
void clearOtaPendingVerify();

extern bool suppressBootGreeting;
extern bool skipBootWakeAnim;
extern bool wakeFromDeepSleepWakeAnim;

