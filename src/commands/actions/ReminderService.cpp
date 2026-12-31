#include "commands/actions/ReminderService.h"
#include "behavior/state/ProactiveRules.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "behavior/state/CircadianEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "integrations/MusicStreamService.h"
#include "net/WifiManager.h"
#include "power/PowerManager.h"
#include "web/server/WebPortal.h"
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

static constexpr uint8_t kRemBlobVer = 3;
static constexpr size_t kRemHeaderBytes = 6; // [ver:1][count:1][crc32:4]
static constexpr size_t kRemNvsBytes =
    kRemHeaderBytes + sizeof(KiwiReminderSlot) * MAX_REMINDERS;

static KiwiReminderSlot s_reminders[MAX_REMINDERS];
static bool s_remindersLoaded = false;
static int s_missedBootCount = 0;
static String s_missedBootLabels = "";

static bool s_remRinging = false;
static uint32_t s_remRingStartAt = 0;
static uint32_t s_remLastAlertAt = 0;
static int s_remAlertCount = 0;
static String s_remRingLabel = "Reminder";
static uint8_t s_remRingHour = 0;
static uint8_t s_remRingMin = 0;

static uint32_t calcRemCrc32(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFUL;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) {
      crc = (crc & 1U) ? ((crc >> 1) ^ 0xEDB88320UL) : (crc >> 1);
    }
  }
  return ~crc;
}

static String sanitizeReminderLabel(const String &raw) {
  String out;
  out.reserve(43);
  for (size_t i = 0; i < raw.length(); i++) {
    uint8_t c = (uint8_t)raw[i];
    if (c >= 32 && c != '[' && c != ']') {
      out += (char)c;
    }
  }
  out.trim();
  out = utf8Truncate(out, 42);
  out.trim();
  if (out.length() == 0) {
    out = "Reminder";
  }
  return out;
}

static uint32_t fallbackMsForDelaySec(uint32_t nowMs, uint32_t delaySec) {
  if (delaySec > 0 && delaySec <= 20UL * 86400UL) {
    return nowMs + delaySec * 1000UL;
  }
  if (delaySec > 20UL * 86400UL) {
    Serial.println("[REMINDER] Long horizon (>20d): relying on dueEpoch, no millis fallback");
  }
  return 0;
}

static bool saveRemindersToNvs() {
  Preferences p;
  if (!p.begin("kiwi_rem", false))
    return false;
  uint8_t blob[kRemNvsBytes];
  blob[0] = kRemBlobVer;
  blob[1] = (uint8_t)MAX_REMINDERS;
  uint32_t crc = calcRemCrc32((const uint8_t *)s_reminders, sizeof(s_reminders));
  memcpy(blob + 2, &crc, sizeof(crc));
  memcpy(blob + kRemHeaderBytes, s_reminders, sizeof(s_reminders));
  size_t written = p.putBytes("slots", blob, sizeof(blob));
  p.end();
  if (written != sizeof(blob)) {
    Serial.println("[REMINDER] WARN: NVS write failed!");
    return false;
  }
  return true;
}

static void refreshWallTimeFields(KiwiReminderSlot &slot, time_t targetT) {
  struct tm tmTarget;
  localtime_r(&targetT, &tmTarget);
  slot.hour = (uint8_t)tmTarget.tm_hour;
  slot.minute = (uint8_t)tmTarget.tm_min;
}

static void recordMissedReminder(const char *lbl) {
  s_missedBootCount++;
  if (s_missedBootLabels.length() < 90 && lbl && lbl[0]) {
    if (s_missedBootLabels.length() > 0)
      s_missedBootLabels += ", ";
    s_missedBootLabels += lbl;
  }
}

void initReminders() {
  memset(s_reminders, 0, sizeof(s_reminders));
  s_missedBootCount = 0;
  s_missedBootLabels = "";
  bool migratedFromV2 = false;
  Preferences p;
  if (p.begin("kiwi_rem", true)) {
    size_t len = p.getBytesLength("slots");
    if (len >= 1 + sizeof(KiwiReminderSlot) &&
        len <= kRemHeaderBytes + sizeof(KiwiReminderSlot) * 16) {
      uint8_t *buf = (uint8_t *)malloc(len);
      if (buf) {
        p.getBytes("slots", buf, len);
        if (buf[0] == 2 && len == 1 + sizeof(s_reminders)) {
          memcpy(s_reminders, buf + 1, sizeof(s_reminders));
          migratedFromV2 = true;
          Serial.println("[REMINDER] Migrated NVS slots from v2 -> v3");
        } else if (len >= kRemHeaderBytes) {
          uint8_t hdr[kRemHeaderBytes];
          memcpy(hdr, buf, kRemHeaderBytes);
          if (hdr[0] == kRemBlobVer && hdr[1] > 0 &&
              len == kRemHeaderBytes + (size_t)hdr[1] * sizeof(KiwiReminderSlot)) {
            uint32_t storedCrc = 0;
            memcpy(&storedCrc, hdr + 2, sizeof(storedCrc));
            size_t payloadLen = len - kRemHeaderBytes;
            if (calcRemCrc32(buf + kRemHeaderBytes, payloadLen) == storedCrc) {
              size_t copySlots = (hdr[1] < MAX_REMINDERS) ? hdr[1] : MAX_REMINDERS;
              memcpy(s_reminders, buf + kRemHeaderBytes,
                     copySlots * sizeof(KiwiReminderSlot));
            } else {
              Serial.println("[REMINDER] WARN: NVS CRC mismatch; ignoring corrupt blob");
            }
          }
        }
        free(buf);
      }
    }
    p.end();
  }
  if (migratedFromV2) {
    saveRemindersToNvs();
  }

  uint32_t nowMs = millis();
  time_t nowT = time(nullptr);
  bool synced = (nowT > 1500000000LL);
  bool changed = false;

  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    s_reminders[i].label[sizeof(s_reminders[i].label) - 1] = '\0';
    // Field validation for NVS integrity
    if (s_reminders[i].hour > 23 || s_reminders[i].minute > 59 ||
        s_reminders[i].repeatSec > 86400UL * 30UL) {
      s_reminders[i].active = 0;
      changed = true;
      continue;
    }

    if (s_reminders[i].repeatSec > 0) {
      // Recurring reminder: ALWAYS survive reboots!
      if (s_reminders[i].dueEpoch <= 0) {
        s_reminders[i].fallbackMs = fallbackMsForDelaySec(nowMs, s_reminders[i].repeatSec);
      } else if (synced && s_reminders[i].dueEpoch <= (int64_t)nowT) {
        recordMissedReminder(s_reminders[i].label);
        int64_t step = (int64_t)s_reminders[i].repeatSec;
        int64_t behind = (int64_t)nowT - s_reminders[i].dueEpoch;
        int64_t skips = (behind / step) + 1;
        s_reminders[i].dueEpoch += skips * step;
        refreshWallTimeFields(s_reminders[i], (time_t)s_reminders[i].dueEpoch);
        changed = true;
      } else if (!synced) {
        s_reminders[i].fallbackMs = fallbackMsForDelaySec(nowMs, s_reminders[i].repeatSec);
      }
    } else {
      // One-shot reminder
      if (s_reminders[i].dueEpoch <= 0) {
        // Keep unsynced one-shot alive across reboot with 60s fallback
        s_reminders[i].fallbackMs = nowMs + 60000UL;
      } else if (synced && s_reminders[i].dueEpoch < (int64_t)nowT - 3600LL) {
        recordMissedReminder(s_reminders[i].label);
        s_reminders[i].active = 0;
        changed = true;
      }
    }
  }
  if (changed) {
    saveRemindersToNvs();
  }
  s_remindersLoaded = true;
  Serial.printf("[REMINDER] Initialized (%d active, %d missed)\n",
                getActiveReminderCount(), s_missedBootCount);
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
  return -1;
}

bool areReminderSlotsFull() {
  return getActiveReminderCount() >= MAX_REMINDERS;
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
  // F66: enforce explicit cap of 30 days on repeat interval (no silent reboot drop)
  if (repeatSec > 0 && repeatSec < 30)
    repeatSec = 30;
  if (repeatSec > 86400UL * 30UL) {
    Serial.printf("[REMINDER] WARN: repeatSec %lu exceeds 30-day max; rejecting\n",
                  (unsigned long)repeatSec);
    return false;
  }

  int idx = allocReminderSlot(label, repeatSec);
  if (idx < 0) {
    Serial.println("[REMINDER] All 6 slots full; refusing to overwrite");
    return false;
  }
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
  s_reminders[idx].fallbackMs = fallbackMsForDelaySec(millis(), delaySec);

  String clean = sanitizeReminderLabel(label);
  strlcpy(s_reminders[idx].label, clean.c_str(), sizeof(s_reminders[idx].label));

  if (outHour)
    *outHour = s_reminders[idx].hour;
  if (outMin)
    *outMin = s_reminders[idx].minute;

  if (!saveRemindersToNvs()) {
    s_reminders[idx].active = 0;
    return false;
  }
  soundReminderSet();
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
  // Item 0 (F66 gap): match addReminderInSeconds() — reject >30 day repeat instead of silent cap
  if (repeatSec > 0 && repeatSec < 60)
    repeatSec = 60;
  if (repeatSec > 86400UL * 30UL) {
    Serial.printf("[REMINDER] WARN: clock repeatSec %lu exceeds 30-day max; rejecting\n",
                  (unsigned long)repeatSec);
    return false;
  }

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

  // F67: validate dayOffsetHint bounds to avoid negative ignore or epoch overflow
  if (dayOffsetHint < 0 || dayOffsetHint > 365) {
    Serial.printf("[REMINDER] WARN: invalid dayOffsetHint=%d; rejecting\n", dayOffsetHint);
    return false;
  }
  if (dayOffsetHint > 0) {
    targetT += (time_t)dayOffsetHint * 86400LL;
  } else if (targetT <= nowT) {
    targetT += 86400LL;
  }

  int idx = allocReminderSlot(label, repeatSec);
  if (idx < 0) {
    Serial.println("[REMINDER] All 6 slots full; refusing to overwrite");
    return false;
  }
  memset(&s_reminders[idx], 0, sizeof(KiwiReminderSlot));
  s_reminders[idx].active = 1;
  s_reminders[idx].hasWallClock = 1;
  s_reminders[idx].repeatSec = repeatSec;
  s_reminders[idx].hour = hh;
  s_reminders[idx].minute = mm;
  s_reminders[idx].dueEpoch = (int64_t)targetT;
  // Item 0 (F67 gap): only set fallbackMs when delta fits safely inside uint32_t (~24 days signed)
  int64_t deltaSec = (int64_t)targetT - (int64_t)nowT;
  s_reminders[idx].fallbackMs =
      (deltaSec > 0) ? fallbackMsForDelaySec(millis(), (uint32_t)deltaSec) : 0;

  String clean = sanitizeReminderLabel(label);
  strlcpy(s_reminders[idx].label, clean.c_str(), sizeof(s_reminders[idx].label));

  if (!saveRemindersToNvs()) {
    s_reminders[idx].active = 0;
    return false;
  }
  soundReminderSet();
  Serial.printf("[REMINDER] Scheduled for %02u:%02u (repeat=%us, epoch=%lld): '%s'\n",
                hh, mm, (unsigned)repeatSec, (long long)targetT,
                s_reminders[idx].label);
  return true;
}

int cancelAllReminders() {
  if (!s_remindersLoaded)
    initReminders();
  uint8_t prevActive[MAX_REMINDERS];
  int count = 0;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    prevActive[i] = s_reminders[i].active;
    if (s_reminders[i].active) {
      s_reminders[i].active = 0;
      count++;
    }
  }
  if (count > 0) {
    if (!saveRemindersToNvs()) {
      // Item 0 (F67 gap): roll back RAM state when NVS save fails so RAM and flash stay consistent
      for (int i = 0; i < MAX_REMINDERS; i++) {
        s_reminders[i].active = prevActive[i];
      }
      Serial.println("[REMINDER] WARN: cancelAllReminders NVS save failed; rolled back");
      return 0;
    }
  }
  if (s_remRinging) {
    stopReminderAlarm();
  }
  return count;
}

static bool hasWholeWordMatch(const String &hayLower, const String &kwLower) {
  if (hayLower == kwLower)
    return true;
  int pos = 0;
  while ((pos = hayLower.indexOf(kwLower, pos)) >= 0) {
    bool leftOk = (pos == 0) || !isalnum((unsigned char)hayLower[pos - 1]);
    int endPos = pos + (int)kwLower.length();
    bool rightOk = (endPos >= (int)hayLower.length()) ||
                   !isalnum((unsigned char)hayLower[endPos]);
    if (leftOk && rightOk)
      return true;
    pos = endPos;
  }
  return false;
}

int cancelRemindersMatching(const String &keyword) {
  if (!s_remindersLoaded)
    initReminders();
  String kw = keyword;
  kw.toLowerCase();
  kw.trim();
  if (!kw.length())
    return 0;
  uint8_t prevActive[MAX_REMINDERS];
  int count = 0;
  for (int i = 0; i < MAX_REMINDERS; i++) {
    prevActive[i] = s_reminders[i].active;
    if (!s_reminders[i].active)
      continue;
    String lbl(s_reminders[i].label);
    lbl.toLowerCase();
    if (hasWholeWordMatch(lbl, kw)) {
      s_reminders[i].active = 0;
      count++;
    }
  }
  if (count > 0) {
    if (!saveRemindersToNvs()) {
      // Item 0 (F67 gap): roll back RAM state when NVS save fails so RAM and flash stay consistent
      for (int i = 0; i < MAX_REMINDERS; i++) {
        s_reminders[i].active = prevActive[i];
      }
      Serial.println("[REMINDER] WARN: cancelRemindersMatching NVS save failed; rolled back");
      return 0;
    }
  }
  if (s_remRinging) {
    String cur = s_remRingLabel;
    cur.toLowerCase();
    if (hasWholeWordMatch(cur, kw)) {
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
      String dayTag = "";
      time_t nowT = time(nullptr);
      if (s_reminders[i].dueEpoch > 0 && nowT > 1500000000LL &&
          s_reminders[i].repeatSec != 86400UL) {
        struct tm tmNow, tmDue;
        localtime_r(&nowT, &tmNow);
        time_t dueT = (time_t)s_reminders[i].dueEpoch;
        localtime_r(&dueT, &tmDue);
        // F68: leap-year accurate calendar day difference
        struct tm tmDue0 = tmDue, tmNow0 = tmNow;
        tmDue0.tm_hour = tmDue0.tm_min = tmDue0.tm_sec = 0;
        tmNow0.tm_hour = tmNow0.tm_min = tmNow0.tm_sec = 0;
        tmDue0.tm_isdst = tmNow0.tm_isdst = -1;
        int dayDiff = (int)((mktime(&tmDue0) - mktime(&tmNow0)) / 86400LL);
        if (dayDiff == 0)
          dayTag = hindi ? "aaj " : "today ";
        else if (dayDiff == 1)
          dayTag = hindi ? "kal " : "tomorrow ";
        else if (dayDiff == 2)
          dayTag = hindi ? "parso " : "in 2d ";
      }
      String tag = (s_reminders[i].repeatSec == 86400UL)
                       ? (String("daily ") + buf)
                       : (dayTag + buf);
      out += String(s_reminders[i].label) + " (" + tag + ")";
    } else if (s_reminders[i].fallbackMs > 0) {
      uint32_t remSec =
          (uint32_t)(((int32_t)(s_reminders[i].fallbackMs - millis()) > 0)
                         ? ((s_reminders[i].fallbackMs - millis()) / 1000UL)
                         : 0UL);
      uint32_t mins = (remSec + 59) / 60;
      out += String(s_reminders[i].label) + " (" + String(mins) + " min)";
    } else {
      out += String(s_reminders[i].label) + " (scheduled)";
    }
  }
  return out;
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

    j += "{\"slot\":" + String(i) + ",\"label\":\"";
    appendJsonEscaped(j, s_reminders[i].label);
    j += "\",\"dueStr\":\"" + String(dueStr) + "\"";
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

static void stopReminderAlarmImpl(bool playStopSound) {
  if (!s_remRinging && !showReminderScreen.load())
    return;
  s_remRinging = false;
  s_remAlertCount = 0;
  showReminderScreen = false;
  toneStop();
  spkAbortSpeech();
  timerAlarmCancel.store(true, std::memory_order_release);
  if (playStopSound) {
    soundPetSparkle();
  }
  updateDisplayBrightnessMode();
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
  wakeWordSuppressUntil(millis() + 400UL);
  Serial.println("[REMINDER] Alarm dismissed.");
}

void stopReminderAlarm() { stopReminderAlarmImpl(true); }

bool snoozeReminder(uint32_t snoozeSec) {
  if (!s_remRinging)
    return false;
  if (snoozeSec == 0)
    snoozeSec = 300;
  String lbl = s_remRingLabel;
  stopReminderAlarmImpl(false);
  bool ok = addReminderInSeconds(snoozeSec, lbl, 0);
  if (ok) {
    addTerminalLog("[REMINDER] Snoozed '" + lbl + "'");
  }
  return ok;
}

void checkReminders() {
  if (!s_remindersLoaded || otaInProgress)
    return;
  uint32_t nowMs = millis();

  // Announce boot missed-reminder digest once when idle & quiet
  if (s_missedBootCount > 0 && bootCompleted && nowMs > 12000UL &&
      !s_remRinging && !busyProcessing && !startRecording &&
      !kiwiIsOutputting() && !isRobotTimerRinging()) {
    int missed = s_missedBootCount;
    String labels = s_missedBootLabels;
    s_missedBootCount = 0;
    s_missedBootLabels = "";
    String msg = isGnaniTtsSelected()
                     ? (String(missed) + " रिमाइंडर छूट गए: " + labels)
                     : ((sttLang == "hi")
                            ? (String(missed) + " reminder miss hue: " + labels)
                            : (String(missed) + " reminder(s) missed: " + labels));
    addTerminalLog("[REMINDER] " + msg);
    if (WiFi.status() == WL_CONNECTED && isTtsKeyConfigured(false) &&
        speakerVolume > 0 && !audioIsMuted()) {
      busyProcessing = true;
      lastProgressAt = millis();
      timerAlarmCancel.store(false, std::memory_order_release);
      speakText(msg);
      timerAlarmCancel.store(false, std::memory_order_release);
      busyProcessing = false;
    }
  }

  if (!s_remRinging) {
    if (busyProcessing || startRecording || isRobotTimerRinging()) {
      return;
    }
    if (kiwiIsOutputting() && !isMusicStreaming()) {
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

    // Pick the earliest-due reminder (not first slot index)
    int dueIdx = -1;
    int64_t bestDueEpoch = 0;
    uint32_t bestFallbackMs = 0;
    for (int i = 0; i < MAX_REMINDERS; i++) {
      if (!s_reminders[i].active)
        continue;
      if (s_reminders[i].dueEpoch > 0 && synced) {
        if ((int64_t)nowT >= s_reminders[i].dueEpoch) {
          if (dueIdx < 0 || s_reminders[i].dueEpoch < bestDueEpoch) {
            dueIdx = i;
            bestDueEpoch = s_reminders[i].dueEpoch;
          }
        }
      } else if (s_reminders[i].fallbackMs > 0 &&
                 (int32_t)(nowMs - s_reminders[i].fallbackMs) >= 0) {
        if (dueIdx < 0 ||
            (int32_t)(s_reminders[i].fallbackMs - bestFallbackMs) < 0) {
          dueIdx = i;
          bestFallbackMs = s_reminders[i].fallbackMs;
        }
      }
    }

    if (dueIdx >= 0) {
      if (isMusicStreaming()) {
        // F68: log reason clearly before stopping music for a due reminder
        Serial.println("[REMINDER] Stopping music stream for due reminder");
        stopMusicStream();
      }
      s_remRingLabel = String(s_reminders[dueIdx].label);
      s_remRingHour = s_reminders[dueIdx].hour;
      s_remRingMin = s_reminders[dueIdx].minute;

      if (s_reminders[dueIdx].repeatSec > 0) {
        // Drift-free next cycle: advance from previous dueEpoch (not nowT)
        uint32_t rep = s_reminders[dueIdx].repeatSec;
        if (synced) {
          int64_t nextDue = (s_reminders[dueIdx].dueEpoch > 0)
                                ? s_reminders[dueIdx].dueEpoch
                                : (int64_t)nowT;
          if (s_reminders[dueIdx].hasWallClock && rep == 86400UL) {
            while (nextDue <= (int64_t)nowT) {
              struct tm tmNext;
              time_t tCur = (time_t)nextDue;
              localtime_r(&tCur, &tmNext);
              tmNext.tm_mday += 1;
              tmNext.tm_isdst = -1;
              time_t mk = mktime(&tmNext);
              nextDue = (mk > (time_t)nextDue) ? (int64_t)mk
                                               : (nextDue + 86400LL);
            }
          } else {
            int64_t step = (int64_t)rep;
            while (nextDue <= (int64_t)nowT) {
              nextDue += step;
            }
          }
          s_reminders[dueIdx].dueEpoch = nextDue;
          refreshWallTimeFields(s_reminders[dueIdx], (time_t)nextDue);
          int64_t deltaSec = nextDue - (int64_t)nowT;
          uint32_t dSec = (deltaSec > 0) ? (uint32_t)deltaSec : rep;
          s_reminders[dueIdx].fallbackMs = fallbackMsForDelaySec(nowMs, dSec);
        } else {
          s_reminders[dueIdx].dueEpoch = 0;
          s_reminders[dueIdx].fallbackMs = fallbackMsForDelaySec(nowMs, rep);
        }
      } else {
        s_reminders[dueIdx].active = 0;
      }
      saveRemindersToNvs();

      powerNotifyActivity();
      sleepLightModeExit("reminder");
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
      soundReminderAlarm();
      uint32_t t0 = millis();
      while (isTonePlaying() && (millis() - t0 < 750)) {
        serviceUi();
        if (!s_remRinging)
          return;
        yield();
      }
      if (!s_remRinging)
        return;

      bool hasTtsKey = isTtsKeyConfigured(false);
      if (WiFi.status() == WL_CONNECTED && hasTtsKey && speakerVolume > 0 &&
          !audioIsMuted()) {
        String msg = isGnaniTtsSelected()
                         ? ("रिमाइंडर! " + s_remRingLabel +
                            "। बंद करने के लिए टच करो।")
                         : ((sttLang == "hi")
                                ? ("Reminder! " + s_remRingLabel +
                                   ". Band karne ke liye touch karo.")
                                : ("Reminder! " + s_remRingLabel +
                                   ". Tap me to dismiss."));
        bool useDev = isGnaniTtsSelected() || ttsProvider == "azure";
        bool useEn = !useDev && (sttLang != "hi");
        msg += buildProactiveReminderHint(s_remRingLabel, useDev, useEn);
        timerAlarmCancel.store(false, std::memory_order_release);
        speakText(msg);
        timerAlarmCancel.store(false, std::memory_order_release);
      }
      s_remLastAlertAt = millis();
    }
  }
}

uint32_t getNextReminderSeconds() {
  if (!s_remindersLoaded)
    initReminders();
  time_t nowT = time(nullptr);
  bool synced = (nowT > 1500000000LL);
  uint32_t nowMs = millis();
  uint32_t minSec = 0;

  for (int i = 0; i < MAX_REMINDERS; i++) {
    if (!s_reminders[i].active)
      continue;
    uint32_t remSec = 0;
    if (s_reminders[i].dueEpoch > 0 && synced) {
      int64_t diff = s_reminders[i].dueEpoch - (int64_t)nowT;
      remSec = (diff > 1) ? (uint32_t)diff : 1UL;
    } else if (s_reminders[i].dueEpoch == 0 && s_reminders[i].fallbackMs > 0) {
      int32_t diffMs = (int32_t)(s_reminders[i].fallbackMs - nowMs);
      remSec = (diffMs > 1000) ? (uint32_t)(diffMs / 1000L) : 1UL;
    } else {
      continue;
    }
    if (remSec > 0 && (minSec == 0 || remSec < minSec)) {
      minSec = remSec;
    }
  }
  return minSec;
}
