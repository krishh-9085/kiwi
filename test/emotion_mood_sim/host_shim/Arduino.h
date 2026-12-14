#pragma once
#include <stdint.h>
#include <stddef.h>

// Minimal host shim so CoreTypes.h / BehaviorConfig.h compile without ESP32 Arduino SDK.
class String {
public:
  String() = default;
  String(const char *) {}
};

class IPAddress {};
