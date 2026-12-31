#include "face/render/FaceRenderer.h"
#include "face/idle/FaceCameos.h"
#include "face/core/FaceMath.h"
#include "face/render/FaceMouth.h"
#include "face/render/FaceSpecialEyes.h"
#include "face/core/SpringValue.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/core/FaceMath.h"
#include "face/render/FaceSkins.h"
#include "face/screens/FaceScreens.h"
#include "face/emotions/MoodState.h"
#include "face/core/Noise1D.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/touch/TouchController.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <math.h>

// Q15 fixed-point dual-harmonic organic breathing (sin(wt) +
// 0.15*sin(2.3wt+phi))
#include "face/render/FaceMotion.h"


// ---------------------------------------------------------------------------
// Face state integration
// ---------------------------------------------------------------------------
static uint32_t lastRenderAt = 0;
static EyeSkin lastEyeSkin = SKIN_KIWI;

static float headLagX = 0.0f, headLagY = 0.0f;
static uint32_t speakNextSaccadeAt = 0;
static float speakGazeTgtX = 0.0f;
static float speakGazeTgtY = -1.2f;
static bool speakLookingAtUser = true;
static float s_animOffX = 0.0f, s_animOffY = 0.0f, s_animSc = 1.0f;
static float s_animTilt = 0.0f;

// Once-per-frame smoothed touch-hold pupil dip->dilate state (shared by both eyes)
static float s_holdScale = 1.0f;
static float s_holdDip = 0.0f;
static float s_holdGrow = 0.0f;
static bool s_holdActive = false;
static bool s_holdDipDone = false;
static uint32_t s_holdStartAt = 0;
static float s_holdDipEndProg = 0.0f;
static bool s_holdFullLatched = false;
static uint32_t s_holdSmileUntil = 0;

float getFaceHoldScale() { return s_holdScale; }
float getFaceHoldDip() { return s_holdDip; }
float getFaceHoldGrow() { return s_holdGrow; }

float getFaceHoldSmileAmount(uint32_t now) {
  if (s_holdSmileUntil == 0)
    return 0.0f;
  int32_t rem = (int32_t)(s_holdSmileUntil - now);
  if (rem <= 0) {
    s_holdSmileUntil = 0;
    return 0.0f;
  }
  return clampf((float)rem / 350.0f, 0.0f, 1.0f);
}

void drawFace(float soundLevel) {
  if (!oledOK)
    return;
  uint32_t infoUntil = bootInfoUntil.load();
  if (infoUntil != 0 && (int32_t)(millis() - infoUntil) < 0)
    return;
  DisplayLockGuard displayGuard;
  if (!displayGuard.locked())
    return;
  uint32_t now = millis();
  if (!isfinite(soundLevel))
    soundLevel = 0.0f;

  FaceRenderState rs;
  if (!faceStateSnapshot(rs))
    return;

  bool speechActive = isSpeechPlaying();
  float eyeOffset = 0.0f;

  static uint32_t s_spkExprNextAt = 0;
  static uint8_t s_spkExprIdx = 0;
  static float s_spkScaleL = 1.0f, s_spkScaleR = 1.0f;
  static float s_spkLidL = 0.0f, s_spkLidR = 0.0f;
  static float s_spkCheekL = 0.0f, s_spkCheekR = 0.0f;
  static float s_spkExprTilt = 0.0f;

  bool skinChanged = false;
  if (lastEyeSkin != rs.skin) {
    skinChanged = true;
    lastEyeSkin = rs.skin;
  }

  float dt =
      (lastRenderAt == 0) ? 0.033f : (float)(now - lastRenderAt) / 1000.0f;
  lastRenderAt = now;
  dt = clampf(dt, 0.001f, 0.08f);

  // Update touch-hold pupil dip->dilate once per frame (never per eye).
  {
    float rawProg = clampf(getTopTouchHoldProgress(), 0.0f, 1.0f);
    float targetScale = 1.0f;
    float targetDip = 0.0f;
    float targetGrow = 0.0f;
    float tau = 0.180f;

    if (rawProg > 0.0f) {
      if (!s_holdActive) {
        s_holdActive = true;
        s_holdStartAt = now;
        s_holdDipDone = false;
        s_holdDipEndProg = 0.0f;
        s_holdFullLatched = false;
      }
      uint32_t elapsed = (uint32_t)(now - s_holdStartAt);
      if (elapsed < 200UL) {
        // Time-based DIP phase: crisp shrink to 0.60 within ~120ms, hold to 200ms
        targetScale = 0.60f;
        targetDip = 1.0f;
        targetGrow = 0.0f;
        tau = 0.040f;
      } else {
        // GROW phase: remap remaining progress after dip end to 0..1
        if (!s_holdDipDone) {
          s_holdDipDone = true;
          s_holdDipEndProg = clampf(rawProg, 0.0f, 0.99f);
        }
        float denom = fmaxf(0.01f, 1.0f - s_holdDipEndProg);
        float growT = clampf((rawProg - s_holdDipEndProg) / denom, 0.0f, 1.0f);
        float e = (growT > 0.0f) ? powf(growT, 0.85f) : 0.0f;
        targetScale = 0.60f + 0.78f * e; // 0.60 -> 1.38
        targetDip = 0.0f;
        targetGrow = e;
        tau = 0.050f;
      }

      if (rawProg >= 0.999f && !s_holdFullLatched) {
        s_holdFullLatched = true;
        triggerTouchBlink(now);
        s_holdSmileUntil = now + 350UL;
      }
    } else {
      s_holdActive = false;
      s_holdDipDone = false;
      s_holdDipEndProg = 0.0f;
      s_holdFullLatched = false;
    }

    float k = 1.0f - expf(-dt / tau);
    s_holdScale += (targetScale - s_holdScale) * k;
    s_holdDip += (targetDip - s_holdDip) * k;
    s_holdGrow += (targetGrow - s_holdGrow) * k;
    if (rawProg <= 0.0f) {
      if (fabsf(s_holdScale - 1.0f) < 0.008f)
        s_holdScale = 1.0f;
      if (s_holdDip < 0.01f)
        s_holdDip = 0.0f;
      if (s_holdGrow < 0.01f)
        s_holdGrow = 0.0f;
    }
  }

  static bool s_snapped = false;
  if (rs.tweenMs <= 0 || skinChanged) {
    faceNow = rs.tgt;
    initOrSnapFaceMotion(rs.tgt);
    if (skinChanged || !s_snapped) {
      resetMouthSpeechState();
      s_spkExprNextAt = 0;
      s_spkExprIdx = 0;
      s_spkScaleL = s_spkScaleR = 1.0f;
      s_spkLidL = s_spkLidR = 0.0f;
      s_spkCheekL = s_spkCheekR = 0.0f;
      s_spkExprTilt = 0.0f;
      s_snapped = true;
    }
  } else {
    s_snapped = false;
    onEmotionMotionChange(rs.emotion, now);
    float effTweenMs = (rs.emotion == EMOTION_LISTENING && rs.tweenMs > 110)
                           ? 110.0f
                           : (float)rs.tweenMs;
    float speedScale = clampf(220.0f / effTweenMs, 0.35f, 2.5f);
    stepFaceMotion(rs, clampf(dt * speedScale, 0.001f, 0.09f));
  }

  if (rs.emotion == EMOTION_SLEEPING) {
    drawSleepingFace(now);
    return;
  }

  // ---- Dynamic Singing Choreography (EMO-style: open <-> happy close eyes, big center mic switching Left <-> Right hand, NO lips)
  bool isSingingMood = (rs.emotion == EMOTION_SINGING);
  bool singHandRight = false;
  float singCloseAmt = 0.0f;
  int singMicSlideY = 0;
  if (isSingingMood) {
    uint32_t singElapsed = (uint32_t)(now - rs.emotionStartedAt);
    const uint32_t HAND_PERIOD = 4400UL;
    singHandRight = ((singElapsed / HAND_PERIOD) & 1) == 1;
    uint32_t singLocalT = singElapsed % HAND_PERIOD;

    // Smooth slide-in (0..240ms) and slide-out (4160..4400ms) for hand swap
    if (singLocalT < 240UL) {
      float p = 1.0f - (float)singLocalT / 240.0f;
      singMicSlideY = iround(p * p * 28.0f);
    } else if (singLocalT > HAND_PERIOD - 240UL) {
      float p = (float)(singLocalT - (HAND_PERIOD - 240UL)) / 240.0f;
      singMicSlideY = iround(p * p * 28.0f);
    }

    // Smooth Eyes Open <-> Happy Closed Singing Eyes (no abrupt snapping)
    if (singLocalT >= 1600UL && singLocalT < 3400UL) {
      if (singLocalT < 1950UL) {
        float u = (float)(singLocalT - 1600UL) / 350.0f;
        singCloseAmt = u * u * (3.0f - 2.0f * u);
      } else if (singLocalT < 3050UL) {
        singCloseAmt = 1.0f;
      } else {
        float u = (float)(3400UL - singLocalT) / 350.0f;
        singCloseAmt = u * u * (3.0f - 2.0f * u);
      }
    }
  }

  // ---- Living-Pet Idle Cameo Choreography -------------------------------
  CameoPose cameo = computeCameoPose(rs.emotion, now);

  // ---- Gaze -------------------------------------------------------------
  float tx = rs.gazeTgtX, ty = rs.gazeTgtY;
  if (!isfinite(tx))
    tx = 0.0f;
  if (!isfinite(ty))
    ty = 0.0f;
  bool speechGazeActive = (rs.emotion == EMOTION_SPEAKING) ||
                          (isSpeechPlaying() && !rs.tgt.gazeLock);

  float spkAmp = speechActive ? getSpeechAmplitude() : 0.0f;
  float spkStress = speechActive ? getSpeechStress() : 0.0f;
  // Keep fast amplitude on mouth lip-sync, while heavily damping eye envelope
  // so eyes stay calm and grounded instead of shaking on every syllable.
  s_spkAmpEye = approachK(s_spkAmpEye, spkAmp, 1.0f - expf(-5.5f * dt));
  s_spkStressEye =
      approachK(s_spkStressEye, spkStress,
                1.0f - expf((spkStress > s_spkStressEye ? -7.0f : -3.2f) * dt));

  float spkTilt = 0.0f;
  float spkEyePerk = 0.0f;
  if (isSingingMood) {
    spkTilt = swing(now, 320.0f) * 1.4f;
  } else if (cameo.active) {
    spkTilt = cameo.tilt;
  } else if (rs.emotion == EMOTION_DIZZY) {
    spkTilt = swing(now, 180.0f) * 2.2f;
  }

  const bool allowTalkMicroExpr =
      !reducedMotionEnabled.load() && !cameo.active && !isSingingMood &&
      (speechActive || rs.emotion == EMOTION_SPEAKING) &&
      (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_IDLE ||
       rs.emotion == EMOTION_HAPPY || rs.emotion == EMOTION_CURIOUS);
  {
    float tgtScaleL = 1.0f, tgtScaleR = 1.0f;
    float tgtLidL = 0.0f, tgtLidR = 0.0f;
    float tgtCheekL = 0.0f, tgtCheekR = 0.0f;
    float tgtExprTilt = 0.0f;
    if (allowTalkMicroExpr) {
      if (s_spkExprNextAt == 0 || (int32_t)(now - s_spkExprNextAt) >= 0) {
        s_spkExprIdx = (uint8_t)((s_spkExprIdx + 1 + random(0, 3)) % 5);
        s_spkExprNextAt = now + 1400UL + (uint32_t)random(0, 1400);
      }
      switch (s_spkExprIdx) {
      case 1: // One eye softly squinted, other attentive ("ek choti ek badi")
        tgtScaleL = 0.80f;
        tgtScaleR = 1.05f;
        tgtLidL = 2.5f;
        tgtCheekL = 1.5f;
        tgtExprTilt = -1.1f;
        break;
      case 2: // Gentle earnest squint on both eyes
        tgtScaleL = 0.84f;
        tgtScaleR = 0.84f;
        tgtLidL = 2.0f;
        tgtLidR = 2.0f;
        tgtCheekL = 2.2f;
        tgtCheekR = 2.2f;
        break;
      case 3: // Opposite asymmetric squint (right slightly smaller, left open)
        tgtScaleL = 1.06f;
        tgtScaleR = 0.78f;
        tgtLidR = 2.8f;
        tgtCheekR = 1.5f;
        tgtExprTilt = 1.1f;
        break;
      case 4: // Lightly engaged / soft cheek lift
        tgtScaleL = 0.96f;
        tgtScaleR = 0.96f;
        tgtCheekL = 1.8f;
        tgtCheekR = 1.8f;
        break;
      case 0:
      default:
        break;
      }
    } else {
      s_spkExprNextAt = 0;
    }
    const float kExpr = 1.0f - expf(-5.0f * dt);
    s_spkScaleL = approachK(s_spkScaleL, tgtScaleL, kExpr);
    s_spkScaleR = approachK(s_spkScaleR, tgtScaleR, kExpr);
    s_spkLidL = approachK(s_spkLidL, tgtLidL, kExpr);
    s_spkLidR = approachK(s_spkLidR, tgtLidR, kExpr);
    s_spkCheekL = approachK(s_spkCheekL, tgtCheekL, kExpr);
    s_spkCheekR = approachK(s_spkCheekR, tgtCheekR, kExpr);
    s_spkExprTilt = approachK(s_spkExprTilt, tgtExprTilt, kExpr);
  }

  if (speechActive || rs.emotion == EMOTION_SPEAKING) {
    if (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_HAPPY ||
        rs.emotion == EMOTION_EXCITED || rs.emotion == EMOTION_PROUD ||
        rs.emotion == EMOTION_CURIOUS || rs.emotion == EMOTION_CUTE) {
      spkTilt = swing(now, 3600.0f) * 0.75f + s_spkExprTilt;
    }
    if (s_spkStressEye > 0.18f) {
      spkEyePerk = clampf((s_spkStressEye - 0.18f) * 1.1f, 0.0f, 0.8f);
    }
  }

  if (rs.tgt.gazeLock) {
    tx = isfinite(rs.tgt.lockX) ? rs.tgt.lockX : 0.0f;
    ty = isfinite(rs.tgt.lockY) ? rs.tgt.lockY : 0.0f;
  } else if (rs.emotion != EMOTION_THINKING &&
             rs.emotion != EMOTION_LISTENING && !speechGazeActive) {
    tx += gazeMicroX; // involuntary micro-saccades
    ty += gazeMicroY;
  }
  // Track thinking -> speaking exit for brief center gaze + small nod (no hard cut)
  static Emotion s_prevRenderEm = EMOTION_IDLE;
  static uint32_t s_exitNodUntil = 0;
  static ThinkMood s_lastThinkMood = THINK_RECALL;
  static uint32_t s_thinkNextSaccadeAt = 0;
  static float s_thinkFixX = 0.0f;
  static float s_thinkFixY = 0.0f;
  static uint8_t s_thinkSaccadeStep = 0;

  if (rs.emotion == EMOTION_THINKING) {
    maybeMorphThinkMood(now);
  }
  if (s_prevRenderEm == EMOTION_THINKING && rs.emotion == EMOTION_SPEAKING) {
    s_exitNodUntil = now + 220UL;
    tx = 0.0f;
    ty = 0.0f;
  }
  if (rs.emotion == EMOTION_THINKING) {
    bool enteredOrMorphed = (s_prevRenderEm != EMOTION_THINKING) ||
                            (rs.thinkMood != s_lastThinkMood);
    s_lastThinkMood = rs.thinkMood;
    if (enteredOrMorphed || (int32_t)(now - s_thinkNextSaccadeAt) >= 0) {
      s_thinkSaccadeStep++;
      uint32_t holdMs = (uint32_t)random(700, 1401);
      float jitX = (float)random(-7, 8) * 0.1f;
      float jitY = (float)random(-5, 6) * 0.1f;
      switch (rs.thinkMood) {
      case THINK_RECALL:
        // Gaze up-left (memory recall)
        s_thinkFixX = -3.8f + jitX;
        s_thinkFixY = -4.2f + jitY;
        break;
      case THINK_IMAGINE:
        // Gaze up-right (imagination)
        s_thinkFixX = 3.8f + jitX;
        s_thinkFixY = -4.0f + jitY;
        break;
      case THINK_CALCULATE:
        // Gaze up scanning left-right (saccades)
        s_thinkFixX = (s_thinkSaccadeStep & 1) ? -4.6f : 4.6f;
        s_thinkFixY = -3.4f + jitY * 0.5f;
        holdMs = (uint32_t)random(420, 760);
        break;
      case THINK_DEEP_SQUEEZE:
        // Gaze up-center
        s_thinkFixX = jitX * 0.5f;
        s_thinkFixY = -4.2f + jitY * 0.5f;
        break;
      case THINK_HMM:
        // Gaze up-left
        s_thinkFixX = -3.4f + jitX;
        s_thinkFixY = -3.8f + jitY;
        break;
      case THINK_HMM_MIRROR:
        // Gaze up-right
        s_thinkFixX = 3.4f + jitX;
        s_thinkFixY = -3.8f + jitY;
        break;
      case THINK_SMUG_IDEA:
        // Gaze side-up right
        s_thinkFixX = 4.2f + jitX * 0.7f;
        s_thinkFixY = -2.8f + jitY * 0.6f;
        break;
      case THINK_PUZZLED:
      default:
        // Gaze up-left then back to up-center
        if (s_thinkSaccadeStep & 1) {
          s_thinkFixX = -3.4f + jitX * 0.6f;
          s_thinkFixY = -3.8f + jitY * 0.5f;
        } else {
          s_thinkFixX = jitX * 0.5f;
          s_thinkFixY = -2.8f + jitY * 0.5f;
        }
        break;
      }
      s_thinkNextSaccadeAt = now + holdMs;
    }
    tx = s_thinkFixX;
    ty = s_thinkFixY;
  } else if (rs.emotion == EMOTION_LISTENING) {
    // Attentive centered gaze with subtle micro-saccades so eyes feel alive
    if (soundLevelIsSpeechLocked()) {
      float liveMic = fmaxf(soundLevel, soundLevelGetListening());
      tx = gazeMicroX * 0.45f;
      ty = -3.6f - clampf(liveMic * 2.0f, 0.0f, 0.8f) + gazeMicroY * 0.45f;
      eyeOffset += 2.0f;
    } else {
      tx = gazeMicroX * 0.45f;
      ty = -3.6f + gazeMicroY * 0.45f;
    }
  } else if (isSingingMood) {
    // Gentle musical stage eye groove
    tx = swing(now, 620.0f) * 2.2f;
    ty = 0.5f + cwing(now, 380.0f) * 0.6f;
  } else if (cameo.active && cameo.overrideGaze) {
    tx = cameo.gazeX;
    ty = cameo.gazeY;
  } else if (speechGazeActive) {
    // Dynamic conversational gaze: eye contact on user, natural phrase-pause
    // blinks, and brief thinking glances during pauses.
    static uint32_t s_speechPauseAt = 0;
    static uint32_t s_speechActiveMs = 0;
    static uint32_t s_lastPauseBlinkAt = 0;
    if (speechActive) {
      if (spkAmp >= 0.025f) {
        s_speechActiveMs += (uint32_t)(dt * 1000.0f);
        if (s_speechPauseAt != 0) {
          s_speechPauseAt = 0;
          // Re-lock eye contact smoothly when a new stressed phrase starts
          speakLookingAtUser = true;
          speakGazeTgtX = (float)random(-6, 7) * 0.1f;
          speakGazeTgtY = -1.2f + (float)random(-3, 4) * 0.1f;
          speakNextSaccadeAt = now + 1500 + random(0, 1300);
        }
      } else {
        if (s_speechPauseAt == 0)
          s_speechPauseAt = now;
        if ((uint32_t)(now - s_speechPauseAt) >= 140UL &&
            s_speechActiveMs >= 450UL && !eyeBlinking &&
            (uint32_t)(now - s_lastPauseBlinkAt) >= 1500UL) {
          triggerTouchBlink(now);
          s_lastPauseBlinkAt = now;
          s_speechActiveMs = 0;
          if (random(0, 100) < 35) {
            speakLookingAtUser = false;
            speakGazeTgtX = (random(0, 2) == 0) ? -3.4f : 3.4f;
            speakGazeTgtY = -1.6f;
            speakNextSaccadeAt = now + 380 + random(0, 260);
          }
        }
      }
    } else {
      s_speechPauseAt = 0;
      s_speechActiveMs = 0;
    }

    if ((int32_t)(now - speakNextSaccadeAt) >= 0) {
      if (!speakLookingAtUser) {
        speakLookingAtUser = true;
        speakGazeTgtX = (float)random(-8, 9) * 0.1f;
        speakGazeTgtY = -1.2f + (float)random(-4, 5) * 0.1f;
        speakNextSaccadeAt = now + 1500 + random(0, 1500);
      } else {
        speakLookingAtUser = false;
        int r = random(0, 100);
        if (r < 45) {
          speakGazeTgtX = (random(0, 2) == 0) ? -4.5f : 4.5f;
          speakGazeTgtY = -3.2f;
          speakNextSaccadeAt = now + 450 + random(0, 450);
        } else if (r < 75) {
          speakGazeTgtX = (random(0, 2) == 0) ? -5.2f : 5.2f;
          speakGazeTgtY = -0.5f;
          speakNextSaccadeAt = now + 380 + random(0, 400);
        } else {
          speakGazeTgtX = (float)random(-15, 16) * 0.1f;
          speakGazeTgtY = 2.0f;
          speakNextSaccadeAt = now + 340 + random(0, 350);
        }
      }
    }

    float driftX = swing(now, 1200.0f) * 0.25f;
    float driftY = cwing(now, 1300.0f) * 0.18f;
    tx = speakGazeTgtX + driftX;
    ty = speakGazeTgtY + driftY + (s_spkAmpEye * 0.45f);
  }
  stepFaceGaze(tx, ty, dt);
  // Eye-lead / head-follow lag (~80ms time constant: 1 / 12.5 s)
  headLagX = approach(headLagX, gazeX, 12.5f, dt);
  headLagY = approach(headLagY, gazeY, 12.5f, dt);

  // ---- Per-emotion body motion -----------------------------------------
  float offX = 0.0f, offY = 0.0f, sc = 1.0f;
  bool redMot = reducedMotionEnabled.load();
  computeEmotionBodyOffset(rs, now, redMot, speechActive, offX, offY, sc);
  if (isSpeechPlaying() && rs.emotion != EMOTION_SPEAKING) {
    offY += s_spkAmpEye * 0.8f + s_spkStressEye * 0.45f;
    sc += s_spkAmpEye * 0.012f;
  }

  if (cameo.active) {
    offX += cameo.offX;
    offY += cameo.offY;
    sc *= cameo.scale;
    eyeOffset += cameo.eyePerk;
  }

  s_prevRenderEm = rs.emotion;
  if (s_exitNodUntil != 0 && (int32_t)(s_exitNodUntil - now) > 0) {
    float p = (float)(s_exitNodUntil - now) / 220.0f;
    offY += sinf(p * PI_F) * 2.0f;
  } else if (s_exitNodUntil != 0) {
    s_exitNodUntil = 0;
  }

  // Smooth per-emotion body offsets & tilt so emotion changes glide seamlessly
  const float kPose = 1.0f - expf(-9.5f * dt);
  s_animOffX = approachK(s_animOffX, offX, kPose);
  s_animOffY = approachK(s_animOffY, offY, kPose);
  s_animSc = approachK(s_animSc, sc, kPose);
  s_animTilt = approachK(s_animTilt, spkTilt, kPose);
  offX = s_animOffX;
  offY = s_animOffY;
  sc = s_animSc;
  spkTilt = s_animTilt;

  // High-frequency tremble offsets are applied as direct integer px to eyes/mouth
  // after sclera calculation so the 0.45 parallax factor never damps them.
  int trembleX = 0;
  int trembleY = 0;
  if (rs.emotion == EMOTION_NERVOUS) {
    float jitter = ((now / 40) & 1) ? 1.5f : -1.5f;
    trembleX = iround(redMot ? (jitter * 0.6f) : jitter);
  } else if (rs.emotion == EMOTION_SHIVER) {
    float env = clampf((float)(now - rs.emotionStartedAt) / 120.0f, 0.0f, 1.0f);
    float tSec = (float)(now % 60000UL) * 0.001f;
    float shX = sinf(tSec * 47.1239f) * (redMot ? 1.0f : 2.0f) * env; // ~7.5 Hz
    float shY = redMot ? 0.0f : (sinf(tSec * 34.5575f + 1.1f) * 1.0f * env); // ~5.5 Hz
    trembleX = iround(shX);
    trembleY = iround(shY);
  }

  // ---- Eye geometry -----------------------------------------------------
  float openL = clampf(eyeOpenAmtL, 0.0f, 1.0f);
  float openR = clampf(eyeOpenAmtR, 0.0f, 1.0f);
  // Elastic Squash & Stretch (per eye for 8-12ms blink lag) + 3D Eyeball
  // Foreshortening
  float squashL = 1.0f + 0.075f * (1.0f - openL) * (1.0f - openL);
  float squashR = 1.0f + 0.075f * (1.0f - openR) * (1.0f - openR);
  float gazeFactorL =
      1.0f -
      clampf(fabsf(gazeX) * (gazeX < 0.0f ? 0.011f : 0.006f), 0.0f, 0.08f);
  float gazeFactorR =
      1.0f -
      clampf(fabsf(gazeX) * (gazeX > 0.0f ? 0.011f : 0.006f), 0.0f, 0.08f);
  int wL = maxI(2, iround(faceNow.w * sc * squashL * gazeFactorL));
  int wR = maxI(2, iround(faceNow.w * sc * squashR *
                          clampf(faceNow.wR, 0.2f, 2.0f) * gazeFactorR));

  // Eyelid-Gaze Coupling: Looking UP widens eye (+2.5px); Looking DOWN droops
  // upper lid (-2.5px)
  float couplingH = 0.0f;
  float couplingLid = 0.0f;
  if (gazeY < 0.0f) {
    // Looking up: attentive & curious opening
    couplingH = -gazeY * 0.38f;
    if (couplingH > 2.5f)
      couplingH = 2.5f;
  } else if (gazeY > 0.0f) {
    // Looking down: relaxed desk posture, upper eyelids follow gaze downward
    couplingH = -gazeY * 0.45f;
    if (couplingH < -2.5f)
      couplingH = -2.5f;
    couplingLid = gazeY * 0.35f;
  }

  float hBase = faceNow.h * sc;
  float hBaseReact = hBase + eyeOffset + couplingH + spkEyePerk;
  if (!isfinite(hBaseReact) || hBaseReact < 4.0f)
    hBaseReact = 4.0f;
  int r = iround(faceNow.r);
  int gap = iround(faceNow.gap);

  // 3D Spherical Parallax: Outer eye socket / head follows eye jump ~80ms
  // behind
  int scleraShiftX = iround((headLagX + offX) * 0.45f);
  int scleraShiftY = iround((headLagY + offY) * 0.45f);
  float headFollowTilt = redMot ? 0.0f : clampf(headLagX * 0.09f, -0.7f, 0.7f);
  float tNoiseSec = (float)(now % 600000UL) * 0.001f;
  float microTiltNoise =
      redMot ? 0.0f : (noise1D(tNoiseSec * 0.26f + 7.3f) * 0.45f);
#if FACE_MOVEMENT_POLISH
  float blinkTilt = (eyeBlinking && !redMot)
                        ? (0.65f * (1.0f - clampf(eyeOpenAmt, 0.0f, 1.0f)))
                        : 0.0f;
#else
  float blinkTilt = 0.0f;
#endif
  int tiltPx =
      redMot ? 0
             : iround(faceNow.headTilt + spkTilt + headFollowTilt +
                      microTiltNoise + blinkTilt);
  int cy = iround(faceNow.y + scleraShiftY) + trembleY;
  int cyL = cy - tiltPx - (cameo.active ? iround(cameo.closeAmtL * 2.5f) : 0);
  int cyR = cy + tiltPx - (cameo.active ? iround(cameo.closeAmtR * 2.5f) : 0);
  int convPx = cameo.active ? iround(cameo.eyeConvergence) : 0;
  int cxL = 64 - gap + scleraShiftX + convPx + trembleX;
  int cxR = 64 + gap + scleraShiftX - convPx + trembleX;

  float hLf = hBaseReact * openL * s_spkScaleL;
  float hRf = hBaseReact *
              clampf(faceNow.hR * (cameo.active ? cameo.hRScale : 1.0f), 0.1f,
                     3.5f) *
              openR * s_spkScaleR;
  if (rs.emotion == EMOTION_THINKING && !redMot) {
    // Non-periodic subtle squeeze pulse on the smaller eye
    float pulse = noise1D(tNoiseSec * 0.55f + 13.7f) * 0.08f;
    if (hLf < hRf) {
      hLf = fmaxf(5.0f, hLf * (1.0f + pulse));
    } else if (hRf < hLf) {
      hRf = fmaxf(5.0f, hRf * (1.0f + pulse));
    }
  }
  if (cameo.active) {
    if (cameo.closeAmtL > 0.001f)
      hLf += (5.0f - hLf) * clampf(cameo.closeAmtL, 0.0f, 1.0f);
    if (cameo.closeAmtR > 0.001f)
      hRf += (5.0f - hRf) * clampf(cameo.closeAmtR, 0.0f, 1.0f);
  }
  if (idleYawnLid > 0.01f) {
    float yawnShrink = idleYawnLid * NIGHT_YAWN_HEIGHT_SHRINK_RATIO;
    hLf = fmaxf(5.0f, hLf - yawnShrink);
    hRf = fmaxf(5.0f, hRf - yawnShrink);
  }
  float speechCheekScale =
      (speechActive && rs.emotion == EMOTION_HAPPY) ? 0.45f : 1.0f;
  float spkCheekBump = 0.0f;
  if (speechActive &&
      (rs.emotion == EMOTION_SPEAKING || rs.emotion == EMOTION_EXCITED ||
       rs.emotion == EMOTION_PROUD || rs.emotion == EMOTION_CUTE)) {
    spkCheekBump = clampf((s_spkAmpEye - 0.14f) * 6.0f, 0.0f, 1.8f);
  }
  float singCheekAdd = isSingingMood ? (singCloseAmt * 11.0f) : 0.0f;
  float yawnCheekAdd =
      (triggeredYawnActive.load(std::memory_order_relaxed) ||
       rs.emotion == EMOTION_IDLE)
          ? idleYawnCheek
          : 0.0f;
  float cheekL = (cameo.active && cameo.closeAmtL > 0.01f)
                     ? 0.0f
                     : (faceNow.cheek * speechCheekScale + spkCheekBump +
                        s_spkCheekL + singCheekAdd + yawnCheekAdd);
  float cheekR = (cameo.active && cameo.closeAmtR > 0.01f)
                     ? 0.0f
                     : (faceNow.cheekR * speechCheekScale + spkCheekBump +
                        s_spkCheekR + singCheekAdd + yawnCheekAdd);
  if (eyeBlinking) {
    // Arch (happy) eyes never fully disappear while blinking
    if (cheekL >= 5 && hLf < 3)
      hLf = 3;
    if (cheekR >= 5 && hRf < 3)
      hRf = 3;
  }

  // Active micro-wink during non-idle emotions: smooth close and re-open
  uint32_t winkEnd = activeWinkEnd.load();
  if (winkEnd != 0 && (int32_t)(winkEnd - now) > 0) {
    float rem = (float)(winkEnd - now);
    float t = clampf(1.0f - rem / 260.0f, 0.0f, 1.0f);
    float wink = clampf(sinf(PI_F * t) * 1.6f, 0.0f, 1.0f);
    if (activeWinkLeft.load()) {
      hLf += (3.0f - hLf) * wink;
      cheekL *= (1.0f - wink);
    } else {
      hRf += (3.0f - hRf) * wink;
      cheekR *= (1.0f - wink);
    }
  }

  int hL = maxI(0, minI(iround(hLf), SCREEN_HEIGHT - 4));
  int hR = maxI(0, minI(iround(hRf), SCREEN_HEIGHT - 4));

  // Clamp eye centers horizontally and vertically inside the 128x64 OLED.
  int minCxL = wL / 2;
  int maxCxL = SCREEN_WIDTH - (wL - minCxL);
  if (minCxL > maxCxL)
    minCxL = maxCxL = SCREEN_WIDTH / 2;
  if (cxL < minCxL)
    cxL = minCxL;
  else if (cxL > maxCxL)
    cxL = maxCxL;

  int minCxR = wR / 2;
  int maxCxR = SCREEN_WIDTH - (wR - minCxR);
  if (minCxR > maxCxR)
    minCxR = maxCxR = SCREEN_WIDTH / 2;
  if (cxR < minCxR)
    cxR = minCxR;
  else if (cxR > maxCxR)
    cxR = maxCxR;

  int minCyL = hL / 2 + 1;
  int maxCyL = SCREEN_HEIGHT - 2 - hL / 2;
  if (cyL < minCyL)
    cyL = minCyL;
  else if (cyL > maxCyL)
    cyL = maxCyL;

  int minCyR = hR / 2 + 1;
  int maxCyR = SCREEN_HEIGHT - 2 - hR / 2;
  if (cyR < minCyR)
    cyR = minCyR;
  else if (cyR > maxCyR)
    cyR = maxCyR;

  cy = (cyL + cyR) / 2;

  float moodIdleLid = 0.0f;
  if (rs.emotion == EMOTION_IDLE && !redMot) {
    Mood curM = moodGetCurrent();
    if (curM.valence < -0.25f) {
      moodIdleLid = clampf((-curM.valence - 0.25f) * 2.0f, 0.0f, 1.5f);
    }
  }
  float lidBreathNoise =
      (redMot || rs.emotion != EMOTION_IDLE)
          ? 0.0f
          : (0.35f + 0.35f * noise1D(tNoiseSec * 0.35f + 29.1f));
  float extraLid =
      couplingLid + idleSighLid + idleYawnLid + idleSleepyDroop + lidBreathNoise +
      moodIdleLid;
  float cLidInL = cameo.active ? cameo.extraLidIn : 0.0f;
  float cLidInR = cameo.active
                      ? (cameo.extraLidInR >= 0.0f ? cameo.extraLidInR
                                                   : cameo.extraLidIn)
                      : 0.0f;
  float cLidOut = cameo.active ? cameo.extraLidOut : 0.0f;
  float yawnAsymOut = idleYawnLid * NIGHT_YAWN_ASYM_OUT_RATIO;
  int lidInL = maxI(0, iround(faceNow.lidIn + extraLid + s_spkLidL + cLidInL));
  int lidOutL = maxI(0, iround(faceNow.lidOut + extraLid + yawnAsymOut + s_spkLidL * 0.5f + cLidOut));
  int lidInR = maxI(0, iround(faceNow.lidInR + extraLid + s_spkLidR + cLidInR));
  int lidOutR = maxI(0, iround(faceNow.lidOutR + extraLid + yawnAsymOut + s_spkLidR * 0.5f + cLidOut));

  display.clearDisplay();
  bool gl = (faceNow.glint > 0.5f) ||
            (cameo.active && cameo.type == CAMEO_COOKIE);
  auto drawClosedRectBar = [&](int cxB, int cyB, int wB, int hB) {
    int barH = maxI(4, minI(5, hB > 0 ? hB : 5));
    display.fillRoundRect(cxB - wB / 2, cyB - barH / 2, wB, barH, 1,
                          SSD1306_WHITE);
  };
  if (cameo.active && cameo.slantedCloseDir != 0) {
    drawSlantedRectBar(cxL, cyL, wL, 5, cameo.slantedCloseDir, true);
    drawSlantedRectBar(cxR, cyR, wR, 5, cameo.slantedCloseDir, false);
  } else if (cameo.active && cameo.wideShockEyes) {
    int shockR = minI(r + 2, minI(wL, hL) / 3);
    drawEyeWithSkin(rs.skin, EMOTION_SURPRISED, rs.petMood, cxL, cyL, wL + 2,
                    hL + 2, shockR, 0, 0, 0, true, true);
    drawEyeWithSkin(rs.skin, EMOTION_SURPRISED, rs.petMood, cxR, cyR, wR + 2,
                    hR + 2, shockR, 0, 0, 0, false, true);
  } else if (rs.emotion == EMOTION_COOL) {
    drawCoolSunglasses(cxL, cyL, cxR, cyR, wL, wR, hL, hR, now);
  } else {
    // Hard design rule: ALL sustained emotions use rectangular eye language.
    // DIZZY uses circling gaze inside rect eyes; DEAD uses closed rect slits.
    if (cameo.active && (cameo.closeAmtL >= 0.82f || (cameo.closeAmtL > 0.35f && hL <= 6))) {
      drawClosedRectBar(cxL, cyL, wL, hL);
    } else {
      drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxL, cyL, wL, hL, r,
                      lidInL, lidOutL, iround(cheekL), true, gl);
    }
    if (cameo.active && (cameo.closeAmtR >= 0.82f || (cameo.closeAmtR > 0.35f && hR <= 6))) {
      drawClosedRectBar(cxR, cyR, wR, hR);
    } else {
      drawEyeWithSkin(rs.skin, rs.emotion, rs.petMood, cxR, cyR, wR, hR, r,
                      lidInR, lidOutR, iround(cheekR), false, gl);
    }
  }

  // Under-eye blush/crinkle marks intentionally omitted across all emotions
  // for clean monochrome OLED eyes.
  (void)faceNow.blush;

  // ---- Mouth (hidden completely in EMO-style EMOTION_SINGING so big mic shines)
  int mx = 64 + iround((headLagX + offX) * 0.35f) + trembleX;
  if (rs.emotion == EMOTION_THINKING) {
    if (rs.thinkMood == THINK_RECALL)
      mx -= 4; // Mouth pulled to the left side on Recall
    else if (rs.thinkMood == THINK_HMM_MIRROR)
      mx += 4; // Mouth pulled to the right side on Hmm Mirror
  }
  int myBase =
      50 + iround(clampf(offY * 0.45f + headLagY * 0.20f, -2.0f, 2.0f)) + trembleY;
  renderMouthBlock(rs, cameo, isSingingMood, speechActive, mx, myBase,
                   s_mouthMorphGain, now, dt);

  // WHISPER cupped-hand prop on viewer's right side of mouth (slide-in 150ms, slide-out 150ms, speech bob)
  static float s_whisperHandP = 0.0f;
  const float whisperTarget = (rs.emotion == EMOTION_WHISPER) ? 1.0f : 0.0f;
  const float whisperStep = dt / 0.150f;
  if (s_whisperHandP < whisperTarget) {
    s_whisperHandP = fminf(1.0f, s_whisperHandP + whisperStep);
  } else if (s_whisperHandP > whisperTarget) {
    s_whisperHandP = fmaxf(0.0f, s_whisperHandP - whisperStep);
  }
  if (s_whisperHandP > 0.001f) {
    float p = s_whisperHandP;
    int slide = (int)lroundf((1.0f - p) * 14.0f);
    int bob = speechActive ? (int)lroundf(swing(now, 240.0f) * 1.0f) : 0;
    int hx = mx + 10 + slide;
    int hy = myBase - 7 + bob;
    // Narrow outline clearance touching mouth right corner so talking mouth (26px) stays >=80% visible
    display.fillRoundRect(hx, hy - 1, 11, 17, 3, SSD1306_BLACK);
    // Palm (white vertical rounded rect) + 3 finger bumps on top
    display.fillRoundRect(hx + 1, hy + 2, 10, 14, 3, SSD1306_WHITE);
    display.fillRoundRect(hx + 1, hy - 1, 3, 5, 1, SSD1306_WHITE);
    display.fillRoundRect(hx + 4, hy - 2, 3, 6, 1, SSD1306_WHITE);
    display.fillRoundRect(hx + 7, hy, 3, 4, 1, SSD1306_WHITE);
    // Dark finger separator lines
    display.drawFastVLine(hx + 4, hy, 5, SSD1306_BLACK);
    display.drawFastVLine(hx + 7, hy + 1, 4, SSD1306_BLACK);
  }

  // MUTE "Shhh!" index-finger-on-lips prop: asymmetric side-hand silhouette
  // (index finger on left edge + curled fingers to the right so it never reads
  // as a middle finger). Hides smoothly during cameos (chai, cookie, etc.),
  // any non-idle emotion, or while the volume pill is shown.
  static float s_muteFingerP = 0.0f;
  const float muteTarget =
      ((audioIsMuted() || speakerVolume <= 0) && !cameo.active &&
       rs.emotion == EMOTION_IDLE && !isVolumeOverlayActive())
          ? 1.0f
          : 0.0f;
  const float muteStep = dt / 0.180f;
  if (s_muteFingerP < muteTarget) {
    s_muteFingerP = fminf(1.0f, s_muteFingerP + muteStep);
  } else if (s_muteFingerP > muteTarget) {
    s_muteFingerP = fmaxf(0.0f, s_muteFingerP - muteStep);
  }
  if (s_muteFingerP > 0.001f) {
    float p = s_muteFingerP;
    float ease = 1.0f - (1.0f - p) * (1.0f - p);
    int slideY = (int)lroundf((1.0f - ease) * 18.0f);
    // Index finger centered on lips (x = mx-2..mx+1); fist extends to the right
    int fx = mx - 2;
    int fy = myBase - 6 + slideY;
    int hx = fx;
    int hy = myBase + 5 + slideY;
    // Black halo outline for crisp separation across the lips
    display.fillRoundRect(fx - 1, fy - 1, 6, 15, 3, SSD1306_BLACK);
    display.fillRoundRect(hx - 1, hy - 1, 14, 10, 4, SSD1306_BLACK);
    // Raised index finger on the LEFT edge of the hand
    display.fillRoundRect(fx, fy, 4, 14, 2, SSD1306_WHITE);
    // Palm / tucked fist to the RIGHT with stair-stepped curled fingers
    display.fillRoundRect(hx, hy + 1, 12, 8, 3, SSD1306_WHITE);
    display.fillRoundRect(hx + 4, hy, 3, 5, 1, SSD1306_WHITE);
    display.fillRoundRect(hx + 7, hy + 1, 3, 4, 1, SSD1306_WHITE);
    display.fillRoundRect(hx + 10, hy + 2, 2, 3, 1, SSD1306_WHITE);
    // Dark fingernail tip on index finger + curled finger separator creases
    display.drawFastHLine(fx + 1, fy + 1, 2, SSD1306_BLACK);
    display.drawFastVLine(hx + 4, hy + 1, 5, SSD1306_BLACK);
    display.drawFastVLine(hx + 7, hy + 2, 4, SSD1306_BLACK);
    display.drawFastVLine(hx + 10, hy + 3, 3, SSD1306_BLACK);
  }

  const int eyeLeftOuter = cxL - wL / 2;
  const int eyeRightOuter = cxR + wR / 2;
  const int eyeTopL = cyL - hL / 2;
  const int eyeTopR = cyR - hR / 2;
  renderEmotionBadges(rs, cameo, isSingingMood, speechActive, spkAmp,
                      singHandRight, singMicSlideY, mx, myBase, cxL, cxR, cy,
                      cyL, cyR, hL, hR, wL, wR, eyeLeftOuter, eyeRightOuter,
                      eyeTopL, eyeTopR, cheekL, cheekR, soundLevel, now);

  drawVolumeOverlay();
  presentDisplay(false);
}

