#include <net/OtaUpdater.h>

#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <mbedtls/pk.h>
#include <mbedtls/base64.h>
#include <Preferences.h>
#include <memory>

#include <app_config.h>
#include <ota_trust.h>

const char* otaStateName(OtaState state) {
  switch (state) {
    case OtaState::Idle:          return "idle";
    case OtaState::Downloading:   return "downloading";
    case OtaState::Verifying:     return "verifying";
    case OtaState::ReadyToReboot: return "ready";
    case OtaState::Failed:        return "failed";
  }
  return "?";
}

// ── Validation helpers ─────────────────────────────────────────────────────────

namespace {

// "X.Y.Z" or "X.Y.Z-suffix" (suffix = anything non-empty after '-').
bool parseVersion(const String& s, long out[3], bool& prerelease) {
  int dash = s.indexOf('-');
  String core = dash >= 0 ? s.substring(0, dash) : s;
  prerelease = dash >= 0;
  if (prerelease && dash == static_cast<int>(s.length()) - 1) return false;

  int start = 0;
  for (int i = 0; i < 3; ++i) {
    int dot = core.indexOf('.', start);
    String part = (i < 2) ? (dot < 0 ? String() : core.substring(start, dot))
                          : (dot >= 0 ? String() : core.substring(start));
    if (part.isEmpty() || part.length() > 6) return false;
    for (size_t k = 0; k < part.length(); ++k) {
      if (!isDigit(part[k])) return false;
    }
    out[i] = part.toInt();
    start = dot + 1;
  }
  return true;
}

}  // namespace

int OtaUpdater::compareVersions(const String& a, const String& b, bool& ok) {
  long va[3], vb[3];
  bool preA = false, preB = false;
  ok = parseVersion(a, va, preA) && parseVersion(b, vb, preB);
  if (!ok) return 0;
  for (int i = 0; i < 3; ++i) {
    if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
  }
  if (preA != preB) return preA ? -1 : 1;  // 1.1.0-dev < 1.1.0
  return 0;
}

bool OtaUpdater::isSha256Hex(const String& s) {
  if (s.length() != 64) return false;
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
  }
  return true;
}

bool OtaUpdater::verifyManifestSignature(const String& target, const String& version,
                                         uint32_t size, const String& sha256Hex,
                                         const String& signatureB64, const char*& error) {
  if (signatureB64.isEmpty()) {
    error = "signature_missing";
    return false;
  }

  uint8_t sig[MBEDTLS_ECDSA_MAX_LEN];
  size_t  sigLen = 0;
  if (signatureB64.length() > 4 * ((sizeof(sig) + 2) / 3) ||
      mbedtls_base64_decode(sig, sizeof(sig), &sigLen,
                            reinterpret_cast<const uint8_t*>(signatureB64.c_str()),
                            signatureB64.length()) != 0) {
    error = "signature_invalid";
    return false;
  }

  String manifest = String("phasmida-ota-v1|") + target + "|" + version + "|" +
                    String(size) + "|" + sha256Hex;
  uint8_t digest[32];
  mbedtls_sha256(reinterpret_cast<const uint8_t*>(manifest.c_str()), manifest.length(),
                 digest, 0);

  static const char* const kKeys[] = {PHASMIDA_OTA_PUBKEY_PEM, PHASMIDA_OTA_PUBKEY2_PEM};
  bool anyKey = false;
  for (const char* pem : kKeys) {
    size_t len = strlen(pem);
    if (len == 0) continue;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    // PEM input must include the terminating NUL in its length.
    if (mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const uint8_t*>(pem), len + 1) != 0 ||
        !mbedtls_pk_can_do(&pk, MBEDTLS_PK_ECKEY)) {
      mbedtls_pk_free(&pk);
      continue;
    }
    anyKey = true;
    int rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, digest, sizeof(digest), sig, sigLen);
    mbedtls_pk_free(&pk);
    if (rc == 0) return true;
  }
  error = anyKey ? "signature_invalid" : "signing_key_invalid";
  return false;
}

uint32_t OtaUpdater::nextSlotSize() {
  const esp_partition_t* next = esp_ota_get_next_update_partition(nullptr);
  return next ? next->size : 0;
}

// ── Lifecycle ──────────────────────────────────────────────────────────────────

bool OtaUpdater::start(const OtaRequest& req, const char*& error) {
  if (busy()) {
    error = "busy";
    return false;
  }
  if (req.size == 0 || req.size > nextSlotSize()) {
    error = "too_large";
    return false;
  }
  if (ESP.getMaxAllocHeap() < AppConfig::kOtaMinFreeHeapBytes) {
    error = "low_memory";
    return false;
  }

  _req        = req;
  _bytes      = 0;
  _durationMs = 0;
  _error[0]   = '\0';
  _startedAt  = millis();
  _state      = OtaState::Downloading;

  BaseType_t ok = xTaskCreatePinnedToCore(_taskEntry, "ota", AppConfig::kOtaTaskStackBytes,
                                          this, 1, nullptr, tskNO_AFFINITY);
  if (ok != pdPASS) {
    _state = OtaState::Idle;
    error  = "task_failed";
    return false;
  }
  return true;
}

OtaSnapshot OtaUpdater::snapshot() const {
  OtaSnapshot s;
  s.state = _state.load();  // read first: fields below are final once state is
  s.bytes = _bytes.load();
  s.total = _req.size;
  if (s.state == OtaState::ReadyToReboot || s.state == OtaState::Failed) {
    s.durationMs = _durationMs;
  }
  if (s.state == OtaState::Failed) s.error = _error;
  return s;
}

void OtaUpdater::reset() {
  OtaState s = _state.load();
  if (s == OtaState::Failed) _state = OtaState::Idle;
}

void OtaUpdater::_fail(const char* error) {
  strlcpy(_error, error, sizeof(_error));
  _durationMs = millis() - _startedAt;
  _state      = OtaState::Failed;  // last: publishes _error / _durationMs
}

void OtaUpdater::_taskEntry(void* arg) {
  static_cast<OtaUpdater*>(arg)->_run();
  vTaskDelete(nullptr);
}

// ── Download task ──────────────────────────────────────────────────────────────

void OtaUpdater::_run() {
  const bool https = _req.url.startsWith("https://");

  // The image itself is authenticated by the signed manifest (checked before
  // start()) and its SHA-256; TLS validation keeps the transfer private and
  // stops a man in the middle from feeding garbage.
  std::unique_ptr<WiFiClient> client;
  if (https) {
    auto* secure = new WiFiClientSecure();
    secure->setCACert(PHASMIDA_OTA_CA_PEM);
    client.reset(secure);
  } else {
    client.reset(new WiFiClient());
  }

  HTTPClient http;
  http.setConnectTimeout(AppConfig::kOtaHttpTimeoutMs);
  http.setTimeout(AppConfig::kOtaHttpTimeoutMs);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  if (!http.begin(*client, _req.url)) {
    _fail("download_connect");
    return;
  }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    char err[32];
    if (code > 0) snprintf(err, sizeof(err), "download_http_%d", code);
    else          strlcpy(err, https ? "tls_error" : "download_connect", sizeof(err));
    http.end();
    _fail(err);
    return;
  }

  int contentLength = http.getSize();
  if (contentLength >= 0 && static_cast<uint32_t>(contentLength) != _req.size) {
    http.end();
    _fail("size_mismatch");
    return;
  }

  const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
  esp_ota_handle_t handle = 0;
  if (!slot || esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
    http.end();
    _fail("flash_write");
    return;
  }

  constexpr size_t kBufSize = 4096;
  std::unique_ptr<uint8_t[]> buf(new (std::nothrow) uint8_t[kBufSize]);
  if (!buf) {
    esp_ota_abort(handle);
    http.end();
    _fail("low_memory");
    return;
  }

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts(&sha, 0);

  WiFiClient* stream  = http.getStreamPtr();
  uint32_t received   = 0;
  uint32_t lastDataAt = millis();
  const char* error   = nullptr;

  while (received < _req.size) {
    if (millis() - _startedAt > AppConfig::kOtaMaxDurationMs) {
      error = "download_timeout";
      break;
    }
    size_t avail = stream->available();
    if (avail == 0) {
      if (!http.connected()) {
        error = "size_mismatch";  // connection closed before `size` bytes
        break;
      }
      if (millis() - lastDataAt > AppConfig::kOtaHttpTimeoutMs) {
        error = "download_timeout";
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }

    size_t want = avail;
    if (want > kBufSize) want = kBufSize;
    if (want > _req.size - received) want = _req.size - received;
    int n = stream->read(buf.get(), want);
    if (n <= 0) {
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    if (esp_ota_write(handle, buf.get(), n) != ESP_OK) {
      error = "flash_write";
      break;
    }
    mbedtls_sha256_update(&sha, buf.get(), n);
    received  += n;
    _bytes     = received;
    lastDataAt = millis();
  }
  http.end();
  client.reset();
  buf.reset();

  uint8_t digest[32];
  mbedtls_sha256_finish(&sha, digest);
  mbedtls_sha256_free(&sha);

  if (error) {
    esp_ota_abort(handle);
    _fail(error);
    return;
  }

  _state = OtaState::Verifying;

  char hex[65];
  for (int i = 0; i < 32; ++i) snprintf(hex + i * 2, 3, "%02x", digest[i]);
  if (!_req.sha256Hex.equals(hex)) {
    esp_ota_abort(handle);
    _fail("sha256_mismatch");
    return;
  }

  // Validates the image structure (header, segments, checksum, chip type).
  if (esp_ota_end(handle) != ESP_OK) {
    _fail("image_invalid");
    return;
  }
  if (esp_ota_set_boot_partition(slot) != ESP_OK) {
    _fail("set_boot_failed");
    return;
  }

  _durationMs = millis() - _startedAt;
  _state      = OtaState::ReadyToReboot;
}

// ── Boot confirmation ──────────────────────────────────────────────────────────

// The Arduino core confirms a PENDING_VERIFY image right at startup unless
// this returns true; the app confirms it itself after reaching the backend.
extern "C" bool verifyRollbackLater() { return true; }

namespace OtaBoot {

namespace {
constexpr const char* kNvsNamespace = "phasmida_ota";  // survives factory-reset
}

void saveRecord(const OtaRecord& rec) {
  Preferences p;
  if (!p.begin(kNvsNamespace, false)) return;
  p.putString("cmdId", rec.cmdId);
  p.putString("from", rec.fromVersion);
  p.putString("to", rec.toVersion);
  p.putString("slot", rec.slot);
  p.putULong("durMs", rec.durationMs);
  p.end();
}

bool loadRecord(OtaRecord& rec) {
  Preferences p;
  if (!p.begin(kNvsNamespace, true)) return false;  // namespace absent
  rec.slot = p.getString("slot", "");
  bool ok = !rec.slot.isEmpty();
  if (ok) {
    rec.cmdId       = p.getString("cmdId", "");
    rec.fromVersion = p.getString("from", "");
    rec.toVersion   = p.getString("to", "");
    rec.durationMs  = p.getULong("durMs", 0);
  }
  p.end();
  return ok;
}

void clearRecord() {
  Preferences p;
  if (!p.begin(kNvsNamespace, false)) return;
  p.clear();
  p.end();
}

String runningSlot() {
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running ? String(running->label) : String();
}

String lastInvalidSlot() {
  const esp_partition_t* invalid = esp_ota_get_last_invalid_partition();
  return invalid ? String(invalid->label) : String();
}

bool runningPendingVerify() {
  esp_ota_img_states_t state;
  const esp_partition_t* running = esp_ota_get_running_partition();
  return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

bool markRunningValid() {
  return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK;
}

void rollbackAndReboot() {
  esp_ota_mark_app_invalid_rollback_and_reboot();
  ESP.restart();  // only reached if no other valid image exists
}

}  // namespace OtaBoot
