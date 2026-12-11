#pragma once

#include <stdint.h>

// Heater thermostat driving a single relay (M5Stack Mini 3A Relay Unit).
//
// Modes:
//   off  — relay always OFF (default; a fresh device never heats on its own)
//   on   — relay ON (manual / testing); still subject to the hard cut-off
//   auto — thermostat: ON below `onBelowC`, OFF above `offAboveC`, the band in
//          between keeps the current state (hysteresis)
//
// Runs entirely on the device, so heating keeps working without a cloud
// connection. Fail-safe rules, applied in every mode:
//   - relay is OFF at boot until the first evaluation
//   - temperature >= kHeaterHardMaxC forces OFF (manual "on" included)
//   - in auto mode, no fresh temperature reading forces OFF
enum class HeaterMode : uint8_t { Off = 0, On = 1, Auto = 2 };

const char* heaterModeName(HeaterMode mode);
bool        parseHeaterMode(const char* name, HeaterMode& out);

struct HeaterConfig {
  HeaterMode mode      = HeaterMode::Off;
  float      onBelowC  = 20.0f;
  float      offAboveC = 25.0f;
};

// Validates thresholds against the AppConfig limits. On failure `error` is a
// static string naming the reason.
bool isValidHeaterConfig(const HeaterConfig& cfg, const char*& error);

class HeaterController {
 public:
  // `pin` < 0 means no relay on this board: supported() is false and the
  // relay is never driven.
  void begin(int8_t pin, bool activeHigh);
  bool supported() const { return _pin >= 0; }

  // Applies a (validated) config; the next service() re-evaluates immediately.
  void setConfig(const HeaterConfig& cfg);
  const HeaterConfig& config() const { return _cfg; }

  // Evaluate and drive the relay. `hasTemp` = a fresh reading is available.
  // Returns true when the relay state changed during this call.
  bool service(uint32_t nowMs, bool hasTemp, float tempC);

  // Switch the relay off right now, outside the thermostat (e.g. before an
  // OTA reboot). The next service() re-evaluates normally.
  void forceOff(const char* reason);

  bool        relayOn() const { return _relayOn; }
  // Why the relay is in its current state: "manual", "below-threshold",
  // "above-threshold", "in-band", "no-sensor", "hard-max", "not-evaluated".
  const char* reason() const { return _reason; }
  bool        hasTemperature() const { return _hasTemp; }
  float       lastTemperatureC() const { return _lastTempC; }

 private:
  void _drive(bool on);

  int8_t       _pin        = -1;
  bool         _activeHigh = true;
  HeaterConfig _cfg{};
  bool         _relayOn    = false;
  bool         _forceEval  = true;
  bool         _everSwitched = false;
  uint32_t     _lastSwitchMs = 0;
  bool         _hasTemp    = false;
  float        _lastTempC  = 0.0f;
  const char*  _reason     = "not-evaluated";
};
