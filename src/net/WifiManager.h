#pragma once
#include <Arduino.h>

class DNSServer;

extern DNSServer dnsServer;

// ---------- Captive DNS Pump ----------
void pumpDns();

// ---------- mDNS & AP/STA Lifecycle ----------
void initMdns(const char *mode);
void createAPName();
void startAP();
void startAPParallel();
void startConnectHomeAsync();
bool isWifiConnecting();
void finalizeWifiConnected();
void finalizeWifiOffline();
void maintainWiFi();

// ---------- NTP Time Sync & Timezone ----------
void applyConfiguredTimezone();
void startNtpAsync();
bool checkNtpSync();
bool syncTimeFromNTP();

// ---------- Heap / Local Network Guards ----------
bool suspendLocalNet();
void restoreWebAndAP(bool apWasUp);
