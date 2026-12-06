#include <ConfigStore.h>
#include <app_config.h>

bool ConfigStore::begin() {
  _open = _prefs.begin(AppConfig::kNvsNamespace, false);
  return _open;
}

bool ConfigStore::hasWifiCredentials() {
  if (!_open) {
    return false;
  }
  return !_prefs.getString(AppConfig::kNvsWifiSsid, "").isEmpty();
}

void ConfigStore::loadDefaults() {
  if (!_open) {
    return;
  }

  if (_prefs.getString(AppConfig::kNvsMqttHost, "").isEmpty()) {
    _prefs.putString(AppConfig::kNvsMqttHost, AppConfig::kDefaultMqttHost);
  }
  if (_prefs.getUShort(AppConfig::kNvsMqttPort, 0) == 0) {
    _prefs.putUShort(AppConfig::kNvsMqttPort, AppConfig::kMqttDefaultPort);
  }
  if (_prefs.getUInt(AppConfig::kNvsTelemetryInterval, 0) == 0) {
    _prefs.putUInt(AppConfig::kNvsTelemetryInterval, AppConfig::kTelemetryIntervalMs);
  }

  // Migrate old/incorrect broker settings.
  String mqttHost = _prefs.getString(AppConfig::kNvsMqttHost, "");
  uint16_t mqttPort = _prefs.getUShort(AppConfig::kNvsMqttPort, 0);
  if (mqttHost == "10.0.2.2") {
    _prefs.putString(AppConfig::kNvsMqttHost, AppConfig::kDefaultMqttHost);
    _prefs.putUShort(AppConfig::kNvsMqttPort, AppConfig::kMqttDefaultPort);
  }
}

RuntimeConfig ConfigStore::load() {
  RuntimeConfig cfg;
  cfg.wifiSsid             = _prefs.getString(AppConfig::kNvsWifiSsid,          "");
  cfg.wifiPassword         = _prefs.getString(AppConfig::kNvsWifiPass,           "");
  cfg.mqttHost             = _prefs.getString(AppConfig::kNvsMqttHost,           AppConfig::kDefaultMqttHost);
  cfg.mqttPort             = _prefs.getUShort(AppConfig::kNvsMqttPort,           AppConfig::kMqttDefaultPort);
  cfg.telemetryIntervalMs  = _prefs.getUInt(  AppConfig::kNvsTelemetryInterval,  AppConfig::kTelemetryIntervalMs);
  cfg.soilDryMv            = _prefs.getUShort(AppConfig::kNvsSoilDryMv,          AppConfig::kSoilMoistureDryMv);
  cfg.soilWetMv            = _prefs.getUShort(AppConfig::kNvsSoilWetMv,          AppConfig::kSoilMoistureWetMv);

  if (cfg.mqttHost.isEmpty())     cfg.mqttHost     = AppConfig::kDefaultMqttHost;
  if (cfg.mqttPort == 0)          cfg.mqttPort     = AppConfig::kMqttDefaultPort;

  cfg.telemetryIntervalMs = constrain(cfg.telemetryIntervalMs,
                                      AppConfig::kMinTelemetryIntervalMs,
                                      AppConfig::kMaxTelemetryIntervalMs);

  // Never hand out an unusable pair (e.g. partially written NVS).
  if (!isValidSoilCalibration(cfg.soilDryMv, cfg.soilWetMv, AppConfig::kSoilMoistureMaxMv)) {
    cfg.soilDryMv = AppConfig::kSoilMoistureDryMv;
    cfg.soilWetMv = AppConfig::kSoilMoistureWetMv;
  }

  return cfg;
}

void ConfigStore::setTelemetryInterval(uint32_t ms) {
  if (_open) {
    _prefs.putUInt(AppConfig::kNvsTelemetryInterval, ms);
  }
}

void ConfigStore::setSoilCalibration(uint16_t dryMv, uint16_t wetMv) {
  if (_open) {
    _prefs.putUShort(AppConfig::kNvsSoilDryMv, dryMv);
    _prefs.putUShort(AppConfig::kNvsSoilWetMv, wetMv);
  }
}

void ConfigStore::clearSoilCalibration() {
  if (_open) {
    _prefs.remove(AppConfig::kNvsSoilDryMv);
    _prefs.remove(AppConfig::kNvsSoilWetMv);
  }
}

void ConfigStore::setWifi(const String& ssid, const String& pass) {
  if (_open) {
    _prefs.putString(AppConfig::kNvsWifiSsid, ssid);
    _prefs.putString(AppConfig::kNvsWifiPass, pass);
  }
}

void ConfigStore::clearWifi() {
  if (_open) {
    _prefs.remove(AppConfig::kNvsWifiSsid);
    _prefs.remove(AppConfig::kNvsWifiPass);
  }
}

void ConfigStore::setMqttBroker(const String& host, uint16_t port) {
  if (_open) {
    _prefs.putString(AppConfig::kNvsMqttHost, host);
    _prefs.putUShort(AppConfig::kNvsMqttPort, port);
  }
}

void ConfigStore::setTimezone(const String& posixTz) {
  if (_open) {
    _prefs.putString(AppConfig::kNvsTimezone, posixTz);
  }
}

String ConfigStore::loadTimezone() {
  if (!_open) {
    return "";
  }
  return _prefs.getString(AppConfig::kNvsTimezone, "");
}

bool ConfigStore::hasTimezoneConfigured() {
  if (!_open) {
    return false;
  }
  return !_prefs.getString(AppConfig::kNvsTimezone, "").isEmpty();
}

void ConfigStore::clear() {
  if (_open) {
    _prefs.clear();
  }
}

void ConfigStore::saveLightState(CRGB color, uint8_t brightness, const String& cmdId) {
  if (!_open) return;
  uint32_t packed = ((uint32_t)color.r << 16) | ((uint32_t)color.g << 8) | color.b;
  _prefs.putUInt(AppConfig::kNvsLightColor, packed);
  _prefs.putUChar(AppConfig::kNvsLightBrightness, brightness);
  _prefs.putString(AppConfig::kNvsLightCmdId, cmdId);
}

void ConfigStore::clearLightState() {
  if (!_open) return;
  _prefs.remove(AppConfig::kNvsLightColor);
  _prefs.remove(AppConfig::kNvsLightBrightness);
  _prefs.remove(AppConfig::kNvsLightCmdId);
}

PersistedLightState ConfigStore::loadLightState() {
  PersistedLightState s;
  if (!_open) return s;
  // Key presence check: if color key is missing, no state was ever saved
  if (!_prefs.isKey(AppConfig::kNvsLightColor)) return s;
  uint32_t packed = _prefs.getUInt(AppConfig::kNvsLightColor, 0);
  s.color         = CRGB((packed >> 16) & 0xFF, (packed >> 8) & 0xFF, packed & 0xFF);
  s.brightness    = _prefs.getUChar(AppConfig::kNvsLightBrightness, 0);
  s.cmdId         = _prefs.getString(AppConfig::kNvsLightCmdId, "");
  s.valid         = true;
  return s;
}

void ConfigStore::setLightLocalOverride(bool enabled) {
  if (!_open) return;
  _prefs.putBool(AppConfig::kNvsLightLocalOverride, enabled);
}

bool ConfigStore::isLightLocalOverrideActive() {
  if (!_open) return false;
  return _prefs.getBool(AppConfig::kNvsLightLocalOverride, false);
}

void ConfigStore::saveHeaterConfig(const HeaterConfig& cfg) {
  if (!_open) return;
  _prefs.putUChar(AppConfig::kNvsHeaterMode, static_cast<uint8_t>(cfg.mode));
  _prefs.putFloat(AppConfig::kNvsHeaterOnBelow, cfg.onBelowC);
  _prefs.putFloat(AppConfig::kNvsHeaterOffAbove, cfg.offAboveC);
}

HeaterConfig ConfigStore::loadHeaterConfig() {
  HeaterConfig defaults;
  if (!_open || !_prefs.isKey(AppConfig::kNvsHeaterMode)) return defaults;

  HeaterConfig cfg;
  uint8_t mode  = _prefs.getUChar(AppConfig::kNvsHeaterMode, 0);
  cfg.mode      = mode <= static_cast<uint8_t>(HeaterMode::Auto)
                    ? static_cast<HeaterMode>(mode) : HeaterMode::Off;
  cfg.onBelowC  = _prefs.getFloat(AppConfig::kNvsHeaterOnBelow, defaults.onBelowC);
  cfg.offAboveC = _prefs.getFloat(AppConfig::kNvsHeaterOffAbove, defaults.offAboveC);

  // Corrupt or out-of-range values: fail safe to the (OFF) defaults.
  const char* error = nullptr;
  if (!isValidHeaterConfig(cfg, error)) return defaults;
  return cfg;
}

void ConfigStore::saveAccessoryPortUse(AccessoryPortUse use) {
  if (!_open) return;
  _prefs.putUChar(AppConfig::kNvsAccessoryPortUse, static_cast<uint8_t>(use));
}

AccessoryPortUse ConfigStore::loadAccessoryPortUse() {
  if (!_open) return AccessoryPortUse::None;
  uint8_t v = _prefs.getUChar(AppConfig::kNvsAccessoryPortUse, 0);
  return v <= static_cast<uint8_t>(AccessoryPortUse::Relay)
           ? static_cast<AccessoryPortUse>(v) : AccessoryPortUse::None;
}

void ConfigStore::saveRgbUnitConfig(const RgbUnitConfig& cfg) {
  if (!_open) return;
  _prefs.putUChar(AppConfig::kNvsRgbLedCount, cfg.ledCount);
  _prefs.putFloat(AppConfig::kNvsRgbMaxCurrentA, cfg.maxCurrentA);
}

RgbUnitConfig ConfigStore::loadRgbUnitConfig() {
  RgbUnitConfig cfg;
  if (!_open) return cfg;
  uint8_t count = _prefs.getUChar(AppConfig::kNvsRgbLedCount, cfg.ledCount);
  float   amps  = _prefs.getFloat(AppConfig::kNvsRgbMaxCurrentA, cfg.maxCurrentA);
  if (isValidRgbLedCount(count))  cfg.ledCount    = count;
  if (isValidRgbMaxCurrentA(amps)) cfg.maxCurrentA = amps;
  return cfg;
}
