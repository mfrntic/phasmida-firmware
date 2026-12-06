# Handoff: Phasmida Cloud — heater thermostat & accessory port

Paste this into a Claude Code session opened in the `phasmida` repo
(`api/` + `web/`). It is self-contained.

---

## Prompt

Implement cloud support for the new firmware heater thermostat in the
`phasmida` repo (API in `api/`, portal in `web/`). Firmware is done
(branch `feat/heater-thermostat` in `phasmida-firmware-public`); the device
contract below is fixed — do not change it, adapt the cloud to it.

### What the device does

A terrarium heater (heat mat) is switched by a relay. The **thermostat runs on
the device**: the user sets "ON below X °C, OFF above Y °C" in the portal, the
cloud sends it once, the device stores it in NVS and keeps regulating even
without internet. The cloud never switches the relay in a loop — it only sends
configuration and shows state.

Device types:

- `atoms3_lite` — relay always available (header G6). RGB chain and relay
  coexist.
- `core_s3` — PORT.C is shared: the user must pick what is plugged in
  (`none` / `rgb` / `relay`). Default after flashing is `none` (neither works).
- `atoms3_lite` built for the Atomic PortABC base (firmware env
  `atoms3_lite_portabc`) — PORT.C is shared exactly like on CoreS3, same
  command, same status field. It still reports `deviceType: "atoms3_lite"`, so
  **decide on the presence of `accessoryPort` in status, not on device type**.

### MQTT contract (all on the existing topics `phasmida/{slug}/cmd`, `/cmd/ack`, `/status`, `/events`)

Commands use the usual envelope `{cmdId, type, issuedAt, ttlMs, params}`.

**1. `set-heater`**

```json
{ "type": "set-heater", "params": { "mode": "auto", "onBelowC": 20, "offAboveC": 25 } }
```

- `mode`: `off` (default) | `on` (manual, for testing) | `auto` (thermostat)
- all params optional; missing ones keep the device's current value
- limits: `5 <= onBelowC`, `offAboveC <= 40`, `offAboveC - onBelowC >= 0.5`
- ack `ok`, `result`:
  `{ "mode", "onBelowC", "offAboveC", "relayOn", "reason", "temperatureC" }`
  (`temperatureC` may be `null`)
- ack `rejected` error codes: `invalid_mode`, `threshold_out_of_range`,
  `invalid_hysteresis`, `heater_not_supported` (no relay enabled — on CoreS3
  the accessory port isn't set to `relay`)

**2. `set-accessory-port`** (devices that report `accessoryPort`)

```json
{ "type": "set-accessory-port", "params": { "use": "relay" } }
```

- `use`: `none` | `rgb` | `relay`
- ack `ok`, `result`: `{ "use": "relay", "rebooting": true }` — when the value
  changes the device **reboots** right after the ack (goes offline with
  status `reason: "reconfigure"`, back online in ~10–20 s)
- ack `rejected`: `invalid_use`, `not_applicable` (AtomS3 Lite wired
  directly, which drives both on separate pins)

**3. Status payload additions** (retained `/status`, sent on connect, every
5 min, and on every relay change / config change)

```json
{
  "state": "online",
  "heater": {
    "mode": "auto", "onBelowC": 20, "offAboveC": 25,
    "relayOn": true, "reason": "below-threshold", "temperatureC": 19.4
  },
  "accessoryPort": { "pin": 17, "use": "relay" }
}
```

- `heater` is present only when the device has a relay enabled
- `accessoryPort` is present only on devices with a shared port (CoreS3 and
  AtomS3 Lite on the PortABC base; `pin` 17 or 5)
- `reason`: `manual`, `below-threshold`, `above-threshold`, `in-band`
  (between thresholds, state kept), `no-sensor` (no fresh temperature → OFF),
  `hard-max` (≥ 42 °C safety cut-off → OFF), `not-evaluated`

**4. Events** on `/events` on every relay change:

```json
{ "type": "heater-on", "severity": "info", "message": "Heater switched on",
  "details": { "reason": "below-threshold", "mode": "auto", "temperatureC": 19.4 } }
```

`heater-off` likewise. Severity is `warning` when `reason` is `hard-max` or
`no-sensor`, otherwise `info`.

**5. RGB on CoreS3 when port ≠ `rgb`:** `set-light`, `force-light-on` and
`start-rgb-verification` are acked `rejected` / `rgb_not_supported`.

**6. RGB chain LED count and current limit** — two new optional `set-config`
params (persisted on the device, see `docs/MQTT-PROTOCOL-v1.md` in the
firmware repo):

- `rgbLedCount`: integer 1–60, LEDs actually attached (default 60). The chain
  gives no feedback, so the user must enter it.
- `rgbMaxCurrentA`: number in amperes, `0` = no limit (default), else 0.1–10.
  The device estimates the draw from the colour it sends and dims the chain to
  stay under the limit.
- rejections: `invalid_rgb_led_count`, `invalid_rgb_max_current`
- ack `result` now also has `rgbLedCount`, `rgbMaxCurrentA`
- status `led` gains `ledCount`, `maxCurrentA`, `estimatedCurrentA`,
  `currentLimited` (only when the RGB chain is enabled)

### Current cloud gaps (verified)

- `api/src/services/mqtt-ingestion-service.js` `handleStatus()` only stores
  `state`, `fwVersion`, `ip`, `reason`; `heater` and `accessoryPort` are dropped.
- No `set-heater` / `set-accessory-port` routes in
  `api/src/routes/devices/index.js`.
- No heater UI in `web/app/portal/devices/[id]/components/`.

### Tasks

**API**

1. `handleStatus()`: persist `heater` and `accessoryPort` into `device_status`
   (validate shape, ignore garbage; keep previous value when the field is
   absent from an `offline` status).
2. `POST /devices/:id/commands/set-heater` — follow the
   `set-timezone` route pattern exactly (JWT, ownership via
   `getAccessibleDeviceOrReply`, cmdId/issuedAt/ttlMs validation, 503
   `DEVICE_OFFLINE` if offline, `command_log` upsert, publish QoS 1, 202).
   Validate params with the same limits as firmware so the user gets an
   immediate 400 instead of a device rejection.
3. `POST /devices/:id/commands/set-accessory-port` — same pattern; reject
   with 400 for devices that don't report `accessoryPort` in status. Do not
   gate on device type: an AtomS3 Lite on the PortABC base has the port too.
4. `handleCmdAck()`: on `ok` ack of `set-heater`, store the result as the
   device's desired heater config (e.g. `devices.capabilities.heater`) like
   `set-timezone` does; on `set-accessory-port` store
   `capabilities.accessoryPort.use`.
5. `handleEvents()`: `heater-on` / `heater-off` are stored like other events;
   make sure `warning` ones (`hard-max`, `no-sensor`) can drive the existing
   alert system / notifications.
6. Expose heater state + config in `GET /devices/:id` (or the existing
   status sub-object) so the portal can render it. Update the OpenAPI schemas.
7. Integration tests next to the existing ones in `api/tests/` (route
   validation, offline 503, ack → capabilities sync, status ingestion).

**Portal**

1. New `HeaterPanel` on the device detail page (pattern:
   `DeviceTimezonePanel.js` — send command, poll ack via
   `GET /devices/:id/commands/:cmdId`, show ok / rejected / timeout).
   - Mode selector: Off / Auto / On (label "On" as manual/test).
   - In Auto: two number inputs "Turn on below (°C)" / "Turn off above (°C)",
     step 0.5, client-side validation mirroring the limits.
   - Live state: relay ON/OFF badge, current temperature, human-readable
     reason (e.g. "Off — no temperature sensor", "Off — safety cut-off 42 °C").
   - Show the panel only when status has `heater`, or when
     `accessoryPort.use === 'relay'`.
2. Devices whose status has `accessoryPort`: "Port C accessory" selector (Nothing / RGB strip / Heater
   relay) with a note that the device restarts. After the ack, expect the
   device offline briefly; don't show it as an error.
3. On devices with `accessoryPort` and port ≠ `rgb`, hide/disable the RGB lighting controls and
   exclude the device from scene targeting (scenes would get
   `rgb_not_supported`).
4. Device timeline / event list: render `heater-on` / `heater-off` with reason.
5. RGB lighting settings: "Number of LEDs" (1–60) and "Current limit (A)"
   (0 = off, step 0.1) sent via `set-config`; show `estimatedCurrentA` and a
   "dimmed by current limit" hint when `currentLimited` is true. Pass both
   params through the existing set-config route/validation.

### Out of scope

- Schedules (day/night setpoints) — later; the device contract would get a
  second threshold pair, don't design for it now.
- Any cloud-side thermostat logic. The cloud must never toggle the relay
  based on telemetry.

### Done when

- From the portal you can set Auto 20/25 on an AtomS3 Lite and see the ack,
  then the relay state and reason update from status.
- On a CoreS3 or a PortABC Atom you can switch Port C to "Heater relay", the
  device reboots, comes back with `accessoryPort.use = relay`, and the heater
  panel appears.
- API tests pass.
