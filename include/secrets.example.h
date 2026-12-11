#pragma once

// Public-safe defaults for local development.
// Copy this file to include/secrets.local.h and fill private values there.
// secrets.local.h is gitignored and may override any macro below.

// ── Device API key (development fallback only) ─────────────────────────────
// Devices get their API key at runtime: the pairing code is typed into the
// Wi-Fi setup portal, the firmware exchanges it at POST /devices/enroll and
// keeps the key in NVS (docs/MQTT-PROTOCOL-v1.md §3.1). Release images, e.g.
// the ones published for OTA, MUST be built with these keys empty, otherwise
// the image carries (and leaks) one device's key.
//
// For a lab device you may still put its key here: it is used only while NVS
// holds no key, and copied into NVS once the broker accepts it. A key already
// in NVS always wins; factory-reset or the setup portal replace it.

// Backward compatibility: old name used in earlier firmware revisions.
#if !defined(PHASMIDA_CORE_DEVICE_API_KEY) && defined(PHASMIDA_APP_MQTT_API_KEY)
#define PHASMIDA_CORE_DEVICE_API_KEY PHASMIDA_APP_MQTT_API_KEY
#endif

#ifndef PHASMIDA_CORE_DEVICE_API_KEY
#define PHASMIDA_CORE_DEVICE_API_KEY ""
#endif

// Optional per-target hardcoded keys for core firmware variants.
// If omitted, both targets fall back to PHASMIDA_CORE_DEVICE_API_KEY.
#ifndef PHASMIDA_CORE_S3_DEVICE_API_KEY
#define PHASMIDA_CORE_S3_DEVICE_API_KEY PHASMIDA_CORE_DEVICE_API_KEY
#endif

#ifndef PHASMIDA_ATOMS3_LITE_DEVICE_API_KEY
#define PHASMIDA_ATOMS3_LITE_DEVICE_API_KEY PHASMIDA_CORE_DEVICE_API_KEY
#endif

#ifndef PHASMIDA_CAM_DEVICE_API_KEY
#define PHASMIDA_CAM_DEVICE_API_KEY ""
#endif

// Enrollment endpoint (POST). Override for a staging API, e.g.
//   #define PHASMIDA_ENROLL_URL "https://staging.example.com/devices/enroll"
#ifndef PHASMIDA_ENROLL_URL
#define PHASMIDA_ENROLL_URL "https://api.phasmida.eu/devices/enroll"
#endif

// Firmware update signing (docs/spec-ota-firmware-update.md §7). Public key(s)
// in PEM, as printed by `python tools/ota_sign.py keygen` / `pubkey`. Without a
// key the device rejects firmware-update with `ota_disabled`. The second slot
// is for key rotation: ship an image trusting both keys before switching.
#ifndef PHASMIDA_OTA_PUBKEY_PEM
#define PHASMIDA_OTA_PUBKEY_PEM ""
#endif

#ifndef PHASMIDA_OTA_PUBKEY2_PEM
#define PHASMIDA_OTA_PUBKEY2_PEM ""
#endif
