#include "face/FaceSkinEmo.h"
#include "config/AppConfig.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

static inline int minI(int a, int b) { return a < b ? a : b; }
static inline int maxI(int a, int b) { return a > b ? a : b; }

// Slanted eyelid mask (angry / sad / sleepy / thinking).
// Two black triangles form an angled quad cutting the top edge.
static inline void maskEmoLids(int x0, int x1, int top, int lidIn, int lidOut,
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

// Cheek mask (happy / laughing upward crescent arch).
static inline void maskEmoCheek(int cx, int bot, int w, int cheek) {
  if (cheek > 1) {
    int R = w * 7 / 10;
    display.fillCircle(cx, bot - cheek + R, R, SSD1306_BLACK);
  }
}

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
    display.fillRoundRect(x0, cy - 1, w, maxI(2, h), 1, SSD1306_WHITE);
    return;
  }

  // 2. EMO Procedural Eye Geometry:
  // Solid glowing rounded rectangle with prominent rounded corners and NO
  // pupil. Corner radius scaled proportionally to eye dimensions (~30% of
  // dimension).
  int dimMin = minI(w, h);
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
  maskEmoLids(x0, x1, top, lidIn, lidOut, isLeft);

  // 4. Procedural Cheeks (Upward crescent bite for happy / laughing)
  maskEmoCheek(cx, bot, w, cheek);
}
