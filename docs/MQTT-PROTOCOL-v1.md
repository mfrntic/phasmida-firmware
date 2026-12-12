# Phasmida MQTT Protocol v1

Contract between device firmware and Phasmida backend.

Version: 1.0  
Status: As implemented (main branch)  
Owners: Backend + Firmware

---

## 1. Overview

Devices communicate with backend through MQTT.
Backend subscribes to uplink topics and publishes downlink commands.

Current firmware behavior:

- Transport: MQTT 3.1.1 over plain TCP
- Default endpoint: `api.phasmida.eu:1883`
- Optional TLS path: port `8883` exists, but current firmware uses `setInsecure()` (no server certificate validation)
- Payload format: UTF-8 JSON

Time semantics:

- `core_s3`: Unix epoch ms (`timestampMs`, `ts`) from `TimeSync`
- `timer_camera_f`: Unix epoch ms for `cmd/ack.ts` and `events.ts` once SNTP has synced, `millis()` before

---

## 2. Device Identity

Each device uses MAC address as primary identity.

Two MAC forms:

| Form | Example | Usage |
|------|---------|-------|
| Display | `AA:BB:CC:DD:EE:FF` | JSON payload field `macaddress` |
| Slug (lowercase hex, no separators) | `aabbccddeeff` | MQTT topic path, broker username |

Firmware uses slug in MQTT topics/username and display form in payloads.

---

## 3. Broker Authentication

Each device has its own MQTT credentials.

### Device

| Field | Value |
|------|-------|
| `username` | device slug (for example `aabbccddeeff`) |
| `password` | per-device API key |
| `clientId` | `phasmida-{slug}` |

### Backend

| Field | Value |
|------|-------|
| `username` | `phasmida` |
| `password` | `MQTT_BACKEND_PASSWORD` |
| `clientId` | `phasmida-backend-{instanceId}` |

Rules:

- Single `clientId` session behavior follows broker defaults.
- On auth failures, firmware uses reconnect backoff (see §3.2).

### 3.1 Obtaining the device key (enrollment)

The API key is **not compiled into the firmware** (`core_s3`, `atoms3_lite`,
`atoms3_lite_portabc`): one image per `fwTarget` serves every device, so images can
be published (e.g. GitHub Releases) and shipped by OTA. The device obtains its key at
runtime and keeps it in NVS, namespace `phasmida_id` (survives OTA, cleared by
`factory-reset`).

Provisioning flow:

1. The Wi-Fi setup portal (AP `Phasmida-Setup-XXXX`, password `phasmida123`,
   `http://192.168.4.1`) has a **Pairing code** field next to SSID/password. It opens
   when Wi-Fi is not configured, when there is no key in NVS (for 10 min, then the
   device runs locally and retries on the next boot), or on request (see §3.2).
   With Wi-Fi already saved the SSID may be left empty and only the code entered.
   The pairing code comes with the device's API key: creating a key in the portal
   (API keys page) also creates its device record and shows the code next to the key.
2. The code is checked while the portal is still open: the AP stays up, the station
   joins Wi-Fi (the network just entered, or the saved one), syncs the clock and
   enrolls right away. After saving, the browser moves to `http://192.168.4.1/pairing`,
   which shows *Paired* (LED solid green; the AP closes ~20 s later), *Pairing code
   refused* with the reason (the form stays open for a corrected code), *Wi-Fi
   connection failed*, or *Saved, not confirmed yet* when the server could not be
   reached (the code is kept and retried as below). The device calls the backend over HTTPS (server
   certificate validated against `include/ota_trust.h`, same as OTA downloads):

```http
POST https://api.phasmida.eu/devices/enroll
Content-Type: application/json

{ "mac": "aabbccddeeff", "pairingCode": "AB3DEFGH", "fwTarget": "core_s3", "fwVersion": "1.2.0" }
```

   `200` → `{ "deviceId", "apiKey", "mqttUsername", "boundNow" }`. The key is stored in
   NVS and used as MQTT password; username stays the MAC slug. The first enrollment
   binds the MAC (same rule as the first MQTT connect); re-enrolling from the same MAC
   (e.g. after `factory-reset`) returns the same key.
3. Errors (`{ "error": { "code", "message" } }`) and firmware reaction:

| HTTP | `code` | Firmware |
|------|--------|----------|
| 400 | `INVALID_MAC`, `INVALID_PAIRING_CODE` | code dropped, "pairing failed" shown, user re-enters it in the portal |
| 404 | `PAIRING_CODE_NOT_FOUND` | same |
| 403 | `DEVICE_NOT_ACTIVE` | same |
| 409 | `MAC_MISMATCH`, `MAC_IN_USE`, `NO_ACTIVE_API_KEY` | same |
| 429 | rate limit (10 per IP per 10 min) | retries after `Retry-After` (default 10 min, at least 60 s) |
| other / network / TLS | — | retries with backoff 30 s → 10 min |

The pairing code is kept in NVS after a successful enrollment so the device can fetch
a rotated key by itself (§3.2). The enroll URL is `PHASMIDA_ENROLL_URL`
(`include/secrets.example.h`), default `https://api.phasmida.eu/devices/enroll`.

Development fallback: a key in `include/secrets.local.h`
(`PHASMIDA_CORE_S3_DEVICE_API_KEY` etc.) is used while NVS holds no key and is copied
into NVS once the broker accepts it. A key in NVS always wins. Release/CI builds leave
it empty.

Device signalling (status LED = M5GO3 bottom bar on CoreS3, built-in LED on AtomS3;
CoreS3 also shows a notice screen with a "setup portal" button):

| State | LED |
|-------|-----|
| setup portal open | solid blue |
| just paired in the setup portal | solid green (until the portal closes) |
| enrolling / retrying / rate-limited | blinking yellow |
| no key, or pairing code rejected | blinking red |
| broker refuses the stored key | blinking magenta |

### 3.2 Rejected credentials

When the broker refuses CONNECT with CONNACK 4/5 four times in a row, the firmware:

- reports "device key refused" (LED magenta, CoreS3 notice screen),
- tries one re-enrollment with the stored pairing code (picks up a rotated key; if the
  backend returns the same key the problem is elsewhere, e.g. MAC binding or a revoked
  device),
- keeps the key but slows MQTT retries to one per 15 min instead of looping.

The user re-enters the pairing code in the setup portal: CoreS3 via the notice
screen button, AtomS3 by holding the button 5 s while the LED blinks red/magenta (in
that state the hold keeps the saved Wi-Fi; otherwise it still means "Wi-Fi reset").
A code entered while a key exists replaces the key after a successful enrollment;
leaving the field empty keeps it.

### 3.3 Migration from compiled-in keys

Devices running firmware from before enrollment have their key only in the image.
They need **one USB flash** of enrollment-capable firmware, then either:

- the pairing code entered once in the setup portal, or
- a development build with their key still in `secrets.local.h` (the key is copied to
  NVS on the first accepted connect).

An OTA of a keyless image onto a device running older firmware finds no key in NVS,
never reaches the broker and rolls back to the old image after the 180 s confirmation
window (the setup portal is skipped for unconfirmed OTA images for this reason).

---

## 4. Topic Structure

All topics use prefix `phasmida/{slug}/`.

### Uplink (device -> backend)

| Topic | Purpose | QoS | Retained |
|------|---------|-----|----------|
| `phasmida/{slug}/telemetry` | Sensor readings | 1 | no |
| `phasmida/{slug}/status` | Online/offline lifecycle | 1 | yes |
| `phasmida/{slug}/events` | Discrete events/errors | 1 | no |
| `phasmida/{slug}/cmd/ack` | Command execution ACK | 1 | no |

### Downlink (backend -> device)

| Topic | Purpose | QoS | Retained |
|------|---------|-----|----------|
| `phasmida/{slug}/cmd` | Commands | 1 | no |

Devices should subscribe to `phasmida/{slug}/cmd` after MQTT connect.

---

## 5. Telemetry Payload

Topic: `phasmida/{slug}/telemetry`  
QoS: 1  
Retained: no

Example:

```json
{
  "apiVersion": 1,
  "msgId": "01HXYZK4F7Z3M9N2P0R5S8T1V4",
  "macaddress": "AA:BB:CC:DD:EE:FF",
  "sensorType": "env-pro",
  "timestampMs": 1735000000000,
  "measurements": [
    { "metric": "temperature", "value": 23.4, "unit": "C" },
    { "metric": "humidity", "value": 51.2, "unit": "percent" }
  ]
}
```

Notes:

- `apiVersion` is `1`
- `msgId` is firmware-generated unique ID
- one payload should not contain duplicated `metric` names
- multi-probe devices publish separate telemetry payloads per probe

---

## 6. Status Payload (LWT)

Topic: `phasmida/{slug}/status`  
QoS: 1  
Retained: yes

Online example:

```json
{
  "state": "online",
  "ts": 1735000000000,
  "fwVersion": "1.0.3",
  "fwTarget": "core_s3",
  "fwBuild": "1.0.3+g92f958c",
  "ip": "192.168.1.42"
}
```

Firmware identity fields (online status only, all targets):

| Field | Meaning |
|------|---------|
| `fwVersion` | `X.Y.Z` for a release build (clean checkout of git tag `vX.Y.Z`, camera: `camera-vX.Y.Z`), `X.Y.Z-dev` otherwise |
| `fwTarget` | PlatformIO environment the image was built from: `core_s3`, `atoms3_lite`, `atoms3_lite_portabc`, `timer_camera_f` |
| `fwBuild` | `fwVersion` + git hash, e.g. `1.1.0-dev+g92f958c.dirty`; display only |

Backend must select firmware images by `fwTarget`, not by `deviceType`: `atoms3_lite` and `atoms3_lite_portabc` share `deviceType: "atoms3_lite"` but need different images. Values are generated at build time by `tools/fw_version.py`. See `spec-ota-firmware-update.md`.

LWT payload (set at MQTT connect):

```json
{
  "state": "offline",
  "ts": 0,
  "reason": "unexpected"
}
```

Target-specific behavior:

- `core_s3` publishes online status and 5-minute heartbeats
- `timer_camera_f` publishes online status (with firmware identity and `streamEnabled`) on every MQTT connect, but no periodic heartbeats

---

## 7. Events Payload

Topic: `phasmida/{slug}/events`  
QoS: 1  
Retained: no

Example:

```json
{
  "apiVersion": 1,
  "msgId": "01HXYZK5G8A4N1P2Q5R7S9T0V3",
  "macaddress": "AA:BB:CC:DD:EE:FF",
  "ts": 1735000000000,
  "type": "sensor-error",
  "severity": "warning",
  "message": "DHT22 read timeout",
  "details": { "attempts": 3 }
}
```

---

## 8. Commands (Downlink)

Topic: `phasmida/{slug}/cmd`  
QoS: 1  
Retained: no

Command envelope example:

```json
{
  "cmdId": "01HXYZK6H9B5O2Q3R6S8T0U1V4",
  "type": "reboot",
  "params": {},
  "issuedAt": 1735000000000,
  "ttlMs": 30000
}
```

Envelope notes:

- `cmdId` and `type` are required
- `core_s3` and `atoms3_lite`: `issuedAt` and `ttlMs` enable expiry enforcement when both are present
- manual/test publishes may omit both `issuedAt` and `ttlMs`; firmware accepts them as non-expiring commands
- sending only one of `issuedAt` / `ttlMs`, or sending zero values, is rejected with `invalid_timing`
- `timer_camera_f`: same pairing rule (`invalid_timing`); expiry is enforced once the clock is SNTP-synced, commands received before that are accepted

### Implemented commands by target

| Command | `core_s3` | `timer_camera_f` |
|---------|-----------|------------------|
| `request-telemetry` | yes | no |
| `reboot` | yes | no |
| `set-config` | yes | no |
| `calibrate-soil` | yes | no |
| `set-timezone` | yes | no |
| `set-led` | yes | no |
| `set-light` | yes | no |
| `force-light-on` | yes | no |
| `start-rgb-verification` | yes | no |
| `factory-reset` (also clears the device key, §3.1) | yes | no |
| `firmware-update` | yes, when built with a signing key | yes, when built with a signing key |
| `stream-stop` | no | yes |
| `stream-start` | no | yes |
| `set-camera-quality` | no | yes |
| `set-camera-orientation` | no | yes |

### `set-config`

All params optional; omitted values keep their current setting. Persisted in NVS.

| Param | Type | Notes |
|-------|------|-------|
| `telemetryIntervalMs` | uint32 | clamped to >= 5000; probe sampling follows it (capped at 30 s) |
| `soilDryMv` | uint16 | Unit Earth AOUT level mapped to 0 % (bone-dry soil) |
| `soilWetMv` | uint16 | Unit Earth AOUT level mapped to 100 % (freshly watered soil) |
| `rgbLedCount` | int | LEDs actually attached to the external RGB chain, 1–60 (default 60) |
| `rgbMaxCurrentA` | number | current limit for the RGB chain in amperes, `0` = no limit (default), otherwise 0.1–10 |

Soil pair must satisfy `0 < soilWetMv < soilDryMv <= 3300`, otherwise `rejected` / `invalid_soil_calibration` and nothing changes. Defaults (M5 water-based): dry 2900, wet 1630. Other rejections: `invalid_rgb_led_count`, `invalid_rgb_max_current`. A rejected command changes nothing. Ack `result`: `{ "telemetryIntervalMs", "soilDryMv", "soilWetMv", "rgbLedCount", "rgbMaxCurrentA" }`.

**RGB LED count and current limit.** WS2812/SK6812 chains give no feedback, so the device cannot tell how many LEDs are attached; `rgbLedCount` says so. Only that many LEDs are lit (the rest of the 60 addressed are sent black). The current is not measured: the device estimates it from the colour it sends (~20 mA per fully driven channel, ~60 mA per LED at full white, plus ~1 mA idle per LED) and, when the estimate exceeds `rgbMaxCurrentA`, dims the whole chain just enough to stay under it. Set the limit with some margin below what the supply and wiring can carry (e.g. 2.5 for a 3 A USB-C supply on Unit TypeC2Grove); for a chain powered from the device itself, keep it low (e.g. 0.5). A changed value re-renders the current light immediately and triggers a status publish.

The status `led` object then also carries `ledCount`, `maxCurrentA`, `estimatedCurrentA` (estimate for the current frame, after limiting) and `currentLimited` (true when the limit dimmed it); omitted on devices where the RGB chain is not enabled.

### `calibrate-soil`

Captures the live Unit Earth AOUT level as one calibration point, in place — no need to know the mV value. Persisted in NVS.

| `params.point` | Meaning |
|----------------|---------|
| `"wet"` | current level becomes 100 % — send right after a thorough watering, once the reading has settled (~2 min) |
| `"dry"` | current level becomes 0 % — send when the pot is bone dry |
| `"reset"` | back to the compile-time defaults (2900 / 1630 mV) |

Rejections: `invalid_point`, `probe_not_present`, `invalid_soil_calibration` (captured point would put wet at/above dry). Ack `result`: `{ "point", "soilDryMv", "soilWetMv" }`.

The `soil-moisture` telemetry reports `soilMoisture` (percent, relative to these two points, clamped 0–100), `soilMoistureRaw` and `soilMoistureDry` (trim-pot comparator). The percent is a conductivity index for that pot, not volumetric water content.

Unknown command handling:

- status: `rejected`
- error code: `unsupported_command`

Reserved (not implemented):

- `firmware-update`

---

### `firmware-update`

Remote firmware update. Full contract (params, rejection codes, `ota-progress` /
`ota-result` events, rollback, security) in `spec-ota-firmware-update.md`.
While an update runs, `reboot` and `factory-reset` are rejected with `ota_in_progress`.

## 9. Command ACK

Topic: `phasmida/{slug}/cmd/ack`  
QoS: 1  
Retained: no

Example:

```json
{
  "cmdId": "01HXYZK6H9B5O2Q3R6S8T0U1V4",
  "status": "ok",
  "ts": 1735000000000,
  "result": {
    "requested": { "jpegQuality": 12, "frameSize": 13 },
    "status": "accepted_for_reinit",
    "appliedAt": 1735000000000
  }
}
```

Status values:

- `ok`
- `error`
- `rejected`
- `expired` (`core_s3` command TTL path)

Time field `ts`:

- `core_s3`: Unix epoch ms
- `timer_camera_f`: Unix epoch ms once synced, `millis()` before

---

## 10. Connect and Reconnect

CONNECT parameters (implemented):

- `clientId = phasmida-{slug}`
- `username = {slug}`
- `password = api_key`
- `keepAlive = 60`
- will payload on status topic

Reconnect strategy in firmware:

- exponential backoff with jitter
- auth failures use delayed reconnect start; repeated refusals → §3.2
- no CONNECT is attempted while the device has no key (§3.1)

---

## 11. Idempotency and Deduplication

QoS 1 is at-least-once.

| Direction | Dedup owner | Key |
|-----------|-------------|-----|
| Telemetry | Backend | `(device_id, msgId)` |
| Events | Backend | `(device_id, msgId)` |
| Commands | Firmware | `cmdId` |
| ACK | Backend | `cmdId` |

Current target-specific duplicate handling:

- `core_s3`: duplicate command is re-ACKed with `status: ok`
- `timer_camera_f`: duplicate command is ignored without ACK resend

---

## 12. Limits

| Limit | Value |
|------|-------|
| Max telemetry payload | 8 KB |
| Max status/events/ack payload | 2 KB |
| Min telemetry interval | 5 s |
| Default telemetry interval | 60 s |

---

## 13. Versioning

- Current protocol: v1
- Non-breaking changes can stay in v1
- Breaking changes require a versioned migration path

---

## 14. Security (Current Firmware State)

- Default firmware transport is plain TCP on port `1883`
- TLS path on `8883` exists, but current implementation does not validate certificates
- Device auth is username/password per device; the key is enrolled at runtime over
  HTTPS with certificate validation and kept in NVS, never in the image (§3.1)
- mTLS is not implemented
- `firmware-update` does not rely on MQTT security: every command carries an ECDSA
  signature over target, version, size and SHA-256 that the device checks against a
  compiled-in public key, and https downloads validate the server certificate
  (`spec-ota-firmware-update.md` §7)

---

## 15. Example Connection (Current Runtime)

```text
client.connect({
  protocol: "mqtt",
  host: "api.phasmida.eu",
  port: 1883,
  clientId: "phasmida-aabbccddeeff",
  username: "aabbccddeeff",
  password: "<api_key>",
  keepAlive: 60,
  cleanSession: true,
  will: {
    topic: "phasmida/aabbccddeeff/status",
    qos: 1,
    retain: true,
    payload: '{"state":"offline","ts":0,"reason":"unexpected"}'
  }
})
```

---

## 16. Broker Auth Model

Broker uses HTTP-backed auth/ACL checks (mosquitto-go-auth + backend API).

At a high level:

- CONNECT checks device credentials
- publish/subscribe checks ACL per username/topic
- backend user `phasmida` has wildcard operational permissions

---

## 17. Open Items

- strict TLS certificate validation in firmware
- mTLS per device
- OTA command path (`firmware-update`)
- stronger runtime parity between `core_s3` and `timer_camera_f` command envelope handling
