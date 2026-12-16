#include "face/idle/FaceCameos.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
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

// Crisp chocolate-chip cookie with progressive 3-bite notches & falling crumbs
static void drawCookieSprite(int cx, int cy, uint8_t bitesTaken, uint32_t tMs) {
  if (cy >= SCREEN_HEIGHT - 1)
    return;
  if (bitesTaken < 3) {
    display.fillCircle(cx, cy, 7, SSD1306_BLACK);
    display.fillCircle(cx, cy, 6, SSD1306_WHITE);
    // Chocolate chips
    display.drawPixel(cx - 2, cy - 2, SSD1306_BLACK);
    display.drawPixel(cx + 2, cy - 1, SSD1306_BLACK);
    display.drawPixel(cx - 1, cy + 2, SSD1306_BLACK);
    display.drawPixel(cx + 2, cy + 3, SSD1306_BLACK);
    // Progressive bite cuts from upper-left mouth side
    if (bitesTaken >= 1) {
      display.fillCircle(cx - 4, cy - 3, 3, SSD1306_BLACK);
    }
    if (bitesTaken >= 2) {
      display.fillCircle(cx - 3, cy + 2, 4, SSD1306_BLACK);
      display.fillCircle(cx + 1, cy - 4, 3, SSD1306_BLACK);
    }
  }
  // Tiny falling crumbs right after each bite window
  auto drawCrumbs = [&](uint32_t biteT) {
    if (tMs < biteT || tMs > biteT + 750UL)
      return;
    int fall = (int)((tMs - biteT) / 80UL);
    int y1 = cy + 2 + fall;
    int y2 = cy + 4 + (fall * 3) / 4;
    if (y1 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx - 4, y1, SSD1306_WHITE);
    if (y2 < SCREEN_HEIGHT - 1)
      display.drawPixel(cx + 1, y2, SSD1306_WHITE);
  };
  drawCrumbs(1650UL);
  drawCrumbs(3350UL);
  drawCrumbs(5050UL);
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
  if (em != EMOTION_IDLE || idleCameoWeight <= 0.05f)
    return cp;
  uint32_t t0 = idleCameoStartAt.load();
  IdleCameoType tp = (IdleCameoType)idleCameoType.load();
  uint32_t dur = getIdleCameoDurationMs(tp);
  if (t0 == 0 || tp <= CAMEO_NONE || tp >= CAMEO_COUNT || dur == 0)
    return cp;

  uint32_t t = (uint32_t)(now - t0);
  if (t >= dur)
    return cp;

  cp.active = true;
  cp.type = tp;
  cp.t = t;
  cp.dur = dur;
  cp.weight = idleCameoWeight;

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
    cp.slideY = calcSlide(550UL, 600UL, 18);
    auto evalSip = [&](uint32_t winStart) {
      if (t < winStart || t >= winStart + 1400UL)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      if (u < 320UL)
        lift = 0.5f - 0.5f * cosf(((float)u / 320.0f) * PI_F);
      else if (u >= 1050UL)
        lift = 0.5f + 0.5f * cosf(((float)(u - 1050UL) / 350.0f) * PI_F);
      cp.propLift = fmaxf(cp.propLift, lift);
      float closeK = 0.0f;
      if (u >= 200UL && u < 1260UL) {
        if (u < 380UL)
          closeK = (float)(u - 200UL) / 180.0f;
        else if (u < 1060UL)
          closeK = 1.0f;
        else
          closeK = (float)(1260UL - u) / 200.0f;
      }
      float ck = clampf(closeK, 0.0f, 1.0f);
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
    };
    evalSip(1250UL);
    evalSip(4150UL);
    cp.showAfterSparkle = (t >= 5600UL && t < 6850UL);
    // Warm cozy dreamy lids while sniffing steam -> relaxed rectangular bars on sip
    cp.extraLidIn = 4.2f * (1.0f - fminf(1.0f, cp.propLift));
    cp.extraLidOut = 3.4f * (1.0f - fminf(1.0f, cp.propLift));
    cp.overrideGaze = true;
    cp.gazeX = (cp.propLift >= 0.35f) ? 1.8f : (4.2f + swing(now, 900.0f) * 0.35f);
    cp.gazeY = (cp.propLift >= 0.35f) ? 1.5f : 2.6f;
    cp.tilt = -1.6f * cp.propLift + swing(now, 800.0f) * 0.4f;
    cp.blush = 0.72f * cp.weight;
    cp.mouthMode = 1;
    if (cp.propLift > 0.55f) {
      cp.mouthW = 5;
      cp.mouthH = 4;
      cp.mouthCurve = 0.0f;
    } else {
      cp.mouthW = 13;
      cp.mouthH = 3;
      cp.mouthCurve = 0.85f;
    }
    break;
  }

  case CAMEO_COOKIE: {
    cp.slideY = calcSlide(520UL, 600UL, 18);
    if (t >= 1650UL) cp.bitesTaken = 1;
    if (t >= 3350UL) cp.bitesTaken = 2;
    if (t >= 5050UL) cp.bitesTaken = 3;

    bool isChompOpen = false;
    bool isChewHappy = false;
    bool isBiteTwo = false;
    auto evalBite = [&](uint32_t winStart, bool secondBite) {
      if (t < winStart || t >= winStart + 1250UL)
        return;
      uint32_t u = t - winStart;
      float lift = 1.0f;
      if (u < 280UL)
        lift = 0.5f - 0.5f * cosf(((float)u / 280.0f) * PI_F);
      else if (u >= 720UL)
        lift = 0.5f + 0.5f * cosf(((float)(u - 720UL) / 530.0f) * PI_F);
      cp.propLift = fmaxf(cp.propLift, lift);
      if (u >= 180UL && u < 480UL)
        isChompOpen = true;
      if (u >= 500UL && u < 1180UL) {
        isChewHappy = true;
        if (secondBite)
          isBiteTwo = true;
        else {
          cp.closeAmtL = 1.0f;
          cp.closeAmtR = 1.0f;
        }
      }
    };
    evalBite(1150UL, false);
    evalBite(2850UL, true);
    evalBite(4550UL, false);
    if (isBiteTwo) {
      cp.closeAmtR = 1.0f; // Cheeky rectangular bar wink on Bite 2!
    }
    // Wide eager hungry puppy eyes staring at cookie before bites!
    if (!isChewHappy && cp.bitesTaken < 3) {
      cp.eyePerk = 4.0f;
      cp.scale = 1.06f;
    }
    if (t >= 5500UL && t < 6600UL) {
      float ck = 1.0f - (float)(t - 5500UL) / 1100.0f;
      cp.closeAmtL = fmaxf(cp.closeAmtL, ck);
      cp.closeAmtR = fmaxf(cp.closeAmtR, ck);
      cp.showAfterSparkle = true;
    }
    cp.overrideGaze = true;
    cp.gazeX = (cp.bitesTaken >= 3) ? 0.0f : (4.2f * (1.0f - 0.5f * cp.propLift));
    cp.gazeY = (cp.bitesTaken >= 3) ? 0.0f : 2.8f;
    cp.tilt = isChewHappy ? swing(now, 170.0f) * 1.6f : -1.2f * cp.propLift;
    cp.blush = 0.78f * cp.weight;
    cp.mouthMode = 1;
    if (isChompOpen) {
      cp.mouthW = 10;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else if (isChewHappy) {
      int chewOsc = iround(fabsf(swing(now, 150.0f)) * 4.0f);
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
    if (t < 1450UL) {
      // Cute human itchy-nose buildup leaning back slowly -> tight "\ /" rect squeeze
      float p = (float)t / 1450.0f;
      float ease = p * p;
      cp.offY = -3.4f * ease + ((p > 0.45f) ? swing(now, 45.0f) * 0.8f : 0.0f);
      cp.tilt = -3.6f * ease;
      if (t >= 850UL) {
        cp.slantedCloseDir = 6;
      } else {
        cp.eyePerk = -11.0f * ease;
        cp.extraLidIn = 7.5f * ease;
        cp.extraLidOut = 4.0f * ease;
      }
      cp.gazeX = 0.0f;
      cp.gazeY = -1.6f * ease;
      cp.mouthMode = 1;
      cp.mouthW = 6;
      cp.mouthH = 3;
      cp.mouthCurve = -0.55f;
    } else if (t < 1950UL) {
      // Realistic human reflex: EYES SLAM TIGHTLY SHUT ("\ /" rect bars) AT SNEEZE!
      float u = (float)(t - 1450UL) / 500.0f;
      float snap = expf(-u * 4.2f);
      cp.slantedCloseDir = 6;
      cp.offY = 4.8f * snap;
      cp.offX = -2.2f * snap;
      cp.tilt = 3.5f * snap * cosf(u * 14.0f);
      cp.scale = 1.0f + 0.08f * snap;
      cp.mouthMode = 1;
      cp.mouthW = 12;
      cp.mouthH = 8;
      cp.mouthCurve = 0.0f;
    } else {
      // Post-sneeze asymmetric blink open + shy embarrassed blush & side glance
      float rp = (float)(t - 1950UL) / 2250.0f;
      float shy = (rp < 0.78f) ? 1.0f : (1.0f - (rp - 0.78f) / 0.22f);
      cp.extraLidIn = 5.5f * (1.0f - fminf(1.0f, rp * 1.8f));
      cp.extraLidOut = 4.0f * (1.0f - fminf(1.0f, rp * 1.8f));
      cp.hRScale = (rp < 0.45f) ? 0.72f : (0.72f + 0.28f * ((rp - 0.45f) / 0.55f));
      cp.blush = 0.92f * shy;
      cp.gazeX = -3.8f * shy;
      cp.gazeY = 1.6f * shy;
      cp.tilt = -1.4f * shy;
      cp.mouthMode = 1;
      cp.mouthW = 10;
      cp.mouthH = 2;
      cp.mouthCurve = 0.7f;
    }
    break;
  }

  case CAMEO_WHISTLE: {
    cp.overrideGaze = true;
    // Innocent whistling look: eyes glance upward-sideways with subtle squint & head bob
    cp.gazeX = 4.0f + swing(now, 1400.0f) * 1.4f;
    cp.gazeY = -3.8f + swing(now, 900.0f) * 0.6f;
    cp.extraLidIn = 1.6f;
    cp.extraLidOut = 1.6f;
    cp.offY = swing(now, 420.0f) * 0.9f;
    cp.blush = 0.55f * cp.weight;
    cp.mouthMode = 1;
    cp.mouthStyle = MOUTH_WHISTLE;
    cp.mouthW = 6;
    cp.mouthH = 8;
    break;
  }

  case CAMEO_BUBBLE: {
    cp.overrideGaze = true;
    if (t < 3950UL) {
      // Slightly cross-eyed concentrated puffing stare right at growing bubble
      float puffFrac = (float)t / 3950.0f;
      cp.eyeConvergence = 2.5f + puffFrac * 2.0f;
      cp.gazeX = swing(now, 800.0f) * 0.4f;
      cp.gazeY = 3.4f;
      cp.extraLidIn = 4.2f;
      cp.extraLidOut = 2.0f;
      cp.blush = 0.58f * cp.weight;
      cp.mouthMode = 1;
      cp.mouthW = 4;
      cp.mouthH = 3;
      cp.mouthCurve = 0.0f;
    } else if (t < 4500UL) {
      // POP! Startled O_O shock eyes with wide jump!
      float snap = 1.0f - (float)(t - 3950UL) / 550.0f;
      cp.wideShockEyes = true;
      cp.scale = 1.0f + 0.14f * snap;
      cp.eyePerk = 6.0f * snap;
      cp.mouthMode = 1;
      cp.mouthW = 8;
      cp.mouthH = 7;
      cp.mouthCurve = 0.0f;
    } else {
      // Cheeky playful rectangular wink + giggle recovery
      float gp = (float)(t - 4500UL) / 1900.0f;
      float k = (gp < 0.7f) ? 1.0f : (1.0f - (gp - 0.7f) / 0.3f);
      if (t < 5450UL) {
        cp.closeAmtR = 1.0f;
      } else {
        cp.closeAmtL = k;
        cp.closeAmtR = k;
      }
      cp.blush = 0.85f * k;
      cp.offY = swing(now, 240.0f) * 1.0f * k;
      cp.mouthMode = 1;
      cp.mouthW = 16;
      cp.mouthH = 5;
      cp.mouthCurve = 1.0f;
    }
    break;
  }

  case CAMEO_BOOK: {
    cp.slideY = calcSlide(480UL, 560UL, 16);
    cp.offY = -2.2f;
    // Studious slightly squinted left lid + curious perked right brow!
    cp.extraLidIn = 4.2f;
    cp.extraLidOut = 2.4f;
    cp.extraLidInR = 1.8f;
    cp.hRScale = 1.08f;
    cp.mouthMode = 2; // Hide bottom mouth cleanly behind 3D open book
    cp.overrideGaze = true;
    uint32_t lineMs = t % 1100UL;
    if (t >= 3750UL && t < 4250UL) {
      // Page turn moment: glance to center + quick natural blink
      cp.gazeX = 0.0f;
      cp.gazeY = 2.8f;
      if (t >= 3900UL && t < 4100UL) {
        cp.closeAmtL = 1.0f;
        cp.closeAmtR = 1.0f;
      }
    } else if (lineMs < 880UL) {
      float lp = (float)lineMs / 880.0f;
      cp.gazeX = -5.8f + lp * 11.6f;
      cp.gazeY = 3.2f + ((t / 1100UL) % 2) * 0.9f;
    } else {
      float rp = (float)(lineMs - 880UL) / 220.0f;
      cp.gazeX = 5.8f - rp * 11.6f;
      cp.gazeY = 3.0f;
    }
    if (t >= 5800UL && t < 6900UL) {
      // Brief "Aha! interesting line" bright-eyed focus
      cp.extraLidIn = 1.0f;
      cp.extraLidInR = 0.0f;
      cp.eyePerk = 2.5f;
    }
    break;
  }

  case CAMEO_LOFI: {
    cp.slideY = calcSlide(520UL, 600UL, 18);
    float fade = 1.0f;
    if (t < 450UL)
      fade = (float)t / 450.0f;
    else if (t > dur - 550UL)
      fade = (float)(dur - t) / 550.0f;
    cp.offY = 3.2f * fade + swing(now, 350.0f) * 1.7f * fade;
    cp.tilt = swing(now, 700.0f) * 1.6f * fade;
    cp.extraLidIn = 8.2f * fade;
    cp.extraLidOut = 7.2f * fade;
    if (t >= 4800UL && t < 6100UL) {
      cp.closeAmtL = fade; // Blissed-out chorus beat rectangular bar close
      cp.closeAmtR = fade;
    }
    cp.overrideGaze = true;
    cp.gazeX = swing(now, 1400.0f) * 1.8f;
    cp.gazeY = 1.4f;
    cp.blush = 0.45f * fade;
    cp.mouthMode = 1;
    cp.mouthW = 12;
    cp.mouthH = 3;
    cp.mouthCurve = 0.65f;
    break;
  }

  case CAMEO_STRETCH: {
    cp.overrideGaze = true;
    if (t < 1900UL) {
      // Intense tight "/ \" upward rectangular morning stretch rising high!
      float k = (t < 420UL) ? ((float)t / 420.0f) : 1.0f;
      cp.slantedCloseDir = -4;
      cp.offY = -4.2f * k;
      cp.scale = 1.0f + 0.09f * k;
      cp.tilt = swing(now, 380.0f) * 2.2f * k;
      cp.mouthMode = 1;
      cp.mouthW = 9;
      cp.mouthH = 6;
      cp.mouthCurve = 0.0f;
    } else if (t < 2900UL) {
      // Lazy heavy-eyelid exhale drop
      float ep = (float)(t - 1900UL) / 1000.0f;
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
      // Satisfied cozy post-stretch glow
      float k = 1.0f - (float)(t - 2900UL) / (float)(dur - 2900UL);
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
  return cp;
}

void drawCameoProps(const CameoPose &cp, int mx, int myBase, int eyeLeftOuter,
                           int eyeRightOuter, int eyeTopL, int eyeTopR,
                           int eyeBotR, bool showMouth, uint32_t now) {
  if (!cp.active)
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
    drawCookieSprite(ckX, ckY, cp.bitesTaken, cp.t);
    break;
  }

  case CAMEO_SNEEZE: {
    if (cp.t >= 1450UL && cp.t < 2050UL) {
      int sp = (int)((cp.t - 1450UL) / 40UL);
      int dx = mx + 8 + sp;
      int dy = myBase - 2 + (sp / 2);
      if (dx < SCREEN_WIDTH - 2 && dy < SCREEN_HEIGHT - 1) {
        display.fillCircle(dx, dy, 1, SSD1306_WHITE);
        display.drawPixel(dx + 3, dy - 3, SSD1306_WHITE);
        display.drawPixel(dx + 4, dy + 2, SSD1306_WHITE);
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
    if (!showMouth)
      break;
    if (cp.t < 3950UL) {
      float frac = (float)cp.t / 3950.0f;
      int br = 2 + iround(frac * 6.0f);
      int bx = mx + iround(swing(now, 450.0f) * 0.7f);
      int by = maxI(eyeBotR + br + 1, minI(SCREEN_HEIGHT - br - 2, myBase + 2 - br / 2));
      display.fillCircle(bx, by, br + 1, SSD1306_BLACK);
      display.drawCircle(bx, by, br, SSD1306_WHITE);
      if (br >= 4) {
        display.drawPixel(bx - br / 2, by - br / 2 + 1, SSD1306_WHITE);
      }
    } else if (cp.t < 4450UL) {
      int sp = 3 + (int)((cp.t - 3950UL) / 45UL);
      int cxP = mx;
      int cyP = myBase;
      display.drawPixel(cxP - sp, cyP - sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP + sp, cyP - sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP - sp, cyP + sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP + sp, cyP + sp / 2, SSD1306_WHITE);
      display.drawPixel(cxP, maxI(1, cyP - sp), SSD1306_WHITE);
      display.drawPixel(cxP, minI(62, cyP + sp), SSD1306_WHITE);
    }
    break;
  }

  case CAMEO_BOOK: {
    float flipProg = 0.0f;
    if (cp.t >= 3750UL && cp.t < 4250UL) {
      flipProg = (float)(cp.t - 3750UL) / 500.0f;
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

  case CAMEO_STRETCH:
    break;

  default:
    break;
  }

  (void)cp.showAfterSparkle;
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

