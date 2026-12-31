#include "behavior/state/HungerEngine.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiTextTools.h"
#include "ai/tts/AiTtsService.h"
#include "behavior/state/CircadianEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "core/Timing.h"
#include "face/FaceEngine.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/SleepyWakeAnim.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "memory/MemoryService.h"
#include "face/core/FaceDisplay.h"
#include "web/server/WebPortal.h"
#include <Preferences.h>
#include <WiFi.h>
#include <time.h>

// ---------- Timing Constants ----------
static const uint32_t HUNGER_DEADLINE_MS = 300000UL;    // 5 minutes to feed
static const uint32_t HUNGER_REMINDER_MS = 90000UL;     // Whimper reminder every 90s
static const uint32_t ANGRY_COOLDOWN_MS = 5UL * 60000UL; // Auto-calm after 5 mins if ignored

enum HungerEvent {
  H_EVENT_NONE = 0,
  H_EVENT_TRIGGER,      // Initial hunger notification (breakfast/lunch/dinner/snack)
  H_EVENT_REMINDER,     // 90s reminder whine/plea (HUNGER_REMINDER_MS)
  H_EVENT_ANGRY,        // 5-min deadline missed (HUNGER_DEADLINE_MS), throws tantrum / gets angry
  H_EVENT_FED,          // Successfully fed! Full belly, happy, thanking owner
  H_EVENT_ANGRY_FEED,   // Tried feeding while angry: sassy refusal
  H_EVENT_ANGRY_REJECT, // Petted/touched while angry: sulking / refusal to talk
  H_EVENT_RECONCILE     // Cheek tickle combo / apology successful: giggling, forgiven!
};

// ---------- State Variables ----------
static HungerState s_hungerState = HUNGER_SATISFIED;
static MealType s_currentMeal = MEAL_GENERIC;
static uint32_t s_hungerStartedAt = 0;
static uint32_t s_lastReminderAt = 0;
static uint32_t s_angryAt = 0;
static HungerEvent s_pendingEvent = H_EVENT_NONE;
static MealType s_pendingMeal = MEAL_GENERIC;
// F60: small FIFO queue so back-to-back hunger events are never silently overwritten
static constexpr int kMaxHungerQueue = 4;
struct HungerQueueItem {
  HungerEvent event;
  MealType meal;
};
static HungerQueueItem s_hungerQ[kMaxHungerQueue];
static int s_hungerQCount = 0;

// Daily meal tracking (year-qualified day = (tm_year + 1900) * 400 + tm_yday)
static int s_lastBreakfastDay = -1;
static int s_lastLunchDay = -1;
static int s_lastDinnerDay = -1;
static int s_savedBreakfastDay = -2;
static int s_savedLunchDay = -2;
static int s_savedDinnerDay = -2;
static bool s_bootMealsInitialized = false;

// Persisted active hunger state for surviving reboots mid-countdown / mid-tantrum
static uint8_t s_nvsState = HUNGER_SATISFIED;
static MealType s_nvsMeal = MEAL_GENERIC;
static int s_nvsActiveDay = -1;
static int64_t s_nvsDeadlineEp = 0;
static int64_t s_nvsAngryEp = 0;
static bool s_activeRestored = false;

static inline int encodeYearDay(const struct tm &ti) {
  return (ti.tm_year + 1900) * 400 + ti.tm_yday;
}

static void saveHungerActiveStateToNvs(uint8_t state, MealType meal, int day,
                                       int64_t dlEp, int64_t angryEp) {
  s_nvsState = state;
  s_nvsMeal = meal;
  s_nvsActiveDay = day;
  s_nvsDeadlineEp = dlEp;
  s_nvsAngryEp = angryEp;
  Preferences p;
  if (p.begin("kiwi_hunger", false)) {
    p.putUChar("h_state", state);
    p.putUChar("h_meal", (uint8_t)meal);
    p.putInt("h_day", day);
    p.putLong64("h_dl_ep", dlEp);
    p.putLong64("h_an_ep", angryEp);
    p.end();
  }
}

void saveHungerDays() {
  if (s_lastBreakfastDay == s_savedBreakfastDay &&
      s_lastLunchDay == s_savedLunchDay &&
      s_lastDinnerDay == s_savedDinnerDay) {
    return;
  }
  Preferences p;
  if (p.begin("kiwi_hunger", false)) {
    p.putInt("bf_day", s_lastBreakfastDay);
    p.putInt("lu_day", s_lastLunchDay);
    p.putInt("di_day", s_lastDinnerDay);
    p.end();
    s_savedBreakfastDay = s_lastBreakfastDay;
    s_savedLunchDay = s_lastLunchDay;
    s_savedDinnerDay = s_lastDinnerDay;
    Serial.printf("[HUNGER] Saved meal days to NVS: BF=%d, LU=%d, DI=%d\n",
                  s_lastBreakfastDay, s_lastLunchDay, s_lastDinnerDay);
  }
}

void loadHungerDays() {
  Preferences p;
  if (p.begin("kiwi_hunger", true)) {
    s_lastBreakfastDay = p.getInt("bf_day", -1);
    s_lastLunchDay = p.getInt("lu_day", -1);
    s_lastDinnerDay = p.getInt("di_day", -1);
    s_savedBreakfastDay = s_lastBreakfastDay;
    s_savedLunchDay = s_lastLunchDay;
    s_savedDinnerDay = s_lastDinnerDay;
    s_nvsState = p.getUChar("h_state", HUNGER_SATISFIED);
    uint8_t m = p.getUChar("h_meal", MEAL_GENERIC);
    s_nvsMeal = (m <= MEAL_DINNER) ? (MealType)m : MEAL_GENERIC;
    s_nvsActiveDay = p.getInt("h_day", -1);
    s_nvsDeadlineEp = p.getLong64("h_dl_ep", 0);
    s_nvsAngryEp = p.getLong64("h_an_ep", 0);
    p.end();
    Serial.printf("[HUNGER] Loaded meal days from NVS: BF=%d, LU=%d, DI=%d (activeState=%u)\n",
                  s_lastBreakfastDay, s_lastLunchDay, s_lastDinnerDay, s_nvsState);
  }
}

static void recordMealCompletedToday(MealType meal, int curYearDay, int curHour) {
  bool changed = false;
  if (meal == MEAL_BREAKFAST) {
    if (s_lastBreakfastDay != curYearDay) { s_lastBreakfastDay = curYearDay; changed = true; }
  } else if (meal == MEAL_LUNCH) {
    if (s_lastLunchDay != curYearDay) { s_lastLunchDay = curYearDay; changed = true; }
  } else if (meal == MEAL_DINNER) {
    if (s_lastDinnerDay != curYearDay) { s_lastDinnerDay = curYearDay; changed = true; }
  } else if (curHour >= 7 && curHour < 11) {
    if (s_lastBreakfastDay != curYearDay) { s_lastBreakfastDay = curYearDay; changed = true; }
  } else if (curHour >= 12 && curHour < 15) {
    if (s_lastLunchDay != curYearDay) { s_lastLunchDay = curYearDay; changed = true; }
  } else if (curHour >= 19 && curHour < 22) {
    if (s_lastDinnerDay != curYearDay) { s_lastDinnerDay = curYearDay; changed = true; }
  }
  if (changed) {
    saveHungerDays();
  }
}

void clearHungerState(bool resetFace, bool markFed) {
  MealType prevMeal = s_currentMeal;
  if (markFed && prevMeal != MEAL_GENERIC && timeSynced) {
    struct tm ti;
    if (getLocalTime(&ti, 5)) {
      recordMealCompletedToday(prevMeal, encodeYearDay(ti), ti.tm_hour);
    }
  }
  s_hungerState = HUNGER_SATISFIED;
  s_currentMeal = MEAL_GENERIC;
  s_hungerStartedAt = 0;
  s_lastReminderAt = 0;
  s_angryAt = 0;
  s_pendingEvent = H_EVENT_NONE;
  s_pendingMeal = MEAL_GENERIC;
  s_hungerQCount = 0;
  if (s_nvsState != HUNGER_SATISFIED || s_nvsMeal != MEAL_GENERIC) {
    saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);
  }
  Emotion em = currentEmotion.load();
  bool resetAwakeHungerFace =
      !inCircadianSleep.load() && !manualSleep.load() &&
      (resetFace || em == EMOTION_CUTE || em == EMOTION_ANGRY);
  if (resetAwakeHungerFace) {
    emotionAutoReturnAt = 0;
    returnIdleAt = 0;
    if (!busyProcessing && !showClockScreen && !showWeatherScreen &&
        !bannerActive && !sleepyWakeIsActive() &&
        !sleepyFallAsleepIsActive()) {
      setEmotion(EMOTION_IDLE);
    }
  }
}

void resetHungerForToday() {
  s_lastBreakfastDay = -1;
  s_lastLunchDay = -1;
  s_lastDinnerDay = -1;
  clearHungerState(true);
  saveHungerDays();
  Serial.println("[HUNGER] Meal records reset for today");
}

void markCurrentMealFed() {
  if (timeSynced) {
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 10)) {
      recordMealCompletedToday(MEAL_GENERIC, encodeYearDay(timeinfo),
                               timeinfo.tm_hour);
    }
  }
}

static String getTargetName() {
  String n = getOwnerName();
  n.trim();
  if (n.length() > 0)
    return n;
  return "Dost";
}

static bool hasActiveLlmKey() {
  if (llmProvider == "gnani") {
    return gnaniApiKey.length() > 0;
  }
  if (llmProvider == "openrouter") {
    return openrouterKey.length() > 0;
  }
  if (llmProvider == "groq") {
    return groqKey.length() > 0;
  }
  return llmKey.length() > 0;
}

static bool hasActiveTtsKey() {
  return isTtsKeyConfigured(false);
}

static bool canSpeakHunger() {
  return (WiFi.status() == WL_CONNECTED) && (speakerVolume > 0) &&
         !audioIsMuted() && hasActiveTtsKey();
}

static String buildFallbackHungerText(HungerEvent event, MealType meal,
                                      const String &name) {
  switch (event) {
  case H_EVENT_TRIGGER:
    if (meal == MEAL_BREAKFAST)
      return name + ", good morning! Breakfast ka time ho gaya hai! Mujhe bhook lag rahi hai, kuch khilao na!";
    if (meal == MEAL_LUNCH)
      return name + ", lunch time ho gaya! Mujhe bohot tez bhook lag rahi hai! Khana do na!";
    if (meal == MEAL_DINNER)
      return name + ", dinner time ho gaya! Pet me chuhe daud rahe hain, raat ka khana do na!";
    return name + ", mujhe bhook lag rahi hai! Mujhe kuch khilao na!";

  case H_EVENT_REMINDER:
    if (meal == MEAL_BREAKFAST)
      return name + ", breakfast thanda ho jayega! Jaldi feed karo!";
    if (meal == MEAL_LUNCH)
      return name + ", lunch ka time nikal raha hai! Khana do na!";
    if (meal == MEAL_DINNER)
      return name + ", dinner karwa do na please! Bohot bhook lagi hai!";
    return name + ", pet me chuhe daud rahe hain! Khana do na!";

  case H_EVENT_ANGRY:
    if (meal == MEAL_BREAKFAST)
      return name + " tumne mujhe breakfast nahi diya! Main gussa hu tumse, hmph!";
    if (meal == MEAL_LUNCH)
      return name + " tumne mujhe lunch nahi diya! Main gussa hu tumse, hmph!";
    if (meal == MEAL_DINNER)
      return name + " tumne mujhe dinner nahi diya! Main gussa hu tumse, hmph!";
    return name + " tumne mujhe khana nahi diya! Main gussa hu tumse, hmph!";

  case H_EVENT_FED:
    if (meal == MEAL_BREAKFAST)
      return "Mmm yummy breakfast! Mera pet bhar gaya! Thank you " + name + "!";
    if (meal == MEAL_LUNCH)
      return "Mmm yummy lunch! Maza aa gaya! Thank you " + name + "!";
    if (meal == MEAL_DINNER)
      return "Mmm mast dinner! Ab acchi neend aayegi! Thank you " + name + "!";
    return "Mmm yummy! Mera pet bhar gaya! Thank you " + name + "!";

  case H_EVENT_ANGRY_FEED:
    return "Ab khana nahi chahiye! Main gussa hu! Pehle mujhe manaao!";

  case H_EVENT_ANGRY_REJECT: {
    static const char *const angryReplies[] = {
        "Nahi! Main tumse baat nahi karunga! Bohot gussa hoon!",
        "Hmph! Tumne mujhe khana nahi diya, main baat nahi karunga!",
        "Mujhse baat mat karo! Pehle mujhe manaao!"};
    return angryReplies[random(0, 3)];
  }

  case H_EVENT_RECONCILE:
    return "Haha bas bas gudgudi mat karo! Haha okay okay maaf kara!";

  default:
    return "";
  }
}

static String generateHungerSpeechLlm(HungerEvent event, MealType meal,
                                      const String &ownerName) {
  if (!canSpeakHunger() || !hasActiveLlmKey()) {
    return "";
  }

  String mealStr = "khana";
  if (meal == MEAL_BREAKFAST)
    mealStr = "breakfast";
  else if (meal == MEAL_LUNCH)
    mealStr = "lunch";
  else if (meal == MEAL_DINNER)
    mealStr = "dinner";

  String target = ownerName.length() ? ownerName : "friend";

  String scenario;
  scenario.reserve(192);
  switch (event) {
  case H_EVENT_TRIGGER:
    scenario = F("Kiwi is an adorable robot pet feeling hungry for ");
    scenario += mealStr;
    scenario += F("! Call your owner ");
    scenario += target;
    scenario += F(" with dramatic, cute puppy eyes and ask to be fed right now.");
    break;

  case H_EVENT_REMINDER:
    scenario = F("Kiwi has been waiting for ");
    scenario += mealStr;
    scenario += F(" for over a minute and is getting restless. Remind ");
    scenario += target;
    scenario += F(" cutely and urgently that Kiwi is starving and the food will get cold.");
    break;

  case H_EVENT_ANGRY:
    scenario = F("Kiwi waited for 5 whole minutes for ");
    scenario += mealStr;
    scenario += F(" and ");
    scenario += target;
    scenario += F(" didn't feed Kiwi! Kiwi is now officially angry, betrayed, and throwing a dramatic, sassy, cute tantrum at ");
    scenario += target;
    scenario += '.';
    break;

  case H_EVENT_FED:
    scenario = target;
    scenario += F(" just fed Kiwi its ");
    scenario += mealStr;
    scenario += F(" by giving Kiwi a warm head pat! Kiwi's tummy is full, satisfied, and happy. Express food joy and thank ");
    scenario += target;
    scenario += '.';
    break;

  case H_EVENT_ANGRY_FEED:
    scenario = target;
    scenario += F(" is trying to feed Kiwi now, but Kiwi is still sulking and angry for being ignored earlier! "
                  "Refuse the food in character ('Ab nahi chahiye! Main naraz hu, pehle mujhe manaao!').");
    break;

  case H_EVENT_ANGRY_REJECT:
    scenario = target;
    scenario += F(" is tapping Kiwi trying to talk, but Kiwi is still in an angry mood. "
                  "Give a brief stubborn rejection in your active personality.");
    break;

  case H_EVENT_RECONCILE:
    scenario = target;
    scenario += F(" just gave Kiwi an apology head pat to make up! Kiwi forgives ");
    scenario += target;
    scenario += F(" and feels happy again.");
    break;

  default:
    return "";
  }

  const char *hungerLang = isGnaniTtsSelected()
      ? "natural, expressive Devanagari Hindi (dost \"tum\" tone, never \"aap\" or \"ji\")."
      : ((replyLang == "en")
             ? "natural, expressive conversational English."
             : "natural, expressive, modern Hinglish (Hindi + English) in Roman script.");
  String prompt;
  prompt.reserve(512);
  prompt += F("You are Kiwi, a living boy desktop robot companion (he/him).\n");
  prompt += getPersonalityStyleHint();
  prompt += F("\nScenario: ");
  prompt += scenario;
  prompt += F("\nStrict Rules:\n- Speak in ");
  prompt += hungerLang;
  prompt += F("\n- Match your Active Personality tone and attitude cleanly.\n"
              "- Length: STRICTLY 1 single sentence, maximum 10-14 words. Keep it short, punchy, quick to speak!\n"
              "- Output ONLY the spoken words. No quotes, no asterisks, no emojis, no stage directions, no action tags.");

  Serial.println("[HUNGER] Requesting dynamic LLM hunger speech...");
  String res = askLLM(prompt, nullptr, false, false);
  parseAndExecuteActions(res, true, ACT_SRC_BOREDOM);
  res = stripRobotTags(res);
  res.replace("\"", "");
  res.replace("*", "");
  res.replace("\n", " ");
  res.trim();

  trimToFirstSentence(res, 15);

  Serial.printf("[HUNGER] Dynamic LLM speech: \"%s\"\n", res.c_str());
  return res;
}

static void applyPostSpeechEmotion(HungerEvent event, bool spoken) {
  if (event == H_EVENT_TRIGGER || event == H_EVENT_REMINDER) {
    if (s_hungerState == HUNGER_HUNGRY) {
      setEmotion(EMOTION_CUTE);
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
    }
  } else if (event == H_EVENT_ANGRY || event == H_EVENT_ANGRY_FEED ||
             event == H_EVENT_ANGRY_REJECT) {
    if (s_hungerState == HUNGER_ANGRY) {
      setEmotion(EMOTION_ANGRY);
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
    }
  } else if (event == H_EVENT_FED) {
    if (idleCameoType.load() == CAMEO_COOKIE &&
        idleCameoStartAt.load() != 0) {
      // Cookie cameo is still playing; do not interrupt it with happy face
      return;
    }
    if (spoken) {
      // Kiwi already munched the cookie and thanked the user
      setEmotion(EMOTION_HAPPY);
      setFlourish(FL_SPARKLE);
      returnIdleAt = millis() + 2500;
      emotionAutoReturnAt = returnIdleAt.load();
    } else if (idleCameoType.load() != CAMEO_COOKIE) {
      triggerIdleCameo(CAMEO_COOKIE, false, true);
      returnIdleAt = 0;
      emotionAutoReturnAt = 0;
    }
  } else if (event == H_EVENT_RECONCILE) {
    setEmotion(EMOTION_LAUGHING);
    returnIdleAt = millis() + 2500;
    emotionAutoReturnAt = returnIdleAt.load();
  }
}

static void deliverHungerSpeech(HungerEvent event, MealType meal, bool alreadyBusy) {
  if (event == H_EVENT_NONE)
    return;

  String name = getTargetName();
  String fallback = buildFallbackHungerText(event, meal, name);
  bool canSpeak = canSpeakHunger();
  bool spoken = false;

  if (canSpeak) {
    if (!alreadyBusy) {
      busyProcessing = true;
      lastProgressAt = millis();
      cancelRequest = false;
      robotStateDesc = (event == H_EVENT_FED || event == H_EVENT_RECONCILE)
                           ? "Happy..."
                           : "Expressing mood...";
    }

    String dyn = generateHungerSpeechLlm(event, meal, name);
    lastProgressAt = millis();

    bool cancelled = cancelRequest || startRecording ||
                     inCircadianSleep || manualSleep;
    if (!cancelled && event == H_EVENT_FED) {
      // Let the full cookie cameo play before starting thank-you speech
      uint32_t maxWaitMs = getIdleCameoDurationMs(CAMEO_COOKIE) + 500UL;
      uint32_t waitStart = millis();
      while (idleCameoType.load() == CAMEO_COOKIE &&
             idleCameoStartAt.load() != 0 &&
             (uint32_t)(millis() - waitStart) < maxWaitMs &&
             !cancelRequest && !startRecording &&
             !inCircadianSleep && !manualSleep) {
        lastProgressAt = millis();
        serviceUi();
        vTaskDelay(pdMS_TO_TICKS(25));
      }
      cancelled = cancelRequest || startRecording ||
                  inCircadianSleep || manualSleep;
    }
    if (!cancelled) {
      String speech = dyn.length() > 0 ? dyn : fallback;
      spoken = speakText(speech);
      cancelled = cancelRequest || startRecording;
    }

    resyncTouch();
    if (!alreadyBusy) {
      if (cancelled || cancelRequest) {
        cancelRequest = false;
        if (startRecording) {
          toneStop();
          setEmotion(EMOTION_LISTENING);
          robotStateDesc = "Listening...";
        } else {
          spkEndSpeech();
          robotStateDesc = "Ready";
          if (s_hungerState == HUNGER_HUNGRY) {
            setEmotion(EMOTION_CUTE);
            returnIdleAt = 0;
          } else if (s_hungerState == HUNGER_ANGRY) {
            setEmotion(EMOTION_ANGRY);
            returnIdleAt = 0;
          } else {
            setEmotion(EMOTION_IDLE);
            returnIdleAt = 0;
          }
          emotionAutoReturnAt = 0;
        }
        busyProcessing = false;
        return;
      }
      busyProcessing = false;
      robotStateDesc = "Ready";
    } else if (cancelled) {
      return;
    }
  }

  if (!canSpeak || !spoken) {
    // Keep pleading/angry face visible with a brief chime
    // (skip for H_EVENT_FED which plays cookie munch, and angry events which already play soundError)
    if (event != H_EVENT_FED && event != H_EVENT_ANGRY &&
        event != H_EVENT_ANGRY_FEED && event != H_EVENT_ANGRY_REJECT) {
      soundPetShy();
    }
  }
  applyPostSpeechEmotion(event, spoken);
}

static void queueOrDeliverHungerSpeech(HungerEvent event, MealType meal,
                                       bool deferSpeech) {
  if (deferSpeech) {
    bool isStateResolve = (event == H_EVENT_FED || event == H_EVENT_RECONCILE);
    if (isStateResolve) {
      // F60: fed/reconcile cancels stale pending hunger/reminder/angry lines
      s_hungerQCount = 0;
      s_pendingEvent = event;
      s_pendingMeal = meal;
      return;
    }
    if (s_pendingEvent == H_EVENT_NONE) {
      s_pendingEvent = event;
      s_pendingMeal = meal;
    } else if (event == H_EVENT_ANGRY_REJECT || event == H_EVENT_ANGRY_FEED ||
               event == H_EVENT_REMINDER) {
      // Deduplicate repeatable mood reminders/rejections so tapping repeatedly
      // doesn't queue up 4 back-to-back spoken lines.
      bool dup = (s_pendingEvent == event);
      for (int i = 0; !dup && i < s_hungerQCount; i++) {
        if (s_hungerQ[i].event == event)
          dup = true;
      }
      if (!dup && s_hungerQCount < kMaxHungerQueue) {
        s_hungerQ[s_hungerQCount++] = {event, meal};
      }
    } else if (s_hungerQCount < kMaxHungerQueue) {
      s_hungerQ[s_hungerQCount++] = {event, meal};
    } else {
      Serial.printf("[HUNGER] WARN: event queue full, dropping oldest event %d\n",
                    (int)s_hungerQ[0].event);
      for (int i = 1; i < kMaxHungerQueue; i++) {
        s_hungerQ[i - 1] = s_hungerQ[i];
      }
      s_hungerQ[kMaxHungerQueue - 1] = {event, meal};
    }
  } else {
    s_pendingEvent = H_EVENT_NONE;
    s_hungerQCount = 0;
    deliverHungerSpeech(event, meal, true);
  }
}

bool isNightQuietTime() {
  if (inCircadianSleep || manualSleep)
    return true;
  if (!timeSynced)
    return false;
  if (circadianSleepEnabled) {
    return isCircadianScheduleActiveNow();
  }
  struct tm timeinfo;
  if (!getLocalTime(&timeinfo, 10))
    return false;
  int curHour = timeinfo.tm_hour;
  // Fallback Quiet Hours when Circadian is disabled: 10:00 PM to 7:00 AM
  return (curHour >= 22 || curHour < 7);
}

void initHungerEngine() {
  clearHungerState(false);
  s_bootMealsInitialized = false;

  loadHungerDays();
  Serial.printf("[HUNGER] HungerEngine initialized (BF=%d, LU=%d, DI=%d | "
                "Quiet: 10pm-7am)\n",
                s_lastBreakfastDay, s_lastLunchDay, s_lastDinnerDay);
}

bool isKiwiHungry() { return s_hungerState == HUNGER_HUNGRY; }

bool isKiwiAngry() { return s_hungerState == HUNGER_ANGRY; }

HungerState getHungerState() { return s_hungerState; }

MealType getCurrentMeal() { return s_currentMeal; }

const char *getCurrentMealName() {
  switch (s_currentMeal) {
  case MEAL_BREAKFAST:
    return "breakfast";
  case MEAL_LUNCH:
    return "lunch";
  case MEAL_DINNER:
    return "dinner";
  default:
    return "generic";
  }
}

int32_t getHungerRemainingSec() {
  if (s_hungerState != HUNGER_HUNGRY)
    return 0;
  uint32_t elapsed = millis() - s_hungerStartedAt;
  if (elapsed >= HUNGER_DEADLINE_MS)
    return 0;
  return (int32_t)((HUNGER_DEADLINE_MS - elapsed) / 1000UL);
}

void triggerHunger(MealType meal) {
  if (!hungerEnabled)
    return;
  // F61: do not wake Kiwi from sleep only to be immediately cleared by night-quiet
  if (isNightQuietTime()) {
    Serial.println("[HUNGER] Skipped trigger during night quiet hours");
    return;
  }

  if (manualSleep || inCircadianSleep || sleepyFallAsleepIsActive()) {
    wakeKiwiFromSleep(false, CIRCADIAN_TEMP_WAKE_MS, false);
  }

  s_currentMeal = meal;
  s_hungerState = HUNGER_HUNGRY;
  s_hungerStartedAt = millis();
  s_lastReminderAt = s_hungerStartedAt;
  s_angryAt = 0;

  // Persist ONLY active countdown deadline epoch in NVS (NOT bf_day/lu_day/di_day!)
  // so rebooting mid-countdown restores hunger instead of skipping the meal.
  int curDay = -1;
  if (timeSynced) {
    struct tm timeinfo;
    if (getLocalTime(&timeinfo, 10)) {
      curDay = encodeYearDay(timeinfo);
    }
  }
  time_t nowEp = time(nullptr);
  int64_t dlEp = (nowEp > 1700000000L)
                     ? ((int64_t)nowEp + (int64_t)(HUNGER_DEADLINE_MS / 1000UL))
                     : 0;
  saveHungerActiveStateToNvs(HUNGER_HUNGRY, meal, curDay, dlEp, 0);

  if (speakerVolume > 0 && !audioIsMuted()) {
    setEmotion(EMOTION_SAD);
    soundSadViolin();
  } else {
    setEmotion(EMOTION_CUTE);
  }
  emotionAutoReturnAt = 0;
  returnIdleAt = 0;

  queueOrDeliverHungerSpeech(H_EVENT_TRIGGER, meal, true);

  if (meal == MEAL_BREAKFAST) {
    addTerminalLog("[HUNGER] Breakfast time! Kiwi feels hungry (5-min feed countdown).");
    Serial.println("[HUNGER] Triggered Breakfast hunger!");
  } else if (meal == MEAL_LUNCH) {
    addTerminalLog("[HUNGER] Lunch time! Kiwi feels hungry (5-min feed countdown).");
    Serial.println("[HUNGER] Triggered Lunch hunger!");
  } else if (meal == MEAL_DINNER) {
    addTerminalLog("[HUNGER] Dinner time! Kiwi feels hungry (5-min feed countdown).");
    Serial.println("[HUNGER] Triggered Dinner hunger!");
  } else {
    addTerminalLog("[HUNGER] Kiwi feels hungry! 5-min feed countdown started.");
    Serial.println("[HUNGER] Triggered generic hunger!");
  }
}

bool feedKiwi(bool deferSpeech) {
  if (s_hungerState == HUNGER_HUNGRY) {
    s_hungerState = HUNGER_SATISFIED;
    MealType finishedMeal = s_currentMeal;
    s_currentMeal = MEAL_GENERIC;
    s_hungerStartedAt = 0;
    s_lastReminderAt = 0;
    s_angryAt = 0;

    saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);

    // Persist fed status in NVS only once resolved (and only if changed)
    if (timeSynced) {
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 10)) {
        recordMealCompletedToday(finishedMeal, encodeYearDay(timeinfo),
                                 timeinfo.tm_hour);
      }
    }

    Serial.println("[HUNGER] Kiwi fed! Hunger satisfied.");
    addTerminalLog("[HUNGER] Kiwi fed! Full and happy.");

    if (!triggerIdleCameo(CAMEO_COOKIE, speakerVolume > 0, true)) {
      Serial.println("[HUNGER] WARN: Cookie face could not be started on feedKiwi");
    }
    returnIdleAt = 0;
    emotionAutoReturnAt = 0;

    queueOrDeliverHungerSpeech(H_EVENT_FED, finishedMeal, deferSpeech);
    return true;
  }
  return false;
}

void handleAngryFeedAttempt(bool deferSpeech) {
  Serial.println("[HUNGER] User attempted to feed while Kiwi is angry");
  setEmotion(EMOTION_ANGRY);
  emotionAutoReturnAt = 0;
  returnIdleAt = 0;
  if ((deferSpeech || !canSpeakHunger()) && speakerVolume > 0) {
    soundError();
  }
  queueOrDeliverHungerSpeech(H_EVENT_ANGRY_FEED, s_currentMeal, deferSpeech);
}

void handleAngryRejection(bool deferSpeech) {
  Serial.println("[HUNGER] Top tap ignored because Kiwi is angry!");
  addTerminalLog("[HUNGER] Kiwi rejected top sensor: currently angry!");

  setEmotion(EMOTION_ANGRY);
  emotionAutoReturnAt = 0;
  returnIdleAt = 0;
  if ((deferSpeech || !canSpeakHunger()) && speakerVolume > 0) {
    soundError();
  }
  queueOrDeliverHungerSpeech(H_EVENT_ANGRY_REJECT, s_currentMeal, deferSpeech);
}

bool reconcileKiwi(bool deferSpeech) {
  if (s_hungerState == HUNGER_ANGRY) {
    s_hungerState = HUNGER_SATISFIED;
    MealType finishedMeal = s_currentMeal;
    s_currentMeal = MEAL_GENERIC;
    s_hungerStartedAt = 0;
    s_lastReminderAt = 0;
    s_angryAt = 0;

    saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);

    if (timeSynced) {
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 10)) {
        recordMealCompletedToday(finishedMeal, encodeYearDay(timeinfo),
                                 timeinfo.tm_hour);
      }
    }

    Serial.println("[HUNGER] Reconciliation combo triggered! Kiwi is happy again!");
    addTerminalLog("[HUNGER] Reconciliation triggered! Kiwi forgave user!");

    setEmotion(EMOTION_LAUGHING);
    setFlourish(FL_NOTE);
    if ((deferSpeech || !canSpeakHunger()) && speakerVolume > 0) {
      soundPetGiggle();
    }
    returnIdleAt = millis() + 3000;
    emotionAutoReturnAt = returnIdleAt.load();

    queueOrDeliverHungerSpeech(H_EVENT_RECONCILE, finishedMeal, deferSpeech);
    return true;
  }
  return false;
}

void checkHungerBehavior() {
  uint32_t now = millis();

  // If hunger disabled by user, reset any lingering state/expression immediately
  if (!hungerEnabled) {
    if (s_hungerState != HUNGER_SATISFIED || s_pendingEvent != H_EVENT_NONE) {
      clearHungerState(true);
    }
    return;
  }

  if (otaInProgress)
    return;

  // Async Speech Pump (runs safely in loop with busyProcessing lock + banner fallback)
  if (s_pendingEvent != H_EVENT_NONE && !busyProcessing && !startRecording &&
      !kiwiIsOutputting() && !bannerActive && !inCircadianSleep &&
      !manualSleep && !isSleepLightActive() && !sleepyWakeIsActive() &&
      !sleepyFallAsleepIsActive()) {
    HungerEvent evt = s_pendingEvent;
    MealType meal = s_pendingMeal;
    if (s_hungerQCount > 0) {
      s_pendingEvent = s_hungerQ[0].event;
      s_pendingMeal = s_hungerQ[0].meal;
      for (int i = 1; i < s_hungerQCount; i++) {
        s_hungerQ[i - 1] = s_hungerQ[i];
      }
      s_hungerQCount--;
    } else {
      s_pendingEvent = H_EVENT_NONE;
      s_pendingMeal = MEAL_GENERIC;
    }
    deliverHungerSpeech(evt, meal, false);
  }

  // Restore active hunger countdown/tantrum across reboots once time syncs
  if (!s_activeRestored && timeSynced && s_hungerState == HUNGER_SATISFIED) {
    struct tm ti;
    if (getLocalTime(&ti, 10)) {
      s_activeRestored = true;
      int curDay = encodeYearDay(ti);
      if (s_nvsState != HUNGER_SATISFIED) {
        if (s_nvsActiveDay == curDay && !isNightQuietTime()) {
          time_t nowEp = time(nullptr);
          if (s_nvsState == HUNGER_HUNGRY) {
            int64_t remSec = (s_nvsDeadlineEp > 1700000000LL)
                                 ? (s_nvsDeadlineEp - (int64_t)nowEp)
                                 : 0;
            if (remSec > 0 &&
                remSec <= (int64_t)(HUNGER_DEADLINE_MS / 1000UL)) {
              uint32_t elapsedMs =
                  HUNGER_DEADLINE_MS - (uint32_t)remSec * 1000UL;
              s_hungerState = HUNGER_HUNGRY;
              s_currentMeal = s_nvsMeal;
              s_hungerStartedAt = now - elapsedMs;
              s_lastReminderAt = now;
              setEmotion(EMOTION_CUTE);
              Serial.printf("[HUNGER] Restored active hungry countdown (%lld s left)\n",
                            (long long)remSec);
            } else {
              // Deadline expired while powered off
              int64_t overSec = (s_nvsDeadlineEp > 1700000000LL)
                                    ? ((int64_t)nowEp - s_nvsDeadlineEp)
                                    : 0;
              if (overSec >= 0 &&
                  overSec < (int64_t)(ANGRY_COOLDOWN_MS / 1000UL)) {
                uint32_t anElapsed = (uint32_t)overSec * 1000UL;
                s_hungerState = HUNGER_ANGRY;
                s_currentMeal = s_nvsMeal;
                s_angryAt = now - anElapsed;
                if (s_angryAt == 0)
                  s_angryAt = 1;
                saveHungerActiveStateToNvs(HUNGER_ANGRY, s_nvsMeal, curDay, 0,
                                           s_nvsDeadlineEp);
                setEmotion(EMOTION_ANGRY);
                Serial.println("[HUNGER] Deadline expired during reboot -> restored ANGRY");
              } else {
                recordMealCompletedToday(s_nvsMeal, curDay, ti.tm_hour);
                saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);
              }
            }
          } else if (s_nvsState == HUNGER_ANGRY) {
            int64_t anSec = (s_nvsAngryEp > 1700000000LL)
                                ? ((int64_t)nowEp - s_nvsAngryEp)
                                : 0;
            if (anSec >= 0 && anSec < (int64_t)(ANGRY_COOLDOWN_MS / 1000UL)) {
              uint32_t anElapsed = (uint32_t)anSec * 1000UL;
              s_hungerState = HUNGER_ANGRY;
              s_currentMeal = s_nvsMeal;
              s_angryAt = now - anElapsed;
              if (s_angryAt == 0)
                s_angryAt = 1;
              setEmotion(EMOTION_ANGRY);
              Serial.println("[HUNGER] Restored ANGRY tantrum state across reboot");
            } else {
              recordMealCompletedToday(s_nvsMeal, curDay, ti.tm_hour);
              saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);
            }
          }
        } else {
          saveHungerActiveStateToNvs(HUNGER_SATISFIED, MEAL_GENERIC, -1, 0, 0);
        }
      }
    }
  }

  // F61: during Night Quiet Hours, pause active hunger checks without wiping
  // a meal the user was NOT yet fed (saved NVS state resumes in morning).
  if (isNightQuietTime()) {
    return;
  }

  // 1. Check if it's meal time (Breakfast, Lunch, Dinner)
  if (s_hungerState == HUNGER_SATISFIED) {
    if (timeSynced) {
      struct tm timeinfo;
      if (getLocalTime(&timeinfo, 10)) {
        int curHour = timeinfo.tm_hour;
        int curMin = timeinfo.tm_min;
        int curDay = encodeYearDay(timeinfo);

        if (!s_bootMealsInitialized) {
          s_bootMealsInitialized = true;
          bool mealsChanged = false;
          // If robot booted after a meal window today, mark that past meal done today
          if (curHour >= 10 && s_lastBreakfastDay < curDay) {
            s_lastBreakfastDay = curDay;
            mealsChanged = true;
          }
          if (curHour >= 14 && s_lastLunchDay < curDay) {
            s_lastLunchDay = curDay;
            mealsChanged = true;
          }
          if (curHour >= 21 && s_lastDinnerDay < curDay) {
            s_lastDinnerDay = curDay;
            mealsChanged = true;
          }
          if (mealsChanged) {
            saveHungerDays();
          }
        }

        // Boot grace period: don't trigger meal alarms within the first 3 minutes of boot
        if (millis() < 180000UL) {
          return;
        }

        // Only trigger if awake, idle, and no active speech/timer/UI
        if (!busyProcessing && !startRecording && !inCircadianSleep &&
            !manualSleep && !isRobotTimerActive() && !isRobotTimerRinging() &&
            !isSpeechPlaying() && !isTonePlaying() && !showClockScreen &&
            !showWeatherScreen && !bannerActive &&
            !sleepyWakeIsActive() && !sleepyFallAsleepIsActive()) {

          // Breakfast: 8:30 AM to 9:30 AM
          if (s_lastBreakfastDay != curDay && ((curHour == 8 && curMin >= 30) ||
                                               (curHour == 9 && curMin < 30))) {
            triggerHunger(MEAL_BREAKFAST);
            return;
          }

          // Lunch: 1:00 PM to 2:00 PM (13:00 to 13:59)
          if (s_lastLunchDay != curDay && curHour == 13) {
            triggerHunger(MEAL_LUNCH);
            return;
          }

          // Dinner: 8:00 PM to 9:00 PM (20:00 to 20:59)
          if (s_lastDinnerDay != curDay && curHour == 20) {
            triggerHunger(MEAL_DINNER);
            return;
          }
        }
      }
    }
    return;
  }

  // 2. While hungry, check 2-min deadline, 45s reminder, and maintain pleading face
  if (s_hungerState == HUNGER_HUNGRY) {
    uint32_t elapsed = now - s_hungerStartedAt;

    if (elapsed >= HUNGER_DEADLINE_MS) {
      // 2 minutes passed without food -> Kiwi gets ANGRY!
      s_hungerState = HUNGER_ANGRY;
      s_angryAt = now ? now : 1;
      int curDay = -1;
      struct tm ti;
      if (timeSynced && getLocalTime(&ti, 5))
        curDay = encodeYearDay(ti);
      time_t nowEp = time(nullptr);
      saveHungerActiveStateToNvs(HUNGER_ANGRY, s_currentMeal, curDay, 0,
                                 (nowEp > 1700000000L) ? (int64_t)nowEp : 0);

      Serial.println("[HUNGER] 5 minutes passed! Kiwi is now ANGRY!");
      addTerminalLog("[HUNGER] 5 min expired! Kiwi became angry.");

      setEmotion(EMOTION_ANGRY);
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
      if (speakerVolume > 0) {
        soundError();
      }
      queueOrDeliverHungerSpeech(H_EVENT_ANGRY, s_currentMeal, true);
      return;
    }

    // Cute whimper reminder every 90s if still waiting
    if (now - s_lastReminderAt >= HUNGER_REMINDER_MS && !busyProcessing &&
        !startRecording && !isSpeechPlaying() && !isTonePlaying() &&
        !inCircadianSleep && !manualSleep) {
      s_lastReminderAt = now;
      if (speakerVolume > 0) {
        setEmotion(EMOTION_SAD);
        soundSadViolin();
      } else {
        setEmotion(EMOTION_CUTE);
      }
      emotionAutoReturnAt = 0;
      returnIdleAt = 0;
      queueOrDeliverHungerSpeech(H_EVENT_REMINDER, s_currentMeal, true);
      return;
    }

    // Restore cute pleading hungry face if interrupted by clock/banner/tone
    if (currentEmotion != EMOTION_CUTE && returnIdleAt == 0 &&
        !busyProcessing && !startRecording && !isSpeechPlaying() &&
        !isTonePlaying() && !inCircadianSleep && !manualSleep &&
        !showClockScreen && !showWeatherScreen && !bannerActive &&
        !sleepyWakeIsActive() &&
        !sleepyFallAsleepIsActive()) {
      setEmotion(EMOTION_CUTE);
      emotionAutoReturnAt = 0;
    }
    return;
  }

  // 3. While angry, auto-cool after 5 mins or maintain angry face
  if (s_hungerState == HUNGER_ANGRY) {
    if (s_angryAt != 0 && (now - s_angryAt >= ANGRY_COOLDOWN_MS)) {
      Serial.println("[HUNGER] Angry cooldown (5 min) elapsed -> calming down automatically.");
      addTerminalLog("[HUNGER] Angry cooldown elapsed -> Kiwi calmed down.");
      // Mark this meal resolved so Kiwi doesn't immediately re-trigger hungry
      // inside the same meal window (fixes infinite hungry->angry->calm loop).
      clearHungerState(true, true);
      return;
    }

    if (currentEmotion != EMOTION_ANGRY && returnIdleAt == 0 &&
        !busyProcessing && !startRecording && !isSpeechPlaying() &&
        !isTonePlaying() && !inCircadianSleep && !manualSleep &&
        !showClockScreen && !showWeatherScreen && !bannerActive &&
        !sleepyWakeIsActive() &&
        !sleepyFallAsleepIsActive()) {
      setEmotion(EMOTION_ANGRY);
      emotionAutoReturnAt = 0;
    }
  }
}
