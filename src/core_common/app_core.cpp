#include "app_core.h"

#include <Arduino.h>
#include <WiFi.h>
#include <ConfigStore.h>
#include <M5Unified.h>
#include <Wire.h>
#include <ArduinoJson.h>
#include <app_config.h>
#include <DeviceIdentity.h>
#include <DeviceSetup.h>
#include <stdarg.h>

#include <net/TimeSync.h>
#include <net/WifiManager.h>
#include <net/MqttClient.h>
#include <net/OtaUpdater.h>
#include <esp_ota_ops.h>

#include <sensors/SensorReading.h>
#include <sensors/ProbeRegistry.h>
#include <sensors/ISensorProbe.h>
#include <sensors/SoilMoistureProbe.h>

#include <led/LedManager.h>
#include <led/RgbVerificationManager.h>
#include <actuators/HeaterController.h>
#include <AccessoryPort.h>
#include <util/MillisTimer.h>

namespace {

// ── Global subsystem instances ────────────────────────────────────────────────

DeviceIdentity       g_identity;
ConfigStore          g_configStore;
RuntimeConfig        g_runtimeCfg;
TimeSync             g_timeSync;
WifiManager          g_wifi;
MqttClient           g_mqtt;
ProbeRegistry        g_probes;
LedManager           g_ledMgr;
RgbVerificationManager g_rgbVerification;
HeaterController     g_heater;
AccessoryPortUse     g_accessoryPortUse = AccessoryPortUse::None;
OtaUpdater           g_ota;
DeviceSetup          g_setup;  // device API key / pairing (DeviceSetup.cpp)

// ── State ─────────────────────────────────────────────────────────────────────

uint32_t g_telemetryIntervalMs  = AppConfig::kTelemetryIntervalMs;
// Periodic tasks track when they last ran (`millis() - last >= interval`), which
// stays correct across the ~49.7-day millis() wrap and long MQTT outages.
uint32_t g_lastTelemetryAt       = 0;
uint32_t g_lastStatusHeartbeatAt = 0;
uint32_t g_lastWifiReconnectAt   = 0;
bool     g_wifiReconnectPending  = false;  // non-blocking reconnect in progress
bool     g_ntpSyncLogged         = false;

// OTA progress reporting (serviceOta): last reported state / percent.
OtaState g_otaReportedState   = OtaState::Idle;
uint8_t  g_otaReportedPct     = 0;
uint32_t g_otaLastProgressAt  = 0;

// OTA boot confirmation (spec §6) and the result of the previous update,
// reported once MQTT is up (spec §5).
bool        g_otaPendingVerify  = false;
uint32_t    g_otaVerifyStartAt  = 0;
OtaRecord   g_otaBootRecord;
const char* g_otaBootResult     = nullptr;  // "success" / "rolled-back" to publish

// Saved UI hooks (filled by the calling main.cpp)
AppUiHooks g_hooks;

// cmdId deduplication — circular buffer of recently handled commands. The
// ack status / error code sent for each is remembered so a redelivered
// duplicate gets the same answer (not a blanket "ok" for a rejected command).
struct SeenCmd {
  String id;
  String status;     // empty until the first ack for this cmdId is sent
  String errorCode;
};
constexpr size_t kCmdIdCacheSize = 8;
SeenCmd g_recentCmds[kCmdIdCacheSize];
size_t  g_cmdIdCacheHead = 0;

// ── Logging ───────────────────────────────────────────────────────────────────

void logLine(const String& line) {
  Serial.println(line);
  if (g_hooks.onBootLogLine) {
    g_hooks.onBootLogLine(line);
  }
}

void logf(const char* fmt, ...) {
  char buffer[192];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  logLine(String(buffer));
}

void bootLog(uint32_t& step, const String& message) {
  logf("[BOOT %02lu][+%lums] %s",
       static_cast<unsigned long>(step++),
       static_cast<unsigned long>(millis()),
       message.c_str());
}

// ── Helpers ───────────────────────────────────────────────────────────────────

static SeenCmd* findSeenCmd(const String& id) {
  for (size_t i = 0; i < kCmdIdCacheSize; ++i) {
    if (g_recentCmds[i].id == id) return &g_recentCmds[i];
  }
  return nullptr;
}

static void markCmdIdSeen(const String& id) {
  g_recentCmds[g_cmdIdCacheHead] = SeenCmd{id, String(), String()};
  g_cmdIdCacheHead = (g_cmdIdCacheHead + 1) % kCmdIdCacheSize;
}

// Serialises a result object for publishCommandAck(). Using ArduinoJson
// instead of snprintf keeps free-form strings (timezone, sessionId) escaped
// and never truncates the JSON mid-string.
static String toJson(const JsonDocument& doc) {
  String out;
  serializeJson(doc, out);
  return out;
}

String generateUuidV4() {
  uint32_t a = esp_random();
  uint32_t b = esp_random();
  uint32_t c = esp_random();
  uint32_t d = esp_random();

  uint16_t part3 = static_cast<uint16_t>((b >> 16) & 0x0FFF);
  part3 |= 0x4000;  // Version 4

  uint16_t part4 = static_cast<uint16_t>((c >> 16) & 0x3FFF);
  part4 |= 0x8000;  // RFC 4122 variant

  char uuid[37] = {0};
  snprintf(uuid,
           sizeof(uuid),
           "%08lX-%04lX-%04X-%04X-%04lX%08lX",
           static_cast<unsigned long>(a),
           static_cast<unsigned long>((b >> 16) & 0xFFFF),
           part3,
           part4,
           static_cast<unsigned long>(c & 0xFFFF),
           static_cast<unsigned long>(d));
  return String(uuid);
}

String provisioningApName() {
  String slug = g_identity.macSlug();
  String suffix = slug;
  if (slug.length() > 4) {
    suffix = slug.substring(slug.length() - 4);
  }
  return String(AppConfig::kProvisioningApPrefix) + "-" + suffix;
}

bool isValidPosixTimezone(const String& tz) {
  if (tz.isEmpty()) return false;
  if (tz.length() > 64) return false;
  for (size_t i = 0; i < tz.length(); ++i) {
    char c = tz.charAt(i);
    if (c < 33 || c > 126) return false;
  }
  return true;
}

static void restorePersistedLightIfValid() {
  if (g_configStore.isLightLocalOverrideActive()) {
    logLine("light restore skipped: local override active");
    return;
  }
  PersistedLightState ls = g_configStore.loadLightState();
  if (!ls.valid) return;
  g_ledMgr.applySetLight(ls.color, ls.brightness, ls.cmdId);
  logf("light restore: color=#%02X%02X%02X brt=%u",
       ls.color.r, ls.color.g, ls.color.b, ls.brightness);
}

void logSensorReadings(const char* header, const SensorReading& data, const char* source) {
  logLine(String(header) + " [" + (source ? source : "?") + "]");
  if (data.hasTemperature) logf("  temperature: %.2f C", data.temperatureC);
  if (data.hasHumidity)    logf("  humidity:    %.2f %%", data.humidityPct);
  if (data.hasPressure)    logf("  pressure:    %.2f hPa", data.pressurePa / 100.0f);
  if (data.hasGas)         logf("  gas:         %.0f Ohm", data.gasResistanceOhm);
  if (data.hasIaq)         logf("  iaq:         %.2f (acc=%u)", data.iaq, static_cast<unsigned>(data.iaqAccuracy));
  if (data.hasSoilMoisture) logf("  soil:        %.1f %% (raw=%u, %u mV, dry=%s)",
                                  data.soilMoisturePct,
                                  static_cast<unsigned>(data.soilMoistureRaw),
                                  static_cast<unsigned>(data.soilMoistureMv),
                                  data.soilMoistureDry ? "yes" : "no");
  if (data.hasLux)         logf("  lux:         %.1f", data.lux);
}

// ── Forward declarations ──────────────────────────────────────────────────────

bool publishEvent(const char* type, const char* severity, const char* message,
                  const char* detailsJson = nullptr);
bool publishTelemetry();
bool publishStatus(const char* state, const char* reason = nullptr);
bool publishCommandAck(const String& cmdId, const char* status,
                       const char* errorCode = nullptr,
                       const char* errorMessage = nullptr,
                       const char* resultJson = nullptr);

// ── Probe presence callback ────────────────────────────────────────────────────

void onProbePresenceChange(ISensorProbe* probe, bool present) {
  if (!probe) return;
  logf("Probe %s %s", probe->name(), present ? "connected" : "disconnected");

  char detailsJson[64];
  snprintf(detailsJson, sizeof(detailsJson), "{\"probe\":\"%s\"}", probe->name());
  publishEvent(
    present ? "probe-connected" : "probe-disconnected",
    "info",
    present ? "Sensor probe connected" : "Sensor probe disconnected",
    detailsJson
  );
}

// ── Heater ────────────────────────────────────────────────────────────────────

// Thermostat input: the first present probe with a fresh temperature reading
// (registration order: ENV III before ENV PRO).
bool findHeaterTemperature(float& tempC) {
  for (size_t i = 0; i < g_probes.probeCount(); ++i) {
    if (!g_probes.isPresent(i)) continue;
    SensorReading r{};
    if (!g_probes.lastReading(i, r, AppConfig::kHeaterMaxReadingAgeMs)) continue;
    if (!r.hasTemperature) continue;
    tempC = r.temperatureC;
    return true;
  }
  return false;
}

void fillHeaterJson(JsonObject heater) {
  const HeaterConfig& cfg = g_heater.config();
  heater["mode"]      = heaterModeName(cfg.mode);
  heater["onBelowC"]  = cfg.onBelowC;
  heater["offAboveC"] = cfg.offAboveC;
  heater["relayOn"]   = g_heater.relayOn();
  heater["reason"]    = g_heater.reason();
  if (g_heater.hasTemperature()) {
    heater["temperatureC"] = g_heater.lastTemperatureC();
  } else {
    heater["temperatureC"] = nullptr;
  }
}

// Evaluate the thermostat; on a relay change log it, raise an event and
// refresh the retained status. Returns true when the relay switched.
bool serviceHeater() {
  if (!g_heater.supported()) return false;
  float tempC = 0.0f;
  bool  hasTemp = findHeaterTemperature(tempC);
  if (!g_heater.service(millis(), hasTemp, tempC)) return false;

  bool        on     = g_heater.relayOn();
  const char* reason = g_heater.reason();
  if (hasTemp) logf("Heater relay %s (reason=%s, temp=%.2f C)", on ? "ON" : "OFF", reason, tempC);
  else         logf("Heater relay %s (reason=%s, no temperature)", on ? "ON" : "OFF", reason);

  JsonDocument details;
  details["reason"] = reason;
  details["mode"]   = heaterModeName(g_heater.config().mode);
  if (hasTemp) details["temperatureC"] = tempC;
  bool safetyCut = strcmp(reason, "hard-max") == 0 || strcmp(reason, "no-sensor") == 0;
  publishEvent(on ? "heater-on" : "heater-off",
               safetyCut ? "warning" : "info",
               on ? "Heater switched on" : "Heater switched off",
               toJson(details).c_str());
  publishStatus("online");
  return true;
}

// ── MQTT publish helpers ───────────────────────────────────────────────────────

bool publishEvent(const char* type, const char* severity, const char* message,
                  const char* detailsJson) {
  if (!g_mqtt.isConnected()) return false;

  JsonDocument doc;
  doc["apiVersion"] = AppConfig::kApiVersion;
  doc["msgId"]      = generateUuidV4();
  doc["macaddress"] = g_identity.macDisplay();
  doc["deviceType"] = AppConfig::kDeviceType;
  doc["ts"]         = g_timeSync.unixEpochMs();
  doc["type"]       = type;
  doc["severity"]   = severity;
  doc["message"]    = message;

  if (detailsJson != nullptr) {
    JsonDocument details;
    deserializeJson(details, detailsJson);
    doc["details"] = details;
  }

  String payload;
  serializeJson(doc, payload);
  bool ok = g_mqtt.publish(g_identity.eventsTopic(), payload, false);
  logf("Event [%s/%s]: %s", type, severity, ok ? "ok" : "fail");
  return ok;
}

bool publishStatus(const char* state, const char* reason) {
  if (!g_mqtt.isConnected()) {
    return false;
  }

  JsonDocument doc;
  doc["deviceType"] = AppConfig::kDeviceType;
  doc["state"] = state;
  doc["ts"] = g_timeSync.unixEpochMs();

  if (strcmp(state, "online") == 0) {
    doc["fwVersion"] = AppConfig::kFwVersion;
    doc["fwTarget"] = AppConfig::kFwTarget;
    doc["fwBuild"] = AppConfig::kFwBuild;
    doc["ip"] = WiFi.localIP().toString();
  } else if (reason != nullptr) {
    doc["reason"] = reason;
  }

  // LED state — always included so cloud can sync on reconnect
  {
    CRGB c = g_ledMgr.activeColor();
    char colorHex[8];
    snprintf(colorHex, sizeof(colorHex), "#%02X%02X%02X", c.r, c.g, c.b);
    JsonObject led = doc["led"].to<JsonObject>();
    led["active"]      = g_ledMgr.isLightActive();
    led["activeColor"] = colorHex;
    led["brightness"]  = g_ledMgr.activeBrightness();
    led["lastCmdId"]   = g_ledMgr.lastSetLightCmdId();
    if (g_ledMgr.rgbUnitEnabled()) {
      const RgbUnitConfig& rc = g_ledMgr.rgbUnitConfig();
      led["ledCount"]          = rc.ledCount;
      led["maxCurrentA"]       = rc.maxCurrentA;
      led["estimatedCurrentA"] = roundf(g_ledMgr.rgbEstimatedCurrentA() * 100.0f) / 100.0f;
      led["currentLimited"]    = g_ledMgr.rgbCurrentLimited();
    }
  }

  if (g_heater.supported()) {
    fillHeaterJson(doc["heater"].to<JsonObject>());
  }
  if (AppConfig::kHasAccessoryPort) {
    JsonObject port = doc["accessoryPort"].to<JsonObject>();
    port["pin"] = AppConfig::kHeaterRelayPin;
    port["use"] = accessoryPortUseName(g_accessoryPortUse);
  }

  String payload;
  serializeJson(doc, payload);
  bool ok = g_mqtt.publish(g_identity.statusTopic(), payload, true);
  logf("Status publish (%s): %s", state, ok ? "ok" : "fail");
  return ok;
}

bool publishCommandAck(const String& cmdId, const char* status,
                       const char* errorCode, const char* errorMessage,
                       const char* resultJson) {
  // Remember the answer before the connectivity check, so a redelivery after
  // a lost ack still gets the original status.
  if (SeenCmd* seen = findSeenCmd(cmdId)) {
    if (seen->status.isEmpty()) {
      seen->status    = status ? status : "";
      seen->errorCode = errorCode ? errorCode : "";
    }
  }

  if (!g_mqtt.isConnected()) {
    return false;
  }

  JsonDocument ack;
  ack["cmdId"] = cmdId;
  ack["status"] = status;
  ack["ts"] = g_timeSync.unixEpochMs();
  ack["deviceType"] = AppConfig::kDeviceType;

  if (errorCode != nullptr || errorMessage != nullptr) {
    JsonObject err = ack["error"].to<JsonObject>();
    if (errorCode != nullptr) {
      err["code"] = errorCode;
    }
    if (errorMessage != nullptr) {
      err["message"] = errorMessage;
    }
  }

  if (resultJson != nullptr) {
    JsonDocument result;
    deserializeJson(result, resultJson);
    ack["result"] = result;
  }

  String payload;
  serializeJson(ack, payload);
  bool ok = g_mqtt.publish(g_identity.cmdAckTopic(), payload, false);
  logf("CMD ACK publish: %s (cmdId=%s status=%s error=%s)",
       ok ? "ok" : "fail",
       cmdId.c_str(),
       status ? status : "",
       errorCode ? errorCode : "-");
  return ok;
}

static bool publishRgbVerificationResult(
    const String& sessionId, const char* result, const char* reason,
    uint32_t durationMs, uint32_t confirmWindowMs, const char* pattern) {
  if (!g_mqtt.isConnected()) return false;

  JsonDocument doc;
  doc["msgId"]     = generateUuidV4();
  doc["ts"]        = g_timeSync.unixEpochMs();
  doc["deviceType"] = AppConfig::kDeviceType;
  doc["type"]      = "rgb-verification-result";
  doc["sessionId"] = sessionId;
  doc["result"]    = result;
  doc["reason"]    = reason;
  JsonObject meta  = doc["meta"].to<JsonObject>();
  meta["pattern"]         = pattern;
  meta["durationMs"]      = durationMs;
  meta["confirmWindowMs"] = confirmWindowMs;

  String payload;
  serializeJson(doc, payload);
  bool ok = g_mqtt.publish(g_identity.eventsTopic(), payload, false);
  logf("rgb.verify.event.published %s %s", sessionId.c_str(), result);
  return ok;
}

// ── Soil calibration ───────────────────────────────────────────────────────────

// Probes are registered by main.cpp, so locate the soil probe by its
// telemetry type. `present` reports whether it is physically connected.
SoilMoistureProbe* findSoilProbe(bool* present = nullptr) {
  for (size_t i = 0; i < g_probes.probeCount(); ++i) {
    ISensorProbe* p = g_probes.probeAt(i);
    if (p && strcmp(p->telemetryType(), "soil-moisture") == 0) {
      if (present) *present = g_probes.isPresent(i);
      return static_cast<SoilMoistureProbe*>(p);
    }
  }
  if (present) *present = false;
  return nullptr;
}

// Soil calibration lives in three places that must stay in sync: the probe
// (used by sample()), g_runtimeCfg (reported back) and NVS (survives reboot).
void applySoilCalibration(uint16_t dryMv, uint16_t wetMv, bool persist) {
  if (SoilMoistureProbe* soil = findSoilProbe()) {
    soil->setCalibration(dryMv, wetMv);
  }
  g_runtimeCfg.soilDryMv = dryMv;
  g_runtimeCfg.soilWetMv = wetMv;
  if (g_hooks.onSoilCalibrationChanged) {
    g_hooks.onSoilCalibrationChanged(dryMv, wetMv);
  }
  if (persist) {
    g_configStore.setSoilCalibration(dryMv, wetMv);
  }
  logf("Soil calibration: dry=%u mV -> 0 %%, wet=%u mV -> 100 %%",
       static_cast<unsigned>(dryMv), static_cast<unsigned>(wetMv));
}

// Capture the live AOUT level as the wet or dry point. Shared by the
// `calibrate-soil` MQTT command and on-device UI (SET DRY / SET WET buttons).
// On rejection `error` names the reason (static string) and nothing changes.
bool captureSoilCalibrationPoint(bool wet, uint16_t& capturedMv, const char*& error) {
  bool present = false;
  SoilMoistureProbe* soil = findSoilProbe(&present);
  if (!soil || !present) {
    error = "probe_not_present";
    return false;
  }
  capturedMv     = soil->readMilliVolts();
  uint16_t dryMv = wet ? soil->dryMv() : capturedMv;
  uint16_t wetMv = wet ? capturedMv : soil->wetMv();
  if (!isValidSoilCalibration(dryMv, wetMv, AppConfig::kSoilMoistureMaxMv)) {
    error = "invalid_soil_calibration";
    return false;
  }
  applySoilCalibration(dryMv, wetMv, true);
  error = nullptr;
  return true;
}

// ── MQTT command handler ───────────────────────────────────────────────────────

// ── Firmware update (OTA) ─────────────────────────────────────────────────────

void handleFirmwareUpdateCommand(const String& cmdId, JsonVariantConst params) {
  if (!AppConfig::kOtaEnabled) {
    publishCommandAck(cmdId, "rejected", "ota_disabled",
                      "No firmware signing key in this build");
    return;
  }
  if (g_ota.busy()) {
    publishCommandAck(cmdId, "rejected", "busy", "A firmware update is already in progress");
    return;
  }
  if (g_otaPendingVerify) {
    publishCommandAck(cmdId, "rejected", "pending_verify",
                      "Running image is not confirmed yet");
    return;
  }

  String   target  = params["fwTarget"] | "";
  String   version = params["version"]  | "";
  String   url     = params["url"]      | "";
  String   sha256  = params["sha256"]   | "";
  uint32_t size    = params["size"]     | 0U;
  bool     force   = params["force"]    | false;

  String   signature = params["signature"] | "";

  // Development builds may fetch over plain http from a lab server; signature
  // and SHA-256 checks still apply.
  bool https = url.startsWith("https://");
  bool urlOk = url.length() <= AppConfig::kOtaMaxUrlLength &&
               (https || (AppConfig::kOtaAllowHttp && url.startsWith("http://")));
  bool versionOk = false;
  int  cmp = OtaUpdater::compareVersions(version, AppConfig::kFwVersion, versionOk);
  if (!urlOk || size == 0 || !OtaUpdater::isSha256Hex(sha256) || !versionOk ||
      !params["size"].is<uint32_t>()) {
    publishCommandAck(cmdId, "rejected", "invalid_params",
                      AppConfig::kOtaAllowHttp
                        ? "Need fwTarget, version X.Y.Z, http(s) url <= 256 chars, size > 0, "
                          "sha256 as 64 lowercase hex chars"
                        : "Need fwTarget, version X.Y.Z, https url <= 256 chars, size > 0, "
                          "sha256 as 64 lowercase hex chars");
    return;
  }
  if (target != AppConfig::kFwTarget) {
    char msg[96];
    snprintf(msg, sizeof(msg), "Image is for %s, this device runs %s",
             target.c_str(), AppConfig::kFwTarget);
    publishCommandAck(cmdId, "rejected", "target_mismatch", msg);
    return;
  }
  if (cmp <= 0 && !force) {
    char msg[96];
    snprintf(msg, sizeof(msg), "%s is not newer than running %s (use force)",
             version.c_str(), AppConfig::kFwVersion);
    publishCommandAck(cmdId, "rejected", "not_newer", msg);
    return;
  }
  // Authenticates target, version, size and hash before anything is fetched.
  const char* sigError = nullptr;
  if (!OtaUpdater::verifyManifestSignature(target, version, size, sha256, signature, sigError)) {
    publishCommandAck(cmdId, "rejected", sigError,
                      strcmp(sigError, "signature_missing") == 0
                        ? "params.signature is required"
                        : "Signature does not match a trusted firmware signing key");
    return;
  }
  // Certificate validity periods need a real clock.
  if (https && !g_timeSync.isSynced()) {
    publishCommandAck(cmdId, "rejected", "clock_not_synced",
                      "Clock not synced yet; needed to validate the server certificate");
    return;
  }

  OtaRequest req;
  req.cmdId     = cmdId;
  req.url       = url;
  req.version   = version;
  req.sha256Hex = sha256;
  req.size      = size;

  const char* error = nullptr;
  if (!g_ota.start(req, error)) {
    char msg[96];
    if (strcmp(error, "too_large") == 0) {
      snprintf(msg, sizeof(msg), "Image %u B does not fit the %u B OTA slot",
               static_cast<unsigned>(size), static_cast<unsigned>(OtaUpdater::nextSlotSize()));
    } else if (strcmp(error, "low_memory") == 0) {
      snprintf(msg, sizeof(msg), "Largest free heap block %u B, need %u B",
               static_cast<unsigned>(ESP.getMaxAllocHeap()),
               static_cast<unsigned>(AppConfig::kOtaMinFreeHeapBytes));
    } else {
      strlcpy(msg, "Could not start the update", sizeof(msg));
    }
    publishCommandAck(cmdId, "rejected", error, msg);
    return;
  }

  logf("OTA: %s -> %s from %s (%u B)", AppConfig::kFwVersion, version.c_str(),
       url.c_str(), static_cast<unsigned>(size));
  g_otaReportedState  = OtaState::Idle;
  g_otaReportedPct    = 0;
  g_otaLastProgressAt = 0;

  JsonDocument result;
  result["state"]       = "accepted";
  result["fromVersion"] = AppConfig::kFwVersion;
  result["toVersion"]   = version;
  publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
}

void publishOtaProgress(const OtaSnapshot& snap, const char* phase) {
  uint8_t pct = snap.total ? static_cast<uint8_t>((uint64_t)snap.bytes * 100 / snap.total) : 0;
  JsonDocument details;
  details["cmdId"]   = g_ota.request().cmdId;
  details["phase"]   = phase;
  details["percent"] = pct;
  details["bytes"]   = snap.bytes;
  details["total"]   = snap.total;
  publishEvent("ota-progress", "info", phase, toJson(details).c_str());
  g_otaReportedPct    = pct;
  g_otaLastProgressAt = millis();
}

// Polls the download task: progress events while downloading, the failure
// result, or the reboot into the new image.
void serviceOta() {
  OtaSnapshot snap = g_ota.snapshot();
  if (snap.state == OtaState::Idle) return;

  bool entered = snap.state != g_otaReportedState;
  g_otaReportedState = snap.state;

  switch (snap.state) {
    case OtaState::Idle:
      return;

    case OtaState::Downloading: {
      uint8_t pct = snap.total ? static_cast<uint8_t>((uint64_t)snap.bytes * 100 / snap.total) : 0;
      if (entered ||
          (pct >= g_otaReportedPct + AppConfig::kOtaProgressStepPct &&
           millis() - g_otaLastProgressAt >= AppConfig::kOtaProgressMinGapMs)) {
        logf("OTA: downloading %u%% (%u/%u B)", pct,
             static_cast<unsigned>(snap.bytes), static_cast<unsigned>(snap.total));
        publishOtaProgress(snap, "downloading");
      }
      return;
    }

    case OtaState::Verifying:
      if (entered) {
        logLine("OTA: verifying image");
        publishOtaProgress(snap, "verifying");
      }
      return;

    case OtaState::Failed: {
      logf("OTA: failed (%s) after %u ms", snap.error, static_cast<unsigned>(snap.durationMs));
      JsonDocument details;
      details["cmdId"]       = g_ota.request().cmdId;
      details["result"]      = "failed";
      details["error"]       = snap.error;
      details["fromVersion"] = AppConfig::kFwVersion;
      details["toVersion"]   = g_ota.request().version;
      details["durationMs"]  = snap.durationMs;
      publishEvent("ota-result", "error", "failed", toJson(details).c_str());
      g_ota.reset();
      g_otaReportedState = OtaState::Idle;
      return;
    }

    case OtaState::ReadyToReboot: {
      logf("OTA: image %s installed in %u ms, rebooting",
           g_ota.request().version.c_str(), static_cast<unsigned>(snap.durationMs));
      publishOtaProgress(snap, "rebooting");
      // Lets the next boot tell which image runs and report the result.
      {
        const esp_partition_t* boot = esp_ota_get_boot_partition();
        OtaRecord rec;
        rec.cmdId       = g_ota.request().cmdId;
        rec.fromVersion = AppConfig::kFwVersion;
        rec.toVersion   = g_ota.request().version;
        rec.slot        = boot ? boot->label : "";
        rec.durationMs  = snap.durationMs;
        OtaBoot::saveRecord(rec);
      }
      // Actuators to a safe state; the heater resumes from its saved config
      // after boot like on any restart.
      g_heater.forceOff("ota-reboot");
      g_ledMgr.setRgbUnitOff();
      g_ledMgr.setOff();
      publishStatus("offline", "firmware-update");
      uint32_t flushUntil = millis() + 300;  // let MQTT push the last messages
      while ((int32_t)(millis() - flushUntil) < 0) {
        g_mqtt.loop();
        delay(10);
      }
      ESP.restart();
      return;
    }
  }
}

// At boot: is this a new, unconfirmed image, and is there an update result
// to report from before the reboot?
void otaBootCheck() {
  String running = OtaBoot::runningSlot();
  g_otaPendingVerify = OtaBoot::runningPendingVerify();
  g_otaVerifyStartAt = millis();
  if (g_otaPendingVerify) {
    logf("OTA: new image in %s awaiting confirmation (%lu s to reach MQTT)",
         running.c_str(), static_cast<unsigned long>(AppConfig::kOtaConfirmWindowMs / 1000));
  }

  if (!OtaBoot::loadRecord(g_otaBootRecord)) return;

  if (g_otaBootRecord.slot == running) {
    // The new image runs; success is reported once it is confirmed.
    g_otaBootResult = "success";
  } else if (OtaBoot::lastInvalidSlot() == g_otaBootRecord.slot) {
    g_otaBootResult = "rolled-back";
    logf("OTA: update to %s was rolled back", g_otaBootRecord.toVersion.c_str());
  } else {
    // E.g. reflashed over USB since: nothing to report.
    logf("OTA: stale update record for %s dropped", g_otaBootRecord.slot.c_str());
    OtaBoot::clearRecord();
  }
}

// Confirms a new image once it reaches the broker, rolls it back when the
// window ends, and publishes the previous update's result.
void serviceOtaBoot() {
  if (g_otaPendingVerify) {
    if (g_mqtt.isConnected()) {
      bool ok = OtaBoot::markRunningValid();
      g_otaPendingVerify = false;
      logf("OTA: image confirmed after %lu ms%s",
           static_cast<unsigned long>(millis() - g_otaVerifyStartAt), ok ? "" : " (mark failed)");
    } else if (millis() - g_otaVerifyStartAt >= AppConfig::kOtaConfirmWindowMs) {
      logLine("OTA: no MQTT connection within the confirmation window, rolling back");
      g_heater.forceOff("ota-rollback");
      g_ledMgr.setRgbUnitOff();
      g_ledMgr.setOff();
      delay(100);
      OtaBoot::rollbackAndReboot();
    }
    return;  // report the result only from a confirmed image
  }

  if (g_otaBootResult && g_mqtt.isConnected()) {
    bool success = strcmp(g_otaBootResult, "success") == 0;
    JsonDocument details;
    details["cmdId"]       = g_otaBootRecord.cmdId;
    details["result"]      = g_otaBootResult;
    details["fromVersion"] = g_otaBootRecord.fromVersion;
    details["toVersion"]   = g_otaBootRecord.toVersion;
    details["durationMs"]  = g_otaBootRecord.durationMs;
    if (!success) details["runningVersion"] = AppConfig::kFwVersion;
    if (publishEvent("ota-result", success ? "info" : "error", g_otaBootResult,
                     toJson(details).c_str())) {
      OtaBoot::clearRecord();
      g_otaBootResult = nullptr;
    }
  }
}

void handleMqttCommand(const String& topicStr, const String& payloadStr) {
  if (topicStr != g_identity.cmdTopic()) {
    logf("MQTT msg ignored on %s", topicStr.c_str());
    return;
  }

  JsonDocument cmd;
  DeserializationError err = deserializeJson(cmd, payloadStr);
  if (err) {
    logf("CMD parse error: %s", err.c_str());
    return;
  }

  String cmdId    = cmd["cmdId"]    | "";
  String type     = cmd["type"]     | "";
  uint64_t issuedAt = cmd["issuedAt"] | 0ULL;
  uint32_t ttlMs  = cmd["ttlMs"]    | 0U;

  logf("CMD recv: type=%s cmdId=%s", type.c_str(), cmdId.c_str());

  if (cmdId.isEmpty() || type.isEmpty() || issuedAt == 0 || ttlMs == 0) {
    logLine("CMD invalid: missing required fields");
    return;
  }

  if (const SeenCmd* seen = findSeenCmd(cmdId)) {
    // Copy first: publishCommandAck looks the entry up again.
    String status    = seen->status.isEmpty() ? String("ok") : seen->status;
    String errorCode = seen->errorCode;
    logf("CMD duplicate ignored, re-acking %s (cmdId=%s)", status.c_str(), cmdId.c_str());
    publishCommandAck(cmdId, status.c_str(),
                      errorCode.isEmpty() ? nullptr : errorCode.c_str(),
                      errorCode.isEmpty() ? nullptr : "Duplicate of an already handled command");
    return;
  }
  markCmdIdSeen(cmdId);

  uint64_t now = g_timeSync.unixEpochMs();
  if (now > (issuedAt + ttlMs)) {
    publishCommandAck(cmdId, "expired");
    return;
  }

  if (type == "request-telemetry") {
    bool ok = publishTelemetry();
    publishCommandAck(cmdId, ok ? "ok" : "error",
                      ok ? nullptr : "telemetry_failed",
                      ok ? nullptr : "Telemetry publish failed");
    return;
  }

  if ((type == "reboot" || type == "factory-reset") && g_ota.busy()) {
    publishCommandAck(cmdId, "rejected", "ota_in_progress",
                      "A firmware update is in progress");
    return;
  }

  if (type == "firmware-update") {
    handleFirmwareUpdateCommand(cmdId, cmd["params"]);
    return;
  }

  if (type == "reboot") {
    publishCommandAck(cmdId, "ok");
    uint32_t delayMs = cmd["params"]["delayMs"] | 0U;
    delay(delayMs);
    publishStatus("offline", "shutdown");
    delay(200);  // brief window for MQTT to flush
    ESP.restart();
    return;
  }

  if (type == "set-config") {
    // Soil points are optional and merged with the current pair; validate the
    // merged pair before touching anything so a bad request changes nothing.
    uint16_t soilDryMv = cmd["params"]["soilDryMv"] | g_runtimeCfg.soilDryMv;
    uint16_t soilWetMv = cmd["params"]["soilWetMv"] | g_runtimeCfg.soilWetMv;
    if (!isValidSoilCalibration(soilDryMv, soilWetMv, AppConfig::kSoilMoistureMaxMv)) {
      publishCommandAck(cmdId, "rejected", "invalid_soil_calibration",
                        "soilWetMv must be > 0 and < soilDryMv <= 3300");
      return;
    }

    // RGB chain: attached LED count and current limit (amperes, 0 = off).
    RgbUnitConfig rgbCfg = g_ledMgr.rgbUnitConfig();
    JsonVariantConst rgbCountVar = cmd["params"]["rgbLedCount"];
    JsonVariantConst rgbMaxAVar  = cmd["params"]["rgbMaxCurrentA"];
    if (!rgbCountVar.isNull()) {
      if (!rgbCountVar.is<int>() || !isValidRgbLedCount(rgbCountVar.as<int>())) {
        char msg[64];
        snprintf(msg, sizeof(msg), "rgbLedCount must be an integer 1-%u",
                 static_cast<unsigned>(AppConfig::kRgbUnitLedCount));
        publishCommandAck(cmdId, "rejected", "invalid_rgb_led_count", msg);
        return;
      }
      rgbCfg.ledCount = static_cast<uint8_t>(rgbCountVar.as<int>());
    }
    if (!rgbMaxAVar.isNull()) {
      if (!rgbMaxAVar.is<float>() || !isValidRgbMaxCurrentA(rgbMaxAVar.as<float>())) {
        publishCommandAck(cmdId, "rejected", "invalid_rgb_max_current",
                          "rgbMaxCurrentA must be 0 (no limit) or 0.1-10 A");
        return;
      }
      rgbCfg.maxCurrentA = rgbMaxAVar.as<float>();
    }
    bool rgbChanged = rgbCfg.ledCount != g_ledMgr.rgbUnitConfig().ledCount ||
                      rgbCfg.maxCurrentA != g_ledMgr.rgbUnitConfig().maxCurrentA;

    uint32_t requestedInterval = cmd["params"]["telemetryIntervalMs"] | g_telemetryIntervalMs;
    g_telemetryIntervalMs = constrain(requestedInterval,
                                      AppConfig::kMinTelemetryIntervalMs,
                                      AppConfig::kMaxTelemetryIntervalMs);
    g_runtimeCfg.telemetryIntervalMs = g_telemetryIntervalMs;
    g_configStore.setTelemetryInterval(g_telemetryIntervalMs);
    g_lastTelemetryAt = millis();
    g_probes.setSampleIntervalMs(g_telemetryIntervalMs);
    if (soilDryMv != g_runtimeCfg.soilDryMv || soilWetMv != g_runtimeCfg.soilWetMv) {
      applySoilCalibration(soilDryMv, soilWetMv, true);
    }
    if (rgbChanged) {
      g_ledMgr.setRgbUnitConfig(rgbCfg);
      g_configStore.saveRgbUnitConfig(rgbCfg);
      logf("RGB chain: %u LEDs, current limit %.2f A", rgbCfg.ledCount, rgbCfg.maxCurrentA);
    }
    JsonDocument result;
    result["telemetryIntervalMs"] = g_telemetryIntervalMs;
    result["soilDryMv"]           = soilDryMv;
    result["soilWetMv"]           = soilWetMv;
    result["rgbLedCount"]         = rgbCfg.ledCount;
    result["rgbMaxCurrentA"]      = rgbCfg.maxCurrentA;
    publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    if (rgbChanged) publishStatus("online");
    return;
  }

  if (type == "calibrate-soil") {
    // Capture the live AOUT level as one calibration point, in place:
    //   {"point":"wet"}   right after a thorough watering  -> 100 %
    //   {"point":"dry"}   when the pot is bone dry          -> 0 %
    //   {"point":"reset"} back to the compile-time (water-based) defaults
    String point = cmd["params"]["point"] | "";
    if (point == "reset") {
      g_configStore.clearSoilCalibration();
      applySoilCalibration(AppConfig::kSoilMoistureDryMv, AppConfig::kSoilMoistureWetMv, false);
    } else if (point == "dry" || point == "wet") {
      uint16_t mv = 0;
      const char* error = nullptr;
      if (!captureSoilCalibrationPoint(point == "wet", mv, error)) {
        char msg[96];
        if (strcmp(error, "probe_not_present") == 0) {
          strlcpy(msg, "Soil probe is not connected", sizeof(msg));
        } else {
          snprintf(msg, sizeof(msg), "Captured %u mV would put the wet point at/above the dry point (dry %u / wet %u)",
                   static_cast<unsigned>(mv),
                   static_cast<unsigned>(g_runtimeCfg.soilDryMv),
                   static_cast<unsigned>(g_runtimeCfg.soilWetMv));
        }
        publishCommandAck(cmdId, "rejected", error, msg);
        return;
      }
    } else {
      publishCommandAck(cmdId, "rejected", "invalid_point", "params.point must be \"dry\", \"wet\" or \"reset\"");
      return;
    }
    char resultJson[96];
    snprintf(resultJson, sizeof(resultJson),
             "{\"point\":\"%s\",\"soilDryMv\":%u,\"soilWetMv\":%u}",
             point.c_str(),
             static_cast<unsigned>(g_runtimeCfg.soilDryMv),
             static_cast<unsigned>(g_runtimeCfg.soilWetMv));
    publishCommandAck(cmdId, "ok", nullptr, nullptr, resultJson);
    return;
  }

  if (type == "set-timezone") {
    String posixTz = cmd["params"]["posixTz"] | "";
    if (!isValidPosixTimezone(posixTz)) {
      publishCommandAck(cmdId, "rejected", "invalid_timezone",
                        "params.posixTz must be a non-empty POSIX TZ string (max 64 chars)");
      return;
    }
    if (!g_timeSync.applyTimezone(posixTz)) {
      publishCommandAck(cmdId, "error", "timezone_apply_failed",
                        "Failed to apply timezone on device");
      return;
    }
    g_configStore.setTimezone(posixTz);
    JsonDocument result;
    result["appliedTz"] = posixTz;
    result["clockMode"] = "local";
    publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    return;
  }

  if (type == "set-led") {
    String mode     = cmd["params"]["mode"]     | "off";
    String colorStr = cmd["params"]["color"]    | "white";
    uint32_t durationMs = cmd["params"]["durationMs"] | 0U;
    g_ledMgr.applyCommand(mode.c_str(), colorStr.c_str(), durationMs);
    publishCommandAck(cmdId, "ok");
    return;
  }

  if (!g_ledMgr.rgbUnitEnabled() &&
      (type == "set-light" || type == "force-light-on" ||
       type == "start-rgb-verification")) {
    publishCommandAck(cmdId, "rejected", "rgb_not_supported",
                      "RGB chain is not enabled on this device (see set-accessory-port)");
    return;
  }

  if (type == "set-light") {
    if (g_rgbVerification.isPending()) {
      publishCommandAck(cmdId, "rejected", "verification_in_progress",
                        "RGB verification session is active");
      return;
    }
    if (g_configStore.isLightLocalOverrideActive()) {
      publishCommandAck(cmdId, "rejected", "local_override_active",
                        "Local light OFF override is active");
      return;
    }
    const char* colorStr = cmd["params"]["targetColor"] | "";
    CRGB targetColor;
    if (!LedManager::parseHexColor(colorStr, targetColor)) {
      publishCommandAck(cmdId, "rejected", "invalid_color",
                        "targetColor must be a valid #RRGGBB hex string");
      return;
    }
    int brightness = cmd["params"]["brightness"] | -1;
    if (brightness < 0 || brightness > 255) {
      publishCommandAck(cmdId, "rejected", "invalid_brightness", "brightness must be 0-255");
      return;
    }
    logf("set-light apply: color=%s brightness=%d", colorStr, brightness);
    uint64_t appliedAt = g_timeSync.unixEpochMs();
    g_ledMgr.applySetLight(targetColor, static_cast<uint8_t>(brightness), cmdId);
    g_configStore.saveLightState(targetColor, static_cast<uint8_t>(brightness), cmdId);
    char activeColorHex[8];
    snprintf(activeColorHex, sizeof(activeColorHex), "#%02X%02X%02X",
             targetColor.r, targetColor.g, targetColor.b);
    char resultJson[96];
    snprintf(resultJson, sizeof(resultJson),
             "{\"activeColor\":\"%s\",\"brightness\":%d,\"appliedAt\":%llu}",
             activeColorHex, brightness, (unsigned long long)appliedAt);
    publishCommandAck(cmdId, "ok", nullptr, nullptr, resultJson);
    return;
  }

  if (type == "force-light-on") {
    if (g_rgbVerification.isPending()) {
      publishCommandAck(cmdId, "rejected", "verification_in_progress",
                        "RGB verification session is active");
      return;
    }
    const char* colorStr = cmd["params"]["targetColor"] | "";
    CRGB targetColor;
    if (!LedManager::parseHexColor(colorStr, targetColor)) {
      publishCommandAck(cmdId, "rejected", "invalid_color",
                        "targetColor must be a valid #RRGGBB hex string");
      return;
    }
    int brightness = cmd["params"]["brightness"] | -1;
    if (brightness < 0 || brightness > 255) {
      publishCommandAck(cmdId, "rejected", "invalid_brightness", "brightness must be 0-255");
      return;
    }
    logf("force-light-on apply: color=%s brightness=%d", colorStr, brightness);
    g_configStore.setLightLocalOverride(false);
    uint64_t appliedAt = g_timeSync.unixEpochMs();
    g_ledMgr.applySetLight(targetColor, static_cast<uint8_t>(brightness), cmdId);
    g_configStore.saveLightState(targetColor, static_cast<uint8_t>(brightness), cmdId);
    char activeColorHex[8];
    snprintf(activeColorHex, sizeof(activeColorHex), "#%02X%02X%02X",
             targetColor.r, targetColor.g, targetColor.b);
    char resultJson[128];
    snprintf(resultJson, sizeof(resultJson),
             "{\"activeColor\":\"%s\",\"brightness\":%d,\"appliedAt\":%llu,\"localOverrideCleared\":true}",
             activeColorHex, brightness, (unsigned long long)appliedAt);
    publishCommandAck(cmdId, "ok", nullptr, nullptr, resultJson);
    return;
  }

  if (type == "start-rgb-verification") {
    String sessionId      = cmd["params"]["sessionId"]         | "";
    String pattern        = cmd["params"]["pattern"]           | "";
    uint32_t durationMs      = cmd["params"]["durationMs"]     | AppConfig::kRgbVerifyDefaultDurationMs;
    uint32_t confirmWindowMs = cmd["params"]["confirmWindowMs"] | AppConfig::kRgbVerifyDefaultConfirmWindowMs;

    bool   ackOk = false;
    String ackError;
    g_rgbVerification.handleCommand(cmdId, sessionId, pattern,
                                    durationMs, confirmWindowMs,
                                    ackOk, ackError);
    if (ackOk) {
      logf("rgb.verify.start %s", sessionId.c_str());
      if (g_hooks.onRgbVerifyStart) {
        g_hooks.onRgbVerifyStart(sessionId, confirmWindowMs, millis());
      }
      JsonDocument result;
      result["sessionId"] = sessionId;
      result["state"]     = "pending_verification";
      publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    } else {
      if (ackError == "led_driver_unavailable") {
        publishCommandAck(cmdId, "rejected", "led_driver_unavailable", "LED driver unavailable");
      } else {
        publishCommandAck(cmdId, "rejected", ackError.c_str(), nullptr);
      }
    }
    return;
  }

  if (type == "confirm-rgb-verification" || type == "reject-rgb-verification") {
    if (!g_rgbVerification.isPending()) {
      publishCommandAck(cmdId, "rejected", "no_pending_verification",
                        "No RGB verification session is currently pending");
      return;
    }
    String sessionId = cmd["params"]["sessionId"] | "";
    String activeSession = g_rgbVerification.activeSessionId();
    if (!sessionId.isEmpty() && sessionId != activeSession) {
      publishCommandAck(cmdId, "rejected", "session_id_mismatch",
                        "Provided sessionId does not match active pending session");
      return;
    }
    if (type == "confirm-rgb-verification") {
      g_rgbVerification.onConfirm();
    } else {
      g_rgbVerification.onReject();
    }
    JsonDocument result;
    result["sessionId"] = activeSession;
    result["state"]     = "resolved";
    result["action"]    = type == "confirm-rgb-verification" ? "confirm" : "reject";
    publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    return;
  }

  if (type == "set-accessory-port") {
    // {"use":"none"|"rgb"|"relay"} — what is plugged into the shared port.
    // Stored in NVS; the device reboots to re-initialise its pins.
    if (!AppConfig::kHasAccessoryPort) {
      publishCommandAck(cmdId, "rejected", "not_applicable",
                        "RGB chain and heater relay have separate pins on this device");
      return;
    }
    AccessoryPortUse use;
    const char* useStr = cmd["params"]["use"] | (const char*)nullptr;
    if (!parseAccessoryPortUse(useStr, use)) {
      publishCommandAck(cmdId, "rejected", "invalid_use",
                        "params.use must be \"none\", \"rgb\" or \"relay\"");
      return;
    }
    bool reboot = use != g_accessoryPortUse;
    JsonDocument result;
    result["use"]       = accessoryPortUseName(use);
    result["rebooting"] = reboot;
    publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    if (reboot) appSetAccessoryPortUse(use, "set-accessory-port command");
    return;
  }

  if (type == "set-heater") {
    // Missing fields keep their current value, e.g. {"mode":"off"} keeps the
    // thresholds. The merged config is validated before anything changes.
    if (!g_heater.supported()) {
      publishCommandAck(cmdId, "rejected", "heater_not_supported",
                        "No heater relay enabled on this device (see set-accessory-port)");
      return;
    }
    HeaterConfig next = g_heater.config();
    const char* modeStr = cmd["params"]["mode"] | (const char*)nullptr;
    if (modeStr != nullptr && !parseHeaterMode(modeStr, next.mode)) {
      publishCommandAck(cmdId, "rejected", "invalid_mode",
                        "params.mode must be \"off\", \"on\" or \"auto\"");
      return;
    }
    next.onBelowC  = cmd["params"]["onBelowC"]  | next.onBelowC;
    next.offAboveC = cmd["params"]["offAboveC"] | next.offAboveC;
    const char* error = nullptr;
    if (!isValidHeaterConfig(next, error)) {
      char msg[112];
      snprintf(msg, sizeof(msg),
               "Need %.0f <= onBelowC, offAboveC <= %.0f and offAboveC - onBelowC >= %.1f",
               AppConfig::kHeaterMinSetpointC, AppConfig::kHeaterMaxSetpointC,
               AppConfig::kHeaterMinHysteresisC);
      publishCommandAck(cmdId, "rejected", error, msg);
      return;
    }

    g_heater.setConfig(next);
    g_configStore.saveHeaterConfig(next);
    logf("set-heater: mode=%s onBelow=%.1f offAbove=%.1f",
         heaterModeName(next.mode), next.onBelowC, next.offAboveC);
    // Apply now so the ack reports the resulting relay state. A relay change
    // already refreshes the status; otherwise publish it for the new config.
    bool switched = serviceHeater();

    JsonDocument result;
    fillHeaterJson(result.to<JsonObject>());
    publishCommandAck(cmdId, "ok", nullptr, nullptr, toJson(result).c_str());
    if (!switched) publishStatus("online");
    return;
  }

  if (type == "factory-reset") {
    bool confirm = cmd["params"]["confirm"] | false;
    if (!confirm) {
      publishCommandAck(cmdId, "rejected", "confirm_required",
                        "factory-reset requires confirm=true");
      return;
    }
    publishCommandAck(cmdId, "ok");
    publishEvent("factory-reset", "info", "Factory reset initiated, rebooting");
    delay(200);
    publishStatus("offline", "factory-reset");
    delay(100);
    g_configStore.clear();
    g_setup.clear();  // device key + pairing code: re-pair after reset
    ESP.restart();
    return;
  }

  publishCommandAck(cmdId, "rejected", "unsupported_command", "Unsupported command type");
}

// ── Telemetry ──────────────────────────────────────────────────────────────────

static size_t publishProbe(ISensorProbe* probe, const SensorReading& r, uint64_t tsMs) {
  JsonDocument doc;
  doc["apiVersion"]  = AppConfig::kApiVersion;
  doc["msgId"]       = generateUuidV4();
  doc["macaddress"]  = g_identity.macDisplay();
  doc["deviceType"]  = AppConfig::kDeviceType;
  doc["sensorType"]  = probe->telemetryType();
  doc["probe"]       = probe->name();
  doc["timestampMs"] = tsMs;

  JsonArray measurements = doc["measurements"].to<JsonArray>();
  size_t    cnt          = 0;

  auto add = [&](const char* metric, float value, const char* unit) {
    JsonObject m = measurements.add<JsonObject>();
    m["metric"] = metric;
    m["value"]  = value;
    m["unit"]   = unit;
    ++cnt;
  };

  if (r.hasTemperature)  add("temperature",   r.temperatureC,     "C");
  if (r.hasHumidity)     add("humidity",      r.humidityPct,      "percent");
  if (r.hasPressure)     add("pressure",      r.pressurePa,       "Pa");
  if (r.hasGas)          add("gasResistance", r.gasResistanceOhm, "Ohm");
  if (r.hasIaq) {
    JsonObject m  = measurements.add<JsonObject>();
    m["metric"]   = "iaq";
    m["value"]    = r.iaq;
    m["unit"]     = "index";
    m["accuracy"] = r.iaqAccuracy;
    ++cnt;
  }
  if (r.hasSoilMoisture) {
    add("soilMoisture",    r.soilMoisturePct, "percent");
    add("soilMoistureRaw", static_cast<float>(r.soilMoistureRaw), "raw");
    JsonObject m  = measurements.add<JsonObject>();
    m["metric"]   = "soilMoistureDry";
    m["value"]    = r.soilMoistureDry ? 1 : 0;
    m["unit"]     = "bool";
    ++cnt;
  }
  if (r.hasLux)          add("illuminance",  r.lux, "lx");

  if (cnt == 0) return 0;

  String payload;
  serializeJson(doc, payload);
  bool ok = g_mqtt.publish(g_identity.telemetryTopic(), payload, false);
  logf("Telemetry [%s]: %s (%u metric%s)",
       probe->name(), ok ? "ok" : "fail",
       static_cast<unsigned>(cnt), cnt == 1 ? "" : "s");
  return ok ? cnt : 0;
}

bool publishTelemetry() {
  uint64_t tsMs = g_timeSync.unixEpochMs();
  if (tsMs == 0) {
    logLine("Telemetry: invalid timestamp");
    return false;
  }

  size_t publishedProbes = 0;
  for (size_t i = 0; i < g_probes.probeCount(); ++i) {
    if (!g_probes.isPresent(i)) continue;
    SensorReading r{};
    if (!g_probes.lastReading(i, r)) continue;
    ISensorProbe* probe = g_probes.probeAt(i);
    logSensorReadings("Telemetry readings:", r, probe->name());
    if (publishProbe(probe, r, tsMs) > 0) ++publishedProbes;
  }

  if (publishedProbes == 0) {
    logLine("Telemetry: no probe data available");
    return false;
  }

  logf("Telemetry cycle: %u probe message%s published",
       static_cast<unsigned>(publishedProbes),
       publishedProbes == 1 ? "" : "s");
  return true;
}

}  // namespace

// ── Public API ─────────────────────────────────────────────────────────────────

void appRegisterProbe(ISensorProbe* probe) {
  g_probes.addProbe(probe);
}

void appBegin(const AppUiHooks& hooks) {
  // --- HOOK: Provjera je li bila aktivna RGB verifikacija prije reboota ---
  // TODO: Ovdje bi trebalo učitati zadnju sessionId iz NVRAM/RTC/flash i ako je bila pending,
  // odmah publishRgbVerificationResult(..., "timeout", "confirm_timeout", ...)
  // Za sada nije implementirano jer zahtijeva dodatnu persistentnu pohranu.

  g_hooks = hooks;

  auto cfg = M5.config();
  M5.begin(cfg);
  if (AppConfig::kReleaseInternalI2c) {
    M5.In_I2C.release();  // our external bus uses the internal-bus pins
  }

  Serial.begin(115200);
  // Give USB CDC a brief window to attach so boot logs are visible in monitor.
  uint32_t serialWaitStart = millis();
  while (!Serial && (millis() - serialWaitStart) < 1500) {
    delay(10);
  }
  delay(120);
  Serial.println("[app_core] serial ready");
  randomSeed(esp_random());  // MQTT reconnect jitter uses random()

  // NVS opens this early because the accessory-port choice decides which
  // pins the LED manager and the heater relay may drive.
  bool nvsOpen = g_configStore.begin();
  g_accessoryPortUse = AppConfig::kHasAccessoryPort
                         ? g_configStore.loadAccessoryPortUse()
                         : AccessoryPortUse::None;
  bool   rgbUnitEnabled = !AppConfig::kHasAccessoryPort ||
                          g_accessoryPortUse == AccessoryPortUse::Rgb;
  int8_t heaterPin      = (!AppConfig::kHasAccessoryPort ||
                           g_accessoryPortUse == AccessoryPortUse::Relay)
                            ? AppConfig::kHeaterRelayPin : static_cast<int8_t>(-1);

  // Init LED manager immediately so strip data pin is driven LOW before WiFi.
  // Prevents WS2812B first-LED green artifact from floating GPIO during boot.
  g_ledMgr.begin(rgbUnitEnabled);
  if (nvsOpen) g_ledMgr.setRgbUnitConfig(g_configStore.loadRgbUnitConfig());
  // Heater relay OFF before anything slow (WiFi portal can block for minutes);
  // the saved thermostat config is applied once the runtime config is loaded.
  g_heater.begin(heaterPin, AppConfig::kHeaterRelayActiveHigh);

  if (g_hooks.onBootStart) {
    g_hooks.onBootStart();
  }

  uint32_t bootStep = 0;
  bootLog(bootStep, "Device starting");
  bootLog(bootStep, String("Firmware ") + AppConfig::kFwBuild + " (" + AppConfig::kFwTarget + ")");
  otaBootCheck();
  bootLog(bootStep, "Initializing identity and MQTT topics");
  g_identity.init();
  bootLog(bootStep, "Identity and MQTT topics initialized");
  logf("Device MAC: %s (slug: %s)", g_identity.macDisplay().c_str(), g_identity.macSlug().c_str());
  logf("MQTT clientId: %s", g_identity.mqttClientId().c_str());

  bootLog(bootStep, "Opening NVS namespace");
  if (!nvsOpen) {
    logLine("NVS: failed to open preferences namespace");
  } else {
    bootLog(bootStep, "NVS namespace opened");
  }

  bootLog(bootStep, "Loading runtime config from NVS");
  g_configStore.loadDefaults();

  // Device API key from NVS; setup portal (Wi-Fi + pairing code) if needed.
  {
    DeviceSetup::Deps d;
    d.identity = &g_identity;
    d.config   = &g_configStore;
    d.wifi     = &g_wifi;
    d.mqtt     = &g_mqtt;
    d.time     = &g_timeSync;
    d.led      = &g_ledMgr;
    d.log      = [](const String& line) { logLine(line); };
    d.otaBusy  = []() { return g_ota.busy(); };
    d.onStateChange = [](DeviceSetupState s, const String& detail) {
      if (g_hooks.onSetupStateChange) g_hooks.onSetupStateChange(s, detail);
    };
    d.apName   = provisioningApName();
    g_setup.begin(d);
  }
  g_setup.runBootPortal(g_otaPendingVerify);

  g_runtimeCfg = g_configStore.load();
  g_telemetryIntervalMs = g_runtimeCfg.telemetryIntervalMs;
  // Probes are already registered (appRegisterProbe runs before appBegin).
  applySoilCalibration(g_runtimeCfg.soilDryMv, g_runtimeCfg.soilWetMv, false);
  String persistedTimezone = g_configStore.loadTimezone();
  if (!persistedTimezone.isEmpty()) {
    if (g_timeSync.applyTimezone(persistedTimezone)) {
      logf("Timezone from NVS applied: %s", persistedTimezone.c_str());
    } else {
      logf("Timezone from NVS invalid, falling back to UTC: %s", persistedTimezone.c_str());
    }
  } else {
    logLine("Timezone not configured; clock mode defaults to UTC");
  }
  if (AppConfig::kHasAccessoryPort) {
    logf("Accessory port (G%d): %s", AppConfig::kHeaterRelayPin,
         accessoryPortUseName(g_accessoryPortUse));
  }
  if (g_heater.supported()) {
    g_heater.setConfig(g_configStore.loadHeaterConfig());
    const HeaterConfig& hc = g_heater.config();
    logf("Heater: relay on G%d, mode=%s, on below %.1f C, off above %.1f C",
         AppConfig::kHeaterRelayPin, heaterModeName(hc.mode), hc.onBelowC, hc.offAboveC);
  }
  bootLog(bootStep, "Runtime configuration loaded");

  logf("Config loaded: WiFi SSID='%s', MQTT host='%s:%u'",
       g_runtimeCfg.wifiSsid.c_str(),
       g_runtimeCfg.mqttHost.c_str(),
       g_runtimeCfg.mqttPort);
  logf("Topics: telemetry=%s status=%s cmd=%s cmdAck=%s",
       g_identity.telemetryTopic().c_str(),
       g_identity.statusTopic().c_str(),
       g_identity.cmdTopic().c_str(),
       g_identity.cmdAckTopic().c_str());

  if (g_hooks.onUiSetupScreens) {
    g_hooks.onUiSetupScreens(g_probes);
  }

  bootLog(bootStep, "Detecting + initializing probes");
  g_probes.onPresenceChange(onProbePresenceChange);
  g_probes.setSampleIntervalMs(g_telemetryIntervalMs);
  g_probes.begin();
  for (size_t i = 0; i < g_probes.probeCount(); ++i) {
    auto* p = g_probes.probeAt(i);
    logf("  %s: %s", p->name(), g_probes.isPresent(i) ? "present" : "absent");
  }

  if (g_hooks.onUiPostProbeInit) {
    g_hooks.onUiPostProbeInit();
  }

  bootLog(bootStep, "Starting WiFi connection phase");
  logLine("--- WIFI CONNECT PHASE ---");
  bool wifiOk = false;
  if (g_runtimeCfg.wifiSsid.isEmpty()) {
    logLine("WiFi: no SSID configured, skipping connect");
  } else {
    logLine(String("WiFi: connecting to SSID='") + g_runtimeCfg.wifiSsid + "'");
    wifiOk = g_wifi.connect(g_runtimeCfg.wifiSsid, g_runtimeCfg.wifiPassword, AppConfig::kWifiConnectTimeoutMs);
    if (wifiOk) logLine(String("WiFi: SUCCESS! IP=") + WiFi.localIP().toString());
    else logf("WiFi: FAILED, final status=%d [%s]", WiFi.status(), WifiManager::statusToText(WiFi.status()));

    // Saved network unreachable (device moved, router changed) — headless boards
    // have no other way back into provisioning, so offer the portal for a while.
    if (!wifiOk && AppConfig::kEnableWifiProvisioning && g_hooks.wifiFallbackPortal) {
      String apName = provisioningApName();
      logf("WiFi: opening fallback provisioning AP '%s' for %lus",
           apName.c_str(), static_cast<unsigned long>(AppConfig::kProvisioningFallbackPortalSec));
      String newSsid;
      String newPassword;
      if (g_setup.openPortal(AppConfig::kProvisioningFallbackPortalSec,
                             "The saved Wi-Fi network is not reachable.", &newSsid, &newPassword)) {
        g_runtimeCfg.wifiSsid     = newSsid;
        g_runtimeCfg.wifiPassword = newPassword;
      } else {
        logLine("WiFi: fallback portal closed without new credentials; retrying saved network");
      }
      wifiOk = g_wifi.connect(g_runtimeCfg.wifiSsid, g_runtimeCfg.wifiPassword, AppConfig::kWifiConnectTimeoutMs);
      if (wifiOk) logLine(String("WiFi: SUCCESS! IP=") + WiFi.localIP().toString());
    }
  }
  logf("WiFi connection result: %s", wifiOk ? "SUCCESS" : "FAILED");
  bootLog(bootStep, String("WiFi phase completed: ") + (wifiOk ? "SUCCESS" : "FAILED"));

  // Start SNTP unconditionally: it syncs in the background as soon as the
  // network comes up, so a device booted while the router was down still
  // gets a valid clock later. Only wait for it when WiFi is already up.
  g_timeSync.begin();
  if (wifiOk) {
    bootLog(bootStep, "Starting NTP sync phase");
    logLine("--- NTP SYNC PHASE ---");
    bool ntpOk = g_timeSync.sync(AppConfig::kNtpSyncTimeoutMs);
    if (ntpOk) logf("NTP: SUCCESS! ts=%llu", g_timeSync.unixEpochMs());
    else logf("NTP: TIMEOUT, ts=%llu", g_timeSync.unixEpochMs());
    bootLog(bootStep, String("NTP sync phase completed: ") + (g_timeSync.isSynced() ? "SYNCED" : "NOT_SYNCED"));
  } else {
    bootLog(bootStep, "Skipping NTP sync (WiFi disconnected)");
  }

  bootLog(bootStep, "LED manager initialized");

  bootLog(bootStep, "Configuring MQTT client");
  {
    MqttConfig mc;
    mc.host              = g_runtimeCfg.mqttHost;
    mc.port              = g_runtimeCfg.mqttPort;
    mc.clientId          = g_identity.mqttClientId();
    mc.username          = g_identity.macSlug();
    mc.password          = g_setup.apiKey();
    logf("MQTT auth diag: username='%s' key_len=%u", mc.username.c_str(), static_cast<unsigned>(mc.password.length()));
    mc.statusTopicForLwt = g_identity.statusTopic();
    mc.willPayload       = String("{\"state\":\"offline\",\"ts\":0,\"reason\":\"unexpected\",\"deviceType\":\"") + AppConfig::kDeviceType + "\"}";
    mc.keepAliveSec      = AppConfig::kMqttKeepAliveSec;
    mc.bufferSize        = 1024;
    g_mqtt.begin(mc);
  }
  g_mqtt.onMessage(handleMqttCommand);
  g_mqtt.onStatusChange([](const char* e, const char* d) {
    logf("MQTT: %s %s", e, d ? d : "");
    if (strcmp(e, "connect_failed") == 0) g_setup.onMqttConnectFailed(d);
    if (strcmp(e, "connected") == 0) {
      g_setup.onMqttConnected();
      bool subOk = g_mqtt.subscribe(g_identity.cmdTopic(), AppConfig::kMqttQos);
      logf("MQTT: subscribe %s => %s", g_identity.cmdTopic().c_str(), subOk ? "ok" : "fail");
      if (g_ledMgr.rgbUnitEnabled()) restorePersistedLightIfValid();
      publishStatus("online");
      g_lastStatusHeartbeatAt = millis();
    }
  });
  bootLog(bootStep, "MQTT client configured");

  if (wifiOk && g_setup.enrollWanted()) {
    bootLog(bootStep, "Starting device enrollment");
    g_setup.service();
  }

  if (!g_setup.hasApiKey()) {
    bootLog(bootStep, "Skipping MQTT connect (no device key)");
  } else if (wifiOk) {
    bootLog(bootStep, "Starting MQTT connection phase");
    logLine("--- MQTT CONNECT PHASE ---");
    bool mqttOk = g_mqtt.connect();
    bootLog(bootStep, String("MQTT phase completed: ") + (mqttOk ? "SUCCESS" : "FAILED"));
  } else {
    bootLog(bootStep, "Skipping MQTT connect (WiFi disconnected)");
  }

  bootLog(bootStep, "Scheduling periodic tasks");
  g_lastTelemetryAt       = millis();
  g_lastStatusHeartbeatAt = millis();
  bootLog(bootStep, "Periodic tasks scheduled");

  // RGB Verification: wire up result callback
  g_rgbVerification.begin(g_ledMgr,
    [](const String& sessionId, const char* result, const char* reason,
       uint32_t durationMs, uint32_t confirmWindowMs, const char* pattern) {
      if (g_hooks.onRgbVerifyEnd) {
        g_hooks.onRgbVerifyEnd();
      }
      publishRgbVerificationResult(sessionId, result, reason,
                                   durationMs, confirmWindowMs, pattern);
    });
  bootLog(bootStep, "RGB verification manager initialized");

  logLine("========== BOOT COMPLETE ==========");
  logLine("boot sequence completed");
  bootLog(bootStep, "Boot sequence completed");

  // Trigger an initial sample pass so screens have data before the carousel
  // animates in. The registry's first sample tick will fire shortly after.
  g_probes.forceSampleNow();
  for (size_t i = 0; i < g_probes.probeCount(); ++i) {
    SensorReading r{};
    if (g_probes.lastReading(i, r)) {
      logSensorReadings("Boot sensor readings:", r, g_probes.probeAt(i)->name());
    }
  }

  if (g_hooks.onBootComplete) {
    g_hooks.onBootComplete();
  }
}

LedManager& appGetLedManager() {
  return g_ledMgr;
}

ConfigStore& appGetConfigStore() {
  return g_configStore;
}

void appRequestWifiReset(const char* source) {
  if (g_ota.busy()) {
    logf("WiFi reset (%s) ignored: firmware update in progress", source ? source : "?");
    return;
  }
  logf("WiFi reset requested (%s); rebooting into provisioning", source ? source : "?");
  g_configStore.clearWifi();
  delay(100);
  ESP.restart();
}

void appRequestSetupPortal(const char* source) {
  if (g_ota.busy()) {
    logf("Setup portal (%s) ignored: firmware update in progress", source ? source : "?");
    return;
  }
  logf("Setup portal requested (%s); rebooting", source ? source : "?");
  g_setup.requestPortalOnNextBoot();
  if (g_mqtt.isConnected()) publishStatus("offline", "setup");
  delay(100);
  ESP.restart();
}

DeviceSetupState appGetSetupState() {
  return g_setup.state();
}

bool appCaptureSoilCalibrationPoint(bool wet, uint16_t& capturedMv, const char*& error) {
  return captureSoilCalibrationPoint(wet, capturedMv, error);
}

AccessoryPortUse appGetAccessoryPortUse() {
  return g_accessoryPortUse;
}

bool appRgbUnitEnabled() {
  return g_ledMgr.rgbUnitEnabled();
}

void appSetAccessoryPortUse(AccessoryPortUse use, const char* source) {
  if (!AppConfig::kHasAccessoryPort || use == g_accessoryPortUse) return;
  if (g_ota.busy()) {
    logf("Accessory port change (%s) ignored: firmware update in progress", source);
    return;
  }
  logf("Accessory port -> %s (%s); rebooting to apply",
       accessoryPortUseName(use), source);
  g_configStore.saveAccessoryPortUse(use);
  publishStatus("offline", "reconfigure");
  delay(200);  // brief window for MQTT to flush
  ESP.restart();
}

void appOnRgbVerifyConfirm() {
  g_rgbVerification.onConfirm();
}

void appOnRgbVerifyReject() {
  g_rgbVerification.onReject();
}

void appUpdate() {
  M5.update();

  if (g_hooks.onLoop) {
    g_hooks.onLoop();
  }


  // WiFi reconnect is non-blocking so the UI and LEDs stay responsive while
  // offline: start an attempt, then just poll for the result.
  if (g_wifi.isConnected()) {
    if (g_wifiReconnectPending) {
      g_wifiReconnectPending = false;
      logLine(String("WiFi: reconnected! IP=") + WiFi.localIP().toString());
    }
  } else if (!g_runtimeCfg.wifiSsid.isEmpty() &&
             (millis() - g_lastWifiReconnectAt) >= AppConfig::kWifiReconnectIntervalMs) {
    if (g_wifiReconnectPending) {
      logf("WiFi: reconnect not yet successful, status=%d [%s]",
           WiFi.status(), WifiManager::statusToText(WiFi.status()));
    }
    logLine("--- LOOP: WiFi disconnected, starting reconnect attempt ---");
    g_wifi.startConnect(g_runtimeCfg.wifiSsid, g_runtimeCfg.wifiPassword);
    g_wifiReconnectPending = true;
    g_lastWifiReconnectAt  = millis();
  }

  // SNTP runs in the background (started in appBegin even when WiFi was down
  // at boot); just report when the clock first becomes valid.
  if (!g_ntpSyncLogged && g_timeSync.isSynced()) {
    g_ntpSyncLogged = true;
    logf("NTP: clock synced, ts=%llu", g_timeSync.unixEpochMs());
  }

  g_setup.service();
  if (g_setup.hasApiKey()) g_mqtt.loop();  // no key: wait for pairing

  g_probes.service();

  if (g_mqtt.isConnected() &&
      (millis() - g_lastStatusHeartbeatAt) >= AppConfig::kStatusHeartbeatMs) {
    publishStatus("online");
    g_lastStatusHeartbeatAt = millis();
  }

  if (g_mqtt.isConnected() &&
      (millis() - g_lastTelemetryAt) >= g_telemetryIntervalMs) {
    logLine("--- LOOP: Publishing telemetry ---");
    publishTelemetry();
    g_lastTelemetryAt = millis();
  }

  serviceHeater();
  serviceOta();
  serviceOtaBoot();

  g_ledMgr.service(g_mqtt.isConnected());
  if (g_ledMgr.consumeWatchdogTrip()) {
    logLine("RGB offline watchdog: no cloud connection, RGB unit switched off");
  }
  g_rgbVerification.service(millis());

  delay(10);
}
