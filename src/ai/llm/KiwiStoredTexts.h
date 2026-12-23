#pragma once
#include <Arduino.h>
#include <stddef.h>

// Canonical fixed texts stored in flash so the LLM never paraphrases or mixes scripts.
struct KiwiStoredTextEntry {
  const char *name;
  const char *const *keywords;
  size_t keywordCount;
  const char *text;
};

static const char kHanumanChalisaText[] =
    "Shri Guru Charan Saroj Raj, Nij Man Mukur Sudhari.\n"
    "Barnau Raghuvar Bimal Jasu, Jo Dayaku Phal Chari.\n"
    "Buddhiheen Tanu Janike, Sumirau Pavan Kumar.\n"
    "Bal Buddhi Vidya Dehu Mohi, Harahu Kalesh Vikar.\n"
    "Jai Hanuman Gyan Gun Sagar.\n"
    "Jai Kapis Tihun Lok Ujagar.\n"
    "Ram Doot Atulit Bal Dhama.\n"
    "Anjani Putra Pavan Sut Nama.\n"
    "Mahabir Bikram Bajrangi.\n"
    "Kumati Nivar Sumati Ke Sangi.\n"
    "Kanchan Baran Biraj Subesa.\n"
    "Kanan Kundal Kunchit Kesa.\n"
    "Hath Vajra Aur Dhwaja Biraje.\n"
    "Kandhe Moonj Janeu Saje.\n"
    "Shankar Suvan Kesari Nandan.\n"
    "Tej Pratap Maha Jag Bandan.\n"
    "Vidyavan Guni Ati Chatur.\n"
    "Ram Kaj Karibe Ko Aatur.\n"
    "Prabhu Charitra Sunibe Ko Rasiya.\n"
    "Ram Lakhan Sita Man Basiya.\n"
    "Sukshma Roop Dhari Siyahi Dikhawa.\n"
    "Vikat Roop Dhari Lanka Jarawa.\n"
    "Bhim Roop Dhari Asur Sanhare.\n"
    "Ramchandra Ke Kaj Sanware.\n"
    "Laye Sanjivan Lakhan Jiyaye.\n"
    "Shri Raghubir Harashi Ur Laye.\n"
    "Raghupati Kinhi Bahut Badai.\n"
    "Tum Mam Priya Bharat-hi Sam Bhai.\n"
    "Sahas Badan Tumharo Jas Gavein.\n"
    "As Kahi Shripati Kanth Lagavein.\n"
    "Sankadik Brahmadi Munisa.\n"
    "Narad Sarad Sahit Ahisa.\n"
    "Jam Kuber Digpal Jahan Te.\n"
    "Kabi Kobid Kahi Sake Kahan Te.\n"
    "Tum Upkar Sugrivahin Kinha.\n"
    "Ram Milaye Raj Pad Dinha.\n"
    "Tumharo Mantra Vibhishan Mana.\n"
    "Lankeshwar Bhaye Sab Jag Jana.\n"
    "Jug Sahasra Jojan Par Bhanu.\n"
    "Lilyo Tahi Madhur Phal Janu.\n"
    "Prabhu Mudrika Meli Mukh Mahi.\n"
    "Jaladhi Langhi Gaye Acharaj Nahi.\n"
    "Durgam Kaj Jagat Ke Jete.\n"
    "Sugam Anugraha Tumhare Tete.\n"
    "Ram Duare Tum Rakhware.\n"
    "Hot Na Agya Binu Paisare.\n"
    "Sab Sukh Lahei Tumhari Sarna.\n"
    "Tum Rakshak Kahu Ko Darna.\n"
    "Apan Tej Samharo Aape.\n"
    "Teenon Lok Hank Te Kanpe.\n"
    "Bhoot Pisach Nikat Nahi Aave.\n"
    "Mahabir Jab Nam Sunave.\n"
    "Nase Rog Hare Sab Pira.\n"
    "Japat Nirantar Hanumat Bira.\n"
    "Sankat Te Hanuman Chhudave.\n"
    "Man Kram Vachan Dhyan Jo Lave.\n"
    "Sab Par Ram Tapasvi Raja.\n"
    "Tin Ke Kaj Sakal Tum Saja.\n"
    "Aur Manorath Jo Koi Lave.\n"
    "Soi Amit Jeevan Phal Pave.\n"
    "Charon Jug Partap Tumhara.\n"
    "Hai Parsiddh Jagat Ujiyara.\n"
    "Sadhu Sant Ke Tum Rakhware.\n"
    "Asur Nikandan Ram Dulare.\n"
    "Ashta Siddhi Nau Nidhi Ke Data.\n"
    "As Bar Din Janaki Mata.\n"
    "Ram Rasayan Tumhare Pasa.\n"
    "Sada Raho Raghupati Ke Dasa.\n"
    "Tumhare Bhajan Ram Ko Pave.\n"
    "Janam Janam Ke Dukh Bisrave.\n"
    "Ant Kal Raghubar Pur Jayi.\n"
    "Jahan Janam Hari Bhakt Kahayi.\n"
    "Aur Devta Chitt Na Dharai.\n"
    "Hanumat Sei Sarb Sukh Karai.\n"
    "Sankat Kate Mite Sab Pira.\n"
    "Jo Sumire Hanumat Balbira.\n"
    "Jai Jai Jai Hanuman Gosain.\n"
    "Kripa Karahu Gurudev Ki Nain.\n"
    "Jo Sat Bar Path Kar Koi.\n"
    "Chhutahi Bandi Maha Sukh Hoi.\n"
    "Jo Yah Padhe Hanuman Chalisa.\n"
    "Hoye Siddhi Sakhi Gaurisa.\n"
    "Tulsidas Sada Hari Chera.\n"
    "Keejai Nath Hriday Mah Dera.\n"
    "Pavan Tanay Sankat Haran, Mangal Murati Roop.\n"
    "Ram Lakhan Sita Sahit, Hriday Basahu Sur Bhoop.\n"
    "Jai Shri Ram. Jai Hanuman.";

static const char *const kHanumanChalisaKeywords[] = {
    "chalisa",
    "chaalisa",
    "chaleesa",
    "चालीसा",
};

static const KiwiStoredTextEntry kKiwiStoredTexts[] = {
    {"Hanuman Chalisa", kHanumanChalisaKeywords,
     sizeof(kHanumanChalisaKeywords) / sizeof(kHanumanChalisaKeywords[0]),
     kHanumanChalisaText},
};

static inline const KiwiStoredTextEntry *findStoredTextMatch(const String &question) {
  String q = question;
  q.toLowerCase();
  q.trim();
  if (q.length() == 0)
    return nullptr;

  // Guard against meta/factual questions (e.g. "who wrote Hanuman Chalisa")
  if (q.indexOf("kisne") >= 0 || q.indexOf("who wrote") >= 0 ||
      q.indexOf("meaning") >= 0 || q.indexOf("arth") >= 0 ||
      q.indexOf("kab ") >= 0) {
    return nullptr;
  }

  for (const auto &entry : kKiwiStoredTexts) {
    for (size_t i = 0; i < entry.keywordCount; i++) {
      if (q.indexOf(entry.keywords[i]) >= 0) {
        return &entry;
      }
    }
  }

  // Fuzzy fallback for STT garbling: "hanuman" / "हनुमान" + recitation verb
  bool hasHanuman = (q.indexOf("hanuman") >= 0 || q.indexOf("हनुमान") >= 0);
  bool hasReciteVerb = (q.indexOf("sunao") >= 0 || q.indexOf("suna") >= 0 ||
                        q.indexOf("recite") >= 0 || q.indexOf("padho") >= 0 ||
                        q.indexOf("bolo") >= 0 || q.indexOf("सुना") >= 0);
  if (hasHanuman && hasReciteVerb) {
    return &kKiwiStoredTexts[0];
  }
  return nullptr;
}
