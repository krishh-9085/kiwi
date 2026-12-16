#pragma once
#include "core/CoreTypes.h"
#include "face/emotions/FaceExpressions.h"
#include <stdint.h>

extern float s_spkAmpEye;
extern float s_spkStressEye;
extern float s_mouthMorphGain;

void initOrSnapFaceMotion(const FaceState &tgt);
void onEmotionMotionChange(Emotion em, uint32_t now);
void stepFaceMotion(const FaceRenderState &rs, float dt);
void stepFaceGaze(float tx, float ty, float dt);
void computeEmotionBodyOffset(const FaceRenderState &rs, uint32_t now,
                              bool redMot, bool speechActive,
                              float &offX, float &offY, float &sc);
