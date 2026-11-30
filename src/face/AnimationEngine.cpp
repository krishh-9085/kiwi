#include "face/AnimationEngine.h"
#include "config/AppConfig.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"
#include <Adafruit_SSD1306.h>
#include <Preferences.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <math.h>

namespace {
constexpr size_t OLED_FRAME_BYTES = SCREEN_WIDTH * SCREEN_HEIGHT / 8;
constexpr uint8_t MAX_CUSTOM_ANIMATIONS = 3;
std::atomic<uint8_t> activeAnimation{0};
std::atomic<uint16_t> animationFrame{0};
std::atomic<uint32_t> nextFrameAt{0};
std::atomic<bool> animForceFirstFrame{false};
std::atomic<bool> playing{false};
SemaphoreHandle_t s_animMutex = nullptr;
portMUX_TYPE s_animMuxInitLock = portMUX_INITIALIZER_UNLOCKED;

bool animLock(uint32_t waitMs) {
  if (!s_animMutex) {
    portENTER_CRITICAL(&s_animMuxInitLock);
    if (!s_animMutex) {
      s_animMutex = xSemaphoreCreateMutex();
    }
    portEXIT_CRITICAL(&s_animMuxInitLock);
  }
  if (!s_animMutex)
    return false;
  return xSemaphoreTake(s_animMutex, pdMS_TO_TICKS(waitMs)) == pdTRUE;
}

void animUnlock() {
  if (s_animMutex)
    xSemaphoreGive(s_animMutex);
}

uint8_t *customFrame = nullptr;
uint8_t *customFrames[MAX_CUSTOM_ANIMATIONS] = {};
bool customFrameAvailable[MAX_CUSTOM_ANIMATIONS] = {};
String customAnimationNames[MAX_CUSTOM_ANIMATIONS];

uint8_t *allocOledFrameBuf() {
  uint8_t *p = nullptr;
  if (psramFound()) {
    p = (uint8_t *)heap_caps_malloc(OLED_FRAME_BYTES,
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (!p) {
    p = (uint8_t *)malloc(OLED_FRAME_BYTES);
  }
  return p;
}
bool uploadIsText = false;
bool uploadFailed = false;
size_t uploadBytes = 0;
uint8_t uploadHexValue = 0;
uint8_t uploadHexDigits = 0;
bool uploadSawZero = false;
bool uploadSawHexPrefix = false;
bool uploadReadingTextBytes = false;
String uploadTextHeader;
String uploadDisplayName;

int hexDigitValue(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

void drawCustomFrame(uint8_t slot) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  if (animLock(5)) {
    if (slot < MAX_CUSTOM_ANIMATIONS && customFrameAvailable[slot] &&
        customFrames[slot]) {
      display.drawBitmap(0, 0, customFrames[slot], SCREEN_WIDTH, SCREEN_HEIGHT,
                         SSD1306_WHITE);
    }
    animUnlock();
  }
  presentDisplay(true);
}
} // namespace

void initAnimations() {
  if (!animLock(200))
    return;
  Preferences prefs;
  if (!prefs.begin("oledanim", true)) {
    animUnlock();
    return;
  }
  for (uint8_t i = 0; i < MAX_CUSTOM_ANIMATIONS; i++) {
    String frameKey = "frame" + String(i);
    String nameKey = "name" + String(i);
    if (prefs.getBytesLength(frameKey.c_str()) == OLED_FRAME_BYTES) {
      if (!customFrames[i])
        customFrames[i] = allocOledFrameBuf();
      customFrameAvailable[i] =
          customFrames[i] &&
          prefs.getBytes(frameKey.c_str(), customFrames[i], OLED_FRAME_BYTES) ==
              OLED_FRAME_BYTES;
    } else {
      customFrameAvailable[i] = false;
    }
    customAnimationNames[i] = prefs.getString(nameKey.c_str(), "");
    if (customFrameAvailable[i] && customAnimationNames[i].length() == 0)
      customAnimationNames[i] = "Saved Upload " + String(i + 1);
  }
  // Migrate the original single-upload format into the first named slot.
  if (!customFrameAvailable[0] &&
      prefs.getBytesLength("custom") == OLED_FRAME_BYTES) {
    if (!customFrames[0])
      customFrames[0] = allocOledFrameBuf();
    if (customFrames[0] &&
        prefs.getBytes("custom", customFrames[0], OLED_FRAME_BYTES) ==
            OLED_FRAME_BYTES) {
      customFrameAvailable[0] = true;
      customAnimationNames[0] = "Saved Upload";
    }
  }
  prefs.end();
  animUnlock();
}

bool animationIsActive() { return playing.load(); }

bool hasCustomAnimationSlot(uint8_t slot) {
  if (slot >= MAX_CUSTOM_ANIMATIONS)
    return false;
  if (!animLock(50))
    return false;
  bool ok = customFrameAvailable[slot] && customFrames[slot];
  animUnlock();
  return ok;
}

void playAnimation(uint8_t slot) {
  if (!oledOK || slot >= MAX_CUSTOM_ANIMATIONS)
    return;
  if (!animLock(50))
    return;
  bool available = customFrameAvailable[slot] && customFrames[slot];
  animUnlock();
  if (!available)
    return;
  bannerActive = false;
  activeAnimation.store(slot);
  animationFrame.store(0);
  nextFrameAt.store(millis());
  animForceFirstFrame.store(true);
  playing.store(true);
}

void stopAnimation() { playing.store(false); }

void tickAnimation(uint32_t now) {
  if (!playing.load())
    return;
  bool first = animForceFirstFrame.exchange(false);
  if (!first && (int32_t)(now - nextFrameAt.load()) < 0)
    return;
  drawCustomFrame(activeAnimation.load());
  nextFrameAt.store(now + 90);
}

String animationListJson() {
  String json = "[";
  if (!animLock(80)) {
    json += "]";
    return json;
  }
  bool first = true;
  for (uint8_t i = 0; i < MAX_CUSTOM_ANIMATIONS; i++) {
    if (!customFrameAvailable[i])
      continue;
    if (!first)
      json += ",";
    first = false;
    String safeName = customAnimationNames[i];
    safeName.replace("\\", "\\\\");
    safeName.replace("\"", "\\\"");
    json += "{\"slot\":" + String(i) + ",\"name\":\"" + safeName + "\"}";
  }
  animUnlock();
  json += "]";
  return json;
}

void beginCustomAnimationUpload(const String &filename,
                                const String &displayName) {
  if (!customFrame) {
    customFrame = allocOledFrameBuf();
  }
  uploadIsText = !filename.endsWith(".bin") && !filename.endsWith(".raw");
  uploadFailed = (customFrame == nullptr);
  uploadBytes = 0;
  uploadHexValue = 0;
  uploadHexDigits = 0;
  uploadSawZero = false;
  uploadSawHexPrefix = false;
  uploadReadingTextBytes = !uploadIsText;
  uploadTextHeader = "";
  String chosenName = displayName;
  chosenName.trim();
  if (chosenName.length() == 0) {
    chosenName = filename;
    int slash = chosenName.lastIndexOf('/');
    if (slash >= 0)
      chosenName = chosenName.substring(slash + 1);
    int dot = chosenName.lastIndexOf('.');
    if (dot > 0)
      chosenName = chosenName.substring(0, dot);
  }
  chosenName.replace("\"", "'");
  if (chosenName.length() > 24)
    chosenName = chosenName.substring(0, 24);
  uploadDisplayName = chosenName;
}

bool writeCustomAnimationUpload(const uint8_t *data, size_t length) {
  if (uploadFailed)
    return false;
  if (!uploadIsText) {
    if (uploadBytes + length > OLED_FRAME_BYTES) {
      uploadFailed = true;
      return false;
    }
    memcpy(customFrame + uploadBytes, data, length);
    uploadBytes += length;
    return true;
  }

  for (size_t i = 0; i < length; i++) {
    char c = (char)data[i];
    if (uploadIsText && !uploadReadingTextBytes) {
      uploadTextHeader += c;
      if (uploadTextHeader.length() > 64)
        uploadTextHeader.remove(0, uploadTextHeader.length() - 64);
      if (uploadTextHeader.indexOf("frame0[1024]") >= 0) {
        uploadReadingTextBytes = true;
        uploadTextHeader = "";
        uploadSawZero = false;
        uploadSawHexPrefix = false;
      }
      continue;
    }
    if (!uploadSawHexPrefix) {
      if (uploadSawZero) {
        if (c == 'x' || c == 'X') {
          uploadSawHexPrefix = true;
          uploadHexValue = 0;
          uploadHexDigits = 0;
        } else {
          uploadSawZero = c == '0';
        }
      } else {
        uploadSawZero = c == '0';
      }
      continue;
    }

    int digit = hexDigitValue(c);
    if (digit < 0) {
      uploadSawZero = false;
      uploadSawHexPrefix = false;
      uploadHexValue = 0;
      uploadHexDigits = 0;
      continue;
    }

    uploadHexValue = (uint8_t)((uploadHexValue << 4) | digit);
    uploadHexDigits++;
    if (uploadHexDigits == 2) {
      if (uploadBytes >= OLED_FRAME_BYTES) {
        uploadFailed = true;
        return false;
      }
      customFrame[uploadBytes++] = uploadHexValue;
      uploadSawZero = false;
      uploadSawHexPrefix = false;
      uploadHexValue = 0;
      uploadHexDigits = 0;
    }
  }
  return true;
}

bool finishCustomAnimationUpload() {
  bool ok = false;
  if (!uploadFailed && uploadBytes == OLED_FRAME_BYTES && customFrame &&
      animLock(100)) {
    uint8_t slot = MAX_CUSTOM_ANIMATIONS;
    for (uint8_t i = 0; i < MAX_CUSTOM_ANIMATIONS; i++) {
      if (!customFrameAvailable[i]) {
        slot = i;
        break;
      }
    }
    if (slot < MAX_CUSTOM_ANIMATIONS) {
      Preferences prefs;
      if (prefs.begin("oledanim", false)) {
        String frameKey = "frame" + String(slot);
        String nameKey = "name" + String(slot);
        size_t saved =
            prefs.putBytes(frameKey.c_str(), customFrame, OLED_FRAME_BYTES);
        size_t savedName = prefs.putString(nameKey.c_str(), uploadDisplayName);
        if (saved == OLED_FRAME_BYTES &&
            (uploadDisplayName.length() == 0 || savedName > 0)) {
          if (!customFrames[slot])
            customFrames[slot] = allocOledFrameBuf();
          if (customFrames[slot]) {
            memcpy(customFrames[slot], customFrame, OLED_FRAME_BYTES);
            customFrameAvailable[slot] = true;
            customAnimationNames[slot] = uploadDisplayName;
            ok = true;
          }
        } else if (saved == OLED_FRAME_BYTES) {
          Serial.println(
              "[ANIM] Failed to save animation name to NVS; rolling back slot");
          prefs.remove(frameKey.c_str());
        }
        prefs.end();
      } else {
        Serial.println("[ANIM] Failed to open oledanim NVS namespace");
      }
    }
    animUnlock();
  }
  if (customFrame) {
    free(customFrame);
    customFrame = nullptr;
  }
  return ok;
}

void cancelCustomAnimationUpload() {
  uploadFailed = true;
  uploadBytes = 0;
  if (customFrame) {
    free(customFrame);
    customFrame = nullptr;
  }
}
