#include <Arduino.h>
#include <M5Unified.h>

#include <ConfigStore.h>
#include <app_config.h>

#include <sensors/ProbeRegistry.h>
#include <sensors/Env3Probe.h>
#include <sensors/EnvProProbe.h>
#include <sensors/SoilMoistureProbe.h>
#include <sensors/DLightProbe.h>

#include <ui/BootLogScreen.h>
#include <ui/SoilMoistureScreen.h>
#include <ui/DLightScreen.h>
#include <ui/EnvSensorScreen.h>
#include <ui/EnvProScreen.h>
#include <ui/SettingsScreen.h>
#include <ui/ScreenManager.h>
#include <ui/splash_logo.h>
#include <ui/RgbVerificationScreen.h>
#include <ui/RgbLightScreen.h>

#include "../core_common/app_core.h"

// CoreS3 target: all firmware logic (WiFi, MQTT, commands, telemetry, LEDs)
// lives in core_common/app_core.cpp and is shared with the headless
// AtomS3 Lite. This file only owns the touchscreen UI and wires it in via
// AppUiHooks.

namespace {

// UI instances
BootLogScreen   g_bootLogScreen;
ScreenManager   g_screenMgr;
SettingsScreen  g_settingsScreen(g_screenMgr, g_bootLogScreen);

// Per-probe screens. Each probe owns its own instance(s) so that, in the
// multi-active model, plugging in two probes shows two independent screens.
EnvSensorScreen    g_env3BasicScreen("ENV 3");
EnvSensorScreen    g_envProBasicScreen("ENV PRO");
EnvProScreen       g_envProExtrasScreen;
SoilMoistureScreen g_soilMoistureScreen;
DLightScreen       g_dlightScreen;

// Probe drivers. Registration order + ProbeRegistry priorities give the
// carousel order: ENV III, ENV PRO, SOIL, LIGHT, then non-probe screens.
Env3Probe         g_env3Probe(&g_env3BasicScreen);
EnvProProbe       g_envProProbe(&g_envProBasicScreen, &g_envProExtrasScreen);
SoilMoistureProbe g_soilMoistureProbe(&g_soilMoistureScreen);
DLightProbe       g_dlightProbe(&g_dlightScreen);

RgbVerificationScreen g_rgbVerificationScreen;
// app_core owns LedManager / ConfigStore; the screen only keeps references.
RgbLightScreen        g_rgbLightScreen(appGetLedManager(), appGetConfigStore());

}  // namespace

void setup() {
  appRegisterProbe(&g_env3Probe);
  appRegisterProbe(&g_envProProbe);
  appRegisterProbe(&g_soilMoistureProbe);
  appRegisterProbe(&g_dlightProbe);

  AppUiHooks hooks{};

  // The Settings screen offers an on-screen WiFi reset, so don't block boot
  // with the fallback provisioning portal when the saved network is down.
  hooks.wifiFallbackPortal = false;

  hooks.onBootStart = []() {
    // Splash — 320x240 JPEG shown fullscreen for ~2.5 s before the boot log.
    M5.Display.fillScreen(0x0000);
    M5.Display.drawJpg(kSplashLogoJpg, kSplashLogoJpgLen, 0, 0);
    delay(2500);
    M5.Display.fillScreen(0x0000);

    // ScreenManager + boot screen must exist before the first boot log line.
    g_bootLogScreen.setScreenManager(&g_screenMgr);
    g_screenMgr.setBootScreen(&g_bootLogScreen);
    g_settingsScreen.setWifiConfiguredCallback([]() {
      return appGetConfigStore().hasWifiCredentials();
    });
    g_settingsScreen.setWifiResetCallback([]() {
      appRequestWifiReset("settings screen");
    });
    if (AppConfig::kHasAccessoryPort) {
      g_settingsScreen.setAccessoryPortCallbacks(
        []() { return appGetAccessoryPortUse(); },
        [](AccessoryPortUse use) { appSetAccessoryPortUse(use, "settings screen"); });
    }
  };

  hooks.onBootLogLine = [](const String& line) {
    g_bootLogScreen.pushLine(line);
  };

  hooks.onUiSetupScreens = [](ProbeRegistry& probes) {
    // Settings is always present and is the anchor before which probe screens
    // are inserted as they are detected.
    g_screenMgr.addScreen(&g_settingsScreen);

    // On-device soil calibration: SET DRY / SET WET buttons on the SOIL screen
    // capture the live level exactly like the `calibrate-soil` command.
    g_soilMoistureScreen.setCalibrateCallback([](bool wet) {
      uint16_t mv = 0;
      const char* error = nullptr;
      bool ok = appCaptureSoilCalibrationPoint(wet, mv, error);
      if (!ok) Serial.printf("Soil calibration via screen rejected: %s\n", error);
      return ok;
    });

    probes.attachUi(&g_screenMgr, &g_settingsScreen);
  };

  hooks.onSoilCalibrationChanged = [](uint16_t dryMv, uint16_t wetMv) {
    g_soilMoistureScreen.setCalibrationInfo(dryMv, wetMv);
  };

  hooks.onUiPostProbeInit = []() {
    // LED Control screen sits after all probe screens, before Settings.
    if (appRgbUnitEnabled()) {
      g_screenMgr.addScreenByPriority(&g_rgbLightScreen, 90, &g_settingsScreen);
    }

    g_rgbVerificationScreen.setConfirmCallback([]() {
      Serial.println("rgb.verify.user.confirmed");
      appOnRgbVerifyConfirm();
    });
    g_rgbVerificationScreen.setRejectCallback([]() {
      Serial.println("rgb.verify.user.rejected");
      appOnRgbVerifyReject();
    });
  };

  hooks.onRgbVerifyStart = [](const String& sessionId, uint32_t confirmWindowMs, uint32_t startMs) {
    g_rgbVerificationScreen.setSession(sessionId, confirmWindowMs, startMs);
    g_screenMgr.showTransient(&g_rgbVerificationScreen);
    Serial.printf("rgb.verify.prompt.shown %s\n", sessionId.c_str());
  };

  hooks.onRgbVerifyEnd = []() {
    g_screenMgr.dismissTransient();
  };

  hooks.onBootComplete = []() {
    // Animated transition from BootLogScreen to the first carousel screen.
    g_screenMgr.transitionFromBoot();
  };

  hooks.onLoop = []() {
    g_screenMgr.handleTouch();
    g_screenMgr.handleButtons();
    g_screenMgr.update();
  };

  appBegin(hooks);
}

void loop() {
  appUpdate();
}
