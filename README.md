# ESPHome Alpaca Roll-Off Roof Controller

ESPHome firmware for a roll-off-roof observatory, running on a **Waveshare ESP32-S3-POE-ETH-8DI-8RO**
(8 relays, 8 opto-isolated digital inputs, W5500 PoE Ethernet). It controls:

- the **rolling roof** (enable + direction relays, open/closed limit switches), and
- an **east-wall flap** cut into the roof's end wall, driven by a linear actuator with
  hall-effect position feedback, so the roof can move whatever position the equipment is in.
  The flap is optional: set `flap_installed: "false"` to run the roof alone.

It integrates with **Home Assistant** (native API plus optional MQTT discovery), **MQTT**, and
**ASCOM Alpaca** (Dome, ObservingConditions and SafetyMonitor devices, plus discovery), so imaging software
such as N.I.N.A. can open and close the observatory and read its weather and safety state directly.

Weather parameters and safety rules are **configured at runtime from a web page**: no reflashing
needed to add a sensor or change a set point.

> **Safety notice.** This firmware moves heavy machinery unattended. Every interlock here is a
> software backstop, not a substitute for hardware protection: keep independent hardware limit
> switches, correctly sized fuses or breakers, and mechanical interlocks. Bench-test every path
> (limits, aborts, watchdogs, safety timeout) before connecting motors.

---

## Hardware

### Relays (via the on-board TCA9554 I/O expander)

| Relay | Function | De-energised (NC) | Energised (NO) |
|---|---|---|---|
| 1 | Roof movement enable | **Move** | Stop |
| 2 | Roof direction | **Close** | Open |
| 3–6 | Spare (exposed as HA switches) | | |
| 7 | Flap direction | **Extend = close** | Retract = open |
| 8 | Flap movement enable | **Move** | Stop |

Without a flap (`flap_installed: "false"`), relays 7 and 8 are general-purpose HA switches.

Enable relays are set to Stop at boot. The NC contacts are wired for **fail-safe closure**: if the
controller loses power while the motors still have power, the roof closes and the flap extends.
Because nothing supervises that, the roof and flap then move **at the same time**, and only
the hardware protects them.

### Digital inputs

| Input | Function |
|---|---|
| DI1 | Roof fully **open** limit |
| DI2 | Roof fully **closed** limit |
| DI3 | Turning OFF triggers an automatic close (e.g. external rain / power-good signal) |
| DI4 | *Optional* flap clearance sensor (see [Flap clearance sensor](#optional-flap-clearance-sensor-di4)) |
| DI5–DI7 | Spare (exposed as HA binary sensors) |
| DI8 | Flap actuator hall-effect pulses (hardware pulse counter); a plain input without a flap |

### Flap actuator (optional)

Set the `flap_installed` substitution to `"true"` (the default) or `"false"`. It selects which file in
`packages/` is loaded:

- `flap_true.yaml`: the flap control described in this README, including the *Flap* cover, the flap
  sensors and the roof/flap interlocks.
- `flap_false.yaml`: no flap. *Roof and Flap* (and Alpaca Dome #0, MQTT and the automatic closes)
  simply operates the roof. Relays 7/8 and DI8 become general-purpose I/O, and there are no
  flap entities in Home Assistant.


- 12" stroke, one pulse per 0.007046" (~1703 pulses full travel), about 0.67 in/s (~18 s full travel).
- The actuator's **internal limit switches** de-energise the motor at full extension and full
  retraction. Those are the flap's fully closed and fully open positions.
- The flap is **mechanically interlocked** until the roof is about 10" open; inside that zone the
  flap is always fully closed.
- The actuator can cause damage if it is blocked while energised. Stall detection releases the
  enable relay roughly 0.5–0.7 s after pulses stop.

#### Wiring the actuator

![Flap actuator wiring, with header GND joined to DGND](docs/images/flap-hall-wiring.svg)

| Actuator wire | Connect to |
|---|---|
| White (hall Vcc) | Header **5V** (pin 2 or 4) |
| Green (hall Gnd) | Header **GND** (pin 6 or 8) |
| Yellow (hall output) | **DI8** |
| Red / Black (motor) | Separate fused motor supply, through the relay 7/8 circuit. Positive on red extends (closes) the flap. |

Also jumper header **GND** to **DGND**, and leave **COM** unconnected. DGND is the common for all eight
inputs, so the limit switches stay simple dry contacts between DGND and their DI terminal, with no
external 5 V supply on them. The jumper gives up the isolation of the inputs.

Notes:

- Wire colours and pin numbers can vary. Check them against your actuator's documentation and the
  labels on your board, and confirm that the hall sensor accepts 5 V. Don't power it from 3.3 V.
- **No pull-up resistor is needed.** The "10k pull-up to Vcc" in actuator diagrams is for a sensor wired
  directly to a microcontroller pin. Here the sensor output sinks the DI8 optocoupler current to ground.
- Always go through DI8. Never connect a 5 V signal directly to an ESP32 GPIO.
- Keep the hall wires away from the motor wires, or use shielded cable grounded at the controller end
  only. The 0.1 µF capacitor across hall Vcc and Gnd is optional and reduces noise; fit it near the actuator.
- **Losing the hall signal doesn't block the roof from closing.** With no pulses, a flap close stops after
  about 0.5 s and counts as confirmed, so the roof closes even if the flap is still open. This is
  deliberate: closing the roof protects the equipment more than waiting for the flap.

### Other on-board peripherals

Buzzer (movement alert), WS2812 RGB LED, PCF85063 RTC (synced from Home Assistant), RS485 UART
(configured, unused).

---

## Home Assistant entities

| Entity | Purpose |
|---|---|
| **Cover: Roof and Flap** | Fully automated sequence. This is the **Alpaca Dome #0** shutter. |
| **Cover: Roof** | Rolling roof only |
| **Cover: Flap** | Flap only, with a position slider (HA convention: 100 % = open) |
| Switch: Maintenance Mode | See [Maintenance Mode](#maintenance-mode) |
| Switches: Roof Open / Roof Close | On while that roof move is in progress; turning one on requests the move |
| Sensor: Flap Extended Length | Estimated actuator extension, inches |
| Sensor: Flap Closed | Estimated percent closed |
| Binary: Safety Monitor Safe | Current safety-monitor state (ON = safe) |
| Sensor: Safety Grace Remaining | Seconds left on the longest return-to-safe countdown now running; 0 if none. Updates every 10 s. A rule that is still unsafe has not started its countdown |
| Binary: Flap Clearance | Roof is open far enough for the flap to move |
| Binary: Roof Fault | Roof travel watchdog tripped, or both roof limits active |
| Binary: Flap Fault | Any flap fault, including short-travel warnings |
| Binary: Flap Clearance Fault | DI4 disagrees with the roof limits (only when DI4 is installed) |
| Binary: Roof and Flap Sequence Failed | The last combined open/close didn't reach its target |

These come from Home Assistant's ESPHome integration. The runtime-configured weather parameters and
safety rules aren't available there; they can be added through **MQTT discovery**, which is off by
default (see [In Home Assistant](#in-home-assistant)).

---

## How it behaves

### Sequences ("Roof and Flap" cover, Alpaca, MQTT, automatic closes)

- **Open:** the roof opens until DI1 is active, *then* the flap opens.
- **Close:** the flap extends until it stops moving (end of travel or roof interlock), *then* the roof closes.
- The roof and flap **never move at the same time**.
- Every move starts with about a 1 s stopped pause while the **buzzer** plays a warning tune.

### Interlocks

- **Roof limit switches are never bypassed.** A move toward an active limit is refused, and
  reaching a limit always stops the motor.
- **Roof opening** requires the safety monitor to report safe (unless Maintenance Mode is on).
- **Roof closing** requires the flap to be *confirmed closed*: the last flap extend ran until the
  pulses stopped (unless Maintenance Mode is on).
- **Flap opening** requires flap clearance (DI1 fully open, or DI4 if installed), the roof
  stationary, and a safe reading (unless Maintenance Mode is on).
- **Flap closing** is always allowed. Inside the interlock zone the flap is already fully
  extended, so the command produces no movement.

### Watchdogs and faults

- **Roof:** a move that doesn't reach its limit within `max_travel_time` (180 s) is stopped and
  raises *Roof Fault*. A timed-out close is not retried automatically. The fault clears on the
  next command or the next limit hit.
- **Flap:** the actuator is stopped when pulses stop (`flap_stall_ms`, after `flap_start_grace_ms`),
  or after `flap_max_travel_time` (30 s) as a watchdog.

| Flap fault | Meaning | Effect |
|---|---|---|
| 1 / 2 | Still pulsing after the open / close watchdog | Real error: Alpaca reports **Error** |
| 3 | Stopped opening more than 1" short of fully open | Warning only: reported **open** |
| 4 | Stopped closing more than 1" short of fully closed (roof open) | Warning only: reported **closed** |
| 5 | No feedback pulses while opening | Warning only: reported **open** |

The position estimate is saved across reboots and recalibrated at the ends: 0 at full
retraction, and full travel at full extension while the flap has clearance.

### Safety

The roof's safety logic follows the internal safety monitor (see [Weather & safety](#weather--safety)).
When it reports **unsafe**, the full close sequence runs (unless Maintenance Mode is on), and opening
is refused.

### MQTT commands

Publish to `roof/command`: `open`, `close`, `stop` (or `abort`). `open` and `close` run the combined
sequences and are ignored in Maintenance Mode; `stop` is always honoured.

> Publish commands **without the retain flag**. A retained `open` would re-open the roof every
> time the controller reconnects.

ESPHome's built-in MQTT state topics (`<device_name>/…/state`) publish entity states as usual.

### Maintenance Mode

For when an operator is present:

- **Disables** the automatic safety close, the DI3 auto-close, MQTT open/close, and Alpaca open/close.
- **Allows** opening while unsafe, and bypasses the roof↔flap interlocks on the individual
  *Roof* and *Flap* covers. The roof limit switches still apply.

---

## ASCOM Alpaca

A dedicated HTTP server runs on **port 11111** (the `alpaca_port` substitution). (ESPHome's own web server on port 80 doesn't
route the PUT requests Alpaca uses.) UDP discovery answers on **port 32227**.

- **Management API:** `apiversions`, `description`, `configureddevices`
- **Devices** (each device number **0**): *Dome* (IDomeV3), *ObservingConditions* (IObservingConditionsV2),
  *SafetyMonitor* (ISafetyMonitorV3)
- **Dome**, shutter only:
  - Implemented: `openshutter`, `closeshutter`, `abortslew`, `shutterstatus`, `slewing`,
    `cansetshutter` (true), `connected`/`connect`/`disconnect`/`connecting`, `devicestate`, and the
    common info properties.
  - Azimuth, altitude, park, home and slaving return *NotImplemented*; their `Can*` properties return false.

- **ObservingConditions:** every mapped property, plus `sensordescription`, `timesincelastupdate`,
  `averageperiod` (0 only: values are instantaneous), `refresh` and `devicestate`. Unmapped properties
  return *NotImplemented*; a mapped property with all sources stale returns *ValueNotSet* (0x402).
- **SafetyMonitor:** `issafe` (always false while not connected, as ASCOM requires) and `devicestate`.

**ShutterStatus** follows the *Roof and Flap* cover:

| Status | When |
|---|---|
| Opening / Closing | Immediately after an accepted request, and throughout the sequence |
| Open | Roof fully open **and** flap confirmed open |
| Closed | Roof fully closed **and** flap confirmed closed |
| Error | Stopped part-way, a failed sequence, a roof fault, a flap watchdog timeout, or a clearance-sensor disagreement |

**Refused requests** return `InvalidOperation` (0x40B) for Maintenance Mode, or for opening while
unsafe, and `NotConnected` (0x407) if the client isn't connected. **Abort** is always accepted.

Add the device in N.I.N.A. (or any Alpaca client) by discovery, or manually as `http://<device-ip>:11111`.
To check spec compliance, run ASCOM Conform Universal against it.

---

## Weather & safety

The controller is also an ASCOM **ObservingConditions** and **SafetyMonitor**, fed from MQTT. Open
**`http://<device-ip>:11111/setup`** and choose *Weather & safety configuration* (protected by
`alpaca_setup_password`). The ESPHome web page on port 80 also has a **Weather & safety setup →**
link at the top (added by `web/setup_link.js`). It points to `/alpaca-setup` on port 80, which
redirects to the setup page on whatever `alpaca_port` is set to. The configuration is stored in flash
and survives reboots and reflashing.

### Step-by-step setup

The screenshots below use sample entries for illustration. Substitute your own MQTT topics,
JSON fields and set points.

#### 1. Open the page

From the controller's ESPHome web page (`http://<device-ip>/`), click **Weather & safety setup →** in
the top-right corner, or go straight to `http://<device-ip>:11111/setup`. Log in with any user name
and your `alpaca_setup_password`.

![ESPHome web page with the Weather & safety setup link](docs/images/00-esphome-link.png)

On a fresh device the page is empty, and the monitor reports **UNSAFE: "No safety rules configured"**.
The roof stays closed until at least one rule exists (Maintenance Mode overrides this).

![Empty weather & safety page](docs/images/01-empty.png)

The **default return-to-safe grace** (1800 s = 30 min) applies to any rule whose own grace is blank.

#### 2. Add a parameter and its MQTT sources

Click **+ Add parameter** and fill in the top row:

| Field | Sample | Notes |
|---|---|---|
| Name | `Wind Speed` | Shown in Home Assistant and the Alpaca sensor description |
| ID | `wind_speed` | Filled in from the name; lower-case letters, digits and `_`. Changing it later creates a new HA entity |
| Unit | `mph` | The unit **after** conversion. Also sets the HA device class |
| Decimals | `1` | Display / publish precision |
| Combine | `max` | How fresh sources are combined: `median`, `min` or `max` |
| ObservingConditions | `WindSpeed [m/s]` | Optional. The value is converted from mph to m/s for Alpaca automatically |

Then add one row per MQTT source. In the sample, wind speed comes from two redundant sensors:

| MQTT topic | JSON path | Conversion | Calibration + | Stale (s) | Example payload |
|---|---|---|---|---|---|
| `weather/station/json` | `wind.speed_kmh` | km/h to mph | `0` | `300` | `{"wind":{"speed_kmh":14.0},"temp_f":52.9,"humidity":70,"rain":{"raining":false}}` |
| `roof/anemometer/mph` | *(blank)* | None | `0.5` | `120` | `5.5` |

- **JSON path:** leave it blank when the payload is just a number (or `ON`/`OFF`/`true`/`false`).
  Otherwise use dots for objects and `[n]` for arrays, for example `data[0].t`.
- **Conversion** is applied first, then the **calibration offset** is added. Here the anemometer
  reads 0.5 mph low, so +0.5 corrects it.
- **Stale (s)** is per source: if that topic hasn't sent a valid value for this long, it's left out.
  One source can be shared by several parameters, as `weather/station/json` is in the samples.

![Adding the Wind Speed parameter with two sources](docs/images/02-add-parameter.png)

Click **Save & apply** (top right). The configuration is checked before it's saved; any problem,
such as a unit that can't be converted to the ASCOM unit, is shown next to the button.

#### 3. Check the live values

After saving, each parameter shows its combined value and how many sources are fresh (for example
`1/2`), and each source shows its latest converted value, age and state:

![Live values: one wind source stale, three temperature sources combined by median](docs/images/03-parameters-live.png)

In the sample, the anemometer has gone **stale** (433 s since its last message, limit 120 s), so
Wind Speed uses the weather station alone. Temperature is the **median** of three sensors: a
weather station in °F (converted to °C), a BME280 with a −0.3 °C calibration, and a Zigbee sensor.
The page refreshes every 2 seconds.

#### 4. Add safety rules

Under **Safety rules**, click **+ Add rule**, pick the parameter, the comparison and the set point.
Each rule describes when conditions are **unsafe**:

| Rule | Parameter | Unsafe when | Set point | Grace (s) |
|---|---|---|---|---|
| High wind | Wind Speed | `>` | `25` | `900` (15 min) |
| Rain | Rain (rain sensor `ON`/`OFF` = 1/0, `max` of two sensors) | `==` | `1` | `3600` (1 h) |
| Humidity / dew risk | Humidity | `>=` | `90` | blank = default (30 min) |
| Cloudy | Sky − Ambient (cloud sensor) | `>` | `-15` | `600` (10 min) |

![Safety rules, all safe](docs/images/04-safety-rules.png)

Click **Save & apply** again.

#### 5. How it looks when conditions turn bad

A rule goes **unsafe** as soon as its value crosses the set point. When the value recovers it shows
**grace** with a countdown, and only returns to **safe** after staying good for its whole grace period.
The header lists the reasons, and the roof closes while anything is unsafe:

![Unsafe: high wind, and Cloudy still in its grace period](docs/images/05-unsafe.png)

The same states can appear in Home Assistant (*Safety: High wind* and so on, plus *Safety Unsafe
Reasons*) and over Alpaca (*SafetyMonitor* `IsSafe`).

### Reference: parameters

A parameter is one measured quantity, such as wind speed. For each one you set:

- **Name / ID**, **unit**, display **decimals**.
- **One or more MQTT sources**, for redundant sensors. Each source has:
  - an exact **topic** (no wildcards);
  - an optional **JSON path** such as `wind.speed` or `data[0].t` (leave blank for a plain value;
    `ON`/`OFF`/`true`/`false` read as 1/0);
  - a **conversion** preset (km/h to mph, m/s to mph, °F to °C, inHg to hPa, ...), or a custom
    `value x mult + add`;
  - a **calibration offset**, added after the conversion;
  - its own **stale timeout**, measured from that source's last valid message.
- **Combine**: the **median**, **min** or **max** of the sources that are currently fresh. Stale
  sources are ignored.
- Optionally, an **ObservingConditions property** to report it over Alpaca. Values are converted to
  the ASCOM unit automatically (for example mph to m/s, °F to °C).

### Reference: safety rules

Each rule reads **unsafe when** *parameter* `>` / `>=` / `<` / `<=` / `==` / `!=` *set point*.

- **Unsafe takes effect immediately.** A rule returns to safe only after staying safe for its
  **grace period** (per rule, or the global default).
- **A rule whose parameter has no fresh sources at all is unsafe.** One fresh source is enough.
- **The monitor is safe only when every rule is safe.** With **no rules configured, it reports unsafe.**
- After boot or a configuration change, a source that hasn't reported yet is *pending* until its
  stale timeout passes. Pending rules count as safe; the grace period only starts after a real
  unsafe reading.

The overall result drives the roof (unsafe closes it) and Alpaca *SafetyMonitor #0* `IsSafe`. The
page shows live values, source ages and rule states.

### In Home Assistant

Set `weather_mqtt_discovery: "true"` in `alpaca_roof.yaml` to add the weather parameters and safety
rules to Home Assistant. Each parameter becomes a sensor, and each rule becomes a binary sensor
(*Safety: <name>*, device class *safety*, ON = unsafe). There is also a *Safety Unsafe Reasons* text
sensor; the time left on a grace period is separate, in *Safety Grace Remaining*, which is always
available. They're created through MQTT discovery and attach to the controller's device; editing the
list adds or removes them live. Sensor attributes list every source's value, age and stale state.

> Requires Home Assistant's MQTT integration on the same broker. The separate `mqtt_discovery`
> setting covers the controller's own entities; leave it off when using the ESPHome integration, or
> they show up twice.

Both settings accept `"true"`, `"false"` (off) or `"clean"` (the default: off, and also deletes the
retained discovery messages an earlier version left on the broker, so Home Assistant removes those
entities). MQTT states and commands work the same with any of them; the weather and safety states
are under `<device_name>/weather/…` and `<device_name>/safety/…`.

---

## Optional flap clearance sensor (DI4)

Without it, the flap only gets clearance when the roof is **fully** open (DI1). A clearance sensor
lets the controller recognise the whole safe zone: about 12" open (10" interlock plus margin) all
the way to fully open.

**Recommended hardware:** a roller-lever limit switch on the wall riding a cam rail fixed to the
roof, spanning 12" to fully open. An inductive proximity sensor sensing a steel rail also works.

**Wire it fail-safe:** the input must be energised *only* while clear, so a broken wire reads "not
clear". With the rail covering the clear zone, use the switch's **NO** contact.

**Enable it** by setting `flap_clearance_sensor_installed: "true"`. *Flap Clearance* then follows
DI4 (never while DI2 is active), and *Flap Clearance Fault* flags DI4 disagreeing with DI1/DI2 for
more than 2 s. Sequences still don't overlap.

---

## Configuration

### Where settings live

- **`alpaca_roof.yaml`**: the only file you normally edit. It contains just the substitutions below,
  plus a single include of the device configuration.
- **`.roof_controller.yaml`** (hidden file): the full ESPHome configuration, including wiring, relays,
  inputs, scripts, covers and the Alpaca server. Edit it only to change how the controller works. Being a
  dot file, it isn't listed as a separate device in the ESPHome dashboard.
- **`packages/`**, **`components/`**, **`web/`**: the flap package, the Alpaca/weather component and
  the web-page link script.

### Substitutions (`alpaca_roof.yaml`)

| Substitution | Default | Meaning |
|---|---|---|
| `device_name` / `device_friendly` | `roof-control-1` / `Roof Control 1` | ESPHome node name / friendly name |
| `mqtt_broker` | `172.16.122.2` | MQTT broker address |
| `mqtt_discovery` | `"clean"` | Home Assistant MQTT discovery of the controller's own entities: `"true"`, `"false"` or `"clean"` |
| `weather_mqtt_discovery` | `"clean"` | The same, for the weather parameters and safety rules |
| `alpaca_port` | `11111` | Alpaca server and setup page port (the port-80 link follows it) |
| `max_travel_time` | `180s` | Roof travel watchdog |
| `pre_move_delay` | `1s` | Stopped pause (with buzzer) before every move |
| `move_alert_tune` | RTTTL warble | Movement warning tune |
| `flap_inches_per_pulse` | `0.007046` | Actuator feedback resolution |
| `flap_full_travel_pulses` | `1703` | Pulses for full stroke (12") |
| `flap_end_tolerance_pulses` | `142` | ~1": how near an end a stall must be to count as reaching it |
| `flap_max_travel_time` | `30s` | Flap travel watchdog |
| `flap_stall_ms` | `500` | No pulses for this long while driven = stopped |
| `flap_start_grace_ms` | `500` | Allowed time for the first pulses after start |
| `flap_installed` | `"true"` | Flap fitted: `"true"` or `"false"` (exactly; it picks the package file) |
| `flap_clearance_sensor_installed` | `"false"` | Use DI4 as the flap clearance sensor (flap installed only) |

### `secrets.yaml`

```yaml
encryption_key: "<32-byte base64 Home Assistant API key>"
alpaca_setup_password: "<password for the weather/safety setup page>"
```

`encryption_key` protects both the Home Assistant API and over-the-air (OTA) updates; there is no
separate OTA password. The device refuses unencrypted uploads, so keep a copy of the key: without it,
recovery means flashing over USB.

If the controller runs an older version that used `ota_password`, it can take this update over the air
as long as it was built with ESPHome 2026.9 or newer and the same `encryption_key`. Otherwise, first
rebuild and install that older version with a current ESPHome.

The setup page uses HTTP basic authentication (any user name, this password). Alpaca device calls
need no password.

### Networking

The config uses the W5500 Ethernet. To use WiFi instead, replace the `ethernet:` block in
`.roof_controller.yaml` with a
`wifi:` block and swap the `ethernet_info` text sensor for `wifi_info` (the two can't be used together).
The Home Assistant API `reboot_timeout` is disabled, so the roof keeps working on MQTT / Alpaca
alone when HA is unavailable.

---

## Building and flashing

Requires **ESPHome 2026.9 or newer**, for OTA encryption (developed and compiled against 2026.12).

```sh
esphome run alpaca_roof.yaml
```

Or with Docker / Podman:

```sh
docker run --rm -v "$PWD":/config -it ghcr.io/esphome/esphome run alpaca_roof.yaml
```

The Alpaca server is the local external component in `components/alpaca_dome/`. It is loaded
automatically through `external_components:`.

The build uses the **ESP-IDF** framework with the generic `esp32-s3-devkitc-1` board definition
(16 MB flash and octal PSRAM are set explicitly). When moving an existing device from an
Arduino-framework build, do the **first flash over USB serial**: the partition table may change, and
OTA can't update it. Data stored in flash (the flap position estimate, the weather/safety
configuration) may be lost in that switch, so export the configuration first from
`/weather/api/config`.

## Commissioning checklist

1. **Before connecting motors:** check the relay states at boot (enables on Stop) and every input in HA.
2. **Roof:** test both limits, abort during the 1.2 s start sequence, and the watchdog (temporarily
   shorten `max_travel_time`).
3. **Flap (with the roof open):** do a full open and close. *Flap Extended Length* should read
   about 0.00 and 12.00; adjust `flap_full_travel_pulses` if not. Confirm the flap doesn't false-stall
   at start (raise `flap_start_grace_ms` if it does).
4. **Interlocks:** verify the flap refuses to open without clearance, and the roof refuses to close
   with the flap unconfirmed.
5. **Safety:** configure your parameters and rules on the setup page. Check the live values against
   your stations. Push one rule past its set point and confirm the full close sequence. Stop all of a
   parameter's sources and confirm the rule goes unsafe after the stale timeout.
6. **Alpaca:** use discovery from N.I.N.A., open/close/abort, and run Conform Universal.

## Repository layout

```
alpaca_roof.yaml               user settings (substitutions) + include of the device configuration
.roof_controller.yaml          hidden: the full ESPHome device configuration
packages/flap_true.yaml        flap control (loaded when flap_installed: "true")
packages/flap_false.yaml       no-flap stand-ins + general-purpose relays 7/8 and DI8
web/setup_link.js              adds the setup-page link to ESPHome's port-80 web page (web_server js_include)
                               ESPHome's port-80 server answers /alpaca-setup with a redirect to alpaca_port
components/alpaca_dome/        ASCOM Alpaca Dome server (external component)
  __init__.py                  config schema / code generation
  alpaca_dome.h / .cpp         HTTP server, Management, Dome / ObservingConditions / SafetyMonitor API, discovery
  weather_safety.h / .cpp      MQTT weather parameters, safety rules, HA discovery, NVS storage
  web_ui.h                     weather & safety setup page
docs/images/                   README screenshots and wiring diagram
```

## License

MIT. See [LICENSE](LICENSE).
