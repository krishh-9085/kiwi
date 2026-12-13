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
    drawHappyWinkArch(cx, cy, w, h, false);
    return;
  }

  if (isHeartMood) {
    drawSkinHeartEye(cx, cy, w, h, false);
    return;
  }

  // 1. KIWI EYES (Desk Buddy)
  if (skin == SKIN_KIWI) {
    drawKiwiStyleEye(cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut, cheek,
                     isLeft, glint);
    return;
  }

  // 2. EMO-STYLE: Large solid rounded-rectangular eyes, no pupils, with
  // prominent corner radius
  if (skin == SKIN_EMO) {
    drawEmoEyeForState(emotion, pm, cx, cy, w, h, r, lidIn, lidOut, cheek,
                       isLeft, glint);
    return;
  }

  // DEFAULT FALLBACK: Reuse shared Kiwi eye renderer
  drawKiwiStyleEye(cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut, cheek,
                   isLeft, glint);
}
