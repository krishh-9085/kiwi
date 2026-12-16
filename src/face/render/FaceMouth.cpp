#include "face/render/FaceMouth.h"
#include "face/render/FaceRenderer.h"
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

static float speakW = 16.0f, speakH = 3.0f;
static bool s_wasMouthTalking = false;

void resetMouthSpeechState() {
  speakW = 16.0f;
  speakH = 3.0f;
  s_wasMouthTalking = false;
}

int calcMouthBottomExtent(int w, int h, float curve, uint8_t style) {
  int halfW = maxI(2, w / 2);
  float ac = fabsf(curve);

  if (style == MOUTH_WHISTLE) {
    return 5;
  }
  if (style == MOUTH_KISS) {
    return maxI(2, minI(halfW, maxI(2, h / 2)));
  }
  if (style == MOUTH_WAVY) {
    int amp = iround(clampf((float)maxI(1, h / 2), 1.0f, 3.0f));
    return amp + 1;
  }
  if (style == MOUTH_CAT) {
    return maxI(2, minI(4, h));
  }
  if (style == MOUTH_SMIRK) {
    int amp = maxI(2, minI(4, h + 1));
    return (curve < 0.0f) ? (iround(-curve * amp) + 1) : 1;
  }
  if (style == MOUTH_TONGUE && h >= 4) {
    return maxI(h / 2 + 2, h - (h / 4) - 1);
  }
  if (h >= 5 && curve > 0.45f) {
    return h - (h / 4) - 1;
  }
  if (h >= 5 && curve < -0.45f) {
    return maxI(0, (h / 4) + iround(-curve * 2.0f) - 1);
  }
  if (h >= 4 && ac <= 0.45f) {
    return h - (h / 2) - 1;
  }
  int thick = maxI(1, minI(3, h));
  int amp = maxI(2, thick * 2);
  return ((curve > 0.0f) ? iround(curve * amp) : 0) + thick - 1;
}

void drawMouthShape(int cx, int cy, int w, int h, float curve,
                           uint8_t style) {
  if (w < 4)
    return;
  int halfW = w / 2;
  if (halfW < 2)
    halfW = 2;
  float ac = fabsf(curve);

  int belowCy = calcMouthBottomExtent(w, h, curve, style);
  const int maxBottomY =
      SCREEN_HEIGHT - 2; // Preserve clean chin margin (y <= 62)
  if (cy + belowCy > maxBottomY) {
    cy = maxBottomY - belowCy;
  }
  if (cy < 36) {
    cy = 36;
  }

  if (style == MOUTH_WHISTLE) {
    // Cute pursed '3' / epsilon whistling lips stacked under eyes
    display.drawCircle(cx, cy - 2, 2, SSD1306_WHITE);
    display.drawCircle(cx, cy + 2, 2, SSD1306_WHITE);
    display.drawFastVLine(cx + 2, cy - 3, 2, SSD1306_BLACK);
    display.drawFastVLine(cx + 2, cy + 1, 2, SSD1306_BLACK);
    display.drawPixel(cx - 1, cy, SSD1306_WHITE);
    return;
  }

  if (style == MOUTH_KISS) {
    int r = maxI(2, minI(halfW, maxI(2, h / 2)));
    display.drawCircle(cx, cy, r, SSD1306_WHITE);
    if (r >= 3) {
      display.drawPixel(cx - 1, cy - 1, SSD1306_BLACK);
    }
    return;
  }

  if (style == MOUTH_WAVY) {
    int amp = iround(clampf((float)maxI(1, h / 2), 1.0f, 3.0f));
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int y = cy + iround(fastSinNorm(t) * (float)amp);
      int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0);
      float tn = (float)nx / (float)halfW;
      int yn = cy + iround(fastSinNorm(tn) * (float)amp);
      int lo = minI(y, yn);
      int hi = maxI(y, yn);
      display.drawFastVLine(cx + x, lo, (hi - lo) + 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_CAT) {
    int amp = maxI(2, minI(4, h));
    int lobeW = maxI(1, halfW / 2);
    auto catY = [&](int x) -> int {
      float u = (x < 0) ? ((float)(x + lobeW) / (float)lobeW)
                        : ((float)(x - lobeW) / (float)lobeW);
      u = clampf(u, -1.0f, 1.0f);
      return cy + iround((1.0f - u * u) * (float)amp) - 1;
    };
    for (int x = -halfW; x <= halfW; x++) {
      int y = catY(x);
      int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0);
      int yn = catY(nx);
      int lo = minI(y, yn);
      int hi = maxI(y, yn);
      display.drawFastVLine(cx + x, lo, (hi - lo) + 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_SMIRK) {
    int amp = maxI(2, minI(4, h + 1));
    for (int x = -halfW; x <= halfW; x++) {
      float t = ((float)x / (float)halfW + 1.0f) * 0.5f; // 0..1 left->right
      int y = cy - iround(curve * amp * (t * t));
      display.drawFastVLine(cx + x, y, 2, SSD1306_WHITE);
    }
    return;
  }

  if (style == MOUTH_TONGUE && h >= 4) {
    int top = cy - h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int lift = iround(curve * 2.0f * t * t);
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, top - lift, depth, SSD1306_WHITE);
    }
    // Cute rounded tongue peeking out of bottom center
    int tw = minI(10, maxI(6, w / 3));
    int th = 4;
    int tx = cx - tw / 2;
    int ty = cy + h / 2 - 1;
    display.fillRoundRect(tx, ty, tw, th, 2, SSD1306_BLACK);
    display.drawRoundRect(tx, ty, tw, th, 2, SSD1306_WHITE);
    display.drawFastVLine(cx, ty, 2, SSD1306_WHITE);
    return;
  }

  // Smiling open D-mouth
  if (h >= 5 && curve > 0.45f) {
    int top = cy - h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int lift = iround(curve * 2.0f * t * t); // corners curl upward
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, top - lift, depth, SSD1306_WHITE);
    }
    if (h >= 7 && w >= 14) {
      int tw = maxI(4, w / 4);
      display.fillRoundRect(cx - tw / 2, top + h - 3, tw, 2, 1, SSD1306_BLACK);
    }
    return;
  }

  // Frowning / angry open mouth (upturned arch with downturned corners)
  if (h >= 5 && curve < -0.45f) {
    int bot = cy + h / 4;
    for (int x = -halfW; x <= halfW; x++) {
      float t = (float)x / (float)halfW;
      int drop = iround(-curve * 2.0f * t * t);
      int depth = iround(h * semiCircleHeight(fabsf(t)));
      if (depth < 1)
        depth = 1;
      display.drawFastVLine(cx + x, bot + drop - depth, depth, SSD1306_WHITE);
    }
    return;
  }

  if (h >= 4 && ac <= 0.45f) {
    int rad = minI(w, h) / 2;
    int rx = cx - halfW;
    int ry = cy - h / 2;
    int rw = halfW * 2;
    // Elegant hollow round outline with bold 2-pixel lip border
    display.fillRoundRect(rx, ry, rw, h, rad, SSD1306_BLACK);
    display.drawRoundRect(rx, ry, rw, h, rad, SSD1306_WHITE);
    if (h >= 6 && rw >= 8) {
      display.drawRoundRect(rx + 1, ry + 1, rw - 2, h - 2, maxI(1, rad - 1),
                            SSD1306_WHITE);
    }
    if (h >= 9 && rw >= 12) {
      int tw = maxI(4, rw / 3);
      display.drawFastHLine(cx - tw / 2, ry + h - 3, tw, SSD1306_WHITE);
    }
    return;
  }

  int thick = (h < 1) ? 1 : h;
  if (thick > 3)
    thick = 3;
  int amp = thick * 2;
  if (amp < 2)
    amp = 2;
  for (int x = -halfW; x <= halfW; x++) {
    float t = (float)x / (float)halfW;
    int y = cy + iround(curve * amp * (1.0f - t * t));
    int nx = (x < 0) ? x + 1 : (x > 0 ? x - 1 : 0); // neighbour toward centre
    float tn = (float)nx / (float)halfW;
    int yn = cy + iround(curve * amp * (1.0f - tn * tn));
    int lo = y < yn ? y : yn;
    int hi = y > yn ? y : yn;
    display.drawFastVLine(cx + x, lo, (hi - lo) + thick, SSD1306_WHITE);
  }
}


void renderMouthBlock(const FaceRenderState &rs, const CameoPose &cameo,
                      bool isSingingMood, bool speechActive, int mx, int myBase,
                      float mouthMorphGain, uint32_t now, float dt) {
  int mxMouth = mx;
  bool mouthTalking = !isSingingMood && ((rs.emotion == EMOTION_SPEAKING) || speechActive);
  if (mouthTalking && !s_wasMouthTalking) {
    speakW = fmaxf(8.0f, faceNow.mouthW);
    speakH = fmaxf(2.0f, faceNow.mouthH);
  } else if (!mouthTalking && s_wasMouthTalking) {
    faceNow.mouthW = speakW;
    faceNow.mouthH = speakH;
  }
  s_wasMouthTalking = mouthTalking;

  if (rs.emotion == EMOTION_IDLE && idleYawnMouth > 0.08f) {
    int mw = 7 + iround(idleYawnMouth * 4.0f);
    int mh = 3 + iround(idleYawnMouth * 10.0f);
    drawMouthShape(mxMouth, myBase, mw, mh, 0.0f, MOUTH_NORMAL);
  } else if (mouthTalking) {
    float activeAmp = speechActive ? getSpeechAmplitude() : 0.0f;
    float bright = speechActive ? getSpeechBrightness() : 0.0f;
    if (activeAmp < 0.015f) {
      // Natural pause between words: smoothly settle into expression's resting
      // curve
      float restW =
          fmaxf(isSingingMood ? 11.0f : 14.0f, faceNow.mouthW * 0.85f);
      speakW = approach(speakW, restW, 34.0f, dt);
      speakH = approach(speakH, 2.0f, 38.0f, dt);
      int mw = iround(speakW);
      drawMouthShape(mxMouth, myBase + iround(faceNow.mouthY), mw, 2,
                     faceNow.mouthCurve, faceNow.mouthStyle);
    } else {
      // Real DMA-aligned audio-driven viseme lip sync (vocals-only gate during singing)
      float linSpk = 0.0f;
      if (isSingingMood) {
        static float s_songEnv = 0.05f;
        s_songEnv += (activeAmp - s_songEnv) * clampf(dt * 2.5f, 0.01f, 0.2f);
        float vocalGate = clampf((bright - 0.22f) * 3.8f, 0.0f, 1.0f);
        float relBeat = clampf((activeAmp - s_songEnv * 0.55f) * 7.5f, 0.0f, 1.0f);
        float stressBoost = clampf(getSpeechStress() * 0.85f, 0.0f, 0.45f);
        linSpk = clampf((relBeat + stressBoost) * vocalGate, 0.0f, 1.0f);
      } else {
        linSpk = clampf((activeAmp - 0.015f) * 4.2f, 0.0f, 1.0f);
      }
      float normSpk =
          powf(linSpk, 0.72f); // Gentle boost so normal speech opens clearly
      // Blend LipSyncFrame amplitude with current mood (sad = lower cap, excited = wider)
      Mood curMood = moodGetCurrent();
      float moodAmpScale = 1.0f;
      float moodAmpCap = 1.0f;
      if (curMood.valence < -0.25f) {
        moodAmpCap = 0.72f;
        moodAmpScale = 0.82f;
      } else if (curMood.valence > 0.35f && curMood.arousal > 0.58f) {
        moodAmpScale = 1.15f;
        moodAmpCap = 1.05f;
      }
      normSpk = clampf(normSpk * moodAmpScale, 0.0f, moodAmpCap);
      float t = (float)(now % 600000UL) / 1000.0f;
      float nuance = 0.90f + 0.10f * sinf(t * 14.5f);

      // Spectral vowel shaping: low <500Hz formants -> rounder 'O'/'U' oval,
      // sibilants -> wider tighter slit; crisp closure speed on consonants
      float vowelRound =
          (!isSingingMood)
              ? clampf((0.40f - bright) * 2.6f * normSpk, 0.0f, 1.0f)
              : 0.0f;
      float wShape = 0.88f + 0.34f * bright - 0.26f * vowelRound;
      float hShape = 1.12f - 0.34f * bright + 0.22f * vowelRound;
      float tw = (13.0f + 8.0f * normSpk * nuance) * wShape;
      float th = (4.0f + 8.5f * normSpk) * hShape;
      speakW = approach(speakW, clampf(tw, 8.0f, isSingingMood ? 15.0f : 26.0f),
                        40.0f, dt);
      speakH = approach(speakH, clampf(th, 3.0f, 12.0f), 56.0f, dt);
      int mw = iround(speakW);
      int mh = iround(speakH);
      int myTalk =
          minI(53, myBase + iround(faceNow.mouthY) + maxI(0, (mh - 3) / 4));

      if (mh <= 3) {
        drawMouthShape(mxMouth, myTalk, mw, 2, faceNow.mouthCurve * 0.85f,
                       MOUTH_NORMAL);
      } else if (vowelRound > 0.50f && mh >= 6) {
        drawMouthShape(mxMouth, myTalk, mw, mh, 0.0f, MOUTH_NORMAL);
      } else if (faceNow.mouthCurve > 0.40f) {
        drawMouthShape(mxMouth, myTalk, mw, mh, faceNow.mouthCurve,
                       MOUTH_NORMAL);
      } else if (faceNow.mouthCurve < -0.40f) {
        drawMouthShape(mxMouth, myTalk, mw, mh, faceNow.mouthCurve,
                       MOUTH_NORMAL);
      } else {
        drawMouthShape(mxMouth, myTalk, mw, mh, 0.0f, MOUTH_NORMAL);
      }
    }
  } else if (cameo.active && cameo.mouthMode != 0) {
    if (cameo.mouthMode == 1 && rs.showMouth) {
      drawMouthShape(mx, myBase + 1, cameo.mouthW, cameo.mouthH,
                     cameo.mouthCurve, cameo.mouthStyle);
    }
    // mouthMode == 2 cleanly hides bottom mouth behind open book prop
  } else if (!isSingingMood && rs.showMouth && faceNow.mouthW > 3) {
    float gMorph = clampf(mouthMorphGain, 0.0f, 1.0f);
    int mwReact = iround(faceNow.mouthW);
    float mhEff = 2.0f + (faceNow.mouthH - 2.0f) * gMorph;
    float curveReact = faceNow.mouthCurve * gMorph;
    uint8_t styleDraw =
        (gMorph < 0.28f) ? (uint8_t)MOUTH_NORMAL : faceNow.mouthStyle;
    drawMouthShape(mxMouth, myBase + iround(faceNow.mouthY), mwReact,
                   iround(mhEff), curveReact, styleDraw);
  }
}


void drawBootMouth(int cx, int cy, int w, int h, float curve) {
  drawMouthShape(cx, cy, w, h, curve, MOUTH_NORMAL);
}