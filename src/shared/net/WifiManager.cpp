#include <net/WifiManager.h>
#include <WiFiManager.h>
#include <app_config.h>

bool WifiManager::connect(const String& ssid, const String& password, uint32_t timeoutMs, bool forceReconnect) {
  if (ssid.isEmpty()) {
    return false;
  }

  if (!forceReconnect && WiFi.status() == WL_CONNECTED) {
    return true;
  }

  if (forceReconnect) {
    Serial.printf("[WIFI] Forcing station reconnect (status=%s, ip=%s, dns0=%s, dns1=%s)\n",
                  statusToText(WiFi.status()),
                  WiFi.localIP().toString().c_str(),
                  WiFi.dnsIP(0).toString().c_str(),
                  WiFi.dnsIP(1).toString().c_str());
  }

  startConnect(ssid, password);

  uint32_t startAt = millis();
  int attempt = 0;
  int reconnectTries = 0;
  while (WiFi.status() != WL_CONNECTED && (millis() - startAt) < timeoutMs) {
    delay(1000);
    attempt++;
    int status = WiFi.status();
    if (status == WL_CONNECT_FAILED && reconnectTries < 3) {
      reconnectTries++;
      WiFi.disconnect(false, false);
      delay(200);
      WiFi.begin(ssid.c_str(), password.c_str());
    }
  }

  return WiFi.status() == WL_CONNECTED;
}

void WifiManager::startConnect(const String& ssid, const String& password) {
  if (ssid.isEmpty()) {
    return;
  }
  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.setSleep(false);
  WiFi.disconnect(true);
  delay(250);
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), password.c_str());
}

namespace {

String htmlEscape(const String& in) {
  String out;
  out.reserve(in.length() + 8);
  for (size_t i = 0; i < in.length(); ++i) {
    char c = in.charAt(i);
    switch (c) {
      case '&':  out += "&amp;";  break;
      case '<':  out += "&lt;";   break;
      case '>':  out += "&gt;";   break;
      case '"':  out += "&quot;"; break;
      case '\'': out += "&#39;";  break;
      default:   out += c;        break;
    }
  }
  return out;
}

}  // namespace

bool WifiManager::startProvisioning(const String& apSsid, const String& apPassword, String& outSsid, String& outPassword,
                                    uint32_t portalTimeoutSec) {
  ProvisioningOptions options;
  options.portalTimeoutSec = portalTimeoutSec;
  ProvisioningResult result;
  runSetupPortal(apSsid, apPassword, options, result);
  outSsid     = result.ssid;
  outPassword = result.password;
  return !outSsid.isEmpty();
}

bool WifiManager::runSetupPortal(const String& apSsid, const String& apPassword,
                                 const ProvisioningOptions& options, ProvisioningResult& result) {
  result = ProvisioningResult{};

  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.disconnect(true, true);
  delay(250);

  ::WiFiManager wm;
  wm.setConfigPortalBlocking(true);
  wm.setBreakAfterConfig(true);
  wm.setConnectTimeout(AppConfig::kWifiConnectTimeoutMs / 1000);
  wm.setConfigPortalTimeout(options.portalTimeoutSec);
  wm.setWebServerCallback([&wm]() {
    if (wm.server) {
      wm.server->on("/", HTTP_GET, [&wm]() {
        wm.server->sendHeader("Location", "/wifi", true);
        wm.server->send(302, "text/plain", "");
      });
    }
  });
  // Fires on every submit of the /wifi form, also when the SSID was left
  // empty (pairing code only) or the new network could not be joined.
  bool saved = false;
  wm.setSaveConfigCallback([&saved]() { saved = true; });

  // Parameters keep pointers to these buffers: they must outlive the portal.
  String noticeHtml;
  if (!options.notice.isEmpty()) {
    noticeHtml = "<p style='border:1px solid #c60;padding:6px;border-radius:4px'>" +
                 htmlEscape(options.notice) + "</p>";
  }
  String hintHtml;
  if (options.askPairingCode) {
    hintHtml = "<small>" + htmlEscape(options.pairingHint.isEmpty()
                 ? String("8 characters, shown for this device in the Phasmida portal.")
                 : options.pairingHint) + "</small>";
  }
  WiFiManagerParameter noticeParam(noticeHtml.c_str());
  WiFiManagerParameter pairingParam("pairing_code", "Pairing code", "", 16,
                                    "autocapitalize='characters' autocorrect='off' "
                                    "autocomplete='off' placeholder='AB3DEFGH'");
  WiFiManagerParameter hintParam(hintHtml.c_str());
  if (!noticeHtml.isEmpty()) wm.addParameter(&noticeParam);
  if (options.askPairingCode) {
    wm.addParameter(&pairingParam);
    wm.addParameter(&hintParam);
  }

  bool connected = apPassword.isEmpty()
    ? wm.startConfigPortal(apSsid.c_str())
    : wm.startConfigPortal(apSsid.c_str(), apPassword.c_str());

  result.saved = saved || connected;
  if (options.askPairingCode) {
    result.pairingCode = String(pairingParam.getValue());
    result.pairingCode.trim();
  }
  if (connected) {
    result.ssid     = wm.getWiFiSSID();
    result.password = wm.getWiFiPass();
  }
  return result.saved;
}

bool WifiManager::isConnected() const {
  return WiFi.status() == WL_CONNECTED;
}

const char* WifiManager::statusToText(int status) {
  switch (status) {
    case WL_IDLE_STATUS:      return "IDLE";
    case WL_NO_SSID_AVAIL:    return "SSID_NOT_FOUND";
    case WL_SCAN_COMPLETED:   return "SCAN_COMPLETED";
    case WL_CONNECTED:        return "CONNECTED";
    case WL_CONNECT_FAILED:   return "CONNECT_FAILED";
    case WL_CONNECTION_LOST:  return "CONNECTION_LOST";
    case WL_DISCONNECTED:     return "DISCONNECTED";
    default:                   return "UNKNOWN";
  }
}
