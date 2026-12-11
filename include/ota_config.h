#pragma once

#include <stddef.h>
#include <stdint.h>

#if __has_include("secrets.local.h")
#include "secrets.local.h"
#endif
#include "secrets.example.h"

// Remote firmware update (docs/spec-ota-firmware-update.md), shared by all
// targets.
//
// `firmware-update` is accepted only when a signing public key is compiled in
// (PHASMIDA_OTA_PUBKEY_PEM in secrets.local.h, see tools/ota_sign.py); every
// command must carry a valid signature. https downloads validate the server
// certificate against include/ota_trust.h.
// Development builds (lab only) additionally accept plain http:// URLs:
//   $env:PLATFORMIO_BUILD_FLAGS="-DPHASMIDA_OTA_DEV=1"; pio run -e core_s3
namespace OtaConfig {

constexpr bool kEnabled = sizeof(PHASMIDA_OTA_PUBKEY_PEM) > 1 ||
                          sizeof(PHASMIDA_OTA_PUBKEY2_PEM) > 1;
#if defined(PHASMIDA_OTA_DEV) && PHASMIDA_OTA_DEV
constexpr bool kAllowHttp = true;
#else
constexpr bool kAllowHttp = false;
#endif

constexpr uint32_t kHttpTimeoutMs    = 15000;                // connect / no-data timeout
constexpr uint32_t kMaxDurationMs    = 5UL * 60UL * 1000UL;  // whole download
constexpr uint32_t kMinFreeHeapBytes = 45000;                // largest free block for TLS
constexpr uint32_t kTaskStackBytes   = 12288;
constexpr uint32_t kProgressMinGapMs = 2000;
constexpr uint8_t  kProgressStepPct  = 10;
constexpr size_t   kMaxUrlLength     = 256;
// A new image must reach the MQTT broker within this window after boot or the
// previous image is restored (spec §6).
constexpr uint32_t kConfirmWindowMs  = 180000;

}  // namespace OtaConfig
