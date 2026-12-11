#pragma once
#include "core/CoreTypes.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "face/FaceIdle.h"
#include "face/FaceRenderer.h"
#include "face/FaceScreens.h"
#include "face/FaceSkins.h"
#include <Arduino.h>
#include <atomic>

extern std::atomic<uint32_t> clockScreenUntil;
extern std::atomic<uint32_t> weatherScreenUntil;

void tickFace();
void updateFaceFrameRate();
void startUiDisplayTask();
