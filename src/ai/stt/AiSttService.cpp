#include "ai/stt/AiSttUpload.h"
#include "ai/stt/AiSttService.h"
#include "ai/tts/AiTtsService.h"
#include "ai/shared/AiTextTools.h"
#include "ai/shared/AiTransport.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AiConfig.h"
#include "config/HardwareConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/SoundLevel.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "memory/MemoryService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
#include <WiFiClientSecure.h>
#include <esp_heap_caps.h>



String recordAndTranscribe(uint32_t recordSeconds, uint32_t initialSilenceMs,
                           bool silentEntry) {
  if (initialSilenceMs < 1500UL)
    initialSilenceMs = 1500UL;
  else if (initialSilenceMs > 8000UL)
    initialSilenceMs = 8000UL;
  sttFail = "";
  lastLatRecMs = 0;
  lastLatSttMs = 0;
  lastLatLlmMs = 0;
  lastLatTtsMs = 0;
  lastLatTotalMs = 0;
  uint32_t recTurnStartAt = millis();
  SttCfg cfg = resolveStt();
  SttCfg altCfg;
  String altHost, altPath;
  bool altAvailable = sttResolveAlternate(cfg, altCfg, altHost, altPath);
  bool triedFallback = false;

  if (!cfg.key.length()) {
    if (altAvailable) {
      cfg = altCfg;
      altAvailable = false;
    } else {
      Serial.println("[STT] No API key.");
      sttFail = "no API key";
      return "";
    }
  }
  struct SttReplayBuf {
    int16_t *pcm = nullptr;
    size_t cap = 0;
    size_t count = 0;
    void init(size_t maxSamples) {
      if (maxSamples == 0 || !psramFound())
        return;
      pcm = (int16_t *)heap_caps_malloc(maxSamples * sizeof(int16_t),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (pcm) {
        cap = maxSamples;
        count = 0;
      }
    }
    inline void push(int16_t s) {
      if (pcm && count < cap) {
        pcm[count++] = s;
      }
    }
    void release() {
      if (pcm) {
        heap_caps_free(pcm);
        pcm = nullptr;
      }
      cap = 0;
      count = 0;
    }
    ~SttReplayBuf() { release(); }
  };

  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[STT] No Wi-Fi.");
    sttFail = "no Wi-Fi";
    return "";
  }
  if (!rxHandle) {
    Serial.println("[STT] Mic not ready.");
    sttFail = "mic not ready";
    return "";
  }
  String host, path;
  if (!parseUrl(cfg.url, host, path)) {
    if (altAvailable) {
      cfg = altCfg;
      host = altHost;
      path = altPath;
      altAvailable = false;
      triedFallback = true;
    } else {
      sttFail = "bad URL";
      return "";
    }
  }
  Serial.printf("[STT] Provider=%s lang=%s model=%s\n",
                cfg.sarvam ? "sarvam" : "groq", sttLang.c_str(),
                cfg.model.c_str());
  Serial.printf("[STT] Free heap: %u  max block: %u\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
  setEmotion(EMOTION_LISTENING);
  bool hasPreWakeEntry = !silentEntry && (preWakeHasData() || preWakeIsBridgeActive());
  if (!hasPreWakeEntry && !silentEntry) {
    soundListening();
  }
  // Finish listening chime / any active prompt tone while easing face into
  // listening pose
  powerSetCpuFreq(240);
  uint32_t toneWaitStart = millis();
  while (isTonePlaying() && (millis() - toneWaitStart < 130)) {
    updateTonePlayer();
    serviceUi();
    yield();
  }

  bool apWasUp = suspendLocalNet();
  serviceUi(); // Keep face alive after network suspend
  // Reuse STT TLS socket when warm (<=120s), same host, connected, no stale
  // bytes, and heap above safe floor; otherwise fresh-connect before speech.
  uint32_t freeHeapStt = ESP.getFreeHeap();
  uint32_t maxBlkStt = ESP.getMaxAllocHeap();
  uint32_t freePsramStt = psramFound() ? ESP.getFreePsram() : 0;
  bool sttHeapOk = psramFound() ? (freePsramStt >= 80000 && freeHeapStt >= 32000)
                                : (freeHeapStt >= 48000 && maxBlkStt >= 22000);
  uint32_t sttIdleMs = (s_sttTls.lastUsedAt != 0)
                           ? (uint32_t)(millis() - s_sttTls.lastUsedAt)
                           : 0;
  bool canReuseStt = false;
  if (s_sttTls.lastUsedAt != 0 || s_sttTls.client.connected()) {
    const char *resetReason = nullptr;
    if (s_sttTls.host != host)
      resetReason = "host";
    else if (sttIdleMs > 120000UL)
      resetReason = "idle";
    else if (!sttHeapOk)
      resetReason = "heap";
    else if (!s_sttTls.client.connected() || s_sttTls.client.available() != 0)
      resetReason = "error";
    if (resetReason) {
      Serial.printf("[STT] tls reset reason=%s\n", resetReason);
      s_sttTls.reset();
    } else {
      canReuseStt = true;
    }
  }
  bool useKeepAlive = psramFound() && sttHeapOk;
  WiFiClientSecure &client = s_sttTls.client;
  if (!canReuseStt) {
    client.setCACert(kiwiRootCasForHost(host.c_str()));
    client.setHandshakeTimeout(8);
    client.setNoDelay(true);
  }
  client.setTimeout(canReuseStt ? 4000 : 8000);

  auto bail = [&](const char *why) -> String {
    Serial.printf("[STT] FAIL: %s\n", why);
    sttFail = why;
    soundLevelResetListening();
    s_sttTls.reset();
    restoreWebAndAP(apWasUp);
    return String("");
  };

  if (!psramFound() && ESP.getMaxAllocHeap() < 26000)
    return bail("low memory");
  if (WiFi.status() != WL_CONNECTED) {
    uint32_t tw = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - tw < 4000) {
      serviceUi();
      yield();
    }
    if (WiFi.status() != WL_CONNECTED)
      return bail("Wi-Fi dropped");
  }
  serviceUi();
  bool reusedPrimary = false;
  uint32_t sttConnectMs = 0;
  bool connectedOk = ensureDns(host);
  if (connectedOk) {
    pumpUI();
    if (canReuseStt && client.connected()) {
      reusedPrimary = true;
    } else {
      uint32_t tc0 = millis();
      connectedOk = tlsConnect(client, host, "STT");
      sttConnectMs = millis() - tc0;
    }
  }
  Serial.printf("[STT] tls reused=%d connect=%lums idle=%lums\n",
                reusedPrimary ? 1 : 0, (unsigned long)sttConnectMs,
                (unsigned long)sttIdleMs);
  if (!connectedOk && altAvailable) {
    Serial.printf("[STT] Primary %s unreachable -> falling back to %s\n",
                  cfg.sarvam ? "sarvam" : "groq",
                  altCfg.sarvam ? "sarvam" : "groq");
    s_sttTls.reset();
    reusedPrimary = false;
    cfg = altCfg;
    host = altHost;
    path = altPath;
    altAvailable = false;
    triedFallback = true;
    connectedOk = ensureDns(host);
    if (connectedOk) {
      pumpUI();
      client.setCACert(kiwiRootCasForHost(host.c_str()));
      connectedOk = tlsConnect(client, host, "STT-FB");
    }
  }
  if (!connectedOk)
    return bail("connect failed");
  pumpUI();

  const String boundary = "----MyRobotBoundary9A7F";
  const uint32_t recordSamples = SAMPLE_RATE * recordSeconds;
  SttReplayBuf replayBuf;
  if (psramFound()) {
    replayBuf.init(recordSamples);
  }

  String part1, part2, ending;
  sttBuildMultipartParts(cfg, boundary, part1, part2, ending);

  String reqHdr;
  reqHdr.reserve(320);
  reqHdr = "POST " + path + " HTTP/1.1\r\n" +
           "Host: " + host + "\r\n" +
           (cfg.sarvam ? ("api-subscription-key: " + cfg.key + "\r\n")
                       : ("Authorization: Bearer " + cfg.key + "\r\n")) +
           "Content-Type: multipart/form-data; boundary=" + boundary + "\r\n" +
           "Transfer-Encoding: chunked\r\n" +
           "Connection: " + String(useKeepAlive ? "keep-alive" : "close") +
           "\r\n\r\n";

  static uint8_t wav[44];
  makeWavHeader(wav, 0xFFFFFFFF);
  auto sendPreMicHeader = [&]() -> bool {
    return clientWriteAll(client, (const uint8_t *)reqHdr.c_str(), reqHdr.length()) &&
           sttWriteChunk(client, (const uint8_t *)part1.c_str(), part1.length()) &&
           sttWriteChunk(client, wav, 44);
  };
  if (!sendPreMicHeader()) {
    if (reusedPrimary) {
      s_sttTls.reset();
      reusedPrimary = false;
      client.setCACert(kiwiRootCasForHost(host.c_str()));
      client.setTimeout(8000);
      client.setHandshakeTimeout(8);
      client.setNoDelay(true);
      if (!ensureDns(host) || !tlsConnect(client, host, "STT") ||
          !sendPreMicHeader()) {
        return bail("upload failed");
      }
    } else {
      return bail("upload failed");
    }
  }

  struct SttMicGuard {
    bool acquired = false;
    void acquire() {
      if (!acquired) {
        wakeWordAcquireMic(150);
        audioRxLock(200);
        acquired = true;
      }
    }
    void release() {
      if (acquired) {
        audioRxUnlock();
        wakeWordReleaseMic();
        acquired = false;
      }
    }
    ~SttMicGuard() { release(); }
  };

  if (!silentEntry && preWakeIsBridgeActive()) {
    preWakeWaitBridgeStop(60);
  }
  bool hasPreWake = !silentEntry && preWakeHasData();
  SttMicGuard micGuard;
  micGuard.acquire();

  setEmotion(EMOTION_LISTENING);
  pumpUI();
  if (!hasPreWake) {
    drainMic(); // Flush prompt chime / ambient residue from mic buffer before
                // recording
    pumpUI();
  }
  if (!micSlotLocked && getMicSlot() < 0) {
    detectMicSlot();
    pumpUI();
  }
  robotStateDesc = silentEntry ? "Follow-up listening..." : "Listening...";
  setEmotion(EMOTION_LISTENING);
  soundLevelResetListening();
  Serial.printf(
      "[STT] Recording %lu s (mic slot %d%s, gain %.1f, preWake=%s)...\n",
      (unsigned long)recordSeconds, micSlot, micSlotLocked ? " [cached]" : "",
      (double)MIC_GAIN, hasPreWake ? "YES" : "NO");

  constexpr size_t RAW_BYTES = AUDIO_FRAMES * 2 * sizeof(int32_t);
  constexpr size_t OUT_BYTES = UPLOAD_BATCH * 2;
  struct SttWorkBufs {
    int32_t *raw = nullptr;
    uint8_t *out = nullptr;
    bool init(size_t rawBytes, size_t outBytes) {
      raw = (int32_t *)malloc(rawBytes);
      if (psramFound()) {
        out = (uint8_t *)heap_caps_malloc(outBytes,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      }
      if (!out) {
        out = (uint8_t *)malloc(outBytes);
      }
      return raw != nullptr && out != nullptr;
    }
    void release() {
      if (raw) {
        free(raw);
        raw = nullptr;
      }
      if (out) {
        free(out);
        out = nullptr;
      }
    }
    ~SttWorkBufs() { release(); }
  };
  SttWorkBufs workBufs;
  if (!workBufs.init(RAW_BYTES, OUT_BYTES))
    return bail("low memory");
  int32_t *raw = workBufs.raw;
  uint8_t *out = workBufs.out;
  int outPos = 0;
  uint32_t sent = 0, lastProgress = 0;
  float prevIn = 0, prevOut = 0;
  float sumAbs = 0;
  uint32_t vuMax = 0;

  // ---- Endpointer constants (read from config, applied once) ----------------
  // Block size: 50 ms
  const uint32_t BLK = SAMPLE_RATE / 20;
  // Trailing silence threshold (samples)
  const uint32_t TRAILING_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * (uint32_t)sttTrailingMs / 1000UL);
  // Hard-cap: stop unconditionally after this much silence post-speech
  const uint32_t MAX_SILENCE_SAMPLES =
      (uint32_t)((uint64_t)SAMPLE_RATE * (uint32_t)sttMaxSilenceMs / 1000UL);
  // Minimum speech before we look for silence
  const uint32_t MIN_SPEECH_SAMPLES = (SAMPLE_RATE * 20) / 100; // 200 ms
  // Initial timeout before any speech (default 3.0s; 4.0s on soft follow-up)
  const uint32_t INITIAL_SILENCE_TIMEOUT_SAMPLES =
      (uint32_t)(((uint64_t)SAMPLE_RATE * initialSilenceMs) / 1000UL);
  // Hysteresis: re-enter speech only if 2+ consecutive blocks or big spike
  const float SPEECH_ENTRY_HYST = 1.4f; // single-block entry if avg > gate*1.4

  // ---- Endpointer state variables -------------------------------------------
  uint32_t blkN = 0;
  float blkSum = 0, maxBlkAvg = 0;
  bool speechStarted = false;
  bool captureStopped = false;
  uint32_t consecutiveSpeechBlocks = 0;
  uint32_t silenceSamples = 0;
  uint32_t sinceBestSamples = 0;
  float prevBlkAvg = 0.0f;
  float prevBlkAvgBeforeOnset = 0.0f;
  bool hasPrevBlkBeforeOnset = false;
  uint32_t speechSamples = 0;
  uint32_t liveSpeechSamples = 0;
  uint32_t aboveGateSpikes = 0;
  uint32_t weakPostSpeechBlocks = 0;
  uint32_t liveSent = 0;

  // ---- Noise floor & gate ---------------------------------------------------
  // Calibration accumulates the first 250 ms of live mic samples.
  // The pre-wake drain uses the initial estimate (200) and updates it
  // afterwards from the FIRST calibration window that is classified as
  // non-speech.
  float noiseFloor = 200.0f;     // initial estimate; refined during calib
  float peakSpeechEnergy = 0.0f; // running max over speech blocks
  // EMA alpha for ambient noise adaptation (non-speech blocks only)
  const float NOISE_EMA_ALPHA = 0.08f;
  // Speech-entry gate: noiseFloor * sttNoiseK (clamped to >=260 for far-field voice)
  auto computeSpeechGate = [&]() -> float {
    return max(260.0f, noiseFloor * sttNoiseK);
  };
  // Silence gate (hysteresis lower bound):
  //   max(noiseFloor * 1.90,  peakSpeechEnergy * sttRelK + noiseFloor)
  // If peak is known: use relative threshold so a steady hum/fan
  //   well below the speech peak is classified as silence.
  // Before any speech: same as entry gate * 0.85.
  auto computeSilenceGate = [&]() -> float {
    if (peakSpeechEnergy > 0.0f) {
      float relThr = noiseFloor + (peakSpeechEnergy - noiseFloor) * sttRelK;
      float absThr = noiseFloor * 1.90f;
      return max(absThr, relThr);
    }
    return max(210.0f, computeSpeechGate() * 0.85f);
  };

  float speechActivityGate = computeSpeechGate(); // updated after calib

  // NVS calib accumulators (live mic path only)
  float noiseSum = 0;
  uint32_t noiseSamples = 0;
  float calibSumL = 0, calibSumR = 0;
  uint32_t micSlotCalibSamples = 0;
  bool micSlotCalibDone = micSlotLocked;
  bool calibDone = false; // Calibrate from pre-wake quiet blocks OR live 250ms window

  // ---- Inline block processor -----------------------------------------------
  // Called with the per-block average `avg` and current `sent` count.
  // Updates speechStarted, speechSamples, silenceSamples, peakSpeechEnergy,
  // captureStopped, and the noise EMA.  Returns immediately if calib not done.
  auto processBlock = [&](float avg, bool inPreWake) {
    if (!calibDone && !inPreWake)
      return; // calib not complete yet

    if (avg > maxBlkAvg)
      maxBlkAvg = avg;
    speechActivityGate = computeSpeechGate();
    float silGate = computeSilenceGate();

    if (!speechStarted) {
      // --- Pre-speech: detect onset, adapt noise floor ---
      if (avg >= speechActivityGate) {
        consecutiveSpeechBlocks++;
        // Enter speech immediately on big spike OR after 2 consecutive blocks
        if (consecutiveSpeechBlocks >= 2 ||
            avg >= speechActivityGate * SPEECH_ENTRY_HYST) {
          speechStarted = true;
          speechSamples = BLK * consecutiveSpeechBlocks;
          if (!inPreWake) {
            liveSpeechSamples += BLK * consecutiveSpeechBlocks;
          }
          peakSpeechEnergy = hasPrevBlkBeforeOnset
              ? min(avg, prevBlkAvgBeforeOnset)
              : (avg * 0.5f);
          prevBlkAvg = avg;
          silenceSamples = 0;
          sinceBestSamples = 0;
          aboveGateSpikes = 0;
          Serial.printf("[STT] Speech started at %.2fs (level=%.0f gate=%.0f "
                        "noise=%.0f%s)\n",
                        (float)sent / SAMPLE_RATE, avg, speechActivityGate,
                        noiseFloor, inPreWake ? " pre-wake" : "");
        }
      } else {
        consecutiveSpeechBlocks = 0;
        // Adapt noise EMA upward-only while pre-speech (cap at 400)
        noiseFloor = min(400.0f, noiseFloor * (1.0f - NOISE_EMA_ALPHA) +
                                     avg * NOISE_EMA_ALPHA);
        speechActivityGate = computeSpeechGate();

        if (!inPreWake && liveSent >= INITIAL_SILENCE_TIMEOUT_SAMPLES) {
          captureStopped = true;
          Serial.printf(
              "[STT] No speech detected in first %.1fs; stopping early\n",
              (float)INITIAL_SILENCE_TIMEOUT_SAMPLES / SAMPLE_RATE);
        }
      }
      if (!speechStarted) {
        prevBlkAvgBeforeOnset = avg;
        hasPrevBlkBeforeOnset = true;
      }
    } else {
      // --- Post-speech: track peak, detect silence, adapt noise ---
      float smoothAvg = 0.5f * (avg + prevBlkAvg);
      prevBlkAvg = avg;
      if (silenceSamples == 0 && smoothAvg > peakSpeechEnergy)
        peakSpeechEnergy = smoothAvg;
      // Track time since speaker was last near peak level (70%).
      // Quiet background / TV below 70% of peak cannot reset this.
      if (avg >= peakSpeechEnergy * 0.70f)
        sinceBestSamples = 0;
      else
        sinceBestSamples += BLK;

      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[STT-BLK] t=%.2fs avg=%.0f silGate=%.0f spGate=%.0f "
                      "sil=%lums peak=%.0f noise=%.0f\n",
                      (float)sent / SAMPLE_RATE, avg, silGate,
                      speechActivityGate,
                      (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                      peakSpeechEnergy, noiseFloor);
      }

      constexpr float FOREGROUND_REL = 0.38f;
      const float foregroundGate =
          (speechSamples >= MIN_SPEECH_SAMPLES && peakSpeechEnergy >= 600.0f)
              ? max(speechActivityGate,
                    noiseFloor + (peakSpeechEnergy - noiseFloor) * FOREGROUND_REL)
              : speechActivityGate;
      const bool strongSpeech = (avg >= foregroundGate) && (avg >= silGate);
      const bool sustainedSpeech =
          (avg >= silGate) && (strongSpeech || weakPostSpeechBlocks < 4);

      if (sustainedSpeech) {
        if (strongSpeech) {
          weakPostSpeechBlocks = 0;
        } else {
          weakPostSpeechBlocks++;
        }
        // Block is speech-level
        if (silenceSamples == 0) {
          speechSamples += BLK;
          if (!inPreWake) {
            liveSpeechSamples += BLK;
          }
          aboveGateSpikes = 0;
        } else {
          // Once silence has begun, only foreground-level speech can resume
          // and reset the trailing silence timer (ignores quieter background talk).
          if (strongSpeech) {
            aboveGateSpikes++;
            if (avg >= foregroundGate * 1.15f || aboveGateSpikes >= 2) {
              speechSamples += BLK * aboveGateSpikes;
              if (!inPreWake) {
                liveSpeechSamples += BLK * aboveGateSpikes;
              }
              silenceSamples = 0;
              aboveGateSpikes = 0;
              weakPostSpeechBlocks = 0;
            }
          } else {
            aboveGateSpikes = 0;
            silenceSamples += BLK;
          }
        }
      } else {
        aboveGateSpikes = 0;
        // If weak background noise/speech hovered above silGate for 4 blocks
        // (200ms) without foreground speech, credit those 4 blocks to silence.
        if (silenceSamples == 0 && weakPostSpeechBlocks >= 4) {
          silenceSamples += BLK * 4;
        } else {
          silenceSamples += BLK;
        }
        // Adapt noise EMA during post-speech silence / steady background talk
        noiseFloor = min(400.0f, noiseFloor * (1.0f - NOISE_EMA_ALPHA * 0.5f) +
                                     avg * (NOISE_EMA_ALPHA * 0.5f));
      }

      // ENDPOINTING CUTOFF ONLY APPLIES TO LIVE MIC AUDIO, NEVER TO PRE-WAKE
      // DRAIN!
      if (!inPreWake && speechSamples >= MIN_SPEECH_SAMPLES) {
        bool confidentSpeech =
            (peakSpeechEnergy >= max(650.0f, noiseFloor * 3.8f));
        uint32_t effTrailMs = confidentSpeech ? 800UL : 1200UL;
        uint32_t effTrailSamples =
            (uint32_t)((uint64_t)SAMPLE_RATE * effTrailMs / 1000UL);
        if (silenceSamples >= effTrailSamples) {
          captureStopped = true;
          ttsMarkEndOfSpeech(millis());
          Serial.printf("[STT] trailing_sil=%lums confident=%d\n",
                        (unsigned long)effTrailMs, confidentSpeech ? 1 : 0);
          Serial.printf("[STT] Endpoint at %.2fs (trailing_sil %lums, noise %.0f, peak %.0f)\n",
                        (float)sent / SAMPLE_RATE,
                        (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE),
                        noiseFloor, peakSpeechEnergy);
        } else if (sinceBestSamples >= MAX_SILENCE_SAMPLES) {
          captureStopped = true;
          ttsMarkEndOfSpeech(millis());
          Serial.printf("[STT] trailing_sil=%lums confident=%d (hard-cap)\n",
                        (unsigned long)effTrailMs, confidentSpeech ? 1 : 0);
          Serial.printf("[STT] Endpoint (hard-cap) at %.2fs (since-best %lums, noise %.0f, peak %.0f)\n",
                        (float)sent / SAMPLE_RATE,
                        (unsigned long)(sinceBestSamples * 1000UL / SAMPLE_RATE),
                        noiseFloor, peakSpeechEnergy);
        }
      }
    }
  };

  bool uploadBroken = false;

  // Stream pre-wake audio from PSRAM ring buffer cleanly without locking permanent buffers!
  if (hasPreWake) {
    size_t capSamples = 0;
    int16_t *drainBuf = nullptr;
    if (psramFound()) {
      drainBuf = (int16_t *)heap_caps_malloc(
          48000 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (drainBuf) {
        capSamples = 48000;
      }
    }
    if (!drainBuf) {
      const size_t fallbackSamples = 8000; // Match 0.5s SRAM pre-wake ring buffer
      drainBuf = (int16_t *)malloc(fallbackSamples * sizeof(int16_t));
      if (drainBuf) {
        capSamples = fallbackSamples;
      }
    }
    if (drainBuf && capSamples > 0) {
      size_t nDrained = preWakeDrain(drainBuf, capSamples);
      Serial.printf("[STT] Streaming %u pre-wake samples (%.2fs) from ring buffer\n",
                    (unsigned)nDrained, (float)nDrained / SAMPLE_RATE);

      // Single noise-floor calibration pass before state machine run
      float preWakeNoiseAcc = 0.0f;
      uint32_t preWakeNoiseCnt = 0;
      float preWakeMinBlk = 1e9f;
      {
        uint32_t pN = 0;
        float pSum = 0;
        for (size_t i = 0; i < nDrained; i++) {
          pSum += abs((int)drainBuf[i]);
          if (++pN >= BLK) {
            float avg = pSum / (float)pN;
            if (avg > 1.0f && avg < preWakeMinBlk)
              preWakeMinBlk = avg;
            if (avg < computeSpeechGate()) {
              preWakeNoiseAcc += avg;
              preWakeNoiseCnt++;
            }
            pSum = 0;
            pN = 0;
          }
        }
      }
      if (preWakeNoiseCnt >= 4) {
        float measuredNoise = preWakeNoiseAcc / (float)preWakeNoiseCnt;
        noiseFloor = constrain(measuredNoise, 50.0f, 400.0f);
        speechActivityGate = computeSpeechGate();
        calibDone = true;
        Serial.printf("[STT] Pre-wake noise floor %.0f -> speech gate %.0f\n",
                      noiseFloor, speechActivityGate);
      } else if (preWakeMinBlk < 500.0f) {
        noiseFloor = constrain(preWakeMinBlk * 1.05f, 50.0f, 400.0f);
        speechActivityGate = computeSpeechGate();
        calibDone = true;
      } else {
        // Pre-wake had continuous speech: use a slightly higher safe baseline
        // so live audio isn't skipped by a 250ms calibration gate
        noiseFloor = 240.0f;
        speechActivityGate = computeSpeechGate();
        calibDone = true;
      }

      uint32_t pN = 0;
      float pSum = 0;
      for (size_t i = 0; i < nDrained && sent < recordSamples; i++) {
        int16_t pcm = drainBuf[i];
        uint32_t a = abs((int)pcm);
        sumAbs += a;
        if (a > vuMax)
          vuMax = a;
        pSum += a;
        if (++pN >= BLK) {
          float avg = pSum / (float)pN;
          processBlock(avg, true);
          pSum = 0;
          pN = 0;
        }
        replayBuf.push(pcm);
        out[outPos++] = pcm & 0xff;
        out[outPos++] = (pcm >> 8) & 0xff;
        sent++;
        if (outPos >= (int)OUT_BYTES) {
          if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
            if (replayBuf.pcm != nullptr) {
              uploadBroken = true;
              client.stop();
              s_sttTls.reset();
              Serial.println("[STT] Socket write error during pre-wake -> "
                             "buffering to PSRAM");
            } else {
              heap_caps_free(drainBuf);
              return bail("upload failed");
            }
          }
          outPos = 0;
        }
      }
      heap_caps_free(drainBuf);

      // Non-blocking flush of stale I2S DMA frames already queued during TLS
      // connect / bridge stop so they are not uploaded a second time after
      // preWakeDrain(). Timeout=0 never waits for or drops new live speech.
      uint32_t flushedSamples = 0;
      const uint32_t maxFlushSamples = SAMPLE_RATE * 2UL;
      while (flushedSamples < maxFlushSamples) {
        size_t fBytes = 0;
        esp_err_t fe = i2s_channel_read(rxHandle, raw, RAW_BYTES, &fBytes, 0);
        if (fe != ESP_OK || fBytes == 0)
          break;
        flushedSamples += (uint32_t)(fBytes / (2 * sizeof(int32_t)));
      }
      Serial.printf("[STT] flushed stale DMA samples=%lu\n",
                    (unsigned long)flushedSamples);

      if (silenceSamples >= BLK * 2 && speechSamples < MIN_SPEECH_SAMPLES) {
        speechStarted = false;
        speechSamples = 0;
        silenceSamples = 0;
        sinceBestSamples = 0;
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
        consecutiveSpeechBlocks = 0;
        peakSpeechEnergy = 0.0f;
        maxBlkAvg = 0.0f;
        prevBlkAvgBeforeOnset = 0.0f;
        hasPrevBlkBeforeOnset = false;
        Serial.println("[STT] Wake word concluded with pause; waiting for "
                       "command in live audio");
      } else {
        if (silenceSamples >= BLK * 2) {
          silenceSamples = 0;
        }
        aboveGateSpikes = 0;
        weakPostSpeechBlocks = 0;
      }
      sinceBestSamples = 0;
    }
  }

  while (sent < recordSamples && !captureStopped) {
    if (cancelRequest)
      return bail("cancelled");
    size_t bytesRead = 0;
    esp_err_t e = i2s_channel_read(rxHandle, raw, RAW_BYTES, &bytesRead, 1000);
    if (e != ESP_OK)
      return bail("mic read failed");
    int frames = bytesRead / (2 * sizeof(int32_t));
    float chunkAbsSum = 0.0f;
    int chunkFrames = 0;
    int activeSlot = getMicSlot();
    if (activeSlot != 0 && activeSlot != 1)
      activeSlot = 0;
    for (int i = 0; i < frames && sent < recordSamples; i++) {
      liveSent++;
      int32_t s32 = raw[i * 2 + activeSlot];
      float x = (float)(s32 >> 8) / 256.0f;
      float y = x - prevIn + 0.995f * prevOut;
      prevIn = x;
      prevOut = y;
      y *= MIC_GAIN;
      // Soft saturation compression knee prevents harsh digital square-wave
      // clipping
      if (y > 28000.0f) {
        y = 28000.0f + (y - 28000.0f) * 0.25f;
      } else if (y < -28000.0f) {
        y = -28000.0f + (y + 28000.0f) * 0.25f;
      }
      if (y > 32767.0f)
        y = 32767.0f;
      else if (y < -32768.0f)
        y = -32768.0f;
      int16_t pcm = (int16_t)y;
      uint32_t a = abs((int)pcm);
      sumAbs += a;
      chunkAbsSum += (float)a;
      chunkFrames++;

      // ---- Mic slot L/R auto-calibration (first 250 ms of live mic) ----
      if (!micSlotCalibDone) {
        calibSumL += fabsf((float)(raw[i * 2] >> 16));
        calibSumR += fabsf((float)(raw[i * 2 + 1] >> 16));
        micSlotCalibSamples++;
        if (micSlotCalibSamples >= SAMPLE_RATE / 4) {
          if (!micSlotLocked) {
            if (calibSumL > 3.0f * calibSumR && calibSumL > 20.0f) {
              setMicSlot(0, false);
            } else if (calibSumR > 3.0f * calibSumL && calibSumR > 20.0f) {
              setMicSlot(1, false);
            }
            Serial.printf(
                "[STT] Auto-calibrated Mic Slot: %d (L=%.1f, R=%.1f)\n",
                micSlot, calibSumL / micSlotCalibSamples,
                calibSumR / micSlotCalibSamples);
          }
          micSlotCalibDone = true;
        }
      }

      // ---- Calibration window (first 250 ms of live mic) ----
      if (!calibDone) {
        if (noiseSamples < SAMPLE_RATE / 4) {
          noiseSum += a;
          noiseSamples++;
          if (noiseSamples == SAMPLE_RATE / 4) {
            float measuredNoise = noiseSum / (float)noiseSamples;
            noiseFloor = constrain(measuredNoise, 50.0f, 400.0f);
            speechActivityGate = computeSpeechGate();
            calibDone = true;
            Serial.printf("[STT] Ambient noise floor %.0f (raw %.0f) -> speech "
                          "gate %.0f (Mic Slot %d)\n",
                          noiseFloor, measuredNoise, speechActivityGate,
                          micSlot);
          }
        }
      } else {
        // ---- Endpointer block accumulation ----
        if (a > vuMax)
          vuMax = a;
        blkSum += a;
        if (++blkN >= BLK) {
          float avg = blkSum / (float)blkN;
          processBlock(avg, false);
          blkSum = 0;
          blkN = 0;
        }
      }

      replayBuf.push(pcm);
      out[outPos++] = pcm & 0xff;
      out[outPos++] = (pcm >> 8) & 0xff;
      sent++;
      if (outPos >= (int)OUT_BYTES) {
        if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
          if (replayBuf.pcm != nullptr) {
            uploadBroken = true;
            client.stop();
            s_sttTls.reset();
            Serial.println(
                "[STT] Socket write error mid-stream -> buffering to PSRAM");
          } else {
            return bail("upload failed");
          }
        }
        outPos = 0;
      }
    }
    if (chunkFrames > 0) {
      soundLevelUpdateListening(chunkAbsSum / (float)chunkFrames,
                                speechStarted);
    }
    if (sent - lastProgress >= SAMPLE_RATE) {
      lastProgress = sent;
      if (currentLogLevel >= LOG_LEVEL_DEBUG) {
        Serial.printf("[STT] %.0f sec, avg %.0f peak %lu loudest-block %.0f\n",
                      (float)sent / SAMPLE_RATE, sumAbs / sent,
                      (unsigned long)vuMax, maxBlkAvg);
      }
      vuMax = 0;
    }
    serviceUi();
  }

  uint32_t capturedSamples = sent;
  soundLevelResetListening();
  const bool hasEnoughSpeech =
      (liveSpeechSamples >= BLK * 3) ||
      (hasPreWake && speechSamples >= MIN_SPEECH_SAMPLES);
  const bool hadRealLiveSpeech =
      speechStarted && (speechSamples >= MIN_SPEECH_SAMPLES) &&
      hasEnoughSpeech &&
      (peakSpeechEnergy >= max(420.0f, noiseFloor * 2.2f));
  if (!hadRealLiveSpeech) {
    Serial.printf("[STT] Silence/noise threshold not met (speech=%.2fs "
                  "live=%.2fs peak=%.0f noise=%.0f), aborting upload\n",
                  (float)speechSamples / SAMPLE_RATE,
                  (float)liveSpeechSamples / SAMPLE_RATE, peakSpeechEnergy,
                  noiseFloor);
    return bail("quiet");
  }

  robotStateDesc = "Transcribing...";

  if (outPos > 0) {
    if (!uploadBroken && !sttWriteChunk(client, out, outPos)) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
        return bail("upload failed");
      }
    }
    outPos = 0;
  }

  // Always log the final endpoint summary (even if max-time was hit)
  if (!captureStopped) {
    // Recording reached the hard 7-second max without endpoint firing
    Serial.printf(
        "[STT] Endpoint at %.2fs (speech %.2fs, trailing_sil %lums [max-time], "
        "noise %.0f, peak %.0f, spGate %.0f)\n",
        (float)capturedSamples / SAMPLE_RATE,
        (float)speechSamples / SAMPLE_RATE,
        (unsigned long)(silenceSamples * 1000UL / SAMPLE_RATE), noiseFloor,
        peakSpeechEnergy, speechActivityGate);
  }

  Serial.printf("[STT] Done. captured %.2f s, avg %.0f, loudest 100ms block "
                "%.0f (gate %.0f)\n",
                (float)capturedSamples / SAMPLE_RATE,
                (sent > 0 ? sumAbs / sent : 0.0f), maxBlkAvg,
                speechActivityGate);
  if (!speechStarted)
    return bail("quiet");

  if (!uploadBroken) {
    if (!sttWriteChunk(client, (const uint8_t *)part2.c_str(), part2.length()) ||
        !sttWriteChunk(client, (const uint8_t *)ending.c_str(), ending.length())) {
      if (replayBuf.pcm != nullptr) {
        uploadBroken = true;
        client.stop();
        s_sttTls.reset();
      } else {
        return bail("upload failed");
      }
    } else {
      // Send HTTP/1.1 chunked transfer stream terminator (0\r\n\r\n)
      static const char chunkTerminator[] = "0\r\n\r\n";
      if (!clientWriteAll(client, (const uint8_t *)chunkTerminator, 5)) {
        if (replayBuf.pcm != nullptr) {
          uploadBroken = true;
          client.stop();
          s_sttTls.reset();
        } else {
          return bail("upload failed");
        }
      } else {
        client.flush();
      }
    }
  }
  workBufs.release();
  Serial.printf("[STT] %s. Waiting for response...\n",
                uploadBroken
                    ? "Stream buffered in PSRAM; replaying on fresh TLS"
                    : "Upload complete");
  setEmotion(EMOTION_THINKING);

  String response;
  String retryAfterVal;
  uint32_t sttWaitStartAt = millis();
  lastLatRecMs = sttWaitStartAt - recTurnStartAt;
  bool keptAlive = false;
  int statusCode = 0;
  if (uploadBroken) {
    client.stop();
    s_sttTls.reset();
    if (!cancelRequest && replayBuf.count > 0) {
      statusCode = sttUploadReplay(cfg, host, path, replayBuf.pcm,
                                   replayBuf.count, response, retryAfterVal);
    }
  } else {
    statusCode = sttReadHttpResponse(client, "STT", response, retryAfterVal,
                                     useKeepAlive, &keptAlive,
                                     reusedPrimary ? 4000UL : 12000UL);
    if (keptAlive) {
      s_sttTls.host = host;
      s_sttTls.lastUsedAt = millis();
    } else {
      s_sttTls.reset();
    }
  }
  if (statusCode == -2 || cancelRequest) {
    return bail("cancelled");
  }

  // If a kept-alive TLS socket quietly dropped mid-upload, replay seamlessly on fresh primary TLS
  if (!uploadBroken && statusCode == 0 && reusedPrimary && !cancelRequest &&
      replayBuf.count > 0) {
    Serial.println("[STT] Kept-alive connection dropped -> retrying primary from PSRAM buffer");
    statusCode = sttUploadReplay(cfg, host, path, replayBuf.pcm,
                                 replayBuf.count, response, retryAfterVal);
    if (statusCode == -2 || cancelRequest) {
      return bail("cancelled");
    }
  }

  if ((statusCode == 0 || statusCode == 401 || statusCode == 403 ||
       statusCode == 429 || statusCode >= 500) &&
      !triedFallback && altAvailable && replayBuf.count > 0) {
    Serial.printf("[STT] Primary HTTP %d -> falling back to %s\n", statusCode,
                  altCfg.sarvam ? "sarvam" : "groq");
    addTerminalLog("[STT] Primary failed (HTTP " + String(statusCode) +
                   ") -> fallback to " +
                   String(altCfg.sarvam ? "Sarvam" : "Groq"));
    triedFallback = true;
    String fbResp, fbRetry;
    int fbStatus = sttUploadReplay(altCfg, altHost, altPath, replayBuf.pcm,
                                   replayBuf.count, fbResp, fbRetry);
    if (fbStatus == -2 || cancelRequest) {
      return bail("cancelled");
    }
    if (fbStatus == 200 || statusCode == 0 ||
        (statusCode >= 500 && fbStatus > 0 && fbStatus != 429)) {
      statusCode = fbStatus;
      response = fbResp;
      retryAfterVal = fbRetry;
    }
  }
  replayBuf.release();
  lastLatSttMs = millis() - sttWaitStartAt;

  if (statusCode != 200) {
    Serial.print("[STT] Error body: ");
    Serial.println(response.substring(0, 300));
    if (statusCode == 429) {
      sttFail = retryAfterVal.length()
                    ? ("HTTP 429 (retry after " + retryAfterVal + "s)")
                    : String("HTTP 429 (rate limited)");
      addTerminalLog("[STT] " + sttFail);
    } else {
      sttFail =
          (statusCode > 0) ? ("HTTP " + String(statusCode)) : String("no reply");
    }
    restoreWebAndAP(apWasUp);
    return "";
  }
  auto extractVerboseMetric = [](const String &json, const char *key,
                                 bool takeMax, bool &found) -> float {
    found = false;
    float best = takeMax ? -1e9f : 1e9f;
    String needle = String("\"") + key + "\":";
    int pos = 0;
    while (true) {
      int idx = json.indexOf(needle, pos);
      if (idx < 0)
        break;
      int vStart = idx + needle.length();
      while (vStart < (int)json.length() &&
             (json[vStart] == ' ' || json[vStart] == '\t'))
        vStart++;
      int vEnd = vStart;
      while (vEnd < (int)json.length()) {
        char c = json[vEnd];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' ||
            c == 'e' || c == 'E')
          vEnd++;
        else
          break;
      }
      if (vEnd > vStart) {
        float val = json.substring(vStart, vEnd).toFloat();
        if (isfinite(val)) {
          if (!found || (takeMax ? (val > best) : (val < best))) {
            best = val;
            found = true;
          }
        }
      }
      pos = vEnd;
    }
    return found ? best : 0.0f;
  };

  auto normalizeForHalluc = [](const String &in) -> String {
    String s = in;
    s.trim();
    s.toLowerCase();
    String out;
    out.reserve(s.length());
    bool lastSpace = true;
    for (size_t i = 0; i < s.length(); i++) {
      char c = s[i];
      if (c == '.' || c == ',' || c == '!' || c == '?' || c == ';' ||
          c == ':' || c == '"' || c == '\'')
        continue;
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        if (!lastSpace) {
          out += ' ';
          lastSpace = true;
        }
      } else {
        out += c;
        lastSpace = false;
      }
    }
    out.trim();
    return out;
  };

  auto wordOverlapRatio = [](const String &aNorm, const String &bNorm) -> float {
    if (!aNorm.length() || !bNorm.length())
      return 0.0f;
    int total = 0;
    int matched = 0;
    int pos = 0;
    while (pos < (int)aNorm.length()) {
      int sp = aNorm.indexOf(' ', pos);
      int end = (sp < 0) ? (int)aNorm.length() : sp;
      String w = aNorm.substring(pos, end);
      if (w.length() >= 2) {
        total++;
        String paddedB = " " + bNorm + " ";
        if (paddedB.indexOf(" " + w + " ") >= 0) {
          matched++;
        }
      }
      if (sp < 0)
        break;
      pos = sp + 1;
    }
    return (total > 0) ? ((float)matched / (float)total) : 0.0f;
  };

  String text = jsonTextField(response, "transcript");
  if (!text.length())
    text = jsonTextField(response, "text");
  text.trim();
  Serial.print("[STT] Text: ");
  Serial.println(text);

  // Follow-up hallucination guard (silentEntry == true only on follow-up turns)
  if (silentEntry && text.length() > 0) {
    bool hasNoSpeech = false;
    bool hasLogprob = false;
    float noSpeechProb =
        extractVerboseMetric(response, "no_speech_prob", true, hasNoSpeech);
    float avgLogprob =
        extractVerboseMetric(response, "avg_logprob", false, hasLogprob);
    bool weakAudio = (peakSpeechEnergy < max(1200.0f, noiseFloor * 3.5f));
    bool weakEchoAudio = (peakSpeechEnergy < max(1200.0f, noiseFloor * 3.5f) * 1.5f);
    String norm = normalizeForHalluc(text);
    int wordCount = 0;
    {
      int wp = 0;
      while (wp < (int)norm.length()) {
        while (wp < (int)norm.length() && norm[wp] == ' ')
          wp++;
        if (wp >= (int)norm.length())
          break;
        wordCount++;
        while (wp < (int)norm.length() && norm[wp] != ' ')
          wp++;
      }
    }
    const char *dropReason = nullptr;

    if (hasNoSpeech && noSpeechProb > 0.6f && hasLogprob && avgLogprob < -1.0f) {
      dropReason = "no_speech_and_low_logprob";
    } else if (weakEchoAudio && wordCount < 3 && lastLlmAnswer.length() > 0 &&
               wordOverlapRatio(norm, normalizeForHalluc(lastLlmAnswer)) >
                   0.60f) {
      dropReason = "echo_overlap";
    } else if (weakAudio || (hasNoSpeech && noSpeechProb > 0.35f)) {
      static const char *const kHallucList[] = {
          "thank you for watching",
          "thanks for watching",
          "please subscribe",
          "subscribe to my channel",
          "subtitles by",
          "देखने के लिए धन्यवाद",
          "सब्सक्राइब करें",
          "धन्यवाद दोस्तों"};
      if (norm == "you") {
        dropReason = "blocklist_you";
      } else {
        for (const char *h : kHallucList) {
          if (norm.indexOf(h) >= 0) {
            dropReason = "blocklist";
            break;
          }
        }
      }
    }

    if (dropReason) {
      Serial.printf(
          "[STT] Dropped likely hallucination: %s (nsp=%.2f lp=%.2f peak=%.0f)\n",
          dropReason, hasNoSpeech ? noSpeechProb : -1.0f,
          hasLogprob ? avgLogprob : 0.0f, peakSpeechEnergy);
      sttFail = "quiet";
      restoreWebAndAP(apWasUp);
      return "";
    }
  }
  if (!text.length()) {
    const uint32_t MIN_UNCLEAR_SPEECH_SAMPLES = (SAMPLE_RATE * 450UL) / 1000UL;
    if (liveSpeechSamples >= MIN_UNCLEAR_SPEECH_SAMPLES &&
        peakSpeechEnergy >= max(900.0f, noiseFloor * 3.0f)) {
      sttFail = "empty";
    } else {
      Serial.printf("[STT] Empty transcript after brief/low audio "
                    "(live=%.2fs peak=%.0f noise=%.0f); treating as quiet\n",
                    (float)liveSpeechSamples / SAMPLE_RATE, peakSpeechEnergy,
                    noiseFloor);
      sttFail = "quiet";
    }
  }
  restoreWebAndAP(apWasUp);
  return text;
}

// ============================================================
// TEXT-TO-SPEECH (TTS)
