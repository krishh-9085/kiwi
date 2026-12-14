#include "face/FaceScreens.h"
#include "behavior/CircadianEngine.h"
#include "behavior/InteractionManager.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "config/AiConfig.h"
#include "core/Timing.h"
#include "face/FaceDisplay.h"
#include "face/FaceExpressions.h"
#include "hardware/AudioEngine.h"
#include "hardware/TouchController.h"
#include "integrations/EmailService.h"
#include "integrations/WeatherService.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFi.h>
#include <math.h>
#include <time.h>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static inline float clamp01(float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static inline float smooth01(float t) {
  t = clamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

// Trims a string with ".." so it never runs off the 128px panel.
static String fitText(const String &in, int maxPx) {
  String s = in;
  if (s.length() * 6 <= (unsigned)maxPx)
    return s;
  int maxChars = maxPx / 6 - 2;
  if (maxChars < 1)
    maxChars = 1;
  return s.substring(0, maxChars) + "..";
}

static void printCentered(const String &s, int y, int shiftX = 0) {
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(s, 0, 0, &x1, &y1, &tw, &th);
  display.setCursor((SCREEN_WIDTH - (int)tw) / 2 + shiftX, y);
  display.print(s);
}

// ---------------------------------------------------------------------------
// Clock (sleek rounded capsule digits + date + ambient footer)
// ---------------------------------------------------------------------------
static void drawRoundedClockDigit(int x, int y, int w, int h, uint8_t d) {
  // Bit mask: 0=A(top), 1=B(tr), 2=C(br), 3=D(bot), 4=E(bl), 5=F(tl), 6=G(mid)
  static const uint8_t kSegMap[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66,
                                      0x6D, 0x7D, 0x07, 0x7F, 0x6F};
  if (d > 9)
    return;
  uint8_t m = kSegMap[d];
  const int t = (h >= 34) ? 4 : 3;
  const int halfH = h / 2;
  const int vTop = halfH - 3;
  const int vBot = h - halfH - 3;
  const int hLen = w - 4;
  if (m & 0x01)
    display.fillRoundRect(x + 2, y, hLen, t, 1, SSD1306_WHITE);
  if (m & 0x40)
    display.fillRoundRect(x + 2, y + halfH - t / 2, hLen, t, 1, SSD1306_WHITE);
  if (m & 0x08)
    display.fillRoundRect(x + 2, y + h - t, hLen, t, 1, SSD1306_WHITE);
  if (m & 0x20)
    display.fillRoundRect(x, y + 2, t, vTop, 1, SSD1306_WHITE);
  if (m & 0x10)
    display.fillRoundRect(x, y + halfH + 1, t, vBot, 1, SSD1306_WHITE);
  if (m & 0x02)
    display.fillRoundRect(x + w - t, y + 2, t, vTop, 1, SSD1306_WHITE);
  if (m & 0x04)
    display.fillRoundRect(x + w - t, y + halfH + 1, t, vBot, 1, SSD1306_WHITE);
}

void drawClockScreen() {
  if (!oledOK)
    return;
  // Non-blocking time read (getLocalTime(..) would stall the UI while unsynced)
  struct tm timeinfo;
  time_t nowT = time(nullptr);
  localtime_r(&nowT, &timeinfo);
  bool synced = timeinfo.tm_year > (2016 - 1900);

  if (!synced) {
    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    printCentered("Time not synced", 24);
    int dots = (millis() / 400) % 4;
    for (int i = 0; i < dots; i++)
      display.fillCircle(52 + i * 8, 40, 2, SSD1306_WHITE);
    presentDisplay();
    return;
  }

  // Check if current time falls in Night Schedule (skip screen-off during temp
  // wake so clock stays readable)
  bool isNightTime =
      isCircadianScheduleActiveNow() && !isCircadianTempWakeActive();

  // Apply night mode to clock screen (keep display ON when clock was requested)
  if (isNightTime) {
    setDisplayPower(true);
    if (nightMode == NIGHT_DIM) {
      setDisplayBrightness((uint8_t)nightBrightness);
    } else if (nightMode == NIGHT_SCREEN_OFF) {
      int clkNight = (nightBrightness > 0) ? nightBrightness : 10;
      setDisplayBrightness((uint8_t)clkNight);
    } else {
      setDisplayBrightness((uint8_t)displayBrightness);
    }
  } else {
    setDisplayPower(true);
    setDisplayBrightness((uint8_t)displayBrightness);
  }

  // Anti Burn-in pixel shifting: subtle +-1 px drift every minute
  int8_t shiftX = (timeinfo.tm_min % 3) - 1;       // -1, 0, +1 px
  int8_t shiftY = ((timeinfo.tm_min / 3) % 3) - 1; // -1, 0, +1 px

  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  int hour12 = timeinfo.tm_hour % 12;
  if (hour12 == 0)
    hour12 = 12;
  bool twoDigitHr = (hour12 >= 10);

  const int dw = 22;
  const int dh = 42;
  const int gap = 4;
  const int colonW = 10;
  int totalW = (twoDigitHr ? (dw * 2 + gap) : dw) + colonW + (dw * 2 + gap);
  int curX = (SCREEN_WIDTH - totalW) / 2 + shiftX;
  int topY = 3 + shiftY;

  if (twoDigitHr) {
    drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(hour12 / 10));
    curX += dw + gap;
  }
  drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(hour12 % 10));
  curX += dw;

  // Bold pulsing colon dots
  bool colonOn = (timeinfo.tm_sec & 1) == 0;
  if (colonOn) {
    display.fillRoundRect(curX + 3, topY + 12, 4, 4, 1, SSD1306_WHITE);
    display.fillRoundRect(curX + 3, topY + 26, 4, 4, 1, SSD1306_WHITE);
  }
  curX += colonW;

  drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(timeinfo.tm_min / 10));
  curX += dw + gap;
  drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(timeinfo.tm_min % 10));

  // Symmetric divider & centered footer strip (Date | Live Temp)
  display.drawFastHLine(10 + shiftX, 48 + shiftY, 108, SSD1306_WHITE);

  const char *days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  char dateStr[20];
  snprintf(dateStr, sizeof(dateStr), "%s %02d %s",
           days[timeinfo.tm_wday % 7], timeinfo.tm_mday,
           months[timeinfo.tm_mon % 12]);

  int dateW = (int)strlen(dateStr) * 6;
  const int sepW = 11;
  char tempStr[8] = "";
  int tempPx = 0;
  bool hasTemp = hasValidWeatherData();
  if (hasTemp) {
    snprintf(tempStr, sizeof(tempStr), "%d", (int)lroundf(weatherTemp));
    tempPx = (int)strlen(tempStr) * 6 + 10;
  }
  int footW = hasTemp ? (dateW + sepW + tempPx) : dateW;
  int footX = (SCREEN_WIDTH - footW) / 2 + shiftX;
  int footY = 53 + shiftY;
  display.setTextSize(1);
  display.setCursor(footX, footY);
  display.print(dateStr);

  if (hasTemp) {
    display.fillCircle(footX + dateW + 5, footY + 3, 1, SSD1306_WHITE);
    int tx = footX + dateW + sepW;
    display.setCursor(tx, footY);
    display.print(tempStr);
    int tDigitsW = (int)strlen(tempStr) * 6;
    display.drawCircle(tx + tDigitsW + 2, footY + 1, 1, SSD1306_WHITE);
    display.setCursor(tx + tDigitsW + 5, footY);
    display.print("C");
  }

  presentDisplay();
}

// ---------------------------------------------------------------------------
// Weather (animated 1-bit pixel icon + split telemetry layout)
// ---------------------------------------------------------------------------
static void drawCloudGlyph(int cx, int cy) {
  display.fillCircle(cx - 6, cy + 2, 4, SSD1306_WHITE);
  display.fillCircle(cx, cy - 2, 6, SSD1306_WHITE);
  display.fillCircle(cx + 7, cy + 1, 5, SSD1306_WHITE);
  display.fillRect(cx - 7, cy + 1, 16, 6, SSD1306_WHITE);
}

static void drawAnimatedWeatherIcon(int cx, int cy, int code, uint32_t now) {
  float t = (float)(now % 3600UL) / 3600.0f;

  // Clear / Mainly clear -> Breathing sun core + alternating long/short rotating rays
  if (code == 0 || code == 1) {
    int pulseR = ((now / 700UL) & 1) ? 5 : 4;
    display.fillCircle(cx, cy, pulseR, SSD1306_WHITE);
    display.drawCircle(cx, cy, 7, SSD1306_BLACK);
    float baseAng = t * 6.283185f;
    for (int i = 0; i < 8; i++) {
      float a = baseAng + (float)i * 0.785398f;
      float rOut = (i & 1) ? 10.0f : 12.0f;
      int x1 = cx + (int)lroundf(cosf(a) * 8.0f);
      int y1 = cy + (int)lroundf(sinf(a) * 8.0f);
      int x2 = cx + (int)lroundf(cosf(a) * rOut);
      int y2 = cy + (int)lroundf(sinf(a) * rOut);
      display.drawLine(x1, y1, x2, y2, SSD1306_WHITE);
    }
    return;
  }

  // Partly cloudy -> Sun peeking above drifting cloud
  if (code == 2) {
    int sx = cx - 5;
    int sy = cy - 6;
    display.fillCircle(sx, sy, 4, SSD1306_WHITE);
    float ang = t * 6.283185f;
    for (int i = 0; i < 6; i++) {
      float a = ang + (float)i * 1.0472f;
      display.drawLine(sx + (int)lroundf(cosf(a) * 6.0f),
                       sy + (int)lroundf(sinf(a) * 6.0f),
                       sx + (int)lroundf(cosf(a) * 8.5f),
                       sy + (int)lroundf(sinf(a) * 8.5f), SSD1306_WHITE);
    }
    int drift = (int)lroundf(sinf(t * 6.283185f) * 1.8f);
    display.fillCircle(cx + 2 + drift, cy + 1, 7, SSD1306_BLACK);
    drawCloudGlyph(cx + 2 + drift, cy + 3);
    return;
  }

  // Overcast -> Softly drifting cloud
  if (code == 3) {
    int drift = (int)lroundf(sinf(t * 6.283185f) * 2.2f);
    drawCloudGlyph(cx + drift, cy + 1);
    return;
  }

  // Fog / Mist -> Drifting layered horizontal lines
  if (code == 45 || code == 48) {
    for (int row = 0; row < 4; row++) {
      int dx = (int)lroundf(sinf(t * 6.283185f + row * 1.2f) * 2.8f);
      int ry = cy - 7 + row * 5;
      display.fillRoundRect(cx - 11 + dx, ry, 22, 2, 1, SSD1306_WHITE);
    }
    return;
  }

  // Drizzle / Rain / Showers -> Bobbing cloud + 4 staggered raindrops + splash
  if ((code >= 51 && code <= 65) || (code >= 80 && code <= 82)) {
    int bob = ((now / 450UL) & 1) ? 0 : -1;
    drawCloudGlyph(cx, cy - 4 + bob);
    for (int i = 0; i < 4; i++) {
      int phase = ((now / 55UL) + (uint32_t)i * 3UL) % 11UL;
      int rx = cx - 8 + i * 5 - (phase / 3);
      int ry = cy + 4 + phase;
      if (ry + 3 <= cy + 14) {
        display.drawLine(rx, ry, rx - 1, ry + 3, SSD1306_WHITE);
      } else if (phase == 10) {
        display.drawPixel(rx - 1, cy + 14, SSD1306_WHITE);
        display.drawPixel(rx + 1, cy + 14, SSD1306_WHITE);
      }
    }
    return;
  }

  // Snow -> Cloud + twinkling falling flakes
  if (code >= 71 && code <= 75) {
    drawCloudGlyph(cx, cy - 4);
    for (int i = 0; i < 4; i++) {
      int phase = ((now / 110UL) + (uint32_t)i * 3UL) % 11UL;
      int fx = cx - 8 + i * 5 + (((phase + i) & 1) ? 1 : -1);
      int fy = cy + 4 + phase;
      if (fy + 1 <= cy + 14) {
        display.drawPixel(fx, fy, SSD1306_WHITE);
        display.drawPixel(fx + 1, fy + 1, SSD1306_WHITE);
      }
    }
    return;
  }

  // Thunderstorm -> Shaking cloud + flashing lightning bolt
  if (code >= 95 && code <= 99) {
    uint32_t flashPhase = now % 1100UL;
    int shake = (flashPhase < 220UL && ((now / 45UL) & 1)) ? 1 : 0;
    drawCloudGlyph(cx + shake, cy - 5);
    if (flashPhase < 520UL || (flashPhase > 620UL && flashPhase < 780UL)) {
      display.drawLine(cx + 1, cy + 2, cx - 3, cy + 7, SSD1306_WHITE);
      display.drawLine(cx + 2, cy + 2, cx - 2, cy + 7, SSD1306_WHITE);
      display.drawFastHLine(cx - 3, cy + 7, 6, SSD1306_WHITE);
      display.drawLine(cx + 2, cy + 7, cx - 2, cy + 13, SSD1306_WHITE);
    }
    return;
  }

  // Fallback pleasant sun
  display.fillCircle(cx, cy, 5, SSD1306_WHITE);
  display.drawCircle(cx, cy, 8, SSD1306_WHITE);
}

void drawWeatherScreen() {
  if (!oledOK)
    return;
  display.clearDisplay();
  display.setTextWrap(false);
  display.setTextColor(SSD1306_WHITE);
  uint32_t now = millis();

  // If weather hasn't loaded yet
  if (!hasValidWeatherData()) {
    display.setTextSize(1);
    printCentered(fitText(weatherCity, 124), 8);
    display.drawFastHLine(14, 20, SCREEN_WIDTH - 28, SSD1306_WHITE);
    const char *statusMsg = "Fetching live weather...";
    if (WiFi.status() != WL_CONNECTED) {
      statusMsg = "Waiting for Wi-Fi...";
    } else if (!isWeatherFetchRunning() && hasWeatherFetchError()) {
      statusMsg = "Retrying weather...";
    }
    printCentered(statusMsg, 32);

    // Smooth eased ping-pong loading bar
    display.drawRoundRect(20, 48, 88, 8, 3, SSD1306_WHITE);
    float ph = (float)(now % 1600) / 1600.0f;
    float tri = (ph < 0.5f) ? ph * 2.0f : (1.0f - ph) * 2.0f;
    int bx = 22 + (int)lroundf(smooth01(tri) * 70.0f);
    display.fillRoundRect(bx, 50, 14, 4, 2, SSD1306_WHITE);
    presentDisplay();
    return;
  }

  // Header: Location pin + City left + Pulsing Live Dot + Time/LIVE right
  display.fillCircle(6, 4, 2, SSD1306_WHITE);
  display.drawPixel(6, 7, SSD1306_WHITE);
  display.drawPixel(6, 8, SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(11, 1);
  display.print(fitText(weatherCity, 76));

  bool pulseOn = ((now / 650UL) & 1) == 0;
  char badgeStr[8] = "LIVE";
  struct tm ti;
  if (timeSynced && getLocalTime(&ti, 0)) {
    snprintf(badgeStr, sizeof(badgeStr), "%02d:%02d", ti.tm_hour, ti.tm_min);
  }
  int16_t bx1, by1;
  uint16_t btw, bth;
  display.getTextBounds(badgeStr, 0, 0, &bx1, &by1, &btw, &bth);
  int badgeX = SCREEN_WIDTH - (int)btw - 3;
  int dotX = badgeX - 6;
  display.fillCircle(dotX, 4, 1, SSD1306_WHITE);
  if (pulseOn) {
    display.drawCircle(dotX, 4, 3, SSD1306_WHITE);
  }
  display.setCursor(badgeX, 1);
  display.print(badgeStr);

  // Left: Rounded Hero Weather Card (42x36) with animated icon
  bool stormFlash = (weatherCode >= 95 && weatherCode <= 99 && (now % 1100UL) < 160UL);
  display.drawRoundRect(2, 13, 42, 36, 5, SSD1306_WHITE);
  if (stormFlash) {
    display.drawRoundRect(3, 14, 40, 34, 4, SSD1306_WHITE);
  }
  drawAnimatedWeatherIcon(23, 31, weatherCode, now);

  // Right: Big Temperature + Degree Ring + 'C' (x = 48..126)
  char numStr[12];
  int roundedTemp = (int)lroundf(weatherTemp);
  snprintf(numStr, sizeof(numStr), "%d", roundedTemp);
  bool compactTemp = (strlen(numStr) >= 3);
  display.setTextSize(compactTemp ? 2 : 3);
  int16_t x1, y1;
  uint16_t tw, th;
  display.getTextBounds(numStr, 0, 0, &x1, &y1, &tw, &th);
  int totalW = (int)tw + 6 + 12; // number + ring + 'C'
  int sx = 48 + ((78 - totalW) > 0 ? (78 - totalW) / 2 : 0);
  int ty = compactTemp ? 18 : 14;
  display.setCursor(sx, ty);
  display.print(numStr);
  display.drawCircle(sx + (int)tw + 3, ty + 2, 2, SSD1306_WHITE);
  display.setTextSize(2);
  display.setCursor(sx + (int)tw + 7, compactTemp ? 18 : 20);
  display.print("C");

  // Condition text (ping-pong scroll if wider than 76px, else centered)
  display.setTextSize(1);
  display.getTextBounds(weatherDesc, 0, 0, &x1, &y1, &tw, &th);
  if ((int)tw <= 76) {
    int dx = 48 + (78 - (int)tw) / 2;
    display.setCursor(dx, 40);
    display.print(weatherDesc);
  } else {
    int overflow = (int)tw - 76;
    float ph = (float)(now % 3200UL) / 3200.0f;
    float tri = (ph < 0.5f) ? ph * 2.0f : (1.0f - ph) * 2.0f;
    int offset = (int)lroundf(smooth01(tri) * (float)overflow);
    display.setCursor(48 - offset, 40);
    display.print(weatherDesc);
    // Cleanly mask left side over hero card so scrolling text never bleeds into icon
    display.fillRect(44, 39, 4, 10, SSD1306_BLACK);
    display.drawRoundRect(2, 13, 42, 36, 5, SSD1306_WHITE);
  }

  // Bottom Telemetry Pills (Humidity + Mini Bar | Animated Wind + Speed)
  // Left Pill: Humidity (x=2..61, y=51..62)
  display.drawRoundRect(2, 51, 60, 12, 3, SSD1306_WHITE);
  // Tiny water droplet icon at (7, 54..59)
  display.drawPixel(7, 53, SSD1306_WHITE);
  display.drawFastHLine(6, 55, 3, SSD1306_WHITE);
  display.drawFastHLine(5, 56, 5, SSD1306_WHITE);
  display.drawFastHLine(5, 57, 5, SSD1306_WHITE);
  display.drawFastHLine(6, 58, 3, SSD1306_WHITE);
  char humStr[8];
  snprintf(humStr, sizeof(humStr), "%d%%", constrain(weatherHumidity, 0, 100));
  display.setCursor(13, 53);
  display.print(humStr);
  // Mini dynamic humidity bar (x=37..57, y=55..58)
  display.drawRect(37, 55, 21, 4, SSD1306_WHITE);
  int humFill = (constrain(weatherHumidity, 0, 100) * 19) / 100;
  if (humFill > 0) {
    display.fillRect(38, 56, humFill, 2, SSD1306_WHITE);
  }

  // Right Pill: Wind (x=65..125, y=51..62)
  display.drawRoundRect(65, 51, 61, 12, 3, SSD1306_WHITE);
  int wShift = (int)((now / 180UL) % 3UL);
  display.drawFastHLine(69 + wShift, 54, 6, SSD1306_WHITE);
  display.drawFastHLine(68 + ((wShift + 1) % 3), 57, 7, SSD1306_WHITE);
  display.drawFastHLine(70 + ((wShift + 2) % 3), 59, 5, SSD1306_WHITE);
  char windStr[12];
  snprintf(windStr, sizeof(windStr), "%.0fkm/h", weatherWind);
  display.setCursor(81, 53);
  display.print(fitText(String(windStr), 42));

  presentDisplay();
}

// ---------------------------------------------------------------------------
// Reminder Card (animated ringing bell + wrapped label + tap dismiss footer)
// ---------------------------------------------------------------------------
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
