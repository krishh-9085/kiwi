#pragma once
#include <Arduino.h>

bool isMusicBridgeConfigured();
bool isMusicStreaming();
void stopMusicStream();
bool streamMusicFromBridge(const String &songQuery);
