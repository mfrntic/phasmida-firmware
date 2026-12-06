#pragma once

#include <math.h>
#include <stdint.h>
#include <app_config.h>

// Per-device settings of the external RGB chain (set-config, NVS).
//
// WS2812/SK6812 chains are write-only, so the device cannot detect how many
// LEDs are attached: the user states it. The count drives both how many LEDs
// are lit and the current estimate behind the current limit.
//
// The current is not measured. It is estimated from the colour sent to each
// LED (kRgbLedChannelMa per fully driven channel + kRgbLedIdleMa per LED);
// when the estimate exceeds maxCurrentA the chain is dimmed to stay below it.
struct RgbUnitConfig {
  uint8_t ledCount    = AppConfig::kRgbUnitLedCount;
  float   maxCurrentA = 0.0f;  // 0 = no limit
};

inline bool isValidRgbLedCount(int count) {
  return count >= 1 && count <= AppConfig::kRgbUnitLedCount;
}

inline bool isValidRgbMaxCurrentA(float amps) {
  return !isnan(amps) &&
         (amps == 0.0f || (amps >= AppConfig::kRgbMinCurrentLimitA &&
                           amps <= AppConfig::kRgbMaxCurrentLimitA));
}
