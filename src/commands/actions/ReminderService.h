#pragma once
#include <Arduino.h>
#include <atomic>

static constexpr int MAX_REMINDERS = 6;

extern std::atomic<bool> showReminderScreen;

void initReminders();
bool areReminderSlotsFull();
bool addReminderInSeconds(uint32_t delaySec, const String &label,
                          uint32_t repeatSec = 0, uint8_t *outHour = nullptr,
                          uint8_t *outMin = nullptr);
bool addReminderAtClockTime(uint8_t hh, uint8_t mm, const String &label,
                            int dayOffsetHint = 0, uint32_t repeatSec = 0);
int cancelAllReminders();
int cancelRemindersMatching(const String &keyword);
bool cancelReminderBySlot(int slotIdx);
int getActiveReminderCount();
String getRemindersSummary(bool hindi);
String buildRemindersJson();

void checkReminders();
bool isReminderRinging();
void stopReminderAlarm();
bool snoozeReminder(uint32_t snoozeSec = 300);
String getRingingReminderLabel();
void getRingingReminderTime(uint8_t &outHour, uint8_t &outMin);
uint32_t getNextReminderSeconds();
