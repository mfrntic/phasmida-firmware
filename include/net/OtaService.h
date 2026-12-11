#pragma once

#include <Arduino.h>
#include <ArduinoJson.h>
#include <functional>

#include <net/OtaUpdater.h>

// Remote firmware update flow shared by all targets
// (docs/spec-ota-firmware-update.md): the `firmware-update` command, progress
// and result events, the reboot into the new image, boot confirmation and
// rollback. The target supplies MQTT publishing and its own safe state through
// hooks; everything runs on the main loop except the download (OtaUpdater).
struct OtaServiceHooks {
  std::function<bool()> mqttConnected;
  // Needed to validate https certificates; a target without a clock may
  // return false, which only rejects https URLs.
  std::function<bool()> clockSynced;
  // Publish on `events`; detailsJson is a serialized JSON object.
  std::function<bool(const char* type, const char* severity, const char* message,
                     const String& detailsJson)> publishEvent;
  // Publish on `cmd/ack`; errorCode/errorMessage may be nullptr, resultJson "".
  std::function<void(const String& cmdId, const char* status, const char* errorCode,
                     const char* errorMessage, const String& resultJson)> publishAck;
  // Optional: free resources before the download (e.g. stop a camera stream).
  std::function<void()> onDownloadStart;
  // Optional: undo onDownloadStart after a failed update.
  std::function<void()> onDownloadFailed;
  // Actuators / peripherals off before a reboot or rollback. `reason` is
  // "ota-reboot" or "ota-rollback".
  std::function<void(const char* reason)> enterSafeState;
  // Optional: last words before rebooting into the new image (e.g. publish
  // an offline status and flush MQTT).
  std::function<void()> beforeReboot;
  std::function<void(const String& line)> log;
};

class OtaService {
 public:
  // Call once at boot, before MQTT connects: detects an unconfirmed new image
  // (starts the confirmation window) and the result of the previous update.
  void begin(const OtaServiceHooks& hooks, const char* fwVersion, const char* fwTarget);

  // `firmware-update` command; acks itself (cmdId dedup/TTL are the caller's).
  void handleCommand(const String& cmdId, JsonVariantConst params);

  // Every loop iteration: progress, reboot, confirmation, result reporting.
  void service();

  // An update is downloading / verifying / about to reboot.
  bool busy() const { return _ota.busy(); }
  // The running image is new and not confirmed yet.
  bool pendingVerify() const { return _pendingVerify; }

 private:
  void _ack(const String& cmdId, const char* status, const char* code = nullptr,
            const char* message = nullptr, const String& result = String());
  void _log(const String& line);
  void _publishProgress(const OtaSnapshot& snap, const char* phase);
  void _serviceDownload();
  void _serviceBoot();

  OtaServiceHooks _hooks;
  const char*     _fwVersion = "";
  const char*     _fwTarget  = "";
  OtaUpdater      _ota;

  OtaState _reportedState  = OtaState::Idle;
  uint8_t  _reportedPct    = 0;
  uint32_t _lastProgressAt = 0;

  bool        _pendingVerify  = false;
  uint32_t    _verifyStartAt  = 0;
  OtaRecord   _bootRecord;
  const char* _bootResult     = nullptr;  // "success" / "rolled-back" to publish
};
