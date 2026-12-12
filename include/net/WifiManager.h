#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <functional>

// Outcome of checking a pairing code while the setup portal is still open.
struct PairingCheck {
  enum class Outcome : uint8_t {
    Paired,       // the device has its key
    Rejected,     // the server refused the code: the user can fix it and resubmit
    Unreachable,  // no answer (network, clock, server): the code is kept and retried later
  };
  Outcome outcome = Outcome::Unreachable;
  String  message;                // plain text shown on the portal's /pairing page
};

// Options for the setup (captive) portal.
struct ProvisioningOptions {
  uint32_t portalTimeoutSec = 0;   // 0 keeps the portal open until saved
  bool     askPairingCode   = false;
  // Plain-text notices shown above the form (HTML-escaped here), e.g. why the
  // portal opened or why the last enrollment failed.
  String   notice;
  String   pairingHint;           // shown under the pairing-code field
  // When set, a submitted pairing code is checked before the portal closes:
  // the AP stays up, the station joins Wi-Fi (the network just entered, or
  // savedSsid), this is called with the code as typed, and the result is shown
  // at /pairing. On Rejected the portal stays open for another try.
  std::function<PairingCheck(const String& code)> verifyPairing;
  String   savedSsid;
  String   savedPassword;
};

struct ProvisioningResult {
  bool   saved = false;           // the user submitted the form
  String ssid;                    // non-empty only when a network was joined
  String password;
  String pairingCode;             // raw text as typed (may be empty)
  bool   pairingHandled = false;  // verifyPairing ran: it has stored (or refused) the code
};

class WifiManager {
public:
  bool connect(const String& ssid, const String& password, uint32_t timeoutMs, bool forceReconnect = false);
  // Non-blocking: (re)starts a station connection attempt and returns
  // immediately. Poll isConnected() to see when it succeeds.
  void startConnect(const String& ssid, const String& password);
  // portalTimeoutSec = 0 keeps the portal open until credentials are saved.
  bool startProvisioning(const String& apSsid, const String& apPassword, String& outSsid, String& outPassword,
                         uint32_t portalTimeoutSec = 0);
  // Same portal with an optional "Pairing code" field. The SSID may be left
  // empty to keep the saved network and only enter the code. Returns
  // result.saved (true also when only the pairing code was submitted).
  bool runSetupPortal(const String& apSsid, const String& apPassword,
                      const ProvisioningOptions& options, ProvisioningResult& result);
  bool isConnected() const;

  static const char* statusToText(int status);

private:
  bool _runPairingPortal(const String& apSsid, const String& apPassword,
                         const ProvisioningOptions& options, ProvisioningResult& result);
};
