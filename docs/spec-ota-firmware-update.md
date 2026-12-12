---
title: "Remote Firmware Update (OTA) — Specification"
version: "0.1"
date: "2026-12-11"
status: "draft"
author: "Firmware Team"
relates-to:
  - "MQTT-PROTOCOL-v1.md"
---

# Remote Firmware Update (OTA) — Specification

## Overview

Operators start a firmware update for one or more devices from the Phasmida portal.
The backend sends a `firmware-update` command over MQTT; the device downloads the
image over HTTPS, verifies it, writes it to the inactive OTA slot, reboots into it and
confirms itself only after it reaches the backend again. A new image that cannot
reach the backend is rolled back automatically by the bootloader.

This closes the open item "OTA command path (`firmware-update`)" in
`MQTT-PROTOCOL-v1.md` §17.

Design principles:

- **MQTT is the trigger, HTTPS is the transport.** The image (~1.3 MB) never goes
  through MQTT.
- **One binary per build target.** The device states its target; the backend never
  sends an image built for another target.
- **Nothing unsigned is installed.** Integrity (SHA-256) and authenticity (signature)
  are checked before the new slot is made bootable.
- **Every update can be undone without physical access.** Rollback is automatic.

---

## 1. Targets and priority

Each PlatformIO environment produces a different binary. The environment name is the
**firmware target** (`fwTarget`) and is the key used everywhere in this spec.

| Priority | `fwTarget` | Hardware | Flash | Partition table | OTA slot size | Status |
|---|---|---|---|---|---|---|
| P1 | `core_s3` | M5Stack CoreS3 | 16 MB | `default_16MB.csv` | 6.25 MB | ready, no partition change |
| P1 | `atoms3_lite` | AtomS3 Lite | 8 MB | `default_8MB.csv` | 3.25 MB | ready, no partition change |
| P1 | `atoms3_lite_portabc` | AtomS3 Lite on Atomic PortABC base | 8 MB | `default_8MB.csv` | 3.25 MB | ready, no partition change |
| P2 | `timer_camera_f` | Timer Camera F | 4 MB | `min_spiffs.csv` | 1.875 MB | ready after one USB flash, see §10 |

`atoms3_lite` and `atoms3_lite_portabc` run on identical hardware but are **not**
interchangeable: installing the wrong one silently remaps the ports. The backend must
match on `fwTarget`, never on hardware model.

P1 targets share `src/core_common/` and get OTA in the same change. The camera
(`src/timer_camera/`) follows in a later phase.

---

## 2. End-to-end flow

```
Portal ──► Backend ──MQTT cmd "firmware-update"──► Device
                                                     │ 1. validate, ACK "ok" (accepted)
                                                     │ 2. events: ota-progress "downloading"
  Firmware storage (HTTPS) ◄──── GET image ──────────┘ 3. stream into inactive slot
                                                       4. verify SHA-256 + signature
                                                       5. actuators safe, set boot slot, reboot
                                                       6. new image boots in "pending verify"
                                                       7. MQTT connect OK → mark valid
                                                       8. status online, new fwVersion
                                                          events: ota-result "success"

 Failure before step 5  → old image keeps running, ota-result "failed"
 Failure after step 5   → no valid mark within the window → reboot → bootloader
                          rolls back → old image reports ota-result "rolled-back"
```

---

## 3. Device identity in `status`

The `online` status payload (§6 of the protocol) gains two fields:

```json
{
  "state": "online",
  "ts": 1735000000000,
  "fwVersion": "1.1.0",
  "fwTarget": "atoms3_lite_portabc",
  "fwBuild": "1.1.0+g92f958c",
  "ip": "192.168.1.42"
}
```

| Field | Meaning |
|---|---|
| `fwVersion` | Semantic version, `MAJOR.MINOR.PATCH`. Used for comparisons. |
| `fwTarget` | PlatformIO environment name the image was built from. |
| `fwBuild` | Free-form build identifier (version + git hash). Display only. |

Build changes:

- `fwVersion` / `fwBuild` are generated at build time by `tools/fw_version.py`
  (PlatformIO `pre:` script) from the nearest git tag instead of a hard-coded string.
  Tag namespaces: `vX.Y.Z` for `core_s3` / `atoms3_lite*`, `camera-vX.Y.Z` for
  `timer_camera_f`. Only a clean checkout of the tag reports `X.Y.Z`; anything else
  reports `X.Y.Z-dev`. With no tag at all, the fallback in `app_config.h` /
  `camera_config.h` is used (`1.0.0-dev` / `1.3.0-dev`).
- `fwTarget` is the PlatformIO env name, taken from `PIOENV` by the same script (no
  per-env flag to maintain).

The backend keeps the last reported `fwVersion` / `fwTarget` per device; the portal
uses them to offer only matching releases.

---

## 4. Command `firmware-update`

Topic: `phasmida/{slug}/cmd`, QoS 1, standard envelope (protocol §8).

```json
{
  "cmdId": "01JOTA8D2Y8AP9R5B7M4QW",
  "type": "firmware-update",
  "issuedAt": 1735000000000,
  "ttlMs": 300000,
  "params": {
    "fwTarget": "atoms3_lite_portabc",
    "version": "1.1.0",
    "url": "https://fw.phasmida.eu/atoms3_lite_portabc/1.1.0/firmware.bin",
    "size": 1330688,
    "sha256": "9f2c…e41a",
    "signature": "MEUCIQ…",
    "force": false
  }
}
```

| Param | Type | Required | Description |
|---|---|---|---|
| `fwTarget` | string | yes | Must equal the device's own `fwTarget`. |
| `version` | string | yes | Version of the image. |
| `url` | string | yes | `https://` only. Max 256 chars. |
| `size` | integer | yes | Exact image size in bytes. Must fit the OTA slot. |
| `sha256` | string | yes | Lowercase hex, 64 chars, over the whole image. |
| `signature` | string | yes | Base64 DER ECDSA P-256 / SHA-256 signature over the manifest `phasmida-ota-v1\|<fwTarget>\|<version>\|<size>\|<sha256>` (see §7). |
| `force` | bool | no | `true` allows installing the same or a lower version (downgrade / reinstall). Default `false`. |

`ttlMs` covers delivery only: the device checks it on arrival, not during the
download. Recommended `300000` (5 min) so an update queued for an offline device does
not start hours later.

### 4.1 Validation and ACK

The device validates before touching flash and answers on `cmd/ack` (protocol §9).

Accepted:

```json
{ "cmdId": "01JOTA…", "status": "ok", "ts": 1735000000000,
  "result": { "state": "accepted", "fromVersion": "1.0.3", "toVersion": "1.1.0" } }
```

Rejected — `status: "rejected"`, `error.code` (with a human-readable `error.message`,
as for every other command) one of:

| `error.code` | When |
|---|---|
| `target_mismatch` | `params.fwTarget` ≠ device `fwTarget` |
| `not_newer` | `version` ≤ running version and `force` is not `true` |
| `invalid_params` | missing/malformed field, non-`https` URL, bad hex/base64 |
| `too_large` | `size` > inactive OTA slot size |
| `busy` | an update is already running |
| `pending_verify` | device is itself running an unconfirmed image (§6) |
| `low_memory` | not enough free heap for TLS + download buffers |
| `ota_disabled` | no signing public key compiled into this build (§7) |
| `signature_missing` | `params.signature` absent or empty |
| `signature_invalid` | signature does not verify against any compiled-in key |
| `signing_key_invalid` | compiled-in key(s) could not be parsed (build error) |
| `clock_not_synced` | `https` URL but the clock is not NTP-synced yet (certificate validity needs it) |
| `task_failed` | the download task could not be created |

The ACK means *accepted*, not *installed*. The outcome arrives as events (§5) and as
the new `fwVersion` in `status`.

### 4.2 Duplicates

Dedup by `cmdId` as for other commands. A duplicate of the running update is re-ACKed
with `state: "accepted"` and does not start a second download.

---

## 5. Progress and result events

Topic: `phasmida/{slug}/events`, standard event envelope (protocol §7).

### `ota-progress`

```json
{
  "apiVersion": 1, "msgId": "…", "macaddress": "AA:BB:CC:DD:EE:FF",
  "ts": 1735000000000,
  "type": "ota-progress", "severity": "info",
  "message": "downloading",
  "details": { "cmdId": "01JOTA…", "phase": "downloading", "percent": 40,
               "bytes": 532275, "total": 1330688 }
}
```

`phase`: `downloading` → `verifying` → `rebooting`.
`percent` is sent at most every 10 % and at most once every 2 s.

### `ota-result`

```json
{
  "type": "ota-result", "severity": "info",
  "message": "success",
  "details": { "cmdId": "01JOTA…", "result": "success",
               "fromVersion": "1.0.3", "toVersion": "1.1.0", "durationMs": 48210 }
}
```

| `result` | Sent by | Severity |
|---|---|---|
| `success` | **new** image, after it marked itself valid | info |
| `failed` | **old** image, update stopped before reboot | error |
| `rolled-back` | **old** image, after the bootloader reverted a new image that never confirmed | error |

For `failed`, `details.error` is one of: `download_http_<code>`, `download_connect`,
`download_timeout`, `tls_error`, `size_mismatch`, `sha256_mismatch`, `image_invalid`
(ESP-IDF image check failed), `set_boot_failed`, `signature_invalid`, `flash_write`,
`low_memory`, `aborted`.

To report `success` / `rolled-back` after the reboot, the device stores the pending
update (`cmdId`, `fromVersion`, `toVersion`, start time) in NVS before rebooting and
publishes the result after the next MQTT connect, then clears it.

---

## 6. Rollback (boot confirmation)

The ESP32 bootloader supports app rollback. A freshly written slot boots in the
`ESP_OTA_IMG_PENDING_VERIFY` state; if the app does not mark it valid and reboots, the
bootloader goes back to the previous slot.

Firmware rules:

1. Override Arduino-ESP32's weak `bool verifyRollbackLater()` to return `true`, so the
   core does not auto-confirm the image at startup.
2. On boot, if the running image is `PENDING_VERIFY`, start a **confirmation window**
   of **180 s**.
3. Mark the image valid (`esp_ota_mark_app_valid_cancel_rollback()`) when the first
   MQTT connect succeeds and `status: online` is published.
4. If the window ends first, call `esp_ota_mark_app_invalid_rollback_and_reboot()`.
5. A crash/watchdog reset during the window also reverts (bootloader behaviour).

Network outage risk: if Wi-Fi or the broker is down when the new image boots, it rolls
back even though it may be fine. This is intended — a device stays on a version that
is known to reach the backend. The portal shows it as `rolled-back`; the operator can
retry.

The Arduino-ESP32 2.0.17 SDK used by all P1 targets is built with
`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y` and its core exposes the weak
`verifyRollbackLater()` hook, so no custom bootloader is needed. This still has to be
confirmed on hardware (§11, acceptance test 4). If a target turns out not to roll back,
the fallback is an app-level boot counter in NVS that switches the boot partition back
after 3 failed boots.

Implementation (phase 3):

- `verifyRollbackLater()` returns `true` (`OtaUpdater.cpp`).
- Before rebooting into the new image the old image stores `cmdId`, versions, download
  duration and the target slot label in NVS namespace `phasmida_ota` (kept across
  `factory-reset`).
- At boot `OtaService::begin()` compares the record's slot with the running partition:
  same slot → new image runs, `success` is published after it confirms itself;
  slot equals `esp_ota_get_last_invalid_partition()` → `rolled-back` (with
  `runningVersion`); otherwise the record is stale (e.g. USB reflash) and dropped.
- The record is cleared only after the result event was published.
- While the image is unconfirmed, `firmware-update` is rejected with `pending_verify`.

Known edge cases:

- Any restart during the window — power cut, Wi-Fi reset from the screen, accessory
  port change, provisioning portal that reboots — rolls back to the old image.
- A Wi-Fi or broker outage longer than the window after an update rolls back a good
  image; the operator retries.
- Updating a device whose firmware predates enrollment (key compiled in, nothing in
  NVS) with a keyless image: the new image has no key, never reaches the broker and
  rolls back after the window. Such devices need one USB flash of enrollment-capable
  firmware first (`MQTT-PROTOCOL-v1.md` §3.3). An unconfirmed image never opens the
  setup portal, so it cannot block past the window.
- Updating *from* a phase 2 image: it writes no record, so the new image sends no
  `ota-result`; the backend sees the new `fwVersion` in `status`.

---

## 7. Security

Current state (protocol §14): MQTT on plain TCP, TLS without certificate validation.
Remote flashing raises the stakes: anyone able to publish on `phasmida/+/cmd` could
otherwise install arbitrary code. The update path therefore must not trust MQTT or the
download server on their own.

Required for this feature:

| # | Control | Protects against |
|---|---|---|
| S1 | **Signed manifests.** CI signs `phasmida-ota-v1\|<fwTarget>\|<version>\|<size>\|<sha256>` with an ECDSA P-256 private key kept outside the repo (CI secret / backend KMS). The public key is compiled into the firmware. The device verifies the signature against the command's own fields **before downloading** (mbedTLS), so target, version, size and hash are all authenticated. | forged command, compromised storage or broker, a signed image relabelled as another target/version |
| S2 | **SHA-256 check** of the written image against the signed `params.sha256` before the slot is made bootable. | corrupted or substituted download |
| S3 | **HTTPS with certificate validation** for the download against the root(s) in `include/ota_trust.h` (default ISRG Root X1, overridable with `PHASMIDA_OTA_CA_PEM`). Requires an NTP-synced clock. No `setInsecure()` on this path. | tampering in transit, leaking which devices update |
| S4 | **Broker ACL:** only the backend user may publish to `phasmida/+/cmd`; devices may only subscribe to their own `cmd`. | other devices or clients sending commands |
| S5 | **Downgrade guard:** `not_newer` unless `force: true`; the portal requires an explicit confirmation for `force`. | replaying an old, vulnerable signed image |

S1 alone is enough to stop installation of foreign code; S3–S5 reduce exposure and
should land together.

Key handling (`tools/ota_sign.py`, uses the `openssl` CLI):

- `keygen --key <path>` creates the private key **outside the repository** (e.g.
  `%USERPROFILE%/.phasmida/ota_signing_key.pem`; `*signing_key*.pem` is gitignored) and
  prints the public key as a `PHASMIDA_OTA_PUBKEY_PEM` line.
- The public key goes into `include/secrets.local.h`: this is a public repository, so
  each fleet operator builds with their own key. Device API keys are no longer part
  of the image: devices enroll at runtime with their pairing code and keep the key in
  NVS (`MQTT-PROTOCOL-v1.md` §3.1), so one signed image per `fwTarget` serves every
  device and can be published. Release builds must leave the
  `PHASMIDA_*_DEVICE_API_KEY` macros empty. Without a key
  the build rejects every update (`ota_disabled`).
- `sign` (or `tools/ota_send.py --key`) signs a manifest; CI passes the private key via
  the `OTA_SIGNING_KEY` environment variable / secret.
- Key rotation: `PHASMIDA_OTA_PUBKEY2_PEM` is a second slot. Ship an image trusting old
  and new key (signed with the old one), then sign later releases with the new key.

S4 (broker ACL) and CI signing on release tags are configured outside this repository
(broker / backend / CI); the firmware side does not depend on them.

---

## 8. Device behaviour during the update

- **One at a time.** While downloading, other commands are processed normally except a
  second `firmware-update` (`busy`), `factory-reset` and `reboot` (both `rejected`
  with reason `ota_in_progress`).
- **Telemetry** may pause during the download; it is not required to continue.
- **Screen (CoreS3):** show an "Updating firmware… NN %" overlay; no user input needed.
  AtomS3: LED pattern (e.g. slow blue pulse) during download.
- **Actuators to safe state before reboot:** heater relay off, RGB off. The heater
  resumes from its persisted settings after boot, as on any reboot. During the
  download the heater keeps regulating.
- **Download:** stream with `HTTPClient` into `Update` in chunks; no full image in RAM.
  Read timeout 15 s; overall limit 5 min; on any failure call `Update.abort()` and
  report `failed`.
- **Watchdog:** the download loop must yield / feed the task watchdog.
- **Power loss** during download: the old slot is untouched, device boots the old
  image. If an update record exists in NVS but the running image is the old one and
  was never switched, report `failed` with `aborted`.

---

## 9. Backend and portal

### Release registry

Table `firmware_releases`:

| Column | Notes |
|---|---|
| `fw_target` | `core_s3`, `atoms3_lite`, `atoms3_lite_portabc`, `timer_camera_f` |
| `version` | unique per target |
| `url`, `size`, `sha256`, `signature` | filled by CI |
| `channel` | `dev` / `beta` / `stable` |
| `notes` | changelog |
| `created_at`, `revoked` | revoked releases cannot be sent |

Images are hosted by the API itself: Firmware → Add release → Upload .bin sends the
image to `POST /admin/firmware/releases/upload`. The API computes size and SHA-256,
checks the signature, stores the image in MongoDB (GridFS bucket `firmware_images`) and
serves it publicly at `https://api.phasmida.eu/firmware/images/<id>/<target>-<version>.bin`
(plain GET with `Content-Length`; a revoked release returns 410). That origin uses a
Let's Encrypt certificate, so the ISRG Root X1 the firmware trusts (`include/ota_trust.h`)
covers it. An image hosted elsewhere can still be registered by URL.

Release procedure (manual today, the same steps a CI job on a git tag would run):

1. Tag the commit (`v1.1.0`, or `camera-v1.1.0` for the camera) and build with empty
   device API keys in `secrets.local.h` and without `PHASMIDA_OTA_DEV`.
2. The build signs itself: `tools/ota_release.py` (post-build script) writes
   `.pio/build/<env>/firmware.ota.json` (`fwTarget`, `version`, `size`, `sha256`,
   `signature`) when the version is a clean release tag, `PHASMIDA_OTA_DEV` is off, no
   device API key from `secrets.local.h` is in the image, and a private key is found
   (`OTA_SIGNING_KEY_FILE`, `OTA_SIGNING_KEY` PEM text, or
   `%USERPROFILE%/.phasmida/ota_signing_key.pem`). Otherwise it prints why it did not
   sign and leaves no JSON. Manual signing still works with `tools/ota_sign.py sign`.
3. Portal → Firmware → Add release → Upload .bin: choose `firmware.bin` and
   `firmware.ota.json` (fills target, version and signature, and checks size and SHA-256
   against the chosen image); then Roll out.

### Rollout

Table `firmware_rollouts`: release, selection (single device / list / group / all of a
target), batch size, state per device
(`queued → sent → accepted → downloading → success | failed | rolled-back | timeout`).

Rules:

- Send only to devices that are online and whose last `fwTarget` matches.
- Batches: e.g. 1 device → 10 % → 100 %; stop automatically if more than N % of a batch
  ends in `failed` / `rolled-back`.
- Per-device timeout: if neither `success` nor `failed` arrives within 10 min after
  `accepted`, mark `timeout`.
- Offline devices stay `queued` and get the command when they next come online
  (fresh `cmdId`, fresh `issuedAt`).

### Portal UI

- Device page: current `fwVersion` / `fwTarget`, "Update to …" button listing matching
  releases, live progress from `ota-progress`, history.
- Fleet view: versions per target, rollout progress, pause/stop.
- Downgrade / reinstall needs an explicit "force" confirmation.

---

## 10. Timer Camera F (P2)

Status: implemented (phase 6). The camera uses the same `OtaService` / `OtaUpdater`
code as the P1 targets (`src/shared/net/`), so command, events, signing, TLS and
rollback rules are identical. Camera-specific points:

1. **Partition table.** `default.csv` gave two 1.25 MB app slots; the image was
   1,145,157 bytes (87 %) before OTA and 1,180,953 bytes with it. The camera now uses
   `min_spiffs.csv`: two 1.875 MB slots (60 % used), 128 KB SPIFFS (unused). `nvs`,
   `otadata` and `app0` keep their offsets, so Wi-Fi and camera settings survive.
   **Each camera needs one USB flash** to get the new table; OTA cannot change it.
   A camera still on the old table rejects images over 1.25 MB with `too_large`.
2. **Command envelope.** `issuedAt` / `ttlMs` are now checked: both or neither
   (`invalid_timing` otherwise), and `expired` once the clock is synced. Before the
   first NTP sync the TTL cannot be checked and the command is accepted. Duplicates are
   still ignored without an ACK resend.
3. **Clock.** The camera now starts SNTP (`TimeSync`) after the first Wi-Fi connect;
   `cmd/ack.ts` and `events.ts` are Unix epoch ms once synced, `millis()` before.
4. **Status.** On every MQTT connect the camera publishes retained `status: online`
   with `fwVersion`, `fwTarget`, `fwBuild`, `ip` and `streamEnabled`, and
   `status: offline` with `reason: firmware-update` before rebooting into a new image.
   There is still no periodic heartbeat.
5. **Stream.** The WebSocket stream is paused when the download starts and resumed if
   the update fails; `stream-start` is rejected with `ota_in_progress` meanwhile.
6. **MQTT buffer** raised from 512 to 1024 B; a signed `firmware-update` is ~600 B.
7. **Rollback.** The confirmation window starts at boot. States that block the loop
   (Wi-Fi provisioning portal, `AUTH_FAILED` 60 s wait) delay it; a camera that never
   confirms rolls back at its next reset.

Release tags for the camera use the `camera-vX.Y.Z` namespace (§3).

---

## 11. Acceptance tests

Run on every P1 target (and later on the camera):

1. Update N → N+1 from the portal; device reports `success`, new `fwVersion`.
2. `fwTarget` mismatch (send `atoms3_lite` image to `atoms3_lite_portabc`) → `rejected`
   `target_mismatch`, flash untouched.
3. Wrong `signature` (or signed for another version/target) → `rejected`
   `signature_invalid`, nothing downloaded. Correctly signed manifest but a different
   file at the URL → `failed` `sha256_mismatch`, old image still running.
4. Image that never connects to MQTT (test build with wrong broker) → automatic
   rollback within 180 s, `rolled-back` reported by old image.
5. Power cut during download → old image boots, `failed` / `aborted`.
6. Same version without `force` → `not_newer`; with `force` → installs.
7. Expired command (`issuedAt + ttlMs` in the past) → `expired`.
8. Heater active during update → relay off before reboot, regulation resumes after.
9. Wi-Fi drop mid-download → `failed` (`download_timeout`), retry succeeds.

---

## 12. Implementation phases

| Phase | Scope | Result |
|---|---|---|
| 1 | Build metadata: `fwTarget`, generated `fwVersion`/`fwBuild`, extended `status` (P1) — **done** (`tools/fw_version.py`, `include/fw_build.h`) | Backend knows what runs where |
| 2 | `firmware-update` handler, HTTPS download, SHA-256, events, safe state (P1) — **done** (`OtaUpdater`, `tools/ota_send.py`) | Update by manual MQTT publish |
| 3 | Rollback confirmation window, NVS result reporting (P1) — **done** (`OtaBoot`, `OtaService`) | Safe against bad images |
| 4 | Signing in CI + verification on device, HTTPS cert validation, broker ACL — **firmware done** (`ota_sign.py`, signature + TLS checks); broker ACL and CI signing pending outside this repo | Safe against forged images |
| 5 | Backend registry, rollouts, portal UI | Operators update from the portal |
| 6 | Timer Camera F (§10) — **done** (shared `OtaService`, `min_spiffs.csv`) | Camera in the same flow |

Phases 1–3 can be tested end-to-end with `tools/ota_send.py`, which computes size and
SHA-256, can serve the image from the developer PC, sends the command and follows ACK,
progress and the reboot.

### Enabling OTA in a build

1. `python tools/ota_sign.py keygen --key $env:USERPROFILE/.phasmida/ota_signing_key.pem`
2. Paste the printed `#define PHASMIDA_OTA_PUBKEY_PEM ...` line into
   `include/secrets.local.h` and build.

Every build with a key accepts signed `https://` updates. Development builds
(`PHASMIDA_OTA_DEV=1`) additionally accept plain `http://` URLs, e.g. a lab server on
the LAN; the signature and SHA-256 checks are the same.

```powershell
$env:PLATFORMIO_BUILD_FLAGS="-DPHASMIDA_OTA_DEV=1"; pio run -e core_s3
python tools/ota_send.py --slug aabbccddeeff --target core_s3 --serve --force --key $env:USERPROFILE/.phasmida/ota_signing_key.pem
```

Implementation notes (phase 2):

- The download runs in its own FreeRTOS task (`OtaUpdater`); the main loop keeps MQTT
  keepalive, the heater thermostat and the UI running and publishes the events.
- The image is written with `OTA_WITH_SEQUENTIAL_WRITES` (erase as it goes) and hashed
  while streaming; `esp_ota_end()` checks the image structure, then the slot is made
  bootable. Nothing is made bootable unless both checks pass.
- `reboot`, `factory-reset`, Wi-Fi reset and accessory-port changes are refused while an
  update runs.
- `success` / `rolled-back` results come from phase 3 (§6). **Phase 4 must be complete before OTA is enabled on devices outside
the lab.**

---

## 13. Protocol changes summary

To be merged into `MQTT-PROTOCOL-v1.md` (non-breaking, stays v1):

- §6 Status: new fields `fwTarget`, `fwBuild`.
- §7 Events: new types `ota-progress`, `ota-result`.
- §8 Commands: new `firmware-update` on all targets; `reboot` and `factory-reset` may
  be rejected with `ota_in_progress`.
- §14 Security: signed-image requirement for OTA.
- §17: remove "OTA command path" from open items.

---

## 14. Open questions

- ~~Firmware storage host~~: decided, the API hosts uploaded images (§9), public URLs
  (images are signed anyway). Object storage with a CDN would need its root CA added to
  `include/ota_trust.h` first.
- Should a device ever update on its own (periodic check against a channel), or only on
  portal command? This spec covers command-only.
- Confirmation criterion: is "MQTT connected" enough, or should the new image also
  require at least one sensor reading before marking itself valid?
