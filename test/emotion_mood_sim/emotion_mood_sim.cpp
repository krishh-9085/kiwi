/**
 * emotion_mood_sim.cpp — Host-side unit tests for MoodState, SpringValue,
 * hysteresis, LLM intensity/JSON parsing, and 1D noise.
 */

#include "face/emotions/MoodState.h"
#include "face/core/Noise1D.h"
#include "face/core/SpringValue.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #cond);                                                     \
      std::exit(1);                                                            \
    }                                                                          \
  } while (0)

static void testSpringSettleAndClamp() {
  SpringValue sp;
  sp.setOmegaZeta(10.0f, 0.85f);
  sp.snap(0.0f);
  sp.target = 12.0f;

  for (int i = 0; i < 100; i++) {
    sp.stepClamped(0.025f, 0.0f, 24.0f);
    CHECK(std::isfinite(sp.value));
    CHECK(sp.value >= 0.0f && sp.value <= 24.0f);
  }
  CHECK(std::fabs(sp.value - 12.0f) < 0.05f);

  // Overshoot clamping at lower bound 0.0f (e.g. eyelid returning to 0)
  sp.target = 0.0f;
  sp.setOmegaZeta(12.0f, 0.55f); // intentionally underdamped
  for (int i = 0; i < 80; i++) {
    sp.stepClamped(0.025f, 0.0f, 24.0f);
    CHECK(sp.value >= 0.0f && sp.value <= 24.0f);
  }
  CHECK(std::fabs(sp.value - 0.0f) < 0.05f);

  // Large dt spike (e.g. 5.0s stall) must be clamped and not explode
  sp.snap(2.0f);
  sp.target = 10.0f;
  sp.stepClamped(5.0f, 0.0f, 24.0f);
  CHECK(std::isfinite(sp.value));
  CHECK(sp.value >= 0.0f && sp.value <= 24.0f);

  std::printf("[PASS] testSpringSettleAndClamp\n");
}

static void testMoodDecayToNeutral() {
  moodInit(1000);
  moodSetTargetDirect(0.90f, 0.90f);

  // Simulate 10 seconds with recent interaction (no decay yet)
  for (uint32_t t = 1025; t <= 11000; t += 25) {
    moodStep(t, 5000, 0.0f, 0.0f, 0.0f);
  }
  Mood tgtActive = moodGetTarget();
  CHECK(tgtActive.valence > 0.85f);
  CHECK(tgtActive.arousal > 0.85f);

  // Now simulate 90 seconds of inactivity (> MOOD_DECAY_DELAY_MS)
  for (uint32_t t = 11025; t <= 101000; t += 50) {
    moodStep(t, 5000, 0.0f, 0.0f, 0.0f);
  }
  Mood tgtIdle = moodGetTarget();
  Mood curIdle = moodGetCurrent();
  CHECK(std::fabs(tgtIdle.valence - 0.0f) < 0.05f);
  CHECK(std::fabs(tgtIdle.arousal - 0.30f) < 0.05f);
  CHECK(std::fabs(curIdle.valence - 0.0f) < 0.08f);
  CHECK(std::fabs(curIdle.arousal - 0.30f) < 0.08f);

  std::printf("[PASS] testMoodDecayToNeutral\n");
}

static void testBucketHysteresis() {
  // Start CALM, push into HAPPY above enter threshold (0.60)
  MoodBucket b = MOOD_CALM;
  Mood highHappy{0.75f, 0.55f};
  CHECK(computeMoodBucketScore(MOOD_HAPPY, highHappy) >= 0.60f);
  b = updateMoodBucketHysteresis(b, highHappy, 0.60f, 0.45f);
  CHECK(b == MOOD_HAPPY);

  // Drop slightly so score is ~0.50 (between exit=0.45 and enter=0.60) -> MUST stay HAPPY
  Mood midHappy{0.39f, 0.50f};
  float midScore = computeMoodBucketScore(MOOD_HAPPY, midHappy);
  CHECK(midScore > 0.45f && midScore < 0.60f);
  b = updateMoodBucketHysteresis(b, midHappy, 0.60f, 0.45f);
  CHECK(b == MOOD_HAPPY);

  // Drop below exit threshold (0.45) -> returns to CALM
  Mood lowMood{0.20f, 0.40f};
  CHECK(computeMoodBucketScore(MOOD_HAPPY, lowMood) < 0.45f);
  b = updateMoodBucketHysteresis(b, lowMood, 0.60f, 0.45f);
  CHECK(b == MOOD_CALM);

  // Rise back to midHappy (~0.50 < enter=0.60) -> MUST stay CALM (no chatter)
  b = updateMoodBucketHysteresis(b, midHappy, 0.60f, 0.45f);
  CHECK(b == MOOD_CALM);

  std::printf("[PASS] testBucketHysteresis\n");
}

static void testLlmParsers() {
  char name[32];
  float intensity = 0.0f;

  CHECK(parseEmotionIntensityToken("happy:0.4", name, sizeof(name), intensity));
  CHECK(std::strcmp(name, "happy") == 0);
  CHECK(std::fabs(intensity - 0.4f) < 1e-4f);

  // Backward-compatible bare tag
  CHECK(parseEmotionIntensityToken("  SURPRISED ", name, sizeof(name), intensity));
  CHECK(std::strcmp(name, "surprised") == 0);
  CHECK(std::fabs(intensity - 1.0f) < 1e-4f);

  // Clamp out-of-range intensity
  CHECK(parseEmotionIntensityToken("angry:2.5", name, sizeof(name), intensity));
  CHECK(std::strcmp(name, "angry") == 0);
  CHECK(std::fabs(intensity - 1.0f) < 1e-4f);

  // Optional JSON mood tag
  float v = 0.0f, a = 0.0f;
  CHECK(parseMoodJsonTag("{\"valence\": -0.65, \"arousal\": 0.82}", v, a));
  CHECK(std::fabs(v - (-0.65f)) < 1e-4f);
  CHECK(std::fabs(a - 0.82f) < 1e-4f);

  std::printf("[PASS] testLlmParsers\n");
}

static void testEmotionMappingGrid() {
  const MoodBucket buckets[5] = {MOOD_CALM, MOOD_HAPPY, MOOD_EXCITED, MOOD_SAD,
                                 MOOD_ANGRY};
  for (int bi = 0; bi < 5; bi++) {
    for (int vi = -10; vi <= 10; vi++) {
      for (int ai = 0; ai <= 10; ai++) {
        Mood m{(float)vi * 0.1f, (float)ai * 0.1f};
        Emotion e = emotionForMood(m, buckets[bi]);
        CHECK(e >= EMOTION_IDLE && e <= EMOTION_CUTE);
      }
    }
  }

  // Forward mapping for all 31 emotions
  for (int ei = (int)EMOTION_IDLE; ei <= (int)EMOTION_CUTE; ei++) {
    Mood m = moodForEmotion((Emotion)ei, 0.75f);
    CHECK(std::isfinite(m.valence) && m.valence >= -1.0f && m.valence <= 1.0f);
    CHECK(std::isfinite(m.arousal) && m.arousal >= 0.0f && m.arousal <= 1.0f);
  }

  std::printf("[PASS] testEmotionMappingGrid\n");
}

static void testNoise1D() {
  for (int i = 0; i < 1000; i++) {
    float n = noise1D((float)i * 0.037f);
    CHECK(std::isfinite(n));
    CHECK(n >= -1.0f && n <= 1.0f);
  }
  std::printf("[PASS] testNoise1D\n");
}

static void testSubEmotionHysteresis() {
  // MOOD_HAPPY: threshold around v=0.55 (+/-0.04 -> enter 0.59, exit 0.51)
  Emotion e = EMOTION_PROUD;
  e = emotionForMood({0.60f, 0.60f}, MOOD_HAPPY, e);
  CHECK(e == EMOTION_HAPPY);
  // Oscillate inside dead-band [0.52 .. 0.58] -> MUST stay HAPPY
  e = emotionForMood({0.52f, 0.60f}, MOOD_HAPPY, e);
  CHECK(e == EMOTION_HAPPY);
  e = emotionForMood({0.58f, 0.60f}, MOOD_HAPPY, e);
  CHECK(e == EMOTION_HAPPY);
  // Drop below 0.51 -> switches to PROUD
  e = emotionForMood({0.50f, 0.60f}, MOOD_HAPPY, e);
  CHECK(e == EMOTION_PROUD);
  // Oscillate inside dead-band [0.52 .. 0.58] -> MUST stay PROUD
  e = emotionForMood({0.58f, 0.60f}, MOOD_HAPPY, e);
  CHECK(e == EMOTION_PROUD);

  // MOOD_CALM: curious threshold around a=0.52 (+/-0.04 -> enter 0.56, exit 0.48)
  Emotion ec = EMOTION_IDLE;
  ec = emotionForMood({0.05f, 0.57f}, MOOD_CALM, ec);
  CHECK(ec == EMOTION_CURIOUS);
  ec = emotionForMood({0.02f, 0.49f}, MOOD_CALM, ec);
  CHECK(ec == EMOTION_CURIOUS);
  ec = emotionForMood({0.02f, 0.47f}, MOOD_CALM, ec);
  CHECK(ec == EMOTION_IDLE);

  std::printf("[PASS] testSubEmotionHysteresis\n");
}

static void legacyStepSpringFloat(float &x, float &v, float tgt, float omega,
                                  float zeta, float dt) {
  float left = dt;
  while (left > 0.0001f) {
    float h = (left > 0.008f) ? 0.008f : left;
    float a = omega * omega * (tgt - x) - 2.0f * zeta * omega * v;
    v += a * h;
    x += v * h;
    left -= h;
  }
}

static void testSpringValueVsLegacyStep() {
  const float omegas[2] = {2.8f, 10.0f};
  const float zetas[2] = {0.85f, 0.92f};
  const float dts[3] = {0.025f, 0.033f, 0.050f};

  for (float omega : omegas) {
    for (float zeta : zetas) {
      for (float dt : dts) {
        SpringValue sp;
        sp.setOmegaZeta(omega, zeta);
        sp.snap(-0.4f);
        sp.target = 0.85f;

        float lx = -0.4f;
        float lv = 0.0f;

        for (int step = 0; step < 60; step++) {
          sp.step(dt);
          legacyStepSpringFloat(lx, lv, 0.85f, omega, zeta, dt);
          CHECK(std::fabs(sp.value - lx) < 1e-4f);
          CHECK(std::fabs(sp.velocity - lv) < 1e-4f);
        }
      }
    }
  }
  std::printf("[PASS] testSpringValueVsLegacyStep\n");
}

int main() {
  testSpringSettleAndClamp();
  testMoodDecayToNeutral();
  testBucketHysteresis();
  testLlmParsers();
  testEmotionMappingGrid();
  testNoise1D();
  testSubEmotionHysteresis();
  testSpringValueVsLegacyStep();
  std::printf("ALL EMOTION_MOOD_SIM TESTS PASSED!\n");
  return 0;
}
