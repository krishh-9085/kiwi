#include "face/render/FaceSpecialEyes.h"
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
#include "ai/stt/AiSttService.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

static void drawQuestionMarkGlyph(int qx, int qy) {
  display.drawFastHLine(qx - 1, qy, 4, SSD1306_WHITE);
  display.drawPixel(qx - 2, qy + 1, SSD1306_WHITE);
  display.drawFastVLine(qx + 2, qy + 1, 2, SSD1306_WHITE);
  display.drawFastHLine(qx, qy + 3, 2, SSD1306_WHITE);
  display.drawFastVLine(qx, qy + 4, 2, SSD1306_WHITE);
  display.drawPixel(qx, qy + 7, SSD1306_WHITE);
}

// Custom clean vector Z renderer (crisp 1px small/medium, 2px bold bars for size >= 7)
void drawCrispZ(int x, int y, int size) {
  if (size < 3 || x < 0 || x + size > 128 || y < 0 || y + size > 64)
    return;
  if (size >= 7) {
    display.fillRect(x, y, size, 2, SSD1306_WHITE);
    display.fillRect(x, y + size - 2, size, 2, SSD1306_WHITE);
    display.drawLine(x + size - 1, y + 1, x, y + size - 2, SSD1306_WHITE);
    display.drawLine(x + size - 2, y + 1, x + 1, y + size - 2, SSD1306_WHITE);
  } else {
    display.drawFastHLine(x, y, size, SSD1306_WHITE);
    display.drawFastHLine(x, y + size - 1, size, SSD1306_WHITE);
    display.drawLine(x + size - 1, y, x, y + size - 1, SSD1306_WHITE);
  }
}

void drawSleepingFace(uint32_t now) {
  DisplayLockGuard displayGuard;
  if (!displayGuard.locked())
    return;
  display.clearDisplay();

  // 1. Organic, peaceful respiratory rhythm (3.8s period = ~16 breaths/min)
  // Asymmetric cycle: gentle inhale lift (38%), relaxed exhale settle (62%)
  static constexpr uint32_t kSleepCycleMs = 3800UL;
  uint32_t breathTime = now % kSleepCycleMs;
  float phase = (float)breathTime / (float)kSleepCycleMs;
  float breath;
  if (phase < 0.38f) {
    breath = sinf((phase / 0.38f) * HALF_PI_F); // 0.0 -> 1.0 inhale
  } else {
    breath = cosf(((phase - 0.38f) / 0.62f) * HALF_PI_F); // 1.0 -> 0.0 exhale
  }

  // Smooth chest/face elevation (0 to 2 pixels)
  int by = iround(breath * 2.0f);

  // 2. Subtle REM micro-flutter once per 11.4s (never jerky)
  int flutter = 0;
  if ((now % 11400UL < 160UL) && ((now / 45UL) & 1U)) {
    flutter = 1;
  }

  int sleepY = 30 + by - flutter;
  const int gapVal = 31;
  const int cL = 64 - gapVal; // 33
  const int cR = 64 + gapVal; // 95

  // 3. Flat sleeping eye bars scaled cleanly for 1.3" OLED
  const int SLEEP_W = 35;
  const int SLEEP_H = 3;
  const int SLEEP_R = 1;
  display.fillRoundRect(cL - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);
  display.fillRoundRect(cR - SLEEP_W / 2, sleepY - 1, SLEEP_W, SLEEP_H, SLEEP_R,
                        SSD1306_WHITE);

  // 4. Breath-synced relaxed sleep mouth (respects showMouth toggle)
  if (showMouth.load()) {
    int my = sleepY + 19;
    float puff = 0.0f;
    if (phase >= 0.38f) {
      float ex = (phase - 0.38f) / 0.62f; // 0..1 across exhale
      if (ex >= 0.08f && ex <= 0.78f) {
        puff = sinf(((ex - 0.08f) / 0.70f) * PI_F);
      }
    }
    if (puff < 0.25f) {
      // Calm resting dash line
      display.drawFastHLine(61, my, 6, SSD1306_WHITE);
    } else if (puff < 0.65f) {
      // Gentle transition into tiny soft puff oval (4x3)
      display.drawRoundRect(62, my - 1, 4, 3, 1, SSD1306_WHITE);
    } else {
      // Peak soft exhale sigh puff (5x4)
      display.drawRoundRect(61, my - 2, 5, 4, 1, SSD1306_WHITE);
    }
  }

  // 5. Occasional anime teardrop sleep nose-bubble (every 4th breath = ~15.2s)
  uint32_t bubbleCycle = now % (kSleepCycleMs * 4UL);
  if (bubbleCycle >= 1500UL && bubbleCycle < 5150UL) {
    uint32_t bt = bubbleCycle - 1500UL;
    int anchorX = 64;
    int anchorY = sleepY + 5;
    if (bt < 3350UL) {
      int rad = 2;
      if (bt < 900UL) {
        float inf = (float)bt / 900.0f;
        rad = 2 + iround(inf * 3.0f);
      } else {
        float throb = sinf(((float)(bt - 900UL) / (float)kSleepCycleMs) * PI_F * 2.0f);
        rad = 5 + (throb < -0.45f ? -1 : 0);
      }
      // Teardrop bulb offset down-right from pointed nose tip (anchorX, anchorY)
      int bx = anchorX + rad + 1;
      int byB = anchorY + rad;
      int tMaj = (rad == 5) ? 4 : (rad >= 3 ? rad - 1 : 1);
      int tMin = (rad == 5) ? 3 : tMaj;
      display.fillCircle(bx, byB, rad, SSD1306_BLACK);
      display.drawCircle(bx, byB, rad, SSD1306_WHITE);
      display.fillTriangle(anchorX, anchorY, bx + tMaj, byB - tMin,
                           bx - tMin, byB + tMaj, SSD1306_BLACK);
      display.drawLine(anchorX, anchorY, bx + tMaj, byB - tMin, SSD1306_WHITE);
      display.drawLine(anchorX, anchorY, bx - tMin, byB + tMaj, SSD1306_WHITE);
      if (rad >= 4) {
        display.drawPixel(bx + 1, byB + 2, SSD1306_WHITE);
        display.drawPixel(bx + 2, byB + 1, SSD1306_WHITE);
      }
    } else {
      // Cute 300ms pop burst before vanishing
      int px = anchorX + 6;
      int py = anchorY + 5;
      int dOut = (bt < 3500UL) ? 4 : 6;
      display.drawLine(px - dOut, py - dOut, px - dOut + 1, py - dOut + 1, SSD1306_WHITE);
      display.drawLine(px + dOut, py - dOut, px + dOut - 1, py - dOut + 1, SSD1306_WHITE);
      display.drawLine(px - dOut, py + dOut, px - dOut + 1, py + dOut - 1, SSD1306_WHITE);
      display.drawLine(px + dOut, py + dOut, px + dOut - 1, py + dOut - 1, SSD1306_WHITE);
    }
  }

  // 6. Three non-overlapping staggered z -> z -> Z glyphs synced with exhale
  static const uint32_t kZSpawnMs[3] = {1350UL, 2100UL, 2850UL};
  static constexpr uint32_t kZLifeMs = 2250UL;
  for (int i = 0; i < 3; i++) {
    uint32_t age = (breathTime + kSleepCycleMs - kZSpawnMs[i]) % kSleepCycleMs;
    if (age >= kZLifeMs)
      continue;
    float zp = (float)age / (float)kZLifeMs; // 0.0 -> 1.0

    int sz = 4;
    if (zp < 0.28f) {
      sz = 4;
    } else if (zp < 0.58f) {
      sz = 6;
    } else if (zp < 0.88f) {
      sz = 7;
    } else if (zp < 0.94f) {
      sz = 5; // Soft shrink-out dissolve
    } else {
      sz = 4;
    }

    float sway = sinf(zp * PI_F * 2.0f) * 1.2f;
    int zx = 86 + iround(zp * 30.0f + sway);
    int zy = 23 - iround(zp * 21.0f);

    if (zy >= 1 && zy + sz <= 64 && zx >= 0 && zx + sz <= 128) {
      drawCrispZ(zx, zy, sz);
    }
  }

  display.setTextSize(1);
  presentDisplay();
}

// ---------------------------------------------------------------------------

void drawCoolSunglasses(int cxL, int cyL, int cxR, int cyR, int wL,
                               int wR, int hL, int hR, uint32_t now) {
  int lw = maxI(16, wL);
  int rw = maxI(16, wR);
  int lh = iround(clampf((float)hL, 10.0f, 26.0f));
  int rh = iround(clampf((float)hR, 10.0f, 26.0f));
  int lx0 = cxL - lw / 2;
  int ly0 = cyL - lh / 2;
  int rx0 = cxR - rw / 2;
  int ry0 = cyR - rh / 2;

  auto drawShadeLens = [&](int x0, int y0, int w, int h, bool isLeft) {
    // Wayfarer outer shell: wider top browline wing + rounded lower cheek rim
    int wingL = isLeft ? 2 : 0;
    int wingR = isLeft ? 0 : 2;
    display.fillRoundRect(x0 - wingL, y0, w + wingL + wingR, 6, 2,
                          SSD1306_WHITE);
    display.fillRoundRect(x0, y0 + 2, w, h - 2, 6, SSD1306_WHITE);
    // Dark tinted inner lens with bold top brow rim
    display.fillRoundRect(x0 + 2, y0 + 4, w - 4, h - 6, 4, SSD1306_BLACK);
    // Crisp specular brow rim accent
    display.drawFastHLine(x0 + 4, y0 + 5, maxI(4, w - 10), SSD1306_WHITE);
  };
  drawShadeLens(lx0, ly0, lw, lh, true);
  drawShadeLens(rx0, ry0, rw, rh, false);

  // Solid upper nose bridge + beveled temple arms
  int bridgeX = lx0 + lw - 1;
  int bridgeW = (rx0 + 1) - bridgeX;
  if (bridgeW > 0) {
    display.fillRoundRect(bridgeX - 1, minI(ly0, ry0) + 2, bridgeW + 2, 4, 1,
                          SSD1306_WHITE);
  }
  display.fillRoundRect(maxI(0, lx0 - 8), ly0 + 1, 7, 3, 1, SSD1306_WHITE);
  display.fillRoundRect(minI(SCREEN_WIDTH - 7, rx0 + rw + 1), ry0 + 1, 7, 3, 1,
                        SSD1306_WHITE);

  // Dual parallel diagonal shine sweep across both lenses
  float phase = (float)(now % 2600UL) / 2600.0f;
  int sweep = (phase < 0.48f) ? iround((phase / 0.48f) * (lw - 12)) : -99;
  auto drawLensGlare = [&](int x0, int y0, int w, int h, int sx) {
    int topY = y0 + 6;
    int botY = y0 + h - 4;
    if (sx + 6 < x0 + w - 3) {
      display.drawLine(sx, botY, sx + 5, topY, SSD1306_WHITE);
      display.drawLine(sx + 1, botY, sx + 6, topY, SSD1306_WHITE);
    }
    if (sx + 9 < x0 + w - 3) {
      display.drawLine(sx + 4, botY, sx + 8, topY + 2, SSD1306_WHITE);
    }
  };
  if (sweep >= 0) {
    drawLensGlare(lx0, ly0, lw, lh, lx0 + 4 + sweep);
    drawLensGlare(rx0, ry0, rw, rh, rx0 + 4 + sweep);
  } else {
    drawLensGlare(lx0, ly0, lw, lh, lx0 + 6);
    drawLensGlare(rx0, ry0, rw, rh, rx0 + 6);
  }
}


void renderEmotionBadges(const FaceRenderState &rs,
                                const CameoPose &cameo, bool isSingingMood,
                                bool speechActive, float spkAmp,
                                bool singHandRight, int singMicSlideY, int mx,
                                int myBase, int cxL, int cxR, int cy, int cyL,
                                int cyR, int hL, int hR, int wL, int wR,
                                int eyeLeftOuter, int eyeRightOuter,
                                int eyeTopL, int eyeTopR, float cheekL,
                                float cheekR, float soundLevel, uint32_t now) {
  {
    // -----------------------------------------------------------------------
    // MINIMAL & MODERN VOICE DOTS (Google / Siri / ChatGPT style):
    // 4 smooth rounded capsules anchored to mouth (mx, myBase), calm in
    // silence, sqrt perceptual curve, continuous dt phase, smooth in/out.
    // -----------------------------------------------------------------------
    static uint32_t s_listenLastAt = 0;
    static float s_listenPhase = 0.0f;
    static float s_listenBreathPhase = 0.0f;
    static float s_listenSpeed = 9.0f;
    static float s_listenLevel = 0.0f;
    static float s_listenScale = 0.0f;

    float dt = (s_listenLastAt == 0)
                   ? 0.016f
                   : clampf((float)(now - s_listenLastAt) * 0.001f, 0.001f, 0.08f);
    s_listenLastAt = now;

    bool isListening = (rs.emotion == EMOTION_LISTENING);
    if (isListening) {
      // Scale in over ~90ms
      s_listenScale = clampf(s_listenScale + dt / 0.090f, 0.0f, 1.0f);
    } else {
      // Shrink out over ~120ms into mouth before disappearing
      s_listenScale = clampf(s_listenScale - dt / 0.120f, 0.0f, 1.0f);
    }

    if (s_listenScale > 0.01f) {
      bool connecting = isListening && sttConnecting.load();
      float liveMic = isListening ? fmaxf(soundLevel, soundLevelGetListening()) : 0.0f;
      bool locked = isListening && soundLevelIsSpeechLocked();

      // Perceptual sqrt curve: normal ~13px, loud reaches 16px cap, quiet clearly moves
      float targetLvl = 12.0f * sqrtf(clampf(liveMic * 2.2f, 0.0f, 1.0f));
      if (!locked) {
        targetLvl *= 0.65f;
      }
      // Keep dots visibly travelling during cold STT TLS handshake instead of level 0
      if (connecting && targetLvl < 4.2f) {
        targetLvl = 4.2f; // ~0.35 of full (12.0f) connecting wave
      }

      // Time-based asymmetric smoothing: attack ~35ms, decay ~80ms
      float tau = (targetLvl > s_listenLevel) ? 0.035f : 0.080f;
      float alpha = 1.0f - expf(-dt / tau);
      s_listenLevel += (targetLvl - s_listenLevel) * alpha;
      if (s_listenLevel < 0.02f) {
        s_listenLevel = 0.0f;
      }

      // Continuous phase accumulation (no phase jump on lock toggle)
      float targetSpeed = locked ? 11.0f : 9.0f;
      s_listenSpeed += (targetSpeed - s_listenSpeed) * (1.0f - expf(-dt / 0.080f));
      s_listenPhase += dt * s_listenSpeed;
      if (s_listenPhase > 628.3185f) {
        s_listenPhase -= 628.3185f;
      }
      // Gentle ~2s breathing phase for calm silence
      s_listenBreathPhase += dt * 3.1415926f;
      if (s_listenBreathPhase > 628.3185f) {
        s_listenBreathPhase -= 628.3185f;
      }

      static const int kDotOffX[4] = {-14, -6, 2, 10};
      static const float kDotWeight[4] = {0.75f, 1.00f, 1.00f, 0.75f};
      const int anchorY = myBase + 3;
      const float breath = 0.5f + 0.5f * sinf(s_listenBreathPhase); // 0..1 over ~2s

      for (int i = 0; i < 4; i++) {
        float wave = 0.5f + 0.5f * sinf(s_listenPhase - (float)i * 1.05f);
        float amp = s_listenLevel * kDotWeight[i];
        float rawH = 3.5f + (s_listenLevel < 0.35f ? breath * 1.0f : (0.30f + 0.70f * wave) * amp);
        int dotH = iround(rawH * s_listenScale);
        if (dotH < 1)
          continue;
        if (dotH > 16)
          dotH = 16;
        int rx = mx + kDotOffX[i];
        int ry = anchorY - dotH / 2;
        display.fillRoundRect(rx, ry, 4, dotH, 2, SSD1306_WHITE);
      }
    } else if (!isListening) {
      s_listenLevel = 0.0f;
      s_listenSpeed = 9.0f;
    }
  }

  if (rs.emotion == EMOTION_ERROR && !eyeBlinking) {
    if (((now / 260) & 1) == 0 && hL > 12) {
      // Draw bold high-contrast '!' badge in center between eyes so it pops on
      // all 5 skins
      display.fillRoundRect(60, cy - 8, 8, 15, 2, SSD1306_BLACK);
      display.drawRoundRect(60, cy - 8, 8, 15, 2, SSD1306_WHITE);
      display.fillRect(63, cy - 5, 2, 5, SSD1306_WHITE);
      display.fillRect(63, cy + 2, 2, 2, SSD1306_WHITE);
    }
  }

  auto placeTopRightBadge = [&](int halfW, int badgeH, int prefY, int &outX,
                                int &outY) -> bool {
    outX = maxI(118, minI(127 - halfW, eyeRightOuter + halfW + 2));
    outY = maxI(1, prefY);
    if (outX - halfW <= eyeRightOuter + 1 && outY + badgeH >= eyeTopR) {
      int aboveY = eyeTopR - badgeH - 2;
      if (aboveY >= 1) {
        outY = aboveY;
      } else if (outX - halfW <= eyeRightOuter) {
        return false; // Skip drawing over eye when pressed into top-right corner
      }
    }
    return true;
  };

  if (rs.emotion == EMOTION_EVIL) {
    int baseL = maxI(9, eyeTopL - 1);
    int baseR = maxI(9, eyeTopR - 1);
    display.fillTriangle(cxL - 10, baseL, cxL - 16, maxI(1, baseL - 8),
                         cxL - 4, baseL, SSD1306_WHITE);
    display.fillTriangle(cxR + 4, baseR, cxR + 16, maxI(1, baseR - 8),
                         cxR + 10, baseR, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_CRYING) {
    int baseY_L = cyL + maxI(6, hL / 2 - iround(cheekL) / 2);
    int baseY_R = cyR + maxI(6, hR / 2 - iround(cheekR) / 2);
    int fallSpan = 14;
    int tearL = (int)((now / 48UL) % (uint32_t)fallSpan);
    int tearR = (tearL + fallSpan / 2) % fallSpan;
    int dropXL = cxL - maxI(4, wL / 5);
    int dropXR = cxR + maxI(4, wR / 5);
    int dropYL = minI(60, baseY_L + 1 + tearL);
    int dropYR = minI(60, baseY_R + 1 + tearR);
    // Crisp glistening tear well + falling 2px teardrop from both eyes
    display.drawFastHLine(dropXL - 2, baseY_L, 5, SSD1306_WHITE);
    display.drawFastHLine(dropXR - 2, baseY_R, 5, SSD1306_WHITE);
    display.fillRoundRect(dropXL - 1, dropYL, 3, (tearL > 10) ? 3 : 4, 1,
                          SSD1306_WHITE);
    display.fillRoundRect(dropXR - 1, dropYR, 3, (tearR > 10) ? 3 : 4, 1,
                          SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_HEARTS) {
    int hYL = maxI(1, 5 + iround(swing(now, 650.0f) * 2.0f));
    int hYR = maxI(1, 5 + iround(swing(now + 325UL, 650.0f) * 2.0f));
    int lx = maxI(1, minI(3, eyeLeftOuter - 9));
    int rx = minI(120, maxI(118, eyeRightOuter + 2));
    if (lx + 6 < eyeLeftOuter)
      display.drawBitmap(lx, hYL, heartBmp, 7, 6, SSD1306_WHITE);
    if (rx > eyeRightOuter)
      display.drawBitmap(rx, hYR, heartBmp, 7, 6, SSD1306_WHITE);
  }

  if (isSingingMood) {
    // Big EMO-style mic head stays centered at lips area (y ~ 36..52 -> hy=45),
    // while Left <-> Right hand swaps smoothly every phrase and bobs to beat.
    int micBob = speechActive
                     ? -iround(clampf(spkAmp * 9.0f, 0.0f, 3.0f))
                     : iround(swing(now, 280.0f) * 1.2f);
    int micSwayX = iround(swing(now, 640.0f) * 1.5f);
    int micBaseX = singHandRight ? 56 : 42; // keeps mic ball centered at x=64
    int micX = micBaseX + micSwayX;
    int micY = 36 + micBob + singMicSlideY;
    if (micY < SCREEN_HEIGHT - 1) {
      drawSingingMicSprite(micX, micY, singHandRight);
    }
  }

  if (cameo.active) {
    drawCameoProps(cameo, mx, myBase, eyeLeftOuter, eyeRightOuter, eyeTopL,
                   eyeTopR, cyR + hR / 2, rs.showMouth, now);
  }

  if (rs.emotion == EMOTION_NERVOUS) {
    int swX = 0, swY = 0;
    if (placeTopRightBadge(3, 7, 5 + iround(swing(now, 200.0f) * 2.0f), swX,
                           swY)) {
      display.fillCircle(swX, swY + 4, 2, SSD1306_WHITE);
      display.drawFastVLine(swX, swY, 3, SSD1306_WHITE);
      display.drawPixel(swX - 1, swY + 2, SSD1306_WHITE);
      display.drawPixel(swX + 1, swY + 2, SSD1306_WHITE);
    }
  }

  // Side/top star & sparkle glyphs removed across all emotions (excited, proud, smug, dizzy)
  if ((rs.emotion == EMOTION_CURIOUS || rs.emotion == EMOTION_CONFUSED) &&
      !eyeBlinking) {
    int qx = 0, qy = 0;
    float period = (rs.emotion == EMOTION_CONFUSED) ? 240.0f : 420.0f;
    float amp = (rs.emotion == EMOTION_CONFUSED) ? 2.0f : 1.5f;
    int baseY = (rs.emotion == EMOTION_CONFUSED) ? 3 : 2;
    if (placeTopRightBadge(3, 8, baseY + iround(swing(now, period) * amp), qx,
                           qy)) {
      drawQuestionMarkGlyph(qx, qy);
    }
  }

  if (rs.emotion == EMOTION_ANGRY) {
    int ax = 0, ay0 = 0;
    if (placeTopRightBadge(4, 7, 2, ax, ay0)) {
      int ay = ay0 + 3;
      bool big = (((now / 260UL) & 1) == 0);
      int rOff = big ? 3 : 2;
      display.drawFastHLine(ax - rOff, ay - 1, 2, SSD1306_WHITE);
      display.drawFastVLine(ax - 1, ay - rOff, 2, SSD1306_WHITE);
      display.drawFastHLine(ax + 1, ay + 1, 2, SSD1306_WHITE);
      display.drawFastVLine(ax + 1, ay + 1, 2, SSD1306_WHITE);
      if (big) {
        display.drawPixel(ax - 2, ay + 2, SSD1306_WHITE);
        display.drawPixel(ax + 2, ay - 2, SSD1306_WHITE);
      }
    }
  }

  if (rs.emotion == EMOTION_SURPRISED &&
      (uint32_t)(now - rs.emotionStartedAt) < 550UL) {
    display.drawLine(1, 4, 5, 7, SSD1306_WHITE);
    display.drawLine(2, 10, 6, 11, SSD1306_WHITE);
    display.drawLine(126, 4, 122, 7, SSD1306_WHITE);
    display.drawLine(125, 10, 121, 11, SSD1306_WHITE);
  }

  if (rs.emotion == EMOTION_PARTY) {
    if (((now / 150) % 2) == 0) {
      display.fillRect(3, 8, 2, 2, SSD1306_WHITE);
      display.fillRect(123, 10, 2, 2, SSD1306_WHITE);
      display.fillRect(58, 5, 2, 2, SSD1306_WHITE);
      display.fillRect(68, 13, 2, 2, SSD1306_WHITE);
    } else {
      display.fillRect(2, 16, 2, 2, SSD1306_WHITE);
      display.fillRect(124, 18, 2, 2, SSD1306_WHITE);
      display.fillRect(63, 7, 2, 2, SSD1306_WHITE);
      display.fillRect(59, 15, 2, 2, SSD1306_WHITE);
    }
  }

  drawFlourishAt(now, rs);
}

