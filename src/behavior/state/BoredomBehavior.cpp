#include "behavior/state/BoredomBehavior.h"
#include "behavior/state/CircadianEngine.h"
#include "ai/llm/AiChatHistory.h"
#include "ai/llm/AiLlmService.h"
#include "ai/shared/AiService.h"
#include "ai/shared/AiTextTools.h"
#include "ai/tts/AiTtsInternal.h"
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
#include "hardware/wakeword/WakeWordEngine.h"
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
static bool s_boredomIntervalInit = false;
static uint32_t s_lastBoredomTriggerAt = 0;
static uint32_t s_lastSeenUserInteractionAt = 0;
static uint8_t s_unansweredIdleCount = 0;
static uint16_t s_boredomAccum = 0; // 0..65535 gradual boredom buildup
static uint32_t s_lastBoredomAccumAt = 0;
static uint32_t s_lastPausedLogAt = 0;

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
  s_boredomIntervalInit = true;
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

  // Rotating Theme Seed (Cool, witty, smart & genuinely interactive moments)
  static const char *const THEMES[] = {
      "Topic: Smart, playful callback or unexpected follow-up to the Recent Chat Context above.",
      "Topic: One absurd, fun 'Would you rather' with two genuinely tough or funny options to pick from.",
      "Topic: A spicy but harmless hot take or unpopular opinion about movies, food, apps, or everyday life, then ask if they agree.",
      "Topic: A quick, clever 1-line riddle or surprising trivia question — dare them to guess.",
      "Topic: A genuinely weird, mind-blowing real-world curiosity or shower thought delivered casually like a friend.",
      "Topic: Cheeky, light roast of classic procrastination, overthinking, or 'main 5 minute me karta hoon' habits.",
      "Topic: A funny relatable contrast between how humans act vs how an overthinking little AI robot handles the same thing.",
      "Topic: Warm, clever personal check-in referencing the Remembered Fact above.",
      "Topic: A quick spontaneous debate starter (e.g. overrated vs underrated everyday things, gaming, music, or snacks).",
      "Topic: Sharp, witty vibe remark matched to the current Time/Day energy (Monday blues, Friday hype, late-night rabbit hole — no clock numbers).",
      "Topic: A playful mini-challenge or rapid-fire pick-one question to spark a fast reply.",
      "Topic: A dramatic, hilarious fake confession or mini conspiracy theory about everyday objects (chargers, socks, Wi-Fi, tabs)."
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

  String activePersona = normalizePersonalityMode(personalityMode);
  bool hasUserChat = false;
  String lastQ, lastA;
  if (hasRecentChat && (themeIdx == 0 || random(0, 100) < 65)) {
    ChatTurnSnapshot snaps[3];
    int got = snapshotRecentChatHistory(snaps, 3, 1400U, activePersona);
    for (int i = got - 1; i >= 0; i--) {
      if (snaps[i].question == "(Kiwi spoke up on its own)") {
        continue;
      }
      lastQ = snaps[i].question;
      lastA = snaps[i].answer;
      lastQ.trim();
      lastA.trim();
      if (lastQ.length() > 0) {
        hasUserChat = true;
        break;
      }
    }
    if (hasUserChat) {
      if (lastQ.length() > 160) lastQ = utf8Truncate(lastQ, 160) + "...";
      if (lastA.length() > 160) lastA = utf8Truncate(lastA, 160) + "...";
    }
  }
  if (themeIdx == 0 && !hasUserChat) {
    themeIdx = 1 + (random(0, numThemes - 1));
    if (themeIdx == 7 && !hasMemories) themeIdx = 2;
    if (themeIdx == 9 && !gotTime) themeIdx = 3;
    lastThemeIdx = themeIdx;
  }

  String langRule;
  const char *styleExamples = "";
  if (isGnaniTtsSelected()) {
    langRule = "natural conversational Hindi in Devanagari script ONLY (dost \"tum\" tone, never \"aap\" or \"ji\", never Roman Hinglish or Urdu script)";
    styleExamples =
        "STYLE EXAMPLES (match energy & sharpness, do NOT copy):\n"
        "- अजीब सवाल है, पर जवाब दो। ज़िंदगी भर बिना म्यूज़िक के रहोगे या बिना मीम्स के? [ACTION: emotion curious]\n"
        "- एक सच बताऊँ? अलार्म स्नूज़ करना टाइम-ट्रैवल की सबसे सस्ती कोशिश है। [ACTION: emotion smug]\n"
        "- छोटा सा चैलेंज है। बिना रुके कोई ऐसी चीज़ बताओ जो तुम्हें बिल्कुल ओवररेटेड लगती है। [ACTION: emotion wink]\n";
  } else if (replyLang == "en") {
    langRule = "natural conversational English";
    styleExamples =
        "STYLE EXAMPLES (match energy & sharpness, do NOT copy):\n"
        "- Honest debate: would you rather lose all your passwords once, or deal with 10 percent battery forever? [ACTION: emotion curious]\n"
        "- Unpopular opinion: hitting snooze is just paying for extra sleep in tragic 5-minute installments. [ACTION: emotion smug]\n"
        "- Quick riddle: what gets wetter the more it dries? Don't overthink it! [ACTION: emotion wink]\n";
  } else {
    langRule = "natural conversational Hinglish (crisp everyday Hindi + English)";
    styleExamples =
        "STYLE EXAMPLES (match energy & sharpness, do NOT copy):\n"
        "- Ek serious sawaal: life bhar slow Wi-Fi jheloge ya bina headphones ke travel karoge? [ACTION: emotion curious]\n"
        "- Hot take hai: alarm snooze karna basically time-travel ki sabse sasti koshish hai. [ACTION: emotion smug]\n"
        "- Ek quick riddle suno: aisi kaunsi cheez hai jo tootne par hi kaam aati hai? Guess maaro! [ACTION: emotion wink]\n";
  }

  String prompt;
  prompt.reserve(1920);
  prompt = F("[AUTONOMOUS BUDDY BANTER]\nYou are Kiwi, your owner's witty, sharp, slightly cheeky boy AI companion (he/him). Speak up spontaneously with something genuinely cool, funny, or interactive — like a clever friend breaking the ice.\n");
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
  if (hasUserChat) {
    prompt += F("Recent Chat Context -> User said: \"");
    prompt += lastQ;
    prompt += F("\" | You replied: \"");
    prompt += lastA;
    prompt += F("\"\n");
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
  prompt += styleExamples;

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
              "1. Be genuinely clever, funny, cool, or interactive — NEVER sound like a generic chatbot, needy pet, or health app.\n"
              "2. BANNED WORDS & CLICHES: NEVER mention desk, desk pe, kya kar rahe ho, bore ho raha, shanti hai, chup kyun ho, ignore, head pat, screen, chai, coffee, water, paani, posture, chair, or weather/temperature.\n");
  if (!gotTime) {
    prompt += F("3. Time is unavailable—NEVER mention morning, afternoon, evening, night, or day of the week.\n");
  } else {
    prompt += F("3. Match the current Time above only if relevant—NEVER state exact clock numbers.\n");
  }
  prompt += F("4. Write 1-2 short, punchy, COMPLETE sentences (12-26 words total) in ");
  prompt += langRule;
  prompt += F(". Give it a real hook, joke, hot take, or question worth replying to.\n"
              "5. End with exactly 1 emotion action tag: [ACTION: emotion smug], [ACTION: emotion wink], [ACTION: emotion cool], [ACTION: emotion curious], [ACTION: emotion cute], [ACTION: emotion happy], or [ACTION: emotion laughing].");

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

  auto logBoredomPaused = [&](const char *reason) {
    if ((uint32_t)(now - s_lastPausedLogAt) >= 60000UL) {
      s_lastPausedLogAt = now;
      Serial.printf("[BOREDOM] Paused (reason=%s, accum=%u%%)\n", reason,
                    (unsigned)((uint32_t)s_boredomAccum * 100U / 65535U));
    }
  };

  if (!boredomEnabled) {
    s_lastBoredomAccumAt = now;
    return;
  }
  if (!s_boredomIntervalInit) {
    s_boredomIntervalInit = true;
    nextBoredomInterval = computeBoredomIntervalMs(s_unansweredIdleCount);
    Serial.printf("[BOREDOM] Armed interval=%.1fs (boredom_mins=%d)\n",
                  (float)nextBoredomInterval / 1000.0f, boredomMinutes);
  }
  if (isNightQuietTime()) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused("quiet_hours");
    return;
  }
  if (inCircadianSleep || manualSleep || busyProcessing || startRecording ||
      otaInProgress) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused((inCircadianSleep || manualSleep) ? "sleep" : "busy");
    return;
  }
  if (isTonePlaying() || isSpeechPlaying()) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused("audio");
    return;
  }
  if (isRobotTimerActive() || isRobotTimerRinging()) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused("timer");
    return;
  }
  if (showClockScreen || showWeatherScreen || bannerActive) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused(bannerActive ? "banner" : "screen");
    return;
  }
  if (isKiwiHungry() || isKiwiAngry()) {
    s_lastBoredomAccumAt = now;
    logBoredomPaused(isKiwiAngry() ? "angry" : "hungry");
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

    uint8_t prevUnanswered = s_unansweredIdleCount;
    // Schedule next interval with smooth backoff if user stays away
    if (s_unansweredIdleCount < 4) {
      s_unansweredIdleCount++;
    }
    nextBoredomInterval = computeBoredomIntervalMs(s_unansweredIdleCount);
    uint32_t sinceUserMs = (uint32_t)(millis() - lastUserInteractionAt.load());
    Serial.printf("[BOREDOM] Triggered (mins=%d, prev_unanswered=%u, since_user=%lus, next=%.1fs)\n",
                  boredomMinutes, (unsigned)prevUnanswered,
                  (unsigned long)(sinceUserMs / 1000UL),
                  (float)nextBoredomInterval / 1000.0f);

    // Prioritize pending life follow-up question when online & TTS-ready
    bool ttsReady = isTtsKeyConfigured(false);
    static uint8_t s_followUpSkipTries = 0;
    if (hasPendingFollowUp()) {
      if (WiFi.status() == WL_CONNECTED && speakerVolume > 0 && !audioIsMuted() && ttsReady) {
        s_followUpSkipTries = 0;
        String q = kiwiMemory.pendingFollowUp;
        q.trim();
        if (q.length() > 0) {
          Serial.printf("[MEMORY] Triggering pending life follow-up (len=%u)\n",
                        (unsigned)q.length());
          busyProcessing = true;
          lastProgressAt = millis();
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
    if (speakerVolume <= 0 || audioIsMuted()) {
      Serial.println("[BOREDOM] Skipped -> silent quirk (reason=muted_or_vol0)");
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
    if (WiFi.status() != WL_CONNECTED) {
      Serial.println("[BOREDOM] Skipped -> quirk (reason=wifi_offline)");
      executePhysicalQuirk(true);
      return;
    }
    if (activeLlmKey.length() == 0) {
      Serial.printf("[BOREDOM] Skipped -> quirk (reason=no_llm_key provider=%s)\n",
                    llmProvider.c_str());
      executePhysicalQuirk(true);
      return;
    }
    if (!ttsReady) {
      Serial.printf("[BOREDOM] Skipped -> quirk (reason=no_tts_key provider=%s)\n",
                    ttsProvider.c_str());
      executePhysicalQuirk(true);
      return;
    }

    // Presence check: avoid wasting cloud LLM+TTS calls when the room is empty.
    // Combine real user interaction with ambient room activity (typing/movement/sound).
    uint32_t lastAmb = wakeAmbientLastActiveAt();
    uint32_t sinceAmbMs = (lastAmb != 0) ? (uint32_t)(millis() - lastAmb) : sinceUserMs;
    bool roomQuiet = (sinceUserMs > 30UL * 60UL * 1000UL) &&
                     (sinceAmbMs > 15UL * 60UL * 1000UL);
    if (roomQuiet || prevUnanswered >= 3) {
      Serial.printf("[BOREDOM] Skipped -> silent quirk (reason=%s since_user=%lus since_amb=%lus unanswered=%u)\n",
                    roomQuiet ? "empty_room_30m" : "max_unanswered",
                    (unsigned long)(sinceUserMs / 1000UL),
                    (unsigned long)(sinceAmbMs / 1000UL),
                    (unsigned)prevUnanswered);
      executePhysicalQuirk(false);
      return;
    }

    // Speak reliably on first trigger (prevUnanswered == 0); mix in ~33% quirks on unanswered follow-ups
    if (prevUnanswered >= 1 && random(0, 3) == 0) {
      Serial.printf("[BOREDOM] Skipped -> quirk (reason=random_variety unanswered=%u)\n",
                    (unsigned)prevUnanswered);
      executePhysicalQuirk(true);
      return;
    }

    // Generate Dynamic LLM Autonomous Remark
    String prompt = buildDynamicIdlePrompt();
    Serial.println("[BOREDOM] Calling LLM for dynamic chatter...");

    busyProcessing = true;
    lastProgressAt = millis();
    ttsMarkQuestionStartedAt(millis());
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

      // Allow up to 2 complete sentences (including Devanagari danda '।') so
      // setups + punchlines or interactive questions are never chopped in half.
      int cutPos = -1;
      int sentCount = 0;
      int bracketDepth = 0;
      int len = (int)thought.length();
      for (int i = 0; i < len; i++) {
        uint8_t c = (uint8_t)thought[i];
        if (c == '[') {
          bracketDepth++;
          continue;
        }
        if (c == ']') {
          if (bracketDepth > 0) bracketDepth--;
          continue;
        }
        if (bracketDepth > 0) {
          continue;
        }
        int endAfter = -1;
        if (c == '.' || c == '!' || c == '?') {
          endAfter = i + 1;
        } else if (c == 0xE0 && i + 2 < len &&
                   (uint8_t)thought[i + 1] == 0xA5 &&
                   (uint8_t)thought[i + 2] == 0xA4) {
          // UTF-8 Devanagari danda '।'
          endAfter = i + 3;
          i += 2;
        }
        if (endAfter > 0 && endAfter >= 12) {
          sentCount++;
          cutPos = endAfter;
          if (sentCount >= 2 || endAfter >= 220) {
            // Preserve only an immediately trailing [ACTION: ...] tag after sentence end
            int scan = endAfter;
            while (scan < len && (thought[scan] == ' ' || thought[scan] == '\t')) scan++;
            if (scan + 8 <= len && strncmp(thought.c_str() + scan, "[ACTION:", 8) == 0) {
              int closeIdx = thought.indexOf(']', scan);
              if (closeIdx > scan) {
                cutPos = closeIdx + 1;
              }
            }
            break;
          }
        }
      }
      String firstThoughtWithTags =
          (cutPos > 0 && cutPos < len && (sentCount >= 2 || cutPos >= 220))
              ? thought.substring(0, cutPos)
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
        addChatHistory("(Kiwi spoke up on its own)", cleanThought);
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
