#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>

inline int faceMinI(int a, int b) { return a < b ? a : b; }
inline int faceMaxI(int a, int b) { return a > b ? a : b; }

void maskEyeLids(int x0, int x1, int top, int lidIn, int lidOut, bool isLeft);
void maskEyeCheek(int cx, int bot, int w, int cheek);

void drawEyeWithSkin(EyeSkin skin, Emotion emotion, PetMood pm, int cx, int cy,
                     int w, int h, int r, int lidIn, int lidOut, int cheek,
                     bool isLeft, bool glint);
void drawEye(int cx, int cy, int w, int h, int r, int lidIn, int lidOut,
             int cheek, bool isLeft, bool glint);
