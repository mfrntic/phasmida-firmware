#include <net/DeviceEnroll.h>

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <memory>
#include <ota_trust.h>

namespace {

EnrollResult localError(EnrollResult::Kind kind, const char* code, const String& message) {
  EnrollResult r;
  r.kind      = kind;
  r.errorCode = code;
  r.message   = message;
  return r;
}

}  // namespace

EnrollResult DeviceEnroll::enroll(const String& url,
                                  const String& macSlug,
                                  const String& pairingCode,
                                  const char* fwTarget,
                                  const char* fwVersion,
                                  bool allowHttp,
                                  uint32_t timeoutMs) {
  const bool https = url.startsWith("https://");
  if (!https && !(allowHttp && url.startsWith("http://"))) {
    return localError(EnrollResult::Kind::Rejected, "insecure_url",
                      "enroll URL must be https:// (" + url + ")");
  }

  std::unique_ptr<WiFiClient> client;
  if (https) {
    auto* secure = new WiFiClientSecure();
    secure->setCACert(PHASMIDA_OTA_CA_PEM);
    client.reset(secure);
  } else {
    client.reset(new WiFiClient());
  }

  JsonDocument body;
  body["mac"]         = macSlug;
  body["pairingCode"] = pairingCode;
  body["fwTarget"]    = fwTarget;
  body["fwVersion"]   = fwVersion;
  String payload;
  serializeJson(body, payload);

  HTTPClient http;
  http.setConnectTimeout(timeoutMs);
  http.setTimeout(timeoutMs);
  http.setReuse(false);
  if (!http.begin(*client, url)) {
    return localError(EnrollResult::Kind::Transient, "http_begin_failed", "cannot parse enroll URL");
  }
  const char* collect[] = {"Retry-After"};
  http.collectHeaders(collect, 1);
  http.addHeader("Content-Type", "application/json");

  EnrollResult r;
  r.httpStatus = http.POST(payload);
  if (r.httpStatus <= 0) {
    r.kind      = EnrollResult::Kind::Transient;
    r.errorCode = https ? "tls_or_connect_error" : "connect_error";
    r.message   = HTTPClient::errorToString(r.httpStatus);
    http.end();
    return r;
  }

  String response = http.getString();
  String retryAfter = http.header("Retry-After");
  http.end();

  JsonDocument doc;
  bool parsed = !deserializeJson(doc, response);

  if (r.httpStatus == 200) {
    r.apiKey   = doc["apiKey"] | "";
    r.deviceId = doc["deviceId"] | "";
    r.boundNow = doc["boundNow"] | false;
    if (!parsed || r.apiKey.isEmpty()) {
      r.kind      = EnrollResult::Kind::Transient;
      r.errorCode = "bad_response";
      r.message   = "200 without apiKey";
      r.apiKey    = "";
      return r;
    }
    r.kind = EnrollResult::Kind::Ok;
    return r;
  }

  if (parsed) {
    r.errorCode = doc["error"]["code"] | "";
    r.message   = doc["error"]["message"] | "";
  }
  if (r.errorCode.isEmpty()) r.errorCode = String("HTTP_") + r.httpStatus;

  if (r.httpStatus == 429) {
    r.kind = EnrollResult::Kind::RateLimited;
    long secs = retryAfter.toInt();
    r.retryAfterSec = secs > 0 ? static_cast<uint32_t>(secs) : 0;
  } else if (r.httpStatus == 400 || r.httpStatus == 403 || r.httpStatus == 404 || r.httpStatus == 409) {
    r.kind = EnrollResult::Kind::Rejected;
  } else {
    // 5xx, proxies, unexpected codes: try again later with the same code.
    r.kind = EnrollResult::Kind::Transient;
  }
  return r;
}
