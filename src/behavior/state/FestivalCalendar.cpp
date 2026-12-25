#include "behavior/state/FestivalCalendar.h"
#include <cstddef>

namespace {

struct FixedFestRow {
  uint8_t month;
  uint8_t day;
  FestivalId id;
};

struct MovingFestRow {
  uint16_t year;
  uint8_t month;
  uint8_t day;
  FestivalId id;
};

static const FestivalInfo kFestivalTable[FEST_COUNT] = {
    {FEST_NONE,             "",                     "",                       FPROP_NONE,                                  false},
    {FEST_NEW_YEAR,         "New Year",             "Happy New Year",         FPROP_FIREWORKS | FPROP_SPARKLES | FPROP_CAKE, false},
    {FEST_LOHRI,            "Lohri",                "Happy Lohri",            FPROP_BONFIRE | FPROP_SPARKLES,                false},
    {FEST_MAKAR_SANKRANTI,  "Makar Sankranti",      "Happy Makar Sankranti",  FPROP_KITE | FPROP_SUN,                        false},
    {FEST_REPUBLIC_DAY,     "Republic Day",         "Happy Republic Day",     FPROP_FLAG | FPROP_SPARKLES,                   false},
    {FEST_VALENTINE,        "Valentine's Day",      "Happy Valentine's Day",  FPROP_HEARTS | FPROP_SPARKLES,                 false},
    {FEST_HOLI,             "Holi",                 "Happy Holi",             FPROP_RANG | FPROP_SPARKLES,                   false},
    {FEST_RAM_NAVAMI,       "Ram Navami",           "Happy Ram Navami",       FPROP_DIYA | FPROP_SPARKLES,                   false},
    {FEST_EID_FITR,         "Eid al-Fitr",          "Eid Mubarak",            FPROP_MOON_STAR | FPROP_SPARKLES,              true},
    {FEST_MAHAVIR_JAYANTI,  "Mahavir Jayanti",      "Happy Mahavir Jayanti",  FPROP_DIYA | FPROP_SPARKLES,                   false},
    {FEST_GOOD_FRIDAY,      "Good Friday",          "Good Friday",            FPROP_SPARKLES,                                false},
    {FEST_BUDDHA_PURNIMA,   "Buddha Purnima",       "Happy Buddha Purnima",   FPROP_DIYA | FPROP_MOON_STAR,                  false},
    {FEST_EID_ADHA,         "Eid al-Adha",          "Eid Mubarak",            FPROP_MOON_STAR | FPROP_SPARKLES,              true},
    {FEST_INDEPENDENCE_DAY, "Independence Day",     "Happy Independence Day", FPROP_FLAG | FPROP_KITE,                       false},
    {FEST_RAKSHA_BANDHAN,   "Raksha Bandhan",       "Happy Raksha Bandhan",   FPROP_RAKHI | FPROP_SPARKLES,                  false},
    {FEST_JANMASHTAMI,      "Janmashtami",          "Happy Janmashtami",      FPROP_PEACOCK | FPROP_DIYA,                    false},
    {FEST_GANESH_CHATURTHI, "Ganesh Chaturthi",     "Happy Ganesh Chaturthi", FPROP_MODAK | FPROP_DIYA,                      false},
    {FEST_GANDHI_JAYANTI,   "Gandhi Jayanti",       "Happy Gandhi Jayanti",   FPROP_SPARKLES | FPROP_SUN,                    false},
    {FEST_NAVRATRI_START,   "Navratri",             "Happy Navratri",         FPROP_DIYA | FPROP_SPARKLES,                   false},
    {FEST_DUSSEHRA,         "Dussehra",             "Happy Dussehra",         FPROP_FIREWORKS | FPROP_SPARKLES,              false},
    {FEST_KARWA_CHAUTH,     "Karwa Chauth",         "Happy Karwa Chauth",     FPROP_MOON_STAR | FPROP_DIYA,                  false},
    {FEST_DIWALI,           "Diwali",               "Happy Diwali",           FPROP_DIYA | FPROP_FIREWORKS | FPROP_SPARKLES, false},
    {FEST_CHHATH,           "Chhath Puja",          "Happy Chhath Puja",      FPROP_SUN | FPROP_DIYA,                        false},
    {FEST_GURU_NANAK_JAYANTI,"Guru Nanak Jayanti",  "Happy Gurpurab",         FPROP_DIYA | FPROP_SPARKLES,                   false},
    {FEST_CHRISTMAS,        "Christmas",            "Merry Christmas",        FPROP_SANTA_HAT,                               false},
    {FEST_NEW_YEARS_EVE,    "New Year's Eve",       "Happy New Year's Eve",   FPROP_FIREWORKS | FPROP_SPARKLES,              false},
    {FEST_BIRTHDAY,         "Birthday",             "Happy Birthday",         FPROP_CAKE | FPROP_FIREWORKS | FPROP_SPARKLES, false},
};

static const FixedFestRow kFixedFestivals[] = {
    {1,  1,  FEST_NEW_YEAR},
    {1,  13, FEST_LOHRI},
    {1,  14, FEST_MAKAR_SANKRANTI},
    {1,  26, FEST_REPUBLIC_DAY},
    {2,  14, FEST_VALENTINE},
    {8,  15, FEST_INDEPENDENCE_DAY},
    {10, 2,  FEST_GANDHI_JAYANTI},
    {12, 25, FEST_CHRISTMAS},
    {12, 31, FEST_NEW_YEARS_EVE},
};

// Explicit New Delhi panchang / India govt-list table (2026-2036; 2026-2030 for extras).
// Do NOT extrapolate outside listed years.
static const MovingFestRow kMovingFestivals[] = {
    // Holi (2026-2036, govt-list dates)
    {2026, 3,  4,  FEST_HOLI}, {2027, 3,  23, FEST_HOLI}, {2028, 3,  12, FEST_HOLI},
    {2029, 3,  1,  FEST_HOLI}, {2030, 3,  20, FEST_HOLI}, {2031, 3,  10, FEST_HOLI},
    {2032, 3,  27, FEST_HOLI}, {2033, 3,  16, FEST_HOLI}, {2034, 3,  5,  FEST_HOLI},
    {2035, 3,  24, FEST_HOLI}, {2036, 3,  13, FEST_HOLI},

    // Raksha Bandhan (2026-2036)
    {2026, 8,  28, FEST_RAKSHA_BANDHAN}, {2027, 8,  17, FEST_RAKSHA_BANDHAN},
    {2028, 8,  5,  FEST_RAKSHA_BANDHAN}, {2029, 8,  24, FEST_RAKSHA_BANDHAN},
    {2030, 8,  13, FEST_RAKSHA_BANDHAN}, {2031, 8,  3,  FEST_RAKSHA_BANDHAN},
    {2032, 8,  21, FEST_RAKSHA_BANDHAN}, {2033, 8,  10, FEST_RAKSHA_BANDHAN},
    {2034, 8,  29, FEST_RAKSHA_BANDHAN}, {2035, 8,  18, FEST_RAKSHA_BANDHAN},
    {2036, 8,  7,  FEST_RAKSHA_BANDHAN},

    // Janmashtami (2026-2036)
    {2026, 9,  4,  FEST_JANMASHTAMI}, {2027, 8,  25, FEST_JANMASHTAMI},
    {2028, 8,  13, FEST_JANMASHTAMI}, {2029, 9,  1,  FEST_JANMASHTAMI},
    {2030, 8,  21, FEST_JANMASHTAMI}, {2031, 8,  10, FEST_JANMASHTAMI},
    {2032, 8,  28, FEST_JANMASHTAMI}, {2033, 8,  17, FEST_JANMASHTAMI},
    {2034, 9,  5,  FEST_JANMASHTAMI}, {2035, 8,  26, FEST_JANMASHTAMI},
    {2036, 8,  15, FEST_JANMASHTAMI},

    // Ganesh Chaturthi (2026-2036)
    {2026, 9,  14, FEST_GANESH_CHATURTHI}, {2027, 9,  4,  FEST_GANESH_CHATURTHI},
    {2028, 8,  23, FEST_GANESH_CHATURTHI}, {2029, 9,  11, FEST_GANESH_CHATURTHI},
    {2030, 9,  1,  FEST_GANESH_CHATURTHI}, {2031, 9,  20, FEST_GANESH_CHATURTHI},
    {2032, 9,  8,  FEST_GANESH_CHATURTHI}, {2033, 8,  28, FEST_GANESH_CHATURTHI},
    {2034, 9,  16, FEST_GANESH_CHATURTHI}, {2035, 9,  5,  FEST_GANESH_CHATURTHI},
    {2036, 8,  24, FEST_GANESH_CHATURTHI},

    // Dussehra (2026-2036)
    {2026, 10, 20, FEST_DUSSEHRA}, {2027, 10, 9,  FEST_DUSSEHRA},
    {2028, 9,  27, FEST_DUSSEHRA}, {2029, 10, 16, FEST_DUSSEHRA},
    {2030, 10, 6,  FEST_DUSSEHRA}, {2031, 10, 25, FEST_DUSSEHRA},
    {2032, 10, 14, FEST_DUSSEHRA}, {2033, 10, 3,  FEST_DUSSEHRA},
    {2034, 10, 22, FEST_DUSSEHRA}, {2035, 10, 11, FEST_DUSSEHRA},
    {2036, 9,  29, FEST_DUSSEHRA},

    // Diwali (2026-2036)
    {2026, 11, 8,  FEST_DIWALI}, {2027, 10, 29, FEST_DIWALI},
    {2028, 10, 17, FEST_DIWALI}, {2029, 11, 5,  FEST_DIWALI},
    {2030, 10, 26, FEST_DIWALI}, {2031, 11, 14, FEST_DIWALI},
    {2032, 11, 2,  FEST_DIWALI}, {2033, 10, 22, FEST_DIWALI},
    {2034, 11, 10, FEST_DIWALI}, {2035, 10, 30, FEST_DIWALI},
    {2036, 10, 18, FEST_DIWALI},

    // Eid al-Fitr (expected, moon sighting may shift by a day; 2026-2036)
    {2026, 3,  21, FEST_EID_FITR}, {2027, 3,  10, FEST_EID_FITR},
    {2028, 2,  27, FEST_EID_FITR}, {2029, 2,  15, FEST_EID_FITR},
    {2030, 2,  4,  FEST_EID_FITR}, {2031, 1,  25, FEST_EID_FITR},
    {2032, 1,  15, FEST_EID_FITR}, {2033, 1,  3,  FEST_EID_FITR},
    {2034, 12, 13, FEST_EID_FITR}, {2035, 12, 2,  FEST_EID_FITR},
    {2036, 11, 20, FEST_EID_FITR},

    // Eid al-Adha (expected, moon sighting may shift by a day; 2026-2036)
    {2026, 5,  27, FEST_EID_ADHA}, {2027, 5,  17, FEST_EID_ADHA},
    {2028, 5,  6,  FEST_EID_ADHA}, {2029, 4,  25, FEST_EID_ADHA},
    {2030, 4,  14, FEST_EID_ADHA}, {2031, 4,  3,  FEST_EID_ADHA},
    {2032, 3,  22, FEST_EID_ADHA}, {2033, 3,  12, FEST_EID_ADHA},
    {2034, 3,  2,  FEST_EID_ADHA}, {2035, 2,  19, FEST_EID_ADHA},
    {2036, 2,  8,  FEST_EID_ADHA},

    // Good Friday (2026-2036)
    {2026, 4,  3,  FEST_GOOD_FRIDAY}, {2027, 3,  26, FEST_GOOD_FRIDAY},
    {2028, 4,  14, FEST_GOOD_FRIDAY}, {2029, 3,  30, FEST_GOOD_FRIDAY},
    {2030, 4,  19, FEST_GOOD_FRIDAY}, {2031, 4,  11, FEST_GOOD_FRIDAY},
    {2032, 3,  26, FEST_GOOD_FRIDAY}, {2033, 4,  15, FEST_GOOD_FRIDAY},
    {2034, 4,  7,  FEST_GOOD_FRIDAY}, {2035, 3,  23, FEST_GOOD_FRIDAY},
    {2036, 4,  11, FEST_GOOD_FRIDAY},

    // Mahavir Jayanti (2026-2036)
    {2026, 3,  31, FEST_MAHAVIR_JAYANTI}, {2027, 4,  19, FEST_MAHAVIR_JAYANTI},
    {2028, 4,  7,  FEST_MAHAVIR_JAYANTI}, {2029, 4,  26, FEST_MAHAVIR_JAYANTI},
    {2030, 4,  16, FEST_MAHAVIR_JAYANTI}, {2031, 4,  5,  FEST_MAHAVIR_JAYANTI},
    {2032, 4,  23, FEST_MAHAVIR_JAYANTI}, {2033, 4,  12, FEST_MAHAVIR_JAYANTI},
    {2034, 4,  1,  FEST_MAHAVIR_JAYANTI}, {2035, 4,  20, FEST_MAHAVIR_JAYANTI},
    {2036, 4,  8,  FEST_MAHAVIR_JAYANTI},

    // Buddha Purnima (2026-2036)
    {2026, 5,  1,  FEST_BUDDHA_PURNIMA}, {2027, 5,  20, FEST_BUDDHA_PURNIMA},
    {2028, 5,  8,  FEST_BUDDHA_PURNIMA}, {2029, 5,  27, FEST_BUDDHA_PURNIMA},
    {2030, 5,  17, FEST_BUDDHA_PURNIMA}, {2031, 5,  7,  FEST_BUDDHA_PURNIMA},
    {2032, 5,  25, FEST_BUDDHA_PURNIMA}, {2033, 5,  14, FEST_BUDDHA_PURNIMA},
    {2034, 5,  3,  FEST_BUDDHA_PURNIMA}, {2035, 5,  22, FEST_BUDDHA_PURNIMA},
    {2036, 5,  10, FEST_BUDDHA_PURNIMA},

    // Guru Nanak Jayanti (2026-2036)
    {2026, 11, 24, FEST_GURU_NANAK_JAYANTI}, {2027, 11, 14, FEST_GURU_NANAK_JAYANTI},
    {2028, 11, 2,  FEST_GURU_NANAK_JAYANTI}, {2029, 11, 21, FEST_GURU_NANAK_JAYANTI},
    {2030, 11, 10, FEST_GURU_NANAK_JAYANTI}, {2031, 11, 28, FEST_GURU_NANAK_JAYANTI},
    {2032, 11, 17, FEST_GURU_NANAK_JAYANTI}, {2033, 11, 6,  FEST_GURU_NANAK_JAYANTI},
    {2034, 11, 25, FEST_GURU_NANAK_JAYANTI}, {2035, 11, 15, FEST_GURU_NANAK_JAYANTI},
    {2036, 11, 3,  FEST_GURU_NANAK_JAYANTI},

    // Extra Delhi-table festivals (2026-2030 only; never extrapolated)
    {2026, 3,  26, FEST_RAM_NAVAMI}, {2027, 4,  15, FEST_RAM_NAVAMI},
    {2028, 4,  3,  FEST_RAM_NAVAMI}, {2029, 4,  23, FEST_RAM_NAVAMI},
    {2030, 4,  12, FEST_RAM_NAVAMI},

    {2026, 10, 11, FEST_NAVRATRI_START}, {2027, 9,  30, FEST_NAVRATRI_START},
    {2028, 9,  19, FEST_NAVRATRI_START}, {2029, 10, 8,  FEST_NAVRATRI_START},
    {2030, 9,  28, FEST_NAVRATRI_START},

    {2026, 10, 29, FEST_KARWA_CHAUTH}, {2027, 10, 18, FEST_KARWA_CHAUTH},
    {2028, 10, 7,  FEST_KARWA_CHAUTH}, {2029, 10, 26, FEST_KARWA_CHAUTH},
    {2030, 10, 15, FEST_KARWA_CHAUTH},

    {2026, 11, 15, FEST_CHHATH}, {2027, 11, 4,  FEST_CHHATH},
    {2028, 10, 23, FEST_CHHATH}, {2029, 11, 11, FEST_CHHATH},
    {2030, 11, 1,  FEST_CHHATH},
};

static inline bool isLeapYear(int y) {
  return ((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0);
}

static inline int daysInMonth(int y, int m) {
  static const uint8_t kDim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (m < 1 || m > 12)
    return 0;
  if (m == 2 && isLeapYear(y))
    return 29;
  return kDim[m - 1];
}

static inline bool isBirthdayOn(int year, int month, int day,
                                uint8_t bdayM, uint8_t bdayD) {
  if (bdayM == 0 || bdayD == 0)
    return false;
  if (bdayM == 2 && bdayD == 29) {
    return isLeapYear(year) ? (month == 2 && day == 29)
                            : (month == 2 && day == 28);
  }
  return (month == (int)bdayM && day == (int)bdayD);
}

static int collectOnDate(int year, int month, int day,
                         uint8_t bdayM, uint8_t bdayD,
                         FestivalId out[2]) {
  out[0] = FEST_NONE;
  out[1] = FEST_NONE;
  int found = 0;

  // Birthday always wins for the cameo slot.
  if (isBirthdayOn(year, month, day, bdayM, bdayD)) {
    out[found++] = FEST_BIRTHDAY;
  }

  for (size_t i = 0; i < sizeof(kFixedFestivals) / sizeof(kFixedFestivals[0]); i++) {
    if (kFixedFestivals[i].month == month && kFixedFestivals[i].day == day) {
      if (found < 2)
        out[found++] = kFixedFestivals[i].id;
    }
  }

  if (festivalTableCoversYear(year)) {
    for (size_t i = 0; i < sizeof(kMovingFestivals) / sizeof(kMovingFestivals[0]); i++) {
      const MovingFestRow &r = kMovingFestivals[i];
      if ((int)r.year == year && (int)r.month == month && (int)r.day == day) {
        if (found == 0 || out[0] != r.id) {
          if (found < 2)
            out[found++] = r.id;
        }
      }
    }
  }

  // Keep non-birthday collisions ordered by enum id.
  if (found == 2 && out[0] != FEST_BIRTHDAY && out[1] < out[0]) {
    FestivalId tmp = out[0];
    out[0] = out[1];
    out[1] = tmp;
  }
  return found;
}

} // namespace

bool festivalIsValidMonthDay(int month, int day) {
  static const uint8_t kMaxDay[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (month < 1 || month > 12)
    return false;
  return (day >= 1 && day <= kMaxDay[month - 1]);
}

const char *festivalMonthName(int month) {
  static const char *const kMonths[12] = {
      "January", "February", "March", "April", "May", "June",
      "July", "August", "September", "October", "November", "December"};
  if (month < 1 || month > 12)
    return "";
  return kMonths[month - 1];
}

int festivalDaysUntilBirthday(int year, int month, int day,
                              uint8_t birthdayMonth, uint8_t birthdayDay,
                              int *nextYear, int *nextMonth, int *nextDay) {
  if (!festivalIsValidMonthDay((int)birthdayMonth, (int)birthdayDay) ||
      year < 1970 || month < 1 || month > 12 ||
      day < 1 || day > daysInMonth(year, month)) {
    return -1;
  }
  if (isBirthdayOn(year, month, day, birthdayMonth, birthdayDay)) {
    if (nextYear)  *nextYear = year;
    if (nextMonth) *nextMonth = month;
    if (nextDay)   *nextDay = day;
    return 0;
  }
  int y = year, m = month, d = day;
  for (int step = 1; step <= 366; step++) {
    d++;
    if (d > daysInMonth(y, m)) {
      d = 1;
      m++;
      if (m > 12) {
        m = 1;
        y++;
      }
    }
    if (isBirthdayOn(y, m, d, birthdayMonth, birthdayDay)) {
      if (nextYear)  *nextYear = y;
      if (nextMonth) *nextMonth = m;
      if (nextDay)   *nextDay = d;
      return step;
    }
  }
  return -1;
}

bool festivalTableCoversYear(int year) {
  return (year >= 2026 && year <= 2036);
}

const FestivalInfo *festivalInfo(FestivalId id) {
  if (id >= FEST_COUNT)
    return &kFestivalTable[FEST_NONE];
  return &kFestivalTable[id];
}

FestivalId festivalOnDate(int year, int month, int day,
                          uint8_t birthdayMonth, uint8_t birthdayDay) {
  FestivalId hits[2];
  collectOnDate(year, month, day, birthdayMonth, birthdayDay, hits);
  return hits[0];
}

FestivalId festivalSecondOnDate(int year, int month, int day,
                                uint8_t birthdayMonth, uint8_t birthdayDay) {
  FestivalId hits[2];
  collectOnDate(year, month, day, birthdayMonth, birthdayDay, hits);
  return hits[1];
}

FestivalId festivalNextAfter(int year, int month, int day,
                             uint8_t birthdayMonth, uint8_t birthdayDay,
                             int maxDays, int *daysAway) {
  if (daysAway)
    *daysAway = -1;
  if (maxDays <= 0 || year < 1970 || month < 1 || month > 12 ||
      day < 1 || day > daysInMonth(year, month)) {
    return FEST_NONE;
  }
  int y = year, m = month, d = day;
  for (int step = 1; step <= maxDays; step++) {
    d++;
    if (d > daysInMonth(y, m)) {
      d = 1;
      m++;
      if (m > 12) {
        m = 1;
        y++;
      }
    }
    FestivalId f = festivalOnDate(y, m, d, birthdayMonth, birthdayDay);
    if (f != FEST_NONE) {
      if (daysAway)
        *daysAway = step;
      return f;
    }
  }
  return FEST_NONE;
}
