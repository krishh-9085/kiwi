# Kiwi Emotion & Animation Rework Plan

> **Status:** Implemented (historical design plan). Current source paths:
> - `src/face/FaceExpressions.cpp` / `.h` -> `src/face/emotions/FaceExpressions.cpp` / `.h`
> - `src/face/FaceRenderer.cpp` -> `src/face/render/FaceRenderer.cpp`
> - `src/face/FaceIdle.cpp` -> `src/face/idle/FaceIdle.cpp`
> - `src/face/MoodState.cpp` / `.h` -> `src/face/emotions/MoodState.cpp` / `.h`
> - `src/hardware/AudioEngine.cpp` -> `src/hardware/audio/AudioEngine.h` (+ `AudioI2sDriver.cpp`, `AudioTonePlayer.cpp`, `AudioSoundEffects.cpp`)
> - `src/ai/AiLlmService.cpp` / `AiTtsService.cpp` / `AiTextTools.cpp` -> `src/ai/llm/AiLlmService.cpp`, `src/ai/tts/AiTtsService.cpp`, `src/ai/shared/AiTextTools.cpp`

## 1. Current Architecture Summary

### Core Execution & Timing
- **Core 0 (`src/face/FaceEngine.cpp`)**: `uiDisplayTask` runs `rgbLedUpdate()` and `tickFace()` via `vTaskDelayUntil`. Active frame step is `FACE_FRAME_MS_ACTIVE` (25 ms / 40 FPS) when I2C >= 800 kHz, or 33 ms (30 FPS) when I2C < 800 kHz (`HardwareConfig.h` sets `FACE_I2C_CLK_DURING` to 400 kHz for `OLED_DRIVER_SH1106`); idle skips every 2nd tick (50 ms / 20 FPS or 66 ms). `tickFace()` calls `updateIdleVariety()`, `eyesUpdateAnim(now)`, and `drawFace(0.0f)`.
- **Core 1 (`Kiwi.ino`, AI, Touch, Behavior)**: Runs `loop()`, touch polling (`TouchController.cpp`), circadian/boredom/hunger checks, STT/LLM/TTS pipeline (`InteractionManager.cpp`, `AiLlmService.cpp`, `AiTtsService.cpp`), and WebPortal.
- **Cross-Core Sync (`src/face/FaceExpressions.cpp`, `FaceExpressions.h`)**: `s_faceStateMux` (`portMUX_TYPE`) + `FaceStateGuard` guards `faceTgt` and snapshot reads into `FaceRenderState` via `faceStateSnapshot()`. Simple flags/targets (`currentEmotion`, `petMood`, `thinkMood`, `flourish`, `faceTweenMs`, `gazeTgtX`, `gazeTgtY`, `lastUserInteractionAt`) are `std::atomic`.

### Current Expression & Animation Pipeline
- **Discrete Enum Jumps (`src/face/FaceExpressions.cpp`)**: `setEmotion(Emotion e)` maps one of 31 `Emotion` values (`CoreTypes.h`) via `faceTargetsForEmotionUnlocked()` directly to target geometry (`FaceState faceTgt`). Return to `EMOTION_IDLE` relies on hard-coded timers (`emotionAutoReturnAt`, `returnIdleAt`).
- **Hybrid Smoothing (`src/face/FaceRenderer.cpp`)**: `stepFace()` already uses a sub-stepped semi-implicit Euler spring (`springStep()`) for `w, h, gap, y` (and separately for `gazeX, gazeY`), while `r, lidIn, lidOut, lidInR, lidOutR, cheek, cheekR, hR, wR, headTilt, glint, mouthW..pupilScale` use `approachK(..., 1 - expf(-9.0f * dt))` and `blush` uses `approach(..., 4.5f, dt)`. `faceTweenMs` scales `dt` (`220.0f / tweenMs`) and snaps immediately when `<= 0`.
- **Idle & Micro-motion (`src/face/FaceIdle.cpp`, `FaceRenderer.cpp`)**:
  - `eyesUpdateAnim()` manages asymmetric snap-blink (`BLINK_CLOSE=45ms`, `BLINK_HOLD=20ms`, `BLINK_OPEN=160ms`), refractory windows, random drift (`nextDriftAt`), micro-saccade FSM (`MS_IDLE -> MS_SNAP -> MS_HOLD -> MS_RETURN`), and saccade targets (`eyeNextGaze`).
  - `updateIdleVariety()` runs weighted idle mood rotation (`pickWeightedIdleMood()` with 3-slot ring `s_recentMoodRing`), exponential intervals (`sampleExpMs()` using 64-entry `EXP_Q8_LUT`), night droop, squeezes, sighs, yawns, and 8 living-pet cameos (`CAMEO_CHAI`..`CAMEO_WHISTLE`).
  - `drawFace()` uses `swing()`/`cwing()` (256-entry `SIN_Q15_LUT`) and `organicBreathNorm()` for per-emotion offsets.
- **Lip Sync & Audio (`src/hardware/AudioEngine.cpp`)**: `LipSyncFrame` ring (`s_lipRing`) provides `getSpeechAmplitude()`, `getSpeechBrightness()`, and `getSpeechStress()` aligned with I2S DMA playback.
- **AI / LLM / TTS (`src/ai/AiLlmService.cpp`, `AiTtsService.cpp`, `AiTextTools.cpp`, `ActionExecutor.cpp`)**:
  - LLM system prompt instructs `[ACTION: emotion <name>]` and sentence-leading vocal tags (`[happy]`, `[curious]`, etc.).
  - `ActionExecutor.cpp` calls `triggerEmotionByName(param, 4000, false)`.
  - `InteractionManager.cpp` detects inline tags via `detectVocalEmotion()`, schedules mid-stream emotion changes with `ttsQueueTurnEmotion()` and `ttsSetPendingTimelineCues()`, and `AiTtsService.cpp` dispatches them via `flushDueTurnEmotions()`.
  - `AiTextTools.cpp` (`cleanForSpeechForProvider`, line 457) strips vocal tags for Sarvam/Gemini and normalizes them for Fish Audio.

---

## 2. File-by-File Change Plan

### Step 1: Mood Vector Core
- **New `src/face/MoodState.h` / `src/face/MoodState.cpp`**:
  - Define `struct Mood { float valence; float arousal; }` clamped to `[-1.0f, 1.0f]` and `[0.0f, 1.0f]`.
  - Maintain `current` (spring-damped) and `target` mood state protected by a `portMUX_TYPE` spinlock (plus atomic/lock-free read snapshot for Core 0 render & logging).
  - Implement continuous decay toward neutral `(valence = 0.0f, arousal = 0.3f)` once `(now - lastInteractionAt) > MOOD_DECAY_DELAY_MS` using configurable rates.
  - Implement mood bucket enum (`MOOD_CALM`, `MOOD_HAPPY`, `MOOD_EXCITED`, `MOOD_SAD`, `MOOD_ANGRY`) with asymmetric enter/exit hysteresis thresholds (e.g. enter `0.60f`, exit `0.45f`) so buckets do not chatter near boundaries.
  - Sensor & context fusion API:
    - Touch / petting (`onTouch` / `onPet` -> `+valence`, `+arousal` with configurable weights).
    - Inactivity decay (`timeSinceInteraction`).
    - Circadian baseline arousal shift (`CircadianEngine`: daytime boost vs evening/pre-sleep calm).
    - Weather bias (`WeatherService`: optional small valence/arousal bias from `weatherCode` / `weatherTemp` when `hasValidWeatherData()`).
  - Mapping functions:
    - `moodForEmotion(Emotion e, float intensity = 1.0f)` -> maps all 31 `Emotion` values to target `(valence, arousal)` offsets/targets.
    - `emotionForMood(const Mood &m, MoodBucket bucket)` -> maps `(valence, arousal)` + active bucket cleanly to one of the 31 `Emotion` enum values (nearest bucket fallback; never undefined).
  - `MOOD_DEBUG` / `IDLE_DEBUG` periodic 1-line serial print of `valence`, `arousal`, and active bucket.
- **`src/config/BehaviorConfig.h` & `src/config/AppConfig.cpp`**:
  - Add compile-time constants (`MOOD_NEUTRAL_VALENCE`, `MOOD_NEUTRAL_AROUSAL`, `MOOD_DECAY_DELAY_MS`, `MOOD_VALENCE_DECAY_RATE`, `MOOD_AROUSAL_DECAY_RATE`, hysteresis enter/exit thresholds, input weights for touch, pet, circadian, weather, and feature flags `USE_SPRING_FACE_ANIM`, `LLM_MOOD_JSON_TAG_ENABLED`).
- **`src/face/FaceExpressions.h` / `src/face/FaceExpressions.cpp`**:
  - Keep `setEmotion(Emotion e)` and all 31 `Emotion` values 100% backward-compatible. Add internal/helper overload or `setEmotionWithIntensity(Emotion e, float intensity)` so `setEmotion(e)` calls it with `1.0f` and updates `MoodState` target while preserving `faceTargetsForEmotionUnlocked()` lookup table.
- **`src/hardware/TouchController.cpp` & `src/behavior/InteractionManager.cpp`**:
  - Feed touch press/hold and `triggerPetReaction()` into `MoodState` inputs.
- **`src/ai/AiLlmService.cpp` & `src/commands/ActionExecutor.cpp`**:
  - Update `getSmartActionInstruction()` to document `[ACTION: emotion name:0.4]` (intensity `0..1`, default `1.0`), and optionally (behind `#if LLM_MOOD_JSON_TAG_ENABLED`) `[MOOD: {"valence":0.4,"arousal":0.6}]`.
  - Update `ActionExecutor.cpp` (`[ACTION: emotion ...]`) and `triggerEmotionByName()` to parse optional `:intensity` suffix safely while remaining 100% backward compatible with bare names (`happy`, `sad`, etc.). Strip any `[MOOD: ...]` tag in `AiTextTools.cpp` (`stripRobotTags`) if feature flag is enabled.

### Step 2: Spring-Damper Animation Layer
- **New `src/face/SpringValue.h`** (header-only lightweight float struct so both firmware and host tests can include it):
  - `struct SpringValue { float value, velocity, target, k, c; void step(float dt); };` (supporting `k`/`c` directly plus helper to initialize from `omega`, `zeta`).
  - Clamping & overshoot limiter (`minVal`, `maxVal`, `maxVel`) after integration; sub-stepped (`<= 0.008f`) with `dt` clamped to `[0.001f, 0.05f]` s.
- **`src/config/BehaviorConfig.h`**:
  - Per-parameter spring constants (`omega`/`zeta` or `k`/`c`): fast for eyelids/gaze (`omega ~ 8..10+` / tuned natural freq), slower for cheeks/blush/mouth/headTilt/pupilScale.
- **`src/face/FaceRenderer.cpp`**:
  - Behind `#if USE_SPRING_FACE_ANIM` (enabled by default, keeping `faceTweenMs == 0` instant-snap fallback and rollback path): replace `approachK` / `approach` in `stepFace()` with `SpringValue` instances for `lidIn`, `lidOut`, `lidInR`, `lidOutR`, first verified on eyelids, then rolled out to `cheek`, `cheekR`, `mouthW`, `mouthH`, `mouthCurve`, `mouthY`, `pupilScale`, `headTilt`, `gazeX`, `gazeY`, `w`, `h`, `gap`, `y`, `wR`, `hR`, `blush`.
  - Enforce post-step clamps (`lid* >= 0`, `lid* <= maxLid`, `w >= 2`, `h >= 0`, `pupilScale` bounds, etc.) so overshoot never produces negative or inverted geometry.
  - Keep `faceTweenMs` backward compatible as a global speed/stiffness scale when `> 0` (and instant snap when `<= 0` or `reducedMotionEnabled`).

### Step 3: Anticipation & Follow-Through
- **`src/face/FaceExpressions.cpp` & `src/face/FaceRenderer.cpp`**:
  - Add a lightweight `GestureOffset` / anticipation offset layer on top of spring targets (not a separate animation engine).
  - On big expression transitions (`EMOTION_HAPPY`, `EMOTION_EXCITED`, `EMOTION_LAUGHING`, `EMOTION_SURPRISED`, `EMOTION_SCARED`, `EMOTION_ANGRY`, `EMOTION_PARTY`): apply an 80–120 ms anticipation offset opposite to the primary move (e.g., brief slight lid droop before `SURPRISED` pop; brief slight cheek/eye dip before `HAPPY`/`EXCITED`; slight open dip before `ANGRY` brow drop), then switch to full target + calibrated 5–10% spring overshoot via lower `zeta` during settling, decaying smoothly to zero offset.
  - Skip anticipation when `reducedMotionEnabled` is true, during rapid dance beats / mid-speech micro-swaps (`< 250 ms` apart), or when `faceTweenMs == 0`.

### Step 4: Organic Micro-Movement
- **New `src/face/Noise1D.h`** (lightweight 1D/2D gradient/value noise using small `PROGMEM` / `constexpr` permutation & gradient LUT, float-only, zero heap):
  - Used at `0.2–0.5 Hz` time scale on `headTilt`, `gazeMicroX`/`gazeMicroY` drift, and subtle eyelid breathing (`lidIn`/`lidOut` micro-modulation) inside `FaceIdle.cpp` / `FaceRenderer.cpp`.
  - Preserve `pickWeightedIdleMood()` and 3-slot cooldown (`s_recentMoodRing[3]`).
  - Apply per-expression random intensity scaling in `[0.70f, 1.00f]` on autonomous/triggered expressions so repeated expressions feel alive rather than robotic clones.

### Step 5: Blink, Gaze & Speech Coordination
- **`src/face/FaceIdle.cpp` & `src/face/FaceRenderer.cpp`**:
  - Blink interval/rate as a continuous function of state + mood arousal:
    - Lower blink rate during `EMOTION_SPEAKING` / active speech (yielding mid-word and blinking on phrase pauses, preserving existing pause-blink logic).
    - Higher blink rate during `EMOTION_THINKING` / `EMOTION_LISTENING` and elevated `MoodState` arousal; slower when sleepy/low arousal.
    - Keep transition blink on emotion change tied to mood/emotion delta.
  - Gaze coordination:
    - `EMOTION_LISTENING`: steady centered attention (`tx ~ 0`, `ty` gently attentive, minimal drift — no directional assumption since Kiwi has a single INMP441 mic).
    - `EMOTION_THINKING`: upward/sideward drift modulated by smooth noise rather than raw periodic `swing()`.
    - `EMOTION_SPEAKING`: small conversational saccades with steady eye-contact anchors.
  - Mouth + `LipSyncFrame`:
    - Blend `AudioEngine` `getSpeechAmplitude()` with current `MoodState` (`valence`, `arousal`) so sad/low-arousal speech caps mouth amplitude & curve lower, while excited/high-arousal speech opens wider and livelier.

### Step 6: TTS Prosody (API Layer Only)
- **`src/ai/AiTtsService.h` & `src/ai/AiTtsService.cpp`**:
  - Add a lightweight `TtsProsody { float rateScale; float pitchSemitones; }` derived from current `MoodState` / active `Emotion` (e.g., `rateScale` clamped to `[0.90f, 1.15f]`, `pitchSemitones` `[-2.0f, +2.0f]`).
  - Apply `rateScale` in `ttsSarvam()` by modulating `safePace = constrain(ttsPace * prosody.rateScale, 0.50f, 2.00f)` (Sarvam REST API already consumes `"pace"`).
  - For Fish Audio / Gemini TTS: keep prosody pitch/rate hook as a documented no-op (or optional prompt/tag hint only when safe) without breaking their existing request schemas.
  - Preserve all cue-stripping behavior in `src/ai/AiTextTools.cpp` (`cleanForSpeechForProvider` / `stripAudioCues`).

### Testing & Diagnostics
- **New `test/emotion_mood_sim/`** (mirroring `test/stt_vad_sim/` CMake + standalone C++14 host test binary):
  - Unit tests covering:
    1. `SpringValue` settles accurately to target with `dt` clamping and overshoot clamping.
    2. `MoodState` decay moves toward neutral `(0.0, 0.3)` after inactivity threshold.
    3. Bucket hysteresis (`enter=0.60`, `exit=0.45`) prevents rapid flipping across boundary noise.
    4. `[ACTION: emotion happy:0.4]` and legacy `[ACTION: emotion happy]` intensity parsing.
    5. `emotionForMood()` returns valid `Emotion` enum values across the entire `valence [-1,1] x arousal [0,1]` grid (no undefined states).
- **Debug Logging**: Add `MOOD_DEBUG` / `IDLE_DEBUG` 1-line periodic log `[MOOD] v=%.2f a=%.2f (tgt %.2f, %.2f) bucket=%s`.
- **Build Gate**: Verify `pio run -e esp32s3` succeeds cleanly after every step, with one conventional commit per step.

---

## 3. Risks & Mitigations

| Risk | Impact | Mitigation |
|---|---|---|
| **Core 0 / Core 1 race condition** on `MoodState` or `FaceState` | Torn floats, NaN/Inf explosion, watchdog reset | Guard all cross-core `MoodState` writes/snapshots with a dedicated `portMUX_TYPE` spinlock (matching `s_faceStateMux`) and finite/clamp checks in `SpringValue::step()`. |
| **SH1106 I2C frame budget (25–33 ms)** | Dropped FPS or audio/TTS jitter if Core 0 work grows | `drawFace()` updates ~18 scalar `SpringValue` floats + 1 LUT noise lookup (< 0.05 ms on 240 MHz ESP32-S3). Zero heap allocations, zero `String`, zero `expf`/`powf` inside per-pixel loops. |
| **Spring overshoot clamping** | Negative eye/lid height causing `Adafruit_GFX` wrap/artifacts | Clamp every `SpringValue::value` (and reset `velocity = 0` when hitting hard bounds like `lid == 0`) right after `step(dt)`. |
| **Anticipation conflicting with rapid emotion flips** | Twitchy eyes during `ShinchanDance` (420 ms beat) or rapid TTS timeline cues | Gate anticipation by cooldown (>= 350 ms since last gesture) and minimum delta threshold; bypass during `reducedMotionEnabled`, `EMOTION_SLEEPING`, and dance/rapid beat overrides. |
| **Internal SRAM pressure** | TLS handshake failures for Groq/Gemini/Sarvam | Keep `MoodState` and spring bank under ~500 bytes static RAM; put noise LUTs in Flash (`static constexpr` / `PROGMEM`); avoid `String` copies in render loop. |
| **Behavior regression in timed effects** | Broken blink, sigh, yawn, cameo, or sleepy wake/sleep | Keep `FaceIdle` timed effects additive/multiplicative on top of spring-driven base `faceNow` parameters, preserving `s_idleEffectWeight` blend-in/out and `EMOTION_SLEEPING` early return. |

---

## 4. Assumptions

1. **Weather API mapping (`WeatherService.h/.cpp`)**: `WeatherService` stores Open-Meteo WMO `weatherCode` (`int`, `-1` when uninitialized), `weatherTemp` (`float`, °C), `weatherHumidity` (`int`), and `weatherWind` (`float`), guarded by `displayLock()` / `hasValidWeatherData()`. We assume a lightweight cached bias read (updated only when `WeatherService` refreshes or on Core 1 tick, never blocking Core 0 on `displayLock`): sunny/clear (`code 0..1`) gives a mild positive valence/arousal bias (`+0.05, +0.04`), rain/storm (`51..99`) gives a mild cozy/calm bias (`-0.04, -0.05`), and invalid/stale weather gives `0`.
2. **Sarvam & TTS Prosody**: `AiTtsService.cpp` sends `"pace"` to Sarvam (`ttsSarvam`), while `ttsFishAudio` and `ttsGemini` currently do not expose dedicated rate/pitch numeric JSON fields in Kiwi's client. We assume `TtsProsody` modulates Sarvam `"pace"` directly (clamped `0.50..2.00`, rate factor `0.90..1.15`) and acts as a clean no-op hook for Fish/Gemini unless explicit API fields are desired later.
3. **LLM JSON Mood Tag (`{valence, arousal}`)**: Putting an extra JSON block in every LLM response increases latency/tokens and can risk being spoken if TTS streaming starts on sentence 1. Therefore, we will gate `[MOOD: {"valence":..,"arousal":..}]` behind `#define LLM_MOOD_JSON_TAG_ENABLED 0` (off by default, parser + `stripRobotTags()` ready if enabled), while enabling `[ACTION: emotion name:intensity]` by default.
4. **`faceTweenMs` Compatibility**: WebPortal and NVS expose `faceTweenMs` (`0..1000`, default `220`). When `USE_SPRING_FACE_ANIM == 1`: `faceTweenMs == 0` retains instant snap (no spring/anticipation); `faceTweenMs > 0` scales spring natural frequency relative to `220 ms` so existing WebPortal slider still feels responsive.
5. **Single-Core / Host Test Toolchain**: Host-side tests in `test/emotion_mood_sim/` will follow `test/stt_vad_sim/` using CMake + MSVC/g++ (`std=c++14`), testing pure C++ headers/sources without Arduino dependencies.
6. **Git Commit Timing**: Each deliverable step (Steps 1–6 + tests) will be verified with `pio run -e esp32s3` and committed separately once this plan is approved.
