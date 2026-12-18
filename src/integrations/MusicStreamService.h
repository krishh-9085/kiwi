#pragma once
#include <Arduino.h>

bool isMusicBridgeConfigured();
bool isMusicStreaming();
void stopMusicStream();
void pauseMusicStream();
void resumeMusicStream();
bool isMusicPaused();
uint8_t getMusicBufferPercent();
uint32_t getMusicPlayedSeconds();
int getLastMusicStreamStatus();
bool pingMusicBridge();
bool streamMusicFromBridge(const String &songQuery);
