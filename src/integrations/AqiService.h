#pragma once
#include <Arduino.h>

// Indian CPCB AQI scale (computed from Open-Meteo CAMS PM2.5 / PM10 — approx)
enum AqiBand : uint8_t {
  AQI_BAND_UNKNOWN = 0,
  AQI_BAND_GOOD = 1,         // 0-50
  AQI_BAND_SATISFACTORY = 2, // 51-100
  AQI_BAND_MODERATE = 3,     // 101-200
  AQI_BAND_POOR = 4,         // 201-300
  AQI_BAND_VERY_POOR = 5,    // 301-400
  AQI_BAND_SEVERE = 6        // 401-500
};

bool hasValidAqiData();
bool hasDisplayAqiData();
bool shouldRefreshAqi(uint32_t maxAgeMs = 1800000UL);
void invalidateAqiCache();
void loadAqiCacheFromNvs();
int getAqiCacheAgeMinutes();
bool fetchAqi();
bool fetchAqiAsync();
bool isAqiFetchRunning();
bool hasAqiFetchError();

int getAqiValue();
float getAqiPm25();
float getAqiPm10();
uint32_t getLastAqiFetchAt();
AqiBand getAqiBand(int aqi);
const char *getAqiCategoryName(int aqi);
const char *getAqiCategoryShort(int aqi);
String getAqiAdvice(int aqi, bool english);
void getAqiLedColor(int aqi, uint8_t &r, uint8_t &g, uint8_t &b);

// Temporary LED category flash (saves & restores previous manual override)
void triggerAqiLedFlash(int aqi, uint32_t durationMs = 5000UL);
void tickAqiLedRestore();

// Morning greeting AQI line (canned, never from LLM prompt)
void maybeSpeakMorningAqiLine(int hour);

// Proactive category-cross alert (Poor 201+ upward crossing only, 2h expiry)
void checkAqiAlert();
