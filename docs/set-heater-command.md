# `set-heater` — on-device heater thermostat

The device switches a heater (e.g. a heat mat) through a relay
(M5Stack Mini 3A Relay Unit) based on its own temperature reading. The
thermostat runs on the device, so heating keeps working without a cloud
connection. The cloud only sets the mode and thresholds.

Supported on:

- `atoms3_lite` (build env `atoms3_lite`) — relay signal on header **G6**
- `atoms3_lite` on the Atomic PortABC base (build env `atoms3_lite_portabc`) —
  relay on **PORT.C** (yellow wire = G5), shared with the RGB chain; see
  "Accessory port" below.
- `core_s3` — relay on **PORT.C** (yellow wire = G17), shared with the RGB
  chain; see "Accessory port" below.

## Wiring (CoreS3)

Plug the relay unit's Grove cable straight into PORT.C on the M5GO
bottom, then select "Heater relay" for the accessory port.

## Wiring (AtomS3 Lite on the PortABC base)

Flash the `atoms3_lite_portabc` env. The base routes the Atom's pins to three
Grove ports:

| Port   | Yellow | White | Use |
|--------|--------|-------|-----|
| PORT.A | G38    | G39   | I2C: ENV III / ENV PRO / DLight |
| PORT.B | G7     | G8    | Soil moisture (Unit Earth) |
| PORT.C | G5     | G6    | Accessory port: RGB chain **or** heater relay |

The Atom's own Grove port is not used in this build.

## Accessory port (CoreS3, AtomS3 Lite on PortABC)

PORT.C carries either the RGB chain or the heater relay, never both: they use
the same pin (G17 on CoreS3, G5 on the Atom base) and neither can be detected
electrically. The choice is stored in NVS and applied at boot. Default is
`none` — a freshly flashed device drives neither accessory until one is
selected.

Select it on the CoreS3 (Settings → "Port C: …" — tap to cycle, "Apply" saves
and reboots) or, on both devices, with the command:

```json
{ "type": "set-accessory-port", "params": { "use": "relay" } }
```

`use`: `none` | `rgb` | `relay`. Ack result: `{ "use": "relay", "rebooting": true }`;
the device reboots when the value changes. Errors: `invalid_use`,
`not_applicable` (AtomS3 Lite built for direct wiring has separate pins and
always drives both).

While the port is not set to `rgb`: `set-light`, `force-light-on` and
`start-rgb-verification` are rejected with `rgb_not_supported` and the LED
Control screen is hidden. While it is not set to `relay`: `set-heater` is
rejected with `heater_not_supported`. The status payload reports
`accessoryPort: { "pin": 17, "use": "…" }` (`pin` 5 on the Atom base).

## Wiring (AtomS3 Lite)

| Relay unit Grove wire | AtomS3 Lite |
|-----------------------|-------------|
| Yellow (signal)       | G6          |
| Red (5 V)             | 5V          |
| Black (GND)           | GND         |
| White                 | not connected |

The heater's mains lead goes through the relay's COM / NO contacts (open when
the relay is off). Rated load: 220 V AC / 3 A.

## Command

```json
{
  "cmdId": "…",
  "type": "set-heater",
  "issuedAt": 1764950000000,
  "ttlMs": 60000,
  "params": { "mode": "auto", "onBelowC": 20, "offAboveC": 25 }
}
```

| Param       | Type   | Meaning |
|-------------|--------|---------|
| `mode`      | string | `off` (default), `on` (manual, for testing), `auto` (thermostat) |
| `onBelowC`  | number | `auto`: relay ON when temperature drops below this |
| `offAboveC` | number | `auto`: relay OFF when temperature rises above this |

All params are optional; missing ones keep their current value, so
`{"mode":"off"}` keeps the thresholds. Config is stored in NVS and survives
reboot. Between the two thresholds the relay keeps its current state
(hysteresis).

Validation (`rejected` ack):

- `invalid_mode` — mode not `off` / `on` / `auto`
- `threshold_out_of_range` — thresholds outside 5–40 °C
- `invalid_hysteresis` — `offAboveC - onBelowC` < 0.5 °C
- `heater_not_supported` — device has no relay

Successful ack `result`:

```json
{
  "mode": "auto", "onBelowC": 20, "offAboveC": 25,
  "relayOn": true, "reason": "below-threshold", "temperatureC": 19.4
}
```

## Safety rules

- Relay is OFF at boot until the first evaluation (also while the WiFi setup
  portal is open).
- Temperature ≥ 42 °C forces the relay OFF in every mode, manual `on` included
  (reason `hard-max`).
- In `auto`, no temperature reading newer than 2 min forces OFF
  (reason `no-sensor`), e.g. when ENV III is unplugged.
- Thermostat switch-ON is rate-limited to once per 30 s; switching OFF is
  always immediate.
- Temperature source: first present probe with a temperature reading
  (ENV III, then ENV PRO).

## Status and events

The retained status payload carries a `heater` object with the same fields as
the ack result. On every relay change the device publishes an event
`heater-on` / `heater-off` (`details`: `reason`, `mode`, `temperatureC`) with
severity `warning` for `hard-max` / `no-sensor` cut-offs, otherwise `info`,
and refreshes the status.

`reason` values: `manual`, `below-threshold`, `above-threshold`, `in-band`,
`no-sensor`, `hard-max`.
