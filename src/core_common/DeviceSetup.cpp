#include <DeviceSetup.h>

#include <ConfigStore.h>
#include <DeviceIdentity.h>
#include <app_config.h>
#include <ota_config.h>
#include <led/LedManager.h>
#include <net/DeviceEnroll.h>
#include <net/MqttClient.h>
#include <net/TimeSync.h>
#include <net/WifiManager.h>
#include <util/MillisTimer.h>
#include <stdarg.h>

namespace {

String maskedCode(const String& code) {
  if (code.length() <= 2) return "**";
  return String("******") + code.substring(code.length() - 2);
}

// Short user-facing explanation of an enrollment error code.
String enrollErrorText(const String& code) {
  if (code == "PAIRING_CODE_NOT_FOUND") return "Pairing code not found. Check the code shown for this device in the Phasmida portal.";
  if (code == "INVALID_PAIRING_CODE")   return "Invalid pairing code: 8 characters, letters A-Z (no I, O) and digits 2-9.";
  if (code == "MAC_MISMATCH")           return "This pairing code belongs to another device. If the hardware was replaced, reset its hardware binding in the portal.";
  if (code == "MAC_IN_USE")             return "This hardware is already bound to another device in the portal.";
  if (code == "DEVICE_NOT_ACTIVE")      return "This device is disabled (key revoked) in the portal.";
  if (code == "NO_ACTIVE_API_KEY")      return "The device has no active API key in the portal.";
  if (code == "INVALID_MAC")            return "The server rejected this device's MAC address.";
  if (code == "insecure_url")           return "Enroll URL is not https (firmware configuration).";
  return String("Pairing failed (") + code + ").";
}

}  // namespace

const char* deviceSetupStateName(DeviceSetupState state) {
  switch (state) {
    case DeviceSetupState::Ok:              return "ok";
    case DeviceSetupState::SetupPortal:     return "setup-portal";
    case DeviceSetupState::NeedsPairing:    return "needs-pairing";
    case DeviceSetupState::Enrolling:       return "enrolling";
    case DeviceSetupState::EnrollRetry:     return "enroll-retry";
    case DeviceSetupState::RateLimited:     return "enroll-rate-limited";
    case DeviceSetupState::PairingRejected: return "pairing-rejected";
    case DeviceSetupState::BrokerRejected:  return "key-rejected";
  }
  return "?";
}

bool deviceSetupNeedsUser(DeviceSetupState state) {
  return state == DeviceSetupState::NeedsPairing ||
         state == DeviceSetupState::PairingRejected ||
         state == DeviceSetupState::BrokerRejected;
}

// ── Setup ─────────────────────────────────────────────────────────────────────

void DeviceSetup::_log(const char* fmt, ...) {
  char buffer[256];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  if (_d.log) _d.log(String(buffer));
  else        Serial.println(buffer);
}

void DeviceSetup::begin(const Deps& deps) {
  _d = deps;
  _enrollBackoffMs = AppConfig::kEnrollRetryBaseMs;
  if (!_creds.begin()) {
    _log("NVS: failed to open '%s' namespace", DeviceCredentials::kNamespace);
  }
  // NVS first, then the development fallback from secrets.local.h (empty in
  // release builds).
  _apiKey = _creds.apiKey();
  if (_apiKey.isEmpty() && strlen(AppConfig::kCoreDeviceApiKey) > 0) {
    _apiKey          = AppConfig::kCoreDeviceApiKey;
    _apiKeyFromBuild = true;
  }
  _pairingCode    = _creds.pairingCode();
  _pairingPending = _creds.pairingPending();
  _log("Device key: %s (len=%u)%s",
       _apiKey.isEmpty() ? "none" : (_apiKeyFromBuild ? "build fallback" : "NVS"),
       static_cast<unsigned>(_apiKey.length()),
       _pairingPending ? ", pairing code pending" : "");
}

void DeviceSetup::runBootPortal(bool otaPendingVerify) {
  const bool setupRequested = _creds.consumeSetupPortalRequest();
  const bool needsPairing   = _apiKey.isEmpty() && _pairingCode.isEmpty();

  if (AppConfig::kEnableWifiProvisioning && !_d.config->hasWifiCredentials()) {
    _log("No WiFi credentials in NVS; entering provisioning mode");
    openPortal(0, "Set up Wi-Fi for this device.");
  } else if (AppConfig::kEnableWifiProvisioning && setupRequested) {
    _log("Setup portal requested");
    openPortal(AppConfig::kSetupPortalSec, "Enter the pairing code (and a new Wi-Fi network if needed).");
  } else if (AppConfig::kEnableWifiProvisioning && needsPairing) {
    if (otaPendingVerify) {
      // A keyless image installed over OTA must not sit in the portal past
      // its confirmation window: let it roll back to the previous image.
      _log("Device key: none, but this is an unconfirmed OTA image; skipping the setup portal");
    } else {
      _log("No device key; opening setup portal for the pairing code");
      openPortal(AppConfig::kSetupPortalSec, "This device needs its pairing code.");
    }
  }
  _refreshState();
}

void DeviceSetup::_applyLed(DeviceSetupState state) {
  LedManager& led = *_d.led;
  switch (state) {
    case DeviceSetupState::Ok:
      if (_ledActive) led.setOff();
      _ledActive = false;
      return;
    case DeviceSetupState::SetupPortal:
      led.applyCommand("solid", "blue", 0);
      break;
    case DeviceSetupState::Enrolling:
    case DeviceSetupState::EnrollRetry:
    case DeviceSetupState::RateLimited:
      led.applyCommand("blink", "yellow", 0);
      break;
    case DeviceSetupState::NeedsPairing:
    case DeviceSetupState::PairingRejected:
      led.applyCommand("blink", "red", 0);
      break;
    case DeviceSetupState::BrokerRejected:
      led.applyCommand("blink", "magenta", 0);
      break;
  }
  _ledActive = true;
}

void DeviceSetup::_setState(DeviceSetupState state, const String& detail) {
  if (state == _state && detail == _detail) return;
  bool stateChanged = state != _state;
  _state  = state;
  _detail = detail;
  _log("Setup: %s%s%s", deviceSetupStateName(state), detail.isEmpty() ? "" : " - ", detail.c_str());
  if (stateChanged) _applyLed(state);
  if (_d.onStateChange) _d.onStateChange(state, detail);
}

// State that follows from what is stored (after boot / the portal).
void DeviceSetup::_refreshState() {
  if (!_apiKey.isEmpty() && !_pairingPending) {
    _setState(DeviceSetupState::Ok);
  } else if (!_pairingCode.isEmpty()) {
    _setState(DeviceSetupState::Enrolling, "Waiting for Wi-Fi and clock to exchange the pairing code");
  } else if (!_apiKey.isEmpty()) {
    _setState(DeviceSetupState::Ok);
  } else {
    String err = _creds.lastEnrollError();
    if (!err.isEmpty()) {
      _setState(DeviceSetupState::PairingRejected, enrollErrorText(err));
    } else {
      _setState(DeviceSetupState::NeedsPairing,
                String("No device key. Open the setup portal (Wi-Fi '") + _d.apName +
                "') and enter the pairing code.");
    }
  }
}

bool DeviceSetup::openPortal(uint32_t timeoutSec, const String& reason, String* newSsid, String* newPassword) {
  ProvisioningOptions opts;
  opts.portalTimeoutSec = timeoutSec;
  opts.askPairingCode   = true;
  opts.notice           = reason;
  String lastErr = _creds.lastEnrollError();
  if (!lastErr.isEmpty()) opts.notice += " Last pairing attempt: " + enrollErrorText(lastErr);
  if (_d.config->hasWifiCredentials()) {
    opts.notice += " Wi-Fi '" + _d.config->load().wifiSsid +
                   "' is saved: leave SSID empty to keep it and just enter the pairing code.";
  }
  opts.pairingHint = _apiKey.isEmpty()
    ? String("Required: the 8-character code shown for this device in the Phasmida portal.")
    : String("Optional: leave empty to keep the current device key.");

  _setState(DeviceSetupState::SetupPortal, String("Setup Wi-Fi '") + _d.apName + "'");
  String closes = timeoutSec ? String(" - closes in ") + timeoutSec + " s" : String();
  _log("Setup portal: join Wi-Fi '%s' (password '%s'), then open http://192.168.4.1%s",
       _d.apName.c_str(), AppConfig::kProvisioningApPassword, closes.c_str());

  // The code is checked while the portal is still open, so the person at the
  // form sees the answer (http://192.168.4.1/pairing).
  opts.verifyPairing = [this](const String& typed) { return _checkPairingInPortal(typed); };
  if (_d.config->hasWifiCredentials()) {
    RuntimeConfig saved = _d.config->load();
    opts.savedSsid     = saved.wifiSsid;
    opts.savedPassword = saved.wifiPassword;
  }

  ProvisioningResult r;
  _d.wifi->runSetupPortal(_d.apName, AppConfig::kProvisioningApPassword, opts, r);

  bool joined = !r.ssid.isEmpty();
  if (joined) {
    _d.config->setWifi(r.ssid, r.password);
    _log("WiFi provisioning completed: SSID='%s'", r.ssid.c_str());
    if (newSsid) *newSsid = r.ssid;
    if (newPassword) *newPassword = r.password;
  }
  if (r.pairingHandled) {
    // _checkPairingInPortal already stored the key, kept the code for a
    // retry, or recorded why the server refused it.
  } else if (!r.pairingCode.isEmpty()) {
    String code;
    if (DeviceCredentials::normalizePairingCode(r.pairingCode, code)) {
      _storePendingCode(code);
    } else {
      _creds.setLastEnrollError("INVALID_PAIRING_CODE");
      _log("Setup portal: pairing code has an invalid format, ignored");
    }
  } else if (!r.saved) {
    _log("Setup portal closed without input");
  }
  _refreshState();
  return joined;
}

void DeviceSetup::_storePendingCode(const String& code) {
  _creds.setPendingPairingCode(code);
  _creds.setLastEnrollError("");
  _pairingCode     = code;
  _pairingPending  = true;
  _enrollNextAt    = millis();
  _enrollBackoffMs = AppConfig::kEnrollRetryBaseMs;
  _log("Setup portal: pairing code %s saved", maskedCode(code).c_str());
}

// Called by the setup portal once the station is on Wi-Fi: exchanges the code
// right away so the portal can show the answer. Whatever cannot be confirmed
// now is left to service() (the code stays pending).
PairingCheck DeviceSetup::_checkPairingInPortal(const String& typed) {
  PairingCheck out;
  String code;
  if (!DeviceCredentials::normalizePairingCode(typed, code)) {
    _creds.setLastEnrollError("INVALID_PAIRING_CODE");
    out.outcome = PairingCheck::Outcome::Rejected;
    out.message = enrollErrorText("INVALID_PAIRING_CODE");
    return out;
  }
  _storePendingCode(code);

  const bool https = String(AppConfig::kEnrollUrl).startsWith("https://");
  if (https && !_d.time->isSynced()) {
    // Certificate validation needs the clock. begin() is safe to repeat.
    _d.time->begin();
    _d.time->sync(AppConfig::kNtpSyncTimeoutMs);
  }
  if (https && !_d.time->isSynced()) {
    out.outcome = PairingCheck::Outcome::Unreachable;
    out.message = "The code is saved, but the device could not get the time from the internet yet. "
                  "It keeps trying; the LED turns off once it is paired.";
    return out;
  }

  _log("Enroll (setup portal): POST %s (mac=%s, code=%s)", AppConfig::kEnrollUrl,
       _d.identity->macSlug().c_str(), maskedCode(code).c_str());
  EnrollResult r = DeviceEnroll::enroll(AppConfig::kEnrollUrl, _d.identity->macSlug(), code,
                                        AppConfig::kFwTarget, AppConfig::kFwVersion,
                                        OtaConfig::kAllowHttp, AppConfig::kEnrollHttpTimeoutMs);
  _log("Enroll (setup portal): HTTP %d %s %s", r.httpStatus, r.errorCode.c_str(), r.message.c_str());

  switch (r.kind) {
    case EnrollResult::Kind::Ok:
      _creds.setApiKey(r.apiKey);
      _creds.markPairingDone();
      _creds.setLastEnrollError("");
      _pairingPending        = false;
      _reenrollAfterAuthFail = false;
      _applyApiKey(r.apiKey);
      _log("Enroll: OK, deviceId=%s boundNow=%s", r.deviceId.c_str(), r.boundNow ? "true" : "false");
      _d.led->applyCommand("solid", "green", 0);  // until the portal closes
      out.outcome = PairingCheck::Outcome::Paired;
      out.message = "This device is paired with your Phasmida account (MAC " + _d.identity->macSlug() +
                    "). It connects in a moment and then shows up as online in the portal.";
      return out;
    case EnrollResult::Kind::Rejected:
      _creds.setLastEnrollError(r.errorCode);
      _creds.forgetPairingCode();
      _pairingCode    = "";
      _pairingPending = false;
      out.outcome = PairingCheck::Outcome::Rejected;
      out.message = enrollErrorText(r.errorCode);
      return out;
    case EnrollResult::Kind::RateLimited:
      _enrollNextAt = millis() + (r.retryAfterSec ? r.retryAfterSec * 1000UL : AppConfig::kEnrollRateLimitDefaultMs);
      out.outcome = PairingCheck::Outcome::Unreachable;
      out.message = "The code is saved, but there were too many pairing attempts. "
                    "The device tries again later; the LED turns off once it is paired.";
      return out;
    case EnrollResult::Kind::Transient:
      break;
  }
  out.outcome = PairingCheck::Outcome::Unreachable;
  out.message = "The code is saved, but the Phasmida server could not be reached (" + r.errorCode +
                "). The device keeps trying; the LED turns off once it is paired.";
  return out;
}

bool DeviceSetup::enrollWanted() const {
  if (_pairingCode.isEmpty()) return false;
  return _pairingPending || _apiKey.isEmpty() || _reenrollAfterAuthFail;
}

void DeviceSetup::_applyApiKey(const String& key) {
  _apiKey           = key;
  _apiKeyFromBuild  = false;
  _mqttAuthFailures = 0;
  _d.mqtt->setPassword(key);
  _d.mqtt->setMinReconnectDelay(0);
  _d.mqtt->reconnectSoon();
}

void DeviceSetup::service() {
  if (!enrollWanted()) return;
  if (!_d.wifi->isConnected()) return;
  if (!millisReached(millis(), _enrollNextAt)) return;
  const bool https = String(AppConfig::kEnrollUrl).startsWith("https://");
  if (https && !_d.time->isSynced()) {
    // Certificate validation needs a valid clock; SNTP keeps trying.
    _setState(DeviceSetupState::Enrolling, "Waiting for clock sync");
    return;
  }
  if (_d.otaBusy && _d.otaBusy()) return;

  _setState(DeviceSetupState::Enrolling, "Exchanging the pairing code");
  _log("Enroll: POST %s (mac=%s, code=%s)", AppConfig::kEnrollUrl,
       _d.identity->macSlug().c_str(), maskedCode(_pairingCode).c_str());
  EnrollResult r = DeviceEnroll::enroll(AppConfig::kEnrollUrl, _d.identity->macSlug(), _pairingCode,
                                        AppConfig::kFwTarget, AppConfig::kFwVersion,
                                        OtaConfig::kAllowHttp, AppConfig::kEnrollHttpTimeoutMs);
  _log("Enroll: HTTP %d %s %s", r.httpStatus, r.errorCode.c_str(), r.message.c_str());

  switch (r.kind) {
    case EnrollResult::Kind::Ok: {
      bool sameKey       = r.apiKey == _apiKey;
      bool afterAuthFail = _reenrollAfterAuthFail;
      _reenrollAfterAuthFail = false;
      _creds.setApiKey(r.apiKey);
      _creds.markPairingDone();
      _creds.setLastEnrollError("");
      _pairingPending  = false;
      _enrollBackoffMs = AppConfig::kEnrollRetryBaseMs;
      _log("Enroll: OK, deviceId=%s boundNow=%s key_len=%u", r.deviceId.c_str(),
           r.boundNow ? "true" : "false", static_cast<unsigned>(r.apiKey.length()));
      if (afterAuthFail && sameKey) {
        // The key is current, so the broker refuses for another reason
        // (MAC binding, revoked device, broker auth outage).
        _setState(DeviceSetupState::BrokerRejected,
                  "The server refuses this device's key. Check the device in the Phasmida portal.");
        return;
      }
      _applyApiKey(r.apiKey);
      _setState(DeviceSetupState::Ok);
      return;
    }
    case EnrollResult::Kind::RateLimited: {
      uint32_t waitMs = r.retryAfterSec ? r.retryAfterSec * 1000UL : AppConfig::kEnrollRateLimitDefaultMs;
      if (waitMs < AppConfig::kEnrollRateLimitMinMs) waitMs = AppConfig::kEnrollRateLimitMinMs;
      _enrollNextAt = millis() + waitMs;
      _setState(DeviceSetupState::RateLimited,
                String("Too many pairing attempts; retrying in ") + (waitMs / 1000) + " s");
      return;
    }
    case EnrollResult::Kind::Transient: {
      _enrollNextAt = millis() + _enrollBackoffMs;
      _setState(DeviceSetupState::EnrollRetry,
                String("Cannot reach the server (") + r.errorCode + "); retrying in " +
                (_enrollBackoffMs / 1000) + " s");
      _enrollBackoffMs = min(_enrollBackoffMs * 2U, AppConfig::kEnrollRetryMaxMs);
      return;
    }
    case EnrollResult::Kind::Rejected: {
      bool afterAuthFail = _reenrollAfterAuthFail;
      _reenrollAfterAuthFail = false;
      _creds.setLastEnrollError(r.errorCode);
      _creds.forgetPairingCode();
      _pairingCode    = "";
      _pairingPending = false;
      if (afterAuthFail) {
        _setState(DeviceSetupState::BrokerRejected,
                  "The server refuses this device's key and the stored pairing code: " +
                  enrollErrorText(r.errorCode));
      } else {
        // With a working key the device carries on; the notice stays until
        // dismissed and the portal shows the error next time.
        _setState(DeviceSetupState::PairingRejected, enrollErrorText(r.errorCode));
      }
      return;
    }
  }
}

// CONNACK refusals: 4 = bad user/password, 5 = not authorized.
void DeviceSetup::onMqttConnectFailed(const char* rc) {
  if (!rc || (strcmp(rc, "4") != 0 && strcmp(rc, "5") != 0)) return;
  if (_mqttAuthFailures < 255) _mqttAuthFailures++;
  if (_mqttAuthFailures < AppConfig::kMqttAuthFailLimit ||
      _state == DeviceSetupState::BrokerRejected) {
    return;
  }
  _log("MQTT: broker refused the credentials %u times (key from %s)",
       static_cast<unsigned>(_mqttAuthFailures), _apiKeyFromBuild ? "build" : "NVS");
  _d.mqtt->setMinReconnectDelay(AppConfig::kMqttAuthRejectedRetryMs);
  if (!_pairingCode.isEmpty()) {
    // The key may have been rotated: one re-enrollment with the stored code.
    _reenrollAfterAuthFail = true;
    _enrollNextAt = millis();
  }
  _setState(DeviceSetupState::BrokerRejected,
            "The server refuses this device's key. Enter the pairing code again in the setup portal.");
}

void DeviceSetup::onMqttConnected() {
  _mqttAuthFailures = 0;
  _d.mqtt->setMinReconnectDelay(0);
  if (_apiKeyFromBuild) {
    // Development key accepted by the broker: keep it for keyless images (OTA).
    _creds.setApiKey(_apiKey);
    _apiKeyFromBuild = false;
    _log("Device key from build accepted by the broker; stored in NVS");
  }
  if (_state == DeviceSetupState::BrokerRejected) _setState(DeviceSetupState::Ok);
}

void DeviceSetup::requestPortalOnNextBoot() {
  _creds.requestSetupPortal();
}

void DeviceSetup::clear() {
  _creds.clear();
}
