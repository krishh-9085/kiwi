#include "ai/tts/AiTtsInternal.h"
#include "ai/tts/AiTtsService.h"
#include "config/AiConfig.h"
#include "config/BehaviorConfig.h"
#include "config/CoreConfig.h"
#include "core/CoreTypes.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include <Arduino.h>
#include <ctype.h>

// ============================================================
// Microsoft Azure AI Speech TTS Provider (F0 Free Tier)
// Endpoint: POST https://{region}.tts.speech.microsoft.com/cognitiveservices/v1
// Auth:     Ocp-Apim-Subscription-Key: <azureApiKey>
// Format:   raw-16khz-16bit-mono-pcm (headerless 16-bit PCM @ 16000 Hz)
// Limit:    20 transactions / 60s on F0 -> >= 3100 ms pacing enforced.
// ============================================================

static constexpr uint32_t kAzurePacingMs = 3100UL;
static constexpr uint32_t kAzureAuthCooldownMs = 10UL * 60UL * 1000UL;
static constexpr uint32_t kAzureRateLimitCooldownMs = 60UL * 1000UL;

static uint32_t s_azureLastReqAt = 0;

static const char *const kAzureValidVoices[] = {
    "hi-IN-SwaraNeural",
    "hi-IN-MadhurNeural",
    "hi-IN-AaravNeural",
    "hi-IN-AnanyaNeural",
    "hi-IN-AartiNeural",
    "hi-IN-ArjunNeural",
    "hi-IN-KavyaNeural",
    "hi-IN-KunalNeural",
    "hi-IN-RehaanNeural",
    "en-IN-NeerjaNeural",
};
static constexpr size_t kAzureValidVoiceCount =
    sizeof(kAzureValidVoices) / sizeof(kAzureValidVoices[0]);

bool azureIsValidVoice(const String &voice) {
  for (size_t i = 0; i < kAzureValidVoiceCount; i++) {
    if (voice == kAzureValidVoices[i]) {
      return true;
    }
  }
  return false;
}

static String sanitizeAzureRegion(const String &region) {
  String r = region;
  r.trim();
  r.toLowerCase();
  String clean;
  clean.reserve(r.length());
  for (size_t i = 0; i < r.length(); i++) {
    char c = r[i];
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
      clean += c;
    }
  }
  if (clean.length() == 0) {
    return "centralindia";
  }
  return clean;
}

// Single host-building helper used by BOTH prewarm and synthesis.
String azureBuildHost(const String &region) {
  return sanitizeAzureRegion(region) + ".tts.speech.microsoft.com";
}

String azureBuildEndpointUrl(const String &region) {
  return "https://" + azureBuildHost(region) + "/cognitiveservices/v1";
}

static const char *azureVoiceLocale(const String &voice) {
  return voice.startsWith("en-IN-") ? "en-IN" : "hi-IN";
}

static bool azureVoiceSupportsStyle(const String &voice) {
  return (voice == "hi-IN-SwaraNeural" || voice == "en-IN-NeerjaNeural");
}

static const char *azureStyleForEmotion(Emotion emo) {
  switch (emo) {
  case EMOTION_HAPPY:
  case EMOTION_EXCITED:
  case EMOTION_LAUGHING:
  case EMOTION_PARTY:
    return "cheerful";
  case EMOTION_SAD:
  case EMOTION_CRYING:
  case EMOTION_SCARED:
  case EMOTION_NERVOUS:
  case EMOTION_CARING:
    return "empathetic";
  default:
    return nullptr; // plain voice (never use newscast for conversation)
  }
}

static String azureStripAllTags(const String &in) {
  String out;
  out.reserve(in.length());
  bool inBracket = false;
  bool inAngle = false;
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (inBracket) {
      if (c == ']')
        inBracket = false;
      continue;
    }
    if (inAngle) {
      if (c == '>')
        inAngle = false;
      continue;
    }
    if (c == '[') {
      inBracket = true;
      continue;
    }
    if (c == '<') {
      inAngle = true;
      continue;
    }
    out += c;
  }
  out.trim();
  return out;
}

static String azureXmlEscape(const String &in) {
  String out;
  out.reserve(in.length() + 16);
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    switch (c) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    case '"':
      out += "&quot;";
      break;
    case '\'':
      out += "&apos;";
      break;
    default:
      out += c;
      break;
    }
  }
  return out;
}

static String azureBuildSsml(const String &plainText, const String &voice,
                             Emotion emo) {
  const char *locale = azureVoiceLocale(voice);
  const char *style = azureVoiceSupportsStyle(voice) ? azureStyleForEmotion(emo) : nullptr;
  String escaped = azureXmlEscape(plainText);
  String ssml;
  ssml.reserve(escaped.length() + 256);
  ssml = "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis'";
  if (style) {
    ssml += " xmlns:mstts='http://www.w3.org/2001/mstts'";
  }
  ssml += " xml:lang='";
  ssml += locale;
  ssml += "'><voice name='";
  ssml += voice;
  ssml += "'>";
  if (style) {
    ssml += "<mstts:express-as style='";
    ssml += style;
    ssml += "' styledegree='1.2'>";
    ssml += escaped;
    ssml += "</mstts:express-as>";
  } else {
    ssml += escaped;
  }
  ssml += "</voice></speak>";
  return ssml;
}

static bool azureWaitPacing() {
  if (s_azureLastReqAt == 0)
    return true;
  uint32_t elapsed = (uint32_t)(millis() - s_azureLastReqAt);
  if (elapsed >= kAzurePacingMs)
    return true;
  uint32_t waitMs = kAzurePacingMs - elapsed;
  Serial.printf("[AZURE] pacing wait ms=%lu\n", (unsigned long)waitMs);
  uint32_t t0 = millis();
  while ((uint32_t)(millis() - t0) < waitMs) {
    if (cancelRequest)
      return false;
    lastProgressAt = millis();
    serviceUi();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  return !cancelRequest;
}

int ttsAzure(const String &text) {
  if (azureApiKey.length() == 0) {
    Serial.println("[AZURE] error status=0 msg=missing_api_key");
    return TTS_NONE;
  }
  if (!ttsAzureIsHealthy()) {
    Serial.println("[AZURE] error status=0 msg=cooldown_active");
    return TTS_NONE;
  }

  String cleanText = azureStripAllTags(text);
  if (cleanText.length() == 0) {
    Serial.println("[AZURE] error status=0 msg=empty_text");
    return TTS_NONE;
  }

  String voice = azureIsValidVoice(azureVoice) ? azureVoice : String("hi-IN-SwaraNeural");
  Emotion emo = currentEmotion.load();
  String ssml = azureBuildSsml(cleanText, voice, emo);
  String url = azureBuildEndpointUrl(azureRegion);

  for (int attempt = 1; attempt <= 2 && !cancelRequest; attempt++) {
    if (!azureWaitPacing()) {
      Serial.println("[AZURE] error status=0 msg=cancelled_during_pacing");
      return TTS_NONE;
    }

    uint32_t reqStartMs = millis();
    s_azureLastReqAt = reqStartMs;

    int httpStatus = 0;
    bool quotaErr = false;
    size_t bytesTotal = 0;
    uint32_t firstAudioMs = 0;
    uint32_t blockedMs = 0;
    uint32_t connectMs = 0;
    bool reused = false;

    int res = ttsAzureStreamPost(url, ssml, azureApiKey, reqStartMs,
                                 &httpStatus, &quotaErr, &bytesTotal,
                                 &firstAudioMs, &blockedMs, &connectMs,
                                 &reused);

    if (res != TTS_NONE) {
      Serial.printf("[AZURE] connect ms=%lu reused=%d\n",
                    (unsigned long)connectMs, reused ? 1 : 0);
      Serial.printf("[AZURE] first_audio ms=%lu\n",
                    (unsigned long)firstAudioMs);
      Serial.printf("[AZURE] complete chars=%u bytes=%u blocked_ms=%lu\n",
                    (unsigned)cleanText.length(), (unsigned)bytesTotal,
                    (unsigned long)blockedMs);
      return res;
    }

    if (cancelRequest) {
      Serial.println("[AZURE] error status=0 msg=cancelled");
      return TTS_NONE;
    }

    if (httpStatus == 401 || httpStatus == 403) {
      Serial.printf("[AZURE] auth error status=%d\n", httpStatus);
      ttsAzureMarkCooldown(httpStatus, kAzureAuthCooldownMs);
      return TTS_NONE;
    }

    if (httpStatus == 400) {
      Serial.printf("[AZURE] error status=400 msg=bad_ssml\n");
      return TTS_NONE;
    }

    if (httpStatus == 429) {
      Serial.printf("[AZURE] error status=429 attempt=%d bytes=%u quota=%d\n",
                    attempt, (unsigned)bytesTotal, quotaErr ? 1 : 0);
      // Retry ONCE only if no audio was received and not a hard quota exhaustion.
      if (attempt == 1 && bytesTotal == 0 && !quotaErr) {
        continue;
      }
      ttsAzureMarkCooldown(429, kAzureRateLimitCooldownMs);
      return TTS_NONE;
    }

    Serial.printf("[AZURE] error status=%d attempt=%d bytes=%u\n",
                  httpStatus, attempt, (unsigned)bytesTotal);
    if (bytesTotal == 0) {
      ttsAzureMarkFailure();
    }
    return TTS_NONE;
  }

  return TTS_NONE;
}
