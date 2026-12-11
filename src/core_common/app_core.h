#pragma once

#include <Arduino.h>
#include <functional>
#include <AccessoryPort.h>
#include <DeviceSetup.h>  // DeviceSetupState, deviceSetupNeedsUser()

// AppUiHooks — optional callbacks that the headful main.cpp fills in.
// Headless targets pass a default-constructed (empty) AppUiHooks{}.
struct AppUiHooks {
  // Called during setup(), before boot log starts — display splash screen here.
  std::function<void()> onBootStart;

  // Receives each boot log line so the headful target can push it to BootLogScreen.
  std::function<void(const String&)> onBootLogLine;

  // Called after runtime config is loaded and before probes are initialised —
  // set up ScreenManager, add SettingsScreen, call probes.attachUi() here.
  // Parameter: reference to the ProbeRegistry so the caller can call attachUi().
  std::function<void(class ProbeRegistry&)> onUiSetupScreens;

  // Called after probes.begin() completes — add the RgbLightScreen here.
  std::function<void()> onUiPostProbeInit;

  // Called at the end of setup(), after all subsystems are initialised —
  // start the screen carousel here.
  std::function<void()> onBootComplete;

  // Called every loop() iteration — handle touch, buttons, screen updates here.
  std::function<void()> onLoop;

  // Called when an RGB verification session starts — show the prompt screen.
  // Parameters: sessionId, confirmWindowMs, startMs
  std::function<void(const String&, uint32_t, uint32_t)> onRgbVerifyStart;

  // Called when an RGB verification session ends (confirmed / rejected / timeout).
  std::function<void()> onRgbVerifyEnd;

  // Called whenever the soil calibration pair changes (boot load, MQTT, UI).
  // Parameters: dryMv, wetMv
  std::function<void(uint16_t, uint16_t)> onSoilCalibrationChanged;

  // Device setup state changed. detail is a short human-readable sentence.
  std::function<void(DeviceSetupState, const String&)> onSetupStateChange;

  // When the saved WiFi network is unreachable at boot, open the provisioning
  // portal for kProvisioningFallbackPortalSec. Headless boards need this as
  // their only way back into provisioning; targets with an on-screen WiFi
  // reset can turn it off to avoid blocking boot.
  bool wifiFallbackPortal = true;
};

// Register sensor probes before calling appBegin().
// Must be called for each probe in the desired carousel order.
void appRegisterProbe(class ISensorProbe* probe);

// Main firmware entry points — call from setup() / loop() in main.cpp.
void appBegin(const AppUiHooks& hooks);
void appUpdate();

// Accessors used by the headful main.cpp to wire up screen objects.
// Returns a reference to the LedManager instance owned by app_core.
class LedManager&    appGetLedManager();
// Returns a reference to the ConfigStore instance owned by app_core.
class ConfigStore&   appGetConfigStore();

// Clears saved WiFi credentials and reboots into provisioning mode.
// `source` is only used for logging (e.g. "button", "settings screen").
void appRequestWifiReset(const char* source);

// Keeps the saved WiFi and reboots into the setup portal (pairing code field,
// optional new network). Used to (re)enter the pairing code.
void appRequestSetupPortal(const char* source);
DeviceSetupState appGetSetupState();

// Shared RGB/relay port (AppConfig::kHasAccessoryPort targets only).
AccessoryPortUse appGetAccessoryPortUse();
// Saves the choice to NVS and reboots; no-op if unchanged or not applicable.
void appSetAccessoryPortUse(AccessoryPortUse use, const char* source);
// False when the external RGB chain is not driven on this boot.
bool appRgbUnitEnabled();

// Captures the live soil AOUT level as the wet (true) or dry (false) point,
// exactly like the `calibrate-soil` MQTT command. On rejection `error` names
// the reason ("probe_not_present" / "invalid_soil_calibration").
bool appCaptureSoilCalibrationPoint(bool wet, uint16_t& capturedMv, const char*& error);

// Called by UI / button handlers to resolve a pending RGB verification.
void appOnRgbVerifyConfirm();
void appOnRgbVerifyReject();
