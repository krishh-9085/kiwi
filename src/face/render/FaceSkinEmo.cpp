#include "face/render/FaceSkinEmo.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/core/FaceMath.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceRenderer.h"
#include "face/render/FaceSkins.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

void drawEmoEyeForState(Emotion emotion, PetMood pm, int cx, int cy, int w,
                        int h, int r, int lidIn, int lidOut, int cheek,
                        bool isLeft, bool glint) {
  (void)emotion;
  (void)pm;
  (void)glint;

  // 1. Blinking or fully shut eye: Sleek horizontal rounded line slit
  if (h <= 3) {
    int x0 = cx - w / 2;
    display.fillRoundRect(x0, cy - 1, w, faceMaxI(2, h), 1, SSD1306_WHITE);
    return;
  }

  // Touch-hold dip (outer squeeze w-=3, h-=5) -> grow (outer +3/+2 + inner pupil)
  float holdDip = getFaceHoldDip();
  float holdGrow = getFaceHoldGrow();
  if (holdDip > 0.0f || holdGrow > 0.0f) {
    w = faceMaxI(6, w + (int)lroundf(3.0f * holdGrow - 3.0f * holdDip));
    h = faceMaxI(4, h + (int)lroundf(2.0f * holdGrow - 5.0f * holdDip));
  }

  int x0 = cx - w / 2;
  int x1 = x0 + w;
  int top = cy - h / 2;
  int bot = top + h;

  // 2. EMO Procedural Eye Geometry:
  // Solid glowing rounded rectangle with prominent rounded corners.
  // Corner radius scaled proportionally to eye dimensions (~30% of dimension).
  int dimMin = faceMinI(w, h);
  int autoR = (int)((float)dimMin * 0.30f);
  if (autoR < 5)
    autoR = 5;
  else if (autoR > 12)
    autoR = 12;
  int emoR = (r > 3) ? r : autoR;
  if (emoR * 2 > h)
    emoR = h / 2;
  if (emoR * 2 > w)
    emoR = w / 2;

  display.fillRoundRect(x0, top, w, h, emoR, SSD1306_WHITE);

  // 2b. Touch-hold emerging inner pupil (no pupil on idle or during dip)
  if (holdGrow >= 0.04f) {
    float pGrow = powf(holdGrow, 0.72f);
    int pw = faceMaxI(2, (int)lroundf((float)w * 0.54f * pGrow));
    int ph = faceMaxI(2, (int)lroundf((float)h * 0.74f * pGrow));
    int maxPw = faceMaxI(2, w - 4);
    int maxPh = faceMaxI(2, h - 4);
    if (pw > maxPw)
      pw = maxPw;
    if (ph > maxPh)
      ph = maxPh;
    int pr = faceMaxI(1, faceMinI(pw, ph) / 3);

    int pupilShiftX = (int)lroundf(gazeX * 0.85f);
    int px = cx + pupilShiftX - pw / 2;
    if (px < x0 + 2)
      px = x0 + 2;
    if (px + pw > x1 - 2)
      px = x1 - 2 - pw;

    int py = top + (int)lroundf((float)(h - ph) * 0.32f);
    if (py < top + 1)
      py = top + 1;
    if (py + ph > bot - 1)
      py = faceMaxI(top + 1, bot - 1 - ph);

    display.fillRoundRect(px, py, pw, ph, pr, SSD1306_BLACK);

    // Specular glint dot in upper-right corner of inner pupil (2px, 3px near full)
    int dotSize = (holdGrow > 0.70f) ? 3 : 2;
    if (pw >= dotSize + 2 && ph >= dotSize + 2) {
      int dotX = px + pw - dotSize - 1;
      int dotY = py + 1;
      display.fillRect(dotX, dotY, dotSize, dotSize, SSD1306_WHITE);
    }
  }

  // 3. Procedural Eyelids (Angled cuts for angry / sad / sleepy)
  maskEyeLids(x0, x1, top, lidIn, lidOut, isLeft);

  // 4. Procedural Cheeks (Upward crescent bite for happy / laughing)
  maskEyeCheek(cx, bot, w, cheek);
}
