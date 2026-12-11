#include <actuators/HeaterController.h>

#include <Arduino.h>
#include <math.h>
#include <string.h>
#include <app_config.h>

const char* heaterModeName(HeaterMode mode) {
  switch (mode) {
    case HeaterMode::On:   return "on";
    case HeaterMode::Auto: return "auto";
    case HeaterMode::Off:
    default:               return "off";
  }
}

bool parseHeaterMode(const char* name, HeaterMode& out) {
  if (name == nullptr) return false;
  if (strcmp(name, "off") == 0)  { out = HeaterMode::Off;  return true; }
  if (strcmp(name, "on") == 0)   { out = HeaterMode::On;   return true; }
  if (strcmp(name, "auto") == 0) { out = HeaterMode::Auto; return true; }
  return false;
}

bool isValidHeaterConfig(const HeaterConfig& cfg, const char*& error) {
  if (isnan(cfg.onBelowC) || isnan(cfg.offAboveC) ||
      cfg.onBelowC < AppConfig::kHeaterMinSetpointC ||
      cfg.offAboveC > AppConfig::kHeaterMaxSetpointC) {
    error = "threshold_out_of_range";
    return false;
  }
  if (cfg.offAboveC - cfg.onBelowC < AppConfig::kHeaterMinHysteresisC) {
    error = "invalid_hysteresis";
    return false;
  }
  error = nullptr;
  return true;
}

void HeaterController::begin(int8_t pin, bool activeHigh) {
  _pin        = pin;
  _activeHigh = activeHigh;
  if (_pin < 0) return;
  // Drive OFF before switching the pin to output so the relay never blips on.
  digitalWrite(_pin, _activeHigh ? LOW : HIGH);
  pinMode(_pin, OUTPUT);
  _drive(false);
}

void HeaterController::setConfig(const HeaterConfig& cfg) {
  _cfg       = cfg;
  _forceEval = true;
}

void HeaterController::_drive(bool on) {
  _relayOn = on;
  if (_pin < 0) return;
  digitalWrite(_pin, (on == _activeHigh) ? HIGH : LOW);
}

void HeaterController::forceOff(const char* reason) {
  _drive(false);
  _reason    = reason;
  _forceEval = true;
}

bool HeaterController::service(uint32_t nowMs, bool hasTemp, float tempC) {
  if (_pin < 0) return false;

  _hasTemp = hasTemp;
  if (hasTemp) _lastTempC = tempC;

  bool        want   = _relayOn;
  const char* reason = _reason;

  if (hasTemp && tempC >= AppConfig::kHeaterHardMaxC) {
    want = false;  reason = "hard-max";
  } else if (_cfg.mode == HeaterMode::Off) {
    want = false;  reason = "manual";
  } else if (_cfg.mode == HeaterMode::On) {
    want = true;   reason = "manual";
  } else if (!hasTemp) {
    want = false;  reason = "no-sensor";
  } else if (tempC < _cfg.onBelowC) {
    want = true;   reason = "below-threshold";
  } else if (tempC > _cfg.offAboveC) {
    want = false;  reason = "above-threshold";
  } else {
    reason = "in-band";  // hysteresis: keep the current state
  }

  _reason = reason;
  bool forced = _forceEval;
  _forceEval  = false;

  if (want == _relayOn) return false;

  // Switching OFF is always immediate (safety). Switching ON is rate-limited
  // to protect the relay, except right after a config change.
  if (want && !forced && _everSwitched &&
      (nowMs - _lastSwitchMs) < AppConfig::kHeaterMinSwitchIntervalMs) {
    return false;
  }

  _drive(want);
  _lastSwitchMs = nowMs;
  _everSwitched = true;
  return true;
}
