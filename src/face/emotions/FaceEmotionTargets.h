#pragma once
#include "core/CoreTypes.h"

void setFaceUnlocked(float w, float h, float gap, float y, float r,
                     float lidIn, float lidOut, float cheek, float blush);
void blendFaceTargetsWithNeutral(float intensity);
void faceTargetsForEmotionUnlocked(Emotion e, PetMood pm);
