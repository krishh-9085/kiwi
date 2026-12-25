#include "face/idle/FaceIdle.h"
#include "behavior/state/BoredomBehavior.h"
#include "behavior/state/HungerEngine.h"
#include "commands/actions/ActionExecutor.h"
#include "commands/actions/ReminderService.h"
#include "config/BehaviorConfig.h"
#include "config/HardwareConfig.h"
#include "config/NetworkConfig.h"
#include "face/core/FaceDisplay.h"
#include "face/emotions/FaceExpressions.h"
#include "face/render/FaceSkins.h"
#include "face/emotions/MoodState.h"
#include "face/idle/NightYawnLogic.h"
#include "face/core/Noise1D.h"
#include "face/screens/SleepyWakeAnim.h"
#include "games/GamesMenu.h"
#include "hardware/audio/AudioEngine.h"
#include "hardware/touch/TouchController.h"
#include "hardware/wakeword/SoundLevel.h"
#include "integrations/WeatherService.h"
#include <math.h>
#include <time.h>

#ifdef IDLE_DEBUG
#define IDLE_LOG(...) Serial.printf(__VA_ARGS__)
#else
#define IDLE_LOG(...) do {} while (0)
#endif

#include "face/idle/FaceEyeBlinkGaze.h"

// 64-entry Q8 lookup table of -ln((i + 0.5) / 64) * 256 (mean ~255, zero libm logf)
static const uint16_t EXP_Q8_LUT[64] PROGMEM = {
    1242, 961, 830, 744, 680, 628, 585, 549, 517, 488, 463, 439, 418,
    398,  380, 363, 347, 332, 318, 304, 291, 279, 268, 256, 246, 236,
    226,  216, 207, 198, 190, 181, 173, 166, 158, 151, 144, 137, 130,
    124,  117, 111, 105, 99,  93,  87,  82,  76,  71,  66,  61,  56,
    51,   46,  41,  36,  32,  27,  23,  19,  14,  10,  6,   2};

uint32_t sampleExpMs(uint32_t minMs, uint32_t meanExtraMs,
                            uint32_t maxMs) {
  uint8_t idx = (uint8_t)random(0, 64);
  uint16_t q8 = pgm_read_word(&EXP_Q8_LUT[idx]);
  uint32_t ms = minMs + (((uint32_t)meanExtraMs * (uint32_t)q8) >> 8);
  return (ms > maxMs) ? maxMs : ms;
}

static inline float idleApproach(float cur, float tgt, float rate, float dt) {
  if (fabsf(tgt - cur) < 1e-4f)
    return tgt;
  return cur + (tgt - cur) * (1.0f - expf(-rate * dt));
}

static inline bool getCachedLocalTm(struct tm &outTm) {
  static time_t s_lastSec = 0;
  static struct tm s_cachedTm = {};
  static bool s_hasCached = false;
  time_t nowT = time(nullptr);
  if (nowT <= 0)
    return false;
  if (!s_hasCached || nowT != s_lastSec) {
    localtime_r(&nowT, &s_cachedTm);
    if (s_cachedTm.tm_year <= (2016 - 1900))
      return false;
    s_lastSec = nowT;
    s_hasCached = true;
  }
  outTm = s_cachedTm;
  return true;
}


float idleSighY = 0.0f;
float idleSighLid = 0.0f;
static uint32_t nextDeskSighAt = 0;
static uint32_t deskSighStartAt = 0;
static const uint32_t SIGH_DURATION = 2600; // 2.6s complete sigh cycle

float idleYawnMouth = 0.0f;
float idleYawnLid = 0.0f;
float idleYawnCheek = 0.0f;
float idleYawnLiftY = 0.0f;
float idleSleepyDroop = 0.0f;
static uint32_t nextIdleYawnAt = 0;
static uint32_t idleYawnStartAt = 0;
static const uint32_t YAWN_DURATION = 2400; // 2.4s cute idle yawn
std::atomic<bool> triggeredYawnActive{false};
static std::atomic<uint32_t> s_trigYawnStartAt{0};
static float s_trigYawnTiltDir = 1.0f;
static bool s_trigYawnBlinkTriggered = false;
static const uint32_t YAWN_DURATION_TRIG = 2600; // 2.6s commanded/LLM yawn

void triggerYawnAnimation(const char *src, bool withSound) {
  uint32_t now = millis();
  if (now == 0)
    now = 1;
  bool already = triggeredYawnActive.exchange(true, std::memory_order_acq_rel);
  s_trigYawnStartAt.store(now, std::memory_order_release);
  if (!already) {
    s_trigYawnTiltDir = (random(0, 2) == 0) ? -1.0f : 1.0f;
    s_trigYawnBlinkTriggered = false;
    Serial.printf("[FACE] yawn start src=%s\n", src ? src : "command");
  }
  if (withSound && yawnSound && !isSpeechPlaying()) {
    soundYawn();
  }
}

void cancelTriggeredYawn() {
  if (triggeredYawnActive.exchange(false, std::memory_order_acq_rel)) {
    s_trigYawnStartAt.store(0, std::memory_order_release);
    cancelScheduledSounds();
    Serial.println("[FACE] yawn done");
  }
}
#if FACE_NIGHT_YAWN
static uint32_t nextNightYawnAt = 0;
static uint32_t nightYawnStartAt = 0;
static bool s_nightYawnSoundPlayed = false;
static bool s_nightYawnBlinkTriggered = false;
static float s_nightYawnTiltDir = 1.0f;
#endif

std::atomic<uint8_t> idleCameoType{CAMEO_NONE};
std::atomic<uint32_t> idleCameoStartAt{0};
float idleCameoWeight = 0.0f;
static float s_rawCameoWeight = 0.0f;
static uint32_t nextIdleCameoAt = 0;
static uint8_t s_lastAutonomousCameo = CAMEO_NONE;
static uint32_t s_festNextCheckAt = 0;
static std::atomic<uint8_t> s_todayFestival{FEST_NONE};
static std::atomic<uint8_t> s_todayFestivalSecond{FEST_NONE};
static std::atomic<int> s_todayYear{2026};
static std::atomic<uint8_t> s_previewFestivalId{FEST_NONE};
static uint32_t s_armedFestKey = 0;
static bool s_lastArmedCameoOn = false;

FestivalId todayFestival() {
  return (FestivalId)s_todayFestival.load(std::memory_order_acquire);
}

FestivalId todayFestivalSecond() {
  return (FestivalId)s_todayFestivalSecond.load(std::memory_order_acquire);
}

int todayYear() {
  return s_todayYear.load(std::memory_order_acquire);
}

bool festivalCameoActiveToday() {
  return festivalCameoEnabled.load(std::memory_order_acquire) &&
         todayFestival() != FEST_NONE;
}

FestivalId previewFestivalId() {
  return (FestivalId)s_previewFestivalId.load(std::memory_order_acquire);
}

bool isChristmasDayActive() {
  return festivalCameoEnabled.load(std::memory_order_acquire) &&
         todayFestival() == FEST_CHRISTMAS;
}

uint32_t getIdleCameoDurationMs(IdleCameoType t) {
  switch (t) {
  case CAMEO_CHAI:
    return 7500UL;
  case CAMEO_COOKIE:
    return 7200UL;
  case CAMEO_SNEEZE:
    return SNEEZE_TOTAL_MS;
  case CAMEO_BUBBLE:
    return BUBBLE_TOTAL_MS;
  case CAMEO_BOOK:
    return 8000UL;
  case CAMEO_LOFI:
    return 8500UL;
  case CAMEO_STRETCH:
    return 4500UL;
  case CAMEO_WHISTLE:
    return 4800UL;
  case CAMEO_CHRISTMAS:
  case CAMEO_FESTIVAL:
    return 9000UL;
  default:
    return 0;
  }
}

static float rawSighY = 0.0f;
static float rawSighLid = 0.0f;
static float s_idleYawnTiltDir = 1.0f;
static bool s_idleYawnBlinkTriggered = false;
static float rawYawnMouth = 0.0f;
static float rawYawnLid = 0.0f;
static float rawYawnCheek = 0.0f;
static float rawYawnLiftY = 0.0f;
static float rawSleepyDroop = 0.0f;
static float rawSleepyGate = 0.0f;
static float s_idleEffectWeight = 0.0f;
static uint32_t s_lastVarietyAt = 0;


bool isIdleYawnActive() {
#if FACE_NIGHT_YAWN
  return (idleYawnStartAt != 0) || (nightYawnStartAt != 0);
#else
  return (idleYawnStartAt != 0);
#endif
}

struct IdleMoodEntry {
  Emotion emotion;
  const char *name;
  uint8_t baseWeight;
};

static const IdleMoodEntry IDLE_MOOD_POOL[] = {
    // H37: negative moods (angry, evil, scared, sad) are intentionally excluded
    // from autonomous idle rotation; they remain available for explicit voice
    // commands, LLM emotion tags, and the mood/state system.
    {EMOTION_CURIOUS, "curious", 10},
    {EMOTION_HAPPY, "happy", 10},
    {EMOTION_CUTE, "cute", 17},
    {EMOTION_PROUD, "proud", 15},
    {EMOTION_SMUG, "smug", 14},
    {EMOTION_EXCITED, "excited", 14},
    {EMOTION_WINK, "wink", 13},
    {EMOTION_COOL, "cool", 12},
    {EMOTION_SUSPICIOUS, "suspicious", 12},
    {EMOTION_BORED, "bored", 11},
    {EMOTION_SURPRISED, "surprised", 11},
    {EMOTION_CONFUSED, "confused", 10},
    {EMOTION_LAUGHING, "laughing", 10},
    {EMOTION_NERVOUS, "nervous", 8},
};
static const int IDLE_MOOD_POOL_COUNT =
    (int)(sizeof(IDLE_MOOD_POOL) / sizeof(IDLE_MOOD_POOL[0]));

static uint32_t idleSqueezeEnd = 0;
static uint32_t nextIdleSqueezeAt = 0;
static uint32_t nextIdleMoodAt = 0;
static Emotion s_recentMoodRing[5] = {(Emotion)-1, (Emotion)-1, (Emotion)-1,
                                      (Emotion)-1, (Emotion)-1};
static uint8_t s_recentMoodHead = 0;
static bool s_triggeringIdleMood = false;

static bool isRecentIdleMood(Emotion e) {
  for (int i = 0; i < 5; i++) {
    if (s_recentMoodRing[i] == e)
      return true;
  }
  return false;
}

static int pickWeightedIdleMood() {
  bool isDay = false;
  bool isNight = false;
  if (timeSynced) {
    struct tm ti;
    if (getCachedLocalTm(ti)) {
      int h = ti.tm_hour;
      isDay = (h >= 7 && h < 19);
      isNight = (h >= 20 || h < 6);
    }
  }
  float boredom = getBoredomNormalized();
  uint16_t weights[IDLE_MOOD_POOL_COUNT];
  uint32_t totalW = 0;

  for (int i = 0; i < IDLE_MOOD_POOL_COUNT; i++) {
    Emotion em = IDLE_MOOD_POOL[i].emotion;
    if (isRecentIdleMood(em)) {
      weights[i] = 0;
      continue;
    }
    uint32_t w = IDLE_MOOD_POOL[i].baseWeight;
    if (isDay) {
      if (em == EMOTION_PROUD)
        w = (w * 3U) / 2U;
      else if (em == EMOTION_BORED)
        w = w / 2U;
    } else if (isNight) {
      if (em == EMOTION_BORED || em == EMOTION_CUTE)
        w = (w * 8U) / 5U;
      else if (em == EMOTION_PROUD)
        w = w / 2U;
      else if (em == EMOTION_EXCITED || em == EMOTION_LAUGHING)
        w = w / 3U;
    }
    if (em == EMOTION_BORED && boredom > 0.35f) {
      w += 6U;
    }
    if (w == 0)
      w = 1;
    weights[i] = (uint16_t)w;
    totalW += w;
  }

  if (totalW == 0)
    return (int)random(0, IDLE_MOOD_POOL_COUNT);

  uint32_t pick = (uint32_t)random(0, (long)totalW);
  uint32_t acc = 0;
  for (int i = 0; i < IDLE_MOOD_POOL_COUNT; i++) {
    acc += weights[i];
    if (pick < acc)
      return i;
  }
  return IDLE_MOOD_POOL_COUNT - 1;
}

bool isTriggeringIdleMood() { return s_triggeringIdleMood; }

void resetIdleMoodTimer() { nextIdleMoodAt = 0; }

bool triggerIdleCameo(IdleCameoType type, bool withSound, bool force) {
  if (type <= CAMEO_NONE || type >= CAMEO_COUNT)
    return false;
  if (manualSleep || inCircadianSleep || isKiwiAngry()) {
    if (force) {
      Serial.printf("[HUNGER] Cookie face skipped (sleep=%d angry=%d)\n",
                    (int)(manualSleep || inCircadianSleep), (int)isKiwiAngry());
    }
    return false;
  }
  // H38: only trigger idle cameos when truly idle (never during speech/busy/screens/games)
  // Exception: force=true is used exclusively for H_EVENT_FED cookie cameo.
  Emotion curEmo = currentEmotion.load(std::memory_order_relaxed);
  if (!force &&
      (busyProcessing || startRecording || isSpeechPlaying() || bannerActive ||
       showClockScreen || showWeatherScreen || curEmo == EMOTION_LISTENING ||
       curEmo == EMOTION_THINKING || curEmo == EMOTION_SPEAKING)) {
    Serial.println("[IDLE] Cameo skipped: busy or non-idle state");
    return false;
  }
  if (gamesIsActive() && !(force && type == CAMEO_COOKIE))
    return false;
  if (force && type == CAMEO_COOKIE) {
    bannerActive = false;
    Serial.println("[HUNGER] Cookie face started");
  } else if (type == CAMEO_CHRISTMAS) {
    Serial.println("[IDLE] Christmas cameo started");
  } else if (type == CAMEO_FESTIVAL) {
    FestivalId pf = previewFestivalId();
    Serial.printf("[IDLE] Festival cameo started: %s\n", festivalInfo(pf)->name);
  }
  uint32_t now = millis();
  if (now == 0)
    now = 1;
  showClockScreen = false;
  showWeatherScreen = false;
  idleSqueezeEnd = 0;
  deskSighStartAt = 0;
  idleYawnStartAt = 0;
  returnIdleAt = 0;
  emotionAutoReturnAt = 0;
  setEmotion(EMOTION_IDLE);
  {
    FaceStateGuard g;
    if (!g.locked())
      return false;
    faceTgt.lidIn = 0;
    faceTgt.lidOut = 0;
    faceTgt.lidInR = 0;
    faceTgt.lidOutR = 0;
    faceTgt.hR = 1.0f;
    faceTgt.headTilt = 0.0f;
    if (type == CAMEO_CHAI || type == CAMEO_COOKIE) {
      gazeTgtX = 4.2f;
      gazeTgtY = 2.6f;
    } else if (type == CAMEO_BOOK || type == CAMEO_BUBBLE) {
      gazeTgtX = 0.0f;
      gazeTgtY = 3.2f;
    } else {
      gazeTgtX = 0.0f;
      gazeTgtY = 0.0f;
    }
  }
  idleCameoType.store((uint8_t)type);
  idleCameoStartAt.store(now);
  s_rawCameoWeight = 1.0f;
  s_idleEffectWeight = fmaxf(s_idleEffectWeight, 0.65f);
  idleCameoWeight = fmaxf(idleCameoWeight, 0.65f);
  nextIdleCameoAt = now + sampleExpMs(65000UL, 50000UL, 160000UL);
  cancelScheduledSounds();
  if (withSound) {
    switch (type) {
    case CAMEO_CHAI:
      scheduleSoundAt(now + 1200UL, soundChaiClink, "chai_clink", 2);
      scheduleSoundAt(now + 1631UL, soundChaiSlurp, "chai_sip1", 2);
      scheduleSoundAt(now + 4481UL, soundChaiSlurp, "chai_sip2", 2);
      scheduleSoundAt(now + 5650UL, soundChaiMmm, "chai_mmm", 2);
      break;
    case CAMEO_COOKIE:
      scheduleSoundAt(now + 1602UL, soundCookieCrunch1, "cookie_c1", 2);
      scheduleSoundAt(now + 3330UL, soundCookieCrunch2, "cookie_c2", 2);
      scheduleSoundAt(now + 4986UL, soundCookieCrunch3, "cookie_c3", 2);
      scheduleSoundAt(now + 5500UL, soundCookieNom, "cookie_nom", 2);
      break;
    case CAMEO_SNEEZE:
      scheduleSoundAt(now + SNEEZE_INHALE1_MS, soundSneezeInhale1, "sneeze_in1", 2);
      scheduleSoundAt(now + SNEEZE_INHALE2_MS, soundSneezeInhale2, "sneeze_in2", 2);
      scheduleSoundAt(now + SNEEZE_BURST_MS,   soundSneezeBurst,   "sneeze_burst", 2);
      scheduleSoundAt(now + SNEEZE_PUFF_MS,    soundSneezePuff,    "sneeze_puff", 2);
      scheduleSoundAt(now + SNEEZE_SNIFF_MS,   soundSneezeSniff,   "sneeze_sniff", 2);
      break;
    case CAMEO_BUBBLE:
      scheduleSoundAt(now + BUBBLE_START_MS, soundBubbleInflate, "bubble_inf", 2);
      scheduleSoundAt(now + BUBBLE_POP_MS,   soundBubblePopOnly, "bubble_pop", 2);
      scheduleSoundAt(now + BUBBLE_WINK_MS,  soundBubbleWink,    "bubble_wink", 2);
      break;
    case CAMEO_BOOK:
      scheduleSoundAt(now + 3760UL, soundBookSwish, "book_swish", 2);
      break;
    case CAMEO_LOFI:
      scheduleSoundAt(now, soundLofiVibe, "lofi_1", 2);
      scheduleSoundAt(now + 2400UL, soundLofiVibe, "lofi_2", 2);
      break;
    case CAMEO_STRETCH:
      scheduleSoundAt(now, soundStretchSweep, "stretch_up", 2);
      scheduleSoundAt(now + 1890UL, soundStretchSigh, "stretch_sigh", 2);
      break;
    case CAMEO_WHISTLE:
      scheduleSoundAt(now, soundWhistle, "whistle_1", 2);
      scheduleSoundAt(now + 2400UL, soundWhistle, "whistle_2", 2);
      break;
    default:
      break;
    }
  }
  return true;
}

bool cancelIdleCameoIf(IdleCameoType t) {
  if (idleCameoType.load() != (uint8_t)t)
    return false;
  idleCameoStartAt.store(0);
  idleCameoType.store(CAMEO_NONE);
  s_rawCameoWeight = 0.0f;
  idleCameoWeight = 0.0f;
  cancelScheduledSounds();
  return true;
}

bool triggerChaiSipScene(bool withSound) {
  return triggerIdleCameo(CAMEO_CHAI, withSound);
}

bool tryTriggerCameoByName(const String &name, bool withSound) {
  String s = name;
  s.trim();
  s.toLowerCase();
  if (s == "chai" || s == "tea" || s == "coffee" || s == "sip")
    return triggerIdleCameo(CAMEO_CHAI, withSound);
  if (s == "cookie" || s == "biscuit" || s == "snack" || s == "munch")
    return triggerIdleCameo(CAMEO_COOKIE, withSound);
  if (s == "sneeze" || s == "achoo" || s == "chhink")
    return triggerIdleCameo(CAMEO_SNEEZE, withSound);
  if (s == "bubble" || s == "bubblegum" || s == "pop")
    return triggerIdleCameo(CAMEO_BUBBLE, withSound);
  if (s == "book" || s == "read" || s == "study" || s == "coding")
    return triggerIdleCameo(CAMEO_BOOK, withSound);
  if (s == "lofi" || s == "lo-fi" || s == "headphone" || s == "headphones" ||
      s == "chill")
    return triggerIdleCameo(CAMEO_LOFI, withSound);
  if (s == "stretch" || s == "angdai" || s == "yoga")
    return triggerIdleCameo(CAMEO_STRETCH, withSound);
  if (s == "whistle" || s == "wisil" || s == "siti" || s == "seeti")
    return triggerIdleCameo(CAMEO_WHISTLE, withSound);
  if (s == "christmas" || s == "santa" || s == "xmas")
    return triggerIdleCameo(CAMEO_CHRISTMAS, withSound);
  FestivalId prevF = FEST_NONE;
  if (s == "newyear" || s == "new_year") prevF = FEST_NEW_YEAR;
  else if (s == "lohri") prevF = FEST_LOHRI;
  else if (s == "sankranti" || s == "kite" || s == "makarsankranti") prevF = FEST_MAKAR_SANKRANTI;
  else if (s == "republic" || s == "republicday") prevF = FEST_REPUBLIC_DAY;
  else if (s == "valentine" || s == "valentines") prevF = FEST_VALENTINE;
  else if (s == "holi" || s == "rang") prevF = FEST_HOLI;
  else if (s == "ramnavami") prevF = FEST_RAM_NAVAMI;
  else if (s == "eid" || s == "eidfitr") prevF = FEST_EID_FITR;
  else if (s == "mahavir") prevF = FEST_MAHAVIR_JAYANTI;
  else if (s == "goodfriday") prevF = FEST_GOOD_FRIDAY;
  else if (s == "buddha") prevF = FEST_BUDDHA_PURNIMA;
  else if (s == "bakrid" || s == "eidadha") prevF = FEST_EID_ADHA;
  else if (s == "independence" || s == "independenceday") prevF = FEST_INDEPENDENCE_DAY;
  else if (s == "rakhi" || s == "rakshabandhan") prevF = FEST_RAKSHA_BANDHAN;
  else if (s == "janmashtami") prevF = FEST_JANMASHTAMI;
  else if (s == "ganesh" || s == "ganeshchaturthi") prevF = FEST_GANESH_CHATURTHI;
  else if (s == "gandhi" || s == "gandhijayanti") prevF = FEST_GANDHI_JAYANTI;
  else if (s == "navratri") prevF = FEST_NAVRATRI_START;
  else if (s == "dussehra" || s == "vijayadashami") prevF = FEST_DUSSEHRA;
  else if (s == "karwachauth") prevF = FEST_KARWA_CHAUTH;
  else if (s == "diwali" || s == "deepavali") prevF = FEST_DIWALI;
  else if (s == "chhath" || s == "chhathpuja") prevF = FEST_CHHATH;
  else if (s == "gurpurab" || s == "gurunanak") prevF = FEST_GURU_NANAK_JAYANTI;
  else if (s == "newyearseve" || s == "nye") prevF = FEST_NEW_YEARS_EVE;
  else if (s == "birthday" || s == "cake" || s == "bday") prevF = FEST_BIRTHDAY;
  if (prevF != FEST_NONE) {
    s_previewFestivalId.store((uint8_t)prevF, std::memory_order_release);
    return triggerIdleCameo(CAMEO_FESTIVAL, withSound);
  }
  return false;
}

#if FACE_NIGHT_YAWN
static bool isNightYawnWindowNow() {
  struct tm ti;
  return timeSynced && getCachedLocalTm(ti) &&
         isNightYawnHour(true, ti.tm_hour, NIGHT_YAWN_START_HOUR,
                         NIGHT_YAWN_END_HOUR);
}
#endif

void updateIdleVariety() {
  uint32_t now = millis();
  float dt = (s_lastVarietyAt == 0) ? 0.033f
                                    : (float)(now - s_lastVarietyAt) / 1000.0f;
  s_lastVarietyAt = now;
  if (dt < 0.001f) dt = 0.001f;
  if (dt > 0.1f) dt = 0.1f;

  // Shared festival date check runs before !allowIdle so arming happens even during sleep/voice/game.
  if ((int32_t)(now - s_festNextCheckAt) >= 0) {
    s_festNextCheckAt = now + 30000UL;
    struct tm ti;
    bool valid = timeSynced.load(std::memory_order_acquire) && getCachedLocalTm(ti);
    if (!valid) {
      s_todayFestival.store((uint8_t)FEST_NONE, std::memory_order_release);
      s_todayFestivalSecond.store((uint8_t)FEST_NONE, std::memory_order_release);
      s_armedFestKey = 0;
    } else {
      int y = ti.tm_year + 1900;
      int m = ti.tm_mon + 1;
      int d = ti.tm_mday;
      uint8_t bm = birthdayMonth.load(std::memory_order_acquire);
      uint8_t bd = birthdayDay.load(std::memory_order_acquire);
      FestivalId f1 = festivalOnDate(y, m, d, bm, bd);
      FestivalId f2 = festivalSecondOnDate(y, m, d, bm, bd);
      s_todayYear.store(y, std::memory_order_release);
      s_todayFestival.store((uint8_t)f1, std::memory_order_release);
      s_todayFestivalSecond.store((uint8_t)f2, std::memory_order_release);
      uint32_t key = ((uint32_t)y << 16) | ((uint32_t)m << 12) | ((uint32_t)d << 7) | (uint32_t)f1;
      bool cameoOn = festivalCameoEnabled.load(std::memory_order_acquire);
      if (f1 != FEST_NONE && (key != s_armedFestKey || cameoOn != s_lastArmedCameoOn)) {
        s_armedFestKey = key;
        s_lastArmedCameoOn = cameoOn;
        Serial.printf("[IDLE] Festival today: %s (cameo %s)\n",
                      festivalInfo(f1)->name, cameoOn ? "on" : "off");
      } else if (f1 == FEST_NONE) {
        s_armedFestKey = 0;
      }
    }
  }

  uint32_t infoUntil = bootInfoUntil.load();
  bool bootBlocking = (infoUntil != 0 && (int32_t)(now - infoUntil) < 0);
  uint32_t cameoStarted = idleCameoStartAt.load();
#if FACE_NIGHT_YAWN
  bool toneOkDuringCameo =
      (cameoStarted != 0) || (nightYawnStartAt != 0) || !isTonePlaying();
#else
  bool toneOkDuringCameo = (cameoStarted != 0) || !isTonePlaying();
#endif
  bool cameoDuringBusy =
      (cameoStarted != 0) && (idleCameoType.load() == CAMEO_COOKIE);
  bool allowIdle = (currentEmotion == EMOTION_IDLE || cameoDuringBusy) &&
                   (!busyProcessing || cameoDuringBusy) &&
                   !manualSleep && !inCircadianSleep && !showWeatherScreen &&
                   !showClockScreen &&
                   !showReminderScreen &&
                   (!isSpeechPlaying() || cameoDuringBusy) &&
                   toneOkDuringCameo && !bootBlocking;

  // Triggered (command / LLM / action) yawn runs independently of EMOTION_IDLE,
  // allowIdle, busyProcessing, and speech so the animated face always matches the sound.
  if (triggeredYawnActive.load(std::memory_order_acquire)) {
    bool redMotTrig = reducedMotionEnabled.load();
    uint32_t t0 = s_trigYawnStartAt.load(std::memory_order_acquire);
    uint32_t yt = (t0 != 0) ? (uint32_t)(now - t0) : YAWN_DURATION_TRIG;
    uint32_t dur = redMotTrig ? 1400UL : YAWN_DURATION_TRIG;
    float tiltAmt = redMotTrig ? 0.0f : 1.0f;
    float intensity = redMotTrig ? 0.45f : 1.0f;
    NightYawnFrame ty =
        evaluateNightYawnPhase(yt, dur, s_trigYawnTiltDir, tiltAmt, intensity);
    if (ty.active) {
      idleYawnMouth = ty.mouthOpen;
      idleYawnLid = ty.lidSquint * 9.5f;
      idleYawnCheek = ty.cheekSquint * 4.5f;
      idleYawnLiftY = redMotTrig ? 0.0f : ty.headLiftY;
      if (!redMotTrig) {
        FaceStateGuard g;
        if (g.locked())
          faceTgt.headTilt = ty.tiltDeg * 0.45f;
      }
      if (!s_trigYawnBlinkTriggered && yt >= (dur * 2050UL) / 2600UL) {
        s_trigYawnBlinkTriggered = true;
        if (!eyeBlinking && !emotionSuppressesBlink(currentEmotion)) {
          startBlinkCycle(now);
        }
      }
      return;
    }
    triggeredYawnActive.store(false, std::memory_order_release);
    s_trigYawnStartAt.store(0, std::memory_order_release);
    idleYawnMouth = 0.0f;
    idleYawnLid = 0.0f;
    idleYawnCheek = 0.0f;
    idleYawnLiftY = 0.0f;
    {
      FaceStateGuard g;
      if (g.locked())
        faceTgt.headTilt = 0.0f;
    }
    Serial.println("[FACE] yawn done");
  }

  if (!allowIdle) {
    bool hardInterrupt = manualSleep || inCircadianSleep ||
                         showWeatherScreen || showClockScreen ||
                         showReminderScreen || bootBlocking;
    bool yawnInProgress = (idleYawnStartAt != 0)
#if FACE_NIGHT_YAWN
                          || (nightYawnStartAt != 0)
#endif
        ;
    if (yawnInProgress && !hardInterrupt) {
      // Let an already-started idle/night yawn finish instead of dropping its face mid-sound.
      if (idleYawnStartAt > 0) {
        uint32_t yt = now - idleYawnStartAt;
        NightYawnFrame iy =
            evaluateNightYawnPhase(yt, YAWN_DURATION, s_idleYawnTiltDir);
        if (iy.active) {
          idleYawnMouth = iy.mouthOpen;
          idleYawnLid = iy.lidSquint * 9.5f;
          idleYawnCheek = iy.cheekSquint * 4.5f;
          idleYawnLiftY = iy.headLiftY;
          return;
        }
        idleYawnStartAt = 0;
      }
#if FACE_NIGHT_YAWN
      if (nightYawnStartAt > 0) {
        uint32_t yt = now - nightYawnStartAt;
        NightYawnFrame ny = evaluateNightYawnPhase(
            yt, 2600UL, s_nightYawnTiltDir,
            reducedMotionEnabled.load() ? 0.0f : 1.0f);
        if (ny.active) {
          idleYawnMouth = ny.mouthOpen;
          idleYawnLid = ny.lidSquint * 9.5f;
          idleYawnCheek = ny.cheekSquint * 4.5f;
          idleYawnLiftY = ny.headLiftY;
          return;
        }
        nightYawnStartAt = 0;
        s_nightYawnSoundPlayed = false;
        s_nightYawnBlinkTriggered = false;
      }
#endif
    }
    // Smooth 0.2s blend-out when speech, interaction, or screen interrupts idle
    s_idleEffectWeight = idleApproach(s_idleEffectWeight, 0.0f, 15.0f, dt);
    if (s_idleEffectWeight < 0.02f) {
      s_idleEffectWeight = 0.0f;
      idleSqueezeEnd = 0;
      deskSighStartAt = 0;
      if (idleYawnStartAt != 0
#if FACE_NIGHT_YAWN
          || nightYawnStartAt != 0
#endif
      ) {
        cancelScheduledSounds();
      }
      idleYawnStartAt = 0;
#if FACE_NIGHT_YAWN
      nightYawnStartAt = 0;
      s_nightYawnSoundPlayed = false;
      s_nightYawnBlinkTriggered = false;
#endif
      if (idleCameoStartAt.load() != 0) {
        cancelScheduledSounds();
      }
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
      rawSighY = rawSighLid = 0.0f;
      rawYawnMouth = rawYawnLid = rawYawnCheek = rawYawnLiftY = 0.0f;
      rawSleepyDroop = 0.0f;
      s_rawCameoWeight = 0.0f;
      if (currentEmotion == EMOTION_IDLE) {
        FaceStateGuard g;
        if (g.locked())
          faceTgt.headTilt = 0.0f;
      }
    }
    idleSighY = rawSighY * s_idleEffectWeight;
    idleSighLid = rawSighLid * s_idleEffectWeight;
    idleYawnMouth = rawYawnMouth * s_idleEffectWeight;
    idleYawnLid = rawYawnLid * s_idleEffectWeight;
    idleYawnCheek = rawYawnCheek * s_idleEffectWeight;
    idleYawnLiftY = rawYawnLiftY * s_idleEffectWeight;
    idleSleepyDroop = rawSleepyDroop * s_idleEffectWeight;
    idleCameoWeight = s_rawCameoWeight * s_idleEffectWeight;
    return;
  }

  s_idleEffectWeight = idleApproach(s_idleEffectWeight, 1.0f, 8.0f, dt);
  bool redMot = reducedMotionEnabled.load();

  // Gradual 30-min (1800s) night droop ramp + 10-min active-user suppression
  float timeRamp = 0.0f;
  if (timeSynced) {
    struct tm ti;
    if (getCachedLocalTm(ti)) {
      int32_t secOfDay = (int32_t)ti.tm_hour * 3600 +
                         (int32_t)ti.tm_min * 60 + (int32_t)ti.tm_sec;
      // Ramp in 20:30..21:00 (1800s), hold overnight, ease out 06:00..06:30
      if (secOfDay >= 73800 && secOfDay < 75600) {
        timeRamp = (float)(secOfDay - 73800) / 1800.0f;
      } else if (secOfDay >= 75600 || secOfDay < 21600) {
        timeRamp = 1.0f;
      } else if (secOfDay >= 21600 && secOfDay < 23400) {
        timeRamp = 1.0f - (float)(secOfDay - 21600) / 1800.0f;
      }
      if (circadianSleepEnabled) {
        int32_t bedSec = (int32_t)circadianSleepStart * 3600 +
                         (int32_t)circadianSleepStartMin * 60;
        int32_t preStart = bedSec - 1800;
        if (preStart < 0)
          preStart += 86400;
        int32_t intoPre = (secOfDay - preStart + 86400) % 86400;
        if (intoPre >= 0 && intoPre < 1800) {
          float circRamp = (float)intoPre / 1800.0f;
          if (circRamp > timeRamp)
            timeRamp = circRamp;
        }
      }
    }
  }
  uint32_t quietMs = (uint32_t)(now - lastUserInteractionAt);
  float gateTarget = (quietMs >= 600000UL) ? 1.0f : 0.0f; // Wait >= 10 min after last interaction
  rawSleepyGate = idleApproach(rawSleepyGate, gateTarget,
                               (gateTarget > 0.5f) ? 0.15f : 6.0f, dt);
  rawSleepyDroop = 2.5f * timeRamp * rawSleepyGate;

  // 1. Natural eye squeeze / squint (soft organic eyelid contraction)
  if (idleSqueezeEnd > 0 && (int32_t)(now - idleSqueezeEnd) >= 0) {
    if (currentEmotion == EMOTION_IDLE) {
      FaceStateGuard g;
      if (!g.locked())
        return;
      faceTgt.lidIn = 0;
      faceTgt.lidOut = 0;
      faceTgt.lidInR = 0;
      faceTgt.lidOutR = 0;
      faceTgt.hR = 1.0f;
      faceTgt.headTilt = 0.0f;
    }
    idleSqueezeEnd = 0;
    nextIdleSqueezeAt = now + sampleExpMs(3500UL, 4000UL, 12000UL);
  }

  if (nextIdleSqueezeAt == 0) {
    nextIdleSqueezeAt = now + sampleExpMs(2500UL, 3000UL, 9000UL);
  } else if ((int32_t)(now - nextIdleSqueezeAt) >= 0 && idleSqueezeEnd == 0 &&
             idleYawnStartAt == 0 && deskSighStartAt == 0 &&
             idleCameoStartAt.load() == 0) {
    int sqType = redMot ? 0 : random(0, 4);
    float tiltRand = (random(0, 2) == 0) ? -2.0f : 2.0f;
    {
      FaceStateGuard g;
      if (!g.locked())
        return;
      if (sqType == 0) {
        faceTgt.lidIn = 5.0f;
        faceTgt.lidOut = 5.0f;
        faceTgt.lidInR = 5.0f;
        faceTgt.lidOutR = 5.0f;
      } else if (sqType == 1) {
        faceTgt.lidIn = 3.5f;
        faceTgt.lidOut = 3.5f;
        faceTgt.lidInR = 3.5f;
        faceTgt.lidOutR = 3.5f;
        faceTgt.headTilt = -1.5f;
      } else if (sqType == 2) {
        faceTgt.lidIn = 3.0f;
        faceTgt.lidOut = 3.0f;
        faceTgt.lidInR = 3.0f;
        faceTgt.lidOutR = 3.0f;
        faceTgt.headTilt = 1.5f;
      } else {
        faceTgt.headTilt = tiltRand;
      }
    }
    uint32_t dur = 450 + random(0, 450);
    idleSqueezeEnd = now + dur;
    if (idleSqueezeEnd == 0)
      idleSqueezeEnd = 1;
    nextIdleSqueezeAt = idleSqueezeEnd + sampleExpMs(4000UL, 5000UL, 14000UL);
    if (nextIdleSqueezeAt == 0)
      nextIdleSqueezeAt = 1;
  }

  // 2. Smart Weighted Idle Mood Rotation (with 3-slot ring cooldown + Day/Night bias)
  if (nextIdleMoodAt == 0) {
    nextIdleMoodAt = now + sampleExpMs(16000UL, 14000UL, 40000UL);
  } else if ((int32_t)(now - nextIdleMoodAt) >= 0 && !eyeBlinking &&
             idleSqueezeEnd == 0 && deskSighStartAt == 0 &&
             idleYawnStartAt == 0 && idleCameoStartAt.load() == 0) {
    int idx = pickWeightedIdleMood();
    s_recentMoodRing[s_recentMoodHead] = IDLE_MOOD_POOL[idx].emotion;
    s_recentMoodHead = (s_recentMoodHead + 1) % 5;

    uint32_t dur = (uint32_t)random(3000, 5001);
    nextIdleMoodAt = now + sampleExpMs(18000UL, 18000UL, 50000UL);

    float intensity = 0.70f + (float)random(0, 31) * 0.01f;
    s_triggeringIdleMood = true;
    setEmotionWithIntensity(IDLE_MOOD_POOL[idx].emotion, intensity);
    s_triggeringIdleMood = false;
    emotionAutoReturnAt = now + dur;

    IDLE_LOG("[IDLE] mood=%s dur=%lu boredom=%.2f\n",
             IDLE_MOOD_POOL[idx].name, (unsigned long)dur,
             getBoredomNormalized());
    return;
  }

  // 3. Natural eye gaze shifts
  if ((int32_t)(now - nextIdleLookAt) >= 0 && idleCameoStartAt.load() == 0) {
    float oldX = gazeTgtX;
    float newX = 0.0f;
    float newY = 0.0f;
    int gRoll = random(0, 100);
    if (gRoll < 42) {
      newX = 0.0f;
      newY = 0.0f;
      nextIdleLookAt = now + sampleExpMs(1200UL, 1600UL, 4800UL);
    } else if (gRoll < 62) {
      newX = -7.0f;
      newY = (random(0, 3) == 0) ? -2.0f : 0.0f;
      nextIdleLookAt = now + sampleExpMs(1000UL, 1200UL, 3800UL);
    } else if (gRoll < 82) {
      newX = 7.0f;
      newY = (random(0, 3) == 0) ? -2.0f : 0.0f;
      nextIdleLookAt = now + sampleExpMs(1000UL, 1200UL, 3800UL);
    } else if (gRoll < 91) {
      newX = (float)random(-4, 5);
      newY = -4.5f;
      nextIdleLookAt = now + sampleExpMs(900UL, 1100UL, 3200UL);
    } else {
      newX = (float)random(-2, 3);
      newY = 3.5f;
      nextIdleLookAt = now + sampleExpMs(900UL, 1100UL, 3200UL);
    }
    {
      FaceStateGuard g;
      if (!g.locked())
        return;
      gazeTgtX = newX;
      gazeTgtY = newY;
    }
    lastGazeShiftAt = now;
    // Large gaze jumps are often masked by a quick blink (respecting refractory)
    if (!eyeBlinking && fabsf(newX - oldX) >= 9.0f &&
        (uint32_t)(now - lastBlinkEndAt) >= BLINK_REFRACTORY_MS &&
        random(0, 100) < 35)
      triggerTouchBlink(now);
  }

  // 4. Organic Desk Sigh Cycle (disabled in Reduced Motion)
  if (redMot) {
    deskSighStartAt = 0;
    rawSighY = 0.0f;
    rawSighLid = 0.0f;
  } else {
    if (nextDeskSighAt == 0) {
      nextDeskSighAt = now + sampleExpMs(12000UL, 10000UL, 30000UL);
    }
    if (deskSighStartAt == 0 && (int32_t)(now - nextDeskSighAt) >= 0 &&
        !eyeBlinking && idleSqueezeEnd == 0 && idleYawnStartAt == 0 &&
        idleCameoStartAt.load() == 0
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0
#endif
    ) {
      deskSighStartAt = now ? now : 1;
      uint32_t sighMean = (getBoredomNormalized() > 0.35f) ? 8000UL : 12000UL;
      nextDeskSighAt = now + sampleExpMs(14000UL, sighMean, 34000UL);
      if (nextDeskSighAt == 0)
        nextDeskSighAt = 1;
    }

    if (deskSighStartAt > 0) {
      uint32_t st = now - deskSighStartAt;
      if (st < SIGH_DURATION) {
        float sp = (float)st / (float)SIGH_DURATION;
        if (sp < 0.38f) {
          float inP = sp / 0.38f;
          float easeIn = sinf(inP * 1.5707963f);
          rawSighY = -1.2f * easeIn;
          rawSighLid = -1.0f * easeIn;
        } else if (sp < 0.82f) {
          float exP = (sp - 0.38f) / 0.44f;
          float easeEx = 0.5f - 0.5f * cosf(exP * 3.1415927f);
          rawSighY = -1.2f + 2.6f * easeEx;
          rawSighLid = -1.0f + 3.8f * easeEx;
        } else {
          float retP = (sp - 0.82f) / 0.18f;
          rawSighY = 1.4f * (1.0f - retP);
          rawSighLid = 2.8f * (1.0f - retP);
        }
      } else {
        deskSighStartAt = 0;
        rawSighY = 0.0f;
        rawSighLid = 0.0f;
      }
    } else {
      rawSighY = 0.0f;
      rawSighLid = 0.0f;
    }
  }

  // 5. Cute Idle Yawn Cycle (disabled in Reduced Motion)
  if (redMot) {
    idleYawnStartAt = 0;
    rawYawnMouth = 0.0f;
    rawYawnLid = 0.0f;
    rawYawnCheek = 0.0f;
    rawYawnLiftY = 0.0f;
  } else {
    if (nextIdleYawnAt == 0) {
      nextIdleYawnAt = now + sampleExpMs(28000UL, 22000UL, 70000UL);
      if (nextIdleYawnAt == 0)
        nextIdleYawnAt = 1;
    }
    if (idleYawnStartAt == 0 && (int32_t)(now - nextIdleYawnAt) >= 0 &&
        !eyeBlinking && idleSqueezeEnd == 0 && deskSighStartAt == 0 &&
        idleCameoStartAt.load() == 0
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0 && !isNightYawnWindowNow()
#endif
    ) {
      idleYawnStartAt = now ? now : 1;
      s_idleYawnTiltDir = (random(0, 2) == 0) ? -1.0f : 1.0f;
      s_idleYawnBlinkTriggered = false;
      if (yawnSound && !isSpeechPlaying() && !busyProcessing) {
        scheduleSoundAt(now + 350UL, soundYawn, "idle_yawn", 1);
      }
      nextIdleYawnAt = now + sampleExpMs(36000UL, 25000UL, 80000UL);
      if (nextIdleYawnAt == 0)
        nextIdleYawnAt = 1;
      FaceStateGuard g;
      if (g.locked()) {
        gazeTgtX = 0.0f;
        gazeTgtY = -1.5f;
      }
    }
    if (idleYawnStartAt > 0) {
      uint32_t yt = now - idleYawnStartAt;
      NightYawnFrame iy =
          evaluateNightYawnPhase(yt, YAWN_DURATION, s_idleYawnTiltDir);
      if (iy.active) {
        rawYawnMouth = iy.mouthOpen;
        rawYawnLid = iy.lidSquint * 9.5f;
        rawYawnCheek = iy.cheekSquint * 4.5f;
        rawYawnLiftY = iy.headLiftY;
        {
          FaceStateGuard g;
          if (g.locked())
            faceTgt.headTilt = iy.tiltDeg * 0.45f;
        }
        if (!s_idleYawnBlinkTriggered && yt >= 2050UL) {
          s_idleYawnBlinkTriggered = true;
          if (!eyeBlinking && !emotionSuppressesBlink(currentEmotion)) {
            startBlinkCycle(now);
          }
        }
      } else {
        idleYawnStartAt = 0;
        rawYawnMouth = 0.0f;
        rawYawnLid = 0.0f;
        rawYawnCheek = 0.0f;
        rawYawnLiftY = 0.0f;
        if (currentEmotion == EMOTION_IDLE) {
          FaceStateGuard g;
          if (g.locked()) {
            if (idleSqueezeEnd == 0)
              faceTgt.headTilt = 0.0f;
            if (gazeTgtY == -1.5f) // only undo our own yawn gaze
              gazeTgtY = 0.0f;
          }
        }
      }
    } else {
      rawYawnMouth = 0.0f;
      rawYawnLid = 0.0f;
      rawYawnCheek = 0.0f;
      rawYawnLiftY = 0.0f;
    }
  }

#if FACE_NIGHT_YAWN
  // 5b. Night-time Human-like Yawn (21:00..05:59 local time when synced)
  static float s_nightYawnIntensity = 1.0f;
  const uint32_t nyDurationMs = (uint32_t)(
      (float)NIGHT_YAWN_DURATION_MS * (0.65f + 0.35f * s_nightYawnIntensity));
  if (nightYawnStartAt > 0) {
    uint32_t yt = now - nightYawnStartAt;
    NightYawnFrame ny = evaluateNightYawnPhase(
        yt, nyDurationMs, s_nightYawnTiltDir, redMot ? 0.0f : 1.0f,
        s_nightYawnIntensity);
    if (ny.active) {
      if (!s_nightYawnSoundPlayed && yt >= NIGHT_YAWN_SOUND_DELAY_MS) {
        s_nightYawnSoundPlayed = true;
        if (yawnSound && !isSpeechPlaying() && !busyProcessing &&
            !startRecording) {
          soundYawn();
        }
      }
      if (!redMot) {
        rawYawnMouth = ny.mouthOpen;
        rawYawnLid = ny.lidSquint * NIGHT_YAWN_LID_BASE;
        rawYawnCheek = ny.cheekSquint * 5.0f;
        rawYawnLiftY = ny.headLiftY;
        {
          FaceStateGuard g;
          if (g.locked())
            faceTgt.headTilt = ny.tiltDeg * 0.5f;
        }
        if (!s_nightYawnBlinkTriggered && yt >= (nyDurationMs * 2200UL) / 2600UL) {
          s_nightYawnBlinkTriggered = true;
          if (!eyeBlinking && !emotionSuppressesBlink(currentEmotion)) {
            startBlinkCycle(now);
          }
        }
      }
    } else {
      nightYawnStartAt = 0;
      s_nightYawnSoundPlayed = false;
      s_nightYawnBlinkTriggered = false;
      rawYawnMouth = 0.0f;
      rawYawnLid = 0.0f;
      rawYawnCheek = 0.0f;
      rawYawnLiftY = 0.0f;
      if (!redMot && idleSqueezeEnd == 0 && currentEmotion == EMOTION_IDLE) {
        FaceStateGuard g;
        if (g.locked())
          faceTgt.headTilt = 0.0f;
      }
    }
  } else {
    struct tm ti;
    bool allowYawnNow = !isSpeechPlaying() && !busyProcessing &&
                        !startRecording && !isRobotTimerActive();
    bool isNight = timeSynced && getCachedLocalTm(ti) &&
                   isNightYawnHour(true, ti.tm_hour, NIGHT_YAWN_START_HOUR,
                                   NIGHT_YAWN_END_HOUR, allowYawnNow);
    if (!isNight) {
      nextNightYawnAt = 0;
    } else {
      if (nextNightYawnAt == 0) {
        nextNightYawnAt =
            now + nightYawnSampleGapMs(NIGHT_YAWN_MIN_GAP_MS,
                                       NIGHT_YAWN_MEAN_GAP_MS,
                                       NIGHT_YAWN_MAX_GAP_MS,
                                       (uint8_t)random(0, 64));
        if (nextNightYawnAt == 0)
          nextNightYawnAt = 1;
      }
      if ((int32_t)(now - nextNightYawnAt) >= 0) {
        bool blocked = eyeBlinking || (deskSighStartAt != 0) ||
                       (idleYawnStartAt != 0) ||
                       (idleCameoStartAt.load() != 0) ||
                       (idleSqueezeEnd != 0) || sleepyWakeIsActive() ||
                       sleepyFallAsleepIsActive() || inCircadianSleep ||
                       manualSleep || isRobotTimerRinging() ||
                       isReminderRinging();
        if (blocked) {
          nextNightYawnAt = now + NIGHT_YAWN_RETRY_MS;
          if (nextNightYawnAt == 0)
            nextNightYawnAt = 1;
        } else {
          float prob = nightYawnProbability01(ti.tm_hour, ti.tm_min,
                                              NIGHT_YAWN_START_HOUR,
                                              NIGHT_YAWN_END_HOUR);
          if (random(0, 100) < (long)(prob * 100.0f + 0.5f)) {
            nightYawnStartAt = now ? now : 1;
            s_nightYawnSoundPlayed = false;
            s_nightYawnBlinkTriggered = false;
            s_nightYawnTiltDir = (random(0, 2) == 0) ? -1.0f : 1.0f;
            s_nightYawnIntensity = 0.55f + 0.045f * (float)random(0, 11);
          }
          nextNightYawnAt =
              now + nightYawnSampleGapMs(NIGHT_YAWN_MIN_GAP_MS,
                                         NIGHT_YAWN_MEAN_GAP_MS,
                                         NIGHT_YAWN_MAX_GAP_MS,
                                         (uint8_t)random(0, 64));
          if (nextNightYawnAt == 0)
            nextNightYawnAt = 1;
        }
      }
    }
  }
#endif

  // 6. Living-Pet Idle Cameo Rotation (Chai, Cookie, Sneeze, Bubble, Book, Lo-Fi, Stretch)
  if (redMot || isKiwiAngry() || isKiwiHungry() || isRobotTimerActive()) {
    if (idleCameoStartAt.load() != 0) {
      cancelScheduledSounds();
    }
    if (s_rawCameoWeight > 0.0f) {
      s_rawCameoWeight = fmaxf(0.0f, s_rawCameoWeight - dt / 0.150f);
    }
    if (s_rawCameoWeight <= 0.01f) {
      s_rawCameoWeight = 0.0f;
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
    }
  } else {
    if (nextIdleCameoAt == 0) {
      nextIdleCameoAt = now + sampleExpMs(38000UL, 32000UL, 90000UL);
      if (nextIdleCameoAt == 0)
        nextIdleCameoAt = 1;
    }
    uint32_t cameoT0 = idleCameoStartAt.load();
    if (cameoT0 != 0 && touchT.state &&
        idleCameoType.load() != CAMEO_COOKIE) {
      // Caught mid-cameo by touch -> cancel pending cameo cues + surprised reaction
      cancelScheduledSounds();
      if (idleCameoStartAt.load() != 0) {
        cancelScheduledSounds();
      }
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
      s_rawCameoWeight = 0.0f;
      triggerTouchBlink(now);
      showEmotionFor(EMOTION_SURPRISED, 1100UL);
      return;
    }
    // All-day festival overlay is rendered automatically in computeCameoPose().
    // Autonomous rotation stays strictly non-festival: [CAMEO_CHAI, CAMEO_CHRISTMAS).
    if (cameoT0 == 0 && (int32_t)(now - nextIdleCameoAt) >= 0 && !eyeBlinking &&
        idleSqueezeEnd == 0 && deskSighStartAt == 0 && idleYawnStartAt == 0 &&
        !gamesIsActive()
#if FACE_NIGHT_YAWN
        && nightYawnStartAt == 0
#endif
    ) {
      uint8_t nextT = (uint8_t)random((int)CAMEO_CHAI, (int)CAMEO_CHRISTMAS);
      struct tm cTm;
      int curHour = (timeSynced && getCachedLocalTm(cTm)) ? cTm.tm_hour : -1;
      if (hasValidWeatherData() && weatherCode >= 51 && random(0, 100) < 65) {
        nextT = (random(0, 2) == 0) ? (uint8_t)CAMEO_CHAI : (uint8_t)CAMEO_BOOK;
      } else if (curHour >= 6 && curHour < 11 && random(0, 100) < 55) {
        nextT = (random(0, 2) == 0) ? (uint8_t)CAMEO_CHAI : (uint8_t)CAMEO_STRETCH;
      } else if ((curHour >= 21 || (curHour >= 0 && curHour < 5)) &&
                 random(0, 100) < 60) {
        nextT = (random(0, 2) == 0) ? (uint8_t)CAMEO_BOOK : (uint8_t)CAMEO_LOFI;
      } else if (getHungerRemainingSec() > 0 && getHungerRemainingSec() <= 1800 &&
                 random(0, 100) < 50) {
        nextT = (uint8_t)CAMEO_COOKIE;
      } else if (hasValidWeatherData() && weatherCode <= 1 && random(0, 100) < 50) {
        nextT = (random(0, 2) == 0) ? (uint8_t)CAMEO_STRETCH : (uint8_t)CAMEO_BUBBLE;
      }
      if ((CAMEO_CHRISTMAS - 1) > 1 && nextT == s_lastAutonomousCameo) {
        nextT = (uint8_t)(CAMEO_CHAI +
                          ((nextT - CAMEO_CHAI + 1 +
                            random(0, (int)CAMEO_CHRISTMAS - 2)) %
                           ((int)CAMEO_CHRISTMAS - 1)));
      }
      s_lastAutonomousCameo = nextT;
      bool allowSnd = !(inCircadianSleep || manualSleep || isSpeechPlaying() || busyProcessing);
      triggerIdleCameo((IdleCameoType)nextT, allowSnd);
      nextIdleCameoAt = now + sampleExpMs(55000UL, 45000UL, 140000UL);
      if (nextIdleCameoAt == 0)
        nextIdleCameoAt = 1;
    }
    cameoT0 = idleCameoStartAt.load();
    IdleCameoType curType = (IdleCameoType)idleCameoType.load();
    uint32_t dur = getIdleCameoDurationMs(curType);
    if (cameoT0 != 0 && dur > 0) {
      uint32_t elapsed = (uint32_t)(now - cameoT0);
      if (elapsed < dur) {
        s_rawCameoWeight = 1.0f;
      } else {
        idleCameoStartAt.store(0);
        idleCameoType.store(CAMEO_NONE);
        s_rawCameoWeight = 0.0f;
        if (currentEmotion == EMOTION_IDLE) {
          FaceStateGuard g;
          if (g.locked()) {
            gazeTgtX = 0.0f;
            gazeTgtY = 0.0f;
          }
        }
      }
    } else {
      if (idleCameoStartAt.load() != 0) {
        cancelScheduledSounds();
      }
      idleCameoStartAt.store(0);
      idleCameoType.store(CAMEO_NONE);
      s_rawCameoWeight = 0.0f;
    }
  }

  if (currentEmotion == EMOTION_IDLE && !inCircadianSleep && !manualSleep &&
      !busyProcessing && !isSpeechPlaying() && !startRecording &&
      !showClockScreen && !showWeatherScreen) {
    uint16_t milestone = moodConsumeStreakMilestone();
    if (milestone == 7 || milestone == 30) {
      showEmotionFor(EMOTION_PARTY, 5000);
      soundPetPlayful();
    } else {
      MoodBucket mb = moodGetBucket();
      if (mb == MOOD_SAD) {
        rawSleepyDroop = fmaxf(rawSleepyDroop, 1.5f);
      } else if (mb == MOOD_HAPPY || mb == MOOD_EXCITED) {
        rawYawnCheek = fmaxf(rawYawnCheek, 1.2f);
      }
    }
  }

  idleSighY = rawSighY * s_idleEffectWeight;
  idleSighLid = rawSighLid * s_idleEffectWeight;
  idleYawnMouth = rawYawnMouth * s_idleEffectWeight;
  idleYawnLid = rawYawnLid * s_idleEffectWeight;
  idleYawnCheek = rawYawnCheek * s_idleEffectWeight;
  idleYawnLiftY = rawYawnLiftY * s_idleEffectWeight;
  idleSleepyDroop = rawSleepyDroop * s_idleEffectWeight;
  idleCameoWeight = s_rawCameoWeight * s_idleEffectWeight;
}