#include "face/FaceSkins.h"
#include "config/AppConfig.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "face/FaceSkinEmo.h"
#include "hardware/AudioEngine.h"
#include "hardware/SoundLevel.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
#include <math.h>

static inline int minI(int a, int b) { return a < b ? a : b; }
static inline int maxI(int a, int b) { return a > b ? a : b; }
static inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
static inline float getDynamicPupilScale(float lo, float hi) {
  float s = faceNow.pupilScale;
  if (nightMode > 0)
    s += 0.10f;
  if (currentEmotion.load() == EMOTION_LISTENING && soundLevelIsSpeechLocked())
    s += 0.10f;
  if (isSpeechPlaying())
    s += getSpeechStress() * 0.14f;
  return clampf(s, lo, hi);
}

// Fast 4-way quadrant-symmetric superellipse (|x/a|^4 + |y/b|^4 <= 1).
// Eliminates full polygon scan and int64 division.
static void fillSquircle(int x0, int top, int w, int h, int cx, int cy) {
  if (w < 12 || h < 10) {
    int rad = minI(w, h) / 3;
    if (rad < 1)
      rad = 1;
    display.fillRoundRect(x0, top, w, h, rad, SSD1306_WHITE);
    return;
  }

  const float a = (float)w * 0.5f;
  const float b = (float)h * 0.5f;
  const int yMin = top;
  const int yMax = top + h - 1;
  const int xMin = x0;
  const int xMax = x0 + w - 1;
  const int maxDy = maxI(yMax - cy, cy - yMin);

  for (int dy = 0; dy <= maxDy; dy++) {
    float v = (float)dy / b;
    float dxF = 0.0f;
    if (v < 1.0f) {
      float v2 = v * v;
      float rem = 1.0f - v2 * v2;
      if (rem > 0.0f)
        dxF = a * sqrtf(sqrtf(rem));
    }
    int dx = (int)lroundf(dxF);
    int lx = maxI(xMin, cx - dx);
    int rx = minI(xMax, cx + dx);
    int span = rx - lx + 1;
    if (span <= 0)
      continue;

    int yTop = cy - dy;
    if (yTop >= yMin && yTop <= yMax) {
      display.drawFastHLine(lx, yTop, span, SSD1306_WHITE);
    }
    if (dy > 0) {
      int yBot = cy + dy;
      if (yBot >= yMin && yBot <= yMax) {
        display.drawFastHLine(lx, yBot, span, SSD1306_WHITE);
      }
    }
  }
}

// Slanted eyelid mask (angry / sad / sleepy / thinking). Two black triangles
// form a quad that slopes from the left lid height to the right lid height.
static inline void maskLids(int x0, int x1, int top, int lidIn, int lidOut,
                            bool isLeft) {
  if (lidIn <= 0 && lidOut <= 0)
    return;
  int lL = isLeft ? lidOut : lidIn;
  int lR = isLeft ? lidIn : lidOut;
  display.fillTriangle(x0 - 1, top - 1, x1 + 1, top - 1, x1 + 1, top + lR,
                       SSD1306_BLACK);
  display.fillTriangle(x0 - 1, top - 1, x1 + 1, top + lR, x0 - 1, top + lL,
                       SSD1306_BLACK);
}

// Cheek mask (happy / laughing arch). A big black circle bites the lower edge.
static inline void maskCheek(int cx, int bot, int w, int cheek) {
  if (cheek > 1) {
    int R = w * 7 / 10;
    display.fillCircle(cx, bot - cheek + R, R, SSD1306_BLACK);
  }
}

// Smooth happy squinting / winking curved arch (clean crescent with no broken pupil hole)
static void drawHappyWinkArch(int cx, int cy, int w, int h, bool pixelated) {
  (void)h;
  int archW = maxI(14, (w * 84) / 100);
  int halfW = maxI(4, archW / 2);
  int rise = maxI(4, minI(6, w / 6));
  int thick = (w >= 26) ? 4 : 3;

  if (pixelated) {
    for (int x = -halfW; x <= halfW; x += 2) {
      float t = (float)x / (float)halfW;
      int yTop = cy - rise / 2 - 1 + (int)lroundf((float)rise * t * t);
      display.fillRect(cx + x, yTop, 2, thick, SSD1306_WHITE);
    }
    return;
  }

  for (int x = -halfW; x <= halfW; x++) {
    float t = (float)x / (float)halfW;
    int yTop = cy - rise / 2 - 1 + (int)lroundf((float)rise * t * t);
    int colH = (abs(x) >= halfW - 1) ? maxI(2, thick - 1) : thick;
    display.drawFastVLine(cx + x, yTop, colH, SSD1306_WHITE);
  }
}

// Smooth parametric curved heart renderer (shared across smooth skins + 8-bit pixel)
static void drawSkinHeartEye(int cx, int cy, int w, int h, bool pixelated) {
  if (pixelated) {
    int u = maxI(2, minI(w, h) / 7);
    int topY = cy - (u * 5) / 2;
    display.fillRect(cx - 3 * u, topY, 2 * u, 2 * u, SSD1306_WHITE);
    display.fillRect(cx + u, topY, 2 * u, 2 * u, SSD1306_WHITE);
    display.fillRect(cx - 3 * u, topY + u, 6 * u, 2 * u, SSD1306_WHITE);
    display.fillRect(cx - 2 * u, topY + 3 * u, 4 * u, u, SSD1306_WHITE);
    display.fillRect(cx - u, topY + 4 * u, 2 * u, u, SSD1306_WHITE);
    if (u >= 3) {
      display.drawPixel(cx - 2 * u, topY + u, SSD1306_BLACK);
      display.drawPixel(cx - 2 * u + 1, topY + u - 1, SSD1306_BLACK);
    }
    return;
  }

  const int heartW = maxI(12, minI(42, w));
  const int heartH = maxI(12, minI(42, h));
  const int spanRows = minI(44, heartH);
  const int yTop = cy - spanRows / 2;
  const float halfW = (float)heartW * 0.5f;

  int16_t minDx[44];
  int16_t maxDx[44];
  for (int r = 0; r < spanRows; r++) {
    minDx[r] = -1;
    maxDx[r] = -1;
  }

  auto heartPoint = [&](float t, int &outR, int &outDx, float &outYRaw) {
    float s = sinf(t);
    float xRaw = 16.0f * s * s * s;
    float yRaw = -(13.0f * cosf(t) - 5.0f * cosf(2.0f * t) -
                   2.0f * cosf(3.0f * t) - cosf(4.0f * t));
    outYRaw = yRaw;
    float ny = clampf((yRaw + 11.9f) / 28.9f, 0.0f, 1.0f);
    outR = (int)lroundf(ny * (float)(spanRows - 1));
    outDx = (int)lroundf((xRaw / 16.0f) * halfW);
  };

  int prevR = 0, prevDx = 0;
  float prevYRaw = 0.0f;
  heartPoint(0.0f, prevR, prevDx, prevYRaw);

  const int STEPS = 36;
  for (int step = 1; step <= STEPS; step++) {
    float t = ((float)step / (float)STEPS) * 3.1415927f;
    int curR = 0, curDx = 0;
    float curYRaw = 0.0f;
    heartPoint(t, curR, curDx, curYRaw);

    bool goingUp = (curYRaw <= prevYRaw);
    int rStart = minI(prevR, curR);
    int rEnd = maxI(prevR, curR);
    for (int r = rStart; r <= rEnd; r++) {
      float frac = (rEnd == rStart) ? 1.0f
                                    : (float)(r - prevR) / (float)(curR - prevR);
      int dx = prevDx + (int)lroundf(frac * (float)(curDx - prevDx));
      if (dx < 0)
        dx = 0;
      if (goingUp) {
        if (minDx[r] < 0 || dx > minDx[r])
          minDx[r] = (int16_t)dx;
      } else {
        if (dx > maxDx[r])
          maxDx[r] = (int16_t)dx;
      }
    }
    prevR = curR;
    prevDx = curDx;
    prevYRaw = curYRaw;
  }

  // Track cleft bottom row (from t=0 height) cleanly
  int cleftR = (int)lroundf(((-5.0f + 11.9f) / 28.9f) * (float)(spanRows - 1));
  for (int r = 0; r < spanRows; r++) {
    if (maxDx[r] < 0)
      continue;
    int y = yTop + r;
    if (r < cleftR && minDx[r] > 1) {
      int lobeSpan = maxDx[r] - minDx[r] + 1;
      if (lobeSpan > 0) {
        display.drawFastHLine(cx - maxDx[r], y, lobeSpan, SSD1306_WHITE);
        display.drawFastHLine(cx + minDx[r], y, lobeSpan, SSD1306_WHITE);
      }
    } else {
      display.drawFastHLine(cx - maxDx[r], y, maxDx[r] * 2 + 1, SSD1306_WHITE);
    }
  }

  // Subtle curved glossy shine streak inside left lobe
  if (heartW >= 20) {
    int gx = cx - heartW / 4 - 2;
    int gy = cy - heartH / 6;
    display.drawPixel(gx, gy + 1, SSD1306_BLACK);
    display.drawPixel(gx + 1, gy, SSD1306_BLACK);
    display.drawPixel(gx + 2, gy - 1, SSD1306_BLACK);
    if (heartW >= 28) {
      display.drawPixel(gx, gy + 2, SSD1306_BLACK);
    }
  }
}

static void drawKiwiStyleEye(int cx, int cy, int x0, int x1, int top, int bot,
                             int w, int h, int r, int lidIn, int lidOut,
                             int cheek, bool isLeft, bool glint) {
  if (h <= 3) {
    display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
    return;
  }

  int rBottom = (r > 2) ? r : minI(7, h / 3);
  if (rBottom * 2 > h)
    rBottom = h / 2;

  // Outer sclera: flat top edge, rounded lower edge
  display.fillRect(x0, top, w, h - rBottom, SSD1306_WHITE);
  display.fillRoundRect(x0, bot - rBottom * 2, w, rBottom * 2, rBottom,
                        SSD1306_WHITE);

  // Dynamic pupil cutout (scales with emotional dilation and moves with 3D
  // parallax; skip during high cheek closure so maskCheek never slices pupil)
  if (cheek * 3 <= h) {
    float pScale = getDynamicPupilScale(0.65f, 1.45f);
    int pw = (int)lroundf(w * 0.48f * pScale);
    if (pw < 5)
      pw = 5;
    if (pw > w - 4)
      pw = w - 4;
    int ph = (int)lroundf(h * 0.70f * pScale);
    if (ph < 4)
      ph = 4;
    if (ph > h - 4)
      ph = maxI(4, h - 4);
    int pr = minI(4, maxI(2, pw / 4));

    // 3D Parallax shift: pupil moves faster than sclera for 3D depth illusion
    int pupilShiftX = (int)lroundf(gazeX * 0.85f);
    int px = cx + pupilShiftX - pw / 2;
    if (px < x0 + 2)
      px = x0 + 2;
    if (px + pw > x1 - 2)
      px = x1 - 2 - pw;

    int pupilShiftY = (int)lroundf(gazeY * 0.75f);
    int py = top + pupilShiftY;
    if (py < top)
      py = top;
    if (py + ph > bot - 3)
      py = maxI(top, bot - 3 - ph);

    display.fillRect(px, py, pw, ph - pr, SSD1306_BLACK);
    display.fillRoundRect(px, py + ph - pr * 2, pw, pr * 2, pr, SSD1306_BLACK);

    // Specular catchlight / glint dot in upper-right corner of pupil
    int dotSize = (pw >= 12 && ph >= 12) ? 3 : 2;
    int dotX = px + pw - dotSize - 2;
    int dotY = py + 2;
    if (h > 12) {
      display.fillRect(dotX, dotY, dotSize, dotSize, SSD1306_WHITE);
      if ((glint || pScale > 1.20f) && dotSize >= 3) {
        display.drawPixel(dotX - 1, dotY + dotSize, SSD1306_WHITE);
      }
    }
  }

  maskLids(x0, x1, top, lidIn, lidOut, isLeft);
  if (cheek > 1) {
    // Flat rectangular lower-cheek rise matching Kiwi's rectangular eye DNA
    display.fillRect(x0 - 1, bot - cheek, w + 2, cheek + 2, SSD1306_BLACK);
  }
}

void drawEye(int cx, int cy, int w, int h, int r, int lidIn, int lidOut,
             int cheek, bool isLeft, bool glint) {
  drawEyeWithSkin(currentEyeSkin.load(), currentEmotion.load(), petMood.load(),
                  cx, cy, w, h, r, lidIn, lidOut, cheek, isLeft, glint);
}

void drawEyeWithSkin(EyeSkin skin, Emotion emotion, PetMood pm, int cx, int cy,
                     int w, int h, int r, int lidIn, int lidOut, int cheek,
                     bool isLeft, bool glint) {
  int x0 = cx - w / 2;
  int x1 = x0 + w;
  int top = cy - h / 2;
  int bot = top + h;

  bool isHeartMood =
      (h > 6) && (emotion == EMOTION_HEARTS ||
                  (emotion == EMOTION_PETTED && pm == PET_LOVE));

  // Crisp happy/wink closure once the cheek closes the lower eye:
  // Kiwi skin uses a solid rectangular bar; other skins use a curved arch.
  if (!isHeartMood && h > 3 &&
      ((cheek >= 11 && cheek >= (h * 38) / 100) || (cheek >= 9 && h <= 16))) {
    if (skin == SKIN_KIWI) {
      int barH = (h <= 16) ? 4 : 5;
      display.fillRoundRect(x0, cy - barH / 2 - 1, w, barH, 1, SSD1306_WHITE);
      return;
    }
    drawHappyWinkArch(cx, cy, w, h, skin == SKIN_PIXEL);
    return;
  }

  if (isHeartMood) {
    drawSkinHeartEye(cx, cy, w, h, skin == SKIN_PIXEL);
    return;
  }

  // 1. KIWI EYES (Desk Buddy)
  if (skin == SKIN_KIWI) {
    drawKiwiStyleEye(cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut, cheek,
                     isLeft, glint);
    return;
  }

  // 2. PIXEL 8-BIT (Retro 8-Bit Arcade)
  if (skin == SKIN_PIXEL) {
    if (h <= 3) {
      display.fillRect(x0, cy - 1, w, maxI(2, h), SSD1306_WHITE);
      return;
    }
    int step = (w >= 22) ? 4 : 2;
    if (h > step * 2) {
      display.fillRect(x0 + step, top, w - step * 2, h, SSD1306_WHITE);
      display.fillRect(x0, top + step, w, h - step * 2, SSD1306_WHITE);
    } else {
      display.fillRect(x0, top, w, h, SSD1306_WHITE);
    }

    // Stepped 8-bit gaze-tracking pupil cutout
    if (h > 10 && cheek * 3 <= h) {
      float pScale = getDynamicPupilScale(0.70f, 1.35f);
      int pw = ((int)lroundf(w * 0.34f * pScale) / 2) * 2;
      int ph = ((int)lroundf(h * 0.42f * pScale) / 2) * 2;
      if (pw < 4)
        pw = 4;
      if (ph < 4)
        ph = 4;
      if (pw > w - 8)
        pw = maxI(4, w - 8);
      if (ph > h - 6)
        ph = maxI(4, h - 6);

      int shiftX = ((int)lroundf(gazeX * 0.80f) / 2) * 2;
      int shiftY = ((int)lroundf(gazeY * 0.70f) / 2) * 2;
      int px = cx + shiftX - pw / 2;
      int py = cy + shiftY - ph / 2;
      if (px < x0 + step)
        px = x0 + step;
      if (px + pw > x1 - step)
        px = x1 - step - pw;
      if (py < top + 2)
        py = top + 2;
      if (py + ph > bot - 2)
        py = bot - 2 - ph;

      display.fillRect(px, py, pw, ph, SSD1306_BLACK);
      if (pw >= 6 && ph >= 6) {
        display.fillRect(px + pw - 3, py + 1, 2, 2, SSD1306_WHITE);
      }
    }

    maskLids(x0, x1, top, lidIn, lidOut, isLeft);
    maskCheek(cx, bot, w, cheek);
    return;
  }

  // 3. LUMINA SPARK (Squircle Glint)
  if (skin == SKIN_LUMINA_SPARK) {
    if (h <= 3) {
      display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
      return;
    }

    fillSquircle(x0, top, w, h, cx, cy);

    // Black square pupil: dynamic scaling + 3D parallax
    float pScale = getDynamicPupilScale(0.65f, 1.45f);
    int pupilSide = (int)lroundf(minI(w, h) * 0.38f * pScale);
    if (pupilSide < 3)
      pupilSide = 3;
    if (pupilSide > minI(w, h) - 4)
      pupilSide = minI(w, h) - 4;
    int maxOffX = maxI(0, (w - pupilSide) / 2 - 2);
    int maxOffY = maxI(0, (h - pupilSide) / 2 - 2);
    int shiftX = (int)lroundf(gazeX * 0.85f);
    int shiftY = (int)lroundf(gazeY * 0.80f);
    if (shiftX < -maxOffX)
      shiftX = -maxOffX;
    if (shiftX > maxOffX)
      shiftX = maxOffX;
    if (shiftY < -maxOffY)
      shiftY = -maxOffY;

    int px = cx + shiftX - pupilSide / 2;
    int py = cy + shiftY - pupilSide / 2;
    if (px < x0 + 2)
      px = x0 + 2;
    if (px + pupilSide > x1 - 2)
      px = x1 - 2 - pupilSide;
    if (py < top + 2)
      py = top + 2;
    if (py + pupilSide > bot - 2)
      py = bot - 2 - pupilSide;

    if (h > 6 && cheek * 3 <= h) {
      display.fillRect(px, py, pupilSide, pupilSide, SSD1306_BLACK);

      // Small white square glint inside the pupil (top-right, offset 1px from
      // edges)
      if (pupilSide >= 5) {
        int glintSide = maxI(1, pupilSide / 4);
        int gx = px + pupilSide - 1 - glintSide;
        int gy = py + 1;
        display.fillRect(gx, gy, glintSide, glintSide, SSD1306_WHITE);
      }
    }

    maskLids(x0, x1, top, lidIn, lidOut, isLeft);
    maskCheek(cx, bot, w, cheek);
    return;
  }

  // 6. MECHA: Tall rectangular solid outer eye with floating tall rounded
  // rectangular pupil, 3D parallax inertia physics, and specular glint dot
  // inside (extended upward into unused top space on 128x64 0.96" OLED).
  // 4. MECHA / CYBERPUNK
  if (skin == SKIN_MECHA) {
    if (h <= 3) {
      display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
      return;
    }

    int extraTop = 0;
    if (h > 8) {
#if OLED_DRIVER_SH1106
      extraTop = minI(4, maxI(0, top - 8));
#else
      extraTop = (h * 32) / 100;
      if (h < 18) {
        extraTop = (extraTop * (h - 8)) / 10;
      }
      int maxUp = top - 2;
      if (maxUp < 0)
        maxUp = 0;
      if (extraTop > maxUp)
        extraTop = maxUp;
#endif
    }
    top -= extraTop;
    h = bot - top;
    int eyeCy = top + h / 2;

    // Outer smooth tall rectangular sclera (distinct tall box with smooth
    // corners)
    int cornerR = (minI(w, h) * 24) / 100;
    if (cornerR < 3)
      cornerR = 3;
    if (cornerR * 2 > h)
      cornerR = h / 2;
    if (cornerR * 2 > w)
      cornerR = w / 2;

    display.fillRoundRect(x0, top, w, h, cornerR, SSD1306_WHITE);

    // Inner floating tall rounded rectangular pupil (scaled with emotional
    // pupil dilation & physics)
    float pScale = getDynamicPupilScale(0.65f, 1.40f);
    int pw = (int)lroundf(w * 0.44f * pScale);
    int ph = (int)lroundf(h * 0.68f * pScale);
    if (pw < 6)
      pw = 6;
    if (ph < 6)
      ph = 6;
    if (pw > w - 6)
      pw = w - 6;
    if (ph > h - 5)
      ph = maxI(4, h - 5);

    // Smooth micro-rounded pupil corners (distinctly tall rectangular with
    // soft corners)
    int pr = (minI(pw, ph) * 20) / 100;
    if (pr < 2)
      pr = 2;
    if (pr * 2 > ph)
      pr = ph / 2;
    if (pr * 2 > pw)
      pr = pw / 2;

    // Realistic 3D Parallax Physics: Pupil glides inside sclera with depth
    // shift
    int maxShiftX = maxI(0, (w - pw) / 2 - 2);
    int maxShiftY = maxI(0, (h - ph) / 2 - 2);
    int shiftX = (int)lroundf(gazeX * 0.95f);
    int shiftY = (int)lroundf(gazeY * 0.85f);
    if (shiftX < -maxShiftX)
      shiftX = -maxShiftX;
    if (shiftX > maxShiftX)
      shiftX = maxShiftX;
    if (shiftY < -maxShiftY)
      shiftY = -maxShiftY;
    if (shiftY > maxShiftY)
      shiftY = maxShiftY;

    int px = cx + shiftX - pw / 2;
    int py = eyeCy + shiftY - ph / 2;
    if (px < x0 + 2)
      px = x0 + 2;
    if (px + pw > x1 - 2)
      px = x1 - 2 - pw;
    if (py < top + 2)
      py = top + 2;
    if (py + ph > bot - 2)
      py = bot - 2 - ph;

    if (h > 6 && ph > 2 && pw > 2 && cheek * 3 <= h) {
      display.fillRoundRect(px, py, pw, ph, pr, SSD1306_BLACK);

      // Specular Glint Dot inside the pupil (dynamically shifts with real gaze
      // direction)
      if (pw >= 8 && ph >= 8) {
        int dotSize = (pw >= 12 && ph >= 18) ? 3 : 2;
        int pcx = px + pw / 2;
        int pcy = py + ph / 2;

        // Base highlight offset: friendly upper-right quadrant
        int baseOffX = maxI(1, pw / 5);
        int baseOffY = -maxI(1, ph / 5);

        // Real direction gaze shift: dot moves in the direction the robot
        // looks!
        int dotGazeShiftX = (int)lroundf(gazeX * 0.45f);
        int dotGazeShiftY = (int)lroundf(gazeY * 0.40f);

        int dotX = pcx + baseOffX + dotGazeShiftX - dotSize / 2;
        int dotY = pcy + baseOffY + dotGazeShiftY - dotSize / 2;

        // Safety clamp strictly inside pupil bounds (with 1px margin)
        int minDotX = px + 1;
        int maxDotX = px + pw - dotSize - 1;
        int minDotY = py + 1;
        int maxDotY = py + ph - dotSize - 1;
        if (dotX < minDotX)
          dotX = minDotX;
        if (dotX > maxDotX)
          dotX = maxDotX;
        if (dotY < minDotY)
          dotY = minDotY;
        if (dotY > maxDotY)
          dotY = maxDotY;

        display.fillRect(dotX, dotY, dotSize, dotSize, SSD1306_WHITE);

        // Subtle secondary micro-twinkle when excited or happy (also tracks
        // gaze organically)
        if ((glint || pScale > 1.15f) && pw >= 12 && ph >= 12) {
          int secBaseX = pcx - maxI(2, pw / 4);
          int secBaseY = pcy + maxI(2, ph / 4);
          int secX = secBaseX + (int)lroundf(gazeX * 0.25f);
          int secY = secBaseY + (int)lroundf(gazeY * 0.25f);
          if (secX >= px + 1 && secX <= px + pw - 2 && secY >= py + 1 &&
              secY <= py + ph - 2) {
            display.drawPixel(secX, secY, SSD1306_WHITE);
          }
        }
      }
    }

    maskLids(x0, x1, top, lidIn, lidOut, isLeft);
    maskCheek(cx, bot, w, cheek);
    return;
  }

  // 7. EMO-STYLE: Large solid rounded-rectangular eyes, no pupils, with
  // prominent corner radius
  if (skin == SKIN_EMO) {
    drawEmoEyeForState(emotion, pm, cx, cy, w, h, r, lidIn, lidOut, cheek,
                       isLeft, glint);
    return;
  }

  // 8. KIWI+ (Kiwi Evolution): Soft-shouldered plush U-sclera, bright upper
  // rim, deep rounded U-iris with 3D parallax & dual glossy anime catchlights.
  if (skin == SKIN_KIWI_PLUS) {
    if (h <= 3) {
      display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
      return;
    }

    // Gentle upward expansion for plush fullness when open
    int extraTop = 0;
    if (h >= 20) {
      extraTop = minI(2, maxI(0, top - 2));
    }
    top -= extraTop;
    h = bot - top;

    // Soft curved top shoulders + deep pillowy U-bottom contour
    int rTop = maxI(2, minI(5, w / 7));
    int rBottom = maxI(rTop + 1, minI(13, (minI(w, h) * 42) / 100));
    if (rBottom * 2 > h)
      rBottom = h / 2;
    if (rBottom * 2 > w)
      rBottom = w / 2;
    if (rTop * 2 > h)
      rTop = h / 2;

    int upperH = maxI(rTop * 2, (h * 2) / 3);
    int lowerY = top + h / 4;
    int lowerH = h - h / 4;
    display.fillRoundRect(x0, top, w, upperH, rTop, SSD1306_WHITE);
    display.fillRoundRect(x0, lowerY, w, lowerH, rBottom, SSD1306_WHITE);

    // Oversized plush rounded iris tucked cleanly 1-2px below upper rim
    float pScale = getDynamicPupilScale(0.65f, 1.42f);
    int pw = maxI(6, minI((int)lroundf(w * 0.56f * pScale), w - 6));
    int ph = maxI(5, minI((int)lroundf(h * 0.72f * pScale), maxI(5, h - 5)));
    int prTop = maxI(2, minI(5, pw / 4));
    int prBot = maxI(prTop, minI(8, (minI(pw, ph) * 45) / 100));
    if (prBot * 2 > ph)
      prBot = ph / 2;
    if (prBot * 2 > pw)
      prBot = pw / 2;

    int maxShiftX = maxI(0, (w - pw) / 2 - 2);
    int shiftX = maxI(-maxShiftX, minI(maxShiftX, (int)lroundf(gazeX * 0.85f)));
    int px = cx + shiftX - pw / 2;

    int rimGap = (h >= 18) ? 2 : 1;
    int maxShiftY = maxI(0, h - ph - rimGap - 2);
    int shiftY = maxI(0, minI(maxShiftY, (int)lroundf((gazeY + 1.0f) * 0.70f)));
    int py = top + rimGap + shiftY;
    if (py + ph > bot - 2)
      py = maxI(top + 1, bot - 2 - ph);

    int pUpperH = maxI(prTop * 2, ph / 2 + 1);
    if (pUpperH > ph)
      pUpperH = ph;
    int pLowerY = py + ph / 3;
    int pLowerH = ph - ph / 3;
    if (cheek * 3 <= h) {
      display.fillRoundRect(px, py, pw, pUpperH, prTop, SSD1306_BLACK);
      display.fillRoundRect(px, pLowerY, pw, pLowerH, prBot, SSD1306_BLACK);

      // Specular liquid-glass anime catchlights (main upper-right pearl + lower-left
      // sparkle)
      if (h > 12 && pw >= 10 && ph >= 10) {
        int dotSize = (pw >= 14 && ph >= 14) ? 4 : 3;
        int dotX = px + pw - dotSize - 2;
        int dotY = py + 2;
        if (dotSize >= 4) {
          display.fillRoundRect(dotX, dotY, 4, 4, 1, SSD1306_WHITE);
        } else {
          display.fillRect(dotX, dotY, dotSize, dotSize, SSD1306_WHITE);
        }

        // Secondary diagonal bounce glint
        if (pw >= 12 && ph >= 13) {
          int secX = px + 3;
          int secY = py + ph - 4;
          if (secX + 1 < dotX && secY > dotY + 2) {
            display.fillRect(secX, secY, 2, 2, SSD1306_WHITE);
          }
        }

        // Excited sparkle wing pixel
        if ((glint || pScale > 1.15f) && dotX > px + 2 &&
            dotY + dotSize + 1 < py + ph) {
          display.drawPixel(dotX - 1, dotY + dotSize, SSD1306_WHITE);
        }
      }
    }

    maskLids(x0, x1, top, lidIn, lidOut, isLeft);
    maskCheek(cx, bot, w, cheek);
    return;
  }

  // DEFAULT FALLBACK: Reuse shared Kiwi eye renderer
  drawKiwiStyleEye(cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut, cheek,
                   isLeft, glint);
}
