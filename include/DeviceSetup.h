#pragma once

#include <Arduino.h>
#include <functional>
#include <DeviceCredentials.h>

struct PairingCheck;

class ConfigStore;
class DeviceIdentity;
class LedManager;
class MqttClient;
class TimeSync;
class WifiManager;

// Device setup / enrollment state (API key, docs/MQTT-PROTOCOL-v1.md §3.1).
// Shown on the CoreS3 screen (AppUiHooks::onSetupStateChange) and, on every
// target, on the status LED (M5GO3 bottom bar / AtomS3 built-in LED):
//   SetupPortal                           solid blue
//   Enrolling, EnrollRetry, RateLimited   blinking yellow
//   NeedsPairing, PairingRejected         blinking red
//   BrokerRejected                        blinking magenta
enum class DeviceSetupState : uint8_t {
  Ok,               // API key present (or being used), nothing to report
  SetupPortal,      // captive setup portal open (blocking)
  NeedsPairing,     // no API key and no pairing code: open the setup portal
  Enrolling,        // exchanging the pairing code (or waiting for Wi-Fi/clock)
  EnrollRetry,      // network/server error, retrying automatically
  RateLimited,      // enroll endpoint answered 429, retrying later
  PairingRejected,  // backend refused the pairing code: enter it again
  BrokerRejected,   // MQTT broker keeps refusing the stored key
};

const char* deviceSetupStateName(DeviceSetupState state);
// True when only the user can fix it (setup portal needed).
bool deviceSetupNeedsUser(DeviceSetupState state);

// DeviceSetup
// -----------
// Owns the device API key (MQTT password) for the core targets: loads it from
// NVS (or the development fallback compiled in from secrets.local.h), runs the
// setup portal with the pairing-code field, exchanges the code for the key at
// POST /devices/enroll, and reacts to the broker refusing the key.
class DeviceSetup {
public:
  struct Deps {
    DeviceIdentity* identity = nullptr;
    ConfigStore*    config   = nullptr;
    WifiManager*    wifi     = nullptr;
    MqttClient*     mqtt     = nullptr;
    TimeSync*       time     = nullptr;
    LedManager*     led      = nullptr;
    std::function<void(const String&)> log;
    std::function<bool()>              otaBusy;
    std::function<void(DeviceSetupState, const String&)> onStateChange;
    String apName;  // setup portal AP SSID
  };

  // Loads the stored key / pairing code. Call after NVS and identity init.
  void begin(const Deps& deps);

  // Opens the setup portal at boot when needed: no Wi-Fi (no timeout), setup
  // requested (appRequestSetupPortal), or no key (kSetupPortalSec; skipped for
  // an unconfirmed OTA image so it rolls back instead of blocking).
  void runBootPortal(bool otaPendingVerify);

  // Opens the setup portal (blocking). Saves a joined network and a typed
  // pairing code; returns true when a new network was joined.
  bool openPortal(uint32_t timeoutSec, const String& reason,
                  String* newSsid = nullptr, String* newPassword = nullptr);

  const String& apiKey() const { return _apiKey; }
  bool hasApiKey() const { return !_apiKey.isEmpty(); }
  DeviceSetupState state() const { return _state; }

  // Exchanges the stored pairing code for the key when needed. Blocking
  // (HTTPS, a few seconds) per attempt; attempts are spaced by backoff.
  void service();
  bool enrollWanted() const;

  // MQTT status hooks.
  void onMqttConnectFailed(const char* rc);
  void onMqttConnected();

  void requestPortalOnNextBoot();
  void clear();  // factory-reset

private:
  void _log(const char* fmt, ...);
  void _setState(DeviceSetupState state, const String& detail = String());
  void _applyLed(DeviceSetupState state);
  void _refreshState();
  void _applyApiKey(const String& key);
  void _storePendingCode(const String& code);
  PairingCheck _checkPairingInPortal(const String& typed);

  Deps              _d;
  DeviceCredentials _creds;
  String            _apiKey;
  bool              _apiKeyFromBuild   = false;
  String            _pairingCode;
  bool              _pairingPending    = false;
  bool              _reenrollAfterAuthFail = false;
  uint32_t          _enrollNextAt      = 0;
  uint32_t          _enrollBackoffMs   = 0;
  uint8_t           _mqttAuthFailures  = 0;
  DeviceSetupState  _state             = DeviceSetupState::Ok;
  String            _detail;
  bool              _ledActive         = false;
};
