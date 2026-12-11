#include "integrations/EmailService.h"
#include "ai/AiService.h"
#include "ai/AiTextTools.h"
#include "ai/AiTransport.h"
#include "behavior/CircadianEngine.h"
#include "commands/ActionExecutor.h"
#include "commands/ReminderService.h"
#include "config/AppConfig.h"
#include "config/RootCaBundle.h"
#include "core/Timing.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/SleepyWakeAnim.h"
#include "hardware/AudioEngine.h"
#include "power/PowerManager.h"
#include "web/WebPortal.h"
#include <HTTPClient.h>
#include <Stream.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <ctype.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

std::atomic<uint32_t> emailScreenUntil{0};

namespace {
static constexpr size_t kMaxEmailPayloadBytes = 12288;
static constexpr size_t kEmailTaskStackBytes = 10240;

static portMUX_TYPE s_emailMux = portMUX_INITIALIZER_UNLOCKED;
static std::atomic<bool> s_emailFetchRunning{false};
static std::atomic<bool> s_pendingNewMailAlert{false};
static std::atomic<bool> s_baselineReady{false};

static String s_lastSeenMailId = "";
static String s_cardFrom = "";
static String s_cardSubject = "";
static int s_lastUnreadCount = 0;
static uint32_t s_lastCheckedAt = 0;
static String s_lastEmailError = "";
static uint32_t s_lastPollAttemptAt = 0;
static std::vector<KiwiEmailItem> s_cachedLatestMails;
static uint32_t s_cachedLatestAt = 0;

class EmailBoundedStream final : public Stream {
public:
  EmailBoundedStream(String &out, size_t maxBytes)
      : out_(out), maxBytes_(maxBytes) {}
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t *buf, size_t size) override {
    if (!buf || size == 0)
      return 0;
    if (out_.length() + size > maxBytes_) {
      overflowed_ = true;
      setWriteError(1);
      return 0;
    }
    out_.concat((const char *)buf, (unsigned int)size);
    return size;
  }
  bool overflowed() const { return overflowed_; }

private:
  String &out_;
  size_t maxBytes_;
  bool overflowed_ = false;
};

static bool hasEmailFetchHeap() {
  if (psramFound() && ESP.getFreePsram() >= 65536) {
    return ESP.getFreeHeap() >= 24000;
  }
  return ESP.getFreeHeap() >= 28000;
}

static String urlEncodeParam(const String &s) {
  static const char kHex[] = "0123456789ABCDEF";
  String out;
  out.reserve(s.length() + 12);
  for (size_t i = 0; i < s.length(); i++) {
    unsigned char c = (unsigned char)s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char)c;
    } else {
      out += '%';
      out += kHex[(c >> 4) & 0x0F];
      out += kHex[c & 0x0F];
    }
  }
  return out;
}

// Neutralizes prompt-injection brackets and masks 4..8 digit codes near OTP keywords
static String sanitizeEmailText(const String &in, int maxChars) {
  String s = in;
  s.replace("[", "(");
  s.replace("]", ")");
  s.replace("\r", " ");
  s.replace("\n", " ");
  s.trim();

  String low = s;
  low.toLowerCase();
  bool hasSensitiveOtpWord =
      (low.indexOf("otp") >= 0 || low.indexOf("one-time") >= 0 ||
       low.indexOf("one time") >= 0 || low.indexOf("verification code") >= 0 ||
       low.indexOf("verify code") >= 0 || low.indexOf("passcode") >= 0 ||
       low.indexOf("auth code") >= 0 || low.indexOf("login code") >= 0 ||
       low.indexOf("cvv") >= 0 || low.indexOf("pin ") >= 0 ||
       low.indexOf(" pin") >= 0);

  if (hasSensitiveOtpWord) {
    size_t i = 0;
    while (i < s.length()) {
      if (isdigit((unsigned char)s[i])) {
        size_t j = i;
        while (j < s.length() && isdigit((unsigned char)s[j])) {
          j++;
        }
        size_t len = j - i;
        bool leftOk = (i == 0) || !isalnum((unsigned char)s[i - 1]);
        bool rightOk = (j >= s.length()) || !isalnum((unsigned char)s[j]);
        if (leftOk && rightOk && len >= 4 && len <= 8) {
          for (size_t k = i; k < j; k++) {
            s.setCharAt(k, '*');
          }
        }
        i = j;
      } else {
        i++;
      }
    }
  }

  return utf8Truncate(s, maxChars);
}

static void skipWs(const String &s, size_t &i) {
  while (i < s.length()) {
    char c = s[i];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      i++;
    } else {
      break;
    }
  }
}

static void appendUtf8Codepoint(String &out, uint32_t cp) {
  if (cp < 0x20) {
    out += ' ';
  } else if (cp < 0x80) {
    out += (char)cp;
  } else if (cp < 0x800) {
    out += (char)(0xC0 | (cp >> 6));
    out += (char)(0x80 | (cp & 0x3F));
  } else {
    out += (char)(0xE0 | (cp >> 12));
    out += (char)(0x80 | ((cp >> 6) & 0x3F));
    out += (char)(0x80 | (cp & 0x3F));
  }
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  return -1;
}

static bool parseJsonStringAt(const String &s, size_t &i, String &out) {
  if (i >= s.length() || s[i] != '"')
    return false;
  i++;
  out = "";
  while (i < s.length()) {
    char c = s[i++];
    if (c == '"')
      return true;
    if (c == '\\' && i < s.length()) {
      char esc = s[i++];
      if (esc == '"' || esc == '\\' || esc == '/') {
        out += esc;
      } else if (esc == 'n' || esc == 'r' || esc == 't') {
        out += ' ';
      } else if (esc == 'b' || esc == 'f') {
        out += ' ';
      } else if (esc == 'u' && i + 4 <= s.length()) {
        int h0 = hexVal(s[i]);
        int h1 = hexVal(s[i + 1]);
        int h2 = hexVal(s[i + 2]);
        int h3 = hexVal(s[i + 3]);
        if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
          uint32_t cp =
              ((uint32_t)h0 << 12) | ((uint32_t)h1 << 8) |
              ((uint32_t)h2 << 4) | (uint32_t)h3;
          appendUtf8Codepoint(out, cp);
          i += 4;
        }
      }
    } else {
      out += c;
    }
  }
  return false;
}

static bool skipJsonValue(const String &s, size_t &i) {
  skipWs(s, i);
  if (i >= s.length())
    return false;
  char c = s[i];
  if (c == '"') {
    String dummy;
    return parseJsonStringAt(s, i, dummy);
  }
  if (c == '{' || c == '[') {
    char openCh = c;
    char closeCh = (c == '{') ? '}' : ']';
    int depth = 0;
    bool inStr = false;
    bool esc = false;
    while (i < s.length()) {
      char ch = s[i++];
      if (inStr) {
        if (esc) {
          esc = false;
        } else if (ch == '\\') {
          esc = true;
        } else if (ch == '"') {
          inStr = false;
        }
      } else {
        if (ch == '"') {
          inStr = true;
        } else if (ch == openCh) {
          depth++;
        } else if (ch == closeCh) {
          depth--;
          if (depth == 0)
            return true;
        }
      }
    }
    return false;
  }
  while (i < s.length()) {
    char ch = s[i];
    if (ch == ',' || ch == '}' || ch == ']' || ch == ' ' || ch == '\t' ||
        ch == '\r' || ch == '\n') {
      return true;
    }
    i++;
  }
  return true;
}

static bool parseEmailBridgeResponse(const String &payload,
                                     std::vector<KiwiEmailItem> &outMails,
                                     int &outUnreadCount,
                                     String *outErr) {
  outMails.clear();
  outUnreadCount = 0;

  if (payload.indexOf("\"ok\":false") >= 0 ||
      payload.indexOf("\"ok\": false") >= 0) {
    String err = jsonTextField(payload, "error");
    if (outErr) {
      *outErr = err.length() ? err : String("bridge rejected request");
    }
    return false;
  }

  // Extract unreadCount (integer)
  int ucPos = payload.indexOf("\"unreadCount\"");
  if (ucPos >= 0) {
    int col = payload.indexOf(':', ucPos + 13);
    if (col > 0) {
      const char *p = payload.c_str() + col + 1;
      while (*p && isspace((unsigned char)*p))
        p++;
      if (isdigit((unsigned char)*p)) {
        outUnreadCount = atoi(p);
      }
    }
  }

  int arrKey = payload.indexOf("\"mails\"");
  if (arrKey < 0) {
    if (payload.indexOf("\"ok\":true") >= 0 ||
        payload.indexOf("\"ok\": true") >= 0) {
      return true;
    }
    if (outErr)
      *outErr = "invalid bridge JSON";
    return false;
  }

  int bracket = payload.indexOf('[', arrKey + 7);
  if (bracket < 0)
    return false;

  size_t i = (size_t)bracket + 1;
  skipWs(payload, i);
  while (i < payload.length() && payload[i] != ']') {
    if (payload[i] != '{')
      break;
    i++; // consume '{'
    KiwiEmailItem item;
    while (i < payload.length()) {
      skipWs(payload, i);
      if (i >= payload.length())
        break;
      if (payload[i] == '}') {
        i++;
        break;
      }
      if (payload[i] == ',') {
        i++;
        continue;
      }
      String key;
      if (!parseJsonStringAt(payload, i, key))
        break;
      skipWs(payload, i);
      if (i >= payload.length() || payload[i] != ':')
        break;
      i++;
      skipWs(payload, i);
      if (i >= payload.length())
        break;

      if (payload[i] == '"') {
        String val;
        if (!parseJsonStringAt(payload, i, val))
          break;
        if (key == "id") {
          item.id = val;
        } else if (key == "from") {
          item.from = sanitizeEmailText(val, 42);
        } else if (key == "subject") {
          item.subject = sanitizeEmailText(val, 80);
        } else if (key == "snippet") {
          item.snippet = sanitizeEmailText(val, 220);
        }
      } else if (key == "unread") {
        if (payload.substring(i, i + 4) == "true") {
          item.unread = true;
          i += 4;
        } else if (payload.substring(i, i + 5) == "false") {
          item.unread = false;
          i += 5;
        } else {
          skipJsonValue(payload, i);
        }
      } else {
        skipJsonValue(payload, i);
      }
    }

    if (item.subject.length() > 0 || item.from.length() > 0 ||
        item.snippet.length() > 0) {
      if (!item.from.length())
        item.from = "Unknown";
      if (!item.subject.length())
        item.subject = "(No Subject)";
      outMails.push_back(item);
      if (outMails.size() >= 5)
        break;
    }

    skipWs(payload, i);
    if (i < payload.length() && payload[i] == ',') {
      i++;
      skipWs(payload, i);
    }
  }

  return true;
}

static void emailPollTask(void *params) {
  (void)params;
  std::vector<KiwiEmailItem> mails;
  int unread = 0;
  String err;
  // Fetch latest 5 so background poll BOTH checks unread alerts AND warms cache for "2nd/3rd latest"
  bool ok = fetchEmails("latest", 5, mails, unread, &err);

  portENTER_CRITICAL(&s_emailMux);
  s_lastCheckedAt = millis();
  if (s_lastCheckedAt == 0)
    s_lastCheckedAt = 1;

  if (ok) {
    s_lastUnreadCount = unread;
    s_lastEmailError = "";

    const KiwiEmailItem *topUnread = nullptr;
    for (const auto &m : mails) {
      if (m.unread) {
        topUnread = &m;
        break;
      }
    }

    if (!topUnread) {
      s_baselineReady = true;
      s_lastSeenMailId = "";
    } else {
      String sig = topUnread->id.length()
                       ? topUnread->id
                       : (topUnread->from + "|" + topUnread->subject);
      if (!s_baselineReady.load()) {
        // Silent baseline on first poll so old unread mails don't trigger a false boot alert
        s_lastSeenMailId = sig;
        s_cardFrom = topUnread->from;
        s_cardSubject = topUnread->subject;
        s_baselineReady = true;
      } else if (sig != s_lastSeenMailId) {
        s_lastSeenMailId = sig;
        s_cardFrom = topUnread->from;
        s_cardSubject = topUnread->subject;
        s_pendingNewMailAlert = true;
      }
    }
  } else {
    s_lastEmailError = err;
  }
  portEXIT_CRITICAL(&s_emailMux);

  s_emailFetchRunning = false;
  vTaskDelete(NULL);
}
} // namespace

String sanitizeEmailBridgeUrl(const String &raw) {
  String s = raw;
  s.trim();
  if (s.length() == 0)
    return "";
  // Convenience: if user pasted bare Deployment ID ("AKfy..."), auto-build /exec URL
  if (s.indexOf("://") < 0 && s.indexOf('/') < 0 && s.length() >= 16) {
    bool validId = true;
    for (size_t i = 0; i < s.length(); i++) {
      unsigned char c = (unsigned char)s[i];
      if (!isalnum(c) && c != '-' && c != '_') {
        validId = false;
        break;
      }
    }
    if (validId) {
      return "https://script.google.com/macros/s/" + s + "/exec";
    }
  }
  if (!s.startsWith("https://")) {
    return "";
  }
  return s;
}

bool isEmailBridgeConfigured() {
  return emailBridgeUrl.startsWith("https://") && emailBridgeUrl.length() > 16;
}

bool isEmailFetchRunning() { return s_emailFetchRunning.load(); }

void resetEmailPollBaseline() {
  portENTER_CRITICAL(&s_emailMux);
  s_baselineReady = false;
  s_pendingNewMailAlert = false;
  s_lastSeenMailId = "";
  s_lastPollAttemptAt = 0;
  s_lastEmailError = "";
  s_cachedLatestMails.clear();
  s_cachedLatestAt = 0;
  portEXIT_CRITICAL(&s_emailMux);
}

bool getCachedLatestEmails(uint32_t maxAgeMs, int minCount,
                           std::vector<KiwiEmailItem> &outMails,
                           int &outUnreadCount) {
  outMails.clear();
  outUnreadCount = 0;
  portENTER_CRITICAL(&s_emailMux);
  uint32_t t = s_cachedLatestAt;
  bool fresh = (t != 0) && ((uint32_t)(millis() - t) <= maxAgeMs) &&
               ((int)s_cachedLatestMails.size() >= minCount);
  if (fresh) {
    outMails = s_cachedLatestMails;
    outUnreadCount = s_lastUnreadCount;
  }
  portEXIT_CRITICAL(&s_emailMux);
  return fresh;
}

void setEmailAlertCardPreview(const String &from, const String &subject) {
  portENTER_CRITICAL(&s_emailMux);
  s_cardFrom = from;
  s_cardSubject = subject;
  portEXIT_CRITICAL(&s_emailMux);
}

bool fetchEmails(const char *mode, int limit,
                 std::vector<KiwiEmailItem> &outMails, int &outUnreadCount,
                 String *outError) {
  outMails.clear();
  outUnreadCount = 0;
  if (outError)
    *outError = "";

  if (!isEmailBridgeConfigured()) {
    if (outError)
      *outError = "Gmail bridge URL not configured";
    return false;
  }
  if (WiFi.status() != WL_CONNECTED) {
    if (outError)
      *outError = "Wi-Fi offline";
    return false;
  }
  if (!hasEmailFetchHeap()) {
    if (outError)
      *outError = "low heap";
    return false;
  }

  String base = emailBridgeUrl;
  String tok = emailBridgeToken;
  String host = "script.google.com";
  String pathUnused;
  if (parseUrl(base, host, pathUnused) && !ensureDns(host.c_str())) {
    if (outError)
      *outError = "DNS lookup failed";
    return false;
  }

  int clampedLimit = constrain(limit, 1, 5);
  String fullUrl = base;
  fullUrl += (base.indexOf('?') >= 0) ? "&" : "?";
  fullUrl += "mode=";
  fullUrl += (mode && mode[0]) ? mode : "latest";
  fullUrl += "&n=";
  fullUrl += String(clampedLimit);
  if (tok.length() > 0) {
    fullUrl += "&token=";
    fullUrl += urlEncodeParam(tok);
  }

  WiFiClientSecure client;
  client.setCACert(kKiwiTrustedRootCas);
  client.setTimeout(9000);

  HTTPClient http;
  http.setReuse(false);
  http.setAcceptEncoding("identity");
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setRedirectLimit(5);
  http.setConnectTimeout(6000);
  http.setTimeout(9000);

  if (!http.begin(client, fullUrl)) {
    if (outError)
      *outError = "HTTPS begin failed";
    return false;
  }

  int code = http.GET();
  if (code != 200) {
    String err = (code < 0)
                     ? ("HTTP error " + HTTPClient::errorToString(code))
                     : ("HTTP " + String(code));
    http.end();
    client.stop();
    if (outError)
      *outError = err;
    Serial.printf("[EMAIL] GET failed: %s\n", err.c_str());
    return false;
  }

  int contentLen = http.getSize();
  if (contentLen > (int)kMaxEmailPayloadBytes) {
    http.end();
    client.stop();
    if (outError)
      *outError = "payload too large";
    return false;
  }

  String payload;
  payload.reserve(contentLen > 0
                      ? min(contentLen + 1, (int)kMaxEmailPayloadBytes + 1)
                      : 1024);
  EmailBoundedStream sink(payload, kMaxEmailPayloadBytes);
  int written = http.writeToStream(&sink);
  http.end();
  client.stop();

  if (written <= 0 || sink.overflowed() || payload.length() == 0) {
    if (outError)
      *outError = "empty or truncated response";
    return false;
  }

  String parseErr;
  if (!parseEmailBridgeResponse(payload, outMails, outUnreadCount, &parseErr)) {
    if (outError)
      *outError = parseErr;
    Serial.printf("[EMAIL] Parse failed: %s\n", parseErr.c_str());
    return false;
  }

  portENTER_CRITICAL(&s_emailMux);
  s_lastUnreadCount = outUnreadCount;
  s_lastCheckedAt = millis();
  if (s_lastCheckedAt == 0)
    s_lastCheckedAt = 1;
  s_lastEmailError = "";
  if (!mode || strcasecmp(mode, "latest") == 0) {
    s_cachedLatestMails = outMails;
    s_cachedLatestAt = s_lastCheckedAt;
  }
  if (!outMails.empty()) {
    s_cardFrom = outMails[0].from;
    s_cardSubject = outMails[0].subject;
  }
  portEXIT_CRITICAL(&s_emailMux);

  Serial.printf("[EMAIL] Fetched %u item(s), unread=%d\n",
                (unsigned)outMails.size(), outUnreadCount);
  return true;
}

bool checkEmailNowAsync() {
  if (!isEmailBridgeConfigured() || WiFi.status() != WL_CONNECTED ||
      otaInProgress) {
    return false;
  }
  if (s_emailFetchRunning.exchange(true)) {
    return false;
  }
  BaseType_t rc = xTaskCreate(emailPollTask, "email_poll", kEmailTaskStackBytes,
                              NULL, 1, NULL);
  if (rc != pdPASS) {
    s_emailFetchRunning = false;
    return false;
  }
  return true;
}

void getEmailAlertCardData(String &outFrom, String &outSubject, int &outUnread) {
  portENTER_CRITICAL(&s_emailMux);
  outFrom = s_cardFrom;
  outSubject = s_cardSubject;
  outUnread = s_lastUnreadCount;
  portEXIT_CRITICAL(&s_emailMux);
}

String getLastEmailSummaryText() {
  String from, subj;
  int unread = 0;
  getEmailAlertCardData(from, subj, unread);
  if (unread == 0 && !subj.length())
    return "";
  if (!from.length())
    return subj;
  return from + ": " + subj;
}

int getLastEmailUnreadCount() {
  portENTER_CRITICAL(&s_emailMux);
  int u = s_lastUnreadCount;
  portEXIT_CRITICAL(&s_emailMux);
  return u;
}

uint32_t getLastEmailCheckedAt() {
  portENTER_CRITICAL(&s_emailMux);
  uint32_t t = s_lastCheckedAt;
  portEXIT_CRITICAL(&s_emailMux);
  return t;
}

String getLastEmailError() {
  portENTER_CRITICAL(&s_emailMux);
  String e = s_lastEmailError;
  portEXIT_CRITICAL(&s_emailMux);
  return e;
}

void checkEmailNotifications() {
  if (!bootCompleted || otaInProgress)
    return;

  uint32_t now = millis();

  // 1. Auto-deliver queued new-mail alert ONLY when Kiwi is idle, awake, & quiet
  if (s_pendingNewMailAlert.load()) {
    bool canInterrupt =
        !busyProcessing && !startRecording && !kiwiIsOutputting() &&
        !isTonePlaying() && !ttsIsAsyncActive() && !manualSleep &&
        !inCircadianSleep && !sleepyWakeIsActive() &&
        !sleepyFallAsleepIsActive() && !isRobotTimerRinging() &&
        !isReminderRinging() && !showReminderScreen && !showClockScreen &&
        !showWeatherScreen && !bannerActive;
    if (canInterrupt) {
      s_pendingNewMailAlert = false;
      String from, subj;
      int unread = 0;
      getEmailAlertCardData(from, subj, unread);

      lastUserInteractionAt = now;
      powerNotifyActivity();
      showClockScreen = false;
      showWeatherScreen = false;
      showEmailScreen = true;
      emailScreenUntil.store(now + 7500UL);
      updateDisplayBrightnessMode();
      soundPetSparkle();

      if (emailReadAloud && WiFi.status() == WL_CONNECTED &&
          isTtsKeyConfigured()) {
        busyProcessing = true;
        lastProgressAt = now;
        robotStateDesc = "New Email!";
        String shortSubj = utf8Truncate(subj, 48);
        String msg =
            (replyLang == "en")
                ? ("New email from " + from + ": " + shortSubj)
                : (from + " ka naya mail aaya hai: " + shortSubj);
        setEmotion(EMOTION_EXCITED);
        speakText(msg, true);
        if (!cancelRequest && showEmailScreen) {
          emailScreenUntil.store(millis() + 3500UL);
        }
        cancelRequest = false;
        setEmotion(EMOTION_IDLE);
        robotStateDesc = "Ready";
        busyProcessing = false;
      }
      return;
    }
  }

  // 2. Schedule periodic background polling
  if (!emailAlertsEnabled || !isEmailBridgeConfigured() ||
      WiFi.status() != WL_CONNECTED) {
    return;
  }
  if (busyProcessing || startRecording || kiwiIsOutputting() ||
      ttsIsAsyncActive() || s_emailFetchRunning.load()) {
    return;
  }
  // Wait 18s after boot so boot chime & greeting finish cleanly first
  if (now < 18000UL)
    return;

  uint32_t intervalMs = (uint32_t)constrain(emailPollMinutes, 1, 30) * 60000UL;
  if (s_lastPollAttemptAt == 0 ||
      (uint32_t)(now - s_lastPollAttemptAt) >= intervalMs) {
    s_lastPollAttemptAt = now;
    checkEmailNowAsync();
  }
}
