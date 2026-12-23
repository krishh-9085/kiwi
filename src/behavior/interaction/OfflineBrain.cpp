#include "behavior/interaction/OfflineBrain.h"
#include "behavior/state/CircadianEngine.h"
#include "behavior/interaction/InteractionManager.h"
#include "config/BehaviorConfig.h"
#include "config/AiConfig.h"
#include "core/CoreTypes.h"
#include "core/Timing.h"
#include "face/core/FaceDisplay.h"
#include "face/FaceEngine.h"
#include "face/emotions/FaceExpressions.h"
#include "face/idle/FaceIdle.h"
#include "face/screens/FaceScreens.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "web/server/WebPortal.h"
#include <WiFi.h>

static uint32_t lastConnectionCheckAt = 0;
static bool wasOnline = false;
static bool s_offlineBrainInited = false;

static bool canPlayNetTransitionSound() {
  // F54: never interrupt sleep, OTA, active turn, speech, recording, or games
  return !inCircadianSleep && !manualSleep && !otaInProgress &&
         !busyProcessing && !startRecording && !kiwiIsOutputting() &&
         !gamesIsActive();
}

void initOfflineBrain() {
  bool online = (WiFi.status() == WL_CONNECTED);
  wasOnline = online;
  s_offlineBrainInited = true;
  if (!online) {
    Serial.println("[OFFLINE BRAIN] Wi-Fi offline - Offline Brain Active");
    addTerminalLog("[OFFLINE] Offline Brain Active");
  }
}

void updateOfflineBrain() {
  if (!s_offlineBrainInited) {
    // F54: capture real initial Wi-Fi state so offline boot never triggers a false drop alert
    initOfflineBrain();
    lastConnectionCheckAt = millis();
    return;
  }
  uint32_t now = millis();
  if (now - lastConnectionCheckAt < 2000)
    return;
  lastConnectionCheckAt = now;

  bool online = (WiFi.status() == WL_CONNECTED);

  // Transition from ONLINE to OFFLINE
  if (wasOnline && !online) {
    wasOnline = false;
    Serial.println(
        "[OFFLINE BRAIN] Connection dropped -> Offline Mode Activated");
    addTerminalLog("[OFFLINE] Wi-Fi lost -> Offline Mode Active");
    if (canPlayNetTransitionSound())
      soundPetSparkle();
  }
  // Transition from OFFLINE to ONLINE
  else if (!wasOnline && online) {
    wasOnline = true;
    Serial.println("[OFFLINE BRAIN] Wi-Fi reconnected!");
    addTerminalLog("[NET] Wi-Fi reconnected!");
    if (canPlayNetTransitionSound())
      soundPetSparkle();
  }
}

void handleOfflineBuddyTap() {
  Serial.println("[OFFLINE BRAIN] Triggering instant offline Desk Buddy gesture!");
  addTerminalLog("[OFFLINE] Desk Buddy Gesture");

  // Cycle cleanly across all living-pet cameos + 3 favorite emotes (zero repeats)
  static constexpr uint8_t kOfflineCycleCount = (uint8_t)((CAMEO_COUNT - 1) + 3);
  static uint8_t s_offlineIdx = 0;
  uint8_t pick = s_offlineIdx;
  s_offlineIdx = (uint8_t)((s_offlineIdx + 1) % kOfflineCycleCount);

  bool isCameo = false;
  if (pick < (CAMEO_COUNT - 1)) {
    IdleCameoType cameo = (IdleCameoType)(CAMEO_CHAI + pick);
    if (triggerIdleCameo(cameo, true)) {
      isCameo = true;
    }
  }

  if (!isCameo) {
    switch (pick % 3) {
    case 0:
      setEmotion(EMOTION_WINK);
      setFlourish(FL_HEART);
      soundPetKiss();
      break;
    case 1:
      setEmotion(EMOTION_LAUGHING);
      setFlourish(FL_NOTE);
      soundLaughing();
      break;
    default:
      setEmotion(EMOTION_PARTY);
      setFlourish(FL_STAR);
      soundPetPlayful();
      break;
    }
    returnIdleAt = millis() + 3000UL;
  } else {
    returnIdleAt = 0;
  }

  robotStateDesc = "Ready";
  resyncTouch();
  busyProcessing = false;
}
