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

// Pending-event queue (multiple producers -> UI-task single consumer, zero heap)
enum GamesEventType : uint8_t {
  GAME_EVT_OPEN_MENU = 0,
  GAME_EVT_LAUNCH_DINO,
  GAME_EVT_EXIT_GAME,
  GAME_EVT_CLOSE_ALL,
  GAME_EVT_PRESS,
  GAME_EVT_RELEASE,
  GAME_EVT_MENU_UP,
  GAME_EVT_MENU_DOWN
};
struct GamesEvent {
  GamesEventType type;
  uint32_t nowMs;
  bool arg;
};
static constexpr size_t kGamesEventQueueCap = 8;
static GamesEvent s_evtQueue[kGamesEventQueueCap];
static size_t s_evtHead = 0;
static size_t s_evtTail = 0;
static size_t s_evtCount = 0;
static portMUX_TYPE s_evtMux = portMUX_INITIALIZER_UNLOCKED;

static void postGamesEvent(GamesEventType type, uint32_t nowMs, bool arg = false) {
  bool dropped = false;
  portENTER_CRITICAL(&s_evtMux);
  if (s_evtCount >= kGamesEventQueueCap) {
    dropped = true;
  } else {
    s_evtQueue[s_evtTail] = {type, nowMs, arg};
    s_evtTail = (s_evtTail + 1) % kGamesEventQueueCap;
    s_evtCount++;
  }
  portEXIT_CRITICAL(&s_evtMux);
  if (dropped) {
    Serial.println("[GAME] event queue full, event dropped");
  }
}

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

static int prevSelectableIndex(int cur) {
  const int total = kGameCount + 1;
  for (int step = 1; step <= total; step++) {
    int idx = (cur - step + total) % total;
    if (idx == kBackIndex || GAMES[idx].enabled)
      return idx;
  }
  return kBackIndex;
}

static void gamesCloseAllUi() {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  s_mode.store(GAME_UI_NONE, std::memory_order_release);
  rgbLedClearOverride();
  resyncTouch();
  Serial.println("[GAME] closed -> face");
}

static void gamesOpenMenuUi(uint32_t now) {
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

static void gamesLaunchDinoUi(bool fromMenu) {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  s_mode.store(GAME_UI_PLAYING, std::memory_order_release);
  powerRequestCpuFreq(240);
  dinoGameStart(fromMenu);
}

static void gamesOnExitGameUi(bool returnToMenu, uint32_t now) {
  s_holding = false;
  s_pressAt = 0;
  s_holdConfirmed = false;
  s_paused.store(false, std::memory_order_relaxed);
  if (returnToMenu) {
    s_selected = firstSelectableIndex();
    s_lastInputAt = now;
    s_mode.store(GAME_UI_MENU, std::memory_order_release);
    resyncTouch();
    Serial.println("[GAME] back to menu");
  } else {
    gamesCloseAllUi();
  }
}

static void confirmMenuSelection() {
  if (s_selected == kBackIndex) {
    gamesCloseAllUi();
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

static void gamesHandlePressUi(uint32_t nowMs) {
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

static void gamesHandleReleaseUi(uint32_t nowMs) {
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
    if (!alreadyConfirmed && held < 450UL) {
      // Match on-screen "TAP:NEXT  HOLD:OK" hint so single-sensor navigation works too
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

void gamesOpenMenu() { postGamesEvent(GAME_EVT_OPEN_MENU, millis()); }
void gamesLaunchDino(bool fromMenu) { postGamesEvent(GAME_EVT_LAUNCH_DINO, millis(), fromMenu); }
void gamesOnExitGame(bool returnToMenu) { postGamesEvent(GAME_EVT_EXIT_GAME, millis(), returnToMenu); }
void gamesCloseAll() { postGamesEvent(GAME_EVT_CLOSE_ALL, millis()); }
void gamesHandlePress(uint32_t nowMs) { postGamesEvent(GAME_EVT_PRESS, nowMs); }
void gamesHandleRelease(uint32_t nowMs) { postGamesEvent(GAME_EVT_RELEASE, nowMs); }
void gamesMenuMoveUp(uint32_t nowMs) { postGamesEvent(GAME_EVT_MENU_UP, nowMs); }
void gamesMenuMoveDown(uint32_t nowMs) { postGamesEvent(GAME_EVT_MENU_DOWN, nowMs); }

void gamesDrainPendingEvents(uint32_t /*nowMs*/) {
  for (;;) {
    GamesEvent evt;
    bool have = false;
    portENTER_CRITICAL(&s_evtMux);
    if (s_evtCount > 0) {
      evt = s_evtQueue[s_evtHead];
      s_evtHead = (s_evtHead + 1) % kGamesEventQueueCap;
      s_evtCount--;
      have = true;
    }
    portEXIT_CRITICAL(&s_evtMux);
    if (!have)
      break;
    switch (evt.type) {
    case GAME_EVT_OPEN_MENU:
      gamesOpenMenuUi(evt.nowMs);
      break;
    case GAME_EVT_LAUNCH_DINO:
      gamesLaunchDinoUi(evt.arg);
      break;
    case GAME_EVT_EXIT_GAME:
      gamesOnExitGameUi(evt.arg, evt.nowMs);
      break;
    case GAME_EVT_CLOSE_ALL:
      gamesCloseAllUi();
      break;
    case GAME_EVT_PRESS:
      gamesHandlePressUi(evt.nowMs);
      break;
    case GAME_EVT_RELEASE:
      gamesHandleReleaseUi(evt.nowMs);
      break;
    case GAME_EVT_MENU_UP:
      if (gamesGetMode() == GAME_UI_MENU) {
        s_selected = prevSelectableIndex(s_selected);
        s_lastInputAt = evt.nowMs;
        soundTouchBlip();
      }
      break;
    case GAME_EVT_MENU_DOWN:
      if (gamesGetMode() == GAME_UI_MENU) {
        s_selected = nextSelectableIndex(s_selected);
        s_lastInputAt = evt.nowMs;
        soundTouchBlip();
      }
      break;
    }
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
      gamesCloseAllUi();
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
