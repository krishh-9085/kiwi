#pragma once
#include <Arduino.h>

// Lightweight local cross-signal combiner (zero LLM/API cost).
// Combines Weather, AQI, Reminders, and Time/Mood into subtle helpful hints.
String buildProactiveReminderHint(const String &label, bool devanagari,
                                  bool english);
String buildProactiveGreetingAddon(int hour, bool devanagari, bool english);
void applyProactiveLateNightLed(int hour);
