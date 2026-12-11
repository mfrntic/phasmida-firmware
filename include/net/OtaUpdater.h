#pragma once

#include <Arduino.h>
#include <atomic>

// Remote firmware update (docs/spec-ota-firmware-update.md).
//
// start() validates a request and launches a FreeRTOS task that streams the
// image over HTTPS into the inactive OTA slot, hashing it on the way. After the
// SHA-256 and the image check pass, the task makes the new slot bootable and
// stops in ReadyToReboot. The main loop polls snapshot(), publishes progress
// and performs the reboot itself, so MQTT, the heater thermostat and the UI keep
// running during the download (PubSubClient is not touched from the task).
//
// A failure at any point leaves the running image untouched and bootable.

struct OtaRequest {
  String   cmdId;
  String   url;
  String   version;
  String   sha256Hex;  // lowercase, 64 chars
  uint32_t size = 0;
};

enum class OtaState : uint8_t {
  Idle,
  Downloading,
  Verifying,
  ReadyToReboot,
  Failed,
};

const char* otaStateName(OtaState state);

struct OtaSnapshot {
  OtaState    state = OtaState::Idle;
  uint32_t    bytes = 0;
  uint32_t    total = 0;
  uint32_t    durationMs = 0;   // set once the task finished
  const char* error = "";       // Failed only, e.g. "sha256_mismatch"
};

class OtaUpdater {
 public:
  // Starts the download. On false `error` names the reason ("busy",
  // "too_large", "low_memory", "task_failed"); nothing was changed.
  bool start(const OtaRequest& req, const char*& error);

  // True from start() until reset() (Downloading .. ReadyToReboot / Failed).
  bool busy() const { return _state.load() != OtaState::Idle; }

  OtaSnapshot snapshot() const;
  const OtaRequest& request() const { return _req; }

  // After a Failed state has been reported: back to Idle.
  void reset();

  // Size of the slot the next image would be written to (0 if none).
  static uint32_t nextSlotSize();

  // ── Validation helpers (no side effects) ────────────────────────────────────

  // Compares "X.Y.Z" / "X.Y.Z-suffix". A release is newer than a pre-release
  // of the same X.Y.Z. Returns <0, 0, >0; `ok` false if either is malformed.
  static int  compareVersions(const String& a, const String& b, bool& ok);
  static bool isSha256Hex(const String& s);

  // Checks params.signature (base64 DER ECDSA P-256 / SHA-256) over the
  // manifest "phasmida-ota-v1|<target>|<version>|<size>|<sha256hex>" against
  // each compiled-in public key. On false `error` is "signature_missing",
  // "signature_invalid" or "signing_key_invalid".
  static bool verifyManifestSignature(const String& target, const String& version,
                                      uint32_t size, const String& sha256Hex,
                                      const String& signatureB64, const char*& error);

 private:
  static void _taskEntry(void* arg);
  void        _run();
  void        _fail(const char* error);

  OtaRequest            _req;
  std::atomic<OtaState> _state{OtaState::Idle};
  std::atomic<uint32_t> _bytes{0};
  uint32_t              _startedAt  = 0;
  uint32_t              _durationMs = 0;
  char                  _error[32]  = "";
};

// ── Boot confirmation and result reporting (spec §5, §6) ─────────────────────
//
// verifyRollbackLater() is overridden, so a freshly installed image boots in
// ESP_OTA_IMG_PENDING_VERIFY. The app confirms it (markRunningValid) once it
// reaches the backend, or calls rollbackAndReboot() when the confirmation
// window ends. Any reset while pending also reverts (bootloader behaviour).
//
// Before rebooting into a new image the main loop saves an OtaRecord in NVS.
// After the next boot it tells which image runs, so the result can be
// reported: "success" by the new image, "rolled-back" by the old one.

struct OtaRecord {
  String   cmdId;
  String   fromVersion;
  String   toVersion;
  String   slot;        // partition label the new image was written to
  uint32_t durationMs = 0;
};

namespace OtaBoot {

void saveRecord(const OtaRecord& rec);
bool loadRecord(OtaRecord& rec);
void clearRecord();

// Label of the partition the running image was loaded from, e.g. "app1".
String runningSlot();
// Label of the last image the bootloader rejected/rolled back ("" if none).
String lastInvalidSlot();

bool runningPendingVerify();
bool markRunningValid();
void rollbackAndReboot();  // does not return

}  // namespace OtaBoot
