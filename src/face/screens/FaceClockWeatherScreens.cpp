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

  // Check if current time falls in Night Schedule or late-night hours (22:00..05:59)
  bool isNightTime =
      (isCircadianScheduleActiveNow() && !isCircadianTempWakeActive()) ||
      (timeinfo.tm_hour >= 22 || timeinfo.tm_hour < 6);

  // Apply night dim to clock screen (keep display ON when clock was requested)
  if (isNightTime) {
    setDisplayPower(true);
    int clkNight = (nightBrightness > 0) ? min((int)nightBrightness, 20) : 10;
    setDisplayBrightness((uint8_t)clkNight);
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

  // Ambient peeking eyes behind the big clock digits (blinks & drifts subtly)
  {
    uint32_t clkNow = millis();
    bool peekBlink = ((clkNow % 5200UL) < 130UL);
    int peekDrift = (int)lroundf(sinf((float)(clkNow % 12000UL) * 0.00105f) * 5.0f);
    int eyeH = peekBlink ? 2 : 11;
    int eyeY = (peekBlink ? 12 : 7) + shiftY;
    int exL = 44 + peekDrift + shiftX;
    int exR = 70 + peekDrift + shiftX;
    display.fillRoundRect(exL, eyeY, 14, eyeH, peekBlink ? 1 : 4, SSD1306_WHITE);
    display.fillRoundRect(exR, eyeY, 14, eyeH, peekBlink ? 1 : 4, SSD1306_WHITE);
    if (!peekBlink) {
      int px = (peekDrift > 1) ? 2 : ((peekDrift < -1) ? -2 : 0);
      display.fillCircle(exL + 7 + px, eyeY + 6, 2, SSD1306_BLACK);
      display.fillCircle(exR + 7 + px, eyeY + 6, 2, SSD1306_BLACK);
    }
  }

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
    display.fillRect(curX - 1, topY - 1, dw + 2, dh + 2, SSD1306_BLACK);
    drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(hour12 / 10));
    curX += dw + gap;
  }
  display.fillRect(curX - 1, topY - 1, dw + 2, dh + 2, SSD1306_BLACK);
  drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(hour12 % 10));
  curX += dw;

  // Bold pulsing colon dots
  bool colonOn = (timeinfo.tm_sec & 1) == 0;
  if (colonOn) {
    display.fillRoundRect(curX + 3, topY + 12, 4, 4, 1, SSD1306_WHITE);
    display.fillRoundRect(curX + 3, topY + 26, 4, 4, 1, SSD1306_WHITE);
  }
  curX += colonW;

  display.fillRect(curX - 1, topY - 1, dw + 2, dh + 2, SSD1306_BLACK);
  drawRoundedClockDigit(curX, topY, dw, dh, (uint8_t)(timeinfo.tm_min / 10));
  curX += dw + gap;
  display.fillRect(curX - 1, topY - 1, dw + 2, dh + 2, SSD1306_BLACK);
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
