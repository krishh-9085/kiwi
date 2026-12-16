#include "hardware/wakeword/SoundLevel.h"
#include <atomic>

static std::atomic<float> s_listenLevel{0.0f};
static std::atomic<bool> s_listenSpeechLocked{false};

void soundLevelResetListening() {
  s_listenLevel.store(0.0f, std::memory_order_relaxed);
  s_listenSpeechLocked.store(false, std::memory_order_relaxed);
}

void soundLevelUpdateListening(float batchMeanAbs, bool speechLocked) {
  s_listenSpeechLocked.store(speechLocked, std::memory_order_relaxed);
  float net = batchMeanAbs - 140.0f;
  if (net < 0.0f)
    net = 0.0f;
  float raw = net / 5200.0f;
  if (raw > 1.0f)
    raw = 1.0f;

  float cur = s_listenLevel.load(std::memory_order_relaxed);
  if (raw > cur) {
    cur += 0.55f * (raw - cur);
  } else {
    cur += 0.18f * (raw - cur);
  }
  if (cur < 0.005f)
    cur = 0.0f;
  s_listenLevel.store(cur, std::memory_order_relaxed);
}

float soundLevelGetListening() {
  return s_listenLevel.load(std::memory_order_relaxed);
}

bool soundLevelIsSpeechLocked() {
  return s_listenSpeechLocked.load(std::memory_order_relaxed);
}
