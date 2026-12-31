#pragma once
#include <Arduino.h>

#define MAX_PERSISTENT_MEMORIES 16

struct MemoryProfile {
  String userName;
  String friendsFamily;
  String memories[MAX_PERSISTENT_MEMORIES];
  int memoryCount;
  String pendingFollowUp;
  uint32_t followUpSetTime;
  bool followUpTriggered;
};

extern MemoryProfile kiwiMemory;

void initMemory();
bool saveMemory();
void flushPendingMemorySave();
bool setOwnerName(const String &name);
void setOwnerNameNoSave(const String &name);
String getOwnerName();
bool setFriendsFamily(const String &ff);
void setFriendsFamilyNoSave(const String &ff);
void addFriendOrFamilyNoSave(const String &entry);
String getFriendsFamily();
bool addMemoryFactNoSave(const String &fact, bool stampDate = true);
bool removeMemoryFact(int index);
bool syncMemoryFacts(const String *facts, int count);
bool clearAllMemory();

String getFormattedMemoryPrompt();
String getFormattedMemoryPromptForQuery(const String &query, int maxFacts = 6);
void setActiveMemoryQuery(const String &query);
void parseAndSaveMemoriesFromLlm(String &response);

bool hasPendingFollowUp();
String popPendingFollowUp();
void clearPendingFollowUp();
void setPendingFollowUpNoSave(const String &q);
