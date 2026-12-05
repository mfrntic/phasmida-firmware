#pragma once

#include <stdint.h>

// Wrap-safe millis() deadline check. `millis()` wraps every ~49.7 days, so a
// plain `now >= deadline` breaks when `deadline = millis() + x` wraps past
// zero (the check is then true on every loop until `now` wraps as well).
// Comparing the signed difference stays correct as long as deadlines are
// scheduled less than ~24.8 days ahead and are refreshed at least that often.
// For timers that may sit idle longer, prefer `now - lastAt >= intervalMs`.
inline bool millisReached(uint32_t now, uint32_t deadline) {
  return static_cast<int32_t>(now - deadline) >= 0;
}
