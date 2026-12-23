#pragma once
#include <Arduino.h>
#include <Adafruit_SSD1306.h>
#include <stdint.h>

// Registry entry for offline games. Add one row in GAMES[] to add a new game.
struct GameEntry {
  const char *name;
  bool enabled;
  void (*start)(bool fromMenu);
};

enum GameUiMode : uint8_t {
  GAME_UI_NONE = 0,
  GAME_UI_MENU,
  GAME_UI_PLAYING
};

// State queries (lock-free, safe from Core 0/1)
bool gamesIsActive();
bool gamesMenuIsOpen();
bool gamesIsPlaying();
bool gamesIsPaused();
void gamesSetPaused(bool paused);
GameUiMode gamesGetMode();

// Navigation & lifecycle
void gamesOpenMenu();
void gamesLaunchDino(bool fromMenu = false);
void gamesOnExitGame(bool returnToMenu);
void gamesCloseAll();

// Input (raw press/release timestamps in ms — zero tap-window delay)
void gamesHandlePress(uint32_t nowMs);
void gamesHandleRelease(uint32_t nowMs);

// Tick & render (called from existing ui_disp_task / tickFace — no extra task)
void gamesTick(uint32_t nowMs);
void gamesRender(Adafruit_SSD1306 &d, uint32_t nowMs);

// Helper shared by menu to read cached Dino high score
uint32_t dinoGameGetHiScore();
