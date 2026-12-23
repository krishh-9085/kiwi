#pragma once
#include <Adafruit_SSD1306.h>
#include <stdint.h>

void dinoGameLoadHiScore();
uint32_t dinoGameGetHiScore();
void dinoGameFlushHiScoreIfPending();

void dinoGameStart(bool fromMenu);
void dinoGameHandlePress(uint32_t nowMs);
void dinoGameHandleRelease(uint32_t nowMs);
void dinoGameTick(uint32_t nowMs);
void dinoGameRender(Adafruit_SSD1306 &d, uint32_t nowMs);
