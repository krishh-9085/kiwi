#pragma once
#include <stdint.h>

enum FestivalId : uint8_t {
  FEST_NONE = 0,
  FEST_NEW_YEAR,
  FEST_LOHRI,
  FEST_MAKAR_SANKRANTI,
  FEST_REPUBLIC_DAY,
  FEST_VALENTINE,
  FEST_HOLI,
  FEST_RAM_NAVAMI,
  FEST_EID_FITR,
  FEST_MAHAVIR_JAYANTI,
  FEST_GOOD_FRIDAY,
  FEST_BUDDHA_PURNIMA,
  FEST_EID_ADHA,
  FEST_INDEPENDENCE_DAY,
  FEST_RAKSHA_BANDHAN,
  FEST_JANMASHTAMI,
  FEST_GANESH_CHATURTHI,
  FEST_GANDHI_JAYANTI,
  FEST_NAVRATRI_START,
  FEST_DUSSEHRA,
  FEST_KARWA_CHAUTH,
  FEST_DIWALI,
  FEST_CHHATH,
  FEST_GURU_NANAK_JAYANTI,
  FEST_CHRISTMAS,
  FEST_NEW_YEARS_EVE,
  FEST_BIRTHDAY,
  FEST_COUNT
};

// Prop parts Kiwi composes a cameo from.
enum FestivalProp : uint16_t {
  FPROP_NONE      = 0,
  FPROP_SANTA_HAT = 1 << 0,
  FPROP_DIYA      = 1 << 1,
  FPROP_RANG      = 1 << 2,
  FPROP_CAKE      = 1 << 3,
  FPROP_FIREWORKS = 1 << 4,
  FPROP_KITE      = 1 << 5,
  FPROP_RAKHI     = 1 << 6,
  FPROP_MOON_STAR = 1 << 7,
  FPROP_FLAG      = 1 << 8,
  FPROP_SPARKLES  = 1 << 9,
  FPROP_PEACOCK   = 1 << 10,
  FPROP_MODAK     = 1 << 11,
  FPROP_BONFIRE   = 1 << 12,
  FPROP_HEARTS    = 1 << 13,
  FPROP_SUN       = 1 << 14
};

struct FestivalInfo {
  FestivalId id;
  const char *name;      // English display name, e.g. "Diwali"
  const char *greeting;  // Short wish, e.g. "Happy Diwali"
  uint16_t props;        // FestivalProp bitmask
  bool expected;         // true = moon-sighting date, may shift by a day (Eid)
};

const FestivalInfo *festivalInfo(FestivalId id);

// Exact-date lookup. birthdayMonth/Day 0 = unset. Returns FEST_NONE if none.
// If two festivals share a date, birthday wins for the cameo.
FestivalId festivalOnDate(int year, int month, int day,
                          uint8_t birthdayMonth, uint8_t birthdayDay);

// Second festival on the same date, or FEST_NONE (for context/greeting text).
FestivalId festivalSecondOnDate(int year, int month, int day,
                                uint8_t birthdayMonth, uint8_t birthdayDay);

// Next festival strictly after the given date, searching up to maxDays ahead.
// Returns FEST_NONE and sets *daysAway = -1 if none in range.
FestivalId festivalNextAfter(int year, int month, int day,
                             uint8_t birthdayMonth, uint8_t birthdayDay,
                             int maxDays, int *daysAway);

// True if the moving-date table covers this year (2026-2036).
bool festivalTableCoversYear(int year);

// Validates a calendar month/day (allows 29 Feb; 0/0 treated as invalid here).
bool festivalIsValidMonthDay(int month, int day);

// Full English month name for 1..12 (returns "" if invalid).
const char *festivalMonthName(int month);

// Days until the owner's next birthday occurrence (0 = today, 1 = tomorrow).
// Reuses the 29 Feb -> 28 Feb non-leap rule. Returns -1 if birthday or date is invalid.
int festivalDaysUntilBirthday(int year, int month, int day,
                              uint8_t birthdayMonth, uint8_t birthdayDay,
                              int *nextYear = nullptr, int *nextMonth = nullptr,
                              int *nextDay = nullptr);
