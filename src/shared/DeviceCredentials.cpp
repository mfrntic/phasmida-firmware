#include <DeviceCredentials.h>
#include <cctype>

namespace {
constexpr const char* kKeyApiKey      = "api_key";
constexpr const char* kKeyPairCode    = "pair_code";
constexpr const char* kKeyPairNew     = "pair_new";
constexpr const char* kKeyEnrollError = "enroll_err";
constexpr const char* kKeySetupReq    = "setup_req";
}  // namespace

bool DeviceCredentials::begin() {
  _open = _prefs.begin(kNamespace, false);
  return _open;
}

String DeviceCredentials::apiKey() {
  if (!_open || !_prefs.isKey(kKeyApiKey)) return String();
  return _prefs.getString(kKeyApiKey, "");
}

void DeviceCredentials::setApiKey(const String& key) {
  if (!_open) return;
  if (key.isEmpty()) _prefs.remove(kKeyApiKey);
  else               _prefs.putString(kKeyApiKey, key);
}

String DeviceCredentials::pairingCode() {
  if (!_open || !_prefs.isKey(kKeyPairCode)) return String();
  return _prefs.getString(kKeyPairCode, "");
}

bool DeviceCredentials::pairingPending() {
  if (!_open) return false;
  return _prefs.getBool(kKeyPairNew, false) && !pairingCode().isEmpty();
}

void DeviceCredentials::setPendingPairingCode(const String& normalizedCode) {
  if (!_open) return;
  _prefs.putString(kKeyPairCode, normalizedCode);
  _prefs.putBool(kKeyPairNew, true);
}

void DeviceCredentials::markPairingDone() {
  if (!_open) return;
  _prefs.remove(kKeyPairNew);
}

void DeviceCredentials::forgetPairingCode() {
  if (!_open) return;
  _prefs.remove(kKeyPairCode);
  _prefs.remove(kKeyPairNew);
}

String DeviceCredentials::lastEnrollError() {
  if (!_open || !_prefs.isKey(kKeyEnrollError)) return String();
  return _prefs.getString(kKeyEnrollError, "");
}

void DeviceCredentials::setLastEnrollError(const String& code) {
  if (!_open) return;
  if (code.isEmpty()) {
    if (_prefs.isKey(kKeyEnrollError)) _prefs.remove(kKeyEnrollError);
  } else {
    _prefs.putString(kKeyEnrollError, code);
  }
}

void DeviceCredentials::requestSetupPortal() {
  if (_open) _prefs.putBool(kKeySetupReq, true);
}

bool DeviceCredentials::consumeSetupPortalRequest() {
  if (!_open || !_prefs.getBool(kKeySetupReq, false)) return false;
  _prefs.remove(kKeySetupReq);
  return true;
}

void DeviceCredentials::clear() {
  if (_open) _prefs.clear();
}

bool DeviceCredentials::normalizePairingCode(const String& input, String& out) {
  out = "";
  for (size_t i = 0; i < input.length(); ++i) {
    char c = input.charAt(i);
    if (c == ' ' || c == '-' || c == '\t') continue;
    c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
    bool letter = c >= 'A' && c <= 'Z' && c != 'I' && c != 'O';
    bool digit  = c >= '2' && c <= '9';
    if (!letter && !digit) {
      out = "";
      return false;
    }
    out += c;
    if (out.length() > 8) {
      out = "";
      return false;
    }
  }
  if (out.length() != 8) {
    out = "";
    return false;
  }
  return true;
}
