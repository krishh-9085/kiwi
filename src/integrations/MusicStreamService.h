#pragma once
#include <Arduino.h>

bool isMusicBridgeConfigured();
bool isMusicStreaming();
void stopMusicStream();
int getLastMusicStreamStatus();
bool streamMusicFromBridge(const String &songQuery);
