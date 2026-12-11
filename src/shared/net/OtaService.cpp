#include <net/OtaService.h>

#include <esp_ota_ops.h>
#include <ota_config.h>

namespace {

String toJson(const JsonDocument& doc) {
  String out;
  serializeJson(doc, out);
  return out;
}

uint8_t percentOf(const OtaSnapshot& snap) {
  return snap.total ? static_cast<uint8_t>(static_cast<uint64_t>(snap.bytes) * 100 / snap.total) : 0;
}

}  // namespace

void OtaService::_log(const String& line) {
  if (_hooks.log) _hooks.log(line);
  else Serial.println(line);
}

void OtaService::_ack(const String& cmdId, const char* status, const char* code,
                      const char* message, const String& result) {
  if (_hooks.publishAck) _hooks.publishAck(cmdId, status, code, message, result);
}

// ── Boot ───────────────────────────────────────────────────────────────────────

void OtaService::begin(const OtaServiceHooks& hooks, const char* fwVersion,
                       const char* fwTarget) {
  _hooks     = hooks;
  _fwVersion = fwVersion;
  _fwTarget  = fwTarget;

  String running = OtaBoot::runningSlot();
  _pendingVerify = OtaBoot::runningPendingVerify();
  _verifyStartAt = millis();
  if (_pendingVerify) {
    _log(String("OTA: new image in ") + running + " awaiting confirmation (" +
         String(OtaConfig::kConfirmWindowMs / 1000) + " s to reach MQTT)");
  }

  if (!OtaBoot::loadRecord(_bootRecord)) return;

  if (_bootRecord.slot == running) {
    // The new image runs; success is reported once it is confirmed.
    _bootResult = "success";
  } else if (OtaBoot::lastInvalidSlot() == _bootRecord.slot) {
    _bootResult = "rolled-back";
    _log(String("OTA: update to ") + _bootRecord.toVersion + " was rolled back");
  } else {
    // E.g. reflashed over USB since: nothing to report.
    _log(String("OTA: stale update record for ") + _bootRecord.slot + " dropped");
    OtaBoot::clearRecord();
  }
}

// ── Command ────────────────────────────────────────────────────────────────────

void OtaService::handleCommand(const String& cmdId, JsonVariantConst params) {
  if (!OtaConfig::kEnabled) {
    _ack(cmdId, "rejected", "ota_disabled", "No firmware signing key in this build");
    return;
  }
  if (_ota.busy()) {
    _ack(cmdId, "rejected", "busy", "A firmware update is already in progress");
    return;
  }
  if (_pendingVerify) {
    _ack(cmdId, "rejected", "pending_verify", "Running image is not confirmed yet");
    return;
  }

  String   target    = params["fwTarget"]  | "";
  String   version   = params["version"]   | "";
  String   url       = params["url"]       | "";
  String   sha256    = params["sha256"]    | "";
  String   signature = params["signature"] | "";
  uint32_t size      = params["size"]      | 0U;
  bool     force     = params["force"]     | false;

  // Development builds may fetch over plain http from a lab server; signature
  // and SHA-256 checks still apply.
  bool https = url.startsWith("https://");
  bool urlOk = url.length() <= OtaConfig::kMaxUrlLength &&
               (https || (OtaConfig::kAllowHttp && url.startsWith("http://")));
  bool versionOk = false;
  int  cmp = OtaUpdater::compareVersions(version, _fwVersion, versionOk);
  if (!urlOk || size == 0 || !OtaUpdater::isSha256Hex(sha256) || !versionOk ||
      !params["size"].is<uint32_t>()) {
    _ack(cmdId, "rejected", "invalid_params",
         OtaConfig::kAllowHttp
           ? "Need fwTarget, version X.Y.Z, http(s) url <= 256 chars, size > 0, "
             "sha256 as 64 lowercase hex chars"
           : "Need fwTarget, version X.Y.Z, https url <= 256 chars, size > 0, "
             "sha256 as 64 lowercase hex chars");
    return;
  }
  if (target != _fwTarget) {
    char msg[96];
    snprintf(msg, sizeof(msg), "Image is for %s, this device runs %s", target.c_str(), _fwTarget);
    _ack(cmdId, "rejected", "target_mismatch", msg);
    return;
  }
  if (cmp <= 0 && !force) {
    char msg[96];
    snprintf(msg, sizeof(msg), "%s is not newer than running %s (use force)",
             version.c_str(), _fwVersion);
    _ack(cmdId, "rejected", "not_newer", msg);
    return;
  }
  // Authenticates target, version, size and hash before anything is fetched.
  const char* sigError = nullptr;
  if (!OtaUpdater::verifyManifestSignature(target, version, size, sha256, signature, sigError)) {
    _ack(cmdId, "rejected", sigError,
         strcmp(sigError, "signature_missing") == 0
           ? "params.signature is required"
           : "Signature does not match a trusted firmware signing key");
    return;
  }
  // Certificate validity periods need a real clock.
  if (https && !(_hooks.clockSynced && _hooks.clockSynced())) {
    _ack(cmdId, "rejected", "clock_not_synced",
         "Clock not synced yet; needed to validate the server certificate");
    return;
  }

  if (_hooks.onDownloadStart) _hooks.onDownloadStart();

  OtaRequest req;
  req.cmdId     = cmdId;
  req.url       = url;
  req.version   = version;
  req.sha256Hex = sha256;
  req.size      = size;

  const char* error = nullptr;
  if (!_ota.start(req, error)) {
    if (_hooks.onDownloadFailed) _hooks.onDownloadFailed();
    char msg[96];
    if (strcmp(error, "too_large") == 0) {
      snprintf(msg, sizeof(msg), "Image %u B does not fit the %u B OTA slot",
               static_cast<unsigned>(size), static_cast<unsigned>(OtaUpdater::nextSlotSize()));
    } else if (strcmp(error, "low_memory") == 0) {
      snprintf(msg, sizeof(msg), "Largest free heap block %u B, need %u B",
               static_cast<unsigned>(ESP.getMaxAllocHeap()),
               static_cast<unsigned>(OtaConfig::kMinFreeHeapBytes));
    } else {
      strlcpy(msg, "Could not start the update", sizeof(msg));
    }
    _ack(cmdId, "rejected", error, msg);
    return;
  }

  _log(String("OTA: ") + _fwVersion + " -> " + version + " from " + url + " (" +
       String(size) + " B)");
  _reportedState  = OtaState::Idle;
  _reportedPct    = 0;
  _lastProgressAt = 0;

  JsonDocument result;
  result["state"]       = "accepted";
  result["fromVersion"] = _fwVersion;
  result["toVersion"]   = version;
  _ack(cmdId, "ok", nullptr, nullptr, toJson(result));
}

// ── Loop ───────────────────────────────────────────────────────────────────────

void OtaService::service() {
  _serviceDownload();
  _serviceBoot();
}

void OtaService::_publishProgress(const OtaSnapshot& snap, const char* phase) {
  uint8_t pct = percentOf(snap);
  JsonDocument details;
  details["cmdId"]   = _ota.request().cmdId;
  details["phase"]   = phase;
  details["percent"] = pct;
  details["bytes"]   = snap.bytes;
  details["total"]   = snap.total;
  if (_hooks.publishEvent) _hooks.publishEvent("ota-progress", "info", phase, toJson(details));
  _reportedPct    = pct;
  _lastProgressAt = millis();
}

// Polls the download task: progress events while downloading, the failure
// result, or the reboot into the new image.
void OtaService::_serviceDownload() {
  OtaSnapshot snap = _ota.snapshot();
  if (snap.state == OtaState::Idle) return;

  bool entered = snap.state != _reportedState;
  _reportedState = snap.state;

  switch (snap.state) {
    case OtaState::Idle:
      return;

    case OtaState::Downloading: {
      uint8_t pct = percentOf(snap);
      if (entered ||
          (pct >= _reportedPct + OtaConfig::kProgressStepPct &&
           millis() - _lastProgressAt >= OtaConfig::kProgressMinGapMs)) {
        _log(String("OTA: downloading ") + pct + "% (" + snap.bytes + "/" + snap.total + " B)");
        _publishProgress(snap, "downloading");
      }
      return;
    }

    case OtaState::Verifying:
      if (entered) {
        _log("OTA: verifying image");
        _publishProgress(snap, "verifying");
      }
      return;

    case OtaState::Failed: {
      _log(String("OTA: failed (") + snap.error + ") after " + snap.durationMs + " ms");
      JsonDocument details;
      details["cmdId"]       = _ota.request().cmdId;
      details["result"]      = "failed";
      details["error"]       = snap.error;
      details["fromVersion"] = _fwVersion;
      details["toVersion"]   = _ota.request().version;
      details["durationMs"]  = snap.durationMs;
      if (_hooks.publishEvent) _hooks.publishEvent("ota-result", "error", "failed", toJson(details));
      _ota.reset();
      _reportedState = OtaState::Idle;
      if (_hooks.onDownloadFailed) _hooks.onDownloadFailed();
      return;
    }

    case OtaState::ReadyToReboot: {
      _log(String("OTA: image ") + _ota.request().version + " installed in " +
           snap.durationMs + " ms, rebooting");
      _publishProgress(snap, "rebooting");
      // Lets the next boot tell which image runs and report the result.
      const esp_partition_t* boot = esp_ota_get_boot_partition();
      OtaRecord rec;
      rec.cmdId       = _ota.request().cmdId;
      rec.fromVersion = _fwVersion;
      rec.toVersion   = _ota.request().version;
      rec.slot        = boot ? boot->label : "";
      rec.durationMs  = snap.durationMs;
      OtaBoot::saveRecord(rec);

      if (_hooks.enterSafeState) _hooks.enterSafeState("ota-reboot");
      if (_hooks.beforeReboot) _hooks.beforeReboot();
      ESP.restart();
      return;
    }
  }
}

// Confirms a new image once it reaches the broker, rolls it back when the
// window ends, and publishes the previous update's result.
void OtaService::_serviceBoot() {
  bool connected = _hooks.mqttConnected && _hooks.mqttConnected();

  if (_pendingVerify) {
    if (connected) {
      bool ok = OtaBoot::markRunningValid();
      _pendingVerify = false;
      _log(String("OTA: image confirmed after ") + (millis() - _verifyStartAt) + " ms" +
           (ok ? "" : " (mark failed)"));
    } else if (millis() - _verifyStartAt >= OtaConfig::kConfirmWindowMs) {
      _log("OTA: no MQTT connection within the confirmation window, rolling back");
      if (_hooks.enterSafeState) _hooks.enterSafeState("ota-rollback");
      delay(100);
      OtaBoot::rollbackAndReboot();
    }
    return;  // report the result only from a confirmed image
  }

  if (_bootResult && connected) {
    bool success = strcmp(_bootResult, "success") == 0;
    JsonDocument details;
    details["cmdId"]       = _bootRecord.cmdId;
    details["result"]      = _bootResult;
    details["fromVersion"] = _bootRecord.fromVersion;
    details["toVersion"]   = _bootRecord.toVersion;
    details["durationMs"]  = _bootRecord.durationMs;
    if (!success) details["runningVersion"] = _fwVersion;
    if (_hooks.publishEvent &&
        _hooks.publishEvent("ota-result", success ? "info" : "error", _bootResult,
                            toJson(details))) {
      OtaBoot::clearRecord();
      _bootResult = nullptr;
    }
  }
}
