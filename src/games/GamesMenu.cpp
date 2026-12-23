#include "games/GamesMenu.h"
#include "games/DinoGame.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/touch/TouchController.h"
#include "power/PowerManager.h"
#include <atomic>
#include <stdio.h>

// ============================================================
// OFFLINE GAMES REGISTRY
// Adding a future game = one row here + its start(bool fromMenu) fn.
// BACK is always auto-appended at the bottom of the menu.
// ============================================================
static const GameEntry GAMES[] = {
    {"DINO", true, dinoGameStart},
    {"COMING SOON", false, nullptr},
};
static constexpr int kGameCount = (int)(sizeof(GAMES) / sizeof(GAMES[0]));
static constexpr int kBackIndex = kGameCount; // Auto-appended BACK row
static constexpr uint32_t kMenuHoldConfirmMs = 1000UL;
static constexpr uint32_t kMenuIdleTimeoutMs = 30000UL;

// Mini 12x13 dino icon for GAMES header (PROGMEM, zero heap)
static const uint8_t kMenuDinoIcon[] PROGMEM = {
    0x07, 0xE0, //      ######
    0x0F, 0xB0, //     ##### ##
    0x0F, 0xF0, //     ########
    0x0F, 0x00, //     ####
    0x0F, 0xC0, //     ######
    0x9F, 0x00, // #  #####
    0xDF, 0x80, // ## ######
    0xFF, 0x00, // ########
    0x7E, 0x00, //  ######
    0x3C, 0x00, //   ####
    0x36, 0x00, //   ## ##
    0x22, 0x00, //   #   #
    0x33, 0x00, //   ##  ##
};

static std::atomic<uint8_t> s_mode{GAME_UI_NONE};
static std::atomic<bool> s_paused{false};
static int s_selected = 0;
static bool s_holding = false;
static uint32_t s_pressAt = 0;
static bool s_holdConfirmed = false;
static uint32_t s_lastInputAt = 0;
static uint32_t s_menuLedUntil = 0;

bool gamesIsActive() { return s_mode.load(std::memory_order_relaxed) != GAME_UI_NONE; }
bool gamesMenuIsOpen() { return s_mode.load(std::memory_order_relaxed) == GAME_UI_MENU; }
bool gamesIsPlaying() { return s_mode.load(std::memory_order_relaxed) == GAME_UI_PLAYING; }
bool gamesIsPaused() { return s_paused.load(std::memory_order_relaxed); }
void gamesSetPaused(bool paused) { s_paused.store(paused, std::memory_order_relaxed); }
GameUiMode gamesGetMode() { return (GameUiMode)s_mode.load(std::memory_order_relaxed); }

static int firstSelectableIndex() {
  for (int i = 0; i < kGameCount; i++) {
    if (GAMES[i].enabled)
      return i;
  }
  return kBackIndex;
}

static int nextSelectableIndex(int cur) {
  for (int step = 1; step <= kGameCount + 1; step++) {
    int idx = (cur + step) % (kGameCount + 1);
    if (idx == kBackIndex || GAMES[idx].enabled)
      return idx;
  }
  return kBackIndex;
}

void gamesOpenMenu() {
  uint32_t now = millis();
  s_selected = firstSelectableIndex();
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_lastInputAt = now;
  s_paused.store(false, std::memory_order_relaxed);
  s_mode.store(GAME_UI_MENU, std::memory_order_release);
  dinoGameLoadHiScore();
  powerRequestCpuFreq(240);
  soundTouchBlip();
  rgbLedSetOverride(0, 210, 255); // Brief cyan flash acknowledging 5-tap
  s_menuLedUntil = now + 220UL;
  Serial.println("[GAME] menu open");
}

void gamesLaunchDino(bool fromMenu) {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  s_mode.store(GAME_UI_PLAYING, std::memory_order_release);
  powerRequestCpuFreq(240);
  dinoGameStart(fromMenu);
}

void gamesOnExitGame(bool returnToMenu) {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  if (returnToMenu) {
    s_selected = firstSelectableIndex();
    s_lastInputAt = millis();
    s_mode.store(GAME_UI_MENU, std::memory_order_release);
    resyncTouch();
    Serial.println("[GAME] back to menu");
  } else {
    gamesCloseAll();
  }
}

void gamesCloseAll() {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  s_mode.store(GAME_UI_NONE, std::memory_order_release);
  rgbLedClearOverride();
  resyncTouch();
  Serial.println("[GAME] closed -> face");
}

static void confirmMenuSelection() {
  if (s_selected == kBackIndex) {
    gamesCloseAll();
    return;
  }
  if (s_selected >= 0 && s_selected < kGameCount && GAMES[s_selected].enabled &&
      GAMES[s_selected].start) {
    s_holding = false;
    s_holdConfirmed = true;
    s_mode.store(GAME_UI_PLAYING, std::memory_order_release);
    powerRequestCpuFreq(240);
    GAMES[s_selected].start(true);
  }
}

void gamesHandlePress(uint32_t nowMs) {
  GameUiMode m = gamesGetMode();
  if (m == GAME_UI_MENU) {
    s_holding = true;
    s_pressAt = nowMs;
    s_holdConfirmed = false;
    s_lastInputAt = nowMs;
    return;
  }
  if (m == GAME_UI_PLAYING) {
    dinoGameHandlePress(nowMs);
  }
}

void gamesHandleRelease(uint32_t nowMs) {
  GameUiMode m = gamesGetMode();
  if (m == GAME_UI_MENU) {
    if (!s_holding)
      return;
    uint32_t held = (uint32_t)(nowMs - s_pressAt);
    bool alreadyConfirmed = s_holdConfirmed;
    s_holding = false;
    s_lastInputAt = nowMs;
    if (!alreadyConfirmed && held >= kMenuHoldConfirmMs) {
      confirmMenuSelection();
      return;
    }
    if (!alreadyConfirmed && held < 400UL) {
      s_selected = nextSelectableIndex(s_selected);
      soundTouchBlip();
    }
    s_holdConfirmed = false;
    return;
  }
  if (m == GAME_UI_PLAYING) {
    dinoGameHandleRelease(nowMs);
  }
}

void gamesTick(uint32_t nowMs) {
  GameUiMode m = gamesGetMode();
  if (m == GAME_UI_MENU) {
    if (s_menuLedUntil != 0 && (int32_t)(nowMs - s_menuLedUntil) >= 0) {
      s_menuLedUntil = 0;
      rgbLedClearOverride();
    }
    if (s_holding && !s_holdConfirmed) {
      if ((uint32_t)(nowMs - s_pressAt) >= kMenuHoldConfirmMs) {
        confirmMenuSelection();
        return;
      }
    }
    if (!s_holding && (uint32_t)(nowMs - s_lastInputAt) >= kMenuIdleTimeoutMs) {
      Serial.println("[GAME] menu idle timeout -> face");
      gamesCloseAll();
    }
    return;
  }
  if (m == GAME_UI_PLAYING && !gamesIsPaused()) {
    dinoGameTick(nowMs);
  }
}

void gamesRender(Adafruit_SSD1306 &d, uint32_t nowMs) {
  GameUiMode m = gamesGetMode();
  if (m == GAME_UI_MENU) {
    d.clearDisplay();
    d.setTextSize(1);
    d.setTextWrap(false);

    uint32_t hi = dinoGameGetHiScore();
    char lineBuf[28];

    // Outer rounded card frame + inverted top header bar
    d.drawRoundRect(1, 0, 126, 64, 4, SSD1306_WHITE);
    d.fillRoundRect(1, 0, 126, 14, 4, SSD1306_WHITE);
    d.fillRect(1, 9, 126, 5, SSD1306_WHITE); // square off bottom of header bar

    // Header: mini dino icon + GAMES title + HI score (or OFFLINE badge)
    d.drawBitmap(6, 1, kMenuDinoIcon, 12, 13, SSD1306_BLACK);
    d.setTextColor(SSD1306_BLACK);
    d.setCursor(22, 3);
    d.print(F("GAMES"));
    if (hi > 0) {
      snprintf(lineBuf, sizeof(lineBuf), "HI %05lu", (unsigned long)hi);
      d.setCursor(74, 3);
      d.print(lineBuf);
    } else {
      d.setCursor(80, 3);
      d.print(F("OFFLINE"));
    }

    // Registry items + auto-appended BACK row
    int rowY = 17;
    for (int i = 0; i <= kGameCount; i++) {
      bool isBack = (i == kBackIndex);
      bool enabled = isBack || GAMES[i].enabled;
      bool sel = (i == s_selected);

      if (sel) {
        d.fillRoundRect(5, rowY, 118, 11, 2, SSD1306_WHITE);
        d.setTextColor(SSD1306_BLACK);
      } else {
        d.setTextColor(SSD1306_WHITE);
      }

      if (isBack) {
        d.setCursor(10, rowY + 2);
        d.print(sel ? F("> BACK") : F("  BACK"));
        if (sel) {
          d.setCursor(96, rowY + 2);
          d.print(F("EXIT"));
        }
      } else if (enabled) {
        snprintf(lineBuf, sizeof(lineBuf), "%s %s", sel ? ">" : " ",
                 GAMES[i].name);
        d.setCursor(10, rowY + 2);
        d.print(lineBuf);
        if (sel) {
          d.setCursor(96, rowY + 2);
          d.print(F("PLAY"));
        }
      } else {
        // Clean centered placeholder (no broken pixel stripes)
        d.setCursor(19, rowY + 2);
        d.print(F("- Coming Soon -"));
      }
      rowY += 12;
    }

    // Bottom divider + hint or 2s hold progress bar
    d.drawFastHLine(5, 53, 118, SSD1306_WHITE);
    if (s_holding && !s_holdConfirmed) {
      uint32_t held = (uint32_t)(nowMs - s_pressAt);
      float prog = (held >= kMenuHoldConfirmMs)
                       ? 1.0f
                       : ((float)held / (float)kMenuHoldConfirmMs);
      int fillW = (int)(110.0f * prog);
      d.drawRoundRect(8, 55, 112, 6, 2, SSD1306_WHITE);
      if (fillW > 0)
        d.fillRect(9, 56, fillW, 4, SSD1306_WHITE);
    } else {
      d.setTextColor(SSD1306_WHITE);
      d.setCursor(13, 55);
      d.print(F("TAP:NEXT  HOLD:OK"));
    }
    return;
  }

  if (m == GAME_UI_PLAYING) {
    dinoGameRender(d, nowMs);
  }
}
