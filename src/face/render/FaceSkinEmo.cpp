#include "face/render/FaceSkinEmo.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceSkins.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

void drawEmoEyeForState(Emotion emotion, PetMood pm, int cx, int cy, int w,
                        int h, int r, int lidIn, int lidOut, int cheek,
                        bool isLeft, bool glint) {
  (void)emotion;
  (void)pm;
  (void)glint;
  int x0 = cx - w / 2;
  int x1 = x0 + w;
  int top = cy - h / 2;
  int bot = top + h;

  // 1. Blinking or fully shut eye: Sleek horizontal rounded line slit
  if (h <= 3) {
    display.fillRoundRect(x0, cy - 1, w, faceMaxI(2, h), 1, SSD1306_WHITE);
    return;
  }

  // 2. EMO Procedural Eye Geometry:
  // Solid glowing rounded rectangle with prominent rounded corners and NO
  // pupil. Corner radius scaled proportionally to eye dimensions (~30% of
  // dimension).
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

  // 3. Procedural Eyelids (Angled cuts for angry / sad / sleepy)
  maskEyeLids(x0, x1, top, lidIn, lidOut, isLeft);

  // 4. Procedural Cheeks (Upward crescent bite for happy / laughing)
  maskEyeCheek(cx, bot, w, cheek);
}
