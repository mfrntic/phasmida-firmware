#pragma once

#include <Arduino.h>
#include <FastLED.h>
#include <Preferences.h>
#include <actuators/HeaterController.h>
#include <AccessoryPort.h>
#include <led/RgbUnitConfig.h>

struct RuntimeConfig {
  String   wifiSsid;
  String   wifiPassword;
  String   mqttHost;
  uint16_t mqttPort;
  uint32_t telemetryIntervalMs;
  uint16_t soilDryMv;   // AOUT level mapped to 0 % (bone-dry soil)
  uint16_t soilWetMv;   // AOUT level mapped to 100 % (freshly watered soil)
};

// Valid soil calibration: both points on the 3.3 V rail, wet strictly below
// dry (AOUT falls as conductivity rises).
inline bool isValidSoilCalibration(uint16_t dryMv, uint16_t wetMv, uint16_t maxMv) {
  return wetMv > 0 && wetMv < dryMv && dryMv <= maxMv;
}

struct PersistedLightState {
  bool     valid      = false;
  CRGB     color      = CRGB::Black;
  uint8_t  brightness = 0;
  String   cmdId;
};

class ConfigStore {
public:
  bool begin();                                          // otvori NVS namespace; false = koristit će compile-time defaulte
  bool hasWifiCredentials();
  void loadDefaults();                                   // upiši defaulte ako prazno; migrira stare vrijednosti (idempotentno)
  RuntimeConfig load();                            // čitaj sve; uvijek vraća valjanu config

  void setTelemetryInterval(uint32_t ms);
  void setSoilCalibration(uint16_t dryMv, uint16_t wetMv);
  void clearSoilCalibration();                           // back to compile-time defaults
  void setWifi(const String& ssid, const String& pass);
  void clearWifi();                                      // forces provisioning portal on next boot
  void setMqttBroker(const String& host, uint16_t port);
  void setTimezone(const String& posixTz);
  String loadTimezone();
  bool hasTimezoneConfigured();
  void clear();                                          // factory-reset: obriši sve NVS ključeve u namespaceu

  // RGB set-light persistence
  void saveLightState(CRGB color, uint8_t brightness, const String& cmdId);
  void clearLightState();
  PersistedLightState loadLightState();
  void setLightLocalOverride(bool enabled);
  bool isLightLocalOverrideActive();

  // Heater thermostat (set-heater); load falls back to defaults (mode off).
  void saveHeaterConfig(const HeaterConfig& cfg);
  HeaterConfig loadHeaterConfig();

  // External RGB chain: attached LED count and current limit; load falls
  // back to defaults (all LEDs, no limit) for missing or invalid values.
  void saveRgbUnitConfig(const RgbUnitConfig& cfg);
  RgbUnitConfig loadRgbUnitConfig();

  // Shared RGB/relay port selection (default None).
  void saveAccessoryPortUse(AccessoryPortUse use);
  AccessoryPortUse loadAccessoryPortUse();

private:
  Preferences _prefs;
  bool        _open = false;
};
