#pragma once

#include <stdint.h>
#include <string.h>

// What is plugged into a port shared by the external RGB chain and the heater
// relay (CoreS3 PORT.C, G17). Neither accessory can be detected electrically,
// so the user picks it; the choice lives in NVS and takes effect after reboot.
// Default `None`: a freshly flashed device drives neither.
enum class AccessoryPortUse : uint8_t { None = 0, Rgb = 1, Relay = 2 };

inline const char* accessoryPortUseName(AccessoryPortUse use) {
  switch (use) {
    case AccessoryPortUse::Rgb:   return "rgb";
    case AccessoryPortUse::Relay: return "relay";
    case AccessoryPortUse::None:
    default:                      return "none";
  }
}

inline bool parseAccessoryPortUse(const char* name, AccessoryPortUse& out) {
  if (name == nullptr) return false;
  if (strcmp(name, "none") == 0)  { out = AccessoryPortUse::None;  return true; }
  if (strcmp(name, "rgb") == 0)   { out = AccessoryPortUse::Rgb;   return true; }
  if (strcmp(name, "relay") == 0) { out = AccessoryPortUse::Relay; return true; }
  return false;
}
