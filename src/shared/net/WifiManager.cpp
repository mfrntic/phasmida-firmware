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

namespace {

// What the /pairing page shows while the portal checks a submitted code.
struct PortalPairingStatus {
  enum class Phase : uint8_t { Idle, Joining, Checking, Paired, Rejected, WifiFailed, Unreachable };
  Phase  phase = Phase::Idle;
  String text;
};

bool pairingPhaseBusy(PortalPairingStatus::Phase phase) {
  using P = PortalPairingStatus::Phase;
  return phase == P::Joining || phase == P::Checking;
}

String pairingPageHtml(const PortalPairingStatus& st) {
  using P = PortalPairingStatus::Phase;
  const bool busy = pairingPhaseBusy(st.phase);
  String title;
  String color;
  switch (st.phase) {
    case P::Idle:        title = "No pairing code submitted";   color = "#555"; break;
    case P::Joining:     title = "Connecting to Wi-Fi...";      color = "#a60"; break;
    case P::Checking:    title = "Checking the pairing code..."; color = "#a60"; break;
    case P::Paired:      title = "Paired";                      color = "#080"; break;
    case P::Rejected:    title = "Pairing code refused";        color = "#c00"; break;
    case P::WifiFailed:  title = "Wi-Fi connection failed";     color = "#c00"; break;
    case P::Unreachable: title = "Saved, not confirmed yet";    color = "#a60"; break;
  }
  String html;
  html.reserve(900);
  html += F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width,initial-scale=1'>");
  if (busy) html += F("<meta http-equiv='refresh' content='2'>");
  html += F("<title>Phasmida pairing</title></head>"
            "<body style='font-family:sans-serif;max-width:420px;margin:24px auto;padding:0 12px'>"
            "<h2 style='color:");
  html += color;
  html += "'>";
  html += htmlEscape(title);
  html += F("</h2><p>");
  html += htmlEscape(st.text);
  html += F("</p>");
  if (busy) {
    html += F("<p><small>This page refreshes by itself.</small></p>");
  } else if (st.phase == P::Rejected || st.phase == P::WifiFailed || st.phase == P::Idle) {
    html += F("<p><a href='/wifi'>Back to the setup form</a></p>");
  } else {
    html += F("<p><small>The setup network closes in a few seconds; you can close this page.</small></p>");
  }
  html += F("</body></html>");
  return html;
}

// Sends the browser on from WiFiManager's "saved" page to /pairing.
bool millisReachedAt(uint32_t at) {
  return static_cast<int32_t>(millis() - at) >= 0;
}

const char kPairingRedirectHead[] =
  "<script>if(location.pathname=='/wifisave')"
  "setTimeout(function(){location.replace('/pairing')},1500)</script>";

}  // namespace

bool WifiManager::runSetupPortal(const String& apSsid, const String& apPassword,
                                 const ProvisioningOptions& options, ProvisioningResult& result) {
  if (options.askPairingCode && options.verifyPairing) {
    return _runPairingPortal(apSsid, apPassword, options, result);
  }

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

// Setup portal that checks a submitted pairing code before it closes, so the
// person at the form sees whether it worked. Non-blocking WiFiManager: the AP
// keeps running (AP+STA) while the station joins Wi-Fi and the code is
// exchanged; /pairing shows the progress and the result.
bool WifiManager::_runPairingPortal(const String& apSsid, const String& apPassword,
                                    const ProvisioningOptions& options, ProvisioningResult& result) {
  using Phase = PortalPairingStatus::Phase;
  result = ProvisioningResult{};

  WiFi.persistent(false);
  WiFi.setSleep(false);
  WiFi.disconnect(true, true);
  delay(250);

  PortalPairingStatus status;
  bool   submitted = false;
  String typedSsid;

  ::WiFiManager wm;
  wm.setConfigPortalBlocking(false);
  wm.setBreakAfterConfig(false);     // stay open after a submit
  wm.setDisableConfigPortal(false);  // and after joining the new network
  wm.setConnectTimeout(AppConfig::kWifiConnectTimeoutMs / 1000);
  wm.setConfigPortalTimeout(options.portalTimeoutSec);
  wm.setCustomHeadElement(kPairingRedirectHead);
  wm.setWebServerCallback([&wm, &status]() {
    if (!wm.server) return;
    wm.server->on("/", HTTP_GET, [&wm]() {
      wm.server->sendHeader("Location", "/wifi", true);
      wm.server->send(302, "text/plain", "");
    });
    wm.server->on("/pairing", HTTP_GET, [&wm, &status]() {
      wm.server->sendHeader("Cache-Control", "no-store");
      wm.server->send(200, "text/html", pairingPageHtml(status));
    });
  });
  // Every submit of the /wifi form, before WiFiManager tries the network.
  wm.setPreSaveConfigCallback([&wm, &submitted, &typedSsid]() {
    submitted = true;
    typedSsid = wm.server ? wm.server->arg("s") : String();
    typedSsid.trim();
  });

  String noticeHtml = "<p style='border:1px solid #c60;padding:6px;border-radius:4px'>" +
                      htmlEscape(options.notice) +
                      " After saving, the result is shown at http://192.168.4.1/pairing.</p>";
  String hintHtml = "<small>" + htmlEscape(options.pairingHint.isEmpty()
                      ? String("8 characters, shown for this device in the Phasmida portal.")
                      : options.pairingHint) + "</small>";
  WiFiManagerParameter noticeParam(noticeHtml.c_str());
  WiFiManagerParameter pairingParam("pairing_code", "Pairing code", "", 16,
                                    "autocapitalize='characters' autocorrect='off' "
                                    "autocomplete='off' placeholder='AB3DEFGH'");
  WiFiManagerParameter hintParam(hintHtml.c_str());
  wm.addParameter(&noticeParam);
  wm.addParameter(&pairingParam);
  wm.addParameter(&hintParam);

  if (apPassword.isEmpty()) wm.startConfigPortal(apSsid.c_str());
  else                      wm.startConfigPortal(apSsid.c_str(), apPassword.c_str());

  String   joinedSsid;
  String   joinedPassword;
  uint32_t closeAt = 0;  // set once there is a final answer to show
  bool     closing = false;

  while (wm.getConfigPortalActive()) {
    if (wm.process()) {  // joined the network typed into the form
      joinedSsid     = wm.getWiFiSSID();
      joinedPassword = wm.getWiFiPass();
    }
    if (closing) {
      if (millisReachedAt(closeAt)) break;
      delay(5);
      continue;
    }
    if (!submitted) {
      delay(5);
      continue;
    }
    submitted = false;
    result.saved = true;

    String code = String(pairingParam.getValue());
    code.trim();
    if (code.isEmpty()) {
      // Wi-Fi only: same as the plain portal, close after the submit.
      status.phase = Phase::Idle;
      status.text  = "Wi-Fi settings saved; no pairing code was entered.";
      closing = true;
      closeAt = millis() + AppConfig::kSetupPortalResultHoldMs;
      continue;
    }
    result.pairingCode = code;

    // The code is checked over the station: the network just entered, or the
    // saved one when the SSID field was left empty.
    if (!typedSsid.isEmpty()) {
      if (WiFi.status() != WL_CONNECTED) {
        status.phase = Phase::WifiFailed;
        status.text  = "Could not join Wi-Fi '" + typedSsid + "'. Check the network and password and submit again.";
        continue;
      }
    } else if (WiFi.status() != WL_CONNECTED) {
      if (options.savedSsid.isEmpty()) {
        status.phase = Phase::WifiFailed;
        status.text  = "No Wi-Fi network is saved on this device: choose one and enter its password too.";
        continue;
      }
      status.phase = Phase::Joining;
      status.text  = "Connecting to Wi-Fi '" + options.savedSsid + "'.";
      WiFi.begin(options.savedSsid.c_str(), options.savedPassword.c_str());
      const uint32_t started = millis();
      while (WiFi.status() != WL_CONNECTED && millis() - started < AppConfig::kWifiConnectTimeoutMs &&
             wm.getConfigPortalActive()) {
        wm.process();
        delay(20);
      }
      if (WiFi.status() != WL_CONNECTED) {
        status.phase = Phase::WifiFailed;
        status.text  = "Could not join the saved Wi-Fi '" + options.savedSsid +
                       "'. Choose the network again and enter its password.";
        continue;
      }
    }

    status.phase = Phase::Checking;
    status.text  = "Asking the Phasmida server about this code.";
    wm.process();  // let a waiting /pairing request see "checking"
    PairingCheck check = options.verifyPairing(code);
    result.pairingHandled = true;
    status.text = check.message;
    switch (check.outcome) {
      case PairingCheck::Outcome::Paired:
        status.phase = Phase::Paired;
        break;
      case PairingCheck::Outcome::Rejected:
        status.phase = Phase::Rejected;
        // Stay open for a corrected code; a first-setup portal (no timeout)
        // gets one now, as Wi-Fi works and the device can run locally.
        if (options.portalTimeoutSec == 0) wm.setConfigPortalTimeout(AppConfig::kSetupPortalSec);
        continue;
      case PairingCheck::Outcome::Unreachable:
        status.phase = Phase::Unreachable;
        break;
    }
    // Final answer: keep the AP up a little so /pairing can show it.
    closing = true;
    closeAt = millis() + AppConfig::kSetupPortalResultHoldMs;
  }

  if (wm.getConfigPortalActive()) wm.stopConfigPortal();

  if (!joinedSsid.isEmpty()) {
    result.ssid     = joinedSsid;
    result.password = joinedPassword;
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
