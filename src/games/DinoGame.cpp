#include "games/DinoGame.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/RgbLed.h"
#include <Preferences.h>
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>

// ============================================================
// OG CHROME OFFLINE DINO RUNNER (128x64, 1-bit, zero heap/frame)
// Pure pixel T-Rex — NO Kiwi face on game screen.
// Zero WiFi / network dependencies (100% offline).
// ============================================================

static constexpr int kGroundY = 54;
static constexpr int kDinoX = 16;
static constexpr int kDinoW = 20;
static constexpr int kDinoH = 21;
static constexpr int kDuckW = 26;
static constexpr int kDuckH = 14;

static constexpr float kGravity = 650.0f;             // px/s^2
static constexpr float kJumpVel = -195.0f;            // apex ~30px, generous clearance
static constexpr float kReleaseCut = -170.0f;         // gentle variable-jump cut
static constexpr float kHoldRiseGravityScale = 0.92f; // hold while rising = slightly higher
static constexpr float kFastFallGravityScale = 2.4f;  // hold while falling = fast-fall
static constexpr float kSpeedMin = 70.0f;             // px/s
static constexpr float kSpeedMax = 140.0f;            // px/s
static constexpr float kSpeedAccel = 2.0f;            // px/s per second
static constexpr float kScorePerPx = 0.18f;           // ~12 pts/sec at start speed
static constexpr uint32_t kJumpBufferMs = 120UL;      // buffer press up to 120ms before landing

static constexpr uint32_t kRestartGuardMs = 300UL;
static constexpr uint32_t kGameOverHoldExitMs = 1000UL;
static constexpr uint32_t kPlayHoldExitMs = 2500UL;
static constexpr uint32_t kGameOverAutoExitMs = 60000UL;

// ---- OG Pixel T-Rex Bitmaps (PROGMEM) ----
// 20x21 (3 bytes/row)
static const uint8_t kDinoRunA[] PROGMEM = {
    0x00, 0x3F, 0x00, 0x00, 0x7F, 0x80, 0x00, 0x77, 0x80, 0x00, 0x7F, 0x80,
    0x00, 0x7F, 0x80, 0x00, 0x78, 0x00, 0x00, 0x7F, 0x00, 0x80, 0xFE, 0x00,
    0xC1, 0xFE, 0x00, 0xE3, 0xFF, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0xFE, 0x00,
    0x7F, 0xFC, 0x00, 0x3F, 0xF8, 0x00, 0x1F, 0xF0, 0x00, 0x0F, 0xE0, 0x00,
    0x0C, 0x60, 0x00, 0x08, 0x60, 0x00, 0x0C, 0x20, 0x00, 0x00, 0x30, 0x00,
    0x00, 0x00, 0x00};

static const uint8_t kDinoRunB[] PROGMEM = {
    0x00, 0x3F, 0x00, 0x00, 0x7F, 0x80, 0x00, 0x77, 0x80, 0x00, 0x7F, 0x80,
    0x00, 0x7F, 0x80, 0x00, 0x78, 0x00, 0x00, 0x7F, 0x00, 0x80, 0xFE, 0x00,
    0xC1, 0xFE, 0x00, 0xE3, 0xFF, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0xFE, 0x00,
    0x7F, 0xFC, 0x00, 0x3F, 0xF8, 0x00, 0x1F, 0xF0, 0x00, 0x0F, 0xE0, 0x00,
    0x0E, 0x40, 0x00, 0x0E, 0x40, 0x00, 0x04, 0x60, 0x00, 0x06, 0x00, 0x00,
    0x00, 0x00, 0x00};

static const uint8_t kDinoJump[] PROGMEM = {
    0x00, 0x3F, 0x00, 0x00, 0x7F, 0x80, 0x00, 0x77, 0x80, 0x00, 0x7F, 0x80,
    0x00, 0x7F, 0x80, 0x00, 0x78, 0x00, 0x00, 0x7F, 0x00, 0x80, 0xFE, 0x00,
    0xC1, 0xFE, 0x00, 0xE3, 0xFF, 0x00, 0xFF, 0xFF, 0x00, 0xFF, 0xFE, 0x00,
    0x7F, 0xFC, 0x00, 0x3F, 0xF8, 0x00, 0x1F, 0xF0, 0x00, 0x0F, 0xE0, 0x00,
    0x0C, 0x60, 0x00, 0x0E, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00};

// 26x14 (4 bytes/row)
static const uint8_t kDinoDuckA[] PROGMEM = {
    0x00, 0x00, 0x7F, 0x00, 0x00, 0x00, 0xFF, 0x80, 0x80, 0x0F, 0xDF, 0xC0,
    0xE0, 0x7F, 0xFF, 0xC0, 0xFF, 0xFF, 0xFF, 0x80, 0xFF, 0xFF, 0xF0, 0x00,
    0x7F, 0xFF, 0xC0, 0x00, 0x3F, 0xFE, 0x00, 0x00, 0x1F, 0xF8, 0x00, 0x00,
    0x0C, 0x60, 0x00, 0x00, 0x08, 0x60, 0x00, 0x00, 0x0C, 0x20, 0x00, 0x00,
    0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static const uint8_t kDinoDuckB[] PROGMEM = {
    0x00, 0x00, 0x7F, 0x00, 0x00, 0x00, 0xFF, 0x80, 0x80, 0x0F, 0xDF, 0xC0,
    0xE0, 0x7F, 0xFF, 0xC0, 0xFF, 0xFF, 0xFF, 0x80, 0xFF, 0xFF, 0xF0, 0x00,
    0x7F, 0xFF, 0xC0, 0x00, 0x3F, 0xFE, 0x00, 0x00, 0x1F, 0xF8, 0x00, 0x00,
    0x0E, 0x40, 0x00, 0x00, 0x0E, 0x40, 0x00, 0x00, 0x04, 0x60, 0x00, 0x00,
    0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// Pterodactyl 18x12 (3 bytes/row)
static const uint8_t kBirdUp[] PROGMEM = {
    0x00, 0x80, 0x00, 0x01, 0xC0, 0x00, 0x03, 0xE0, 0x00, 0x1E, 0x78, 0x00,
    0x7F, 0xFE, 0x00, 0xFF, 0xFF, 0xC0, 0x1F, 0xF0, 0x00, 0x07, 0x80, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

static const uint8_t kBirdDown[] PROGMEM = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E, 0x00, 0x00, 0x7F, 0xE0, 0x00,
    0xFF, 0xFF, 0xC0, 0x1F, 0xF8, 0x00, 0x03, 0xE0, 0x00, 0x01, 0xC0, 0x00,
    0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// Obstacles
enum ObsKind : uint8_t {
  OBS_CACTUS_S = 0,  // 7x13 single small
  OBS_CACTUS_L,      // 9x19 single tall
  OBS_CACTUS_GROUP,  // 17x15 2-3 cluster
  OBS_BIRD_LOW,      // duck under (y = kGroundY - 22)
  OBS_BIRD_HIGH      // run under / jump (y = kGroundY - 34)
};

struct Obstacle {
  bool active;
  ObsKind kind;
  float x;
  int w;
  int h;
  int y; // top edge
};

struct Cloud {
  float x;
  int y;
};

struct DinoState {
  bool fromMenu;
  bool gameOver;
  bool newRecord;
  bool holding;
  uint32_t pressAt;
  uint32_t lastTickAt;
  uint32_t gameOverAt;
  uint32_t maxFrameGapMs;
  float dinoY; // offset above ground (>=0 = in air)
  float velY;
  bool ducking;
  float speed;
  float distPx;
  uint32_t score;
  uint32_t lastMilestone;
  uint32_t blinkUntil;
  uint32_t ledClearAt;
  uint32_t jumpBufferUntil;
  float groundOff;
  Obstacle obs[4];
  Cloud clouds[2];
};

static DinoState s_d;
static uint32_t s_hiScore = 0;
static bool s_hiLoaded = false;

static void playDinoJumpSound() {
  static const Tone t[] = {{380.0f, 55, 680.0f, SHAPE_CHIRP, 0, 0, 0.35f, 1}};
  playToneQueue(t, 1, false, 0.45f);
}

static void playDinoMilestoneSound() {
  static const Tone t[] = {
      {880.0f, 65, 880.0f, SHAPE_BELL, 0, 0, 0.38f, 1},
      {1175.0f, 95, 1175.0f, SHAPE_BELL, 0, 0, 0.40f, 1}};
  playToneQueue(t, 2, false, 0.48f);
}

static void playDinoCrashSound() {
  static const Tone t[] = {
      {220.0f, 90, 110.0f, SHAPE_WARM_VOCAL, 0, 0, 0.42f, 1},
      {120.0f, 140, 65.0f, SHAPE_WARM_VOCAL, 0, 0, 0.36f, 1}};
  playToneQueue(t, 2, false, 0.50f);
}

void dinoGameLoadHiScore() {
  if (s_hiLoaded)
    return;
  Preferences p;
  if (p.begin("myrobot", true)) {
    s_hiScore = p.getULong("dino_hi", 0);
    p.end();
  }
  s_hiLoaded = true;
}

uint32_t dinoGameGetHiScore() {
  if (!s_hiLoaded)
    dinoGameLoadHiScore();
  return s_hiScore;
}

static std::atomic<bool> s_hiSavePending{false};
static std::atomic<uint32_t> s_hiPendingScore{0};

static void saveHiScoreOnGameOver(uint32_t score) {
  if (score <= s_hiScore)
    return;
  s_hiScore = score;
  s_d.newRecord = true;
  // H49: defer NVS flash write off the UI/game-over frame path
  s_hiPendingScore.store(score, std::memory_order_relaxed);
  s_hiSavePending.store(true, std::memory_order_release);
}

void dinoGameFlushHiScoreIfPending() {
  if (!s_hiSavePending.exchange(false, std::memory_order_acq_rel))
    return;
  uint32_t score = s_hiPendingScore.load(std::memory_order_relaxed);
  Preferences p;
  if (p.begin("myrobot", false)) {
    p.putULong("dino_hi", score);
    p.end();
  }
}

static void resetRun(bool fromMenu) {
  uint32_t now = millis();
  memset(&s_d, 0, sizeof(s_d));
  s_d.fromMenu = fromMenu;
  s_d.lastTickAt = now;
  s_d.speed = kSpeedMin;
  s_d.clouds[0] = {42.0f, 12};
  s_d.clouds[1] = {104.0f, 20};
  // Seed first obstacle comfortably ahead
  s_d.obs[0] = {true, OBS_CACTUS_S, 145.0f, 7, 13, kGroundY - 13};
  Serial.println("[GAME] dino start");
}

struct DinoInputEvent {
  bool isPress;
  uint32_t atMs;
};
static constexpr size_t kDinoInputCap = 8;
static std::atomic<bool> s_dinoPendingStart{false};
static std::atomic<bool> s_dinoPendingStartFromMenu{false};
static DinoInputEvent s_dinoInputBuf[kDinoInputCap];
static size_t s_dinoInputHead = 0;
static size_t s_dinoInputTail = 0;
static portMUX_TYPE s_dinoInputMux = portMUX_INITIALIZER_UNLOCKED;

static void pushDinoInput(bool isPress, uint32_t nowMs) {
  portENTER_CRITICAL(&s_dinoInputMux);
  size_t next = (s_dinoInputHead + 1U) % kDinoInputCap;
  if (next != s_dinoInputTail) {
    s_dinoInputBuf[s_dinoInputHead] = {isPress, nowMs};
    s_dinoInputHead = next;
  }
  portEXIT_CRITICAL(&s_dinoInputMux);
}

void dinoGameStart(bool fromMenu) {
  dinoGameLoadHiScore();
  portENTER_CRITICAL(&s_dinoInputMux);
  s_dinoInputTail = s_dinoInputHead;
  portEXIT_CRITICAL(&s_dinoInputMux);
  s_dinoPendingStartFromMenu.store(fromMenu, std::memory_order_relaxed);
  s_dinoPendingStart.store(true, std::memory_order_release);
}

void dinoGameHandlePress(uint32_t nowMs) {
  pushDinoInput(true, nowMs);
}

void dinoGameHandleRelease(uint32_t nowMs) {
  pushDinoInput(false, nowMs);
}

static void applyDinoPress(uint32_t nowMs) {
  s_d.holding = true;
  s_d.pressAt = nowMs;

  if (s_d.gameOver) {
    if ((uint32_t)(nowMs - s_d.gameOverAt) >= kRestartGuardMs) {
      // H51: preserve active finger hold state across restart so hold-exit works immediately
      const bool wasHolding = s_d.holding;
      const uint32_t savedPressAt = s_d.pressAt;
      resetRun(s_d.fromMenu);
      s_d.holding = wasHolding;
      s_d.pressAt = savedPressAt;
    }
    return;
  }

  // Instant jump on raw press (no 430ms tap window delay)
  if (s_d.dinoY <= 0.5f) {
    s_d.velY = kJumpVel;
    s_d.ducking = false;
    s_d.jumpBufferUntil = 0;
    playDinoJumpSound();
    rgbLedSetOverride(0, 200, 90);
    s_d.ledClearAt = nowMs + 120UL;
  } else {
    // Buffer air press for up to 120ms so landing immediately triggers next jump
    s_d.jumpBufferUntil = nowMs + kJumpBufferMs;
  }
}

static void applyDinoRelease(uint32_t nowMs) {
  (void)nowMs;
  s_d.holding = false;
  s_d.ducking = false;
  // Gentle variable jump cut
  if (!s_d.gameOver && s_d.velY < kReleaseCut) {
    s_d.velY = kReleaseCut;
  }
}

static void spawnObstacle(float startX) {
  int freeIdx = -1;
  for (int i = 0; i < 4; i++) {
    if (!s_d.obs[i].active) {
      freeIdx = i;
      break;
    }
  }
  if (freeIdx < 0)
    return;

  ObsKind kind = OBS_CACTUS_S;
  uint32_t r = random(0, 100);
  if (s_d.score >= 300 && r < 24) {
    kind = (random(0, 2) == 0) ? OBS_BIRD_LOW : OBS_BIRD_HIGH;
  } else if (r < 55) {
    kind = OBS_CACTUS_S;
  } else if (r < 82) {
    kind = OBS_CACTUS_L;
  } else {
    kind = OBS_CACTUS_GROUP;
  }

  Obstacle &o = s_d.obs[freeIdx];
  o.active = true;
  o.kind = kind;
  o.x = startX;
  switch (kind) {
  case OBS_CACTUS_S:
    o.w = 7;
    o.h = 13;
    o.y = kGroundY - 13;
    break;
  case OBS_CACTUS_L:
    o.w = 9;
    o.h = 19;
    o.y = kGroundY - 19;
    break;
  case OBS_CACTUS_GROUP:
    o.w = 17;
    o.h = 15;
    o.y = kGroundY - 15;
    break;
  case OBS_BIRD_LOW:
    o.w = 18;
    o.h = 10;
    o.y = kGroundY - 22;
    break;
  case OBS_BIRD_HIGH:
    o.w = 18;
    o.h = 10;
    o.y = kGroundY - 34;
    break;
  }
}

void dinoGameTick(uint32_t nowMs) {
  if (s_dinoPendingStart.exchange(false, std::memory_order_acq_rel)) {
    resetRun(s_dinoPendingStartFromMenu.load(std::memory_order_relaxed));
  }
  DinoInputEvent evts[kDinoInputCap];
  size_t evtCount = 0;
  portENTER_CRITICAL(&s_dinoInputMux);
  while (s_dinoInputTail != s_dinoInputHead && evtCount < kDinoInputCap) {
    evts[evtCount++] = s_dinoInputBuf[s_dinoInputTail];
    s_dinoInputTail = (s_dinoInputTail + 1U) % kDinoInputCap;
  }
  portEXIT_CRITICAL(&s_dinoInputMux);
  for (size_t i = 0; i < evtCount; i++) {
    if (evts[i].isPress) {
      applyDinoPress(evts[i].atMs);
    } else {
      applyDinoRelease(evts[i].atMs);
    }
  }
  uint32_t gap = (s_d.lastTickAt == 0) ? 33UL : (uint32_t)(nowMs - s_d.lastTickAt);
  s_d.lastTickAt = nowMs;
  if (gap > s_d.maxFrameGapMs)
    s_d.maxFrameGapMs = gap;

  float dt = (float)gap * 0.001f;
  if (dt > 0.06f)
    dt = 0.06f;
  if (dt < 0.001f)
    dt = 0.001f;

  if (s_d.ledClearAt != 0 && (int32_t)(nowMs - s_d.ledClearAt) >= 0) {
    s_d.ledClearAt = 0;
    rgbLedClearOverride();
  }

  // Exit holds & idle auto-exit
  if (s_d.gameOver) {
    if (s_d.holding && (uint32_t)(nowMs - s_d.pressAt) >= kGameOverHoldExitMs) {
      Serial.printf("[GAME] dino exit max_gap=%lums\n",
                    (unsigned long)s_d.maxFrameGapMs);
      gamesOnExitGame(s_d.fromMenu);
      return;
    }
    if (!s_d.holding &&
        (uint32_t)(nowMs - s_d.gameOverAt) >= kGameOverAutoExitMs) {
      Serial.printf("[GAME] dino exit (timeout) max_gap=%lums\n",
                    (unsigned long)s_d.maxFrameGapMs);
      gamesOnExitGame(s_d.fromMenu);
      return;
    }
    return;
  }

  // Do NOT exit on hold during active gameplay — hold controls higher jump / fast-fall.
  // Exit cleanly by holding 1s on the Game Over screen (or auto-exit after 60s idle).

  // Speed & distance
  if (s_d.speed < kSpeedMax) {
    s_d.speed += kSpeedAccel * dt;
    if (s_d.speed > kSpeedMax)
      s_d.speed = kSpeedMax;
  }
  s_d.distPx += s_d.speed * dt;
  s_d.score = (uint32_t)(s_d.distPx * kScorePerPx);

  // Milestone beep + blink every 100 points
  if (s_d.score >= s_d.lastMilestone + 100UL) {
    s_d.lastMilestone = (s_d.score / 100UL) * 100UL;
    s_d.blinkUntil = nowMs + 650UL;
    playDinoMilestoneSound();
    rgbLedSetOverride(40, 140, 255);
    s_d.ledClearAt = nowMs + 220UL;
  }

  // Ground dash scroll & slow drifting clouds
  s_d.groundOff += s_d.speed * dt;
  if (s_d.groundOff >= 16.0f)
    s_d.groundOff -= 16.0f;
  for (int i = 0; i < 2; i++) {
    s_d.clouds[i].x -= s_d.speed * 0.14f * dt;
    if (s_d.clouds[i].x < -20.0f) {
      s_d.clouds[i].x = 132.0f + (float)random(0, 28);
      s_d.clouds[i].y = 10 + (int)random(0, 14);
    }
  }

  // Physics: hold while rising slightly lowers gravity; hold while falling fast-falls
  float g = kGravity;
  if (s_d.holding && s_d.dinoY > 0.5f) {
    g = (s_d.velY < 0.0f) ? (kGravity * kHoldRiseGravityScale)
                          : (kGravity * kFastFallGravityScale);
  }
  s_d.velY += g * dt;
  s_d.dinoY -= s_d.velY * dt;
  if (s_d.dinoY <= 0.0f) {
    s_d.dinoY = 0.0f;
    if (s_d.jumpBufferUntil != 0 && (int32_t)(nowMs - s_d.jumpBufferUntil) <= 0) {
      s_d.jumpBufferUntil = 0;
      s_d.velY = kJumpVel;
      s_d.ducking = false;
      playDinoJumpSound();
      rgbLedSetOverride(0, 200, 90);
      s_d.ledClearAt = nowMs + 120UL;
    } else {
      s_d.jumpBufferUntil = 0;
      s_d.velY = 0.0f;
      s_d.ducking = s_d.holding;
    }
  } else {
    s_d.ducking = false;
  }

  // Obstacles move & spawn with speed-scaled jumpable minimum gap
  float rightmost = 0.0f;
  for (int i = 0; i < 4; i++) {
    if (!s_d.obs[i].active)
      continue;
    s_d.obs[i].x -= s_d.speed * dt;
    if (s_d.obs[i].x + s_d.obs[i].w < 0.0f) {
      s_d.obs[i].active = false;
    } else if (s_d.obs[i].x + s_d.obs[i].w > rightmost) {
      rightmost = s_d.obs[i].x + s_d.obs[i].w;
    }
  }
  float minGap = 52.0f + s_d.speed * 0.45f;
  if (rightmost <= 128.0f - minGap) {
    spawnObstacle(132.0f + (float)random(0, 44));
  }

  // Forgiving Chrome-style hitbox collision check (smaller than sprites)
  int dw = s_d.ducking ? kDuckW : kDinoW;
  int dh = s_d.ducking ? kDuckH : kDinoH;
  int dx0 = kDinoX + 5;
  int dx1 = kDinoX + dw - 6;
  int dy1 = kGroundY - (int)s_d.dinoY - 3;
  int dy0 = dy1 - dh + 5;

  for (int i = 0; i < 4; i++) {
    const Obstacle &o = s_d.obs[i];
    if (!o.active)
      continue;
    int ox0 = (int)o.x + 3;
    int ox1 = (int)o.x + o.w - 3;
    int oy0 = o.y + 3;
    int oy1 = o.y + o.h - 2;
    if (dx0 < ox1 && dx1 > ox0 && dy0 < oy1 && dy1 > oy0) {
      s_d.gameOver = true;
      s_d.gameOverAt = nowMs;
      s_d.ducking = false;
      saveHiScoreOnGameOver(s_d.score);
      playDinoCrashSound();
      rgbLedSetOverride(255, 25, 15);
      s_d.ledClearAt = nowMs + 280UL;
      Serial.printf("[GAME] dino over score=%lu hi=%lu max_gap=%lums\n",
                    (unsigned long)s_d.score, (unsigned long)s_hiScore,
                    (unsigned long)s_d.maxFrameGapMs);
      break;
    }
  }
}

static void drawCactus(Adafruit_SSD1306 &d, int x, int y, ObsKind kind,
                       uint16_t fg) {
  if (kind == OBS_CACTUS_S) {
    d.fillRect(x + 2, y, 3, 13, fg);
    d.fillRect(x, y + 4, 2, 4, fg);
    d.fillRect(x + 5, y + 5, 2, 4, fg);
  } else if (kind == OBS_CACTUS_L) {
    d.fillRect(x + 3, y, 3, 19, fg);
    d.fillRect(x, y + 5, 2, 6, fg);
    d.fillRect(x + 2, y + 9, 1, 2, fg);
    d.fillRect(x + 7, y + 4, 2, 7, fg);
    d.fillRect(x + 6, y + 9, 1, 2, fg);
  } else {
    // Cluster of 2 cacti
    d.fillRect(x + 2, y + 2, 3, 13, fg);
    d.fillRect(x, y + 6, 2, 4, fg);
    d.fillRect(x + 11, y, 3, 15, fg);
    d.fillRect(x + 8, y + 5, 2, 5, fg);
    d.fillRect(x + 14, y + 4, 2, 5, fg);
  }
}

void dinoGameRender(Adafruit_SSD1306 &d, uint32_t nowMs) {
  // Day/night invert every 500 points (Chrome OG style)
  bool isNight = ((s_d.score / 500UL) & 1UL) != 0;
  uint16_t bg = isNight ? SSD1306_WHITE : SSD1306_BLACK;
  uint16_t fg = isNight ? SSD1306_BLACK : SSD1306_WHITE;

  d.fillScreen(bg);

  // Clouds (day) or crescent moon + stars (night)
  if (!isNight) {
    for (int i = 0; i < 2; i++) {
      int cx = (int)s_d.clouds[i].x;
      int cy = s_d.clouds[i].y;
      d.drawFastHLine(cx, cy + 3, 14, fg);
      d.drawFastHLine(cx + 3, cy + 1, 8, fg);
      d.drawPixel(cx + 5, cy, fg);
    }
  } else {
    d.fillCircle(18, 12, 5, fg);
    d.fillCircle(20, 11, 4, bg);
    d.drawPixel(40, 11, fg);
    d.drawPixel(64, 16, fg);
    d.drawPixel(92, 14, fg);
    d.drawPixel(112, 19, fg);
  }

  // Ground line + scrolling dashes
  d.drawFastHLine(0, kGroundY, 128, fg);
  int dashStart = -(int)s_d.groundOff;
  for (int x = dashStart; x < 128; x += 16) {
    d.drawFastHLine(x, kGroundY + 2, 4, fg);
    d.drawFastHLine(x + 9, kGroundY + 4, 2, fg);
  }

  // Obstacles
  bool flapUp = ((nowMs / 160UL) & 1UL) == 0;
  for (int i = 0; i < 4; i++) {
    const Obstacle &o = s_d.obs[i];
    if (!o.active)
      continue;
    if (o.kind == OBS_BIRD_LOW || o.kind == OBS_BIRD_HIGH) {
      d.drawBitmap((int)o.x, o.y, flapUp ? kBirdUp : kBirdDown, 18, 12, fg);
    } else {
      drawCactus(d, (int)o.x, o.y, o.kind, fg);
    }
  }

  // Dino sprite
  int dy = kGroundY - (int)s_d.dinoY;
  if (s_d.ducking && !s_d.gameOver) {
    const uint8_t *bmp = (((nowMs / 120UL) & 1UL) == 0) ? kDinoDuckA : kDinoDuckB;
    d.drawBitmap(kDinoX, dy - kDuckH, bmp, kDuckW, kDuckH, fg);
  } else {
    const uint8_t *bmp = kDinoJump;
    if (s_d.dinoY <= 0.5f && !s_d.gameOver) {
      bmp = (((nowMs / 120UL) & 1UL) == 0) ? kDinoRunA : kDinoRunB;
    }
    d.drawBitmap(kDinoX, dy - kDinoH, bmp, kDinoW, kDinoH, fg);
  }

  // Score top-right: HI 00420  00137 (blinks on 100-pt milestone)
  char scoreBuf[24];
  bool hideScore =
      (s_d.blinkUntil != 0 && (int32_t)(nowMs - s_d.blinkUntil) < 0 &&
       ((nowMs / 120UL) & 1UL) != 0);
  d.setTextSize(1);
  d.setTextWrap(false);
  d.setTextColor(fg);
  if (s_hiScore > 0) {
    snprintf(scoreBuf, sizeof(scoreBuf), "HI %05lu", (unsigned long)s_hiScore);
    d.setCursor(44, 2);
    d.print(scoreBuf);
  }
  if (!hideScore) {
    snprintf(scoreBuf, sizeof(scoreBuf), "%05lu", (unsigned long)s_d.score);
    d.setCursor(96, 2);
    d.print(scoreBuf);
  }
  if (s_d.newRecord && s_d.gameOver) {
    d.setCursor(2, 2);
    d.print(F("NEW"));
  }

  // Game Over overlay
  if (s_d.gameOver) {
    d.fillRoundRect(14, 15, 100, 34, 3, bg);
    d.drawRoundRect(14, 15, 100, 34, 3, fg);
    d.setCursor(37, 19);
    d.print(F("GAME OVER"));
    d.setCursor(22, 29);
    d.print(F("TAP TO RESTART"));
    d.setCursor(28, 39);
    d.print(F("HOLD TO EXIT"));
  }
}
