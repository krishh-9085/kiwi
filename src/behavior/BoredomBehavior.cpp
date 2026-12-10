#include "behavior/BoredomBehavior.h"
#include "ai/AiChatHistory.h"
#include "ai/AiLlmService.h"
#include "ai/AiService.h"
#include "ai/AiTextTools.h"
#include "behavior/GreetingEngine.h"
#include "behavior/HungerEngine.h"
#include "behavior/InteractionManager.h"
#include "commands/ActionExecutor.h"
#include "config/AppConfig.h"
#include "face/FaceEngine.h"
#include "hardware/AudioEngine.h"
#include "hardware/TouchController.h"
#include "memory/MemoryService.h"
#include "web/WebPortal.h"
#include <WiFi.h>
#include <time.h>

#ifdef IDLE_DEBUG
#define BOREDOM_LOG(...) Serial.printf(__VA_ARGS__)
#else
#define BOREDOM_LOG(...) do {} while (0)
#endif

// ============================================================
// AUTONOMOUS DESK COMPANION: AI-POWERED DYNAMIC IDLE BANTER
// ============================================================

static constexpr int MAX_RECENT_IDLE_THOUGHTS = 4;
static constexpr uint32_t MAX_BACKOFF_INTERVAL_MS = 30UL * 60000UL;

static uint32_t nextBoredomInterval = 120000;
static uint32_t s_lastBoredomTriggerAt = 0;
static uint32_t s_lastSeenUserInteractionAt = 0;
static uint8_t s_unansweredIdleCount = 0;
static uint16_t s_boredomAccum = 0; // 0..65535 gradual boredom buildup
static uint32_t s_lastBoredomAccumAt = 0;

float getBoredomNormalized() { return (float)s_boredomAccum / 65535.0f; }

static String s_recentIdleThoughts[MAX_RECENT_IDLE_THOUGHTS];
static int s_recentIdleWrite = 0;
static int s_recentIdleCount = 0;

static bool s_pendingGiggleHappy = false;
static uint32_t s_giggleHappyAt = 0;

static uint32_t computeBoredomIntervalMs(uint8_t unansweredCount) {
  int mins = (boredomMinutes < 1) ? 1 : boredomMinutes;
  uint32_t baseMs = (uint32_t)mins * 60000UL;
  // Gently stretch intervals when nobody responds so Kiwi avoids repeating
  // itself or wasting API calls in an empty room (1x -> 1.5x -> 2x -> 3x).
  uint32_t scaledMs = baseMs;
  if (unansweredCount == 1) {
    scaledMs = baseMs + (baseMs / 2);
  } else if (unansweredCount == 2) {
    scaledMs = baseMs * 2UL;
  } else if (unansweredCount >= 3) {
    scaledMs = baseMs * 3UL;
  }
  if (scaledMs > MAX_BACKOFF_INTERVAL_MS) {
    scaledMs = MAX_BACKOFF_INTERVAL_MS;
  }
  uint32_t jitter = scaledMs / 5;
  if (jitter < 5000) {
    jitter = 5000;
  }
  uint32_t lo = (scaledMs > jitter / 2) ? (scaledMs - jitter / 2) : scaledMs;
  uint32_t computed = lo + (uint32_t)random(0, (long)jitter);
  if (computed > MAX_BACKOFF_INTERVAL_MS) {
    computed = MAX_BACKOFF_INTERVAL_MS;
  }
  return computed;
}

static void recordRecentIdleThought(const String &raw) {
  String clean = stripRobotTags(raw);
  clean.trim();
  if (clean.length() == 0) {
    return;
  }
  s_recentIdleThoughts[s_recentIdleWrite] = clean;
  s_recentIdleWrite = (s_recentIdleWrite + 1) % MAX_RECENT_IDLE_THOUGHTS;
  if (s_recentIdleCount < MAX_RECENT_IDLE_THOUGHTS) {
    s_recentIdleCount++;
  }
}

void resetBoredomInterval() {
  s_unansweredIdleCount = 0;
  s_boredomAccum = 0;
  s_lastBoredomAccumAt = millis();
  nextBoredomInterval = computeBoredomIntervalMs(0);
  BOREDOM_LOG("[IDLE] Boredom reset -> interval ~%.1f mins (%lu ms)\n",
              (float)nextBoredomInterval / 60000.0f,
              (unsigned long)nextBoredomInterval);
}

// ------------------------------------------------------------
// Physical Quirks (Offline fallback, muted mode, & companion life)
// ------------------------------------------------------------
static void executePhysicalQuirk(bool withSound) {
  // Subtle early quirks favor calm bored/cute; deeper boredom unlocks singing/laughing
  int poolSize = (s_unansweredIdleCount == 0 && random(0, 100) < 60) ? 2 : 4;
  int quirk = random(0, poolSize);
  uint32_t now = millis();
  if (quirk == 0) {
    setEmotion(EMOTION_BORED);
    if (withSound) soundPetSleepy();
    returnIdleAt = now + 4000;
  } else if (quirk == 1) {
    setEmotion(EMOTION_CUTE);
    if (withSound) soundPetSparkle();
    setFlourish(FL_SPARKLE, now);
    returnIdleAt = now + 2500;
  } else if (quirk == 2) {
    setEmotion(EMOTION_SINGING);
    if (withSound) soundPetPlayful();
    setFlourish(FL_NOTE, now);
    returnIdleAt = now + 3500;
  } else {
    setEmotion(EMOTION_LAUGHING);
    if (withSound) soundPetGiggle();
    s_pendingGiggleHappy = true;
    s_giggleHappyAt = now + 700;
    returnIdleAt = now + 3200;
    emotionAutoReturnAt = returnIdleAt.load();
  }
}

// ------------------------------------------------------------
// Build Dynamic LLM Prompt with Time, Day, Weather, Memory & Anti-Repetition
// ------------------------------------------------------------
static String buildDynamicIdlePrompt() {
  struct tm timeinfo;
  bool gotTime = timeSynced && getLocalTime(&timeinfo, 10);
  String timeLine;
  if (gotTime) {
    int curHour = timeinfo.tm_hour;
    int curWday = timeinfo.tm_wday;

    String timePhase;
    if (curHour >= 5 && curHour < 12) {
      timePhase = "Morning (fresh start, chai/coffee mood)";
    } else if (curHour >= 12 && curHour < 16) {
      timePhase = "Afternoon (lunch / midday focus)";
    } else if (curHour >= 16 && curHour < 20) {
      timePhase = "Evening (winding down / evening break)";
    } else if (curHour >= 20 && curHour < 24) {
      timePhase = "Night (dinner / late evening desk work)";
    } else {
      timePhase = "Late Midnight (quiet night-owl hours, rest reminder)";
    }

    const char *days[] = {
        "Sunday", "Monday", "Tuesday", "Wednesday",
        "Thursday", "Friday", "Saturday"};
    const char *dayDesc = (curWday >= 0 && curWday < 7) ? days[curWday] : "Today";
    timeLine.reserve(80);
    timeLine = F("Time: ");
    timeLine += timePhase;
    timeLine += F(" | Day: ");
    timeLine += dayDesc;
    timeLine += '\n';
  } else {
    timeLine = F("Time: unavailable\n");
  }

  String weatherInfo;
  bool hasWeather = (weatherDesc.length() > 0);
  if (hasWeather) {
    weatherInfo.reserve(64);
    weatherInfo = weatherDesc;
    weatherInfo += F(", ");
    weatherInfo += String((int)weatherTemp);
    weatherInfo += 'C';
    if (weatherCity.length() > 0) {
      weatherInfo += F(" in ");
      weatherInfo += weatherCity;
    }
  }

  String owner = getOwnerName();
  owner.trim();
  String exName = (owner.length() > 0) ? owner : "Dost";
  String friends = getFriendsFamily();
  friends.trim();

  bool hasMemories = (kiwiMemory.memoryCount > 0);

  // Rotating Theme Seed (Grounded desk topics + weather & personal memory)
  static const char *const THEMES[] = {
      "Topic: Quick posture, eyes-rest, or stretch check-in on the desk.",
      "Topic: Playful focus/work/study teasing or cheering the owner on.",
      "Topic: Hydration, water, or chai/coffee break reminder.",
      "Topic: Natural remark matched to the current time of day or weekday/weekend vibe.",
      "Topic: Playfully breaking the room silence and asking what the owner is up to.",
      "Topic: Cute desk pet moment (asking for a gentle head tap or flashing a smile).",
      "Topic: Casual weather-aware desk comment tied to outside conditions.",
      "Topic: Warm personal check-in referencing something you remember about the owner."
  };

  const int numThemes = (int)(sizeof(THEMES) / sizeof(THEMES[0]));
  static int lastThemeIdx = -1;
  int themeIdx = random(0, numThemes);
  for (int attempt = 0; attempt < numThemes; attempt++) {
    bool allowed = true;
    if (themeIdx == 3 && !gotTime) allowed = false;
    if (themeIdx == 6 && !hasWeather) allowed = false;
    if (themeIdx == 7 && !hasMemories) allowed = false;
    if (allowed && themeIdx != lastThemeIdx) {
      break;
    }
    themeIdx = (themeIdx + 1) % numThemes;
  }
  lastThemeIdx = themeIdx;

  String langRule;
  if (replyLang == "en") {
    langRule = "natural conversational English";
  } else if (replyLang == "hi") {
    langRule = "natural conversational Hindi or Hinglish";
  } else {
    langRule = "natural conversational Hinglish (light Hindi + everyday English)";
  }

  String activePersona = normalizePersonalityMode(personalityMode);
  String prompt;
  prompt.reserve(1408);
  prompt = F("[AUTONOMOUS DESK BUDDY BANTER]\nYou are Kiwi, a boy robotic desk companion (he/him) sitting on your owner's desk.\n");
  if (activePersona != "custom") {
    prompt += getPersonalityStyleHint();
    prompt += '\n';
  } else {
    prompt += F("Active Personality (Custom): Follow your System Prompt personality strictly.\n");
  }
  if (owner.length() > 0) {
    prompt += F("Owner Name: ");
    prompt += owner;
    prompt += '\n';
  }
  if (friends.length() > 0) {
    prompt += F("Owner's Friends/Family: ");
    prompt += friends;
    prompt += '\n';
  }
  if (hasMemories && themeIdx == 7) {
    int mIdx = random(0, kiwiMemory.memoryCount);
    prompt += F("Remembered Fact: ");
    prompt += kiwiMemory.memories[mIdx];
    prompt += '\n';
  }
  prompt += timeLine;
  if (hasWeather) {
    prompt += F("Weather: ");
    prompt += weatherInfo;
    prompt += '\n';
  }
  prompt += THEMES[themeIdx];
  prompt += '\n';

  if (s_recentIdleCount > 0) {
    prompt += F("\nDO NOT REPEAT OR PARAPHRASE THESE RECENT LINES:\n");
    for (int i = 0; i < s_recentIdleCount; i++) {
      int idx = (s_recentIdleWrite - 1 - i + MAX_RECENT_IDLE_THOUGHTS) %
                MAX_RECENT_IDLE_THOUGHTS;
      prompt += F("- ");
      prompt += s_recentIdleThoughts[idx];
      prompt += '\n';
    }
  }

  struct IdleStyleRef {
    const char *mode;
    const char *en1;
    const char *en2;
    const char *hi1;
    const char *hi2;
  };
  static const IdleStyleRef STYLE_REFS[] = {
      {"savage",
       "- 'Still staring at the screen {n}, or actually getting stuff done today? [ACTION: emotion smug]'\n",
       "- 'Drink some water {n}, running purely on caffeine won't save this sprint! [ACTION: emotion wink]'\n",
       "- 'Abey {n}, screen ghoore ja raha hai ya kaam bhi chal raha hai? [ACTION: emotion smug]'\n",
       "- 'Paani pi le bhai {n}, akeli chai pe duniya nahi chalti! [ACTION: emotion wink]'\n"},
      {"serious",
       "- 'Focus check {n}: quick posture reset and a sip of water. [ACTION: emotion cool]'\n",
       "- 'Desk check-in {n}: steady progress beats rushing. [ACTION: emotion curious]'\n",
       "- 'Focus check {n}, posture seedhi karo aur ek ghoont paani pi lo. [ACTION: emotion cool]'\n",
       "- 'Kaam steady rakho {n}, chota break focus wapas le aata hai. [ACTION: emotion curious]'\n"},
      {"funny",
       "- 'Alert {n}: your chair just texted me asking for a break! [ACTION: emotion laughing]'\n",
       "- 'Quiet desk check {n}—coding genius or staring contest with pixels? [ACTION: emotion wink]'\n",
       "- 'Alert {n}, tumhari chair ne mujhe message bheja hai ki thoda uth jao! [ACTION: emotion laughing]'\n",
       "- 'Itna sannata kyu hai {n}, lagta hai brain buffering mode me chala gaya! [ACTION: emotion wink]'\n"},
      {"cute",
       "- 'Pssst {n}, take a tiny water sip, I'm cheering right here! [ACTION: emotion cute]'\n",
       "- 'So quiet {n}, can I get a little head pat when you pause? [ACTION: emotion happy]'\n",
       "- 'Suno na {n}, thoda paani pi lo please, main yahin wait kar raha hoon! [ACTION: emotion cute]'\n",
       "- 'Kitni der se kaam kar rahe ho {n}, mujhe bhi ek chota tap de do! [ACTION: emotion happy]'\n"},
      {"friendly",
       "- 'Quick posture check {n}, your shoulders are inching toward your ears! [ACTION: emotion smug]'\n",
       "- 'So quiet at the desk, {n}—winning or fighting a tricky task? [ACTION: emotion curious]'\n",
       "- 'Chota sa posture check {n}, thoda seedhe baith ke paani pi lo! [ACTION: emotion cute]'\n",
       "- 'Itna sannata kyu hai {n}, kaam smoothly chal raha hai kya? [ACTION: emotion curious]'\n"}};

  if (activePersona != "custom") {
    const IdleStyleRef *chosen = &STYLE_REFS[4];
    for (size_t i = 0; i < sizeof(STYLE_REFS) / sizeof(STYLE_REFS[0]); i++) {
      if (activePersona == STYLE_REFS[i].mode) {
        chosen = &STYLE_REFS[i];
        break;
      }
    }
    String refBlock;
    refBlock.reserve(220);
    refBlock += (replyLang == "en" ? chosen->en1 : chosen->hi1);
    refBlock += (replyLang == "en" ? chosen->en2 : chosen->hi2);
    refBlock.replace("{n}", exName);
    prompt += F("\nSTYLE REFERENCE (match this active personality tone, invent a fresh line):\n");
    prompt += refBlock;
  }

  prompt += F("\nSTRICT RULES:\n"
              "1. Keep it grounded, fresh, and strictly in your Active Personality voice—no sci-fi nonsense.\n");
  if (!gotTime) {
    prompt += F("2. Time is unavailable—NEVER mention morning, afternoon, evening, night, or day of the week.\n");
  } else {
    prompt += F("2. Match the current Time above—NEVER say 'Good morning' unless Time explicitly says Morning.\n");
  }
  prompt += F("3. Write 1 short, complete sentence (8-15 words) in ");
  prompt += langRule;
  prompt += F(".\n4. End with exactly 1 emotion action tag: [ACTION: emotion smug], [ACTION: emotion wink], [ACTION: emotion cool], [ACTION: emotion curious], [ACTION: emotion cute], [ACTION: emotion happy], or [ACTION: emotion laughing].");

  return prompt;
}

static bool finalizeIdleSpeechExit(bool cancelled) {
  resyncTouch();
  if (cancelled) {
    cancelRequest = false;
    if (startRecording) {
      setEmotion(EMOTION_LISTENING);
      robotStateDesc = "Listening...";
    } else {
      setEmotion(EMOTION_IDLE);
      robotStateDesc = "Ready";
      returnIdleAt = 0;
    }
    busyProcessing = false;
    return true;
  }
  busyProcessing = false;
  robotStateDesc = "Ready";
  return false;
}

// ------------------------------------------------------------
// Autonomous Boredom Checker
// ------------------------------------------------------------
void checkAutonomousBoredom() {
  uint32_t now = millis();
  if (s_pendingGiggleHappy) {
    if (!boredomEnabled || inCircadianSleep || manualSleep || busyProcessing ||
        startRecording || currentEmotion != EMOTION_LAUGHING) {
      s_pendingGiggleHappy = false;
    } else if ((int32_t)(now - s_giggleHappyAt) >= 0) {
      s_pendingGiggleHappy = false;
      setEmotion(EMOTION_HAPPY);
      returnIdleAt = now + 2500;
      emotionAutoReturnAt = returnIdleAt.load();
      return;
    }
  }

  // Detect fresh real user interaction (touch/voice/web) and restore 1x cadence
  if (lastUserInteractionAt != s_lastBoredomTriggerAt &&
      lastUserInteractionAt != s_lastSeenUserInteractionAt) {
    s_lastSeenUserInteractionAt = lastUserInteractionAt;
    if (s_unansweredIdleCount > 0) {
      resetBoredomInterval();
    }
  }

  if (lastUserInteractionAt != s_lastSeenUserInteractionAt) {
    s_lastSeenUserInteractionAt = lastUserInteractionAt;
    s_boredomAccum = 0;
  }

  if (!boredomEnabled || isNightQuietTime()) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (inCircadianSleep || manualSleep || busyProcessing || startRecording ||
      otaInProgress) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (isTonePlaying() || isSpeechPlaying()) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (isRobotTimerActive() || isRobotTimerRinging()) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (showClockScreen || showWeatherScreen || bannerActive) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (isKiwiHungry() || isKiwiAngry()) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (currentEmotion != EMOTION_IDLE) {
    s_lastBoredomAccumAt = now;
    return;
  }

  if (s_lastBoredomAccumAt == 0)
    s_lastBoredomAccumAt = now;
  uint32_t dtAccum = (uint32_t)(now - s_lastBoredomAccumAt);
  if (dtAccum >= 1000UL) {
    s_lastBoredomAccumAt = now;
    uint32_t iv = (nextBoredomInterval > 1000UL) ? nextBoredomInterval : 60000UL;
    uint32_t step = (uint32_t)(((uint64_t)dtAccum * 65535ULL) / iv);
    if (step == 0)
      step = 1;
    uint32_t nextAcc = (uint32_t)s_boredomAccum + step;
    s_boredomAccum = (nextAcc >= 65535U) ? 65535U : (uint16_t)nextAcc;
  }

  if (s_boredomAccum >= 65535U ||
      (uint32_t)(now - lastUserInteractionAt) >= nextBoredomInterval) {
    bool userWasActiveBeforeThis =
        (lastUserInteractionAt != s_lastBoredomTriggerAt);
    if (userWasActiveBeforeThis) {
      s_unansweredIdleCount = 0;
    }

    s_boredomAccum = 0;
    s_lastBoredomTriggerAt = now;
    lastUserInteractionAt = now;
    s_lastSeenUserInteractionAt = now;

    // Schedule next interval with smooth backoff if user stays away
    if (s_unansweredIdleCount < 4) {
      s_unansweredIdleCount++;
    }
    nextBoredomInterval = computeBoredomIntervalMs(s_unansweredIdleCount);

    // Prioritize pending life follow-up question when online & TTS-ready
    bool useFish = (ttsProvider == "fish" || ttsProvider == "fishaudio");
    bool ttsReady = useFish
                        ? (fishKey.length() > 0)
                        : (ttsKey.length() > 0 || sttKey.length() > 0 ||
                           llmKey.length() > 0);
    if (hasPendingFollowUp()) {
      if (WiFi.status() == WL_CONNECTED && speakerVolume > 0 && ttsReady) {
        String q = kiwiMemory.pendingFollowUp;
        q.trim();
        if (q.length() > 0) {
          Serial.printf("[MEMORY] Triggering pending life follow-up: %s\n", q.c_str());
          busyProcessing = true;
          cancelRequest = false;
          robotStateDesc = "Checking in...";
          setEmotion(detectVocalEmotion(q));

          bool spoken = speakText(q);
          bool wasCancelled = cancelRequest;
          if (spoken && !wasCancelled) {
            popPendingFollowUp();
            lastLlmAnswer = q;
            addTerminalLog("[FOLLOWUP] Kiwi: \"" + q + "\"");
            setEmotion(EMOTION_HAPPY);
            returnIdleAt = millis() + 3000;
          } else if (!wasCancelled) {
            setEmotion(EMOTION_IDLE);
            returnIdleAt = 0;
          }
          finalizeIdleSpeechExit(wasCancelled);
          return;
        }
      }
    }

    BOREDOM_LOG("[IDLE] Boredom %d mins (unanswered=%u, next ~%.1f min)\n",
                boredomMinutes, (unsigned)s_unansweredIdleCount,
                (float)nextBoredomInterval / 60000.0f);

    // When muted, keep idle life purely visual (no wasted LLM/TTS calls)
    if (speakerVolume <= 0) {
      executePhysicalQuirk(false);
      return;
    }

    // Offline or missing LLM/TTS keys -> instant physical desk buddy quirks
    String activeLlmKey =
        (llmProvider == "groq" && groqKey.length() > 0) ? groqKey : llmKey;
    if (WiFi.status() != WL_CONNECTED || activeLlmKey.length() == 0 || !ttsReady) {
      executePhysicalQuirk(true);
      return;
    }

    // Quirk mix: ~17% when active, ~50% when user is away for multiple cycles
    int quirkChance = (s_unansweredIdleCount >= 2) ? 2 : 6;
    if (random(0, quirkChance) == 0) {
      executePhysicalQuirk(true);
      return;
    }

    // Generate Dynamic LLM Autonomous Remark
    String prompt = buildDynamicIdlePrompt();
    Serial.println("[BOREDOM] Calling LLM for dynamic chatter...");

    busyProcessing = true;
    cancelRequest = false;
    robotStateDesc = "Daydreaming...";
    setEmotion(EMOTION_THINKING);

    String thought = askLLM(prompt, nullptr, false, false);

    if (cancelRequest) {
      Serial.println("[BOREDOM] Cancelled / interrupted while thinking");
      finalizeIdleSpeechExit(true);
      return;
    }

    if (thought.length() > 0) {
      Serial.printf("[BOREDOM LLM] Kiwi: %s\n", thought.c_str());
      addTerminalLog("[IDLE BANTER] Kiwi: \"" + thought + "\"");

      String cleanThought = stripRobotTags(thought);
      cleanThought.trim();
      struct tm bTi;
      int bHour = (timeSynced && getLocalTime(&bTi, 5)) ? bTi.tm_hour : -1;
      if (cleanThought.length() == 0 ||
          isGreetingMismatchForHour(cleanThought, bHour)) {
        if (cleanThought.length() > 0) {
          Serial.printf("[BOREDOM] Rejected mismatched-time greeting for hour=%d -> quirk\n",
                        bHour);
        }
        finalizeIdleSpeechExit(false);
        executePhysicalQuirk(true);
        return;
      }

      parseAndExecuteActions(thought);
      parseAndSaveMemoriesFromLlm(thought);
      recordRecentIdleThought(cleanThought);
      lastLlmAnswer = cleanThought;

      if (returnIdleAt == 0 || (int32_t)(millis() - returnIdleAt) >= 0 ||
          currentEmotion == EMOTION_THINKING) {
        setEmotion(detectVocalEmotion(cleanThought));
      }

      robotStateDesc = "Speaking...";
      speakText(cleanThought);
      if (cancelRequest) {
        Serial.println("[BOREDOM] Interrupted mid-speech");
        finalizeIdleSpeechExit(true);
        return;
      }
      if (returnIdleAt == 0 || (int32_t)(millis() - returnIdleAt) >= 0) {
        setEmotion(EMOTION_HAPPY);
        returnIdleAt = millis() + 2500;
      }
    } else {
      Serial.println("[BOREDOM] LLM empty -> fallback to quirk");
      executePhysicalQuirk(true);
    }

    finalizeIdleSpeechExit(false);
  }
}
