#pragma once
#include "core/CoreTypes.h"
#include "face/idle/FaceCameos.h"
#include "face/emotions/FaceExpressions.h"
#include <stdint.h>

void resetMouthSpeechState();
int calcMouthBottomExtent(int w, int h, float curve, uint8_t style);
void drawMouthShape(int cx, int cy, int w, int h, float curve, uint8_t style);
void renderMouthBlock(const FaceRenderState &rs, const CameoPose &cameo,
                      bool isSingingMood, bool speechActive, int mx, int myBase,
                      float mouthMorphGain, uint32_t now, float dt);
