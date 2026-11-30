#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>

void drawEyeWithSkin(EyeSkin skin, Emotion emotion, PetMood pm, int cx, int cy,
                     int w, int h, int r, int lidIn, int lidOut, int cheek,
                     bool isLeft, bool glint);
void drawEye(int cx, int cy, int w, int h, int r, int lidIn, int lidOut,
             int cheek, bool isLeft, bool glint);