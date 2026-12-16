#include "commands/actions/ActionExecutor.h"
#include "commands/voice/CommandHandler.h"
#include "commands/actions/ReminderService.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/AppConfig.h"
#include "config/ConfigManager.h"
#include "core/CoreTypes.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "integrations/MusicStreamService.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/FaceScreens.h"
#include "face/emotions/MoodState.h"
#include "face/screens/SleepyWakeAnim.h"
#include "behavior/state/CircadianEngine.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/peripherals/KiwiUsbHid.h"
#include "hardware/peripherals/RgbLed.h"
#include "hardware/wakeword/WakeWordEngine.h"
#include "ai/shared/AiService.h"
#include "integrations/WeatherService.h"
#include "net/WifiManager.h"
#include "web/server/WebPortal.h"
#include <WiFi.h>
#include <limits.h>
#include <stdlib.h>

static constexpr uint32_t kMaxTimerSeconds = 86400UL;
static constexpr size_t kMaxTimerLabelChars = 20;
static constexpr size_t kMaxBannerChars = 120;
static constexpr int kMaxActionsPerTurn = 5;

static String sanitizeActionText(const String &raw, size_t maxLen) {
  String out;
  out.reserve(min(raw.length(), maxLen));
  for (size_t i = 0; i < raw.length(); i++) {
    uint8_t c = (uint8_t)raw[i];
    if (c < 0x20 || c == 0x7F)
      continue;
    if (out.length() >= maxLen)
      break;
    out += (char)c;
  }
  out.trim();
  return out;
}

static bool parseStrictActionInt(const String &raw, long &outVal,
                                 bool allowTrailingPercent = false) {
  String s = raw;
  s.trim();
  if (allowTrailingPercent && s.endsWith("%")) {
    s.remove(s.length() - 1);
    s.trim();
  }
  if (s.length() == 0)
    return false;
  char *endPtr = nullptr;
  long v = strtol(s.c_str(), &endPtr, 10);
  if (endPtr == s.c_str() || *endPtr != '\0')
    return false;
  outVal = v;
  return true;
}

// ============================================================
// COUNTDOWN TIMER STATE (MULTI-TIMER WITH NAMES & SNOOZE)
// ============================================================
static constexpr int kMaxTimers = 4;
struct RobotTimerSlot {
  bool active = false;
  uint32_t endMs = 0;
  uint32_t totalSec = 0;
  String label = "Timer";
  bool isHindi = false;
};
static RobotTimerSlot s_timers[kMaxTimers];

bool pendingSleepAction = false;
static bool robotTimerActive = false;
static bool robotTimerRinging = false;
static uint32_t robotTimerEndMs = 0;
static uint32_t robotTimerTotalSec = 0;
static String robotTimerLabel = "Timer";
static bool robotTimerIsHindi = false;
static uint32_t robotTimerRingingStartMs = 0;
static uint32_t robotTimerLastAlertMs = 0;
static uint16_t robotTimerAlertCount = 0;

static void syncSoonestTimerState() {
  uint32_t now = millis();
  int bestIdx = -1;
  int32_t bestRem = 0;
  for (int i = 0; i < kMaxTimers; i++) {
    if (!s_timers[i].active)
      continue;
    int32_t rem = (int32_t)(s_timers[i].endMs - now);
    if (bestIdx < 0 || rem < bestRem) {
      bestIdx = i;
      bestRem = rem;
    }
  }
  if (bestIdx >= 0) {
    robotTimerActive = true;
    robotTimerEndMs = s_timers[bestIdx].endMs;
    robotTimerTotalSec = s_timers[bestIdx].totalSec;
    if (!robotTimerRinging) {
      robotTimerLabel = s_timers[bestIdx].label;
      robotTimerIsHindi = s_timers[bestIdx].isHindi;
    }
  } else {
    robotTimerActive = false;
  }
}

bool isRobotTimerActive() { return robotTimerActive; }

bool isRobotTimerRinging() { return robotTimerRinging; }

int getActiveTimerCount() {
  int c = 0;
  for (int i = 0; i < kMaxTimers; i++) {
    if (s_timers[i].active)
      c++;
  }
  return c;
}

uint32_t getRobotTimerRingingDurationMs() {
  if (!robotTimerRinging)
    return 0;
  return millis() - robotTimerRingingStartMs;
}

uint32_t getRobotTimerRemainingSec() {
  syncSoonestTimerState();
  if (!robotTimerActive)
    return 0;
  uint32_t now = millis();
  int32_t rem = (int32_t)(robotTimerEndMs - now);
  if (rem <= 0)
    return 0;
  return (uint32_t)rem / 1000;
}

String getRobotTimerLabel() { return robotTimerLabel; }

void stopRobotTimerAlarm() {
  if (robotTimerRinging) {
    robotTimerRinging = false;
    cancelRequest = true;
    spkEndSpeech();
    Serial.println("[TIMER] Alarm stopped by hold / command");
    addTerminalLog("[TIMER] Alarm stopped");
    soundPetSparkle();
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
    syncSoonestTimerState();
  }
}

bool snoozeRobotTimer(uint32_t snoozeSec) {
  if (!robotTimerRinging)
    return false;
  if (snoozeSec == 0)
    snoozeSec = 300;
  String lbl = robotTimerLabel;
  bool isHi = robotTimerIsHindi;
  robotTimerRinging = false;
  cancelRequest = true;
  spkEndSpeech();
  startRobotTimer(snoozeSec, lbl, isHi);
  Serial.printf("[TIMER] Snoozed '%s' for %us\n", lbl.c_str(), (unsigned)snoozeSec);
  addTerminalLog("[TIMER] Snoozed '" + lbl + "' +5 min");
  setEmotion(EMOTION_HAPPY);
  returnIdleAt = millis() + 2000UL;
  return true;
}

void cancelRobotTimer() {
  bool hadAny = robotTimerActive || robotTimerRinging;
  for (int i = 0; i < kMaxTimers; i++) {
    s_timers[i].active = false;
  }
  robotTimerActive = false;
  robotTimerRinging = false;
  if (hadAny) {
    cancelRequest = true;
    spkEndSpeech();
    Serial.println("[TIMER] All timers cancelled");
    addTerminalLog("[TIMER] Timer cancelled");
    soundPetSparkle();
    setEmotion(EMOTION_IDLE);
    returnIdleAt = 0;
  }
}

void startRobotTimer(uint32_t seconds, const String &label, bool isHindi) {
  if (seconds == 0)
    return;
  if (seconds > kMaxTimerSeconds)
    seconds = kMaxTimerSeconds;
  if (robotTimerRinging) {
    stopRobotTimerAlarm();
  }
  String cleanLabel = sanitizeActionText(label, kMaxTimerLabelChars);
  String finalLabel = (cleanLabel.length() > 0) ? cleanLabel : "Timer";
  bool hiFlag = isHindi || (replyLang == "hi") || (sttLang == "hi");

  int slot = -1;
  String lowFinal = finalLabel;
  lowFinal.toLowerCase();
  for (int i = 0; i < kMaxTimers; i++) {
    if (s_timers[i].active) {
      String curLow = s_timers[i].label;
      curLow.toLowerCase();
      if (curLow == lowFinal) {
        slot = i;
        break;
      }
    }
  }
  if (slot < 0) {
    for (int i = 0; i < kMaxTimers; i++) {
      if (!s_timers[i].active) {
        slot = i;
        break;
      }
    }
  }
  if (slot < 0) {
    // Replace the soonest-to-expire slot if all 4 are active
    slot = 0;
    for (int i = 1; i < kMaxTimers; i++) {
      if ((int32_t)(s_timers[i].endMs - s_timers[slot].endMs) < 0) {
        slot = i;
      }
    }
  }

  s_timers[slot].active = true;
  s_timers[slot].endMs = millis() + (seconds * 1000UL);
  s_timers[slot].totalSec = seconds;
  s_timers[slot].label = finalLabel;
  s_timers[slot].isHindi = hiFlag;
  syncSoonestTimerState();

  Serial.printf("[TIMER] Started slot %d: %u seconds (%s)\n", slot,
                (unsigned)seconds, finalLabel.c_str());
  soundPetSparkle();

  // Natural response without interrupting OLED face or error-beeping
  setEmotion(EMOTION_IDLE);
  returnIdleAt = 0;
}

void checkRobotTimer() {
  if (!robotTimerActive && !robotTimerRinging)
    return;

  uint32_t now = millis();

  // 1. Transition earliest expired countdown to ringing alarm
  if (robotTimerActive && !robotTimerRinging) {
    for (int i = 0; i < kMaxTimers; i++) {
      if (s_timers[i].active && (int32_t)(now - s_timers[i].endMs) >= 0) {
        s_timers[i].active = false;
        robotTimerRinging = true;
        robotTimerLabel = s_timers[i].label;
        robotTimerIsHindi = s_timers[i].isHindi;
        robotTimerRingingStartMs = now;
        robotTimerLastAlertMs = 0; // Trigger first ring immediately
        robotTimerAlertCount = 0;
        Serial.printf("[TIMER] Expired! Ringing alarm on loop for '%s'...\n",
                      robotTimerLabel.c_str());
        addTerminalLog("[TIMER] Alarm ringing: " + robotTimerLabel);
        break;
      }
    }
    syncSoonestTimerState();
  }

  // 2. Active alarm ringing loop (repeats until user touches ANY sensor)
  if (robotTimerRinging) {
    // Safety auto-dismiss after 5 minutes (300,000 ms) of unhandled ringing
    if (now - robotTimerRingingStartMs > 300000UL) {
      Serial.println("[TIMER] Alarm auto-dismissed after 5 min timeout.");
      stopRobotTimerAlarm();
      return;
    }

    // Cooldown interval between alert iterations (2500ms after previous
    // speech/chime)
    if (now - robotTimerLastAlertMs >= 2500UL) {
      robotTimerAlertCount++;

      // Visually alert on OLED (alternate party and surprised faces)
      if (robotTimerAlertCount % 2 == 1) {
        setEmotion(EMOTION_PARTY);
      } else {
        setEmotion(EMOTION_SURPRISED);
      }

      // Play fanfare / alert chime
      soundFanfare();

      // Wait briefly for chime while pumping UI so touch can interrupt
      // instantly
      uint32_t chimeStart = millis();
      while (isTonePlaying() && (millis() - chimeStart < 700)) {
        serviceUi();
        if (!robotTimerRinging)
          return;
        yield();
      }

      if (!robotTimerRinging)
        return;

      // Build natural alert speech based on language
      String alertMsg;
      bool isCustom =
          (robotTimerLabel != "Timer" && robotTimerLabel != "Focus Timer" &&
           robotTimerLabel.length() > 0);

      if (robotTimerIsHindi || replyLang == "hi" || sttLang == "hi") {
        if (robotTimerAlertCount % 2 == 1) {
          alertMsg =
              isCustom
                  ? "Samay samapt! " + robotTimerLabel +
                        " poora ho gaya! Band karne ke liye mujhe touch karo!"
                  : "Samay samapt ho gaya! Band karne ke liye mujhe touch "
                    "karo!";
        } else {
          alertMsg =
              isCustom
                  ? "Time up! " + robotTimerLabel +
                        " khatam! Band karne ke liye sensor touch karo!"
                  : "Time up ho gaya! Band karne ke liye mujhe touch karo!";
        }
      } else {
        if (robotTimerAlertCount % 2 == 1) {
          alertMsg = isCustom
                         ? "Time is up! Your timer for " + robotTimerLabel +
                               " is done! Tap me to stop!"
                         : "Time is up! Your timer is done! Tap me to stop!";
        } else {
          alertMsg = isCustom
                         ? "Time is up for " + robotTimerLabel +
                               "! Tap sensor to dismiss!"
                         : "Time is up! Tap sensor to dismiss the alarm!";
        }
      }

      if (WiFi.status() == WL_CONNECTED) {
        cancelRequest = false;
        speakText(alertMsg);
        cancelRequest = false;
      } else {
        soundPetPlayful();
      }

      robotTimerLastAlertMs = millis();
    }
  }
}

// ============================================================
// SKIN AND SOUND RESOLVERS
// ============================================================
bool setEyeSkinByName(const String &nameIn) {
  String n = nameIn;
  n.toLowerCase();
  n.trim();

  // 0. Next / Cycle / Change
  if (n == "next" || n == "cycle" || n == "change" || n == "अगला" ||
      n == "बदलो") {
    FaceStateGuard guard;
    currentEyeSkin = (EyeSkin)(((uint8_t)currentEyeSkin.load() + 1) % SKIN_COUNT);
    return true;
  }

  // 1. Kiwi (Default / #1)
  if (n == "kiwi" || n == "desk buddy" || n == "deskbuddy" || n == "buddy" ||
      n == "default" || n == "cute" || n == "कीवी") {
    currentEyeSkin = SKIN_KIWI;
    return true;
  }
  // 2. EMO-style (#2)
  if (n == "emo" || n == "emo-style" || n == "emo style" || n == "livingai" ||
      n == "emostyle" || n == "ईमो" || n == "इमो") {
    currentEyeSkin = SKIN_EMO;
    return true;
  }

  // Reject unrecognized eye skin names instead of silently overwriting active skin
  return false;
}

void triggerSoundByName(const String &nameIn) {
  String s = nameIn;
  s.toLowerCase();
  s.trim();

  if (s == "chime" || s == "boot")
    playBootChime();
  else if (s == "sparkle" || s == "magic")
    soundPetSparkle();
  else if (s == "giggle" || s == "laugh" || s == "laughing") {
    wakeWordSuppressUntil(millis() + 4000UL);
    soundLaughing();
    if (currentEmotion != EMOTION_SLEEPING) {
      setEmotion(EMOTION_LAUGHING);
      returnIdleAt = millis() + 2500;
      emotionAutoReturnAt = returnIdleAt.load();
    }
  } else if (s == "cry" || s == "crying" || s == "sob") {
    wakeWordSuppressUntil(millis() + 6500UL);
    soundCrying();
    if (currentEmotion != EMOTION_SLEEPING) {
      setEmotion(EMOTION_CRYING);
      returnIdleAt = millis() + 5000;
      emotionAutoReturnAt = returnIdleAt.load();
    }
  } else if (s == "kiss" || s == "love")
    soundPetKiss();
  else if (s == "playful" || s == "party")
    soundPetPlayful();
  else if (s == "sleepy" || s == "snore")
    soundPetSleepy();
  else if (s == "proud" || s == "fanfare")
    soundPetProud();
  else if (s == "cuddle")
    soundPetCuddle();
  else if (s == "weather")
    soundWeather();
  else if (s == "clock" || s == "time")
    soundClock();
  else if (s == "shy")
    soundPetShy();
  else if (s == "error" || s == "alert")
    soundError();
  else if (s == "fart")
    soundFart();
  else if (s == "laser" || s == "pew")
    soundLaser();
  else if (s == "coin")
    soundCoin();
  else if (s == "violin" || s == "sad")
    soundSadViolin();
  else if (s == "applause" || s == "tada")
    soundFanfare();
  else if (s == "dance" || s == "shinchan" || s == "balle" || s == "shava")
    executeShinchanDanceAction();
  else
    soundPetSparkle();
}

static bool s_deferSoundActions = false;
static String s_deferredActionSound = "";

void clearDeferredActionSound() { s_deferredActionSound = ""; }

bool playDeferredActionSound() {
  if (!s_deferredActionSound.length())
    return false;
  String param = s_deferredActionSound;
  s_deferredActionSound = "";
  triggerSoundByName(param);
  return true;
}

namespace {
struct ShinchanDanceCtx {
  int8_t lastBeat = -1;
};

static bool onShinchanDanceTick(uint32_t elapsedMs, void *rawCtx) {
  ShinchanDanceCtx *ctx = static_cast<ShinchanDanceCtx *>(rawCtx);
  int8_t beat = (int8_t)(elapsedMs / 420UL);
  if (beat != ctx->lastBeat) {
    ctx->lastBeat = beat;
    static const Emotion BEAT_EMOTIONS[4] = {
        EMOTION_PARTY, EMOTION_SINGING, EMOTION_EXCITED, EMOTION_SMUG};
    static const uint8_t PARTY_RGB[6][3] = {
        {255, 0, 175}, {255, 195, 0}, {0, 220, 255},
        {0, 255, 95},  {255, 65, 0},  {165, 0, 255}};
    setEmotion(BEAT_EMOTIONS[beat & 3]);
    setFlourish((beat & 1) ? FL_NOTE : FL_STAR);
    const uint8_t *c = PARTY_RGB[beat % 6];
    rgbLedSetOverride(c[0], c[1], c[2]);
  }
  return !cancelRequest && !startRecording;
}
} // namespace

bool executeShinchanDanceAction() {
  if (otaInProgress || !txHandle)
    return false;

  Serial.println("[ACTION] Starting Shinchan Balle Balle Dance!");
  addTerminalLog("[ACTION] Shinchan Balle Balle Dance!");

  wakeWordSuppressUntil(millis() + 15500UL);
  wakeWordReset();
  preWakeReset();

  bool hadRgbOverride = rgbLedGetOverride();
  uint8_t prevR = 0, prevG = 0, prevB = 0;
  if (hadRgbOverride)
    rgbLedGetOverrideColor(prevR, prevG, prevB);

  bool prevBusy = busyProcessing.exchange(true);
  cancelRequest = false;
  robotStateDesc = "Dancing! Balle Balle~";

  ShinchanDanceCtx ctx;
  bool completed = playShinchanDanceAudio(onShinchanDanceTick, &ctx);

  busyProcessing.store(prevBusy);

  if (hadRgbOverride)
    rgbLedSetOverride(prevR, prevG, prevB);
  else
    rgbLedClearOverride();

  if (completed && !cancelRequest && !startRecording) {
    wakeWordSuppressUntil(millis() + 1600UL);
    setEmotion(EMOTION_PROUD);
    setFlourish(FL_STAR);
    uint32_t settleAt = millis();
    while (millis() - settleAt < 450UL) {
      serviceUi();
      if (cancelRequest || startRecording)
        break;
      yield();
    }
  }

  bool bargeInListen = cancelRequest && startRecording;
  cancelRequest = false;
  if (bargeInListen) {
    setEmotion(EMOTION_LISTENING);
    robotStateDesc = "Listening...";
  } else {
    startRecording = false;
    setEmotion(EMOTION_IDLE);
    robotStateDesc = "Ready";
  }
  returnIdleAt = 0;
  emotionAutoReturnAt = 0;

  wakeWordReset();
  preWakeReset();
  wakeWordSuppressUntil(millis() + 1200UL);
  Serial.printf("[ACTION] Shinchan dance finished (completed=%d)\n",
                completed ? 1 : 0);
  return true;
}

// ============================================================
// SINGLE ACTION EXECUTOR
// ============================================================
void triggerPendingSleepAction() {
  pendingSleepAction = false;
  startManualSleep();
  addTerminalLog("[ACTION] Falling asleep...");
  Serial.println("[ACTION] Sleep mode activated (manualSleep=1, fall-asleep "
                 "animation running)");
}

Emotion getPersonalityEmotion(const String &modeIn) {
  String norm = normalizePersonalityMode(modeIn);
  if (norm == "funny")
    return EMOTION_LAUGHING;
  if (norm == "serious")
    return EMOTION_COOL;
  if (norm == "savage")
    return EMOTION_SMUG;
  if (norm == "cute")
    return EMOTION_CUTE;
  if (norm == "custom")
    return EMOTION_EXCITED;
  return EMOTION_HAPPY;
}

bool applyPersonalityMode(const String &modeIn, bool resetHistory, bool save,
                          bool withFeedback) {
  String norm = normalizePersonalityMode(modeIn);
  bool changed = (personalityMode != norm);
  personalityMode = norm;

  if (resetHistory && changed) {
    clearConversationHistory();
  }

  Emotion targetEmo = getPersonalityEmotion(norm);

  if (withFeedback) {
    // Non-blocking feedback so Core 1 WebServer / loop / WakeWord never stall for 2.6s!
    setEmotion(targetEmo);
    if (!busyProcessing) {
      returnIdleAt = millis() + 2600;
      soundPetSparkle();
    } else {
      emotionAutoReturnAt = millis() + 2600;
    }
  }
  if (save && changed) {
    savePersonalityNvsOnly();
  }
  Serial.printf("[ACTION] Personality switched to: %s\n", norm.c_str());
  addTerminalLog("[ACTION] Personality: " + String(getPersonalityLabel(norm)));
  return true;
}

bool executeRobotAction(const String &actionCmd) {
  String cmd = actionCmd;
  cmd.trim();
  int spaceIdx = cmd.indexOf(' ');
  String actionType = (spaceIdx > 0) ? cmd.substring(0, spaceIdx) : cmd;
  String param = (spaceIdx > 0) ? cmd.substring(spaceIdx + 1) : "";
  actionType.toLowerCase();
  param.trim();

  Serial.printf("[ACTION] Dispatching: type='%s' param='%s'\n",
                actionType.c_str(), param.c_str());

  // 1. VOLUME CONTROL
  if (actionType == "volume" || actionType == "vol" ||
      actionType == "soundlevel") {
    long v = 0;
    if (!parseStrictActionInt(param, v, true)) {
      Serial.printf("[ACTION] Rejected invalid volume parameter: '%s'\n",
                    param.c_str());
      return false;
    }
    if (v < 0)
      v = 0;
    if (v > 100)
      v = 100;
    speakerVolume = (int)v;
    saveVolumeNvsOnly();
    if (!s_deferSoundActions)
      soundPetSparkle();
    addTerminalLog("[ACTION] Volume set to " + String((int)v) + "%");
    return true;
  }

  // 2. EYE SKIN CHANGE
  if (actionType == "skin" || actionType == "eyes" || actionType == "theme") {
    if (setEyeSkinByName(param)) {
      saveConfig();
      if (!s_deferSoundActions)
        soundPetSparkle();
      addTerminalLog("[ACTION] Eye skin switched to: " + param);
      return true;
    }
    return false;
  }

  // 2b. ONBOARD NEOPIXEL RGB LED CONTROL
  if (actionType == "light" || actionType == "lights" || actionType == "led" ||
      actionType == "rgb" || actionType == "neopixel") {
    if (applyRgbLightAction(param)) {
      if (!s_deferSoundActions)
        soundPetSparkle();
      addTerminalLog("[ACTION] Light: " + param);
      return true;
    }
    return false;
  }

  // 3. FACIAL EMOTION CHANGE (face only; avoid extra chime/charm before or after speech)
  if (actionType == "emotion" || actionType == "face" || actionType == "mood") {
    if (triggerEmotionByName(param, 4000, false)) {
      addTerminalLog("[ACTION] Facial emotion set to: " + param);
      return true;
    }
    return false;
  }

  // 4. COUNTDOWN TIMER
  if (actionType == "timer" || actionType == "countdown" ||
      actionType == "alarm") {
    if (param == "cancel" || param == "stop" || param == "off" ||
        param == "dismiss") {
      cancelRobotTimer();
      stopRobotTimerAlarm();
      return true;
    }
    int pSpace = param.indexOf(' ');
    String secToken = (pSpace > 0) ? param.substring(0, pSpace) : param;
    String lbl = (pSpace > 0) ? param.substring(pSpace + 1) : String("Timer");
    secToken.trim();
    long parsedSec = 0;
    if (!parseStrictActionInt(secToken, parsedSec, false) || parsedSec <= 0)
      return false;
    uint32_t sec = (parsedSec > (long)kMaxTimerSeconds) ? kMaxTimerSeconds
                                                        : (uint32_t)parsedSec;
    lbl = sanitizeActionText(lbl, kMaxTimerLabelChars);
    if (!lbl.length())
      lbl = "Timer";
    startRobotTimer(sec, lbl);
    addTerminalLog("[ACTION] Timer set for " + String(sec) + "s (" + lbl + ")");
    return true;
  }

  // 4b. VOICE REMINDER ACTION ([ACTION: reminder HH:MM LABEL] or [+SECS LABEL] or cancel)
  if (actionType == "reminder" || actionType == "remind") {
    if (param == "cancel" || param == "stop" || param == "clear" ||
        param == "dismiss") {
      cancelAllReminders();
      return true;
    }
    int pSpace = param.indexOf(' ');
    String timeTok = (pSpace > 0) ? param.substring(0, pSpace) : param;
    String lbl = (pSpace > 0) ? param.substring(pSpace + 1) : String("Reminder");
    timeTok.trim();
    lbl.trim();
    if (!lbl.length())
      lbl = "Reminder";
    if (timeTok.startsWith("+") || timeTok.startsWith("*")) {
      bool recurring = timeTok.startsWith("*");
      long sec = 0;
      if (parseStrictActionInt(timeTok.substring(1), sec, false) && sec > 0) {
        bool ok = addReminderInSeconds((uint32_t)sec, lbl, recurring ? (uint32_t)sec : 0);
        if (ok) {
          addTerminalLog("[ACTION] Reminder " + timeTok + "s: " + lbl);
        }
        return ok;
      }
      return false;
    }
    int colon = timeTok.indexOf(':');
    if (colon > 0) {
      long hh = -1, mm = -1;
      if (parseStrictActionInt(timeTok.substring(0, colon), hh, true) &&
          parseStrictActionInt(timeTok.substring(colon + 1), mm, true) &&
          hh >= 0 && hh <= 23 && mm >= 0 && mm <= 59) {
        bool ok = addReminderAtClockTime((uint8_t)hh, (uint8_t)mm, lbl);
        if (ok) {
          addTerminalLog("[ACTION] Reminder set " + timeTok + ": " + lbl);
        }
        return ok;
      }
    }
    return false;
  }

  // 5. MARQUEE / BANNER SCROLL
  if (actionType == "marquee" || actionType == "banner" ||
      actionType == "text") {
    String cleanBanner = sanitizeActionText(param, kMaxBannerChars);
    if (cleanBanner.length() > 0) {
      {
        DisplayLockGuard lock(150);
        if (!lock.locked())
          return false;
        bannerText = cleanBanner;
        bannerScrollX = SCREEN_WIDTH + 10;
        bannerLoops = 0;
        bannerActive = true;
      }
      if (!s_deferSoundActions)
        soundPetSparkle();
      addTerminalLog("[ACTION] Marquee banner: \"" + cleanBanner + "\"");
      return true;
    }
    return false;
  }

  // 6. SLEEP MODE
  if (actionType == "sleep" || actionType == "night") {
    if (kiwiIsOutputting() || busyProcessing) {
      pendingSleepAction = true;
      Serial.println("[ACTION] Speech in progress -> Queuing sleep action "
                     "until speech ends");
      return true;
    }
    triggerPendingSleepAction();
    return true;
  }

  // 7. WAKE UP
  if (actionType == "wake" || actionType == "morning") {
    wakeKiwiFromSleep(true, CIRCADIAN_TEMP_WAKE_MS, true);
    addTerminalLog("[ACTION] Woke up from Sleep Mode");
    return true;
  }

  // 7a. LIVING-PET IDLE CAMEO ([ACTION: chai|cookie|sneeze|bubble|book|lofi|stretch])
  if (tryTriggerCameoByName(actionType, !s_deferSoundActions)) {
    addTerminalLog("[ACTION] Triggered cameo: " + actionType);
    return true;
  }

  // 7b. HOST PC / LAPTOP USB HID CONTROL ([ACTION: pc sleep/wake/lock/play/next/prev/mute/vol_up/vol_dn])
  if (actionType == "pc" || actionType == "laptop" ||
      actionType == "computer") {
    String qLow = lastTranscribedQuestion;
    qLow.toLowerCase();
    bool hasPcTarget =
        hasWord(qLow, {"pc", "laptop", "computer", "desktop", "system",
                       "windows", "mac", "screen"}) ||
        hasAny(qLow, {"लैपटॉप", "कंप्यूटर", "पीसी"});
    String pLow = param;
    pLow.toLowerCase();
    pLow.trim();
    bool isLockOrSleep = (pLow == "lock" || pLow == "sleep");
    bool hasExplicitCmd =
        hasWord(qLow, {"lock", "sleep", "wake", "play", "pause", "next",
                       "prev", "previous", "mute", "unmute", "volume", "vol"}) ||
        hasAny(qLow, {"लॉक", "स्लीप", "बंद"});
    if (!hasPcTarget && !(isLockOrSleep ? false : hasExplicitCmd)) {
      addTerminalLog("[ACTION] Blocked unrequested PC HID '" + param + "'");
      return false;
    }
    if (isLockOrSleep && !hasPcTarget && !hasWord(qLow, {"lock", "sleep"}) &&
        !hasAny(qLow, {"लॉक", "स्लीप"})) {
      addTerminalLog("[ACTION] Blocked unrequested PC lock/sleep '" + param + "'");
      return false;
    }
    bool ok = executeUsbPcAction(param);
    addTerminalLog("[ACTION] PC HID '" + param + "': " + String(ok ? "OK" : "FAIL"));
    return ok;
  }

  // 7c. LAPTOP MUSIC RELAY STREAM ([ACTION: music <song name>])
  if (actionType == "music" || actionType == "song") {
    String q = param;
    q.trim();
    if (q == "stop" || q == "off") {
      stopMusicStream();
      return true;
    }
    KIWI_NORMALIZE_CMD_QUERY(lastTranscribedQuestion, qUser)
    KIWI_NORMALIZE_CMD_QUERY(q, qParam)
    if (!hasExplicitMusicKeyword(qUser) &&
        (isSpokenRecitationOrStoryQuery(qUser) ||
         isSpokenRecitationOrStoryQuery(qParam))) {
      addTerminalLog("[ACTION] Ignored music action for recitation/story query: " + q);
      return false;
    }
    if (q.length() > 0 && isMusicBridgeConfigured()) {
      bool ok = streamMusicFromBridge(q);
      addTerminalLog("[ACTION] Music stream '" + q + "': " + String(ok ? "OK" : "FAIL"));
      return ok;
    }
    return false;
  }

  // 8. WEATHER DISPLAY (non-blocking screen activation without duplicate speech)
  if (actionType == "weather" || actionType == "forecast") {
    showClockScreen = false;
    clockScreenUntil.store(0);
    showWeatherScreen = true;
    weatherScreenUntil.store(millis() + 8000UL);
    updateDisplayBrightnessMode();
    if (shouldRefreshWeather(15UL * 60UL * 1000UL)) {
      fetchWeatherAsync();
    }
    if (!s_deferSoundActions)
      soundWeather();
    addTerminalLog("[ACTION] Displayed weather");
    return true;
  }

  // 9. TIME / CLOCK DISPLAY (non-blocking screen activation without duplicate speech)
  if (actionType == "time" || actionType == "clock") {
    showWeatherScreen = false;
    weatherScreenUntil.store(0);
    showClockScreen = true;
    clockScreenUntil.store(millis() + 8000UL);
    updateDisplayBrightnessMode();
    if (!timeSynced && WiFi.status() == WL_CONNECTED) {
      startNtpAsync();
    }
    if (!s_deferSoundActions)
      soundClock();
    addTerminalLog("[ACTION] Displayed clock");
    return true;
  }

  // 10. SOUND FX
  if (actionType == "sound" || actionType == "sfx") {
    if (s_deferSoundActions) {
      s_deferredActionSound = param;
      addTerminalLog("[ACTION] Queued sound after speech: " + param);
    } else {
      triggerSoundByName(param);
      addTerminalLog("[ACTION] Played sound: " + param);
    }
    return true;
  }

  // 11. SHINCHAN BALLE BALLE DANCE
  if (actionType == "dance" || actionType == "shinchan" ||
      actionType == "balle") {
    return executeShinchanDanceAction();
  }

  // 12. PERSONALITY MODE SWITCH
  if (actionType == "personality" || actionType == "persona" ||
      actionType == "vibe") {
    if (param.length() > 0) {
      return applyPersonalityMode(param, true, true, true);
    }
    return false;
  }

  // 13. NEW TOPIC / CHAT HISTORY RESET
  if (actionType == "new_topic" || actionType == "reset_chat" ||
      actionType == "clear_chat") {
    clearConversationHistory();
    addTerminalLog("[ACTION] Conversation history reset");
    return true;
  }

  return false;
}

int lastActionsExecuted = 0;

// ============================================================
// SCAN, EXECUTE AND STRIP [ACTION: ...] TAGS FROM LLM
// ============================================================
static bool isExpressiveOnlyAction(const String &cmd) {
  int sp = cmd.indexOf(' ');
  String act = (sp > 0) ? cmd.substring(0, sp) : cmd;
  act.trim();
  act.toLowerCase();
  return act == "emotion" || act == "face" || act == "mood" ||
         act == "sound" || act == "sfx" || act == "chai" ||
         act == "cookie" || act == "sneeze" || act == "bubble" ||
         act == "book" || act == "lofi" || act == "stretch" ||
         act == "whistle";
}

int parseAndExecuteActions(String &text, bool expressiveOnly) {
  String queuedCmds[kMaxActionsPerTurn];
  int tagsProcessed = 0;
  while (true) {
    int start = -1;
    for (int i = 0; i < (int)text.length(); i++) {
      if (text[i] == '[') {
        int k = i + 1;
        while (k < (int)text.length() && text[k] == ' ')
          k++;
        if ((k + 7 <= (int)text.length() &&
             text.substring(k, k + 7).equalsIgnoreCase("action:")) ||
            (k + 5 <= (int)text.length() &&
             text.substring(k, k + 5).equalsIgnoreCase("mood:"))) {
          start = i;
          break;
        }
      }
    }
    if (start < 0)
      break;
    int end = text.indexOf(']', start);
    if (end < 0)
      break;

  if (tagsProcessed < kMaxActionsPerTurn) {
      int k = start + 1;
      while (k < end && text[k] == ' ')
        k++;
      if (k + 5 <= end && text.substring(k, k + 5).equalsIgnoreCase("mood:")) {
#if LLM_MOOD_JSON_TAG_ENABLED
        String moodPayload = text.substring(k + 5, end);
        moodPayload.trim();
        float mv = 0.0f, ma = 0.3f;
        if (parseMoodJsonTag(moodPayload.c_str(), mv, ma)) {
          moodSetTargetDirect(mv, ma);
        }
#endif
      } else {
        int colon = text.indexOf(':', start);
        if (colon > start && colon < end) {
          String actionCmd = text.substring(colon + 1, end);
          actionCmd.trim();
          if (actionCmd.length() > 0) {
            queuedCmds[tagsProcessed++] = actionCmd;
          }
        }
      }
    }
    text.remove(start, (end - start) + 1);
  }
  text.trim();

  // Defer [ACTION: sound ...] until after TTS completes if spoken text accompanies it
  String remainingSpeech = stripAudioCues(stripRobotTags(text));
  remainingSpeech.trim();
  s_deferSoundActions = (remainingSpeech.length() > 0);
  int actionCount = 0;
  for (int i = 0; i < tagsProcessed; i++) {
    if (expressiveOnly && !isExpressiveOnlyAction(queuedCmds[i])) {
      addTerminalLog("[ACTION] Blocked non-expressive action: " + queuedCmds[i]);
      continue;
    }
    if (executeRobotAction(queuedCmds[i])) {
      actionCount++;
    }
  }
  s_deferSoundActions = false;

  lastActionsExecuted = actionCount;
  return actionCount;
}
