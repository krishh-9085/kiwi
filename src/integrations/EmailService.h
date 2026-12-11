#pragma once
#include <Arduino.h>
#include <atomic>
#include <vector>

struct KiwiEmailItem {
  String id;
  String from;
  String subject;
  String snippet;
  bool unread = false;
};

extern std::atomic<uint32_t> emailScreenUntil;

// Normalizes either a full Apps Script /exec URL or a bare Deployment ID ("AKfy...")
String sanitizeEmailBridgeUrl(const String &raw);

bool isEmailBridgeConfigured();
bool isEmailFetchRunning();

// Fetches emails synchronously from the configured Google Apps Script Web App.
// mode: "unread" or "latest", limit: 1..5
bool fetchEmails(const char *mode, int limit,
                 std::vector<KiwiEmailItem> &outMails, int &outUnreadCount,
                 String *outError = nullptr);

// Reads cached latest emails when fresh (< maxAgeMs), or sets card preview for target mail
bool getCachedLatestEmails(uint32_t maxAgeMs, int minCount,
                           std::vector<KiwiEmailItem> &outMails,
                           int &outUnreadCount);
void setEmailAlertCardPreview(const String &from, const String &subject);

// Triggers a non-blocking background unread check (respects poll interval unless forceNow=true).
bool checkEmailNowAsync();
void resetEmailPollBaseline();

// Called frequently from Kiwi loop(): launches background polls on schedule
// and delivers queued new-mail OLED + chime + optional voice alerts when idle.
void checkEmailNotifications();

// Snapshot for OLED Email Card & Web UI status telemetry
void getEmailAlertCardData(String &outFrom, String &outSubject, int &outUnread);
String getLastEmailSummaryText();
int getLastEmailUnreadCount();
uint32_t getLastEmailCheckedAt();
String getLastEmailError();
