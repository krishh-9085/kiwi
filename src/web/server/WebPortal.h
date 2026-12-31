#pragma once
#include <Arduino.h>

class WebServer;

extern WebServer server;
extern volatile int8_t pendingSound;
extern volatile bool otaInProgress;
extern volatile uint32_t lastWebRequestAt;

void pumpWeb();
void notifyWebRequest();

// ---------- Security (Same-Origin, CSRF & Rate Limit) ----------
bool checkPortalRateLimit(uint32_t bucketId, uint32_t minGapMs);
const String &getPortalCsrfToken();
bool verifyPortalSameOrigin();
bool verifyPortalCsrfToken();
bool verifyPortalWriteRequest();
void sendPortalRejectOrigin();

// ---------- Web Server & Endpoints ----------
void startWeb();
bool isWebServerStarted();
String maskSecret(const String &s);
bool isMaskedSecret(const String &s);
void handleRoot();
void handleSave();
void handleDoAction();
void handleStatus();
void handleFaceFrame();
void handleConfigApi();
void handleScanNetworks();
void handleMusicBridgePing();
void handleRemoveSavedWifi();
void handleOtaStatus();
void handleOtaInstall();
void handleOtaRollback();
bool isOtaTaskActive();
void servicePendingOta();
void processPendingSound();
