#pragma once

#include <Arduino.h>

// DeviceEnroll
// ------------
// Exchanges the device pairing code for its API key:
//   POST <url> {"mac","pairingCode","fwTarget","fwVersion"}
//   200 -> {"deviceId","apiKey","mqttUsername","boundNow"}
//   4xx -> {"error":{"code","message"}}
// over HTTPS, validating the server certificate against include/ota_trust.h
// (the clock must be NTP-synced first). Blocking; takes a few seconds.
// See docs/MQTT-PROTOCOL-v1.md §3.1.

struct EnrollResult {
  enum class Kind : uint8_t {
    Ok,           // apiKey filled
    Rejected,     // definitive answer, retrying with the same code is pointless
    RateLimited,  // 429, retry after retryAfterSec
    Transient,    // network / TLS / 5xx / malformed reply, retry later
  };

  Kind     kind          = Kind::Transient;
  int      httpStatus    = 0;     // < 0: HTTPClient error before a response
  String   errorCode;             // backend code (e.g. PAIRING_CODE_NOT_FOUND) or local one
  String   message;
  String   apiKey;
  String   deviceId;
  bool     boundNow      = false;
  uint32_t retryAfterSec = 0;
};

class DeviceEnroll {
public:
  static EnrollResult enroll(const String& url,
                             const String& macSlug,
                             const String& pairingCode,
                             const char* fwTarget,
                             const char* fwVersion,
                             bool allowHttp,
                             uint32_t timeoutMs);
};
