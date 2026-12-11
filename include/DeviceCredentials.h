#pragma once

#include <Arduino.h>
#include <Preferences.h>

// DeviceCredentials
// -----------------
// The device API key (MQTT password, bound to the MAC by the backend) and the
// pairing code it was obtained with, kept in their own NVS namespace so that
// one firmware image fits every device (docs/MQTT-PROTOCOL-v1.md §3.1).
// NVS survives OTA updates; factory-reset clears it via clear().
//
// Keys:
//   api_key     device API key returned by POST /devices/enroll
//   pair_code   pairing code typed into the setup portal (normalized)
//   pair_new    true while pair_code has not been exchanged for a key yet
//   enroll_err  error code of the last rejected enrollment (shown in portal)
//   setup_req   one-shot: open the setup portal on the next boot
class DeviceCredentials {
public:
  static constexpr const char* kNamespace = "phasmida_id";

  bool begin();

  String apiKey();
  void   setApiKey(const String& key);

  String pairingCode();
  bool   pairingPending();                // pair_code typed, not yet enrolled
  // Stores a newly typed code and marks it pending.
  void   setPendingPairingCode(const String& normalizedCode);
  void   markPairingDone();               // keeps pair_code, clears pair_new
  void   forgetPairingCode();             // drops pair_code and pair_new

  String lastEnrollError();
  void   setLastEnrollError(const String& code);  // empty clears

  void   requestSetupPortal();
  bool   consumeSetupPortalRequest();

  void   clear();                         // factory-reset: everything above

  // Pairing code as the backend expects it: 8 characters from A-Z without I
  // and O plus 2-9. Input is trimmed, upper-cased and stripped of spaces and
  // dashes ("ab3d-efgh" -> "AB3DEFGH"). Returns false for anything else.
  static bool normalizePairingCode(const String& input, String& out);

private:
  Preferences _prefs;
  bool        _open = false;
};
