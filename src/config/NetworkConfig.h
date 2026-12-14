#pragma once
#include "config/CoreConfig.h"

// ============================================================
// WIFI, AP & MDNS CONFIGURATION
// ============================================================
extern char apPasswordBuf[32];
extern const char *AP_PASSWORD;
extern const int AP_CHANNEL;
extern IPAddress apIP;
extern IPAddress apMask;

extern String apSSID;
extern bool apMode;
extern String wifiSSID, wifiPassword;
static constexpr int MAX_SAVED_WIFIS = 3;
extern String wifiSsidList[MAX_SAVED_WIFIS];
extern String wifiPassList[MAX_SAVED_WIFIS];
extern int wifiSavedCount;
extern String mdnsHostname;

// ============================================================
// LIVE WEATHER
// ============================================================
extern String weatherCity;
extern String weatherLat;
extern String weatherLon;
extern float weatherTemp;
extern int weatherCode;
extern int weatherHumidity;
extern float weatherWind;
extern String weatherDesc;
extern uint32_t lastWeatherFetchAt;
extern std::atomic<bool> showWeatherScreen;

// ============================================================
// GMAIL BRIDGE & LAPTOP MUSIC RELAY BRIDGE
// ============================================================
extern String emailBridgeUrl;
extern String emailBridgeToken;
extern bool emailAlertsEnabled;
extern bool emailReadAloud;
extern int emailPollMinutes;
extern std::atomic<bool> showEmailScreen;

extern String musicBridgeUrl;
