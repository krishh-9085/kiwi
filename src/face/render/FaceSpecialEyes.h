#pragma once
#include "core/CoreTypes.h"
#include "face/idle/FaceCameos.h"
#include "face/emotions/FaceExpressions.h"
#include <stdint.h>

void drawSleepingFace(uint32_t now);
void drawDizzySpiral(int cx, int cy, int maxR, uint32_t now, bool ccw);
void drawDeadKoEye(int cx, int cy, int w, int h);
void drawCoolSunglasses(int cxL, int cyL, int cxR, int cyR, int wL, int wR,
                        int hL, int hR, uint32_t now);
void renderEmotionBadges(const FaceRenderState &rs, const CameoPose &cameo,
                         bool isSingingMood, bool speechActive, float spkAmp,
                         bool singHandRight, int singMicSlideY, int mx,
                         int myBase, int cxL, int cxR, int cy, int cyL, int cyR,
                         int hL, int hR, int wL, int wR, int eyeLeftOuter,
                         int eyeRightOuter, int eyeTopL, int eyeTopR,
                         float cheekL, float cheekR, float soundLevel,
                         uint32_t now);
