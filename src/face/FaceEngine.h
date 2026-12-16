#pragma once
#include "core/CoreTypes.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/render/FaceRenderer.h"
#include "face/screens/FaceScreens.h"
#include "face/render/FaceSkins.h"
#include <Arduino.h>
#include <atomic>

extern std::atomic<uint32_t> clockScreenUntil;
extern std::atomic<uint32_t> weatherScreenUntil;

void tickFace();
void updateFaceFrameRate();
void startUiDisplayTask();
