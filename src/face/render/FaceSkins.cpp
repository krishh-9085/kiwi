#include "face/render/FaceSkins.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/core/FaceMath.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkinEmo.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

static inline float getDynamicPupilScale(Emotion emotion, float lo, float hi) {
  float s = faceNow.pupilScale;
  if (nightMode > 0)
    s += 0.10f;
  if (emotion == EMOTION_LISTENING && soundLevelIsSpeechLocked())
    s += 0.10f;
  if (isSpeechPlaying())
    s += getSpeechStress() * 0.14f;
  return clampf(s, lo, hi);
}

// Slanted eyelid mask (angry / sad / sleepy / thinking). Two black triangles
// form a quad that slopes from the left lid height to the right lid height.
void maskEyeLids(int x0, int x1, int top, int lidIn, int lidOut, bool isLeft) {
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
void maskEyeCheek(int cx, int bot, int w, int cheek) {
  if (cheek > 1) {
    int R = w * 7 / 10;
    display.fillCircle(cx, bot - cheek + R, R, SSD1306_BLACK);
  }
}

static void drawKiwiStyleEye(Emotion emotion, int cx, int cy, int x0, int x1, int top, int bot,
                             int w, int h, int r, int lidIn, int lidOut,
                             int cheek, bool isLeft, bool glint) {
  if (h <= 3) {
    display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
    return;
  }

  int rBottom = (r > 2) ? r : minI(7, h / 3);
  if (rBottom * 2 > h)
    rBottom = h / 2;

  // Outer sclera: flat top edge, rounded lower edge (Classic)
  display.fillRect(x0, top, w, h - rBottom, SSD1306_WHITE);
  display.fillRoundRect(x0, bot - rBottom * 2, w, rBottom * 2, rBottom,
                        SSD1306_WHITE);

  // Dynamic pupil cutout: smoothly scale down as cheek rises so it never pops off
  int availH = h - maxI(0, cheek) - 2;
  if (availH >= 4) {
    float holdScale = getFaceHoldScale();
    bool inHold = fabsf(holdScale - 1.0f) > 0.001f;
    float pScale = getDynamicPupilScale(emotion, 0.65f, 1.45f) * holdScale;
    int maxPw = inHold ? maxI(4, w - 6) : maxI(4, w - 4);
    int maxPh = inHold ? minI(availH, maxI(4, h - 6))
                       : minI(availH, maxI(4, h - 4));
    int pw = (int)lroundf(w * 0.48f * pScale);
    if (pw < 5)
      pw = 5;
    if (pw > maxPw)
      pw = maxPw;
    int ph = (int)lroundf(h * 0.70f * pScale);
    if (ph > maxPh)
      ph = maxPh;
    if (ph < 4)
      ph = 4;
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
    int maxBot = bot - maxI(3, cheek + 1);
    if (py < top)
      py = top;
    if (py + ph > maxBot)
      py = maxI(top, maxBot - ph);

    int pupilR = minI(pr, minI(pw, ph) / 2);
    if (pupilR < 1)
      pupilR = 1;
    display.fillRoundRect(px, py, pw, ph, pupilR, SSD1306_BLACK);

    // Specular catchlight / glint dot in upper-right corner of pupil
    int dotSize = (pw >= 12 && ph >= 12) ? 3 : 2;
    if (inHold) {
      if (holdScale < 0.80f || pw < 8 || ph < 8)
        dotSize = 1;
      else if (holdScale > 1.22f && pw >= 9 && ph >= 9)
        dotSize = 3;
    }
    int dotX = px + pw - dotSize - 2;
    int dotY = py + pupilR;
    if (h > 12 && dotX >= px + 1 && dotY >= py + 1 &&
        dotX + dotSize <= px + pw - 1 && dotY + dotSize <= py + ph - 1) {
      display.fillRect(dotX, dotY, dotSize, dotSize, SSD1306_WHITE);
      if ((glint || pScale > 1.20f) && dotSize >= 3 && dotX - 1 >= px + 1) {
        display.drawPixel(dotX - 1, dotY + dotSize, SSD1306_WHITE);
      }
    }
  }

  maskEyeLids(x0, x1, top, lidIn, lidOut, isLeft);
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

  // Hard design rule: no heart-shaped eyes or ^ ^ arches in sustained emotions.
  // Cheek closure renders a crisp rectangular slit bar across both skins.
  if (h > 3 &&
      ((h - cheek <= 6 && cheek >= 9) || (cheek >= (h * 45) / 100 && h <= 14))) {
    int barH = (h <= 16) ? 4 : 5;
    int barR = (skin == SKIN_EMO) ? (barH / 2) : 1;
    display.fillRoundRect(x0, cy - barH / 2 - 1, w, barH, barR, SSD1306_WHITE);
    return;
  }

  // 1. KIWI EYES (Classic Desk Buddy — flat-top rect)
  if (skin == SKIN_KIWI) {
    drawKiwiStyleEye(emotion, cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut,
                     cheek, isLeft, glint);
    return;
  }

  // 2. EMO-STYLE: Large solid rounded-rectangular eyes, no pupils
  if (skin == SKIN_EMO) {
    drawEmoEyeForState(emotion, pm, cx, cy, w, h, r, lidIn, lidOut, cheek,
                       isLeft, glint);
    return;
  }

  // DEFAULT FALLBACK: Reuse shared Kiwi eye renderer
  drawKiwiStyleEye(emotion, cx, cy, x0, x1, top, bot, w, h, r, lidIn, lidOut,
                   cheek, isLeft, glint);
}
