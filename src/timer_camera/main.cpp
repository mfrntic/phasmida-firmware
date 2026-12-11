#include <Arduino.h>
#include <WiFi.h>
#include <camera_config.h>
#include <DeviceIdentity.h>
#include <net/WifiManager.h>
#include <net/MqttClient.h>
#include <net/OtaService.h>
#include <net/TimeSync.h>
#include <CameraConfigStore.h>
#include <CameraManager.h>
#include <WsCameraClient.h>
#include <ArduinoJson.h>

// ─── Firmware state machine ───────────────────────────────────────────────────
// Mirrors recommended states from spec-firmware-v1-3-camera-streaming.md
enum class FwState : uint8_t {
  BOOT,
  LOAD_CONFIG,
  WIFI_PROVISIONING,
  WIFI_CONNECTING,
  MQTT_CONNECTING,      // New: connect to MQTT after WiFi
  CAMERA_INIT,
  WS_CONNECTING,
  STREAMING,
  STREAM_PAUSED,
  AUTH_FAILED,         // 4401 received — wait for credential update
  CAMERA_INIT_FAILED,
};

static DeviceIdentity    g_identity;
static CameraConfigStore g_configStore;
static CameraConfig      g_config;
static WifiManager       g_wifi;
static CameraManager     g_camera;
static WsCameraClient    g_wsClient;
static MqttClient        g_mqtt;
static TimeSync          g_timeSync;
static bool              g_timeSyncStarted = false;
static OtaService        g_ota;
static bool              g_streamWasEnabledBeforeOta = false;
static FwState           g_state = FwState::BOOT;
static bool              g_streamEnabled = true;
static uint8_t           g_consecutiveDnsFailures = 0;
static bool              g_forceWifiReconnectPending = false;
static uint8_t           g_lastRequestedFrameSize = CamConfig::kDefaultFrameSize;
static uint8_t           g_lastAppliedFrameSize = CamConfig::kDefaultFrameSize;
static uint8_t           g_lastAppliedJpegQuality = CamConfig::kDefaultJpegQuality;
static String            g_lastQualityCmdId;

constexpr uint8_t kDnsFailureWifiReconnectThreshold = 3;

// ─── Command deduplication ────────────────────────────────────────────────────
constexpr size_t kCmdIdCacheSize = 8;
static String g_recentCmdIds[kCmdIdCacheSize];
static size_t g_cmdIdCacheHead = 0;

static bool _isCmdIdSeen(const String& id) {
  for (size_t i = 0; i < kCmdIdCacheSize; ++i) {
    if (g_recentCmdIds[i] == id) return true;
  }
  return false;
}

static void _markCmdIdSeen(const String& id) {
  g_recentCmdIds[g_cmdIdCacheHead] = id;
  g_cmdIdCacheHead = (g_cmdIdCacheHead + 1) % kCmdIdCacheSize;
}

// ─── Helper ──────────────────────────────────────────────────────────────────

// Unix epoch ms once SNTP has synced, millis() before that.
static uint64_t nowTs() {
  return g_timeSync.isSynced() ? g_timeSync.unixEpochMs() : static_cast<uint64_t>(millis());
}

static bool publishCommandAck(const String& cmdId, const char* status,
                               const char* errorCode = nullptr,
                               const char* resultJson = nullptr,
                               const char* errorMessage = nullptr) {
  if (!g_mqtt.isConnected()) return false;

  JsonDocument ack;
  ack["cmdId"] = cmdId;
  ack["status"] = status;
  ack["ts"] = nowTs();
  ack["deviceType"] = CamConfig::kDeviceType;

  if (errorCode != nullptr) {
    ack["error"]["code"] = errorCode;
    if (errorMessage != nullptr) ack["error"]["message"] = errorMessage;
  }

  if (resultJson != nullptr) {
    JsonDocument result;
    deserializeJson(result, resultJson);
    ack["result"] = result;
  }

  String payload;
  serializeJson(ack, payload);
  bool ok = g_mqtt.publish(g_identity.cmdAckTopic(), payload, false);
  Serial.printf("[MQTT] CMD ACK: %s (cmdId=%s)\n", ok ? "ok" : "fail", cmdId.c_str());
  return ok;
}

static bool publishCameraQualityEvent(const String& cmdId,
                                      uint8_t requestedFrameSize,
                                      uint8_t appliedFrameSize,
                                      uint8_t jpegQuality) {
  if (!g_mqtt.isConnected()) return false;

  const bool isFallback = requestedFrameSize != appliedFrameSize;

  JsonDocument event;
  event["apiVersion"] = 1;
  event["msgId"] = String(millis()) + "-" + String(static_cast<uint32_t>(esp_random()), HEX);
  event["macaddress"] = g_identity.macDisplay();
  event["deviceType"] = CamConfig::kDeviceType;
  event["ts"] = millis();
  event["type"] = isFallback ? "camera-quality-fallback" : "camera-quality-applied";
  event["severity"] = isFallback ? "warning" : "info";
  event["message"] = isFallback
      ? "Requested camera profile was downgraded to a stable fallback"
      : "Requested camera profile applied";

  JsonObject details = event["details"].to<JsonObject>();
  details["cmdId"] = cmdId;
  details["requested"] = requestedFrameSize;
  details["applied"] = appliedFrameSize;
  details["jpegQuality"] = jpegQuality;

  String payload;
  serializeJson(event, payload);
  bool ok = g_mqtt.publish(g_identity.eventsTopic(), payload, false);
  Serial.printf("[MQTT] Camera quality event: %s (cmdId=%s)\n", ok ? "ok" : "fail", cmdId.c_str());
  return ok;
}

static bool publishEvent(const char* type, const char* severity, const char* message,
                         const String& detailsJson) {
  if (!g_mqtt.isConnected()) return false;

  JsonDocument event;
  event["apiVersion"] = 1;
  event["msgId"] = String(millis()) + "-" + String(static_cast<uint32_t>(esp_random()), HEX);
  event["macaddress"] = g_identity.macDisplay();
  event["deviceType"] = CamConfig::kDeviceType;
  event["ts"] = nowTs();
  event["type"] = type;
  event["severity"] = severity;
  event["message"] = message;
  if (!detailsJson.isEmpty()) {
    JsonDocument details;
    deserializeJson(details, detailsJson);
    event["details"] = details;
  }

  String payload;
  serializeJson(event, payload);
  bool ok = g_mqtt.publish(g_identity.eventsTopic(), payload, false);
  Serial.printf("[MQTT] Event %s: %s\n", type, ok ? "ok" : "fail");
  return ok;
}

// Retained status (protocol §6). Online carries the firmware identity, which
// the backend needs to pick update images.
static bool publishStatus(const char* state, const char* reason = nullptr) {
  if (!g_mqtt.isConnected()) return false;

  JsonDocument doc;
  doc["deviceType"] = CamConfig::kDeviceType;
  doc["state"] = state;
  doc["ts"] = nowTs();
  if (strcmp(state, "online") == 0) {
    doc["fwVersion"] = CamConfig::kFwVersion;
    doc["fwTarget"] = CamConfig::kFwTarget;
    doc["fwBuild"] = CamConfig::kFwBuild;
    doc["ip"] = WiFi.localIP().toString();
    doc["streamEnabled"] = g_streamEnabled;
  } else if (reason != nullptr) {
    doc["reason"] = reason;
  }

  String payload;
  serializeJson(doc, payload);
  bool ok = g_mqtt.publish(g_identity.statusTopic(), payload, true);
  Serial.printf("[MQTT] Status %s: %s\n", state, ok ? "ok" : "fail");
  return ok;
}

static void handleMqttCommand(const String& topicStr, const String& payloadStr) {
  if (topicStr != g_identity.cmdTopic()) {
    Serial.printf("[MQTT] Ignoring msg on topic: %s\n", topicStr.c_str());
    return;
  }

  JsonDocument cmd;
  DeserializationError err = deserializeJson(cmd, payloadStr);
  if (err) {
    Serial.printf("[MQTT] CMD parse error: %s\n", err.c_str());
    return;
  }

  String cmdId = cmd["cmdId"] | "";
  String type  = cmd["type"]  | "";

  if (cmdId.isEmpty() || type.isEmpty()) {
    Serial.println("[MQTT] CMD invalid: missing cmdId or type");
    return;
  }

  // Dedup: if we've already seen this cmdId, re-ACK and skip
  if (_isCmdIdSeen(cmdId)) {
    Serial.printf("[MQTT] CMD dedup: %s (already processed)\n", cmdId.c_str());
    // You could re-publish the ACK here if needed
    return;
  }

  // Expiry (protocol §8): issuedAt + ttlMs, both or neither. Enforced once the
  // clock is synced; before that only the pairing is checked.
  uint64_t issuedAt = cmd["issuedAt"] | 0ULL;
  uint32_t ttlMs    = cmd["ttlMs"]    | 0U;
  bool hasIssued = !cmd["issuedAt"].isNull();
  bool hasTtl    = !cmd["ttlMs"].isNull();
  if (hasIssued != hasTtl || (hasIssued && (issuedAt == 0 || ttlMs == 0))) {
    publishCommandAck(cmdId, "rejected", "invalid_timing", nullptr,
                      "Send both issuedAt and ttlMs (non-zero) or neither");
    _markCmdIdSeen(cmdId);
    return;
  }
  if (hasIssued && g_timeSync.isSynced() && g_timeSync.unixEpochMs() > issuedAt + ttlMs) {
    publishCommandAck(cmdId, "expired");
    _markCmdIdSeen(cmdId);
    return;
  }

  if (type == "firmware-update") {
    _markCmdIdSeen(cmdId);
    g_ota.handleCommand(cmdId, cmd["params"]);
    return;
  }

  if (type == "stream-start" && g_ota.busy()) {
    publishCommandAck(cmdId, "rejected", "ota_in_progress", nullptr,
                      "A firmware update is in progress");
    _markCmdIdSeen(cmdId);
    return;
  }

  if (type == "set-camera-quality") {
    // Parse params
    int jpegQuality = cmd["params"]["jpegQuality"] | -1;
    int frameSize   = cmd["params"]["frameSize"]   | -1;
    int frameDelay  = cmd["params"]["frameDelay"]  | static_cast<int>(g_configStore.getFrameDelay());
    int sharpness   = cmd["params"]["sharpness"]   | static_cast<int>(g_configStore.getSharpness());
    int denoise     = cmd["params"]["denoise"]     | static_cast<int>(g_configStore.getDenoise());
    int lenc        = cmd["params"]["lenc"]        | static_cast<int>(g_configStore.getLenc() ? 1 : 0);
    int rawGma      = cmd["params"]["rawGma"]      | static_cast<int>(g_configStore.getRawGma() ? 1 : 0);
    int aec2        = cmd["params"]["aec2"]        | static_cast<int>(g_configStore.getAec2() ? 1 : 0);
    int wpc         = cmd["params"]["wpc"]         | static_cast<int>(g_configStore.getWpc() ? 1 : 0);
    int bpc         = cmd["params"]["bpc"]         | static_cast<int>(g_configStore.getBpc() ? 1 : 0);
    int gainCeiling = cmd["params"]["gainCeiling"] | static_cast<int>(g_configStore.getGainCeiling());

    // Validate jpegQuality [0..63]
    if (jpegQuality < 0 || jpegQuality > 63) {
      publishCommandAck(cmdId, "rejected", "invalid_jpeg_quality");
      _markCmdIdSeen(cmdId);
      return;
    }

    // Validate frameSize against esp_camera framesize_t values.
    const uint8_t validFrameSizes[] = {
      static_cast<uint8_t>(FRAMESIZE_QVGA),
      static_cast<uint8_t>(FRAMESIZE_VGA),
      static_cast<uint8_t>(FRAMESIZE_SVGA),
      static_cast<uint8_t>(FRAMESIZE_XGA),
      static_cast<uint8_t>(FRAMESIZE_SXGA),
      static_cast<uint8_t>(FRAMESIZE_UXGA)
    };
    bool validSize = false;
    for (uint8_t sz : validFrameSizes) {
      if (frameSize == sz) {
        validSize = true;
        break;
      }
    }
    if (!validSize) {
      publishCommandAck(cmdId, "rejected", "invalid_frame_size");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (frameDelay < 0 || frameDelay > 2000) {
      publishCommandAck(cmdId, "rejected", "invalid_frame_delay");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (sharpness < -2 || sharpness > 2) {
      publishCommandAck(cmdId, "rejected", "invalid_sharpness");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (denoise < 0 || denoise > 8) {
      publishCommandAck(cmdId, "rejected", "invalid_denoise");
      _markCmdIdSeen(cmdId);
      return;
    }

    if ((lenc != 0 && lenc != 1) ||
        (rawGma != 0 && rawGma != 1) ||
        (aec2 != 0 && aec2 != 1) ||
        (wpc != 0 && wpc != 1) ||
        (bpc != 0 && bpc != 1)) {
      publishCommandAck(cmdId, "rejected", "invalid_boolean_tuning_flag");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (gainCeiling < 0 || gainCeiling > 6) {
      publishCommandAck(cmdId, "rejected", "invalid_gain_ceiling");
      _markCmdIdSeen(cmdId);
      return;
    }

    // Save to NVS
    g_configStore.setJpegQuality(static_cast<uint8_t>(jpegQuality));
    g_configStore.setFrameSize(static_cast<uint8_t>(frameSize));
    g_configStore.setFrameDelay(static_cast<uint16_t>(frameDelay));
    g_configStore.setSharpness(static_cast<int8_t>(sharpness));
    g_configStore.setDenoise(static_cast<uint8_t>(denoise));
    g_configStore.setLenc(lenc != 0);
    g_configStore.setRawGma(rawGma != 0);
    g_configStore.setAec2(aec2 != 0);
    g_configStore.setWpc(wpc != 0);
    g_configStore.setBpc(bpc != 0);
    g_configStore.setGainCeiling(static_cast<uint8_t>(gainCeiling));

    // Build result: command is accepted and queued for camera reinit.
    char resultJson[192];
    snprintf(resultJson, sizeof(resultJson),
         "{\"requested\":{\"jpegQuality\":%d,\"frameSize\":%d},\"status\":\"accepted_for_reinit\",\"appliedAt\":%lu}",
         jpegQuality,
         frameSize,
         millis());

    g_lastRequestedFrameSize = static_cast<uint8_t>(frameSize);
    g_lastQualityCmdId = cmdId;

    // ACK success
    publishCommandAck(cmdId, "ok", nullptr, resultJson);

    // Trigger camera reinit only while streaming is enabled.
    Serial.printf("[CAM] Quality/tuning change requested: quality=%d frameSize=%d frameDelay=%d sharpness=%d denoise=%d lenc=%d rawGma=%d aec2=%d wpc=%d bpc=%d gainCeiling=%d\n",
            jpegQuality,
            frameSize,
      frameDelay,
            sharpness,
            denoise,
            lenc,
            rawGma,
            aec2,
            wpc,
            bpc,
            gainCeiling);
    if (g_streamEnabled) {
      Serial.println("[CAM] Disconnecting WebSocket to reinitialize camera...");
      g_wsClient.disconnect();  // Close the WebSocket connection
      g_state = FwState::CAMERA_INIT;  // Trigger camera reinitialization
    } else {
      Serial.println("[CAM] Stream is paused — quality update will apply on next stream-start");
    }
    _markCmdIdSeen(cmdId);
    return;
  }

  if (type == "set-camera-orientation") {
    int rotation = cmd["params"]["rotation"] | -1;

    if (rotation != 0 && rotation != 180) {
      publishCommandAck(cmdId, "rejected", "invalid_rotation");
      _markCmdIdSeen(cmdId);
      return;
    }

    bool vflip = rotation == 180;
    bool hmirror = rotation == 180;
    g_configStore.setVFlip(vflip);
    g_configStore.setHMirror(hmirror);

    char resultJson[96];
    snprintf(resultJson, sizeof(resultJson),
             "{\"rotation\":%d,\"vflip\":%d,\"hmirror\":%d,\"appliedAt\":%lu}",
             rotation,
             vflip ? 1 : 0,
             hmirror ? 1 : 0,
             millis());
    publishCommandAck(cmdId, "ok", nullptr, resultJson);

    Serial.printf("[CAM] Orientation change requested: rotation=%d deg (vflip=%d hmirror=%d)\n",
                  rotation,
                  vflip ? 1 : 0,
                  hmirror ? 1 : 0);
    if (g_streamEnabled) {
      Serial.println("[CAM] Disconnecting WebSocket to reinitialize camera...");
      g_wsClient.disconnect();
      g_state = FwState::CAMERA_INIT;
    } else {
      Serial.println("[CAM] Stream is paused - orientation update will apply on next stream-start");
    }
    _markCmdIdSeen(cmdId);
    return;
  }

  if (type == "stream-stop") {
    if (g_state == FwState::AUTH_FAILED) {
      publishCommandAck(cmdId, "rejected", "auth_failed");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (g_streamEnabled) {
      g_streamEnabled = false;
      g_wsClient.disconnect();
      g_state = FwState::STREAM_PAUSED;
    }

    char resultJson[96];
    snprintf(resultJson, sizeof(resultJson),
             "{\"streamEnabled\":false,\"appliedAt\":%lu}",
             millis());
    publishCommandAck(cmdId, "ok", nullptr, resultJson);
    _markCmdIdSeen(cmdId);
    return;
  }

  if (type == "stream-start") {
    if (g_state == FwState::AUTH_FAILED) {
      publishCommandAck(cmdId, "rejected", "auth_failed");
      _markCmdIdSeen(cmdId);
      return;
    }

    if (!g_streamEnabled) {
      g_streamEnabled = true;
      if (g_wifi.isConnected()) {
        g_state = FwState::CAMERA_INIT;
      } else {
        g_state = FwState::WIFI_CONNECTING;
      }
    }

    char resultJson[95];
    snprintf(resultJson, sizeof(resultJson),
             "{\"streamEnabled\":true,\"appliedAt\":%lu}",
             millis());
    publishCommandAck(cmdId, "ok", nullptr, resultJson);
    _markCmdIdSeen(cmdId);
    return;
  }

  // Unknown command type
  publishCommandAck(cmdId, "rejected", "unsupported_command");
  _markCmdIdSeen(cmdId);
}

static void parseWsUrl(const String& url,
                       String& host, uint16_t& port, bool& useTls) {
  useTls = url.startsWith("wss://");
  port   = useTls ? 443 : 80;
  host   = url;
  host.replace("wss://", "");
  host.replace("ws://",  "");
  int slash = host.indexOf('/');
  if (slash >= 0) host = host.substring(0, slash);
}

// ─────────────────────────────────────────────────────────────────────────────

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.printf("\n[BOOT] Phasmida Camera Firmware %s (%s)\n", CamConfig::kFwBuild, CamConfig::kFwTarget);

  OtaServiceHooks h;
  h.mqttConnected = []() { return g_mqtt.isConnected(); };
  h.clockSynced   = []() { return g_timeSync.isSynced(); };
  h.publishEvent  = [](const char* type, const char* severity, const char* message,
                       const String& details) {
    return publishEvent(type, severity, message, details);
  };
  h.publishAck = [](const String& cmdId, const char* status, const char* code,
                    const char* message, const String& result) {
    publishCommandAck(cmdId, status, code, result.isEmpty() ? nullptr : result.c_str(), message);
  };
  // The stream and the TLS download should not compete for memory/bandwidth.
  h.onDownloadStart = []() {
    g_streamWasEnabledBeforeOta = g_streamEnabled;
    if (g_streamEnabled) {
      Serial.println("[OTA] Pausing stream for the download");
      g_streamEnabled = false;
      g_wsClient.disconnect();
      g_state = FwState::STREAM_PAUSED;
    }
  };
  h.onDownloadFailed = []() {
    if (g_streamWasEnabledBeforeOta && !g_streamEnabled) {
      Serial.println("[OTA] Update failed, resuming stream");
      g_streamEnabled = true;
      g_state = g_wifi.isConnected() ? FwState::CAMERA_INIT : FwState::WIFI_CONNECTING;
    }
    g_streamWasEnabledBeforeOta = false;
  };
  h.enterSafeState = [](const char* /*reason*/) { g_wsClient.disconnect(); };
  h.beforeReboot = []() {
    publishStatus("offline", "firmware-update");
    uint32_t flushUntil = millis() + 300;  // let MQTT push the last messages
    while ((int32_t)(millis() - flushUntil) < 0) {
      g_mqtt.loop();
      delay(10);
    }
  };
  h.log = [](const String& line) { Serial.println(line); };
  g_ota.begin(h, CamConfig::kFwVersion, CamConfig::kFwTarget);
  g_state = FwState::LOAD_CONFIG;
}

void loop() {
  // Progress, reboot into a new image, boot confirmation / rollback.
  g_ota.service();

  switch (g_state) {

    // ── LOAD_CONFIG ──────────────────────────────────────────────────────────
    case FwState::LOAD_CONFIG: {
      if (!g_configStore.begin()) {
        Serial.println("[CONFIG] NVS open failed — using defaults");
      }
      g_config = g_configStore.load();
      if (!g_configStore.hasWifiCredentials()) {
        Serial.println("[CONFIG] No WiFi credentials — entering provisioning");
        g_state = FwState::WIFI_PROVISIONING;
      } else {
        g_state = FwState::WIFI_CONNECTING;
      }
      break;
    }

    // ── WIFI_PROVISIONING ────────────────────────────────────────────────────
    case FwState::WIFI_PROVISIONING: {
      String ssid, pass;
      bool ok = g_wifi.startProvisioning(
          String(CamConfig::kProvisioningApPrefix),
          String(CamConfig::kProvisioningApPassword),
          ssid, pass);
      if (ok && !ssid.isEmpty()) {
        g_configStore.setWifi(ssid, pass);
        g_config = g_configStore.load();
        Serial.printf("[WIFI] Provisioned SSID: %s\n", ssid.c_str());
        g_state = FwState::WIFI_CONNECTING;
      } else {
        Serial.println("[WIFI] Provisioning failed — retrying in 5 s");
        delay(5000);
      }
      break;
    }

    // ── WIFI_CONNECTING ──────────────────────────────────────────────────────
    case FwState::WIFI_CONNECTING: {
      Serial.printf("[WIFI] Connecting to '%s'...\n", g_config.wifiSsid.c_str());
      bool forceReconnect = g_forceWifiReconnectPending;
      g_forceWifiReconnectPending = false;
      if (g_wifi.connect(g_config.wifiSsid, g_config.wifiPassword,
                         CamConfig::kWifiConnectTimeoutMs,
                         forceReconnect)) {
        g_identity.init();
        g_consecutiveDnsFailures = 0;
        if (!g_timeSyncStarted) {
          g_timeSync.begin();  // SNTP in the background: command TTL, TLS validity
          g_timeSyncStarted = true;
        }
        Serial.printf("[WIFI] Connected. MAC: %s  Slug: %s\n",
                      g_identity.macDisplay().c_str(),
                      g_identity.macSlug().c_str());
        g_state = FwState::MQTT_CONNECTING;
      } else {
        Serial.println("[WIFI] Connect failed — retrying in 5 s");
        delay(5000);
      }
      break;
    }

    // ── MQTT_CONNECTING ──────────────────────────────────────────────────────
    case FwState::MQTT_CONNECTING: {
      Serial.println("[MQTT] Configuring MQTT client...");
      MqttConfig mc;
      mc.host              = g_config.mqttHost.c_str();
      mc.port              = g_config.mqttPort;
      mc.clientId          = g_identity.mqttClientId();
      mc.username          = g_identity.macSlug();
      mc.password          = CamConfig::kDeviceApiKey;
      mc.statusTopicForLwt = g_identity.statusTopic();
      mc.willPayload       = String("{\"state\":\"offline\",\"reason\":\"unexpected\",\"deviceType\":\"") + CamConfig::kDeviceType + "\"}";
      mc.keepAliveSec      = CamConfig::kMqttKeepAliveSec;
      mc.bufferSize        = 1024;  // firmware-update commands are ~600 B
      Serial.printf("[MQTT] broker=%s:%d  clientId=%s  username=%s\n",
                    mc.host.c_str(), mc.port,
                    mc.clientId.c_str(), mc.username.c_str());
      g_mqtt.begin(mc);
      g_mqtt.onMessage(handleMqttCommand);
      g_mqtt.onStatusChange([](const char* event, const char* detail) {
        Serial.printf("[MQTT] Status: %s %s\n", event, detail ? detail : "");
        if (strcmp(event, "dns_failed") == 0) {
          g_consecutiveDnsFailures++;
          Serial.printf("[MQTT][DNS] consecutive_failures=%u threshold=%u\n",
                        g_consecutiveDnsFailures,
                        kDnsFailureWifiReconnectThreshold);
          if (g_consecutiveDnsFailures >= kDnsFailureWifiReconnectThreshold &&
              !g_forceWifiReconnectPending) {
            g_forceWifiReconnectPending = true;
            Serial.println("[WIFI] DNS failures crossed threshold — scheduling forced WiFi reconnect");
          }
        } else if (strcmp(event, "connected") == 0) {
          g_consecutiveDnsFailures = 0;
          bool subOk = g_mqtt.subscribe(g_identity.cmdTopic(), CamConfig::kMqttQos);
          Serial.printf("[MQTT] Subscribe %s: %s\n", g_identity.cmdTopic().c_str(), subOk ? "ok" : "fail");
          publishStatus("online");
        } else if (strcmp(event, "tcp_failed") == 0 || strcmp(event, "connect_failed") == 0) {
          g_consecutiveDnsFailures = 0;
        }
      });

      // MQTT je neblokirajući — kamera uvijek nastavlja prema streamu.
      // g_mqtt.loop() u STREAMING stanju nastavlja pokušaje u pozadini.
      Serial.println("[MQTT] Connecting (non-blocking)...");
      g_mqtt.connect();  // inicijalni pokušaj; reconnect automatski kroz loop()
      g_state = g_streamEnabled ? FwState::CAMERA_INIT : FwState::STREAM_PAUSED;
      break;
    }

    // ── CAMERA_INIT ──────────────────────────────────────────────────────────
    case FwState::CAMERA_INIT: {
      // Load camera quality, orientation, and tuning settings from NVS
      uint8_t jpegQuality = g_configStore.getJpegQuality();
      uint8_t frameSize = g_configStore.getFrameSize();
      int8_t sharpness = g_configStore.getSharpness();
      uint8_t denoise = g_configStore.getDenoise();
      bool lenc = g_configStore.getLenc();
      bool rawGma = g_configStore.getRawGma();
      bool aec2 = g_configStore.getAec2();
      bool wpc = g_configStore.getWpc();
      bool bpc = g_configStore.getBpc();
      uint8_t gainCeiling = g_configStore.getGainCeiling();
      bool vflip = g_configStore.getVFlip();
      bool hmirror = g_configStore.getHMirror();
      bool nonDefaultTuning =
          (sharpness != CamConfig::kDefaultSharpness) ||
          (denoise != CamConfig::kDefaultDenoise) ||
          (lenc != (CamConfig::kDefaultLenc != 0)) ||
          (rawGma != (CamConfig::kDefaultRawGma != 0)) ||
          (aec2 != (CamConfig::kDefaultAec2 != 0)) ||
          (wpc != (CamConfig::kDefaultWpc != 0)) ||
          (bpc != (CamConfig::kDefaultBpc != 0)) ||
          (gainCeiling != CamConfig::kDefaultGainCeiling);
      bool nonDefaultOrientation =
          (vflip != (CamConfig::kDefaultVFlip != 0)) ||
          (hmirror != (CamConfig::kDefaultHMirror != 0));
        auto initCameraWithWarmup = [&](uint8_t quality,
                        uint8_t size,
                        int8_t requestedSharpness,
                        uint8_t requestedDenoise,
                        bool requestedLenc,
                        bool requestedRawGma,
                        bool requestedAec2,
                        bool requestedWpc,
                        bool requestedBpc,
                        uint8_t requestedGainCeiling,
                        bool requestedVFlip,
                        bool requestedHMirror) {
        g_camera.setJpegQuality(quality);
        g_camera.setFrameSize(size);
        g_camera.setSharpness(requestedSharpness);
        g_camera.setDenoise(requestedDenoise);
        g_camera.setLenc(requestedLenc);
        g_camera.setRawGma(requestedRawGma);
        g_camera.setAec2(requestedAec2);
        g_camera.setWpc(requestedWpc);
        g_camera.setBpc(requestedBpc);
        g_camera.setGainCeiling(requestedGainCeiling);
        g_camera.setVFlip(requestedVFlip);
        g_camera.setHMirror(requestedHMirror);

        if (!g_camera.init()) {
          return false;
        }

        // Warm up the OV3660 sensor: AE/AWB needs several frames to converge.
        // Discard early frames here so captureFrame() is fast once we are
        // in the STREAMING state (avoids 60 s heartbeat timeout on first call).
        Serial.println("[CAM] Sensor warming up (discarding first 10 frames)...");
        int capturedFrames = 0;
        for (int i = 0; i < 10; i++) {
          size_t dummy = 0;
          const uint8_t* frame = g_camera.captureFrame(dummy);
          if (frame != nullptr && dummy > 0) {
            capturedFrames++;
          }
          g_camera.releaseFrame();
        }

        if (capturedFrames == 0) {
          Serial.printf("[CAM] Warmup failed for quality=%u frameSize=%u (no frames captured)\n",
                        quality,
                        size);
          return false;
        }

        Serial.printf("[CAM] Sensor ready (%d/10 warmup frames captured)\n", capturedFrames);
        return true;
      };

      auto applyWorkingProfile = [&](uint8_t quality, uint8_t size) {
        g_configStore.setJpegQuality(quality);
        g_configStore.setFrameSize(size);
        g_configStore.setSharpness(sharpness);
        g_configStore.setDenoise(denoise);
        g_configStore.setLenc(lenc);
        g_configStore.setRawGma(rawGma);
        g_configStore.setAec2(aec2);
        g_configStore.setWpc(wpc);
        g_configStore.setBpc(bpc);
        g_configStore.setGainCeiling(gainCeiling);
        g_configStore.setVFlip(vflip);
        g_configStore.setHMirror(hmirror);
      };

      const uint8_t fallbackFrameSizes[] = {
        frameSize,
        static_cast<uint8_t>(FRAMESIZE_XGA),
        static_cast<uint8_t>(FRAMESIZE_SVGA),
        static_cast<uint8_t>(FRAMESIZE_VGA),
        static_cast<uint8_t>(FRAMESIZE_QVGA)
      };

      bool initOk = false;
      uint8_t appliedFrameSize = frameSize;
      uint8_t lastAttemptedSize = 0;
      for (uint8_t candidateSize : fallbackFrameSizes) {
        if (candidateSize > frameSize) continue;   // fallback = strictly smaller, never larger
        if (candidateSize == 0) continue;
        if (candidateSize == lastAttemptedSize) continue;  // skip duplicate (e.g. XGA requested → XGA appears twice)
        lastAttemptedSize = candidateSize;
        if (initCameraWithWarmup(jpegQuality,
                                 candidateSize,
                                 sharpness,
                                 denoise,
                                 lenc,
                                 rawGma,
                                 aec2,
                                 wpc,
                                 bpc,
                                 gainCeiling,
                                 vflip,
                                 hmirror)) {
          initOk = true;
          appliedFrameSize = candidateSize;
          break;
        }
        Serial.printf("[CAM] Profile failed quality=%u frameSize=%u, trying smaller profile...\n",
                      jpegQuality,
                      candidateSize);
      }

      if (initOk) {
        if (appliedFrameSize != frameSize) {
          Serial.printf("[CAM] Using fallback frameSize=%u instead of requested=%u\n",
                        appliedFrameSize,
                        frameSize);
          applyWorkingProfile(jpegQuality, appliedFrameSize);
        }
        g_lastAppliedFrameSize = appliedFrameSize;
        g_lastAppliedJpegQuality = jpegQuality;
        g_state = FwState::WS_CONNECTING;
      } else if (jpegQuality != CamConfig::kSafeJpegQuality ||
                 frameSize != CamConfig::kSafeFrameSize ||
                 nonDefaultTuning ||
                 nonDefaultOrientation) {
        Serial.printf("[CAM] Falling back to safe defaults quality=%u frameSize=%u\n",
                      CamConfig::kSafeJpegQuality,
                      CamConfig::kSafeFrameSize);

        if (initCameraWithWarmup(CamConfig::kSafeJpegQuality,
                                 CamConfig::kSafeFrameSize,
                                 CamConfig::kDefaultSharpness,
                                 CamConfig::kDefaultDenoise,
                                 CamConfig::kDefaultLenc != 0,
                                 CamConfig::kDefaultRawGma != 0,
                                 CamConfig::kDefaultAec2 != 0,
                                 CamConfig::kDefaultWpc != 0,
                                 CamConfig::kDefaultBpc != 0,
                                 CamConfig::kDefaultGainCeiling,
                                 CamConfig::kDefaultVFlip != 0,
                                 CamConfig::kDefaultHMirror != 0)) {
          // Update locals to match what was actually applied so applyWorkingProfile
          // persists the correct (safe) values, not the failed user-requested ones.
          sharpness    = CamConfig::kDefaultSharpness;
          denoise      = CamConfig::kDefaultDenoise;
          lenc         = (CamConfig::kDefaultLenc != 0);
          rawGma       = (CamConfig::kDefaultRawGma != 0);
          aec2         = (CamConfig::kDefaultAec2 != 0);
          wpc          = (CamConfig::kDefaultWpc != 0);
          bpc          = (CamConfig::kDefaultBpc != 0);
          gainCeiling  = CamConfig::kDefaultGainCeiling;
          vflip        = (CamConfig::kDefaultVFlip != 0);
          hmirror      = (CamConfig::kDefaultHMirror != 0);
          applyWorkingProfile(CamConfig::kSafeJpegQuality, CamConfig::kSafeFrameSize);
          g_lastAppliedFrameSize = CamConfig::kSafeFrameSize;
          g_lastAppliedJpegQuality = CamConfig::kSafeJpegQuality;
          g_state = FwState::WS_CONNECTING;
        } else {
          Serial.println("[CAM] Init failed even after fallback to safe defaults");
          g_state = FwState::CAMERA_INIT_FAILED;
        }
      } else {
        Serial.println("[CAM] Init failed");
        g_state = FwState::CAMERA_INIT_FAILED;
      }
      break;
    }

    // ── WS_CONNECTING ────────────────────────────────────────────────────────
    case FwState::WS_CONNECTING: {
      if (!g_streamEnabled) {
        g_state = FwState::STREAM_PAUSED;
        break;
      }

      // Publish effective camera profile once reinit flow has completed.
      if (!g_lastQualityCmdId.isEmpty()) {
        publishCameraQualityEvent(g_lastQualityCmdId,
                                  g_lastRequestedFrameSize,
                                  g_lastAppliedFrameSize,
                                  g_lastAppliedJpegQuality);
        g_lastQualityCmdId = "";
      }

      String host;
      uint16_t port;
      bool useTls;
      parseWsUrl(CamConfig::kWsBaseUrl, host, port, useTls);
      g_wsClient.begin(host, port, g_identity.macSlug(), CamConfig::kDeviceApiKey, useTls);
      g_state = FwState::STREAMING;
      break;
    }

    // ── STREAMING ────────────────────────────────────────────────────────────
    case FwState::STREAMING: {
      if (!g_streamEnabled) {
        g_wsClient.disconnect();
        g_state = FwState::STREAM_PAUSED;
        break;
      }

      if (g_forceWifiReconnectPending) {
        Serial.println("[WIFI] Executing forced reconnect after repeated DNS failures");
        g_wsClient.disconnect();
        g_state = FwState::WIFI_CONNECTING;
        break;
      }

      if (!g_wifi.isConnected()) {
        Serial.println("[WIFI] Connection lost — reconnecting");
        g_state = FwState::WIFI_CONNECTING;
        break;
      }

      // Process MQTT commands (set-camera-quality, etc.)
      g_mqtt.loop();
      if (g_state != FwState::STREAMING) {
        break;
      }

      g_wsClient.loop();

      if (g_wsClient.state() == WsState::AUTH_FAILED) {
        g_state = FwState::AUTH_FAILED;
        break;
      }

      // Always cycle camera buffers — keeps DMA active during backoff/reconnect.
      // Without this, the single WHEN_EMPTY buffer stays full between reconnects
      // and esp_camera_fb_get() blocks indefinitely on the next streaming cycle.
      g_wsClient.touchHeartbeat();  // safety: reset timer before any blocking DMA wait

      size_t frameLen = 0;
      const uint8_t* frame = g_camera.captureFrame(frameLen);

      if (g_wsClient.isStreaming() && frame && frameLen >= 2) {
        if (frame[0] == 0xFF && frame[1] == 0xD8) {
          bool sent = g_wsClient.sendFrame(frame, frameLen);
          Serial.printf("[CAM] frame %u B \u2192 %s\n", frameLen, sent ? "sent" : "fail");
        } else {
          Serial.printf("[CAM] bad JPEG SOI %02X%02X (%u B) — skip\n",
                        frame[0], frame[1], frameLen);
        }
      }

      g_camera.releaseFrame();
      uint16_t frameDelayMs = g_configStore.getFrameDelay();
      if (frameDelayMs > 0) {
        delay(frameDelayMs);
      }
      g_wsClient.loop();  // flush any server close/error received during capture
      break;
    }

    // ── STREAM_PAUSED ───────────────────────────────────────────────────────
    case FwState::STREAM_PAUSED: {
      if (g_forceWifiReconnectPending) {
        Serial.println("[WIFI] Executing forced reconnect after repeated DNS failures");
        g_state = FwState::WIFI_CONNECTING;
        break;
      }

      if (!g_wifi.isConnected()) {
        Serial.println("[WIFI] Connection lost while stream paused — reconnecting");
        g_state = FwState::WIFI_CONNECTING;
        break;
      }

      // Keep command channel alive so cloud can resume streaming.
      g_mqtt.loop();
      break;
    }

    // ── AUTH_FAILED ──────────────────────────────────────────────────────────
    case FwState::AUTH_FAILED: {
      // 4401 — credential problem, don't retry aggressively.
      // Fix: update compile-time CamConfig::kDeviceApiKey and rebuild.
      Serial.println("[WS] AUTH_FAILED (4401) — check compile-time deviceApiKey. Waiting 60 s...");
      delay(60000);
      break;
    }

    // ── CAMERA_INIT_FAILED ───────────────────────────────────────────────────
    case FwState::CAMERA_INIT_FAILED: {
      Serial.println("[CAM] CAMERA_INIT_FAILED — restarting in 10 s");
      delay(10000);
      ESP.restart();
      break;
    }

    case FwState::BOOT:
    default:
      break;
  }
}
