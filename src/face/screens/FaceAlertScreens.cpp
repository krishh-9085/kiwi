#include "face/screens/FaceScreens.h"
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
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "integrations/EmailService.h"
#include "integrations/WeatherService.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <math.h>
#include <time.h>

#include "face/screens/FaceScreensCommon.h"

void drawReminderScreen() {
  if (!oledOK)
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

  // Right: Reminder label (up to 2 clean wrapped lines inside x=40..124)
  String lbl = getRingingReminderLabel();
  lbl.trim();
  if (lbl.length() <= 7) {
    display.setTextSize(2);
    display.setCursor(40, 24);
    display.print(lbl);
  } else {
    display.setTextSize(1);
    const int maxCharsPerLine = 13;
    String line1 = lbl;
    String line2 = "";
    if ((int)lbl.length() > maxCharsPerLine) {
      int sp = lbl.lastIndexOf(' ', maxCharsPerLine);
      int cut = (sp >= 4) ? sp : maxCharsPerLine;
      line1 = lbl.substring(0, cut);
      line1.trim();
      line2 = lbl.substring(cut);
      line2.trim();
      if ((int)line2.length() > maxCharsPerLine) {
        line2 = line2.substring(0, maxCharsPerLine - 2) + "..";
      }
    }
    if (line2.length() > 0) {
      display.setCursor(40, 23);
      display.print(line1);
      display.setCursor(40, 34);
      display.print(line2);
    } else {
      display.setCursor(40, 28);
      display.print(line1);
    }
  }

  // Blinking bottom dismiss strip
  display.drawFastHLine(2, 51, SCREEN_WIDTH - 4, SSD1306_WHITE);
  if (((now / 450UL) & 1) == 0) {
    display.setTextSize(1);
    printCentered("TAP SENSOR TO STOP", 54);
  }

  display.setTextWrap(true);
  presentDisplay();
}

void drawTimerRingingScreen() {
  if (!oledOK)
    return;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  uint32_t now = millis();
  bool beat = ((now / 420UL) & 1) == 0;

  // Header: [TIMER] pill left + pulsing [TIME UP!] pill right
  display.fillRoundRect(2, 1, 42, 10, 2, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_BLACK);
  display.setCursor(8, 2);
  display.print("TIMER");

  if (beat) {
    display.fillRoundRect(74, 1, 52, 10, 2, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
  } else {
    display.drawRoundRect(74, 1, 52, 10, 2, SSD1306_WHITE);
    display.setTextColor(SSD1306_WHITE);
  }
  display.setCursor(77, 2);
  display.print("TIME UP!");
  display.setTextColor(SSD1306_WHITE);

  // Left: Hero Alarm Card (x=2..44, y=13..49) with ringing alarm clock & sound waves
  display.drawRoundRect(2, 13, 42, 36, 5, SSD1306_WHITE);
  if (beat) {
    display.drawRoundRect(3, 14, 40, 34, 4, SSD1306_WHITE);
  }
  int wig = (int)lroundf(sinf((float)(now % 240UL) / 240.0f * 6.283185f) * 1.8f);
  int cx = 23 + wig;
  int cy = 32;
  // Two top alarm bells + hammer
  display.fillCircle(cx - 7, cy - 9, 3, SSD1306_WHITE);
  display.fillCircle(cx + 7, cy - 9, 3, SSD1306_WHITE);
  display.drawFastVLine(cx, cy - 12, 3, SSD1306_WHITE);
  // Clock body + wiggling hands
  display.drawCircle(cx, cy, 9, SSD1306_WHITE);
  display.drawFastVLine(cx, cy - 5, 5, SSD1306_WHITE);
  display.drawFastHLine(cx, cy, 5, SSD1306_WHITE);
  // Radiating ring waves on left & right
  if (((now / 180UL) & 1) == 0) {
    display.drawFastVLine(cx - 12, cy - 3, 6, SSD1306_WHITE);
    display.drawFastVLine(cx + 12, cy - 3, 6, SSD1306_WHITE);
  } else {
    display.drawFastVLine(cx - 14, cy - 5, 10, SSD1306_WHITE);
    display.drawFastVLine(cx + 14, cy - 5, 10, SSD1306_WHITE);
  }

  // Right: Big elapsed overtime (+MM:SS) + Timer Label (x=48..126)
  uint32_t overSec = getRobotTimerRingingDurationMs() / 1000UL;
  uint32_t om = overSec / 60UL;
  uint32_t os = overSec % 60UL;
  char overStr[12];
  if (om >= 100) {
    snprintf(overStr, sizeof(overStr), "DONE!");
  } else {
    snprintf(overStr, sizeof(overStr), "+%02lu:%02lu",
             (unsigned long)om, (unsigned long)os);
  }
  display.setTextSize(2);
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(overStr, 0, 0, &x1, &y1, &tw, &th);
  int ox = 48 + ((78 - (int)tw) > 0 ? (78 - (int)tw) / 2 : 0);
  display.setCursor(ox, 17);
  display.print(overStr);

  // Label centered below overtime
  String lbl = getRobotTimerLabel();
  lbl.trim();
  if (!lbl.length())
    lbl = "Timer";
  display.setTextSize(1);
  String fitLbl = fitText(lbl, 76);
  display.getTextBounds(fitLbl, 0, 0, &x1, &y1, &tw, &th);
  int lx = 48 + ((78 - (int)tw) > 0 ? (78 - (int)tw) / 2 : 0);
  display.setCursor(lx, 38);
  display.print(fitLbl);

  // Bottom: Pulsing interactive dismiss pill (y=51..63)
  if (beat) {
    display.fillRoundRect(8, 51, 112, 12, 3, SSD1306_WHITE);
    display.setTextColor(SSD1306_BLACK);
  } else {
    display.drawRoundRect(8, 51, 112, 12, 3, SSD1306_WHITE);
    display.setTextColor(SSD1306_WHITE);
  }
  display.setTextSize(1);
  printCentered("TAP TOP TO STOP", 53);
  display.setTextColor(SSD1306_WHITE);
  display.setTextWrap(true);
  presentDisplay();
}

// ---------------------------------------------------------------------------
// Gmail Alert Card (animated envelope + unread count + sender/subject)
// ---------------------------------------------------------------------------
void drawEmailScreen() {
  if (!oledOK)
    return;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  uint32_t now = millis();

  // Header bar: [GMAIL] badge + unread count
  display.fillRoundRect(2, 1, 44, 10, 2, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_BLACK);
  display.setCursor(9, 2);
  display.print("GMAIL");
  display.setTextColor(SSD1306_WHITE);

  String from, subj;
  int unread = 0;
  getEmailAlertCardData(from, subj, unread);
  char uStr[18];
  if (unread > 0) {
    snprintf(uStr, sizeof(uStr), "%d UNREAD", unread > 99 ? 99 : unread);
  } else {
    snprintf(uStr, sizeof(uStr), "INBOX");
  }
  int uW = (int)strlen(uStr) * 6;
  display.setCursor(SCREEN_WIDTH - uW - 3, 2);
  display.print(uStr);
  display.drawFastHLine(2, 12, SCREEN_WIDTH - 4, SSD1306_WHITE);

  // Left: Gently bobbing envelope icon centered around (18, 31)
  int bob = (int)lroundf(sinf((float)(now % 1400UL) / 1400.0f * 6.283185f) * 1.5f);
  int ex = 6;
  int ey = 22 + bob;
  display.drawRoundRect(ex, ey, 24, 17, 2, SSD1306_WHITE);
  display.drawLine(ex + 1, ey + 1, ex + 12, ey + 10, SSD1306_WHITE);
  display.drawLine(ex + 22, ey + 1, ex + 12, ey + 10, SSD1306_WHITE);
  if (unread > 0 && ((now / 450UL) & 1) == 0) {
    display.fillCircle(ex + 22, ey + 2, 3, SSD1306_WHITE);
  }

  // Right column (x=36..125): Sender (bold/compact) + Subject
  if (!from.length())
    from = "New Email";
  if (!subj.length())
    subj = "(No Subject)";
  display.setTextSize(1);
  display.setCursor(36, 18);
  display.print(fitText(from, 88));

  const int maxChars = 14;
  String l1 = subj;
  String l2 = "";
  if ((int)subj.length() > maxChars) {
    int sp = subj.lastIndexOf(' ', maxChars);
    int cut = (sp >= 4) ? sp : maxChars;
    l1 = subj.substring(0, cut);
    l1.trim();
    l2 = subj.substring(cut);
    l2.trim();
    if ((int)l2.length() > maxChars) {
      l2 = l2.substring(0, maxChars - 2) + "..";
    }
  }
  display.setCursor(36, 29);
  display.print(fitText(l1, 88));
  if (l2.length() > 0) {
    display.setCursor(36, 39);
    display.print(fitText(l2, 88));
  }

  display.drawFastHLine(2, 51, SCREEN_WIDTH - 4, SSD1306_WHITE);
  display.setTextSize(1);
  printCentered("TAP SENSOR TO CLOSE", 54);
  display.setTextWrap(true);
  presentDisplay();
}

// ---------------------------------------------------------------------------
// Banner (marquee)
// ---------------------------------------------------------------------------
void drawBannerScreen() {
  if (!oledOK || !bannerActive || bannerText.length() == 0)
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

void drawMessage(const char *l1, const char *l2) {
  if (!oledOK)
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
  if (displayLock(150)) {
    statusOverlayUntil = millis() + ms;
    drawMessage(l1, l2);
    displayUnlock();
  }
  soundError();
  uint32_t t0 = millis();
  uint32_t lastTick = 0;
  while (millis() - t0 < ms) {
    if (cancelRequest)
      break;
    uint32_t now = millis();
    if (now - lastTick >= 5) {
      lastTick = now;
      updateTonePlayer();
      serviceUi();
    }
    yield();
  }
  statusOverlayUntil = 0;
  markDisplayDirty();
}

void showBootInfo(uint32_t holdMs) {
  if (!oledOK)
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
    display.print("PW:  " + String(AP_PASSWORD));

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

  presentDisplay(true);
  bootInfoUntil = millis() + holdMs;
}
