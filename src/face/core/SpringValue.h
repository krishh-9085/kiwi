#pragma once
#include <math.h>

// Lightweight spring-damper scalar for Core 0 40 FPS rendering (zero heap,
// pure float arithmetic). Supports direct (k, c) stiffness/damping or
// (omega, zeta) natural frequency + damping ratio initialization.
struct SpringValue {
  float value = 0.0f;
  float velocity = 0.0f;
  float target = 0.0f;
  float k = 100.0f; // omega^2
  float c = 18.0f;  // 2 * zeta * omega

  void setOmegaZeta(float omega, float zeta) {
    if (!isfinite(omega) || omega < 0.1f)
      omega = 0.1f;
    if (!isfinite(zeta) || zeta < 0.05f)
      zeta = 0.05f;
    k = omega * omega;
    c = 2.0f * zeta * omega;
  }

  void snap(float v) {
    if (!isfinite(v))
      v = 0.0f;
    value = v;
    target = v;
    velocity = 0.0f;
  }

  void step(float dt) {
    if (!isfinite(target))
      return;
    if (!isfinite(dt) || dt <= 0.0f)
      return;
    if (!isfinite(value) || !isfinite(velocity) || !isfinite(k) || !isfinite(c)) {
      value = target;
      velocity = 0.0f;
      return;
    }
    if (dt > 0.05f)
      dt = 0.05f;

    const float safeK = (k < 0.0f) ? 0.0f : k;
    const float safeC = (c < 0.0f) ? 0.0f : c;

    float left = dt;
    while (left > 0.0001f) {
      float h = (left > 0.008f) ? 0.008f : left;
      float accel = safeK * (target - value) - safeC * velocity;
      velocity += accel * h;
      value += velocity * h;
      left -= h;
    }
    if (!isfinite(value) || !isfinite(velocity)) {
      value = target;
      velocity = 0.0f;
    } else if (fabsf(target - value) < 0.001f && fabsf(velocity) < 0.001f) {
      value = target;
      velocity = 0.0f;
    }
  }

  void stepClamped(float dt, float minVal, float maxVal) {
    step(dt);
    if (value < minVal) {
      value = minVal;
      if (velocity < 0.0f)
        velocity = 0.0f;
    } else if (value > maxVal) {
      value = maxVal;
      if (velocity > 0.0f)
        velocity = 0.0f;
    }
  }
};
