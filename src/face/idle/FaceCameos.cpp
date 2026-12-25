#include "face/idle/FaceCameos.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "commands/actions/ReminderService.h"
#include "config/NetworkConfig.h"
#include "games/GamesMenu.h"
#include "face/core/FaceMath.h"
#include "face/render/FaceSkins.h"
#include "face/emotions/MoodState.h"
#include "face/core/Noise1D.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/touch/TouchController.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

void drawSingingMicSprite(int x, int y, bool mirrorRightHand) {
  auto mx = [&](int dx) -> int { return mirrorRightHand ? (x + 30 - dx) : (x + dx); };
  auto mr = [&](int dx, int dy, int rw, int rh, int rr, uint16_t c) {
    int rx = mirrorRightHand ? (x + 30 - dx - rw + 1) : (x + dx);
    display.fillRoundRect(rx, y + dy, rw, rh, rr, c);
  };
  auto drawSeg = [&](int x0, int y0, int x1, int y1, int thick, uint16_t c) {
    int ax0 = mx(x0), ax1 = mx(x1);
    for (int i = -thick; i <= thick; i++) {
      display.drawLine(ax0 + i, y + y0, ax1 + i, y + y1, c);
    }
  };

  // 1. Thick angled mic handle extending down to bottom edge
  drawSeg(18, 13, 5, 34, 3, SSD1306_WHITE);
  display.drawLine(mx(15), y + 13, mx(2), y + 34, SSD1306_WHITE);

  // 2. Big round stage mic head (centered at lips area: hx = mx(22), hy = y+9)
  int hx = mx(22);
  int hy = y + 9;
  int dir = mirrorRightHand ? -1 : 1;
  display.fillCircle(hx, hy, 8, SSD1306_BLACK);
  display.fillCircle(hx, hy, 7, SSD1306_WHITE);
  // Grille mesh stipple in upper dome
  display.drawPixel(hx - 3 * dir, hy - 3, SSD1306_BLACK);
  display.drawPixel(hx, hy - 4, SSD1306_BLACK);
  display.drawPixel(hx + 3 * dir, hy - 2, SSD1306_BLACK);
  display.drawPixel(hx - 1 * dir, hy - 1, SSD1306_BLACK);
  display.drawPixel(hx + 2 * dir, hy, SSD1306_BLACK);
  // Angled collar ring separating grille dome from base cup
  display.drawLine(hx - 5 * dir, hy + 1, hx + 1 * dir, hy + 7, SSD1306_BLACK);
  display.drawLine(hx - 4 * dir, hy, hx + 2 * dir, hy + 6, SSD1306_BLACK);
  display.drawLine(hx - 6 * dir, hy + 2, hx, hy + 8, SSD1306_WHITE);

  // 3. Cute big hand + 4 curled fingers gripping the handle (front layer)
  mr(3, 13, 18, 22, 4, SSD1306_BLACK);

  // Palm & wrist base going down-edge
  drawSeg(11, 21, 1, 36, 4, SSD1306_WHITE);

  // 4 stacked rounded fingers wrapping across the handle
  for (int f = 0; f < 4; f++) {
    int fw = 11 - (f == 3 ? 2 : 0);
    int fx = 6 + f;
    int fy = 13 + f * 4;
    mr(fx, fy, fw, 3, 1, SSD1306_WHITE);
    int gx = mirrorRightHand ? (x + 30 - fx - fw + 2) : (x + fx + 1);
    display.drawFastHLine(gx, y + fy + 3, fw - 2, SSD1306_BLACK);
  }

  // Thumb curving around inner-upper side of grip
  mr(17, 19, 4, 7, 1, SSD1306_WHITE);
  display.drawFastVLine(mx(16), y + 20, 5, SSD1306_BLACK);
}

// Cute 14x11 ceramic chai/coffee mug with D-handle, tea rim & rising wavy steam
static void drawChaiCupSprite(int cx, int cy, float sipAmt, int eyeClearBotY,
                              uint32_t now) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  display.fillRoundRect(cx - 1, cy - 1, 16, 13, 2, SSD1306_BLACK);
  display.fillRoundRect(cx, cy, 10, 10, 2, SSD1306_WHITE);
  display.drawFastHLine(cx, cy, 10, SSD1306_WHITE);
  display.drawFastHLine(cx + 2, cy + 2, 6, SSD1306_BLACK);
  display.drawFastVLine(cx + 2, cy + 4, 3, SSD1306_BLACK);
  if (sipAmt < 0.35f && cy + 10 < SCREEN_HEIGHT) {
    display.drawFastHLine(cx - 1, cy + 10, 12, SSD1306_WHITE);
  }
  display.drawRoundRect(cx + 9, cy + 2, 4, 6, 1, SSD1306_WHITE);
  display.drawFastVLine(cx + 10, cy + 3, 4, SSD1306_BLACK);
  display.drawFastVLine(cx + 11, cy + 3, 4, SSD1306_BLACK);

  if (sipAmt < 0.65f) {
    uint32_t ph = now / 170UL;
    for (int w = 0; w < 2; w++) {
      int sx = cx + 2 + w * 4;
      for (int k = 0; k < 3; k++) {
        int sy = cy - 2 - k * 2;
        if (sy > eyeClearBotY && sy >= 1) {
          int sway = (((k + (int)ph + w) & 1) != 0) ? 1 : 0;
          display.drawPixel(sx + sway, sy, SSD1306_WHITE);
        }
      }
    }
  }
}

// Crisp chocolate-chip cookie with progressive 3-bite notches, shrink-out & falling crumbs
static void drawCookieSprite(int cx, int cy, uint8_t bitesTaken, uint32_t tMs,
                             uint32_t durMs) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  uint32_t b1 = (uint32_t)(0.20f * durMs);
  uint32_t b2 = (uint32_t)(0.44f * durMs);
  uint32_t b3 = (uint32_t)(0.67f * durMs);

  int rad = 6;
  if (bitesTaken >= 3) {
    uint32_t shrinkElapsed = (tMs > b3) ? (tMs - b3) : 0;
    if (shrinkElapsed >= 240UL) {
      rad = 0;
    } else {
      rad = 6 - (int)((shrinkElapsed * 6UL) / 240UL);
    }
  }
  if (rad >= 2) {
    display.fillCircle(cx, cy, rad + 1, SSD1306_BLACK);
    display.fillCircle(cx, cy, rad, SSD1306_WHITE);
    if (rad >= 5) {
      display.drawPixel(cx - 2, cy - 2, SSD1306_BLACK);
      display.drawPixel(cx + 2, cy - 1, SSD1306_BLACK);
      display.drawPixel(cx - 1, cy + 2, SSD1306_BLACK);
      display.drawPixel(cx + 2, cy + 3, SSD1306_BLACK);
    }
    if (bitesTaken >= 1 && rad >= 4) {
      display.fillCircle(cx - 4, cy - 3, 3, SSD1306_BLACK);
    }
    if (bitesTaken >= 2 && rad >= 5) {
      display.fillCircle(cx - 3, cy + 2, 4, SSD1306_BLACK);
      display.fillCircle(cx + 1, cy - 4, 3, SSD1306_BLACK);
    }
  }
  auto drawCrumbs = [&](uint32_t biteT) {
    if (tMs < biteT || tMs > biteT + 700UL)
      return;
    int fall = (int)((tMs - biteT) / 80UL);
    int y1 = cy + 2 + fall;
    int y2 = cy + 4 + (fall * 3) / 4;
    if (y1 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx - 4, y1, SSD1306_WHITE);
    if (y2 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx + 1, y2, SSD1306_WHITE);
  };
  drawCrumbs(b1);
  drawCrumbs(b2);
  drawCrumbs(b3);
}

// Plush 1-bit OLED Santa hat (curved slouchy cone + fold crease + scalloped fur brim + swaying pompom + side snow)
static void drawSantaHatSprite(int eyeLeftOuter, int eyeRightOuter, int eyeTop,
                               int slideY, uint32_t now) {
  int bandX0 = maxI(2, eyeLeftOuter + 6);
  int bandX1 = minI(SCREEN_WIDTH - 10, eyeRightOuter - 6);
  int bandW = bandX1 - bandX0;
  if (bandW < 28)
    return;
  int bandH = 7;
  int bandY = eyeTop - 5 - slideY;
  if (bandY + bandH <= 0)
    return;

  // 1. Curved slouchy hat crown & drooping right tail (drawn behind fur brim)
  int crownH = minI(14, maxI(8, bandY + 1));
  int coneLeft = bandX0 + 4;
  int coneRight = bandX1 - 6;
  int peakX = bandX0 + (bandW * 58) / 100;
  int peakY = maxI(0, bandY - crownH + 1);
  int droopX = minI(SCREEN_WIDTH - 5, bandX1 + 3);
  int droopY = maxI(2, bandY - 2);

  // Fill smooth curved dome rows from base up to peak
  for (int row = 0; row < crownH; row++) {
    int y = bandY - row;
    if (y < 0 || y >= SCREEN_HEIGHT)
      continue;
    float frac = (float)row / (float)maxI(1, crownH - 1); // 0=brim, 1=peak
    float easeL = powf(frac, 1.35f);
    float easeR = powf(frac, 1.15f);
    int xL = coneLeft + iround(easeL * (float)(peakX - coneLeft));
    int xR = coneRight - iround(easeR * (float)(coneRight - peakX));
    // Soft right-side overhang near the top curve
    if (frac > 0.55f) {
      int flare = iround((frac - 0.55f) * 14.0f);
      xR = minI(droopX - 1, xR + flare);
    }
    if (xR >= xL) {
      display.drawFastHLine(xL, y, xR - xL + 1, SSD1306_WHITE);
    }
  }

  // Soft drooping tip connecting peak down to pompom on the right
  int tipBaseX = coneRight - 5;
  int tipBaseY = maxI(1, bandY - (crownH / 2) - 1);
  display.fillTriangle(peakX, peakY, tipBaseX, tipBaseY, droopX, droopY, SSD1306_WHITE);
  display.fillTriangle(peakX, peakY, minI(SCREEN_WIDTH - 4, peakX + 9), maxI(0, peakY + 2), droopX, droopY, SSD1306_WHITE);
  display.drawLine(peakX - 1, peakY, droopX, droopY - 1, SSD1306_WHITE);

  // Crisp 1px black fold crease inside the cap for 3D slouch depth
  int foldX0 = maxI(coneLeft + 6, peakX - 6);
  int foldY0 = maxI(1, bandY - crownH + 5);
  int foldX1 = minI(coneRight - 4, peakX + 7);
  int foldY1 = maxI(2, bandY - 2);
  if (foldY0 >= 0 && foldY1 < SCREEN_HEIGHT && foldX1 > foldX0) {
    display.drawLine(foldX0, foldY0, foldX1, foldY1, SSD1306_BLACK);
  }
  // Subtle black outer contour on right overhang so tip pops off the fur band
  display.drawLine(tipBaseX, tipBaseY + 2, droopX - 1, droopY + 1, SSD1306_BLACK);

  // 2. Fluffy swaying pompom at the tip
  int swayY = (slideY <= 2) ? iround(swing(now, 850.0f) * 0.9f) : 0;
  int pomX = minI(SCREEN_WIDTH - 5, droopX + 2);
  int pomY = maxI(4, minI(SCREEN_HEIGHT - 5, droopY + 2 + swayY));
  display.fillCircle(pomX, pomY, 4, SSD1306_WHITE);
  display.drawCircle(pomX, pomY, 4, SSD1306_BLACK);
  // Plush inner fluff texture dots
  display.drawPixel(pomX - 1, pomY - 1, SSD1306_BLACK);
  display.drawPixel(pomX + 2, pomY + 1, SSD1306_BLACK);

  // 3. Plush scalloped white fur brim (drawn over cone base & top edge of eyes)
  display.fillRoundRect(bandX0, bandY, bandW, bandH, 3, SSD1306_WHITE);
  // Scalloped cloud puffs along the top rim for a soft fluffy look
  for (int px = bandX0 + 5; px <= bandX1 - 5; px += 9) {
    if (bandY - 1 >= 0 && bandY - 1 < SCREEN_HEIGHT) {
      display.fillCircle(px, bandY + 1, 2, SSD1306_WHITE);
    }
  }
  // Crisp black separator line along the bottom so brim never merges into flat-top eyes
  if (bandY + bandH - 1 >= 0 && bandY + bandH - 1 < SCREEN_HEIGHT && bandW > 4) {
    display.drawFastHLine(bandX0 + 2, bandY + bandH - 1, bandW - 4, SSD1306_BLACK);
  }
  // Light alternating fur stipple dots inside the brim
  int stipIdx = 0;
  for (int sx = bandX0 + 5; sx < bandX1 - 4; sx += 7) {
    int sy = bandY + ((stipIdx & 1) ? 4 : 2);
    if (sy >= 0 && sy < SCREEN_HEIGHT)
      display.drawPixel(sx, sy, SSD1306_BLACK);
    stipIdx++;
  }

  // 4. Cozy drifting side snowflakes (clear of eyes & hat center)
  if (slideY <= 4) {
    static const uint8_t kSnowX[6] = {4, 9, 13, 114, 119, 123};
    for (int i = 0; i < 6; i++) {
      int sx = kSnowX[i];
      int sy = (int)(((now / 170UL) + (uint32_t)(i * 11)) % 54UL) + 5;
      if (i == 0 || i == 4) {
        // Tiny twinkling '+' snowflake
        bool big = (((now / 420UL) + (uint32_t)i) & 1UL) == 0;
        display.drawPixel(sx, sy, SSD1306_WHITE);
        if (big && sx > 1 && sx < SCREEN_WIDTH - 2 && sy > 1 && sy < SCREEN_HEIGHT - 2) {
          display.drawPixel(sx - 1, sy, SSD1306_WHITE);
          display.drawPixel(sx + 1, sy, SSD1306_WHITE);
          display.drawPixel(sx, sy - 1, SSD1306_WHITE);
          display.drawPixel(sx, sy + 1, SSD1306_WHITE);
        }
      } else {
        display.drawPixel(sx, sy, SSD1306_WHITE);
      }
    }
  }
}

// ============================================================
// FESTIVAL PROP SPRITES (1-bit OLED, deterministic, no heap)
// ============================================================
static void drawDiyaProp(int x, int y, uint32_t now, uint32_t phase) {
  y = minI(SCREEN_HEIGHT - 4, maxI(10, y));
  x = minI(SCREEN_WIDTH - 7, maxI(6, x));
  // Bowl arc
  display.fillRoundRect(x - 5, y, 10, 4, 2, SSD1306_WHITE);
  display.drawFastHLine(x - 4, y, 8, SSD1306_BLACK);
  display.drawFastHLine(x - 3, y + 1, 6, SSD1306_WHITE);
  // Flickering flame
  int sway = (int)(((now / 150UL + phase) % 3UL)) - 1;
  display.fillTriangle(x - 1, y, x + 1, y, x + sway, maxI(0, y - 4), SSD1306_WHITE);
  display.drawPixel(x, maxI(0, y - 1), SSD1306_BLACK);
}

static void drawRangProp(int eyeLeftOuter, int eyeRightOuter, int eyeTop,
                         int eyeBotR, uint32_t seed, uint32_t now) {
  uint32_t pat = seed & 1U;
  int pulse = (((now / 450UL) + seed) & 1U) ? 1 : 0;
  // Cheek colour splashes (white dots with black centers)
  int lx = maxI(4, eyeLeftOuter - 5);
  int rx = minI(SCREEN_WIDTH - 5, eyeRightOuter + 5);
  int cy = minI(SCREEN_HEIGHT - 8, eyeBotR - 2);
  display.fillCircle(lx, cy, 3, SSD1306_WHITE);
  display.drawPixel(lx, cy, SSD1306_BLACK);
  display.fillCircle(rx, cy, 3, SSD1306_WHITE);
  display.drawPixel(rx, cy, SSD1306_BLACK);
  // Above eye corner clusters
  int ty = maxI(4, eyeTop - 4);
  display.fillCircle(lx + 6, ty + pat, 2, SSD1306_WHITE);
  display.drawPixel(lx + 6, ty + pat, SSD1306_BLACK);
  display.fillCircle(rx - 6, ty + (1 - pat), 2, SSD1306_WHITE);
  display.drawPixel(rx - 6, ty + (1 - pat), SSD1306_BLACK);
  // Side falling colour specks
  for (int i = 0; i < 4; i++) {
    int sx = (i < 2) ? (3 + i * 5) : (SCREEN_WIDTH - 4 - (i - 2) * 5);
    int sy = (int)(((now / 180UL) + i * 13 + seed * 3) % 52UL) + 4;
    display.drawPixel(sx, sy + pulse, SSD1306_WHITE);
  }
}

static void drawCakeProp(int mx, int y, uint32_t now) {
  int by = minI(SCREEN_HEIGHT - 12, maxI(44, y));
  // Cake base + frosting band
  display.fillRoundRect(mx - 10, by + 2, 20, 9, 2, SSD1306_WHITE);
  display.drawFastHLine(mx - 9, by + 6, 18, SSD1306_BLACK);
  for (int fx = mx - 8; fx <= mx + 6; fx += 4)
    display.drawPixel(fx, by + 7, SSD1306_BLACK);
  // 3 flickering candles
  for (int c = -1; c <= 1; c++) {
    int cx = mx + c * 5;
    display.drawFastVLine(cx, by - 2, 4, SSD1306_WHITE);
    int fl = (((now / 140UL) + (uint32_t)(c + 2)) % 2UL) ? 1 : 0;
    display.drawPixel(cx, by - 4 - fl, SSD1306_WHITE);
    display.drawPixel(cx + (fl ? 1 : 0), by - 3, SSD1306_WHITE);
  }
}

static void drawFireworksProp(uint32_t now, uint32_t seed) {
  static const uint8_t kBx[3] = {12, 114, 64};
  static const uint8_t kBy[3] = {10, 12, 5};
  for (int i = 0; i < 3; i++) {
    uint32_t ph = ((now / 140UL) + i * 3 + seed) % 6UL;
    if (ph > 4)
      continue;
    int r = 1 + (int)ph;
    int cx = kBx[i];
    int cy = kBy[i];
    display.drawPixel(cx, maxI(0, cy - r), SSD1306_WHITE);
    display.drawPixel(cx, minI(SCREEN_HEIGHT - 1, cy + r), SSD1306_WHITE);
    display.drawPixel(maxI(0, cx - r), cy, SSD1306_WHITE);
    display.drawPixel(minI(SCREEN_WIDTH - 1, cx + r), cy, SSD1306_WHITE);
    if (r >= 3) {
      int d = r - 1;
      display.drawPixel(maxI(0, cx - d), maxI(0, cy - d), SSD1306_WHITE);
      display.drawPixel(minI(SCREEN_WIDTH - 1, cx + d), maxI(0, cy - d), SSD1306_WHITE);
      display.drawPixel(maxI(0, cx - d), minI(SCREEN_HEIGHT - 1, cy + d), SSD1306_WHITE);
      display.drawPixel(minI(SCREEN_WIDTH - 1, cx + d), minI(SCREEN_HEIGHT - 1, cy + d), SSD1306_WHITE);
    }
  }
}

static void drawKiteProp(uint32_t now, uint32_t seed) {
  bool onLeft = (seed & 1U) != 0;
  int sway = iround(swing(now, 800.0f) * 1.5f);
  int kx = onLeft ? (14 + sway) : (SCREEN_WIDTH - 15 + sway);
  int ky = 10;
  // Diamond kite
  display.fillTriangle(kx, ky - 5, kx - 5, ky, kx + 5, ky, SSD1306_WHITE);
  display.fillTriangle(kx, ky + 5, kx - 5, ky, kx + 5, ky, SSD1306_WHITE);
  display.drawFastVLine(kx, ky - 4, 9, SSD1306_BLACK);
  display.drawFastHLine(kx - 4, ky, 9, SSD1306_BLACK);
  // String toward face edge + 2 tail bows
  int tx = onLeft ? (kx + 10) : (kx - 10);
  display.drawLine(kx, ky + 5, tx, ky + 20, SSD1306_WHITE);
  display.drawFastHLine(kx - 2, ky + 10, 5, SSD1306_WHITE);
  display.drawFastHLine(kx - 2, ky + 15, 5, SSD1306_WHITE);
}

static void drawRakhiProp(int eyeLeftOuter, int eyeRightOuter, int eyeTop) {
  int x0 = maxI(4, eyeLeftOuter + 8);
  int x1 = minI(SCREEN_WIDTH - 5, eyeRightOuter - 8);
  int y = maxI(5, eyeTop - 7);
  if (x1 <= x0 + 10)
    return;
  display.drawFastHLine(x0, y, x1 - x0, SSD1306_WHITE);
  display.drawFastHLine(x0 + 2, y + 2, x1 - x0 - 4, SSD1306_WHITE);
  int cx = (x0 + x1) / 2;
  display.fillCircle(cx, y + 1, 5, SSD1306_WHITE);
  display.drawCircle(cx, y + 1, 5, SSD1306_BLACK);
  display.fillCircle(cx, y + 1, 2, SSD1306_BLACK);
  display.drawPixel(cx, y + 1, SSD1306_WHITE);
}

static void drawMoonStarProp(uint32_t now) {
  int mx = SCREEN_WIDTH - 14;
  int my = 9;
  display.fillCircle(mx, my, 5, SSD1306_WHITE);
  display.fillCircle(mx + 3, my - 1, 4, SSD1306_BLACK);
  if (((now / 420UL) & 1UL) == 0) {
    display.drawFastHLine(mx - 10, my - 2, 3, SSD1306_WHITE);
    display.drawFastVLine(mx - 9, my - 3, 3, SSD1306_WHITE);
  } else {
    display.drawPixel(mx - 9, my - 2, SSD1306_WHITE);
  }
}

static void drawFlagBandProp(int eyeLeftOuter, int eyeRightOuter, int eyeTop) {
  int x0 = maxI(4, eyeLeftOuter + 10);
  int x1 = minI(SCREEN_WIDTH - 5, eyeRightOuter - 10);
  int w = x1 - x0;
  int y = maxI(1, eyeTop - 10);
  if (w < 20)
    return;
  // Three horizontal stripes with black separators + center chakra
  display.fillRect(x0, y, w, 2, SSD1306_WHITE);
  display.fillRect(x0, y + 2, w, 1, SSD1306_BLACK);
  display.fillRect(x0, y + 3, w, 2, SSD1306_WHITE);
  display.fillRect(x0, y + 5, w, 1, SSD1306_BLACK);
  display.fillRect(x0, y + 6, w, 2, SSD1306_WHITE);
  int cx = (x0 + x1) / 2;
  display.drawCircle(cx, y + 4, 2, SSD1306_BLACK);
  display.drawPixel(cx, y + 4, SSD1306_BLACK);
}

static void drawPeacockProp(int mx, int eyeTop, uint32_t now) {
  int sway = iround(swing(now, 950.0f) * 1.2f);
  int bx = mx;
  int by = maxI(11, eyeTop - 3);
  int tx = mx + sway;
  int ty = maxI(4, by - 9);
  display.drawLine(bx, by, tx, ty, SSD1306_WHITE);
  display.fillCircle(tx, ty, 4, SSD1306_WHITE);
  display.fillCircle(tx, ty, 2, SSD1306_BLACK);
  display.drawPixel(tx, ty, SSD1306_WHITE);
}

static void drawModakProp(int x, int y) {
  y = minI(SCREEN_HEIGHT - 4, maxI(12, y));
  x = minI(SCREEN_WIDTH - 7, maxI(6, x));
  display.fillTriangle(x, maxI(2, y - 6), x - 5, y + 1, x + 5, y + 1, SSD1306_WHITE);
  display.fillRoundRect(x - 5, y, 10, 3, 1, SSD1306_WHITE);
  display.drawLine(x, maxI(2, y - 5), x - 2, y + 1, SSD1306_BLACK);
  display.drawLine(x, maxI(2, y - 5), x + 2, y + 1, SSD1306_BLACK);
}

static void drawBonfireProp(int mx, int y, uint32_t now) {
  int by = minI(SCREEN_HEIGHT - 4, maxI(48, y));
  // Crossed logs
  display.drawLine(mx - 8, by + 2, mx + 8, by - 1, SSD1306_WHITE);
  display.drawLine(mx - 8, by - 1, mx + 8, by + 2, SSD1306_WHITE);
  // Flickering layered flames
  int f = (int)((now / 150UL) % 3UL) - 1;
  display.fillTriangle(mx - 5, by - 1, mx + 5, by - 1, mx + f, maxI(36, by - 9), SSD1306_WHITE);
  display.fillTriangle(mx - 2, by - 1, mx + 2, by - 1, mx - f, maxI(40, by - 5), SSD1306_BLACK);
}

static void drawSunProp(uint32_t now) {
  int sx = 12;
  int sy = 10;
  display.fillCircle(sx, sy, 3, SSD1306_WHITE);
  bool diag = ((now / 500UL) & 1UL) != 0;
  if (!diag) {
    display.drawFastVLine(sx, sy - 6, 2, SSD1306_WHITE);
    display.drawFastVLine(sx, sy + 5, 2, SSD1306_WHITE);
    display.drawFastHLine(sx - 6, sy, 2, SSD1306_WHITE);
    display.drawFastHLine(sx + 5, sy, 2, SSD1306_WHITE);
  } else {
    display.drawPixel(sx - 4, sy - 4, SSD1306_WHITE);
    display.drawPixel(sx + 4, sy - 4, SSD1306_WHITE);
    display.drawPixel(sx - 4, sy + 4, SSD1306_WHITE);
    display.drawPixel(sx + 4, sy + 4, SSD1306_WHITE);
  }
}

// Smooth parametric teardrop bubblegum drop anchored at tip (tipX, tipY)
// with diagonal down-right belly, 2px hollow rim, specular highlight, and sway.
static void computeBubbleDropGeom(uint32_t t, uint32_t now, int mx, int myBase,
                                  int &outTipX, int &outTipY,
                                  float &outBellyX, float &outBellyY,
                                  float &outRx, float &outRy,
                                  float &outUx, float &outUy,
                                  float &outGrow01, bool &outStraining) {
  outTipX = mx + 3;
  outTipY = myBase;
  float grow = 0.0f;
  outStraining = (t >= BUBBLE_STRAIN_MS && t < BUBBLE_POP_MS);
  if (t >= BUBBLE_START_MS) {
    uint32_t gt = (t < BUBBLE_GROW_END_MS) ? (t - BUBBLE_START_MS)
                                           : (BUBBLE_GROW_END_MS - BUBBLE_START_MS);
    float u = (float)gt / (float)(BUBBLE_GROW_END_MS - BUBBLE_START_MS);
    grow = 1.0f - (1.0f - u) * (1.0f - u); // ease-out
  }
  outGrow01 = grow;
  float r = 3.0f + grow * 8.0f;     // 3px -> 11px
  float dist = 5.0f + grow * 10.0f; // 5px -> 15px

  // Pendulum sway around fixed mouth tip (bigger drop sways more, ±2px at full size)
  float swayPhase = swing(now, 520.0f);
  float angle = 0.50f + swayPhase * (0.04f + 0.13f * grow);
  // Pre-pop strain tremble & squash-stretch
  float sq = swayPhase * 0.06f * grow;
  if (outStraining) {
    float trem = (((now / 45UL) & 1UL) ? 1.0f : -1.0f);
    sq += trem * 0.09f;
    angle += trem * 0.03f;
  }
  outUx = cosf(angle);
  outUy = sinf(angle);

  // Clamp belly radius/distance so drop always fits inside 128x64 without ungluing tip
  float maxX = (float)(SCREEN_WIDTH - 2 - outTipX);
  float maxY = (float)(SCREEN_HEIGHT - 2 - outTipY);
  if (outUx > 0.1f && dist * outUx + r > maxX) {
    float s = maxX / (dist * outUx + r);
    if (s < 0.35f) s = 0.35f;
    r *= s;
    dist *= s;
  }
  if (outUy > 0.1f && dist * outUy + r > maxY) {
    float s = maxY / (dist * outUy + r);
    if (s < 0.35f) s = 0.35f;
    r *= s;
    dist *= s;
  }
  outRx = r * (1.0f + sq);
  outRy = r * (1.0f - sq * 0.8f);
  outBellyX = (float)outTipX + outUx * dist;
  outBellyY = (float)outTipY + outUy * dist;
  if (outStraining) {
    outBellyX += (((now / 50UL) & 1UL) ? 1.0f : -1.0f);
  }
}

static void drawBubbleDropSprite(int tipX, int tipY, float bellyX, float bellyY,
                                 float rx, float ry, float ux, float uy) {
  static constexpr int kPts = 20;
  int16_t px[kPts];
  int16_t py[kPts];
  int16_t ix[kPts];
  int16_t iy[kPts];
  float nx = -uy;
  float ny = ux;
  float dist = sqrtf((bellyX - (float)tipX) * (bellyX - (float)tipX) +
                     (bellyY - (float)tipY) * (bellyY - (float)tipY));
  if (dist < 2.0f) dist = 2.0f;

  // Parametric teardrop: sharp tip at theta=0 glued to mouth, plump smooth belly at theta=PI
  for (int i = 0; i < kPts; i++) {
    float th = (2.0f * PI_F * (float)i) / (float)kPts;
    float s01 = 0.5f * (1.0f - cosf(th)); // 0 at tip, 1 at belly apex
    float along = -dist + (dist + rx) * s01;
    float width = ry * sinf(th) * powf(s01 + 1e-4f, 0.35f);
    float wx = bellyX + ux * along + nx * width;
    float wy = bellyY + uy * along + ny * width;
    px[i] = (int16_t)maxI(0, minI(SCREEN_WIDTH - 1, iround(wx)));
    py[i] = (int16_t)maxI(0, minI(SCREEN_HEIGHT - 1, iround(wy)));
    // 1px inward offset for crisp 2px hollow gum rim
    float dx = wx - bellyX;
    float dy = wy - bellyY;
    float dlen = sqrtf(dx * dx + dy * dy);
    float shrink = (dlen > 1.5f) ? ((dlen - 1.0f) / dlen) : 1.0f;
    ix[i] = (int16_t)maxI(0, minI(SCREEN_WIDTH - 1, iround(bellyX + dx * shrink)));
    iy[i] = (int16_t)maxI(0, minI(SCREEN_HEIGHT - 1, iround(bellyY + dy * shrink)));
  }

  // Hollow black interior fill so gum reads as translucent skin
  int16_t bcx = (int16_t)maxI(0, minI(SCREEN_WIDTH - 1, iround(bellyX)));
  int16_t bcy = (int16_t)maxI(0, minI(SCREEN_HEIGHT - 1, iround(bellyY)));
  for (int i = 0; i < kPts; i++) {
    int j = (i + 1) % kPts;
    display.fillTriangle(bcx, bcy, px[i], py[i], px[j], py[j], SSD1306_BLACK);
  }
  // 2px smooth white outline
  for (int i = 0; i < kPts; i++) {
    int j = (i + 1) % kPts;
    display.drawLine(px[i], py[i], px[j], py[j], SSD1306_WHITE);
    display.drawLine(ix[i], iy[i], ix[j], iy[j], SSD1306_WHITE);
  }
  // Pin sharp tip pixel cleanly on mouth corner
  display.drawPixel(tipX, tipY, SSD1306_WHITE);

  // Specular shine arc (~60 deg, 2px thick) on upper-left of belly (moves with drop)
  if (rx >= 4.0f) {
    float hr = rx * 0.58f;
    for (int k = 0; k <= 4; k++) {
      float a = 3.55f + (float)k * 0.24f; // upper-left arc
      int hx = iround(bellyX + cosf(a) * hr);
      int hy = iround(bellyY + sinf(a) * hr);
      if (hx > 0 && hx < SCREEN_WIDTH - 1 && hy > 0 && hy < SCREEN_HEIGHT - 1) {
        display.drawPixel(hx, hy, SSD1306_WHITE);
        display.drawPixel(hx + 1, hy, SSD1306_WHITE);
      }
    }
    if (rx >= 8.0f) {
      int dx2 = iround(bellyX + rx * 0.42f);
      int dy2 = iround(bellyY - ry * 0.46f);
      if (dx2 >= 0 && dx2 < SCREEN_WIDTH && dy2 >= 0 && dy2 < SCREEN_HEIGHT)
        display.drawPixel(dx2, dy2, SSD1306_WHITE);
    }
  }
}

// Realistic 3D perspective open V-book (36x14) with bookmark & curling page-flip
static void drawOpenBookSprite(int cx, int cy, float flipProg) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  int bx = cx - 18;
  // Dark outer hard-cover silhouette + subtle desk edge
  display.fillRoundRect(bx - 1, cy - 2, 38, 16, 2, SSD1306_BLACK);
  display.drawFastHLine(bx, cy + 12, 36, SSD1306_WHITE);
  // Perspective angled V-pages (rises gracefully at center spine)
  for (int col = 0; col < 17; col++) {
    int leftLift = (col * 2) / 16; // 0 at outer edge -> +2px at spine
    int xL = bx + 1 + col;
    int xR = bx + 34 - col;
    display.drawFastVLine(xL, cy + leftLift - 1, 11, SSD1306_WHITE);
    display.drawFastVLine(xR, cy + leftLift - 1, 11, SSD1306_WHITE);
  }
  // Crisp spine crease notch & bottom hanging bookmark tip
  display.drawFastVLine(cx - 1, cy + 1, 10, SSD1306_BLACK);
  display.drawFastVLine(cx, cy + 1, 10, SSD1306_BLACK);
  display.drawFastVLine(cx, cy + 12, 2, SSD1306_WHITE);
  display.drawPixel(cx - 1, cy + 13, SSD1306_WHITE);

  // Page text lines (left & right columns following page perspective)
  if (flipProg <= 0.01f || flipProg >= 0.99f) {
    for (int row = 0; row < 3; row++) {
      int ry = cy + 2 + row * 3;
      int wL = (row == 2) ? 9 : 12;
      int wR = (row == 2) ? 10 : 12;
      display.drawFastHLine(bx + 3, ry, wL, SSD1306_BLACK);
      display.drawFastHLine(cx + 3, ry, wR, SSD1306_BLACK);
    }
  } else {
    // Sweeping turning page sheet curling from right page -> center -> left page
    int turnX = cx + 14 - iround(flipProg * 28.0f);
    int archY = cy - 3 - iround(sinf(flipProg * PI_F) * 4.0f);
    display.drawLine(cx, cy + 9, turnX, archY, SSD1306_BLACK);
    display.drawLine(cx, cy + 8, turnX, archY + 1, SSD1306_WHITE);
    display.drawLine(turnX, archY + 1, turnX, minI(SCREEN_HEIGHT - 2, archY + 9),
                     SSD1306_WHITE);
  }
}

// Chunky solid slanted rectangular bar matching Kiwi's rectangular face DNA
// innerDropPx > 0 => "\  /" inward squeeze (sneeze), < 0 => "/  \" upward stretch
void drawSlantedRectBar(int cx, int cy, int w, int thick, int innerDropPx,
                               bool isLeft) {
  int halfW = maxI(8, w / 2);
  int outerY = cy - innerDropPx / 2;
  int innerY = cy + innerDropPx / 2;
  int yL = isLeft ? outerY : innerY;
  int yR = isLeft ? innerY : outerY;
  int halfT = thick / 2;
  int yTopL = yL - halfT;
  int yBotL = yL + (thick - 1 - halfT);
  int yTopR = yR - halfT;
  int yBotR = yR + (thick - 1 - halfT);
  int x0 = cx - halfW;
  int x1 = cx + halfW;
  display.fillTriangle(x0, yTopL, x1, yTopR, x1, yBotR, SSD1306_WHITE);
  display.fillTriangle(x0, yTopL, x1, yBotR, x0, yBotL, SSD1306_WHITE);
  // Crisp 1px outer-corner rounding to match Kiwi rounded rectangles
  display.drawPixel(x0, yTopL, SSD1306_BLACK);
  display.drawPixel(x1, yTopR, SSD1306_BLACK);
  display.drawPixel(x0, yBotL, SSD1306_BLACK);
  display.drawPixel(x1, yBotR, SSD1306_BLACK);
}

static void drawOneFlourishGlyph(Flourish fl, int x, int y, bool smallOnly);

CameoPose computeCameoPose(Emotion em, uint32_t now) {
  CameoPose cp;
  if (em != EMOTION_IDLE || reducedMotionEnabled.load())
    return cp;
  uint32_t t0 = idleCameoStartAt.load();
  IdleCameoType tp = (IdleCameoType)idleCameoType.load();
  if (t0 != idleCameoStartAt.load())
    return cp; // Torn-read guard
  // All-day festival overlay when idle (hides during voice/sleep/games/overlays, returns on idle).
  if (t0 == 0 || tp <= CAMEO_NONE || tp >= CAMEO_COUNT) {
    if (festivalCameoActiveToday() && !manualSleep && !inCircadianSleep &&
        !busyProcessing && !startRecording && !isSpeechPlaying() &&
        !gamesIsActive() && !showClockScreen && !showWeatherScreen &&
        !showReminderScreen && !bannerActive) {
      FestivalId fid = todayFestival();
      cp.active = true;
      cp.type = (fid == FEST_CHRISTMAS) ? CAMEO_CHRISTMAS : CAMEO_FESTIVAL;
      cp.festivalId = (uint8_t)fid;
      cp.festivalProps = festivalInfo(fid)->props;
      cp.weight = 1.0f;
      cp.slideY = 0;
      cp.offY = 7.0f + swing(now, 900.0f) * 0.4f;
      cp.scale = 0.90f;
      cp.blush = 0.45f;
      cp.overrideGaze = false; // keep natural idle gaze/blinks all day
    }
    return cp;
  }
  if (idleCameoWeight <= 0.05f)
    return cp;
  uint32_t dur = getIdleCameoDurationMs(tp);
  if (dur == 0)
    return cp;

  uint32_t t = (uint32_t)(now - t0);
  if (t >= dur)
    return cp;

  cp.active = true;
  cp.type = tp;
  cp.t = t;
  cp.dur = dur;
  cp.weight = idleCameoWeight;

  // Common 300ms ease-in / 300ms ease-out envelope for smooth cameo entry/exit
  float env = 1.0f;
  if (t < 300UL) {
    float p = (float)t / 300.0f;
    env = p * p * (3.0f - 2.0f * p);
  } else if (t > dur - 300UL) {
    float p = (float)(dur - t) / 300.0f;
    env = p * p * (3.0f - 2.0f * p);
  }

  auto msAt = [&](float frac) -> uint32_t {
    return (uint32_t)(frac * (float)dur);
  };

  auto calcSlide = [&](uint32_t inMs, uint32_t outMs, int maxPx) -> int {
    if (t < inMs) {
      float p = 1.0f - (float)t / (float)inMs;
      return iround(p * p * (float)maxPx);
    }
    if (t > dur - outMs) {
      float p = (float)(t - (dur - outMs)) / (float)outMs;
      return iround(p * p * (float)maxPx);
    }
    return 0;
  };

  switch (tp) {
  case CAMEO_CHAI: {
    cp.slideY = calcSlide(msAt(0.07f), msAt(0.08f), 18);
    auto evalSip = [&](uint32_t winStart, uint8_t sipTag) {
      uint32_t winLen = msAt(0.19f);
      if (t < winStart || t >= winStart + winLen)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      uint32_t upMs = winLen / 4;
      uint32_t dnMs = winLen / 4;
      if (u < upMs)
        lift = 0.5f - 0.5f * cosf(((float)u / (float)upMs) * PI_F);
      else if (u >= winLen - dnMs)
        lift = 0.5f + 0.5f * cosf(((float)(u - (winLen - dnMs)) / (float)dnMs) * PI_F);
      if (u >= upMs) {
        // soundChaiSip preset already plays once when cameo starts
      }
      cp.propLift = fmaxf(cp.propLift, lift);
      float closeK = 0.0f;
      uint32_t c0 = upMs / 2;
      uint32_t c1 = winLen - dnMs / 2;
      if (u >= c0 && u < c1) {
        if (u < c0 + 180UL)
          closeK = (float)(u - c0) / 180.0f;
        else if (u < c1 - 180UL)
          closeK = 1.0f;
        else
          closeK = (float)(c1 - u) / 180.0f;
      }
      float ck = clampf(closeK, 0.0f, 1.0f);
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
    };
    evalSip(msAt(0.17f), 1);
    evalSip(msAt(0.55f), 2);
    cp.showAfterSparkle = (t >= msAt(0.75f) && t < msAt(0.92f));
    cp.extraLidIn = 4.2f * (1.0f - fminf(1.0f, cp.propLift));
    cp.extraLidOut = 3.4f * (1.0f - fminf(1.0f, cp.propLift));
    cp.overrideGaze = true;
    // Smooth continuous gaze & mouth interpolation with propLift (no threshold jump)
    float l = clampf(cp.propLift, 0.0f, 1.0f);
    cp.gazeX = (4.2f + swing(t, 900.0f) * 0.35f) * (1.0f - l) + 1.8f * l;
    cp.gazeY = 2.6f * (1.0f - l) + 1.5f * l;
    cp.tilt = -1.6f * l + swing(t, 800.0f) * 0.4f;
    cp.blush = 0.72f * cp.weight;
    cp.mouthMode = 1;
    cp.mouthW = iround(13.0f - 8.0f * l);
    cp.mouthH = iround(3.0f + 1.0f * l);
    cp.mouthCurve = 0.85f * (1.0f - l);
    break;
  }

  case CAMEO_COOKIE: {
    cp.slideY = calcSlide(msAt(0.07f), msAt(0.08f), 18);
    if (t >= msAt(0.20f)) cp.bitesTaken = 1;
    if (t >= msAt(0.44f)) cp.bitesTaken = 2;
    if (t >= msAt(0.67f)) cp.bitesTaken = 3;

    if (cp.bitesTaken >= 1) {
      // soundCookieMunch preset already plays once when cameo starts
    }

    bool isChompOpen = false;
    bool isChewHappy = false;
    bool isBiteTwo = false;
    auto evalBite = [&](uint32_t winStart, bool secondBite) {
      uint32_t winLen = msAt(0.17f);
      if (t < winStart || t >= winStart + winLen)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      if (u < 280UL)
        lift = 0.5f - 0.5f * cosf(((float)u / 280.0f) * PI_F);
      else if (u >= winLen - 500UL)
        lift = 0.5f + 0.5f * cosf(((float)(u - (winLen - 500UL)) / 500.0f) * PI_F);
      cp.propLift = fmaxf(cp.propLift, lift);
      if (u >= 180UL && u < 450UL)
        isChompOpen = true;
      if (u >= 450UL && u < winLen - 70UL) {
        isChewHappy = true;
        if (secondBite)
          isBiteTwo = true;
        else {
          cp.closeAmtL = 1.0f;
          cp.closeAmtR = 1.0f;
        }
      }
    };
    evalBite(msAt(0.16f), false);
    evalBite(msAt(0.40f), true);
    evalBite(msAt(0.63f), false);
    if (isBiteTwo) {
      cp.closeAmtR = 1.0f;
    }
    if (!isChewHappy && cp.bitesTaken < 3) {
      cp.eyePerk = 4.0f;
      cp.scale = 1.06f;
    }
    if (t >= msAt(0.76f) && t < msAt(0.92f)) {
      float ck = 1.0f - (float)(t - msAt(0.76f)) / (float)msAt(0.16f);
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
      cp.showAfterSparkle = true;
    }
    cp.overrideGaze = true;
    cp.gazeX = (cp.bitesTaken >= 3) ? 0.0f : (4.2f * (1.0f - 0.5f * cp.propLift));
    cp.gazeY = (cp.bitesTaken >= 3) ? 0.0f : 2.8f;
    cp.tilt = isChewHappy ? swing(t, 170.0f) * 1.6f : -1.2f * cp.propLift;
    cp.blush = 0.78f * cp.weight;
    cp.mouthMode = 1;
    if (isChompOpen) {
      cp.mouthW = 10;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else if (isChewHappy) {
      int chewOsc = iround(fabsf(swing(t, 150.0f)) * 4.0f);
      cp.mouthW = 11 + chewOsc;
      cp.mouthH = 2 + (chewOsc & 1);
      cp.mouthCurve = 0.8f;
    } else {
      cp.mouthW = 13;
      cp.mouthH = 3;
      cp.mouthCurve = 0.9f;
    }
    break;
  }

  case CAMEO_SNEEZE: {
    cp.overrideGaze = true;
    static uint32_t s_lastSneezeBurstLog = 0;
    if (t < SNEEZE_INHALE2_MS) {
      // Inhale 1 (80..430ms): gentle pinch starts, head tilts back, small tense mouth
      float p = (t > SNEEZE_INHALE1_MS)
                    ? (float)(t - SNEEZE_INHALE1_MS) / (float)(SNEEZE_INHALE2_MS - SNEEZE_INHALE1_MS)
                    : 0.0f;
      cp.offY = -1.8f * p;
      cp.tilt = -2.0f * p;
      cp.eyePerk = -6.0f * p;
      cp.extraLidIn = 4.2f * p;
      cp.extraLidOut = 2.8f * p;
      cp.gazeX = 0.0f;
      cp.gazeY = -1.2f * p;
      cp.mouthMode = 1;
      cp.mouthW = 6;
      cp.mouthH = 3;
      cp.mouthCurve = -0.45f;
    } else if (t < SNEEZE_CATCH_MS) {
      // Inhale 2 (430..820ms): stronger pinch, tremble begins, gaze up
      float p = (float)(t - SNEEZE_INHALE2_MS) / (float)(SNEEZE_CATCH_MS - SNEEZE_INHALE2_MS);
      cp.offY = -1.8f - 1.8f * p + swing(t, 95.0f) * 0.7f;
      cp.tilt = -2.0f - 1.8f * p;
      cp.eyePerk = -6.0f - 8.0f * p;
      cp.extraLidIn = 4.2f + 4.8f * p;
      cp.extraLidOut = 2.8f + 3.2f * p;
      cp.gazeX = 0.0f;
      cp.gazeY = -1.2f - 0.8f * p;
      cp.mouthMode = 1;
      cp.mouthW = 5;
      cp.mouthH = 3;
      cp.mouthCurve = -0.60f;
    } else if (t < SNEEZE_BURST_MS) {
      // Catch (820..910ms): full squeeze held, brief suspense freeze
      cp.slantedCloseDir = 6;
      cp.offY = -3.6f;
      cp.tilt = -3.8f;
      cp.gazeX = 0.0f;
      cp.gazeY = -2.0f;
      cp.mouthMode = 1;
      cp.mouthW = 5;
      cp.mouthH = 2;
      cp.mouthCurve = -0.6f;
    } else if (t < SNEEZE_PUFF_MS) {
      // Burst (910..1400ms): fast 70ms snap down-forward, eyes shut slanted bars, wide open mouth
      if (s_lastSneezeBurstLog != idleCameoStartAt.load()) {
        s_lastSneezeBurstLog = idleCameoStartAt.load();
        Serial.printf("[CAMEO] sneeze burst t=%lums\n", (unsigned long)SNEEZE_BURST_MS);
      }
      uint32_t dtS = t - SNEEZE_BURST_MS;
      float u = (float)dtS / (float)(SNEEZE_PUFF_MS - SNEEZE_BURST_MS);
      float ramp = (dtS < 70UL) ? ((float)dtS / 70.0f) : 1.0f;
      float snap = expf(-u * 3.8f);
      cp.slantedCloseDir = 6;
      cp.offY = -3.6f * (1.0f - ramp) + (4.8f * snap) * ramp;
      cp.offX = -2.4f * snap * ramp;
      cp.tilt = -3.8f * (1.0f - ramp) + (3.6f * snap * cosf(u * 12.0f)) * ramp;
      cp.scale = 1.0f - 0.04f * ramp + 0.09f * snap * ramp;
      cp.mouthMode = 1;
      cp.mouthW = 13;
      cp.mouthH = 8;
      cp.mouthCurve = 0.0f;
    } else if (t < SNEEZE_SNIFF_MS) {
      // Puff (1400..1750ms): smaller second dip
      float p = (float)(t - SNEEZE_PUFF_MS) / (float)(SNEEZE_SNIFF_MS - SNEEZE_PUFF_MS);
      float dip = sinf(p * PI_F);
      cp.slantedCloseDir = 5;
      cp.offY = 2.0f * dip;
      cp.offX = -0.8f * dip;
      cp.tilt = 1.4f * dip;
      cp.mouthMode = 1;
      cp.mouthW = 9;
      cp.mouthH = 5;
      cp.mouthCurve = 0.0f;
    } else if (t < SNEEZE_SETTLE_MS) {
      // Sniff (1750..2100ms): half-open eyes, side gaze, blush
      float p = (float)(t - SNEEZE_SNIFF_MS) / (float)(SNEEZE_SETTLE_MS - SNEEZE_SNIFF_MS);
      cp.extraLidIn = 5.0f * (1.0f - p * 0.4f);
      cp.extraLidOut = 3.8f * (1.0f - p * 0.4f);
      cp.hRScale = 0.80f + 0.20f * p;
      cp.blush = 0.88f;
      cp.gazeX = -3.4f;
      cp.gazeY = 1.4f;
      cp.tilt = -1.2f;
      cp.mouthMode = 1;
      cp.mouthW = 10;
      cp.mouthH = 2;
      cp.mouthCurve = 0.65f;
    } else {
      // Settle (2100..3000ms): quick shy settle back to idle
      float rp = (float)(t - SNEEZE_SETTLE_MS) / (float)(SNEEZE_TOTAL_MS - SNEEZE_SETTLE_MS);
      float k = clampf(1.0f - rp, 0.0f, 1.0f);
      cp.extraLidIn = 3.0f * k;
      cp.extraLidOut = 2.2f * k;
      cp.blush = 0.80f * k;
      cp.gazeX = -3.4f * k;
      cp.gazeY = 1.4f * k;
      cp.tilt = -1.2f * k;
      cp.mouthMode = 1;
      cp.mouthW = 10;
      cp.mouthH = 2;
      cp.mouthCurve = 0.7f * k;
    }
    break;
  }

  case CAMEO_WHISTLE: {
    cp.overrideGaze = true;
    cp.gazeX = 4.0f + swing(t, 1400.0f) * 1.4f;
    cp.gazeY = -3.8f + swing(t, 900.0f) * 0.6f;
    cp.extraLidIn = 1.6f;
    cp.extraLidOut = 1.6f;
    cp.offY = swing(t, 420.0f) * 0.9f;
    cp.blush = 0.55f * cp.weight;
    cp.mouthMode = 1;
    cp.mouthStyle = MOUTH_WHISTLE;
    cp.mouthW = 6;
    cp.mouthH = 8;
    break;
  }

  case CAMEO_BUBBLE: {
    cp.overrideGaze = true;
    static uint32_t s_lastBubblePopLog = 0;
    if (t < BUBBLE_START_MS) {
      // Chew (0..700ms): mouth chews twice, cheeks puff lightly, gaze down-right
      int chew = (((t / 175UL) & 1UL) != 0) ? 1 : 0;
      cp.gazeX = 2.0f;
      cp.gazeY = 2.2f;
      cp.extraLidIn = 2.2f;
      cp.extraLidOut = 1.4f;
      cp.blush = 0.35f + 0.15f * chew;
      cp.mouthMode = 1;
      cp.mouthW = chew ? 10 : 7;
      cp.mouthH = chew ? 4 : 3;
      cp.mouthCurve = 0.4f;
    } else if (t < BUBBLE_POP_MS) {
      // Grow (700..3400ms) & Strain (3400..3950ms)
      float u = (t < BUBBLE_GROW_END_MS)
                    ? (float)(t - BUBBLE_START_MS) / (float)(BUBBLE_GROW_END_MS - BUBBLE_START_MS)
                    : 1.0f;
      float grow = 1.0f - (1.0f - u) * (1.0f - u);
      bool strain = (t >= BUBBLE_STRAIN_MS);
      float swayFollow = swing(now, 520.0f) * (0.4f + 0.9f * grow);
      cp.eyeConvergence = 2.0f + grow * 2.4f;
      cp.gazeX = 2.6f + 1.8f * grow + swayFollow * 0.5f;
      cp.gazeY = 2.8f + 1.2f * grow;
      cp.tilt = 1.6f * grow;
      if (strain) {
        cp.eyePerk = 2.5f;
        cp.extraLidIn = 2.0f;
        cp.extraLidOut = 1.0f;
        cp.blush = 0.92f;
      } else {
        cp.extraLidIn = 4.0f - 1.2f * grow;
        cp.extraLidOut = 2.0f;
        cp.blush = 0.45f + 0.38f * grow;
      }
      cp.mouthMode = 1;
      cp.mouthW = 4;
      cp.mouthH = 3;
      cp.mouthCurve = 0.0f;
    } else if (t < BUBBLE_WINK_MS) {
      // Pop (3950..4500ms): tiny head recoil, shock-wide eyes, mouth opens
      if (s_lastBubblePopLog != idleCameoStartAt.load()) {
        s_lastBubblePopLog = idleCameoStartAt.load();
        Serial.printf("[CAMEO] bubble drop pop t=%lums\n", (unsigned long)BUBBLE_POP_MS);
      }
      float snap = 1.0f - (float)(t - BUBBLE_POP_MS) / (float)(BUBBLE_WINK_MS - BUBBLE_POP_MS);
      cp.wideShockEyes = true;
      cp.offY = -1.8f * snap;
      cp.offX = -1.2f * snap;
      cp.scale = 1.0f + 0.12f * snap;
      cp.eyePerk = 5.5f * snap;
      cp.mouthMode = 1;
      cp.mouthW = 8;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else {
      // Wink settle (4500..6400ms)
      float gp = (float)(t - BUBBLE_WINK_MS) / (float)(BUBBLE_TOTAL_MS - BUBBLE_WINK_MS);
      float k = (gp < 0.7f) ? 1.0f : (1.0f - (gp - 0.7f) / 0.3f);
      uint32_t dtW = t - BUBBLE_WINK_MS;
      float rRamp = (dtW < 120UL) ? ((float)dtW / 120.0f) : 1.0f;
      uint32_t tBoth = BUBBLE_WINK_MS + (uint32_t)(0.50f * (float)(BUBBLE_TOTAL_MS - BUBBLE_WINK_MS));
      cp.closeAmtR = k * rRamp;
      if (t >= tBoth) {
        float lRamp = (t - tBoth < 120UL) ? ((float)(t - tBoth) / 120.0f) : 1.0f;
        cp.closeAmtL = k * lRamp;
      }
      cp.blush = 0.85f * k;
      cp.offY = swing(t, 240.0f) * 1.0f * k;
      cp.mouthMode = 1;
      cp.mouthW = 16;
      cp.mouthH = 5;
      cp.mouthCurve = 1.0f;
    }
    break;
  }

  case CAMEO_BOOK: {
    cp.slideY = calcSlide(msAt(0.06f), msAt(0.07f), 16);
    cp.offY = -2.2f;
    cp.extraLidIn = 4.2f;
    cp.extraLidOut = 2.4f;
    cp.extraLidInR = 1.8f;
    cp.hRScale = 1.08f;
    cp.mouthMode = 2;
    cp.overrideGaze = true;
    uint32_t lineMs = t % 1100UL;
    uint32_t tTurn0 = msAt(0.47f);
    uint32_t tTurn1 = msAt(0.53f);
    if (t >= tTurn0 && t < tTurn1) {
      cp.gazeX = 0.0f;
      cp.gazeY = 2.8f;
      // Smooth sine blink during page turn (no instant bar pop)
      float bp = (float)(t - tTurn0) / (float)(tTurn1 - tTurn0);
      float bk = sinf(bp * PI_F);
      cp.closeAmtL = bk;
      cp.closeAmtR = bk;
    } else if (lineMs < 880UL) {
      float lp = (float)lineMs / 880.0f;
      cp.gazeX = -5.8f + lp * 11.6f;
      cp.gazeY = 3.2f + ((t / 1100UL) % 2) * 0.9f;
    } else {
      float rp = (float)(lineMs - 880UL) / 220.0f;
      cp.gazeX = 5.8f - rp * 11.6f;
      cp.gazeY = 3.0f;
    }
    if (t >= msAt(0.72f) && t < msAt(0.86f)) {
      cp.extraLidIn = 1.0f;
      cp.extraLidInR = 0.0f;
      cp.eyePerk = 2.5f;
    }
    break;
  }

  case CAMEO_LOFI: {
    cp.slideY = calcSlide(msAt(0.06f), msAt(0.07f), 18);
    float fade = 1.0f;
    if (t < msAt(0.06f))
      fade = (float)t / (float)msAt(0.06f);
    else if (t > dur - msAt(0.07f))
      fade = (float)(dur - t) / (float)msAt(0.07f);
    cp.offY = 3.2f * fade + swing(t, 350.0f) * 1.7f * fade;
    cp.tilt = swing(t, 700.0f) * 1.6f * fade;
    cp.extraLidIn = 8.2f * fade;
    cp.extraLidOut = 7.2f * fade;
    if (t >= msAt(0.56f) && t < msAt(0.72f)) {
      cp.closeAmtL = fade;
      cp.closeAmtR = fade;
    }
    cp.overrideGaze = true;
    cp.gazeX = swing(t, 1400.0f) * 1.8f;
    cp.gazeY = 1.4f;
    cp.blush = 0.45f * fade;
    cp.mouthMode = 1;
    cp.mouthW = 12;
    cp.mouthH = 3;
    cp.mouthCurve = 0.65f;
    break;
  }

  case CAMEO_FESTIVAL: {
    FestivalId pf = previewFestivalId();
    cp.festivalId = (uint8_t)pf;
    cp.festivalProps = festivalInfo(pf)->props;
    cp.slideY = calcSlide(msAt(0.07f), msAt(0.07f), 18);
    cp.offY = 7.0f + swing(t, 700.0f) * 0.7f;
    cp.scale = 0.90f;
    cp.tilt = swing(t, 900.0f) * 1.2f;
    cp.extraLidIn = 2.0f;
    cp.extraLidOut = 1.6f;
    cp.overrideGaze = true;
    cp.gazeX = swing(t, 1600.0f) * 2.0f;
    cp.gazeY = -1.8f;
    cp.blush = 0.6f;
    cp.mouthMode = 1;
    cp.mouthW = 15;
    cp.mouthH = 4;
    cp.mouthCurve = 0.9f;
    break;
  }

  case CAMEO_CHRISTMAS: {
    cp.slideY = calcSlide(msAt(0.07f), msAt(0.07f), 18); // hat drops in / lifts out
    cp.offY = 7.0f + swing(t, 700.0f) * 0.7f;            // extra headroom so curved hat & pompom sit cleanly
    cp.scale = 0.90f;                                    // slight shrink so the plush hat fits proudly above eyes
    cp.tilt = swing(t, 900.0f) * 1.2f;
    cp.extraLidIn = 2.0f;                                // soft happy lids, eyes stay open rectangles
    cp.extraLidOut = 1.6f;
    cp.overrideGaze = true;
    cp.gazeX = swing(t, 1600.0f) * 2.0f;
    cp.gazeY = -1.8f;                                   // looking up at the hat
    cp.blush = 0.6f;
    cp.mouthMode = 1;
    cp.mouthW = 15;
    cp.mouthH = 4;
    cp.mouthCurve = 0.9f;
    break;
  }

  case CAMEO_STRETCH: {
    cp.overrideGaze = true;
    uint32_t tHold = msAt(0.42f);
    uint32_t tExhale = msAt(0.64f);
    if (t < tHold) {
      float k = (t < 420UL) ? ((float)t / 420.0f) : 1.0f;
      cp.slantedCloseDir = -4;
      cp.offY = -4.2f * k;
      cp.scale = 1.0f + 0.09f * k;
      cp.tilt = swing(t, 380.0f) * 2.2f * k;
      cp.mouthMode = 1;
      cp.mouthW = 9;
      cp.mouthH = 6;
      cp.mouthCurve = 0.0f;
    } else if (t < tExhale) {
      float ep = (float)(t - tHold) / (float)(tExhale - tHold);
      cp.offY = -4.2f * (1.0f - ep);
      cp.scale = 1.0f + 0.09f * (1.0f - ep);
      cp.extraLidIn = 7.5f;
      cp.extraLidOut = 7.5f;
      cp.blush = 0.55f * ep;
      cp.mouthMode = 1;
      cp.mouthW = 13;
      cp.mouthH = 4;
      cp.mouthCurve = 0.7f;
    } else {
      float k = 1.0f - (float)(t - tExhale) / (float)(dur - tExhale);
      cp.extraLidIn = 3.0f * k;
      cp.extraLidOut = 3.0f * k;
      cp.blush = 0.75f * k;
      cp.mouthMode = 1;
      cp.mouthW = 15;
      cp.mouthH = 3;
      cp.mouthCurve = 0.90f;
    }
    break;
  }

  default:
    break;
  }

  // H39: apply common 300ms ease-in / 300ms ease-out envelope across pose, prop & mouth
  cp.gazeX *= env;
  cp.gazeY *= env;
  cp.tilt *= env;
  cp.offY *= env;
  cp.offX *= env;
  cp.extraLidIn *= env;
  cp.extraLidOut *= env;
  cp.blush *= env;
  cp.closeAmtL *= env;
  cp.closeAmtR *= env;
  cp.eyePerk *= env;
  cp.propLift *= env;
  cp.slideY = iround((float)cp.slideY * env + 18.0f * (1.0f - env));
  cp.mouthW = iround((float)cp.mouthW * env);
  cp.mouthH = iround((float)cp.mouthH * env);
  cp.mouthCurve *= env;
  cp.scale = 1.0f + (cp.scale - 1.0f) * env;
  return cp;
}

void drawCameoProps(const CameoPose &cp, int mx, int myBase, int eyeLeftOuter,
                           int eyeRightOuter, int eyeTopL, int eyeTopR,
                           int eyeBotR, bool showMouth, uint32_t now) {
  if (!cp.active || (cp.propLift <= 0.01f && cp.slideY >= 18))
    return;

  switch (cp.type) {
  case CAMEO_CHAI: {
    int cupX = mx + 15 - iround(cp.propLift * 10.0f);
    int cupY = maxI(46, myBase - 1) - iround(cp.propLift * 3.0f) + cp.slideY;
    drawChaiCupSprite(cupX, cupY, cp.propLift, eyeBotR, now);
    break;
  }

  case CAMEO_COOKIE: {
    int ckX = mx + 17 - iround(cp.propLift * 11.0f);
    int ckY = maxI(48, myBase + 2) - iround(cp.propLift * 3.0f) + cp.slideY;
    drawCookieSprite(ckX, ckY, cp.bitesTaken, cp.t, cp.dur);
    break;
  }

  case CAMEO_SNEEZE: {
    if (cp.t >= SNEEZE_BURST_MS && cp.t < SNEEZE_BURST_MS + SNEEZE_SPRAY_DUR_MS) {
      // Short fanning spray of 8 tiny pixels bursting down-forward, fastest at start, gone in 350ms
      float frac = (float)(cp.t - SNEEZE_BURST_MS) / (float)SNEEZE_SPRAY_DUR_MS;
      float ease = 1.0f - (1.0f - frac) * (1.0f - frac); // fastest at burst start
      static const int8_t kVx[8] = {18, 22, 16, 25, 14, 20, 12, 23};
      static const int8_t kVy[8] = {-4,  1,  5,  6,  9,  3,  11, -1};
      for (int i = 0; i < 8; i++) {
        int dx = mx + 5 + iround((float)kVx[i] * ease);
        int dy = myBase - 1 + iround((float)kVy[i] * ease);
        if (dx >= 0 && dx < SCREEN_WIDTH && dy >= 0 && dy < SCREEN_HEIGHT) {
          display.drawPixel(dx, dy, SSD1306_WHITE);
        }
      }
    }
    break;
  }

  case CAMEO_WHISTLE: {
    // Floating little musical notes drifting up-right from pursed lips
    for (int i = 0; i < 2; i++) {
      uint32_t ph = (cp.t + (uint32_t)i * 850UL) % 1700UL;
      float f = (float)ph / 1700.0f;
      int nx = mx + 10 + iround(f * 14.0f) + i * 6;
      int ny = myBase - 2 - iround(f * 16.0f);
      if (ny >= 2 && nx < SCREEN_WIDTH - 5) {
        display.fillCircle(nx, ny + 3, 1, SSD1306_WHITE);
        display.drawFastVLine(nx + 1, ny - 1, 4, SSD1306_WHITE);
        display.drawFastHLine(nx + 1, ny - 1, 3, SSD1306_WHITE);
      }
    }
    break;
  }

  case CAMEO_BUBBLE: {
    if (!showMouth || cp.t < BUBBLE_START_MS)
      break;
    int tipX, tipY;
    float bellyX, bellyY, rx, ry, ux, uy, grow01;
    bool straining;
    computeBubbleDropGeom(cp.t, now, mx, myBase, tipX, tipY,
                          bellyX, bellyY, rx, ry, ux, uy, grow01, straining);
    if (cp.t < BUBBLE_POP_MS) {
      drawBubbleDropSprite(tipX, tipY, bellyX, bellyY, rx, ry, ux, uy);
    } else if (cp.t < BUBBLE_POP_MS + BUBBLE_POP_DUR_MS) {
      uint32_t pt = cp.t - BUBBLE_POP_MS;
      if (pt < 45UL) {
        // First burst frame: full drop outline right before shattering
        drawBubbleDropSprite(tipX, tipY, bellyX, bellyY, rx, ry, ux, uy);
      } else {
        // 12 radial shards + 4 droplets bursting outward from the BELLY center
        float pf = (float)(pt - 45UL) / (float)(BUBBLE_POP_DUR_MS - 45UL);
        float ease = 1.0f - (1.0f - pf) * (1.0f - pf);
        int cxP = iround(bellyX);
        int cyP = iround(bellyY);
        float radBase = rx * 0.65f;
        for (int i = 0; i < 12; i++) {
          float ang = (2.0f * PI_F * (float)i) / 12.0f;
          float d0 = radBase + ease * 8.0f;
          float d1 = d0 + (1.0f - pf) * 2.5f;
          int x0 = cxP + iround(cosf(ang) * d0);
          int y0 = cyP + iround(sinf(ang) * d0);
          int x1 = cxP + iround(cosf(ang) * d1);
          int y1 = cyP + iround(sinf(ang) * d1);
          if (x0 >= 0 && x0 < SCREEN_WIDTH && y0 >= 0 && y0 < SCREEN_HEIGHT &&
              x1 >= 0 && x1 < SCREEN_WIDTH && y1 >= 0 && y1 < SCREEN_HEIGHT) {
            display.drawLine(x0, y0, x1, y1, SSD1306_WHITE);
          }
        }
        // 4 small gum droplets falling outward
        static const int8_t kDropDx[4] = {-7, 8, -4, 6};
        static const int8_t kDropDy[4] = {-6, -4, 7, 8};
        for (int i = 0; i < 4; i++) {
          int dx = cxP + iround((float)kDropDx[i] * ease * 1.4f);
          int dy = cyP + iround((float)kDropDy[i] * ease * 1.4f + pf * 3.0f);
          if (dx >= 0 && dx < SCREEN_WIDTH && dy >= 0 && dy < SCREEN_HEIGHT)
            display.drawPixel(dx, dy, SSD1306_WHITE);
        }
      }
    }
    break;
  }

  case CAMEO_BOOK: {
    float flipProg = 0.0f;
    uint32_t tTurn0 = (uint32_t)(0.469f * (float)cp.dur);
    uint32_t tTurn1 = (uint32_t)(0.531f * (float)cp.dur);
    if (cp.t >= tTurn0 && cp.t < tTurn1 && tTurn1 > tTurn0) {
      flipProg = (float)(cp.t - tTurn0) / (float)(tTurn1 - tTurn0);
    }
    drawOpenBookSprite(mx, 50 + cp.slideY, flipProg);
    break;
  }

  case CAMEO_LOFI: {
    int hbY = 1 - (cp.slideY / 2);
    if (hbY >= 0) {
      // Sleek curved overhead headphone band well above eyes
      int archL = maxI(4, eyeLeftOuter - 5);
      int archR = minI(123, eyeRightOuter + 5);
      display.drawFastHLine(archL + 6, hbY, (archR - archL) - 12, SSD1306_WHITE);
      display.drawFastHLine(archL + 5, hbY + 1, (archR - archL) - 10, SSD1306_WHITE);
      display.drawLine(archL, hbY + 6, archL + 6, hbY + 1, SSD1306_WHITE);
      display.drawLine(archR, hbY + 6, archR - 6, hbY + 1, SSD1306_WHITE);
    }
    int cupL = maxI(1, eyeLeftOuter - 6) - (cp.slideY / 2);
    int cupR = minI(122, eyeRightOuter + 2) + (cp.slideY / 2);
    int earY = maxI(14, ((eyeTopL + eyeTopR) / 2) + 2);
    if (cupL + 4 < eyeLeftOuter && cupL >= 0) {
      display.fillRoundRect(cupL, earY, 5, 16, 2, SSD1306_WHITE);
      display.drawFastVLine(cupL + 1, earY + 4, 8, SSD1306_BLACK);
    }
    if (cupR > eyeRightOuter && cupR + 5 <= SCREEN_WIDTH) {
      display.fillRoundRect(cupR, earY, 5, 16, 2, SSD1306_WHITE);
      display.drawFastVLine(cupR + 3, earY + 4, 8, SSD1306_BLACK);
    }
    // Pulsing lo-fi beat spark at top-right when not sliding
    if (cp.slideY <= 2) {
      int ny = 3 + iround(swing(now, 350.0f) * 1.5f);
      drawOneFlourishGlyph(FL_NOTE, 121, maxI(1, ny), ((now / 420UL) & 1) != 0);
    }
    break;
  }

  case CAMEO_CHRISTMAS:
    drawSantaHatSprite(eyeLeftOuter, eyeRightOuter, minI(eyeTopL, eyeTopR),
                       cp.slideY, now);
    break;

  case CAMEO_FESTIVAL: {
    // Deterministic per-festival + per-year visual seed (never random per frame).
    uint32_t seed = (uint32_t)cp.festivalId * 31U + (uint32_t)todayYear();
    uint16_t props = cp.festivalProps;
    int topY = minI(eyeTopL, eyeTopR);
    // Background elements first
    if (props & FPROP_FIREWORKS) drawFireworksProp(now, seed);
    if (props & FPROP_SUN) drawSunProp(now);
    if (props & FPROP_MOON_STAR) drawMoonStarProp(now);
    if (props & FPROP_KITE) drawKiteProp(now, seed);
    if (props & FPROP_SPARKLES) {
      bool small = (((now / 380UL) + seed) & 1UL) != 0;
      drawOneFlourishGlyph(FL_SPARKLE, 7, 26, small);
      drawOneFlourishGlyph(FL_SPARKLE, SCREEN_WIDTH - 8, 28, !small);
      drawOneFlourishGlyph(FL_SPARKLE, 16, 48, !small);
      drawOneFlourishGlyph(FL_SPARKLE, SCREEN_WIDTH - 16, 46, small);
    }
    if (props & FPROP_HEARTS) {
      int hy = 22 + iround(swing(now, 650.0f) * 2.0f);
      drawOneFlourishGlyph(FL_HEART, 9, hy, false);
      drawOneFlourishGlyph(FL_HEART, SCREEN_WIDTH - 9, hy + 2, true);
    }
    if (props & FPROP_RANG) drawRangProp(eyeLeftOuter, eyeRightOuter, topY, eyeBotR, seed, now);
    // Bottom-corner / below-mouth props
    if (props & FPROP_DIYA) {
      drawDiyaProp(11, 58, now, seed);
      drawDiyaProp(SCREEN_WIDTH - 12, 58, now, seed + 1);
    }
    if (props & FPROP_MODAK) {
      drawModakProp(12, 56);
      drawModakProp(SCREEN_WIDTH - 12, 56);
    }
    if (props & FPROP_CAKE) drawCakeProp(mx, maxI(50, myBase + 4) + cp.slideY, now);
    if (props & FPROP_BONFIRE) drawBonfireProp(mx, maxI(52, myBase + 6) + cp.slideY, now);
    // Top-of-head props last
    if (props & FPROP_FLAG) drawFlagBandProp(eyeLeftOuter, eyeRightOuter, topY);
    if (props & FPROP_RAKHI) drawRakhiProp(eyeLeftOuter, eyeRightOuter, topY);
    if (props & FPROP_PEACOCK) drawPeacockProp(mx, topY, now);
    if (props & FPROP_SANTA_HAT) drawSantaHatSprite(eyeLeftOuter, eyeRightOuter, topY, cp.slideY, now);
    break;
  }

  case CAMEO_STRETCH:
    break;

  default:
    break;
  }

  if (cp.showAfterSparkle) {
    bool smallSp = ((cp.t / 220UL) & 1U) != 0;
    drawOneFlourishGlyph(FL_SPARKLE, minI(122, eyeRightOuter + 4),
                         maxI(3, eyeTopR + 2), smallSp);
  }
}

static void drawOneFlourishGlyph(Flourish fl, int x, int y, bool smallOnly) {
  switch (fl) {
  case FL_HEART:
    if (smallOnly) {
      display.drawPixel(x - 1, y + 1, SSD1306_WHITE);
      display.drawPixel(x + 1, y + 1, SSD1306_WHITE);
      display.drawFastHLine(x - 1, y + 2, 3, SSD1306_WHITE);
      display.drawPixel(x, y + 3, SSD1306_WHITE);
    } else {
      display.drawBitmap(x - 3, y, heartBmp, 7, 6, SSD1306_WHITE);
    }
    break;
  case FL_SPARKLE:
    if (smallOnly) {
      display.drawFastHLine(x - 1, y + 2, 3, SSD1306_WHITE);
      display.drawFastVLine(x, y + 1, 3, SSD1306_WHITE);
    } else {
      display.drawFastHLine(x - 2, y + 3, 5, SSD1306_WHITE);
      display.drawFastVLine(x, y + 1, 5, SSD1306_WHITE);
    }
    break;
  case FL_NOTE:
    display.fillCircle(x - 2, y + 4, smallOnly ? 1 : 2, SSD1306_WHITE);
    display.drawFastVLine(x, y, smallOnly ? 4 : 5, SSD1306_WHITE);
    if (!smallOnly)
      display.drawFastHLine(x, y, 3, SSD1306_WHITE);
    break;
  case FL_MOON:
    display.drawCircle(x, y + 3, 3, SSD1306_WHITE);
    display.fillCircle(x + 1, y + 2, 2, SSD1306_BLACK);
    break;
  case FL_STAR:
    display.drawPixel(x, y, SSD1306_WHITE);
    display.drawPixel(x, y + 2, SSD1306_WHITE);
    display.drawPixel(x, y + 4, SSD1306_WHITE);
    display.drawPixel(x - 2, y + 2, SSD1306_WHITE);
    display.drawPixel(x + 2, y + 2, SSD1306_WHITE);
    break;
  default:
    break;
  }
}

void drawFlourishAt(uint32_t now, const FaceRenderState &rs) {
  (void)now;
  // Lip-originating sparkle/flourish particles intentionally disabled
  if (rs.flourish != FL_NONE) {
    Flourish expected = rs.flourish;
    flourish.compare_exchange_strong(expected, FL_NONE);
  }
}

