#pragma once

#include <stdint.h>

#if __has_include("secrets.local.h")
#include "secrets.local.h"
#endif
#include "secrets.example.h"

// Used only when the build has no release tag (see tools/fw_version.py).
#define PHASMIDA_FW_FALLBACK_VERSION "1.0.0"
#include "fw_build.h"

namespace AppConfig {

constexpr uint32_t kTelemetryIntervalMs = 30000;
constexpr uint32_t kMinTelemetryIntervalMs = 5000;
constexpr uint32_t kMaxTelemetryIntervalMs = 24UL * 60UL * 60UL * 1000UL;  // 24 h
constexpr uint32_t kMqttReconnectBaseDelayMs = 1000;
constexpr uint32_t kMqttAuthFailureInitialDelayMs = 30000;
constexpr uint32_t kMqttReconnectMaxDelayMs = 60000;
constexpr uint32_t kNtpSyncTimeoutMs = 20000;
constexpr uint32_t kWifiConnectTimeoutMs = 20000;  // mirrors hardcoded 20000 u connectWiFiBlocking()
constexpr uint32_t kWifiReconnectIntervalMs = 30000; // kako često pokušavati WiFi reconnect u loop()
constexpr uint32_t kStatusHeartbeatMs = 5 * 60 * 1000;
constexpr bool kEnableWifiProvisioning = true;
// Saved WiFi unreachable at boot (e.g. device moved) → open the setup portal for
// this long, then fall back to retrying the saved network.
constexpr uint32_t kProvisioningFallbackPortalSec = 180;
// Holding BtnA this long at runtime wipes WiFi credentials and reboots into the portal.
constexpr uint32_t kWifiResetButtonHoldMs = 5000;
constexpr uint16_t kMqttDefaultPort = 1883;
constexpr uint16_t kMqttKeepAliveSec = 60;
constexpr uint8_t kMqttQos = 1;

constexpr int kApiVersion = 1;

// MQTT credentials: username = MAC slug, password = device API key. The key is
// obtained at runtime with the pairing code typed into the setup portal
// (POST kEnrollUrl) and kept in NVS (DeviceCredentials, namespace
// "phasmida_id"), so release images carry no key. kCoreDeviceApiKey is only a
// development fallback from include/secrets.local.h, used while NVS holds no
// key; once the broker accepts it, it is copied into NVS. Release/CI builds
// leave it empty.
#if defined(PHASMIDA_TARGET_ATOMS3_LITE)
constexpr const char* kCoreDeviceApiKey = PHASMIDA_ATOMS3_LITE_DEVICE_API_KEY;
constexpr const char* kDeviceType = "atoms3_lite";
#elif defined(PHASMIDA_TARGET_CORE_S3)
constexpr const char* kCoreDeviceApiKey = PHASMIDA_CORE_S3_DEVICE_API_KEY;
constexpr const char* kDeviceType = "core_s3";
#else
constexpr const char* kCoreDeviceApiKey = PHASMIDA_CORE_DEVICE_API_KEY;
constexpr const char* kDeviceType = "core";
#endif
constexpr const char* kFwVersion = PHASMIDA_FW_VERSION;  // tools/fw_version.py
constexpr const char* kFwTarget  = PHASMIDA_FW_TARGET;   // PlatformIO env name
constexpr const char* kFwBuild   = PHASMIDA_FW_BUILD;    // version + git hash

// Remote firmware update (docs/spec-ota-firmware-update.md).
// `firmware-update` is accepted only when a signing public key is compiled in
// (PHASMIDA_OTA_PUBKEY_PEM in secrets.local.h, see tools/ota_sign.py); every
// command must carry a valid signature. https downloads validate the server
// certificate against include/ota_trust.h.
// Development builds (lab only) additionally accept plain http:// URLs:
//   $env:PLATFORMIO_BUILD_FLAGS="-DPHASMIDA_OTA_DEV=1"; pio run -e core_s3
constexpr bool kOtaEnabled = sizeof(PHASMIDA_OTA_PUBKEY_PEM) > 1 ||
                             sizeof(PHASMIDA_OTA_PUBKEY2_PEM) > 1;
#if defined(PHASMIDA_OTA_DEV) && PHASMIDA_OTA_DEV
constexpr bool kOtaAllowHttp = true;
#else
constexpr bool kOtaAllowHttp = false;
#endif
constexpr uint32_t kOtaHttpTimeoutMs     = 15000;            // connect / no-data timeout
constexpr uint32_t kOtaMaxDurationMs     = 5UL * 60UL * 1000UL;  // whole download
constexpr uint32_t kOtaMinFreeHeapBytes  = 45000;            // largest free block for TLS
constexpr uint32_t kOtaTaskStackBytes    = 12288;
constexpr uint32_t kOtaProgressMinGapMs  = 2000;
constexpr uint8_t  kOtaProgressStepPct   = 10;
constexpr size_t   kOtaMaxUrlLength      = 256;
// A new image must reach the MQTT broker within this window after boot or the
// previous image is restored (spec §6).
constexpr uint32_t kOtaConfirmWindowMs   = 180000;

// Device enrollment (docs/MQTT-PROTOCOL-v1.md §3.1). https only; the server
// certificate is validated against include/ota_trust.h, so the clock must be
// NTP-synced. PHASMIDA_OTA_DEV builds also accept an http:// URL (lab only).
constexpr const char* kEnrollUrl = PHASMIDA_ENROLL_URL;
constexpr uint32_t kEnrollHttpTimeoutMs      = 15000;
constexpr uint32_t kEnrollRetryBaseMs        = 30000;             // transient failure backoff start
constexpr uint32_t kEnrollRetryMaxMs         = 10UL * 60UL * 1000UL;
constexpr uint32_t kEnrollRateLimitDefaultMs = 10UL * 60UL * 1000UL;  // 429 without Retry-After
constexpr uint32_t kEnrollRateLimitMinMs     = 60000;
// Setup portal opened at boot when Wi-Fi is saved but there is no API key (or
// on request): closes after this long so local control (thermostat) resumes.
constexpr uint32_t kSetupPortalSec           = 600;
// Broker refused the credentials (CONNACK 4/5) this many times in a row: the
// device reports "key rejected", tries one re-enrollment with the stored
// pairing code and slows MQTT retries down to kMqttAuthRejectedRetryMs.
constexpr uint8_t  kMqttAuthFailLimit        = 4;
constexpr uint32_t kMqttAuthRejectedRetryMs  = 15UL * 60UL * 1000UL;

// Bootstrap defaults used only when values are missing in NVS.
constexpr const char* kDefaultWifiSsid = "";
constexpr const char* kDefaultWifiPassword = "";
constexpr const char* kProvisioningApPrefix  = "Phasmida-Setup";
constexpr const char* kProvisioningApPassword = "phasmida123";
constexpr const char* kDefaultMqttHost = "api.phasmida.eu";

// NVS namespace and keys.
constexpr const char* kNvsNamespace = "phasmida";
constexpr const char* kNvsWifiSsid = "wifi_ssid";
constexpr const char* kNvsWifiPass = "wifi_pass";
constexpr const char* kNvsMqttHost = "mqtt_host";
constexpr const char* kNvsMqttPort = "mqtt_port";
constexpr const char* kNvsTelemetryInterval = "tlm_int_ms";
constexpr const char* kNvsTimezone = "timezone";
constexpr const char* kNvsSoilDryMv = "soil_dry_mv";   // uint16_t, per-pot calibration
constexpr const char* kNvsSoilWetMv = "soil_wet_mv";   // uint16_t, per-pot calibration

// Heater thermostat (set-heater)
constexpr const char* kNvsHeaterMode     = "heat_mode";   // uint8_t HeaterMode
constexpr const char* kNvsHeaterOnBelow  = "heat_on_c";   // float, switch ON below
constexpr const char* kNvsHeaterOffAbove = "heat_off_c";  // float, switch OFF above
constexpr const char* kNvsAccessoryPortUse = "port_use";  // uint8_t AccessoryPortUse

// Persisted RGB set-light state (survives reboot)
constexpr const char* kNvsLightColor      = "light_color";  // uint32_t packed RGB
constexpr const char* kNvsLightBrightness = "light_brt";    // uint8_t
constexpr const char* kNvsLightCmdId      = "light_cmd";
constexpr const char* kNvsLightLocalOverride = "light_lovr"; // bool: local OFF has priority over set-light
constexpr const char* kNvsRgbLedCount     = "rgb_count";    // uint8_t, LEDs actually attached
constexpr const char* kNvsRgbMaxCurrentA  = "rgb_max_a";    // float A, 0 = no limit

// LED and probe pins are board specific.
#if defined(PHASMIDA_TARGET_ATOMS3_LITE)
// ATOM S3 Lite target (headless):
// - Built-in RGB indicator LED is used as the "bottom" strip replacement.
// - The single Grove port (G2 = SDA, G1 = SCL) is the I2C bus for ENV / DLight
//   units (several via a passive Unit Hub).
// - External RGB chain and soil moisture use the bottom pin header
//   (G5/G6/G7/G8/G38/G39), since they cannot share the Grove I2C lines.
constexpr uint8_t  kM5Go3BottomLedPin   = 35;
constexpr uint8_t  kM5Go3BottomLedCount = 1;

constexpr uint8_t  kRgbUnitLedPin       = 5;   // header G5 (Grove G2 is I2C SDA)
constexpr uint8_t  kRgbUnitLedCount     = 60;

constexpr uint8_t kSoilMoistureAnalogPin   = 8;
constexpr uint8_t kSoilMoistureDigitalPin  = 7;

#if defined(PHASMIDA_ATOM_PORTABC)
// Seated on the Atomic PortABC base (A130): PORT.B = G7/G8 (soil, as above),
// PORT.C = yellow G5 / white G6. Relay units take their signal on the yellow
// wire, so the relay and the RGB chain share G5 and PORT.C becomes a runtime
// accessory port exactly like CoreS3 PORT.C (see kHasAccessoryPort). I2C moves
// to PORT.A, see below.
constexpr int8_t   kHeaterRelayPin      = 5;
#else
// Heater relay (M5Stack Mini 3A Relay Unit) — signal on header G6.
constexpr int8_t   kHeaterRelayPin      = 6;
#endif
#else
// CoreS3 + M5GO3 Bottom defaults.
constexpr uint8_t  kM5Go3BottomLedPin   = 5;   // M5-Bus RGB signal → CoreS3 GPIO5
constexpr uint8_t  kM5Go3BottomLedCount = 10;

// External RGB chain on PORT.C (G17/G18); data on G17.
// This value is treated as the maximum addressed chain length so the same
// firmware works with both short RGB Unit chains and longer NeoPixel strips.
// Extra addressed pixels are ignored when fewer LEDs are physically connected.
constexpr uint8_t  kRgbUnitLedPin       = 17;  // PORT.C data → CoreS3 G17
constexpr uint8_t  kRgbUnitLedCount     = 60;  // max addressed external chain length

// Soil Moisture probe — M5Stack Unit Earth on CoreS3 PORT.B
constexpr uint8_t kSoilMoistureAnalogPin   = 8;   // PORT.B AOUT (Analog Output, white wire) -> G8
constexpr uint8_t kSoilMoistureDigitalPin  = 9;   // PORT.B DOUT (Digital Output, yellow wire) -> G9

// Heater relay (Mini 3A Relay Unit) on PORT.C: yellow wire = G17, the same
// pin as the RGB chain. Which one is plugged in is a runtime setting (see
// kHasAccessoryPort below).
constexpr int8_t   kHeaterRelayPin      = 17;
#endif

// When the RGB chain and the heater relay share a pin, only one of them can be
// driven (FastLED would pull the relay signal LOW on every frame). The user
// picks the accessory (`set-accessory-port` / CoreS3 Settings); it is stored in
// NVS (kNvsAccessoryPortUse) and applied at boot. True on CoreS3 and on an
// AtomS3 Lite built for the PortABC base; targets with separate pins drive
// both and ignore the setting.
constexpr bool kHasAccessoryPort = kHeaterRelayPin == static_cast<int8_t>(kRgbUnitLedPin);

// Heater thermostat (both targets). The relay (Mini 3A Relay Unit) is
// active-high: signal HIGH closes COM–NO and powers the heater.
constexpr bool     kHeaterRelayActiveHigh = true;
// Settable threshold range; offAbove must exceed onBelow by at least the gap.
constexpr float    kHeaterMinSetpointC    = 5.0f;
constexpr float    kHeaterMaxSetpointC    = 40.0f;
constexpr float    kHeaterMinHysteresisC  = 0.5f;
// Safety cut-off: above this the relay is forced OFF in every mode, manual "on"
// included. Must stay above kHeaterMaxSetpointC.
constexpr float    kHeaterHardMaxC        = 42.0f;
// Without a temperature reading newer than this the thermostat fails safe (OFF).
constexpr uint32_t kHeaterMaxReadingAgeMs = 2UL * 60UL * 1000UL;
// Minimum time between thermostat-driven relay switches (protects the relay
// contacts from chatter). Safety cut-offs ignore it.
constexpr uint32_t kHeaterMinSwitchIntervalMs = 30000;

// Soil moisture calibration (both targets).
// Unit Earth (U019 schematic): probe sits between a 10k pull-up to 3.3V and
// GND, so AOUT is HIGH when dry and drops as conductivity rises. LM393 DOUT
// goes HIGH when AOUT is above the trim-pot threshold (= dry).
// Calibration is in millivolts (analogReadMilliVolts, eFuse-calibrated) and
// mirrors M5Stack's official UIFlow2 driver defaults
// (uiflow-micropython/m5stack/libs/unit/earth.py, EarthBase._min/_max):
//   2900 mV = probe just touching the water surface  -> 0 %
//   1630 mV = probe fully immersed                   -> 100 %
// M5 notes the response is not linear across the range.
// These are only the fallback: wet potting soil is more conductive than tap
// water (fertiliser/mineral ions) and reads BELOW 1630 mV, so a real pot
// needs its own points. They live in NVS (kNvsSoilDryMv/kNvsSoilWetMv) and are
// set at runtime via `set-config` or captured in place via `calibrate-soil`.
constexpr uint16_t kSoilMoistureDryMv  = 2900;
constexpr uint16_t kSoilMoistureWetMv  = 1630;
constexpr uint16_t kSoilMoistureMaxMv  = 3300;  // AOUT rail; upper bound for any calibration point

// I2C bus pins — board specific.
// CoreS3 PORT.A and the AtomS3 Lite Grove port use the same pins
// (M5Unified ex_i2c: SDA=G2, SCL=G1). G38/G39 on AtomS3 is the internal bus.
#if defined(PHASMIDA_ATOM_PORTABC)
// PortABC base: I2C on PORT.A (yellow G38 = SDA, white G39 = SCL). M5Unified
// claims these as the AtomS3 internal bus (empty on the Lite), so appBegin
// releases it before the probes start Wire on them.
constexpr uint8_t kI2cSda  = 38;
constexpr uint8_t kI2cScl  = 39;
constexpr bool    kReleaseInternalI2c = true;
#else
constexpr uint8_t kI2cSda  = 2;
constexpr uint8_t kI2cScl  = 1;
constexpr bool    kReleaseInternalI2c = false;
#endif

constexpr uint32_t kI2cFreq = 400000U;

// DLight probe — M5Stack Unit DLight (BH1750FVI) on I2C
constexpr uint8_t kDLightI2cAddr = 0x23;

// External RGB chain current limit (set-config rgbMaxCurrentA). Estimate model
// for WS2812B/SK6812: ~20 mA per fully driven colour channel (~60 mA white)
// plus ~1 mA quiescent per LED. Settable limit range; 0 disables the limit.
constexpr float kRgbLedChannelMa     = 20.0f;
constexpr float kRgbLedIdleMa        = 1.0f;
constexpr float kRgbMinCurrentLimitA = 0.1f;
constexpr float kRgbMaxCurrentLimitA = 10.0f;

// RGB Soft Hotplug Verification
constexpr uint32_t kRgbVerifyCooldownMs          = 3000;   // min gap between sessions
constexpr uint32_t kRgbVerifyDefaultDurationMs   = 5000;   // default durationMs
constexpr uint32_t kRgbVerifyDefaultConfirmWindowMs = 15000; // default confirmWindowMs
constexpr uint32_t kRgbVerifyPatternStepMs       = 500;    // ms per colour step in discovery pattern

// RGB offline watchdog: if the device has had no cloud connection (MQTT) and no
// light command for this long while the RGB unit is lit, blank the unit. SK6812
// LEDs latch their last colour indefinitely, so without this a device that lost
// its connection would keep showing a stale scene colour forever. The cloud
// re-sends the current scene state within one worker tick after reconnect.
// 0 disables the watchdog.
constexpr uint32_t kRgbOfflineWatchdogMs = 15UL * 60UL * 1000UL;

// Terrarium light bands for DLight status (lux)
constexpr float kTerrariumLuxLowMax = 200.0f;   // < 200 lx  = LOW  (nocna faza, sjena)
constexpr float kTerrariumLuxMedMax = 2000.0f;  // 200-2000  = MED  (opce osvjetljenje)
                                                 // > 2000 lx = HIGH (basking zona)

}  // namespace AppConfig
