#include "behavior/state/ProactiveRules.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "hardware/peripherals/RgbLed.h"
#include "integrations/AqiService.h"
#include "integrations/WeatherService.h"
#include <Arduino.h>

static bool isRainyWeatherNow() {
  if (!hasValidWeatherData()) {
    return false;
  }
  String d = weatherDesc;
  d.toLowerCase();
  if (d.indexOf("rain") >= 0 || d.indexOf("drizzle") >= 0 ||
      d.indexOf("thunder") >= 0 || d.indexOf("shower") >= 0) {
    return true;
  }
  return getWeatherRainChance() >= 60;
}

static bool isOutgoingReminderLabel(const String &label) {
  String low = label;
  low.toLowerCase();
  static const char *const kOutWords[] = {
      "leave",   "go out",  "office",  "college", "school",  "market",
      "bahar",   "jaana",   "jana",    "nikalna", "nikal",   "gym",
      "walk",    "class",   "train",   "flight",  "bus",     "meeting",
      "बाहर",     "ऑफिस",    "कॉलेज",   "स्कूल",   "मार्केट",  "जिम",
      "जाना",    "निकलना",   "क्लास",   nullptr};
  for (int i = 0; kOutWords[i] != nullptr; i++) {
    if (low.indexOf(kOutWords[i]) >= 0) {
      return true;
    }
  }
  return false;
}

String buildProactiveReminderHint(const String &label, bool devanagari,
                                  bool english) {
  if (isRainyWeatherNow() && isOutgoingReminderLabel(label)) {
    Serial.printf("[PROACTIVE] Rain hint attached (rainChance=%d)\n",
                  getWeatherRainChance());
    if (devanagari) {
      return " बाहर बारिश हो रही है, छाता ले लेना!";
    }
    if (english) {
      return " It is raining outside, grab an umbrella!";
    }
    return " Bahar baarish ho rahi hai, umbrella le lena!";
  }
  return "";
}

String buildProactiveGreetingAddon(int hour, bool devanagari, bool english) {
  // Morning AQI warning (5 AM - 11 AM) when air quality is Very Poor / Severe.
  if (hour >= 5 && hour <= 11 && hasValidAqiData() && getAqiValue() >= 250) {
    Serial.printf("[PROACTIVE] Morning AQI warning attached (aqi=%d)\n",
                  getAqiValue());
    if (devanagari) {
      return " आज हवा बहुत खराब है, बाहर जाते वक्त मास्क पहनना।";
    }
    if (english) {
      return " Air quality is very poor today, consider wearing a mask outside.";
    }
    return " Aaj AQI bahut kharab hai, bahar jate waqt mask pehen lena.";
  }
  // Rain heads-up in morning/afternoon greetings.
  if (hour >= 6 && hour <= 18 && isRainyWeatherNow()) {
    Serial.printf("[PROACTIVE] Weather rain greeting addon (rainChance=%d)\n",
                  getWeatherRainChance());
    if (devanagari) {
      return " बाहर बारिश भी हो रही है, छाता साथ रखना।";
    }
    if (english) {
      return " Also it is raining outside, keep an umbrella handy.";
    }
    return " Bahar baarish bhi ho rahi hai, umbrella saath rakhna.";
  }
  return "";
}

void applyProactiveLateNightLed(int hour) {
  if (!rgbLedEnabled.load() || inCircadianSleep || manualSleep) {
    return;
  }
  if (hour >= 23 || hour < 5) {
    // Gentle warm dim glow for late-night check-ins (non-intrusive).
    rgbLedShow(45, 22, 6);
    Serial.printf("[PROACTIVE] Late-night warm dim LED applied (hour=%d)\n", hour);
  }
}
