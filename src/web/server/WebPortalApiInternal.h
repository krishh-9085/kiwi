#pragma once
#include "core/CoreTypes.h"
#include <Arduino.h>

String escJson(const String &s);
void invalidateStatusCache();
bool tryParseEyeSkinArg(const String &raw, EyeSkin &outSkin);
EyeSkin parseEyeSkinArg(const String &raw);
bool parseStrictInt(const String &raw, int &outVal);
bool parseStrictFloat(const String &raw, float &outVal);

inline bool parsePortalBool(const String &v) {
  return (v == "1" || v == "true" || v == "on");
}
