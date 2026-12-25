#pragma once
#include "core/CoreTypes.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include <stdint.h>

struct CameoPose {
  bool active = false;
  IdleCameoType type = CAMEO_NONE;
  uint32_t t = 0;
  uint32_t dur = 0;
  float weight = 0.0f;
  float gazeX = 0.0f;
  float gazeY = 0.0f;
  bool overrideGaze = false;
  float tilt = 0.0f;
  float offY = 0.0f;
  float offX = 0.0f;
  float scale = 1.0f;
  float eyePerk = 0.0f;
  float extraLidIn = 0.0f;
  float extraLidOut = 0.0f;
  float extraLidInR = -1.0f;
  float hRScale = 1.0f;
  float eyeConvergence = 0.0f;
  int8_t slantedCloseDir = 0; // 0=none, +px=\ / sneeze pinch, -px=/ \ stretch
  bool wideShockEyes = false;
  float closeAmtL = 0.0f; // 0..1 smooth squash into flat rectangular bar
  float closeAmtR = 0.0f;
  float blush = 0.0f;
  uint8_t mouthMode = 0; // 0=default, 1=oval/shape, 2=hide (book)
  uint8_t mouthStyle = MOUTH_NORMAL;
  int mouthW = 12;
  int mouthH = 3;
  float mouthCurve = 0.6f;
  float propLift = 0.0f;
  int slideY = 0;
  uint8_t bitesTaken = 0;
  bool showAfterSparkle = false;
  uint8_t festivalId = 0;
  uint16_t festivalProps = 0;
};

CameoPose computeCameoPose(Emotion em, uint32_t now);
void drawCameoProps(const CameoPose &cp, int mx, int myBase, int eyeLeftOuter,
                    int eyeRightOuter, int eyeTopL, int eyeTopR, int eyeBotR,
                    bool showMouth, uint32_t now);
void drawSlantedRectBar(int cx, int cy, int w, int thick, int innerDropPx,
                        bool isLeft);
void drawSingingMicSprite(int x, int y, bool mirrorRightHand);
void drawFlourishAt(uint32_t now, const FaceRenderState &rs);
