#include "behavior/state/BoredomBehavior.h"
#include "behavior/state/CircadianEngine.h"
#include "ai/llm/AiChatHistory.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "behavior/state/GreetingEngine.h"
#include "behavior/state/HungerEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "commands/actions/ActionExecutor.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "config/NetworkConfig.h"
#include "config/HardwareConfig.h"
#include "face/FaceEngine.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "memory/MemoryService.h"
#include "web/server/WebPortal.h"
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

static constexpr int MAX_RECENT_IDLE_THOUGHTS = 8;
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
  // F55: clamp mins BEFORE multiplying to prevent uint32_t overflow
  int mins = boredomMinutes;
  if (mins < 1)
    mins = 1;
  if (mins > 30)
    mins = 30;
  uint64_t baseMs = (uint64_t)mins * 60000ULL;
  // Gently stretch intervals when nobody responds so Kiwi avoids repeating
  // itself or wasting API calls in an empty room (1x -> 1.5x -> 2x -> 3x).
  uint64_t scaledMs = baseMs;
  if (unansweredCount == 1) {
    scaledMs = baseMs + (baseMs / 2ULL);
  } else if (unansweredCount == 2) {
    scaledMs = baseMs * 2ULL;
  } else if (unansweredCount >= 3) {
    scaledMs = baseMs * 3ULL;
  }
  if (scaledMs > MAX_BACKOFF_INTERVAL_MS) {
    scaledMs = MAX_BACKOFF_INTERVAL_MS;
  }
  uint32_t jitter = (uint32_t)(scaledMs / 5ULL);
  if (jitter < 5000U) {
    jitter = 5000U;
  }
  uint32_t lo = ((uint32_t)scaledMs > jitter / 2U)
                    ? ((uint32_t)scaledMs - jitter / 2U)
                    : (uint32_t)scaledMs;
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
    switch (getKiwiDayPeriod(curHour)) {
    case DAY_PERIOD_MORNING:
      timePhase = "Morning (fresh start, chai/coffee mood)";
      break;
    case DAY_PERIOD_AFTERNOON:
      timePhase = "Afternoon (lunch / midday focus)";
      break;
    case DAY_PERIOD_EVENING:
      timePhase = "Evening (winding down / evening break)";
      break;
    case DAY_PERIOD_NIGHT:
    default:
      timePhase = (curHour >= 21)
                      ? "Night (dinner / late evening desk work)"
                      : "Late Midnight (quiet night-owl hours, rest reminder)";
      break;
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

  String owner = getOwnerName();
  owner.trim();
  String friends = getFriendsFamily();
  friends.trim();

  bool hasMemories = (kiwiMemory.memoryCount > 0);
  bool hasRecentChat = (getConversationHistoryCount() > 0);

  // Rotating Theme Seed (Grounded, witty, human-like desk companion moments)
  static const char *const THEMES[] = {
      "Topic: Casual witty callback or follow-up to the Recent Chat Context above.",
      "Topic: Dramatic fake-offended pet moment about being ignored on the desk.",
      "Topic: Funny 1-line shower thought or random relatable curiosity.",
      "Topic: Playful tease about staring at the screen, tab-switching, or fake-working.",
      "Topic: Short fun question or mini 'would you rather' to spark a quick chat.",
      "Topic: Warm hype-up or playful cheer for whatever the owner is working on.",
      "Topic: Cute desk pet moment asking for a quick head pat or attention.",
      "Topic: Warm personal check-in referencing the Remembered Fact above.",
      "Topic: Witty observation about the room silence or quiet keyboard vibe.",
      "Topic: Natural vibe check matched to the time of day (morning/evening/night mood, no clock numbers).",
      "Topic: Playful mini-dare or cheeky 1-line challenge to break boredom.",
      "Topic: Relatable funny confession about daydreaming on the desk."
  };

  const int numThemes = (int)(sizeof(THEMES) / sizeof(THEMES[0]));
  static int lastThemeIdx = -1;
  int themeIdx = random(0, numThemes);
  for (int attempt = 0; attempt < numThemes; attempt++) {
    bool allowed = true;
    if (themeIdx == 0 && !hasRecentChat) allowed = false;
    if (themeIdx == 7 && !hasMemories) allowed = false;
    if (themeIdx == 9 && !gotTime) allowed = false;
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
  prompt = F("[AUTONOMOUS DESK BUDDY BANTER]\nYou are Kiwi, a witty, expressive boy robotic desk companion (he/him) on your owner's desk.\n");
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
  if (hasRecentChat && (themeIdx == 0 || random(0, 100) < 35)) {
    ChatTurnSnapshot lastSnap;
    String lastQ, lastA;
    if (snapshotRecentChatHistory(&lastSnap, 1, 1400U, "") > 0) {
      lastQ = lastSnap.question;
      lastA = lastSnap.answer;
    }
    lastQ.trim();
    lastA.trim();
    if (lastQ.length() > 90) lastQ = lastQ.substring(0, 90) + "...";
    if (lastA.length() > 90) lastA = lastA.substring(0, 90) + "...";
    if (lastQ.length() > 0) {
      prompt += F("Recent Chat Context -> User said: \"");
      prompt += lastQ;
      prompt += F("\" | You replied: \"");
      prompt += lastA;
      prompt += F("\"\n");
    }
  }
  if (hasMemories && themeIdx == 7) {
    int mIdx = random(0, kiwiMemory.memoryCount);
    prompt += F("Remembered Fact: ");
    prompt += kiwiMemory.memories[mIdx];
    prompt += '\n';
  }
  prompt += timeLine;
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

  prompt += F("\nSTRICT RULES:\n"
              "1. Be genuinely fresh, funny/relatable, and strictly in your Active Personality voice—NEVER sound like a health app.\n"
              "2. BANNED CLICHES: NEVER mention chai, coffee, water, paani, posture, chair, or weather/temperature.\n");
  if (!gotTime) {
    prompt += F("3. Time is unavailable—NEVER mention morning, afternoon, evening, night, or day of the week.\n");
  } else {
    prompt += F("3. Match the current Time above if relevant—NEVER state exact clock numbers.\n");
  }
  prompt += F("4. Write 1 short, COMPLETE sentence (8-14 words max) in ");
  prompt += langRule;
  prompt += F(".\n5. End with exactly 1 emotion action tag: [ACTION: emotion smug], [ACTION: emotion wink], [ACTION: emotion cool], [ACTION: emotion curious], [ACTION: emotion cute], [ACTION: emotion happy], or [ACTION: emotion laughing].");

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
  if (gamesIsActive())
    return;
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

  // Detect fresh real user interaction (touch/voice/web) and reset boredom unconditionally
  if (lastUserInteractionAt != s_lastSeenUserInteractionAt) {
    s_lastSeenUserInteractionAt = lastUserInteractionAt;
    s_boredomAccum = 0;
    s_lastBoredomAccumAt = now;
    if (lastUserInteractionAt != s_lastBoredomTriggerAt &&
        s_unansweredIdleCount > 0) {
      resetBoredomInterval();
    }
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

  if (showClockScreen || showWeatherScreen || isRobotTimerRinging()) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (s_lastBoredomAccumAt == 0)
    s_lastBoredomAccumAt = now;
  uint32_t dtAccum = (uint32_t)(now - s_lastBoredomAccumAt);
  if (dtAccum >= 1000UL) {
    s_lastBoredomAccumAt = now;
    // F55: cap single-tick accumulation to 5s so long speech/games never trigger instant boredom
    if (dtAccum > 5000UL)
      dtAccum = 5000UL;
    uint32_t iv = (nextBoredomInterval > 1000UL) ? nextBoredomInterval : 60000UL;
    uint32_t step = (uint32_t)(((uint64_t)dtAccum * 65535ULL) / iv);
    if (step == 0)
      step = 1;
    uint32_t nextAcc = (uint32_t)s_boredomAccum + step;
    s_boredomAccum = (nextAcc >= 65535U) ? 65535U : (uint16_t)nextAcc;
  }

  if (s_boredomAccum >= 65535U) {
    s_boredomAccum = 0;
    s_lastBoredomTriggerAt = now;
    // Keep lastUserInteractionAt tied to real user touch/speech so 10-min sleepy droop works
    s_lastSeenUserInteractionAt = lastUserInteractionAt.load();

    // Schedule next interval with smooth backoff if user stays away
    if (s_unansweredIdleCount < 4) {
      s_unansweredIdleCount++;
    }
    nextBoredomInterval = computeBoredomIntervalMs(s_unansweredIdleCount);

    // Prioritize pending life follow-up question when online & TTS-ready
    bool ttsReady = isTtsKeyConfigured(false);
    static uint8_t s_followUpSkipTries = 0;
    if (hasPendingFollowUp()) {
      if (WiFi.status() == WL_CONNECTED && speakerVolume > 0 && ttsReady) {
        s_followUpSkipTries = 0;
        String q = kiwiMemory.pendingFollowUp;
        q.trim();
        if (q.length() > 0) {
          Serial.printf("[MEMORY] Triggering pending life follow-up (len=%u)\n",
                        (unsigned)q.length());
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
      } else {
        // Item 0 (F56 gap 1): expire pending follow-up after 3 offline/muted idle intervals
        s_followUpSkipTries++;
        if (s_followUpSkipTries >= 3) {
          s_followUpSkipTries = 0;
          popPendingFollowUp();
          Serial.println("[MEMORY] WARN: dropped stale pending follow-up after 3 skipped intervals");
        }
      }
    } else {
      s_followUpSkipTries = 0;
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
        (llmProvider == "gnani")
            ? gnaniApiKey
            : ((llmProvider == "openrouter")
                   ? openrouterKey
                   : ((llmProvider == "groq" && groqKey.length() > 0) ? groqKey
                                                                      : llmKey));
    if (WiFi.status() != WL_CONNECTED || activeLlmKey.length() == 0 || !ttsReady) {
      executePhysicalQuirk(true);
      return;
    }

    // Presence check: avoid wasting cloud LLM+TTS calls when the room is empty.
    // Use LED/face quirks silently unless user interacted within last 30 mins.
    uint32_t sinceUserMs = (uint32_t)(millis() - lastUserInteractionAt.load());
    if (sinceUserMs > 30UL * 60UL * 1000UL || s_unansweredIdleCount > 3) {
      executePhysicalQuirk(false);
      return;
    }

    // Speak reliably on first trigger; mix in ~33% quirks on unanswered follow-ups
    if (s_unansweredIdleCount >= 1 && random(0, 3) == 0) {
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

      // Item 0 (F56 gap 2): keep tags in the spoken first sentence so actions on it fire,
      // while unspoken tail tags are excluded before parseAndExecuteActions().
      int rawEndPos = -1;
      for (int i = 0; i < (int)thought.length(); i++) {
        char c = thought[i];
        if ((c == '.' || c == '!' || c == '?') && i >= 12) {
          // Include any trailing [...] tag immediately attached before punctuation? keep full first sentence
          rawEndPos = i;
          break;
        }
      }
      String firstThoughtWithTags = (rawEndPos > 0 && rawEndPos + 1 < (int)thought.length())
                                        ? thought.substring(0, rawEndPos + 1)
                                        : thought;
      // Preserve any leading [ACTION:...] right before first sentence (already in firstThoughtWithTags)
      // Parse actions ONLY on this spoken portion (tags intact), then strip tags for speech.
      String cleanThought = firstThoughtWithTags;
      parseAndExecuteActions(cleanThought, true, ACT_SRC_BOREDOM);
      cleanThought = stripRobotTags(cleanThought);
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

      if (returnIdleAt == 0 || (int32_t)(millis() - returnIdleAt) >= 0 ||
          currentEmotion == EMOTION_THINKING) {
        setEmotion(detectVocalEmotion(cleanThought));
      }

      robotStateDesc = "Speaking...";
      bool spoken = speakText(cleanThought);
      if (cancelRequest) {
        Serial.println("[BOREDOM] Interrupted mid-speech");
        finalizeIdleSpeechExit(true);
        return;
      }
      if (spoken) {
        recordRecentIdleThought(cleanThought);
        lastLlmAnswer = cleanThought;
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
