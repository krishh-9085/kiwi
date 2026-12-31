#include "face/screens/FaceScreens.h"
#include "hardware/audio/AudioEngine.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "config/AiConfig.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/screens/FaceScreens.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "integrations/WeatherService.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <math.h>
#include <qrcode.h>
#include <time.h>

#include "face/screens/FaceScreensCommon.h"

void drawReminderScreen() {
  if (!oledOK)
    return;
  DisplayLockGuard lock;
  if (!lock.locked())
    return;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  uint32_t now = millis();

  // Header bar: [REMINDER] badge + time
  display.fillRoundRect(2, 1, 58, 10, 2, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_BLACK);
  display.setCursor(7, 2);
  display.print("REMINDER");
  display.setTextColor(SSD1306_WHITE);

  uint8_t rh = 0, rm = 0;
  getRingingReminderTime(rh, rm);
  char tStr[12];
  uint8_t h12 = rh % 12;
  if (h12 == 0)
    h12 = 12;
  snprintf(tStr, sizeof(tStr), "%u:%02u %s", h12, rm, (rh >= 12) ? "PM" : "AM");
  int tW = (int)strlen(tStr) * 6;
  display.setCursor(SCREEN_WIDTH - tW - 3, 2);
  display.print(tStr);
  display.drawFastHLine(2, 12, SCREEN_WIDTH - 4, SSD1306_WHITE);

  // Left: Wiggling ringing bell icon at (20, 32)
  int wig = (int)lroundf(sinf((float)(now % 280UL) / 280.0f * 6.283185f) * 2.0f);
  int bx = 20 + wig;
  int by = 30;
  display.fillCircle(bx, by - 4, 6, SSD1306_WHITE);
  display.fillRect(bx - 6, by - 4, 12, 8, SSD1306_WHITE);
  display.fillRoundRect(bx - 8, by + 3, 16, 3, 1, SSD1306_WHITE);
  display.fillCircle(bx - wig / 2, by + 7, 2, SSD1306_WHITE);
  if (((now / 200UL) & 1) == 0) {
    display.drawLine(bx - 10, by - 6, bx - 12, by - 9, SSD1306_WHITE);
    display.drawLine(bx + 10, by - 6, bx + 12, by - 9, SSD1306_WHITE);
  }

  // Right: Reminder label (H41: cached fixed buffers, zero per-frame String alloc)
  static char s_remRawCache[96] = {0};
  static char s_remLine1[20] = {0};
  static char s_remLine2[20] = {0};
  static bool s_remShort = false;
  static uint32_t s_remLastCacheAt = 0;
  if (s_remLastCacheAt == 0 || (uint32_t)(now - s_remLastCacheAt) >= 500UL) {
    s_remLastCacheAt = now;
    String lbl = getRingingReminderLabel();
    lbl.trim();
    if (strcmp(lbl.c_str(), s_remRawCache) != 0) {
      strncpy(s_remRawCache, lbl.c_str(), sizeof(s_remRawCache) - 1);
      s_remRawCache[sizeof(s_remRawCache) - 1] = '\0';
      size_t n = strlen(s_remRawCache);
      s_remShort = (n <= 7);
      if (s_remShort) {
        strncpy(s_remLine1, s_remRawCache, sizeof(s_remLine1) - 1);
        s_remLine1[sizeof(s_remLine1) - 1] = '\0';
        s_remLine2[0] = '\0';
      } else {
        const int maxC = 13;
        if ((int)n <= maxC) {
          fitTextBuf(s_remRawCache, maxC * 6, s_remLine1, sizeof(s_remLine1));
          s_remLine2[0] = '\0';
        } else {
          int cut = maxC;
          for (int k = maxC; k >= 4; k--) {
            if (s_remRawCache[k] == ' ') {
              cut = k;
              break;
            }
          }
          while (cut > 0 && (((uint8_t)s_remRawCache[cut] & 0xC0) == 0x80)) {
            cut--;
          }
          char tmp1[24];
          size_t l1Len = (cut < (int)sizeof(tmp1) - 1) ? (size_t)cut : sizeof(tmp1) - 1;
          memcpy(tmp1, s_remRawCache, l1Len);
          tmp1[l1Len] = '\0';
          fitTextBuf(tmp1, maxC * 6, s_remLine1, sizeof(s_remLine1));
          const char *p2 = s_remRawCache + cut;
          while (*p2 == ' ')
            p2++;
          fitTextBuf(p2, maxC * 6, s_remLine2, sizeof(s_remLine2));
        }
      }
    }
  }
  if (s_remShort) {
    display.setTextSize(2);
    display.setCursor(40, 24);
    display.print(s_remLine1);
  } else if (s_remLine2[0]) {
    display.setTextSize(1);
    display.setCursor(40, 23);
    display.print(s_remLine1);
    display.setCursor(40, 34);
    display.print(s_remLine2);
  } else {
    display.setTextSize(1);
    display.setCursor(40, 28);
    display.print(s_remLine1);
  }

  // Blinking bottom dismiss strip
  display.drawFastHLine(2, 51, SCREEN_WIDTH - 4, SSD1306_WHITE);
  if (((now / 450UL) & 1) == 0) {
    display.setTextSize(1);
    printCenteredBuf("TAP SENSOR TO STOP", 54);
  }

  display.setTextWrap(true);
  presentDisplay();
}

void drawTimerRingingScreen() {
  if (!oledOK)
    return;
  DisplayLockGuard lock;
  if (!lock.locked())
    return;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  uint32_t now = millis();
  bool beat = ((now / 420UL) & 1) == 0;
  int wig = (int)lroundf(sinf((float)(now % 240UL) / 240.0f * 6.283185f) * 1.4f);

  // Subtle side pulse bars synced with alarm ring
  int waveH = beat ? 18 : 10;
  int waveY = 27 - waveH / 2;
  display.fillRoundRect(3, waveY, 2, waveH, 1, SSD1306_WHITE);
  display.fillRoundRect(123, waveY, 2, waveH, 1, SSD1306_WHITE);
  if (beat) {
    display.fillRoundRect(7, 22, 2, 10, 1, SSD1306_WHITE);
    display.fillRoundRect(119, 22, 2, 10, 1, SSD1306_WHITE);
  }

  // Top center: tiny wiggling bell icon + clean label
  static char s_timerLblFit[20] = "Timer";
  static uint32_t s_timerLblAt = 0;
  if (s_timerLblAt == 0 || (uint32_t)(now - s_timerLblAt) >= 500UL) {
    s_timerLblAt = now;
    String lbl = getRobotTimerLabel();
    lbl.trim();
    fitTextBuf(lbl.length() ? lbl.c_str() : "Timer", 84, s_timerLblFit,
               sizeof(s_timerLblFit));
  }
  const char *hdr = beat ? "TIME UP!" : s_timerLblFit;
  int16_t x1, y1;
  uint16_t tw, th;
  display.setTextSize(1);
  display.getTextBounds(hdr, 0, 0, &x1, &y1, &tw, &th);
  int hdrTotalW = 12 + (int)tw; // 9px bell + 3px gap + text
  int hdrX = (SCREEN_WIDTH - hdrTotalW) / 2;
  // Tiny bell icon
  int bx = hdrX + 4 + wig;
  display.fillCircle(bx, 6, 3, SSD1306_WHITE);
  display.fillRect(bx - 4, 7, 9, 2, SSD1306_WHITE);
  display.drawPixel(bx, 10, SSD1306_WHITE);
  display.drawPixel(bx, 2, SSD1306_WHITE);
  // Header text
  display.setCursor(hdrX + 12, 3);
  display.print(hdr);

  // Hero center: large crisp elapsed overtime (+M:SS / +MM:SS)
  uint32_t overSec = getRobotTimerRingingDurationMs() / 1000UL;
  uint32_t om = overSec / 60UL;
  uint32_t os = overSec % 60UL;
  char overStr[12];
  if (om >= 100) {
    snprintf(overStr, sizeof(overStr), "DONE!");
  } else if (om >= 10) {
    snprintf(overStr, sizeof(overStr), "%02lu:%02lu",
             (unsigned long)om, (unsigned long)os);
  } else {
    snprintf(overStr, sizeof(overStr), "+%lu:%02lu",
             (unsigned long)om, (unsigned long)os);
  }
  display.setTextSize(3);
  display.getTextBounds(overStr, 0, 0, &x1, &y1, &tw, &th);
  int ox = (SCREEN_WIDTH - (int)tw) / 2 - (int)x1;
  display.setCursor(ox, 17);
  display.print(overStr);

  // Thin centered hairline divider below time
  display.drawFastHLine(28, 45, 72, SSD1306_WHITE);

  // Bottom: clean subtle pulsing hint (no thick flashing box)
  display.setTextSize(1);
  if (beat) {
    display.setTextColor(SSD1306_WHITE);
    printCenteredBuf("tap to stop", 52);
  } else {
    display.setTextColor(SSD1306_WHITE);
    printCenteredBuf("- tap to stop -", 52);
  }

  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(true);
  presentDisplay();
}

// ---------------------------------------------------------------------------
// Banner (marquee)
// ---------------------------------------------------------------------------
void drawBannerScreen() {
  if (!oledOK || !bannerActive || bannerText.length() == 0)
    return;
  DisplayLockGuard lock;
  if (!lock.locked())
    return;

  // Time-based scrolling: constant speed no matter how long a frame took
  static float posF = 0.0f;
  static int lastInt = -100000;
  static uint32_t lastT = 0;
  uint32_t now = millis();
  if ((int)bannerScrollX != lastInt || lastT == 0 || (now - lastT) > 500) {
    posF = (float)bannerScrollX; // text was (re)started elsewhere
    lastT = now;
  }
  float dt = (float)(now - lastT) / 1000.0f;
  lastT = now;
  if (dt > 0.1f)
    dt = 0.1f;

  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);

  // Marquee scrolling text only (cache width across frames until text changes)
  display.setTextSize(2);
  display.setTextWrap(false);
  static String s_cachedBannerText;
  static uint16_t s_cachedBannerW = 0;
  if (bannerText != s_cachedBannerText) {
    int16_t x1, y1;
    uint16_t th;
    display.getTextBounds(bannerText, 0, 0, &x1, &y1, &s_cachedBannerW, &th);
    s_cachedBannerText = bannerText;
  }
  uint16_t tw = s_cachedBannerW;
  display.setCursor((int)lroundf(posF), 24);
  display.print(bannerText);
  display.setTextWrap(true);

  presentDisplay();

  // Advance scroll (~90 px/s)
  posF -= 90.0f * dt;
  if (posF < -(float)tw - 20.0f) {
    posF = (float)(SCREEN_WIDTH + 10);
    bannerLoops++;
    if (bannerLoops >= 4) {
      bannerActive = false;
      setEmotion(EMOTION_IDLE);
    }
  }
  bannerScrollX = (int)lroundf(posF);
  lastInt = (int)bannerScrollX;
}

// ---------------------------------------------------------------------------
// Error / status / boot screens
// ---------------------------------------------------------------------------
static void drawStatusHeader(const char *badge, bool inverted, int badgeX,
                             int badgeW, int textX) {
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(4, 2);
  display.print("KIWI OS");
  if (inverted) {
    display.fillRoundRect(badgeX, 0, badgeW, 10, 2, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
    display.setCursor(textX, 1);
    display.print(badge);
    display.setTextColor(SSD1306_WHITE);
  } else {
    display.drawRoundRect(badgeX, 0, badgeW, 10, 2, SSD1306_WHITE);
    display.setCursor(textX, 1);
    display.print(badge);
  }
  display.drawFastHLine(0, 12, 128, SSD1306_WHITE);
}

// ---------------------------------------------------------------------------
// Volume +/- compact bar overlay (face eyes stay live, auto-hides after 1.2s)
// ---------------------------------------------------------------------------
static volatile uint32_t s_volOverlayUntil = 0;
static volatile int s_volOverlayLevel = 0;
static volatile int s_volOverlayDelta = 0; // -1 decreasing, +1 increasing
static float s_volAnimLevel = -1.0f;

void triggerVolumeOverlay(int volPercent, int delta) {
  if (volPercent < 0)
    volPercent = 0;
  if (volPercent > 100)
    volPercent = 100;
  if (s_volAnimLevel < 0.0f) {
    s_volAnimLevel = (float)volPercent;
  }
  s_volOverlayLevel = volPercent;
  s_volOverlayDelta = delta;
  s_volOverlayUntil = millis() + 1200UL;
}

bool isVolumeOverlayActive() {
  uint32_t until = s_volOverlayUntil;
  if (until == 0)
    return false;
  if ((int32_t)(until - millis()) > 0)
    return true;
  s_volOverlayUntil = 0;
  return false;
}

void drawVolumeOverlay() {
  if (!oledOK)
    return;

  // Mute state is now shown on the face as a finger-on-the-lips pose;
  // only draw the bottom capsule pill while the volume overlay is active.
  const bool isMuted = audioIsMuted();
  if (!isVolumeOverlayActive()) {
    return;
  }

  // Caller (FaceRenderer) already holds the display lock and clears/presents the frame.
  const float target = isMuted ? 0.0f : (float)s_volOverlayLevel;
  if (s_volAnimLevel < 0.0f)
    s_volAnimLevel = target;
  // Smooth glide toward target level each frame
  s_volAnimLevel += (target - s_volAnimLevel) * 0.35f;
  if (fabsf(target - s_volAnimLevel) < 0.6f)
    s_volAnimLevel = target;

  const int vol = isMuted ? 0 : s_volOverlayLevel;
  const bool muted = (vol <= 0) || isMuted;

  // Minimal borderless floating volume HUD (compact, no outline, 3x5 micro digits)
  static const uint8_t kMicroDigits[10][5] = {
      {0b111, 0b101, 0b101, 0b101, 0b111}, // 0
      {0b010, 0b110, 0b010, 0b010, 0b111}, // 1
      {0b111, 0b001, 0b111, 0b100, 0b111}, // 2
      {0b111, 0b001, 0b111, 0b001, 0b111}, // 3
      {0b101, 0b101, 0b111, 0b001, 0b001}, // 4
      {0b111, 0b100, 0b111, 0b001, 0b111}, // 5
      {0b111, 0b100, 0b111, 0b101, 0b111}, // 6
      {0b111, 0b001, 0b010, 0b010, 0b010}, // 7
      {0b111, 0b101, 0b111, 0b101, 0b111}, // 8
      {0b111, 0b101, 0b111, 0b001, 0b111}, // 9
  };

  const int midY = 59; // y=57..61 (1px clean bottom margin)
  const int spkX = 33;
  const int barX = 42;
  const int barW = 36; // x=42..77
  const int numStartX = 81;

  // Tight borderless black halo so the tiny HUD pops cleanly over the mouth
  display.fillRoundRect(spkX - 3, midY - 4, 65, 9, 4, SSD1306_BLACK);

  // Micro speaker icon (x=33..39, 5px tall)
  display.fillRect(spkX, midY - 1, 2, 3, SSD1306_WHITE);
  display.drawFastVLine(spkX + 2, midY - 2, 5, SSD1306_WHITE);
  if (muted) {
    display.drawLine(spkX + 4, midY - 1, spkX + 6, midY + 1, SSD1306_WHITE);
    display.drawLine(spkX + 4, midY + 1, spkX + 6, midY - 1, SSD1306_WHITE);
  } else {
    display.drawFastVLine(spkX + 4, midY - 1, 3, SSD1306_WHITE);
    if (vol >= 50) {
      display.drawPixel(spkX + 6, midY - 1, SSD1306_WHITE);
      display.drawPixel(spkX + 6, midY + 1, SSD1306_WHITE);
    }
  }

  // Ultra-slim 1px dotted track + 3px rounded fill bar
  for (int x = barX; x < barX + barW; x += 2) {
    display.drawPixel(x, midY, SSD1306_WHITE);
  }
  int fillW = (int)lroundf((s_volAnimLevel / 100.0f) * (float)barW);
  if (fillW < 0)
    fillW = 0;
  if (fillW > barW)
    fillW = barW;
  if (fillW > 0) {
    display.fillRoundRect(barX, midY - 1, fillW, 3, 1, SSD1306_WHITE);
  }

  // Tiny 3x5 pixel number right beside the bar
  char numBuf[6];
  snprintf(numBuf, sizeof(numBuf), "%d", vol);
  int dx = numStartX;
  int dy = midY - 2; // y=57..61, exact center on midY=59
  for (const char *p = numBuf; *p; ++p) {
    if (*p >= '0' && *p <= '9') {
      const uint8_t *rows = kMicroDigits[*p - '0'];
      for (int r = 0; r < 5; r++) {
        uint8_t bits = rows[r];
        if (bits & 0b100) display.drawPixel(dx, dy + r, SSD1306_WHITE);
        if (bits & 0b010) display.drawPixel(dx + 1, dy + r, SSD1306_WHITE);
        if (bits & 0b001) display.drawPixel(dx + 2, dy + r, SSD1306_WHITE);
      }
      dx += 4; // 3px digit + 1px spacing
    }
  }
}

void drawMessage(const char *l1, const char *l2) {
  if (!oledOK)
    return;
  DisplayLockGuard lock;
  if (!lock.locked())
    return;
  bootInfoUntil = 0;
  display.clearDisplay();

  // Top Status Bar: KIWI OS . [STATUS]
  drawStatusHeader("STATUS", false, 84, 44, 89);

  // High-Tech Rounded Frame Card
  display.drawRoundRect(0, 15, 128, 48, 4, SSD1306_WHITE);
  display.setCursor(8, 25);
  display.print(fitText(String(l1 ? l1 : ""), 112));
  if (l2 && strlen(l2)) {
    display.setCursor(8, 41);
    display.print(fitText(String(l2), 112));
  }
  presentDisplay(true);
}

void showStatus(const char *l1, const char *l2, uint32_t ms) {
  bool locked = false;
  if (displayLock(150)) {
    locked = true;
    statusOverlayUntil = millis() + ms;
    drawMessage(l1, l2);
    displayUnlock();
  }
  // H42: never play error sound on lock failure; keep overlay non-blocking
  if (!locked)
    return;
  soundError();
  markDisplayDirty();
}

void showPowerHoldScreen(PowerUiMode mode, const char *subLine, uint32_t ms) {
  if (!oledOK)
    return;
  if (!displayLock(150))
    return;
  statusOverlayUntil = millis() + ms;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextSize(1);

  // Outer card frame + inverted top header bar
  display.drawRoundRect(2, 1, 124, 62, 4, SSD1306_WHITE);
  display.fillRoundRect(2, 1, 124, 14, 4, SSD1306_WHITE);
  display.fillRect(2, 9, 124, 6, SSD1306_WHITE); // square off bottom of header bar
  display.setTextColor(SSD1306_BLACK);
  printCentered("POWER OFF", 4);
  display.setTextColor(SSD1306_WHITE);

  if (mode == POWER_UI_SLEEP_READY) {
    printCentered("Keep holding", 26);
    printCentered("for Power Off", 42);
  } else if (mode == POWER_UI_POWER_OFF) {
    // Crisp drawn power icon (open circle + top vertical stem)
    const int cx = 64;
    const int cy = 30;
    display.drawCircle(cx, cy, 8, SSD1306_WHITE);
    display.drawCircle(cx, cy, 7, SSD1306_WHITE);
    display.fillRect(cx - 3, cy - 10, 7, 6, SSD1306_BLACK);
    display.fillRoundRect(cx - 1, cy - 10, 3, 9, 1, SSD1306_WHITE);
    if (subLine && subLine[0]) {
      printCentered(String(subLine), 47);
    }
  } else {
    printCentered("Cannot turn off", 26);
    printCentered("Try when idle", 42);
  }

  presentDisplay(true);
  displayUnlock();
  markDisplayDirty();
}

static String escapeWifiQrField(const String &in) {
  String out;
  out.reserve(in.length() + 4);
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '\\' || c == ';' || c == ',' || c == ':' || c == '"') {
      out += '\\';
    }
    out += c;
  }
  return out;
}

void showApQrScreen(uint32_t holdMs) {
  if (!oledOK || !apMode)
    return;
  DisplayLockGuard guard(100);
  if (!guard.locked())
    return;

  String ssid = apSSID.length() ? apSSID : String("Kiwi");
  String pass = String(AP_PASSWORD ? AP_PASSWORD : "");
  String payload = "WIFI:T:WPA;S:" + escapeWifiQrField(ssid) +
                   ";P:" + escapeWifiQrField(pass) + ";;";

  // QR Version 3 (29x29 modules) fits up to 53 bytes at ECC_LOW (34-char Kiwi Wi-Fi fits easily).
  // Use Version 4 (33x33) fallback only if a custom longer SSID/password ever exceeds 53 bytes.
  uint8_t qrVer = (payload.length() <= 53) ? 3 : 4;
  uint8_t qrcodeData[qrcode_getBufferSize(4)];
  QRCode qrcode;
  qrcode_initText(&qrcode, qrcodeData, qrVer, ECC_LOW, payload.c_str());

  display.clearDisplay();

  // Left half: crisp 64x64 WHITE quiet-zone square with BLACK QR modules for reliable phone scanning.
  const int boxSize = 64;
  const int scale = (qrcode.size * 2 <= boxSize - 4) ? 2 : 1;
  const int qrPx = qrcode.size * scale;
  const int ox = (boxSize - qrPx) / 2;
  const int oy = (boxSize - qrPx) / 2;
  display.fillRect(0, 0, boxSize, boxSize, SSD1306_WHITE);
  for (uint8_t y = 0; y < qrcode.size; y++) {
    for (uint8_t x = 0; x < qrcode.size; x++) {
      if (qrcode_getModule(&qrcode, x, y)) {
        display.fillRect(ox + x * scale, oy + y * scale, scale, scale,
                         SSD1306_BLACK);
      }
    }
  }

  // Right half: readable fallback credentials + hint.
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(67, 2);
  display.print("SCAN WIFI");
  display.drawFastHLine(67, 11, 59, SSD1306_WHITE);

  String shortSsid = ssid;
  if (shortSsid.length() > 9)
    shortSsid = shortSsid.substring(0, 9);
  display.setCursor(67, 15);
  display.print(shortSsid);

  display.setCursor(67, 25);
  display.print("PW:");
  if (pass.length() > 9) {
    display.setCursor(67, 34);
    display.print(pass.substring(0, 9));
    display.setCursor(67, 43);
    display.print(pass.substring(9));
  } else {
    display.setCursor(67, 34);
    display.print(pass);
  }

  display.setCursor(67, 54);
  display.print("3x tap:QR");

  bootInfoUntil = millis() + holdMs;
  presentDisplay(true);
  Serial.printf("[AP] QR shown (ver=%u size=%u len=%u hold=%lums)\n",
                (unsigned)qrVer, (unsigned)qrcode.size,
                (unsigned)payload.length(), (unsigned long)holdMs);
}

void showBootInfo(uint32_t holdMs) {
  if (!oledOK)
    return;
  if (WiFi.status() != WL_CONNECTED && apMode) {
    showApQrScreen(holdMs);
    return;
  }
  DisplayLockGuard lock;
  if (!lock.locked())
    return;
  display.clearDisplay();
  display.setTextSize(1);

  // Top Header Rail (y=0 to 11)
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(2, 2);
  display.print("KIWI");
  display.drawPixel(28, 5, SSD1306_WHITE);
  display.setCursor(33, 2);
  display.print(FIRMWARE_VER);

  // Inverted Status Pill Badge
  if (WiFi.status() == WL_CONNECTED) {
    display.fillRoundRect(78, 0, 50, 10, 2, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
    display.setCursor(83, 1);
    display.print("ONLINE");
  } else {
    display.fillRoundRect(72, 0, 56, 10, 2, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
    display.setCursor(76, 1);
    display.print("AP MODE");
  }
  display.setTextColor(SSD1306_WHITE);
  display.drawFastHLine(0, 12, 128, SSD1306_WHITE);

  // High-Tech Diagnostics Card (y=14 to 49)
  display.drawRoundRect(0, 14, 128, 36, 3, SSD1306_WHITE);

  if (WiFi.status() == WL_CONNECTED) {
    String s = WiFi.SSID();
    if (s.length() > 14)
      s = s.substring(0, 12) + "..";
    display.setCursor(6, 17);
    display.print("NET: " + s);

    display.setCursor(6, 27);
    display.print("IP:  " + WiFi.localIP().toString());

    display.setCursor(6, 37);
    String webHost = mdnsHostname + ".local";
    if (webHost.length() > 14)
      webHost = webHost.substring(0, 12) + "..";
    display.print("WEB: " + webHost);
  } else {
    display.setCursor(6, 17);
    String ap = apSSID;
    if (ap.length() > 14)
      ap = ap.substring(0, 12) + "..";
    display.print("AP:  " + ap);

    display.setCursor(6, 27);
    if (apMode) {
      display.print("PW:  " + String(AP_PASSWORD));
    } else {
      display.print("PW:  see portal");
    }

    display.setCursor(6, 37);
    display.print("IP:  192.168.4.1");
  }

  // Bottom Status Footer Rail (y=51 to 63)
  display.drawFastHLine(0, 51, 128, SSD1306_WHITE);
  display.setCursor(4, 54);
  String prov = llmProvider;
  prov.toUpperCase();
  if (prov.length() > 6)
    prov = prov.substring(0, 6);
  display.printf("AI:%s  VOL:%d%%", prov.c_str(), speakerVolume);

  // Heartbeat ready indicator dot
  display.fillCircle(123, 57, 2, SSD1306_WHITE);

  bootInfoUntil = millis() + holdMs;
  presentDisplay(true);
}
