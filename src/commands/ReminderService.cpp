#include "commands/ReminderService.h"
#include "ai/AiService.h"
#include "behavior/CircadianEngine.h"
#include "commands/ActionExecutor.h"
#include "config/AppConfig.h"
#include "core/Timing.h"
#include "face/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/WakeWordEngine.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/WebPortal.h"
#include <Preferences.h>
#include <WiFi.h>
#include <time.h>

std::atomic<bool> showReminderScreen{false};

struct __attribute__((packed)) KiwiReminderSlot {
  uint8_t active;
  uint8_t hasWallClock;
  uint8_t hour;
  uint8_t minute;
  uint32_t repeatSec;   // 0 = one-shot, >0 = repeating interval in seconds
  int64_t dueEpoch;     // Unix UTC timestamp when NTP synced, else 0
  uint32_t fallbackMs;  // millis() fallback while unsynced / boot re-anchor
  char label[44];
};

static constexpr uint8_t kRemBlobVer = 2;
static constexpr size_t kRemNvsBytes = 1 + sizeof(KiwiReminderSlot) * MAX_REMINDERS;

static KiwiReminderSlot s_reminders[MAX_REMINDERS];
static bool s_remindersLoaded = false;

static bool s_remRinging = false;
static uint32_t s_remRingStartAt = 0;
static uint32_t s_remLastAlertAt = 0;
static int s_remAlertCount = 0;
static String s_remRingLabel = "Reminder";
static uint8_t s_remRingHour = 0;
static uint8_t s_remRingMin = 0;

static String sanitizeReminderLabel(const String &raw) {
  String out;
  out.reserve(43);
  for (size_t i = 0; i < raw.length() && out.length() < 42; i++) {
    uint8_t c = (uint8_t)raw[i];
    if (c >= 32 && c < 127) {
      out += (char)c;
    } else if (c >= 128) {
      out += (char)c;
    }
  }
  out.trim();
  if (out.length() == 0) {
    out = "Reminder";
  }
  return out;
}

static void saveRemindersToNvs() {
  Preferences p;
  if (!p.begin("kiwi_rem", false))
    return;
  uint8_t blob[kRemNvsBytes];
  blob[0] = kRemBlobVer;
  memcpy(blob + 1, s_reminders, sizeof(s_reminders));
  p.putBytes("slots", blob, sizeof(blob));
  p.end();
}

static void refreshWallTimeFields(KiwiReminderSlot &slot, time_t targetT) {
  struct tm tmTarget;
  localtime_r(&targetT, &tmTarget);
  slot.hour = (uint8_t)tmTarget.tm_hour;
  slot.minute = (uint8_t)tmTarget.tm_min;
}

void initReminders() {
  memset(s_reminders, 0, sizeof(s_reminders));
  Preferences p;
  if (p.begin("kiwi_rem", true)) {
    uint8_t blob[kRemNvsBytes];
    if (p.getBytesLength("slots") == sizeof(blob)) {
      p.getBytes("slots", blob, sizeof(blob));
      if (blob[0] == kRemBlobVer) {
        memcpy(s_reminders, blob + 1, sizeof(s_reminders));
      }
    }
    p.end();
  }

  uint32_t nowMs = millis();
  time_t nowT = time(nullptr);
  bool synced = (nowT > 1500000000LL);
  bool changed = false;

  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    s_reminders[i].label[sizeof(s_reminders[i].label) - 1] = '\0';

    if (s_reminders[i].repeatSec > 0) {
      // Recurring reminder (e.g. "har 10 min me paani peena"): ALWAYS survive reboots!
      if (s_reminders[i].dueEpoch <= 0) {
        s_reminders[i].fallbackMs = nowMs + s_reminders[i].repeatSec * 1000UL;
      } else if (synced && s_reminders[i].dueEpoch <= (int64_t)nowT) {
        // Missed while powered off -> advance cleanly to next future interval
        int64_t step = (int64_t)s_reminders[i].repeatSec;
        int64_t behind = (int64_t)nowT - s_reminders[i].dueEpoch;
        int64_t skips = (behind / step) + 1;
        s_reminders[i].dueEpoch += skips * step;
        refreshWallTimeFields(s_reminders[i], (time_t)s_reminders[i].dueEpoch);
        changed = true;
      } else if (!synced) {
        // Wi-Fi/NTP not synced yet at boot: keep fallback countdown armed
        s_reminders[i].fallbackMs = nowMs + s_reminders[i].repeatSec * 1000UL;
      }
    } else {
      // One-shot reminder
      if (s_reminders[i].dueEpoch <= 0) {
        s_reminders[i].active = 0;
        changed = true;
      } else if (synced && s_reminders[i].dueEpoch < (int64_t)nowT - 3600LL) {
        s_reminders[i].active = 0;
        changed = true;
      }
    }
  }
  if (changed) {
    saveRemindersToNvs();
  }
  s_remindersLoaded = true;
  Serial.printf("[REMINDER] Initialized (%d active)\n", getActiveReminderCount());
}

static int allocReminderSlot(const String &label, uint32_t repeatSec) {
  // If setting a recurring reminder with same label, replace existing one cleanly
  if (repeatSec > 0) {
    String clean = sanitizeReminderLabel(label);
    clean.toLowerCase();
    for (int i = 0; i < MAX_REMINDERS; i++) {
      if (!s_reminders[i].active || s_reminders[i].repeatSec == 0)
        continue;
      String cur(s_reminders[i].label);
      cur.toLowerCase();
      if (cur == clean) {
        return i;
      }
    }
  }
  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      return i;
  }
  int best = 0;
  for (int i = 1; i < MAX_REMINDERS; i++) {
    if (s_reminders[i].dueEpoch < s_reminders[best].dueEpoch) {
      best = i;
    }
  }
  return best;
}

bool addReminderInSeconds(uint32_t delaySec, const String &label,
                          uint32_t repeatSec, uint8_t *outHour,
                          uint8_t *outMin) {
  if (!s_remindersLoaded)
    initReminders();
  if (delaySec == 0)
    delaySec = 60;
  if (delaySec > 86400UL * 7UL)
    delaySec = 86400UL * 7UL;
  if (repeatSec > 0 && repeatSec < 30)
    repeatSec = 30;

  int idx = allocReminderSlot(label, repeatSec);
  memset(&s_reminders[idx], 0, sizeof(KiwiReminderSlot));
  s_reminders[idx].active = 1;
  s_reminders[idx].hasWallClock = 0;
  s_reminders[idx].repeatSec = repeatSec;

  time_t nowT = time(nullptr);
  if (nowT > 1500000000LL) {
    time_t targetT = nowT + (time_t)delaySec;
    s_reminders[idx].dueEpoch = (int64_t)targetT;
    refreshWallTimeFields(s_reminders[idx], targetT);
  } else {
    s_reminders[idx].dueEpoch = 0;
  }
  s_reminders[idx].fallbackMs = millis() + delaySec * 1000UL;

  String clean = sanitizeReminderLabel(label);
  strlcpy(s_reminders[idx].label, clean.c_str(), sizeof(s_reminders[idx].label));

  if (outHour)
    *outHour = s_reminders[idx].hour;
  if (outMin)
    *outMin = s_reminders[idx].minute;

  saveRemindersToNvs();
  soundPetSparkle();
  Serial.printf("[REMINDER] Scheduled +%us (repeat=%us, %02u:%02u): '%s'\n",
                (unsigned)delaySec, (unsigned)repeatSec, s_reminders[idx].hour,
                s_reminders[idx].minute, s_reminders[idx].label);
  return true;
}

bool addReminderAtClockTime(uint8_t hh, uint8_t mm, const String &label,
                            int dayOffsetHint, uint32_t repeatSec) {
  if (!s_remindersLoaded)
    initReminders();
  if (hh > 23 || mm > 59)
    return false;

  time_t nowT = time(nullptr);
  if (nowT <= 1500000000LL && WiFi.status() == WL_CONNECTED) {
    syncTimeFromNTP();
    nowT = time(nullptr);
  }
  if (nowT <= 1500000000LL) {
    return false;
  }

  struct tm tmTarget;
  localtime_r(&nowT, &tmTarget);
  tmTarget.tm_hour = hh;
  tmTarget.tm_min = mm;
  tmTarget.tm_sec = 0;
  tmTarget.tm_isdst = -1;
  time_t targetT = mktime(&tmTarget);
  if (targetT <= 0)
    return false;

  if (dayOffsetHint > 0) {
    targetT += (time_t)dayOffsetHint * 86400LL;
  } else if (targetT <= nowT) {
    targetT += 86400LL;
  }

  int idx = allocReminderSlot(label, repeatSec);
  memset(&s_reminders[idx], 0, sizeof(KiwiReminderSlot));
  s_reminders[idx].active = 1;
  s_reminders[idx].hasWallClock = 1;
  s_reminders[idx].repeatSec = repeatSec;
  s_reminders[idx].hour = hh;
  s_reminders[idx].minute = mm;
  s_reminders[idx].dueEpoch = (int64_t)targetT;

  String clean = sanitizeReminderLabel(label);
  strlcpy(s_reminders[idx].label, clean.c_str(), sizeof(s_reminders[idx].label));

  saveRemindersToNvs();
  soundPetSparkle();
  Serial.printf("[REMINDER] Scheduled for %02u:%02u (repeat=%us, epoch=%lld): '%s'\n",
                hh, mm, (unsigned)repeatSec, (long long)targetT,
                s_reminders[idx].label);
  return true;
}

int cancelAllReminders() {
  if (!s_remindersLoaded)
    initReminders();
  int count = 0;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (s_reminders[i].active) {
      s_reminders[i].active = 0;
      count++;
    }
  }
  if (count > 0) {
    saveRemindersToNvs();
  }
  if (s_remRinging) {
    stopReminderAlarm();
  }
  return count;
}

int cancelRemindersMatching(const String &keyword) {
  if (!s_remindersLoaded)
    initReminders();
  String kw = keyword;
  kw.toLowerCase();
  kw.trim();
  if (!kw.length())
    return cancelAllReminders();
  int count = 0;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    String lbl(s_reminders[i].label);
    lbl.toLowerCase();
    if (lbl.indexOf(kw) >= 0) {
      s_reminders[i].active = 0;
      count++;
    }
  }
  if (count > 0) {
    saveRemindersToNvs();
  }
  if (s_remRinging) {
    String cur = s_remRingLabel;
    cur.toLowerCase();
    if (cur.indexOf(kw) >= 0) {
      stopReminderAlarm();
    }
  }
  return count;
}

bool cancelReminderBySlot(int slotIdx) {
  if (!s_remindersLoaded)
    initReminders();
  if (slotIdx < 0 || slotIdx >= MAX_REMINDERS)
    return false;
  if (!s_reminders[slotIdx].active)
    return false;
  s_reminders[slotIdx].active = 0;
  saveRemindersToNvs();
  return true;
}

int getActiveReminderCount() {
  int c = 0;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (s_reminders[i].active)
      c++;
  }
  return c;
}

String getRemindersSummary(bool hindi) {
  if (!s_remindersLoaded)
    initReminders();
  int cnt = getActiveReminderCount();
  if (cnt == 0) {
    return hindi ? "Abhi koi reminder set nahi hai."
                 : "You have no active reminders set.";
  }
  String out = hindi ? ("Abhi " + String(cnt) + " reminder set hain: ")
                     : ("You have " + String(cnt) + " active reminders: ");
  bool first = true;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    if (!first)
      out += ", ";
    first = false;
    if (s_reminders[i].repeatSec > 0 && !s_reminders[i].hasWallClock) {
      uint32_t rm = s_reminders[i].repeatSec / 60;
      String cyc = (rm >= 60 && s_reminders[i].repeatSec % 3600 == 0)
                       ? (String(s_reminders[i].repeatSec / 3600) +
                          (hindi ? " ghante" : " hr"))
                       : ((rm > 0) ? (String(rm) + " min")
                                   : (String(s_reminders[i].repeatSec) + " sec"));
      out += String(s_reminders[i].label) +
             (hindi ? (" (har " + cyc + ")") : (" (every " + cyc + ")"));
    } else if (s_reminders[i].dueEpoch > 0 || s_reminders[i].hasWallClock) {
      char buf[12];
      uint8_t h12 = s_reminders[i].hour % 12;
      if (h12 == 0)
        h12 = 12;
      const char *ampm = (s_reminders[i].hour >= 12) ? "PM" : "AM";
      snprintf(buf, sizeof(buf), "%u:%02u %s", h12, s_reminders[i].minute, ampm);
      String tag = (s_reminders[i].repeatSec == 86400UL)
                       ? (hindi ? (String("daily ") + buf)
                                : (String("daily ") + buf))
                       : String(buf);
      out += String(s_reminders[i].label) + " (" + tag + ")";
    } else {
      uint32_t remSec =
          (uint32_t)(((int32_t)(s_reminders[i].fallbackMs - millis()) > 0)
                         ? ((s_reminders[i].fallbackMs - millis()) / 1000UL)
                         : 0UL);
      uint32_t mins = (remSec + 59) / 60;
      out += String(s_reminders[i].label) + " (" + String(mins) + " min)";
    }
  }
  return out;
}

static void appendJsonStr(String &dst, const char *src) {
  dst += '"';
  if (src) {
    for (const char *p = src; *p; p++) {
      char c = *p;
      if (c == '"' || c == '\\') {
        dst += '\\';
        dst += c;
      } else if ((uint8_t)c >= 32) {
        dst += c;
      }
    }
  }
  dst += '"';
}

String buildRemindersJson() {
  if (!s_remindersLoaded)
    initReminders();
  String j = "[";
  bool first = true;
  time_t nowT = time(nullptr);
  bool synced = (nowT > 1500000000LL);
  uint32_t nowMs = millis();

  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    if (!first)
      j += ",";
    first = false;

    uint32_t remSec = 0;
    if (s_reminders[i].dueEpoch > 0 && synced) {
      int64_t diff = s_reminders[i].dueEpoch - (int64_t)nowT;
      remSec = (diff > 0) ? (uint32_t)diff : 0U;
    } else if (s_reminders[i].fallbackMs > 0) {
      remSec = ((int32_t)(s_reminders[i].fallbackMs - nowMs) > 0)
                   ? ((s_reminders[i].fallbackMs - nowMs) / 1000UL)
                   : 0UL;
    }

    char dueStr[16] = "";
    if (s_reminders[i].dueEpoch > 0 || s_reminders[i].hasWallClock) {
      uint8_t h12 = s_reminders[i].hour % 12;
      if (h12 == 0)
        h12 = 12;
      snprintf(dueStr, sizeof(dueStr), "%u:%02u %s", h12, s_reminders[i].minute,
               (s_reminders[i].hour >= 12) ? "PM" : "AM");
    } else {
      uint32_t mins = (remSec + 59) / 60;
      snprintf(dueStr, sizeof(dueStr), "%um", (unsigned)mins);
    }

    j += "{\"slot\":" + String(i) + ",\"label\":";
    appendJsonStr(j, s_reminders[i].label);
    j += ",\"dueStr\":\"" + String(dueStr) + "\"";
    j += ",\"repeatSec\":" + String((unsigned long)s_reminders[i].repeatSec);
    j += ",\"wallClock\":" +
         String(s_reminders[i].hasWallClock ? "true" : "false");
    j += ",\"remSec\":" + String((unsigned long)remSec) + "}";
  }
  j += "]";
  return j;
}

bool isReminderRinging() { return s_remRinging; }

String getRingingReminderLabel() { return s_remRingLabel; }

void getRingingReminderTime(uint8_t &outHour, uint8_t &outMin) {
  outHour = s_remRingHour;
  outMin = s_remRingMin;
}

void stopReminderAlarm() {
  if (!s_remRinging && !showReminderScreen.load())
    return;
  s_remRinging = false;
  s_remAlertCount = 0;
  showReminderScreen = false;
  toneStop();
  spkAbortSpeech();
  cancelRequest = true;
  soundPetSparkle();
  updateDisplayBrightnessMode();
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
  wakeWordSuppressUntil(millis() + 1200UL);
  Serial.println("[REMINDER] Alarm dismissed.");
}

void checkReminders() {
  if (!s_remindersLoaded || otaInProgress)
    return;
  uint32_t nowMs = millis();

  if (!s_remRinging) {
    if (busyProcessing || startRecording || kiwiIsOutputting() ||
        isRobotTimerRinging()) {
      return;
    }

    time_t nowT = time(nullptr);
    bool synced = (nowT > 1500000000LL);

    // Late NTP sync catch-up: once clock syncs after boot, anchor any un-anchored
    // recurring reminder or fast-forward any boot-stale recurring dueEpoch cleanly.
    static bool s_bootNtpReconciled = false;
    if (synced && !s_bootNtpReconciled) {
      s_bootNtpReconciled = true;
      bool dirty = false;
      for (int i = 0; i < MAX_REMINDERS; i++) {
        if (!s_reminders[i].active || s_reminders[i].repeatSec == 0)
          continue;
        if (s_reminders[i].dueEpoch <= 0) {
          uint32_t remMs = ((int32_t)(s_reminders[i].fallbackMs - nowMs) > 0)
                               ? (s_reminders[i].fallbackMs - nowMs)
                               : (s_reminders[i].repeatSec * 1000UL);
          time_t nextT = nowT + (time_t)((remMs + 999UL) / 1000UL);
          s_reminders[i].dueEpoch = (int64_t)nextT;
          refreshWallTimeFields(s_reminders[i], nextT);
          dirty = true;
        } else if (s_reminders[i].dueEpoch <= (int64_t)nowT - 60LL) {
          int64_t step = (int64_t)s_reminders[i].repeatSec;
          int64_t behind = (int64_t)nowT - s_reminders[i].dueEpoch;
          int64_t skips = (behind / step) + 1;
          s_reminders[i].dueEpoch += skips * step;
          refreshWallTimeFields(s_reminders[i], (time_t)s_reminders[i].dueEpoch);
          dirty = true;
        }
      }
      if (dirty) {
        saveRemindersToNvs();
      }
    }

    int dueIdx = -1;
    for (int i = 0; i < MAX_REMINDERS; i++) {
      if (!s_reminders[i].active)
        continue;
      if (s_reminders[i].dueEpoch > 0 && synced) {
        if ((int64_t)nowT >= s_reminders[i].dueEpoch) {
          dueIdx = i;
          break;
        }
      } else if (s_reminders[i].fallbackMs > 0 &&
                 (int32_t)(nowMs - s_reminders[i].fallbackMs) >= 0) {
        dueIdx = i;
        break;
      }
    }

    if (dueIdx >= 0) {
      s_remRingLabel = String(s_reminders[dueIdx].label);
      s_remRingHour = s_reminders[dueIdx].hour;
      s_remRingMin = s_reminders[dueIdx].minute;

      if (s_reminders[dueIdx].repeatSec > 0) {
        // Schedule next repeating cycle immediately and save to NVS
        uint32_t rep = s_reminders[dueIdx].repeatSec;
        if (synced) {
          time_t nextT = nowT + (time_t)rep;
          s_reminders[dueIdx].dueEpoch = (int64_t)nextT;
          refreshWallTimeFields(s_reminders[dueIdx], nextT);
        } else {
          s_reminders[dueIdx].dueEpoch = 0;
        }
        s_reminders[dueIdx].fallbackMs = nowMs + rep * 1000UL;
      } else {
        s_reminders[dueIdx].active = 0;
      }
      saveRemindersToNvs();

      powerNotifyActivity();
      wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
      showClockScreen = false;
      showWeatherScreen = false;

      s_remRinging = true;
      showReminderScreen = true;
      s_remRingStartAt = nowMs;
      s_remLastAlertAt = 0;
      s_remAlertCount = 0;
      Serial.printf("[REMINDER] Triggered: '%s' (repeat=%us)\n",
                    s_remRingLabel.c_str(),
                    (unsigned)s_reminders[dueIdx].repeatSec);
      addTerminalLog("[REMINDER] Triggered: " + s_remRingLabel);
    }
  }

  if (s_remRinging) {
    if (nowMs - s_remRingStartAt > 120000UL) {
      stopReminderAlarm();
      return;
    }
    if (s_remLastAlertAt == 0 || (nowMs - s_remLastAlertAt) >= 8500UL) {
      s_remAlertCount++;
      soundFanfare();
      uint32_t t0 = millis();
      while (isTonePlaying() && (millis() - t0 < 750)) {
        serviceUi();
        if (!s_remRinging)
          return;
        yield();
      }
      if (!s_remRinging)
        return;

      bool hasTtsKey = (ttsProvider == "fish" || ttsProvider == "fishaudio")
                           ? (fishKey.length() > 0)
                           : (ttsKey.length() > 0);
      if (WiFi.status() == WL_CONNECTED && hasTtsKey && speakerVolume > 0) {
        String msg = (sttLang == "hi")
                         ? ("Reminder! " + s_remRingLabel +
                            ". Band karne ke liye touch karo.")
                         : ("Reminder! " + s_remRingLabel +
                            ". Tap me to dismiss.");
        cancelRequest = false;
        speakText(msg);
        cancelRequest = false;
      }
      s_remLastAlertAt = millis();
    }
  }
}
