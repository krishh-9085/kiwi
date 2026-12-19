#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/llm/AiLlmService.h"
#include "ai/tts/AiTtsService.h"
#include "hardware/wakeword/WakeWordPreRollInternal.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/FaceEngine.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/wakeword/models/alexa_model_z.h"
#include "hardware/wakeword/models/hey_kiwi_2_model_z.h"
#include "hardware/wakeword/models/hey_kiwi_model_z.h"
#include "hardware/wakeword/models/kiwi_model_z.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"

extern "C" {
#include <miniz.h>
}

#include <Preferences.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>
#include <new>

#include <frontend.h>
#include <frontend_util.h>

#include <tensorflow/lite/core/c/common.h>
#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/schema/schema_generated.h>

// ============================================================
// CONSTANTS & BUFFERS
// ============================================================
static const uint8_t PREPROCESSOR_FEATURE_SIZE = 40;
static const uint8_t FEATURE_DURATION_MS = 30;
static const uint16_t AUDIO_SAMPLE_FREQUENCY = 16000;
static const uint8_t FEATURE_STEP_SIZE_MS = 10;
static const size_t STEP_SAMPLES =
    (FEATURE_STEP_SIZE_MS * AUDIO_SAMPLE_FREQUENCY) /
    1000; // 160 samples (10ms)
static const size_t MAX_SLIDING_WINDOW_SIZE = 8;
static const uint8_t MIN_PRIME_SLICES_10MS =
    36; // ~360ms frontend/PCAN settle after reset (prevents post-TTS noise
        // spike)
static const size_t TENSOR_ARENA_SIZE =
    22656; // Official manifests require 22,348 B (+308 B margin)
static const size_t VARIABLE_ARENA_SIZE = 1024;

// Multi-Model Definitions with Official Manifest Specifications
struct WakeWordModelEntry {
  const char *id;
  const char *name;
  const uint8_t *zData;
  size_t zLength;
  size_t rawLength;
  float defaultCutoff;
  float minCutoff;
  float maxCutoff;
  size_t windowSize;
  bool isHighCutoffProfile;
};

static const WakeWordModelEntry WAKE_WORD_MODELS[] = {
    {"alexa", "Alexa", alexa_model_z, ALEXA_MODEL_Z_LEN, ALEXA_MODEL_RAW_LEN,
     0.90f, 0.10f, 0.99f, 5, true},
    {"hey_kiwi", "Hey Kiwi", hey_kiwi_model_z, HEY_KIWI_MODEL_Z_LEN,
     HEY_KIWI_MODEL_RAW_LEN, 0.94f, 0.10f, 0.99f, 5, true},
    {"kiwi", "Kiwi", kiwi_model_z, KIWI_MODEL_Z_LEN, KIWI_MODEL_RAW_LEN, 0.86f,
     0.10f, 0.99f, 7, true},
    {"hey_kiwi_2", "Hey Kiwi 2.0", hey_kiwi_2_model_z, HEY_KIWI_2_MODEL_Z_LEN,
     HEY_KIWI_2_MODEL_RAW_LEN, 0.94f, 0.10f, 0.99f, 5, true}};
static const size_t NUM_WAKE_WORD_MODELS =
    sizeof(WAKE_WORD_MODELS) / sizeof(WAKE_WORD_MODELS[0]);

// Mutex protecting frontend state, interpreter and window buffers across cores
static SemaphoreHandle_t s_wwMutex = nullptr;

static std::atomic<uint8_t> s_activeModelIndex{WAKE_WORD_KIWI};
static size_t s_sliding_window_size = 5;
static std::atomic<float> s_probability_cutoff{0.86f};
static std::atomic<float> s_gain{8.0f};
static std::atomic<bool> s_enable_spike_trigger{false};

// Frontend State
static FrontendConfig s_frontend_config;
static FrontendState s_frontend_state;
static bool s_frontend_initialized = false;

static std::atomic<bool> s_resetPending{false};

// TFLite Micro Memory Arenas & single active decompressed flatbuffer model
// (Hot arenas prefer internal SRAM for 2-3x faster inference, with PSRAM
// fallback)
static uint8_t *s_tensor_arena = nullptr;
static uint8_t *s_variable_arena = nullptr;
static uint8_t *s_loadedModelBuf = nullptr;
static uint8_t s_loadedModelIdx = 0xFF;

static uint8_t *allocAlignedArena(size_t bytes, bool preferInternal = false) {
  if (preferInternal) {
    void *p = heap_caps_aligned_alloc(16, bytes,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p)
      return (uint8_t *)p;
  }
  if (psramFound()) {
    void *p =
        heap_caps_aligned_alloc(16, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p)
      return (uint8_t *)p;
  }
  return (uint8_t *)heap_caps_aligned_alloc(
      16, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

static bool ensureWakeWordArenas() {
  if (!s_tensor_arena) {
    s_tensor_arena = allocAlignedArena(TENSOR_ARENA_SIZE, true);
  }
  if (!s_variable_arena) {
    s_variable_arena = allocAlignedArena(VARIABLE_ARENA_SIZE, true);
  }
  return s_tensor_arena != nullptr && s_variable_arena != nullptr;
}


static tflite::MicroMutableOpResolver<12> *s_op_resolver = nullptr;
static tflite::MicroAllocator *s_micro_allocator = nullptr;
static tflite::MicroResourceVariables *s_micro_resource_vars = nullptr;
static tflite::MicroInterpreter *s_interpreter = nullptr;

static uint8_t s_current_stride_step = 0;
static uint8_t s_sliding_window[MAX_SLIDING_WINDOW_SIZE] = {0};
static size_t s_sliding_index = 0;
static int16_t s_ignore_windows = -6;

static TaskHandle_t s_wakeWordTaskHandle = nullptr;
static std::atomic<bool> s_wakeWordRunning{false};
static std::atomic<bool> s_wakeWordStopRequested{false};
static std::atomic<bool> s_isListening{false};
static std::atomic<uint32_t> s_suppressWakeWordUntil{0};

static float s_prevIn = 0.0f;
static float s_prevOut = 0.0f;
static bool s_dcPrimed = false;
static float s_voicePeakEnv = 0.0f;
static float s_voiceMeanEnv = 0.0f;
static float s_noiseMeanEnv = 20.0f;
static float s_voiceHfPeakEnv = 0.0f;
static float s_prevDcSample = 0.0f;

static inline float applyDcFilterSample(float x) {
  if (!s_dcPrimed) {
    s_prevIn = x;
    s_prevOut = 0.0f;
    s_dcPrimed = true;
    return 0.0f;
  }
  float y = x - s_prevIn + 0.995f * s_prevOut;
  s_prevIn = x;
  s_prevOut = y;
  return y;
}

extern void preWakeArmBridgeOnWake();
extern void preWakeCleanup();

// Forward declarations
static void wakeWordTask(void *params);
static bool registerOps(tflite::MicroMutableOpResolver<12> &resolver);
static bool loadModelInternal(uint8_t modelIndex, float preservedCutoff,
                              bool allowRollback);
static void wakeWordResetLocked();
static void wakeWordCleanupResources();

// ============================================================
// OPERATOR REGISTRATION
// ============================================================
// Minimal 12-op resolver matching alexa.tflite (strips 8 unused TFLM kernels)
static bool registerOps(tflite::MicroMutableOpResolver<12> &resolver) {
  if (resolver.AddCallOnce() != kTfLiteOk)
    return false;
  if (resolver.AddVarHandle() != kTfLiteOk)
    return false;
  if (resolver.AddReshape() != kTfLiteOk)
    return false;
  if (resolver.AddReadVariable() != kTfLiteOk)
    return false;
  if (resolver.AddStridedSlice() != kTfLiteOk)
    return false;
  if (resolver.AddConcatenation() != kTfLiteOk)
    return false;
  if (resolver.AddAssignVariable() != kTfLiteOk)
    return false;
  if (resolver.AddConv2D() != kTfLiteOk)
    return false;
  if (resolver.AddFullyConnected() != kTfLiteOk)
    return false;
  if (resolver.AddLogistic() != kTfLiteOk)
    return false;
  if (resolver.AddQuantize() != kTfLiteOk)
    return false;
  if (resolver.AddDepthwiseConv2D() != kTfLiteOk)
    return false;
  return true;
}

// ============================================================
// MODEL LOADER & RUNTIME SWITCHING (WITH ROLLBACK & MUTEX)
// ============================================================
static void wakeWordCleanupResources() {
  if (s_wakeWordTaskHandle) {
    s_wakeWordRunning.store(false);
    s_wakeWordStopRequested.store(true, std::memory_order_release);
    uint32_t t0 = millis();
    while (s_wakeWordTaskHandle != nullptr &&
           (uint32_t)(millis() - t0) < 300UL) {
      vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (s_wakeWordTaskHandle != nullptr) {
      vTaskDelete(s_wakeWordTaskHandle);
      s_wakeWordTaskHandle = nullptr;
    }
    s_wakeWordStopRequested.store(false, std::memory_order_release);
  }
  if (s_interpreter) {
    delete s_interpreter;
    s_interpreter = nullptr;
  }
  s_micro_resource_vars = nullptr;
  s_micro_allocator = nullptr;
  if (s_variable_arena) {
    heap_caps_free(s_variable_arena);
    s_variable_arena = nullptr;
  }
  if (s_tensor_arena) {
    heap_caps_free(s_tensor_arena);
    s_tensor_arena = nullptr;
  }
  if (s_loadedModelBuf) {
    heap_caps_free(s_loadedModelBuf);
    s_loadedModelBuf = nullptr;
    s_loadedModelIdx = 0xFF;
  }
  if (s_op_resolver) {
    delete s_op_resolver;
    s_op_resolver = nullptr;
  }
  if (s_frontend_initialized) {
    FrontendFreeStateContents(&s_frontend_state);
    s_frontend_initialized = false;
  }
  preWakeCleanup();
  if (s_wwMutex) {
    vSemaphoreDelete(s_wwMutex);
    s_wwMutex = nullptr;
  }
}

// Decompress zlib model using heap-allocated tinfl_decompressor (~10.5KB) so
// calling wakeWordSetModel() from loopTask (/save or /do) never overflows
// stack.
static size_t inflateModelHeap(uint8_t *outBuf, size_t outLen,
                               const uint8_t *srcBuf, size_t srcLen) {
  tinfl_decompressor *decomp =
      (tinfl_decompressor *)malloc(sizeof(tinfl_decompressor));
  if (!decomp)
    return 0;
  tinfl_init(decomp);
  size_t inBytes = srcLen;
  size_t outBytes = outLen;
  tinfl_status st = tinfl_decompress(
      decomp, (const mz_uint8 *)srcBuf, &inBytes, (mz_uint8 *)outBuf,
      (mz_uint8 *)outBuf, &outBytes,
      TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
  free(decomp);
  return (st == TINFL_STATUS_DONE) ? outBytes : 0;
}

static bool loadModelInternal(uint8_t modelIndex, float preservedCutoff,
                              bool allowRollback) {
  if (!s_op_resolver) {
    Serial.println("[WAKEWORD] ERROR: OpResolver not initialized!");
    return false;
  }
  if (modelIndex >= NUM_WAKE_WORD_MODELS) {
    modelIndex = 0;
  }
  uint8_t prevIndex = s_activeModelIndex.load();
  float prevCutoff = s_probability_cutoff.load();
  bool hadPrevInterpreter = (s_interpreter != nullptr);
  const WakeWordModelEntry &entry = WAKE_WORD_MODELS[modelIndex];

  if (entry.windowSize < 1 || entry.windowSize > MAX_SLIDING_WINDOW_SIZE) {
    Serial.printf("[WAKEWORD] ERROR: Invalid windowSize %zu for '%s'\n",
                  entry.windowSize, entry.name);
    return false;
  }

  Serial.printf("[WAKEWORD] Loading model '%s' (%zu B -> %zu B z)...\n",
                entry.name, entry.rawLength, entry.zLength);

  uint8_t *nextModelBuf = nullptr;
  auto cleanupAndRollback = [&]() -> bool {
    if (s_interpreter) {
      delete s_interpreter;
      s_interpreter = nullptr;
    }
    s_micro_resource_vars = nullptr;
    s_micro_allocator = nullptr;
    if (nextModelBuf) {
      heap_caps_free(nextModelBuf);
      nextModelBuf = nullptr;
    }
    if (s_variable_arena)
      memset(s_variable_arena, 0, VARIABLE_ARENA_SIZE);
    if (s_tensor_arena)
      memset(s_tensor_arena, 0, TENSOR_ARENA_SIZE);
    if (allowRollback && hadPrevInterpreter && modelIndex != prevIndex &&
        prevIndex < NUM_WAKE_WORD_MODELS) {
      Serial.printf("[WAKEWORD] Rolling back to '%s'...\n",
                    WAKE_WORD_MODELS[prevIndex].name);
      (void)loadModelInternal(prevIndex, prevCutoff, false);
    }
    return false;
  };

  const uint8_t *modelPtr = nullptr;
  if (s_loadedModelBuf && s_loadedModelIdx == modelIndex) {
    modelPtr = s_loadedModelBuf;
  } else {
    // Free previous interpreter & decompressed model buffer BEFORE inflating
    // the new model so ESP32-S3 (No PSRAM) never holds two ~55-65KB models at
    // once.
    if (s_interpreter) {
      delete s_interpreter;
      s_interpreter = nullptr;
    }
    s_micro_resource_vars = nullptr;
    s_micro_allocator = nullptr;
    if (s_loadedModelBuf) {
      heap_caps_free(s_loadedModelBuf);
      s_loadedModelBuf = nullptr;
      s_loadedModelIdx = 0xFF;
    }
    nextModelBuf = allocAlignedArena(entry.rawLength, false);
    if (!nextModelBuf) {
      Serial.println("[WAKEWORD] ERROR: Out of memory for model inflate!");
      return cleanupAndRollback();
    }
    size_t decBytes = inflateModelHeap(nextModelBuf, entry.rawLength,
                                       entry.zData, entry.zLength);
    if (decBytes != entry.rawLength) {
      Serial.printf("[WAKEWORD] ERROR: Model inflate failed (%zu != %zu)\n",
                    decBytes, entry.rawLength);
      heap_caps_free(nextModelBuf);
      nextModelBuf = nullptr;
      return cleanupAndRollback();
    }
    modelPtr = nextModelBuf;
  }

  const tflite::Model *model = tflite::GetModel(modelPtr);
  if (!model || model->version() != TFLITE_SCHEMA_VERSION) {
    Serial.printf(
        "[WAKEWORD] ERROR: Model schema mismatch for '%s' (%lu vs %d)\n",
        entry.name, model ? model->version() : 0, TFLITE_SCHEMA_VERSION);
    if (nextModelBuf) {
      heap_caps_free(nextModelBuf);
      nextModelBuf = nullptr;
    }
    return cleanupAndRollback();
  }

  if (s_interpreter) {
    delete s_interpreter;
    s_interpreter = nullptr;
  }
  if (nextModelBuf) {
    if (s_loadedModelBuf) {
      heap_caps_free(s_loadedModelBuf);
    }
    s_loadedModelBuf = nextModelBuf;
    s_loadedModelIdx = modelIndex;
    nextModelBuf = nullptr;
  }

  // Allocate & clear arenas for fresh tensor placement
  if (!ensureWakeWordArenas()) {
    Serial.println("[WAKEWORD] ERROR: Failed to allocate TFLite arenas!");
    return cleanupAndRollback();
  }
  memset(s_variable_arena, 0, VARIABLE_ARENA_SIZE);
  memset(s_tensor_arena, 0, TENSOR_ARENA_SIZE);

  s_micro_allocator =
      tflite::MicroAllocator::Create(s_variable_arena, VARIABLE_ARENA_SIZE);
  if (!s_micro_allocator) {
    Serial.println("[WAKEWORD] ERROR: Failed to create MicroAllocator!");
    return cleanupAndRollback();
  }
  s_micro_resource_vars =
      tflite::MicroResourceVariables::Create(s_micro_allocator, 20);
  if (!s_micro_resource_vars) {
    Serial.println(
        "[WAKEWORD] ERROR: Failed to create MicroResourceVariables!");
    return cleanupAndRollback();
  }

  s_interpreter = new (std::nothrow)
      tflite::MicroInterpreter(model, *s_op_resolver, s_tensor_arena,
                               TENSOR_ARENA_SIZE, s_micro_resource_vars);
  if (!s_interpreter) {
    Serial.println("[WAKEWORD] ERROR: Failed to create MicroInterpreter!");
    return cleanupAndRollback();
  }

  if (s_interpreter->AllocateTensors() != kTfLiteOk) {
    Serial.println("[WAKEWORD] ERROR: AllocateTensors() failed!");
    return cleanupAndRollback();
  }

  TfLiteTensor *input = s_interpreter->input(0);
  TfLiteTensor *output = s_interpreter->output(0);
  bool validTensors =
      (input != nullptr) && (output != nullptr) && (input->dims != nullptr) &&
      (output->dims != nullptr) && (input->dims->size == 3) &&
      (input->dims->data[0] == 1) && (input->dims->data[1] >= 1) &&
      (input->dims->data[2] == PREPROCESSOR_FEATURE_SIZE) &&
      (input->type == kTfLiteInt8) && (output->dims->size == 2) &&
      (output->dims->data[0] == 1) && (output->dims->data[1] >= 1) &&
      (output->type == kTfLiteUInt8 || output->type == kTfLiteInt8);
  if (!validTensors) {
    Serial.println("[WAKEWORD] ERROR: Tensor shape/type validation failed!");
    return cleanupAndRollback();
  }

  s_activeModelIndex.store(modelIndex);
  s_sliding_window_size = entry.windowSize;

  // Validate preserved cutoff against target model's range; otherwise fall back
  // to manifest default
  float targetCutoff = entry.defaultCutoff;
  if (preservedCutoff >= entry.minCutoff &&
      preservedCutoff <= entry.maxCutoff) {
    targetCutoff = preservedCutoff;
  }
  s_probability_cutoff.store(targetCutoff);
  wakeWordCutoff = targetCutoff;

  Serial.printf(
      "[WAKEWORD] Model '%s' ready! In: [%d,%d,%d] (type %d), Out: [%d,%d] "
      "(type %d), Cutoff: %.2f (range %.2f-%.2f, window %zu)\n",
      entry.name, input->dims->data[0], input->dims->data[1],
      input->dims->data[2], input->type, output->dims->data[0],
      output->dims->data[1], output->type, targetCutoff, entry.minCutoff,
      entry.maxCutoff, s_sliding_window_size);
  Serial.printf("[WAKEWORD] Arena used: %u / %u bytes\n",
                (unsigned int)s_interpreter->arena_used_bytes(),
                (unsigned int)TENSOR_ARENA_SIZE);

  wakeWordResetLocked();
  return true;
}

// ============================================================
// INITIALIZATION
// ============================================================
bool wakeWordInit() {
  Serial.println("[WAKEWORD] Initializing microWakeWord engine...");
  if (s_wakeWordTaskHandle) {
    wakeWordCleanupResources();
  }
  if (s_frontend_initialized) {
    FrontendFreeStateContents(&s_frontend_state);
    s_frontend_initialized = false;
  }

  // Mutex initialization
  if (!s_wwMutex) {
    s_wwMutex = xSemaphoreCreateMutex();
    if (!s_wwMutex) {
      Serial.println("[WAKEWORD] ERROR: Failed to create s_wwMutex!");
      return false;
    }
  }

  // Initialize Pre-Wake Ring-Buffer in PSRAM (warn if bridge unavailable)
  if (!ensurePreWakeMutex()) {
    Serial.println("[WAKEWORD] ERROR: Failed to create s_preWakeMutex!");
    wakeWordCleanupResources();
    return false;
  }
  if (!preWakeBufferInit()) {
    Serial.println(
        "[PRE-WAKE] WARN: Ring buffer allocation failed (bridge disabled)");
  }

  // Sync runtime settings from AppConfig
  float g = wakeWordGain;
  if (!isfinite(g) || g < 0.2f || g > 10.0f) {
    g = 1.0f;
    wakeWordGain = g;
  }
  s_gain.store(g);
  s_enable_spike_trigger.store(wakeWordSpikeTrigger);

  // 1. Setup Mel-filterbank preprocessor frontend
  s_frontend_config.window.size_ms = FEATURE_DURATION_MS;
  s_frontend_config.window.step_size_ms = FEATURE_STEP_SIZE_MS;
  s_frontend_config.filterbank.num_channels = PREPROCESSOR_FEATURE_SIZE;
  s_frontend_config.filterbank.lower_band_limit = 125.0f;
  s_frontend_config.filterbank.upper_band_limit = 7500.0f;
  s_frontend_config.noise_reduction.smoothing_bits = 10;
  s_frontend_config.noise_reduction.even_smoothing = 0.025f;
  s_frontend_config.noise_reduction.odd_smoothing = 0.06f;
  s_frontend_config.noise_reduction.min_signal_remaining = 0.05f;
  s_frontend_config.pcan_gain_control.enable_pcan = 1;
  s_frontend_config.pcan_gain_control.strength = 0.95f;
  s_frontend_config.pcan_gain_control.offset = 80.0f;
  s_frontend_config.pcan_gain_control.gain_bits = 21;
  s_frontend_config.log_scale.enable_log = 1;
  s_frontend_config.log_scale.scale_shift = 6;

  if (!FrontendPopulateState(&s_frontend_config, &s_frontend_state,
                             AUDIO_SAMPLE_FREQUENCY)) {
    Serial.println("[WAKEWORD] ERROR: FrontendPopulateState failed!");
    wakeWordCleanupResources();
    return false;
  }
  s_frontend_initialized = true;

  // 2. Setup TFLite Micro Operation Resolver
  if (!s_op_resolver) {
    s_op_resolver = new (std::nothrow) tflite::MicroMutableOpResolver<12>();
    if (!s_op_resolver || !registerOps(*s_op_resolver)) {
      Serial.println("[WAKEWORD] ERROR: Failed to register TFLite Micro ops!");
      wakeWordCleanupResources();
      return false;
    }
  }

  // 3. Always load model with user-saved cutoff preserved (no rollback on
  // initial boot)
  float savedCutoff = wakeWordCutoff;
  if (!loadModelInternal(wakeWordModel, savedCutoff, false)) {
    Serial.println("[WAKEWORD] ERROR: Initial loadModelInternal failed!");
    wakeWordCleanupResources();
    return false;
  }

  // Task runs unconditionally; running flag gates listening
  s_wakeWordRunning.store(wakeWordEnabled.load());

  // 4. Launch FreeRTOS background task pinned to Core 0 (leaving Core 1 for UI
  // & Face)
  if (!s_wakeWordTaskHandle) {
    BaseType_t res = xTaskCreatePinnedToCore(wakeWordTask, "wake_word_task",
                                             6144, // 6 KB stack
                                             NULL,
                                             1, // Priority 1
                                             &s_wakeWordTaskHandle,
                                             0 // Core 0
    );

    if (res != pdPASS) {
      Serial.println("[WAKEWORD] ERROR: Failed to create wakeWordTask!");
      wakeWordCleanupResources();
      return false;
    }
  }

  // Ignore initial boot chimes & RX DC-filter settle transient before listening
  s_suppressWakeWordUntil.store(millis() + 1800UL);

  Serial.printf("[WAKEWORD] Active listener '%s' initialized on Core 0 "
                "(cutoff=%.2f, gain=%.1fx, micSlot=%d%s, running=%s)\n",
                wakeWordGetModelName(), s_probability_cutoff.load(),
                s_gain.load(), getMicSlot(),
                isMicSlotLocked() ? "[locked]" : "",
                s_wakeWordRunning.load() ? "YES" : "PAUSED");
  return true;
}

// ============================================================
// RESET & TUNING
// ============================================================
static void wakeWordResetLocked() {
  s_resetPending.store(false, std::memory_order_release);
  s_current_stride_step = 0;
  s_sliding_index = 0;
  for (size_t k = 0; k < MAX_SLIDING_WINDOW_SIZE; k++) {
    s_sliding_window[k] = 0;
  }
  uint8_t stride =
      (s_interpreter && s_interpreter->input(0) &&
       s_interpreter->input(0)->dims &&
       s_interpreter->input(0)->dims->size >= 2)
          ? (uint8_t)max(1, (int)s_interpreter->input(0)->dims->data[1])
          : 3;
  int16_t minInfers = (int16_t)((MIN_PRIME_SLICES_10MS + stride - 1) / stride);
  if (minInfers < 3) {
    minInfers = 3;
  }
  s_ignore_windows = -minInfers;
  s_prevIn = 0.0f;
  s_prevOut = 0.0f;
  s_dcPrimed = false;
  s_voicePeakEnv = 0.0f;
  s_voiceMeanEnv = 0.0f;
  s_noiseMeanEnv = 20.0f;
  s_voiceHfPeakEnv = 0.0f;
  s_prevDcSample = 0.0f;
  if (s_frontend_initialized) {
    FrontendReset(&s_frontend_state);
  }
  if (s_interpreter) {
    s_interpreter->Reset();
  }
}

void wakeWordReset() {
  if (s_wwMutex)
    xSemaphoreTake(s_wwMutex, portMAX_DELAY);
  wakeWordResetLocked();
  if (s_wwMutex)
    xSemaphoreGive(s_wwMutex);
}

void wakeWordStart() {
  s_wakeWordRunning.store(true);
  wakeWordReset();
}

void wakeWordStop() {
  s_wakeWordRunning.store(false);
  s_isListening.store(false);
  wakeWordReset();
}

void wakeWordSuppressUntil(uint32_t untilMs) {
  uint32_t now = millis();
  uint32_t cur = s_suppressWakeWordUntil.load();
  bool wasSuppressed = (cur != 0 && (int32_t)(cur - now) > 0);
  // Never let a short chime tail overwrite a longer active suppression window
  if (!wasSuppressed || (int32_t)(untilMs - cur) > 0) {
    s_suppressWakeWordUntil.store(untilMs);
  }
  // Defer mutex-guarded reset to wakeWordTask on Core 0 so Core 1 never stalls
  // on portMAX_DELAY mid-inference at TTS end/abort/tones.
  s_resetPending.store(true, std::memory_order_release);
  if (!wasSuppressed) {
    preWakeReset();
  }
}

bool wakeWordAcquireMic(uint32_t maxWaitMs) {
  s_sttMicYield.store(true, std::memory_order_seq_cst);
  s_preWakeBridgeActive.store(false, std::memory_order_seq_cst);
  uint32_t t0 = millis();
  while ((s_wwInRxRead.load(std::memory_order_seq_cst) ||
          s_bridgeInRead.load(std::memory_order_seq_cst)) &&
         (millis() - t0 < maxWaitMs)) {
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  if (s_wwInRxRead.load(std::memory_order_seq_cst) ||
      s_bridgeInRead.load(std::memory_order_seq_cst)) {
    return false;
  }
  uint32_t elapsed = millis() - t0;
  uint32_t rem = (elapsed < maxWaitMs) ? (maxWaitMs - elapsed) : 1;
  if (audioRxLock(rem)) {
    audioRxUnlock();
    return true;
  }
  return false;
}

void wakeWordReleaseMic() {
  s_sttMicYield.store(false, std::memory_order_release);
}

void wakeWordSetSensitivity(float cutoff) {
  if (!isfinite(cutoff)) {
    Serial.println("[WAKEWORD] WARN: Ignoring non-finite cutoff");
    return;
  }
  float minC = 0.10f;
  float maxC = 0.99f;
  if (s_wwMutex)
    xSemaphoreTake(s_wwMutex, portMAX_DELAY);
  uint8_t idx = s_activeModelIndex.load();
  if (idx < NUM_WAKE_WORD_MODELS) {
    minC = WAKE_WORD_MODELS[idx].minCutoff;
    maxC = WAKE_WORD_MODELS[idx].maxCutoff;
  }
  if (cutoff < minC)
    cutoff = minC;
  if (cutoff > maxC)
    cutoff = maxC;
  s_probability_cutoff.store(cutoff);
  wakeWordCutoff = cutoff;
  if (s_wwMutex)
    xSemaphoreGive(s_wwMutex);
  Serial.printf("[WAKEWORD] Sensitivity cutoff updated: %.2f\n", cutoff);
}

float wakeWordGetSensitivity() {
  float c = s_probability_cutoff.load();
  if (s_wwMutex && xSemaphoreTake(s_wwMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    c = s_probability_cutoff.load();
    xSemaphoreGive(s_wwMutex);
  }
  return c;
}

bool wakeWordIsEnabled() { return wakeWordEnabled.load(); }

void wakeWordSetEnabled(bool en) {
  wakeWordEnabled.store(en);
  if (en) {
    wakeWordStart();
  } else {
    wakeWordStop();
  }
}

bool wakeWordParseModelIndex(const String &arg, uint8_t &outIdx) {
  String s = arg;
  s.trim();
  s.toLowerCase();
  if (s == "0" || s == "alexa") {
    outIdx = WAKE_WORD_ALEXA;
    return true;
  }
  if (s == "1" || s == "hey_kiwi" || s == "hey kiwi" || s == "heykiwi") {
    outIdx = WAKE_WORD_HEY_KIWI;
    return true;
  }
  if (s == "2" || s == "kiwi") {
    outIdx = WAKE_WORD_KIWI;
    return true;
  }
  if (s == "3" || s == "hey_kiwi_2" || s == "hey kiwi 2" ||
      s == "hey kiwi 2.0" || s == "heykiwi2") {
    outIdx = WAKE_WORD_HEY_KIWI_2;
    return true;
  }
  return false;
}

static float s_cachedCutoffs[NUM_WAKE_WORD_MODELS] = {0.90f, 0.94f, 0.86f, 0.94f};
static bool s_cachedCutoffLoaded[NUM_WAKE_WORD_MODELS] = {false, false, false, false};

static void formatWakeWordCutKey(uint8_t modelIndex, char *buf, size_t len) {
  snprintf(buf, len, "ww_cut_%u", (unsigned)modelIndex);
}

void wakeWordPersistCutoff(uint8_t modelIndex, float cutoff) {
  if (modelIndex >= NUM_WAKE_WORD_MODELS || !isfinite(cutoff))
    return;
  float clamped = constrain(cutoff, WAKE_WORD_MODELS[modelIndex].minCutoff,
                            WAKE_WORD_MODELS[modelIndex].maxCutoff);
  s_cachedCutoffs[modelIndex] = clamped;
  s_cachedCutoffLoaded[modelIndex] = true;
  char key[12];
  formatWakeWordCutKey(modelIndex, key, sizeof(key));
  Preferences p;
  if (p.begin("myrobot", false)) {
    p.putFloat(key, clamped);
    if (modelIndex == wakeWordGetModel()) {
      p.putFloat("ww_cutoff", clamped);
    }
    p.end();
  }
}

float wakeWordGetDefaultCutoff(uint8_t modelIndex) {
  if (modelIndex >= NUM_WAKE_WORD_MODELS)
    return 0.86f;
  return WAKE_WORD_MODELS[modelIndex].defaultCutoff;
}

const char *wakeWordGetModelNameFor(uint8_t modelIndex) {
  if (modelIndex < NUM_WAKE_WORD_MODELS)
    return WAKE_WORD_MODELS[modelIndex].name;
  return "Unknown";
}

float wakeWordGetCachedCutoffForModel(uint8_t modelIndex) {
  if (modelIndex >= NUM_WAKE_WORD_MODELS)
    return 0.86f;
  if (!s_cachedCutoffLoaded[modelIndex]) {
    return wakeWordLoadCutoffForModel(modelIndex, nullptr);
  }
  return s_cachedCutoffs[modelIndex];
}

float wakeWordLoadCutoffForModel(uint8_t modelIndex, const char **outSource) {
  if (modelIndex >= NUM_WAKE_WORD_MODELS) {
    if (outSource)
      *outSource = "manifest-default";
    return 0.86f;
  }
  float defVal = WAKE_WORD_MODELS[modelIndex].defaultCutoff;
  char key[12];
  formatWakeWordCutKey(modelIndex, key, sizeof(key));
  Preferences p;
  float val = defVal;
  const char *src = "manifest-default";
  if (p.begin("myrobot", true)) {
    if (p.isKey(key)) {
      float stored = p.getFloat(key, defVal);
      if (isfinite(stored) &&
          stored >= WAKE_WORD_MODELS[modelIndex].minCutoff &&
          stored <= WAKE_WORD_MODELS[modelIndex].maxCutoff) {
        val = stored;
        src = "per-model";
      }
    }
    p.end();
  }
  s_cachedCutoffs[modelIndex] = val;
  s_cachedCutoffLoaded[modelIndex] = true;
  if (outSource)
    *outSource = src;
  return val;
}

bool wakeWordSetModel(uint8_t modelIndex) {
  if (modelIndex >= NUM_WAKE_WORD_MODELS)
    return false;
  if (modelIndex == s_activeModelIndex.load() && s_interpreter != nullptr) {
    wakeWordModel = modelIndex;
    Preferences p;
    if (p.begin("myrobot", false)) {
      p.putUChar("ww_model", wakeWordModel);
      p.end();
    }
    wakeWordPersistCutoff(modelIndex, wakeWordCutoff);
    Serial.printf("[WAKEWORD] Model kept -> %s | cutoff=%.2f (source=per-model)\n",
                  WAKE_WORD_MODELS[modelIndex].name, wakeWordCutoff);
    return true; // Already loaded
  }

  if (s_wwMutex)
    xSemaphoreTake(s_wwMutex, portMAX_DELAY);

  uint8_t prevIdx = s_activeModelIndex.load();
  if (prevIdx < NUM_WAKE_WORD_MODELS) {
    wakeWordPersistCutoff(prevIdx, wakeWordCutoff);
  }

  bool wasRunning = s_wakeWordRunning.load();
  s_wakeWordRunning.store(false);
  s_isListening.store(false);

  const char *cutSource = "manifest-default";
  float targetCutoff = wakeWordLoadCutoffForModel(modelIndex, &cutSource);
  bool ok = loadModelInternal(modelIndex, targetCutoff, true);
  if (ok) {
    wakeWordModel = modelIndex;
    wakeWordPersistCutoff(modelIndex, wakeWordCutoff);
    Serial.printf("[WAKEWORD] Model switch -> %s | cutoff=%.2f (source=%s)\n",
                  WAKE_WORD_MODELS[modelIndex].name, wakeWordCutoff, cutSource);
  }

  s_wakeWordRunning.store(wasRunning && wakeWordEnabled.load());

  if (s_wwMutex)
    xSemaphoreGive(s_wwMutex);

  return ok;
}

uint8_t wakeWordGetModel() { return s_activeModelIndex.load(); }

bool wakeWordIsInitialized() { return s_interpreter != nullptr; }

void wakeWordSeedModelIndex(uint8_t modelIndex) {
  if (modelIndex < NUM_WAKE_WORD_MODELS && s_interpreter == nullptr) {
    s_activeModelIndex.store(modelIndex);
  }
}

const char *wakeWordGetModelName() {
  uint8_t idx = s_activeModelIndex.load();
  if (idx < NUM_WAKE_WORD_MODELS) {
    return WAKE_WORD_MODELS[idx].name;
  }
  return "Unknown";
}

bool wakeWordIsListening() { return s_isListening.load(); }

void wakeWordSetGain(float gain) {
  if (!isfinite(gain)) {
    Serial.println("[WAKEWORD] WARN: Ignoring non-finite gain");
    return;
  }
  if (gain < 0.5f)
    gain = 0.5f;
  if (gain > 20.0f)
    gain = 20.0f;
  if (s_wwMutex)
    xSemaphoreTake(s_wwMutex, portMAX_DELAY);
  s_gain.store(gain);
  wakeWordGain = gain;
  if (s_wwMutex)
    xSemaphoreGive(s_wwMutex);
  Serial.printf("[WAKEWORD] Input gain updated: %.2fx (soft-knee %s)\n", gain,
                (gain == 1.0f) ? "BYPASS" : "ACTIVE");
}

float wakeWordGetGain() { return s_gain.load(); }

void wakeWordSetSpikeTrigger(bool en) {
  if (s_wwMutex)
    xSemaphoreTake(s_wwMutex, portMAX_DELAY);
  s_enable_spike_trigger.store(en);
  wakeWordSpikeTrigger = en;
  if (s_wwMutex)
    xSemaphoreGive(s_wwMutex);
  Serial.printf("[WAKEWORD] Secondary spike trigger: %s\n",
                en ? "ENABLED" : "DISABLED (pure avg)");
}

bool wakeWordGetSpikeTrigger() { return s_enable_spike_trigger.load(); }

void wakeWordPrintStatus() {
  uint8_t idx = s_activeModelIndex.load();
  bool running = s_wakeWordRunning.load();
  bool listening = s_isListening.load();
  float cutoff = s_probability_cutoff.load();
  float savedCutoff = wakeWordCutoff;
  size_t winSize = s_sliding_window_size;
  float gain = s_gain.load();
  bool spike = s_enable_spike_trigger.load();

  if (s_wwMutex && xSemaphoreTake(s_wwMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    idx = s_activeModelIndex.load();
    running = s_wakeWordRunning.load();
    listening = s_isListening.load();
    cutoff = s_probability_cutoff.load();
    savedCutoff = wakeWordCutoff;
    winSize = s_sliding_window_size;
    gain = s_gain.load();
    spike = s_enable_spike_trigger.load();
    xSemaphoreGive(s_wwMutex);
  }
  if (idx >= NUM_WAKE_WORD_MODELS)
    idx = 0;
  const WakeWordModelEntry &entry = WAKE_WORD_MODELS[idx];
  Serial.println("================= WAKE WORD ENGINE STATUS =================");
  Serial.printf("  Active Model    : [%u] %s\n", idx, entry.name);
  Serial.printf("  Running / Listen: %s / %s\n", running ? "YES" : "NO",
                listening ? "YES" : "NO");
  Serial.printf("  Sensitivity     : active=%.2f, saved=%.2f (manifest "
                "def=%.2f, min=%.2f, max=%.2f)\n",
                cutoff, savedCutoff, entry.defaultCutoff, entry.minCutoff,
                entry.maxCutoff);
  Serial.printf("  Window Size     : %zu slices\n", winSize);
  Serial.printf("  Input Gain      : %.2fx (%s)\n", gain,
                (gain == 1.0f) ? "Bypass Soft-Knee" : "Soft-Knee Active");
  Serial.printf("  Spike Clause    : %s\n",
                spike ? "ON (legacy fallback)" : "OFF (pure average trigger)");
  Serial.printf("  Mic Slot        : %d (%s, lock=%s)\n", getMicSlot(),
                (getMicSlot() == 1) ? "Right" : "Left",
                isMicSlotLocked() ? "LOCKED" : "auto-detect");
  Serial.println("===========================================================");
}

void wakeWordProcessSerialCommand(const String &cmd) {
  String c = cmd;
  c.trim();
  if (c.equalsIgnoreCase("ww status") || c.equalsIgnoreCase("ww")) {
    wakeWordPrintStatus();
    return;
  }

  auto parseStrictFloat = [](const String &raw, float &out) -> bool {
    String s = raw;
    s.trim();
    if (s.length() == 0) return false;
    bool hasDigit = false, hasDot = false;
    for (int i = 0; i < (int)s.length(); i++) {
      char ch = s[i];
      if (ch >= '0' && ch <= '9') { hasDigit = true; continue; }
      if (ch == '.' && !hasDot) { hasDot = true; continue; }
      if ((ch == '+' || ch == '-') && i == 0) continue;
      return false;
    }
    if (!hasDigit) return false;
    float v = s.toFloat();
    if (!isfinite(v)) return false;
    out = v;
    return true;
  };

  if (c.startsWith("ww gain ") || c.startsWith("ww_gain ")) {
    float g = 0.0f;
    if (!parseStrictFloat(c.substring(c.indexOf(' ', 3) + 1), g)) {
      Serial.println("[WAKEWORD] Invalid gain value (expected number, e.g. ww gain 8.0)");
      return;
    }
    wakeWordSetGain(g);
    Preferences p;
    p.begin("myrobot", false);
    p.putFloat("ww_gain", wakeWordGain);
    p.end();
    return;
  }

  if (c.startsWith("ww cutoff ") || c.startsWith("ww_cutoff ")) {
    float co = 0.0f;
    if (!parseStrictFloat(c.substring(c.indexOf(' ', 3) + 1), co)) {
      Serial.println("[WAKEWORD] Invalid cutoff value (expected number, e.g. ww cutoff 0.86)");
      return;
    }
    wakeWordSetSensitivity(co);
    wakeWordPersistCutoff(wakeWordModel, wakeWordCutoff);
    return;
  }

  if (c.startsWith("ww model ") || c.startsWith("ww_model ")) {
    uint8_t mIdx = WAKE_WORD_ALEXA;
    if (!wakeWordParseModelIndex(c.substring(c.indexOf(' ', 3) + 1), mIdx)) {
      Serial.println(
          "[WAKEWORD] Invalid model! Available: 0 (Alexa), 1 (Hey Kiwi), 2 (Kiwi), 3 (Hey Kiwi 2.0).");
      return;
    }
    if (wakeWordSetModel(mIdx)) {
      Preferences p;
      p.begin("myrobot", false);
      p.putUChar("ww_model", wakeWordModel);
      p.end();
      wakeWordPersistCutoff(wakeWordModel, wakeWordCutoff);
      Serial.printf("[WAKEWORD] Model changed via serial to %s (cutoff=%.2f)\n",
                    wakeWordGetModelName(), wakeWordCutoff);
    } else {
      Serial.println("[WAKEWORD] Failed to change model via serial!");
    }
    return;
  }

  if (c.startsWith("ww spike ") || c.startsWith("ww_spike ")) {
    String val = c.substring(c.indexOf(' ', 3) + 1);
    val.trim();
    bool sp = (val == "1" || val.equalsIgnoreCase("true") ||
               val.equalsIgnoreCase("on"));
    wakeWordSetSpikeTrigger(sp);
    Preferences p;
    p.begin("myrobot", false);
    p.putBool("ww_spike", wakeWordSpikeTrigger);
    p.end();
    return;
  }

  if (c.startsWith("ww mic ") || c.startsWith("ww_mic ")) {
    int s = c.substring(c.indexOf(' ', 3) + 1).toInt();
    setMicSlot(s, true, true);
    return;
  }

  if (c.startsWith("ww lock ") || c.startsWith("ww_lock ")) {
    String lkStr = c.substring(c.indexOf(' ', 3) + 1);
    lkStr.trim();
    bool lk = (lkStr == "1" || lkStr.equalsIgnoreCase("true") ||
               lkStr.equalsIgnoreCase("on"));
    setMicSlotLocked(lk);
    Preferences p;
    p.begin("myrobot", false);
    p.putBool("micslot_lock", lk);
    p.end();
    Serial.printf("[WAKEWORD] Mic slot lock set to: %s\n",
                  lk ? "LOCKED" : "UNLOCKED");
    return;
  }

  if (c.startsWith("ww ")) {
    Serial.println("[WAKEWORD] Unknown command. Available commands:");
    Serial.println("  ww status");
    Serial.println("  ww gain <float>       (e.g. ww gain 1.0 or ww gain 8.0)");
    Serial.println("  ww cutoff <float>     (e.g. ww cutoff 0.95)");
    Serial.println("  ww model <0|1|2>      (0=Alexa, 1=Hey Kiwi, 2=Kiwi)");
    Serial.println(
        "  ww spike <0|1>        (0=disable spike trigger, 1=enable)");
    Serial.println("  ww mic <0|1>          (0=Left, 1=Right)");
    Serial.println(
        "  ww lock <0|1>         (lock mic slot to prevent auto-detection)");
  }
}

// ============================================================
// BACKGROUND WORKER TASK (RUNS ON CORE 0)
// ============================================================
static void wakeWordTask(void *params) {
  Serial.println("[WAKEWORD] Task running on Core " + String(xPortGetCoreID()));

  static int32_t raw_i2s[STEP_SAMPLES * 2]; // 160 frames stereo = 320 x int32_t
  static int16_t pcm_samples[STEP_SAMPLES]; // 160 samples mono (TFLM gain)
  static int16_t pre_samples[STEP_SAMPLES]; // 160 samples mono (STT MIC_GAIN)

  auto shapeSttSample = [](float yRaw) -> int16_t {
    float yStt = yRaw * MIC_GAIN;
    if (yStt > 28000.0f)
      yStt = 28000.0f + (yStt - 28000.0f) * 0.25f;
    else if (yStt < -28000.0f)
      yStt = -28000.0f + (yStt + 28000.0f) * 0.25f;
    if (yStt > 32767.0f)
      yStt = 32767.0f;
    else if (yStt < -32768.0f)
      yStt = -32768.0f;
    return (int16_t)yStt;
  };

#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
  uint32_t lastDiagAt = millis();
#endif
  float maxProbDiag = 0.0f;
  int16_t maxPeakDiag = 0;
  uint8_t slotMismatchCount = 0;
  uint8_t consecI2sErrors = 0;
  uint32_t lastI2sWarnAt = 0;

  for (;;) {
    if (s_wakeWordStopRequested.load(std::memory_order_acquire)) {
      s_wakeWordTaskHandle = nullptr;
      vTaskDelete(nullptr);
      return;
    }
    // -------------------------------------------------------------------
    // Yield RX mic cleanly whenever Core 1 (STT / sleep) owns rxHandle
    // -------------------------------------------------------------------
    if (s_sttMicYield.load(std::memory_order_seq_cst) ||
        powerIsHardwareSleeping()) {
      preWakeStopBridge();
      if (s_isListening.load()) {
        s_isListening.store(false);
        wakeWordReset();
      }
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    // -------------------------------------------------------------------
    // PRE-WAKE BRIDGE MODE (Captures live mic into PSRAM while STT TLS
    // connects)
    // -------------------------------------------------------------------
    if (s_preWakeBridgeActive.load(std::memory_order_seq_cst)) {
      if (millis() - s_bridgeStartAt.load() > 4000) {
        preWakeStopBridge();
      } else {
        s_bridgeInRead.store(true, std::memory_order_seq_cst);
        size_t bytesRead = 0;
        esp_err_t err = ESP_FAIL;
        if (s_preWakeBridgeActive.load(std::memory_order_seq_cst) &&
            !s_sttMicYield.load(std::memory_order_seq_cst) &&
            !powerIsHardwareSleeping() && rxHandle != nullptr) {
          if (audioRxLock(40)) {
            if (s_preWakeBridgeActive.load(std::memory_order_seq_cst) &&
                !s_sttMicYield.load(std::memory_order_seq_cst) &&
                !powerIsHardwareSleeping() && rxHandle != nullptr) {
              err = i2s_channel_read(rxHandle, raw_i2s, sizeof(raw_i2s),
                                     &bytesRead, 25);
            }
            audioRxUnlock();
          }
          if ((err == ESP_OK || (err == ESP_ERR_TIMEOUT && bytesRead > 0)) &&
              s_preWakeBridgeActive.load(std::memory_order_seq_cst) &&
              !s_sttMicYield.load(std::memory_order_seq_cst)) {
            int frames = (int)(bytesRead / (2 * sizeof(int32_t)));
            if (frames > (int)STEP_SAMPLES)
              frames = (int)STEP_SAMPLES;
            if (frames > 0) {
              int currentSlot = getMicSlot();
              for (int i = 0; i < frames; i++) {
                int32_t s32 =
                    (currentSlot == 1) ? raw_i2s[i * 2 + 1] : raw_i2s[i * 2];
                float x = (float)(s32 >> 8) / 256.0f;
                float y = applyDcFilterSample(x);
                pre_samples[i] = shapeSttSample(y);
              }
              if (preWakeLock(50)) {
                if (s_preWakeBridgeActive.load(std::memory_order_seq_cst) &&
                    !s_sttMicYield.load(std::memory_order_seq_cst)) {
                  preWakePushLocked(pre_samples, (size_t)frames);
                }
                preWakeUnlock();
              }
            }
          }
        }
        s_bridgeInRead.store(false, std::memory_order_release);
        vTaskDelay(pdMS_TO_TICKS(1));
        continue;
      }
    }

    bool isSpeakingOrBusy = busyProcessing || startRecording ||
                            isTonePlaying() || isSpeechPlaying() ||
                            kiwiIsOutputting() ||
                            currentEmotion == EMOTION_SPEAKING;
    uint32_t suppressUntil = s_suppressWakeWordUntil.load();
    bool isSuppressed =
        (suppressUntil != 0 && (int32_t)(millis() - suppressUntil) < 0);

    // Listen only when robot is boot-settled, idle, awake, and not
    // suppressed/busy
    bool canListen = s_wakeWordRunning.load() && wakeWordEnabled.load() &&
                     bootCompleted.load() && (s_interpreter != nullptr) &&
                     !isSpeakingOrBusy && !isSuppressed &&
                     !s_sttMicYield.load(std::memory_order_seq_cst) &&
                     !powerIsHardwareSleeping() && !manualSleep &&
                     !inCircadianSleep && !sleepyFallAsleepIsActive() &&
                     !sleepyWakeIsActive() && !otaInProgress &&
                     currentEmotion != EMOTION_LISTENING &&
                     currentEmotion != EMOTION_THINKING && rxHandle != nullptr;

    if (!canListen) {
      if (s_isListening.load()) {
        s_isListening.store(false);
        wakeWordReset();
      }
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }

    if (!s_isListening.load()) {
      s_isListening.store(true);
      wakeWordReset();
      audioDrainRxDmaOnly();
      consecI2sErrors = 0;
#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
      lastDiagAt = millis();
#endif
    } else if (s_resetPending.exchange(false, std::memory_order_acq_rel)) {
      wakeWordReset();
    }

    // Read 10ms of audio (160 samples at 16kHz) from INMP441 microphone
    size_t bytesRead = 0;
    esp_err_t err = ESP_FAIL;
    uint32_t rxT0 = millis();
    s_wwInRxRead.store(true, std::memory_order_seq_cst);
    if (!s_sttMicYield.load(std::memory_order_seq_cst) &&
        !powerIsHardwareSleeping() && rxHandle != nullptr) {
      if (audioRxLock(40)) {
        if (!s_sttMicYield.load(std::memory_order_seq_cst) &&
            !powerIsHardwareSleeping() && rxHandle != nullptr) {
          err = i2s_channel_read(rxHandle, raw_i2s, sizeof(raw_i2s), &bytesRead,
                                 25);
        }
        audioRxUnlock();
      }
    }
    s_wwInRxRead.store(false, std::memory_order_release);
    uint32_t rxElapsedMs = millis() - rxT0;
    if (err != ESP_OK || bytesRead == 0) {
      if (!s_sttMicYield.load()) {
        consecI2sErrors++;
        if (millis() - lastI2sWarnAt >= 5000) {
          lastI2sWarnAt = millis();
          Serial.printf(
              "[WAKEWORD] WARN: I2S read failed (err=0x%x, bytes=%u)\n", err,
              (unsigned)bytesRead);
        }
        if (consecI2sErrors >= 10) {
          consecI2sErrors = 0;
          wakeWordReset();
        }
      }
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    int frames = (int)(bytesRead / (2 * sizeof(int32_t)));
    if (frames != (int)STEP_SAMPLES) {
      consecI2sErrors++;
      if (consecI2sErrors >= 10) {
        consecI2sErrors = 0;
        wakeWordReset();
      }
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    consecI2sErrors = 0;

    // Measure energy on both slots and extract mono PCM samples
    int32_t peakL = 0;
    int32_t peakR = 0;
    float frameMaxAbs = 0.0f;
    float frameSumAbs = 0.0f;
    float frameDiffSum = 0.0f;
    int currentSlot = getMicSlot();
    const float gainVal = s_gain.load();

    for (int i = 0; i < frames; i++) {
      int32_t s32L = raw_i2s[i * 2];
      int32_t s32R = raw_i2s[i * 2 + 1];
      int32_t sL = (int32_t)(int16_t)(s32L >> 16);
      int32_t sR = (int32_t)(int16_t)(s32R >> 16);
      int32_t sampleL = (sL < 0) ? -sL : sL;
      int32_t sampleR = (sR < 0) ? -sR : sR;
      if (sampleL > 32767)
        sampleL = 32767;
      if (sampleR > 32767)
        sampleR = 32767;
      if (sampleL > peakL)
        peakL = sampleL;
      if (sampleR > peakR)
        peakR = sampleR;

      int32_t s32 = (currentSlot == 1) ? s32R : s32L;
      float x = (float)(s32 >> 8) * (1.0f / 256.0f);
      float y = applyDcFilterSample(x);
      float absY = fabsf(y);
      if (absY > frameMaxAbs)
        frameMaxAbs = absY;
      frameSumAbs += absY;
      frameDiffSum += fabsf(y - s_prevDcSample);
      s_prevDcSample = y;

      // Runtime Gain tuning with soft knee compression; bypass soft-knee
      // when 1.0x
      if (gainVal != 1.0f) {
        y *= gainVal;
        if (y > 26000.0f) {
          y = 26000.0f + (y - 26000.0f) * 0.22f;
        } else if (y < -26000.0f) {
          y = -26000.0f + (y + 26000.0f) * 0.22f;
        }
      }
      if (y > 32767.0f)
        y = 32767.0f;
      else if (y < -32768.0f)
        y = -32768.0f;
      pcm_samples[i] = (int16_t)y;
    }

    // Auto-swap mic slot respects micSlotLocked; routes through setMicSlot
    if (!isMicSlotLocked()) {
      if (currentSlot == 0 && peakR > 500 && peakL < 80) {
        if (++slotMismatchCount > 30) {
          setMicSlot(1, false);
          slotMismatchCount = 0;
          Serial.println("[WAKEWORD] Auto-switched to micSlot 1 (Right channel "
                         "active, not persisted)");
        }
      } else if (currentSlot == 1 && peakL > 500 && peakR < 80) {
        if (++slotMismatchCount > 30) {
          setMicSlot(0, false);
          slotMismatchCount = 0;
          Serial.println("[WAKEWORD] Auto-switched to micSlot 0 (Left channel "
                         "active, not persisted)");
        }
      } else {
        slotMismatchCount = 0;
      }
    } else {
      slotMismatchCount = 0;
    }

    int16_t currentPeak = (int16_t)((currentSlot == 1) ? peakR : peakL);
    if (currentPeak > maxPeakDiag)
      maxPeakDiag = currentPeak;

    float frameMeanAbs = (frames > 0) ? (frameSumAbs / (float)frames) : 0.0f;
    // Track short-term voice energy across the ~150-400ms wake window without
    // letting brief clicks linger for seconds.
    static float s_lastProbRaw = 0.0f;
    static uint32_t s_lastAboveCutoffAt = 0;
    s_voicePeakEnv = fmaxf(s_voicePeakEnv * 0.965f, frameMaxAbs);
    s_voiceMeanEnv = fmaxf(s_voiceMeanEnv * 0.980f, frameMeanAbs);
    if (frameMeanAbs > s_noiseMeanEnv * 1.1f + 4.0f && frameSumAbs > 1.0f) {
      float hfRatio = frameDiffSum / frameSumAbs;
      s_voiceHfPeakEnv = fmaxf(s_voiceHfPeakEnv * 0.975f, hfRatio);
    } else {
      s_voiceHfPeakEnv *= 0.975f;
    }
    if (s_lastProbRaw <= 0.3f && frameMeanAbs < s_noiseMeanEnv * 1.6f + 12.0f) {
      s_noiseMeanEnv = s_noiseMeanEnv * 0.990f + frameMeanAbs * 0.010f;
    }

    // Process all `frames` samples by advancing pcm pointer and remaining count
    int16_t *pcm_ptr = pcm_samples;
    size_t samples_remaining = (size_t)frames;
    uint8_t zeroReadCounter = 0;

    bool warnZeroRead = false;
    bool logSpike = false;
    float spikeProbRaw = 0.0f;
    float spikeAvgProb = 0.0f;
    float spikeCutoff = 0.0f;
    float spikeGainVal = gainVal;
    bool logDetected = false;
    const char *detModelName = "";
    float detAvgProb = 0.0f;
    float detRawProb = 0.0f;
    float detCutoff = 0.0f;
    int detSlot = 0;

    // Acquire mutex around frontend processing and model inference
    if (s_wwMutex && xSemaphoreTake(s_wwMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
      uint8_t idx = s_activeModelIndex.load();
      if (idx >= NUM_WAKE_WORD_MODELS)
        idx = 0;
      const WakeWordModelEntry &activeEntry = WAKE_WORD_MODELS[idx];
      const float cutoffNow = s_probability_cutoff.load();
      const bool spikeEnabledNow = s_enable_spike_trigger.load();
      const size_t winSize = (s_sliding_window_size >= 1 &&
                              s_sliding_window_size <= MAX_SLIDING_WINDOW_SIZE)
                                 ? s_sliding_window_size
                                 : 1;

      while (samples_remaining > 0 && s_interpreter != nullptr) {
        size_t num_samples_read = 0;
        struct FrontendOutput frontend_output = FrontendProcessSamples(
            &s_frontend_state, pcm_ptr, samples_remaining, &num_samples_read);

        if (num_samples_read == 0) {
          zeroReadCounter++;
          if (zeroReadCounter > 5) {
            warnZeroRead = true;
            break; // Avoid infinite loop
          }
        } else {
          zeroReadCounter = 0;
          pcm_ptr += num_samples_read;
          if (num_samples_read <= samples_remaining) {
            samples_remaining -= num_samples_read;
          } else {
            samples_remaining = 0;
          }
        }

        if (frontend_output.values != nullptr &&
            frontend_output.size == PREPROCESSOR_FEATURE_SIZE) {
          TfLiteTensor *input = s_interpreter->input(0);
          if (!input || !input->dims || input->dims->size < 3 ||
              input->dims->data[1] <= 0 ||
              s_current_stride_step >= (uint8_t)input->dims->data[1]) {
            wakeWordResetLocked();
            break;
          }
          uint8_t stride = (uint8_t)input->dims->data[1];
          int8_t *dst = tflite::GetTensorData<int8_t>(input) +
                        PREPROCESSOR_FEATURE_SIZE * s_current_stride_step;
          constexpr int32_t value_scale = 256;
          constexpr int32_t value_div = 666; // 25.6 * 26.0 rounded
          for (size_t i = 0; i < frontend_output.size; ++i) {
            int32_t value =
                ((frontend_output.values[i] * value_scale) + (value_div / 2)) /
                value_div;
            value -= 128;
            if (value < -128)
              value = -128;
            if (value > 127)
              value = 127;
            dst[i] = (int8_t)value;
          }
          s_current_stride_step++;

          if (s_current_stride_step >= stride) {
            s_current_stride_step = 0;
            if (s_interpreter->Invoke() == kTfLiteOk) {
              TfLiteTensor *output = s_interpreter->output(0);
              float prob_raw = 0.0f;
              if (output && output->data.raw) {
                float scale = output->params.scale;
                int zp = output->params.zero_point;
                if (output->type == kTfLiteInt8) {
                  prob_raw = (scale > 0.0f)
                                 ? ((float)((int)output->data.int8[0] - zp) * scale)
                                 : ((float)((int)output->data.int8[0] + 128) / 255.0f);
                } else {
                  prob_raw = (scale > 0.0f)
                                 ? ((float)((int)output->data.uint8[0] - zp) * scale)
                                 : ((float)output->data.uint8[0] / 255.0f);
                }
              }
              if (!isfinite(prob_raw) || prob_raw < 0.0f) prob_raw = 0.0f;
              if (prob_raw > 1.0f) prob_raw = 1.0f;
              uint8_t prob_u8 = (uint8_t)lroundf(prob_raw * 255.0f);

              s_sliding_window[s_sliding_index] = prob_u8;
              s_sliding_index = (s_sliding_index + 1) % winSize;

              if (s_ignore_windows < 0) {
                s_ignore_windows++;
              } else {
                uint32_t sum = 0;
                for (size_t k = 0; k < winSize; k++) {
                  sum += s_sliding_window[k];
                }
                float avg_prob = (float)sum / (255.0f * (float)winSize);
                if (avg_prob > maxProbDiag)
                  maxProbDiag = avg_prob;

                if (avg_prob > 0.15f || prob_raw > 0.25f) {
                  logSpike = true;
                  spikeProbRaw = prob_raw;
                  spikeAvgProb = avg_prob;
                  spikeCutoff = cutoffNow;
                }

                bool triggered = false;
                if (spikeEnabledNow) {
                  if (activeEntry.isHighCutoffProfile) {
                    float spikeRawThr = fminf(1.0f, cutoffNow + 0.05f);
                    float spikeAvgThr = fmaxf(0.0f, cutoffNow - 0.15f);
                    triggered =
                        (avg_prob >= cutoffNow) ||
                        (prob_raw >= spikeRawThr && avg_prob >= spikeAvgThr);
                  } else {
                    triggered = (avg_prob >= cutoffNow) ||
                                (prob_raw >= 0.45f && avg_prob >= 0.16f);
                  }
                } else {
                  triggered = (avg_prob >= cutoffNow) &&
                              (prob_raw >= fmaxf(0.55f, cutoffNow - 0.28f));
                }

                s_lastProbRaw = prob_raw;
                if (avg_prob >= cutoffNow) {
                  s_lastAboveCutoffAt = millis();
                }

                if (triggered) {
                  // Tiered low-energy gate: high-confidence sharp speech skips mean check;
                  // spike-only triggers keep the strict old 2.1x hum-protection gate.
                  bool spikeOnly = wakeWordSpikeTrigger && (avg_prob < cutoffNow);
                  bool highConfSkip =
                      !spikeOnly && (avg_prob >= 0.95f) &&
                      (s_voiceHfPeakEnv >= 0.12f) &&
                      (s_voicePeakEnv >= fmaxf(300.0f, s_noiseMeanEnv * 3.0f));
                  const float meanFactor = spikeOnly ? 2.1f : 1.6f;
                  const float minMeanForSpeech =
                      fmaxf(32.0f, s_noiseMeanEnv * meanFactor + 10.0f);
                  bool reject = false;
                  if (highConfSkip) {
                    Serial.printf(
                        "[WAKEWORD] gate pass tiered (avg=%.3f peak=%.0f hf=%.2f noise=%.0f)\n",
                        avg_prob, s_voicePeakEnv, s_voiceHfPeakEnv,
                        s_noiseMeanEnv);
                  } else if (s_voicePeakEnv < 165.0f ||
                             s_voiceMeanEnv < minMeanForSpeech ||
                             s_voiceHfPeakEnv < 0.08f) {
                    reject = true;
                  }
                  if (reject) {
                    static uint32_t lastLowEWarnAt = 0;
                    uint32_t nowMs = millis();
                    if (nowMs - lastLowEWarnAt >= 2000UL) {
                      lastLowEWarnAt = nowMs;
                      Serial.printf("[WAKEWORD] gate reject mean=%.0f thr=%.0f "
                                    "peak=%.0f noise=%.0f hf=%.2f avg=%.3f\n",
                                    s_voiceMeanEnv, minMeanForSpeech,
                                    s_voicePeakEnv, s_noiseMeanEnv,
                                    s_voiceHfPeakEnv, avg_prob);
                    }
                    // Keep probability window intact unless below cutoff for >= 300ms
                    if (avg_prob < cutoffNow &&
                        (uint32_t)(nowMs - s_lastAboveCutoffAt) >= 300UL) {
                      for (size_t k = 0; k < MAX_SLIDING_WINDOW_SIZE; k++) {
                        s_sliding_window[k] = 0;
                      }
                      s_sliding_index = 0;
                    }
                    break;
                  }
                  // Re-check suppression/busy state after inference in case TTS/sleep started
                  uint32_t supNow = s_suppressWakeWordUntil.load();
                  bool supActive = (supNow != 0 && (int32_t)(millis() - supNow) < 0);
                  if (supActive || busyProcessing || startRecording ||
                      isTonePlaying() || isSpeechPlaying() ||
                      kiwiIsOutputting() || currentEmotion == EMOTION_SPEAKING) {
                    wakeWordResetLocked();
                    break;
                  }
                  logDetected = true;
                  detModelName = activeEntry.name;
                  detAvgProb = avg_prob;
                  detRawProb = prob_raw;
                  detCutoff = cutoffNow;
                  detSlot = currentSlot;

                  // Reset buffers & ignore future triggers until next
                  // conversation finishes
                  wakeWordResetLocked();
                  s_isListening.store(false);
                  preWakeArmBridgeOnWake();
                  // Overlap Gemini & Fish TLS handshakes with user speech
                  prewarmGeminiTlsAsync();
                  prewarmFishTlsAsync();

                  // Trigger speech recording cleanly across cores
                  showClockScreen.store(false);
                  showWeatherScreen.store(false);
                  showEmailScreen.store(false);
                  startRecording.store(true);
                  break; // Exit while loop for this frame block
                }
              }
            }
          }
        }
      }
      xSemaphoreGive(s_wwMutex);
    }

    if (warnZeroRead) {
      static uint32_t lastZeroReadWarn = 0;
      if (millis() - lastZeroReadWarn > 5000) {
        lastZeroReadWarn = millis();
        Serial.println("[WAKEWORD] WARN: FrontendProcessSamples read 0 "
                       "samples repeatedly");
      }
    }
    if (logSpike) {
      Serial.printf("[WAKEWORD] Voice spike: raw=%.2f, avg=%.2f "
                    "(cutoff=%.2f, gain=%.1f)\n",
                    spikeProbRaw, spikeAvgProb, spikeCutoff, spikeGainVal);
    }
    if (logDetected) {
      Serial.printf("\n[WAKEWORD] *** '%s' DETECTED! avg=%.3f, raw=%.3f "
                    "(cutoff=%.2f, gain=%.1f, slot=%d) ***\n",
                    detModelName, detAvgProb, detRawProb, detCutoff, gainVal,
                    detSlot);
    }

#if !defined(KIWI_DISABLE_SERIAL_LOGS) || !KIWI_DISABLE_SERIAL_LOGS
    // Periodic heartbeat log every 3 seconds
    if (millis() - lastDiagAt >= 3000) {
      lastDiagAt = millis();
      Serial.printf("[WAKEWORD] Listening '%s'... peak=%d, prob_max=%.2f, "
                    "cutoff=%.2f (saved=%.2f), gain=%.1f, slot=%d%s\n",
                    wakeWordGetModelName(), maxPeakDiag, maxProbDiag,
                    s_probability_cutoff.load(), wakeWordCutoff, s_gain.load(),
                    currentSlot, isMicSlotLocked() ? " [lock]" : "");
      maxProbDiag = 0.0f;
      maxPeakDiag = 0;
    }
#endif

    // Only force 1ms IDLE0 TWDT breath when i2s_channel_read returned
    // immediately from buffered DMA
    if (rxElapsedMs < 2) {
      vTaskDelay(pdMS_TO_TICKS(1));
    }
  }
}
