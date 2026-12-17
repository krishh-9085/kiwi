#pragma once
#include <Arduino.h>

void loadConfig();
void saveConfig();              // Debounced save: marks config dirty, commits to NVS after idle debounce
bool saveConfigImmediate();     // Immediate synchronous commit to NVS (for /save, OTA, or shutdown)
void savePersonalityNvsOnly();  // Fast single-key NVS commit for personality switches (avoids 50-key flash stall)
void saveVolumeNvsOnly();       // Fast single-key NVS commit for speaker volume changes (survives sudden reboots)
void serviceConfigManager();    // Periodic tick to flush dirty config after debounce timeout
bool isConfigDirty();
void clearConfig();
void addOrUpdateSavedWifi(const String &ssid, const String &pass);
bool removeSavedWifi(int idx);

String normalizeSttLang(const String &v);
String normalizeSttProvider(const String &v);
String normalizeTtsProvider(const String &v);
String sanitizeUrl(const String &val, const char *defaultUrl,
                   bool requireHttps = false);
String sanitizeField(const String &val, const char *defaultVal = "");
String sanitizeHostname(const String &raw);
