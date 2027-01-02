# MQTT

MQTT is optional and runs alongside HomeKit or Matter, or with both off. It publishes each unit's state and accepts commands, using Tasmota's topic layout so existing tools and habits carry over. Settings are on the MQTT tab ([settings-page.md](settings-page.md#mqtt)). The code is `components/kb_mqtt/src/kb_mqtt.c`.

## Topic names

The bridge has a device topic, `<topic>`, and each unit is a level below it, `<topic>/<unit>` (user's decision, 2026-12-18, replacing 0.2's `<prefix>_<unit>` beside the bridge). The device topic is the "Device name" on the MQTT tab: 1 to 32 ASCII letters, digits, `_` or `-`, so it is also a valid Home Assistant node ID. Left empty it is `kaze_<XXXX>`, where `XXXX` is the [bridge ID](architecture.md#wi-fi-and-setup-kb_net), the same as in the hotspot name; a bridge that had a prefix of its own in 0.2, or a custom build's first-boot prefix (`KB_MQTT_PREFIX`), gets `<prefix>_<XXXX>` instead, its old bridge topic. Only a name set by hand is stored, so a [backup](settings-page.md#settings-backup) restored on another bridge takes that bridge's ID. Bridges sharing a broker need different names: the name is also the client ID, so two bridges with one name would take turns disconnecting each other and answer each other's commands. With the device topic `kaze_7F3A`:

| Topic | Direction | Payload |
|---|---|---|
| `cmnd/<topic>/<unit>/<Command>` | to bridge | a [command](#commands-proposed), for example `cmnd/kaze_7F3A/living_room/Power` with `ON` |
| `stat/<topic>/<unit>/RESULT` | from bridge | JSON result of each command |
| `tele/<topic>/<unit>/STATE` | from bridge | JSON state, after each change and every telemetry interval (default 60 s, 10 to 3600 s) |
| `tele/<topic>/<unit>/LWT` | from bridge, retained | `Online` or `Offline`: whether the **unit** answers |
| `tele/<topic>/STATE` | from bridge | the bridge's own state, every telemetry interval |
| `tele/<topic>/LWT` | from bridge, retained | `Online` or `Offline`: the bridge itself (MQTT last will) |
| `homeassistant/<component>/<topic>/<unit>…/config` | from bridge, retained | [Home Assistant discovery](#home-assistant-discovery-proposed), when enabled: `<topic>` is the node ID |

- **Subscriptions.** The bridge subscribes to `cmnd/<topic>/+/+`, one filter for every unit, so it never receives the commands of other devices on the broker. The bridge's own topic takes no commands. A new connection subscribes again.
- **Unit LWT.** `Online` while the unit answers, also when it had errors in the last hour; `Offline` when it isn't responding or hasn't been polled yet. It is published when the bridge connects and at once when it changes. It is retained, so it isn't repeated every telemetry interval.
- Retained topics are published with QoS 1, the others with QoS 0.
- **Retained commands are ignored.** A `cmnd` message published with the retain flag reaches a connected bridge as usual. The copy the broker keeps would come again at every connection and switch a unit long after it was meant, so the bridge drops it.

## Unit topic part

The `<unit>` part is ASCII and fixed when the unit is added:

- It is made from the unit's name: its ASCII letters and digits, lowercased, with every run of other characters between them turned into one `_`, cut off at 24 or 25 characters (a `_` and the character after it are added together). `Living Room` gives `living_room`.
- When that has fewer than 3 letters and digits, as with most names in Chinese or Japanese, it is the integration's ID, `_` and the last 6 characters of the unit's local ID, lowercased, with any other character as `_`. The Daikin unit `daikin:001122aabbcc` gives `daikin_aabbcc`.
- So it is too when the name's ASCII is only the brand's name or the integration's ID, as with names like "Dyson" followed by Chinese words, which would otherwise give `dyson`, `dyson_2` and so on (user's decision, 2026-12-21). The Dyson unit `dyson:AB2-XX-AAA0002A` named that way gives `dyson_a0002a`; "Dyson Bedroom" still gives `dyson_bedroom`.
- When another unit already has the part, `_2`, `_3` and so on is appended.

Renaming a unit never changes it, because automations depend on it.

## Commands (proposed)

Payloads follow Tasmota. Command names are case-insensitive. `ON`, `OFF` and `TOGGLE` (also `1`, `0`, `2`, `true`, `false`, in any case) switch. Payloads over 64 bytes are ignored.

**An empty payload** publishes the unit's `STATE` again and gives no `RESULT`.

Every other command is answered on `stat/<topic>/<unit>/RESULT`:

- **Accepted:** `{"<Command>": "<payload>"}`, with the command name and the payload as they were sent; the payload is always a string, for example `{"SetTemp": "25.5"}`. Accepted means queued for the unit, merged with other changes that arrive meanwhile; a target temperature or humidity goes out once no newer one came for 1.2 s ([architecture.md](architecture.md#data-flow)). The next `STATE` shows what the unit did.
- **Refused:** `{"Command": "Error", "Error": "<code>", "Input": "<Command>"}`, where the code is:
  - `bad_value`: the payload doesn't parse, or the unit lacks what the command sets (a setpoint on a unit that isn't a climate unit, a mode it doesn't offer, a fan speed without fan control, a swing axis or target humidity it doesn't have);
  - `unknown_command`: no such command, or a feature command (such as `Econo`) for a feature the unit doesn't have;
  - `offline`: the unit is not responding; the command is not queued;
  - `unsupported`: the bridge can't send commands to this unit, for example because this firmware doesn't support its integration or kind.

| Command | Payload | Kinds |
|---|---|---|
| `Power` | `ON`, `OFF`, `TOGGLE` | all |
| `SetTemp` | °C, rounded to the unit's step and clamped to its limits | climate units with a target temperature |
| `Mode` | `auto`, `cool`, `heat`, `dry`, `fan` (or `fan_only`), any case. `off` switches the unit off, for every kind | climate |
| `HAMode` | the same values, as Home Assistant sends them (`off`, `auto`, `cool`, `heat`, `dry`, `fan_only`); anything but `off` also switches the unit on. A zone whose mode [another zone sets](airzone-protocols.md#changing) turns on in the system's mode | climate |
| `ModeName` | one of the unit's mode names, exactly as `STATE` shows them | dehumidifier, air purifier, ventilator, fan |
| `FanSpeed` | `auto`, `quiet`, `1` to the unit's levels (5 for most, 10 for Dyson) | units whose fan speed can be set |
| `SwingV`, `SwingH` | `ON`, `OFF`, `TOGGLE` | units with that swing |
| `TargetHumidity` | %, clamped to the unit's range | units with a target humidity (dehumidifiers) |
| `Econo`, `Comfort`, `Streamer`, `Led`, `Powerful`, `Nanoe`, `Buzzer`, `Night`, `Focus`, `Monitor` | `ON`, `OFF`, `TOGGLE`: one command per feature the unit has, named as in `STATE` | per unit |

Commands to a topic that is not one of this bridge's units are ignored.

## STATE (proposed)

`tele/<topic>/<unit>/STATE` carries only what the unit has:

```json
{"Power": "ON", "Mode": "cool", "HAMode": "cool", "SetTemp": 26, "Temp": 27.5, "OutdoorTemp": 33,
 "FanSpeed": "auto", "SwingV": "OFF", "Econo": "OFF", "Activity": "cooling"}
```

Other kinds add `ModeName`, `Humidity`, `TargetHumidity`, `TankFull` (dehumidifier), `PM25` (air purifier), `PM10` (µg/m³), `VOC` and `NO2` (indexes, 0–10), `HCHO` (formaldehyde in mg/m³, to three places), `PowerW` (units with a power meter), and `EnergyTotal`, `EnergyToday` and `EnergyMonth` (units that meter their own energy: kWh to the Wh, the total only growing, today and this month by the unit's own calendar; each left out while unknown). A ventilator's `Temp` and `OutdoorTemp` are its indoor and outdoor air readings. `Activity` is `off`, `idle`, `heating`, `cooling`, `drying` or `fan`. Readings are rounded to one decimal. `STATE` is published only once the unit has answered since the bridge started.

The bridge's own `tele/<topic>/STATE` has its uptime (`UptimeSec`), free heap (`Heap`), Wi-Fi signal (`RSSI`) and unit count (`Units`).

## Home Assistant discovery (proposed)

When enabled (the default), each unit publishes retained discovery configs once it has first answered, because its capabilities come with that answer, and again when the capabilities its climate config carries change (modes, fan speeds, swing, setpoint range: a unit marked as cooling only) or a reading appears that it didn't have, such as the power of a unit that was off when it was added. A reading that goes missing doesn't publish them again:

| Topic | Entity |
|---|---|
| `homeassistant/climate/<topic>/<unit>/config` | air conditioners |
| `homeassistant/humidifier/<topic>/<unit>/config` | dehumidifiers (device class `dehumidifier`) |
| `homeassistant/fan/<topic>/<unit>/config` | air purifiers, ventilators and fans |
| `homeassistant/sensor/<topic>/<unit>_temp/config` | indoor temperature, for kinds other than climate, whose entity shows it |
| `homeassistant/sensor/<topic>/<unit>_outdoor/config` | outdoor temperature |
| `homeassistant/sensor/<topic>/<unit>_pm25/config` | PM2.5 |
| `homeassistant/sensor/<topic>/<unit>_humidity/config` | humidity, for air purifiers, ventilators and fans, whose entity can't show it |
| `homeassistant/sensor/<topic>/<unit>_pm10/config` | PM10 |
| `homeassistant/sensor/<topic>/<unit>_voc/config`, `_no2`, `_hcho` | VOC index, NO₂ index (no device class or unit: Home Assistant's classes are concentrations), formaldehyde in mg/m³ |
| `homeassistant/sensor/<topic>/<unit>_power/config` | power in W |
| `homeassistant/sensor/<topic>/<unit>_energy/config`, `_energy_today`, `_energy_month` | energy in kWh, `state_class: total_increasing`: the total is the one for Home Assistant's energy dashboard; a new day or month reads as a meter that started again |

A sensor config is published only when the unit has that reading, and cleared when it hasn't.

- The main entity takes the device's name (`name: null`). A sensor takes the device's own name for it when the device gives one, such as a name from a Panasonic command list, and otherwise `Indoor temperature`, `Outdoor temperature` or `PM2.5`, so indoor and outdoor stay apart.
- A `climate` entity offers `off` and the unit's modes, sent as `HAMode`, which shows a mode the unit doesn't offer (Heat set from the remote on a unit marked [cooling only](homekit-matter.md#cooling-only)) as `cool` while `Mode` keeps the unit's own, the setpoint (`SetTemp`) with the unit's range and step, the fan speeds (`FanSpeed`) and the up-and-down swing (`SwingV`) when the unit has them, and the `Activity` as its action.
- A `humidifier` entity switches power and sets the target humidity, and offers the unit's mode names as modes (`ModeName`).
- A `fan` entity offers the unit's mode names as preset modes and, when the fan speed can be set, a speed range from 1 to the unit's number of speeds, sent as `FanSpeed`; automatic speed shows as no percentage. A unit that oscillates gets the oscillation switch, sent as `SwingH` (or `SwingV` when it only swings up and down).
- Unique IDs are `kazebridge32_<XXXX>_<unit>`, plus the sensor's suffix. They don't contain the device topic, so they stay the same under a new device name or layout. Tried with Home Assistant on 2026-12-18: the entities work under the new topics. Whether it keeps everything set on an entity (its entity ID, area, name) when its config moves to a new discovery topic wasn't checked one by one. The device entry names the brand (or the integration), the model (or the protocol) and the firmware, and points at the bridge with `via_device`.
- **Availability.** Every entity lists two availability topics, the unit's `LWT` and the bridge's `LWT`, with `availability_mode: all`: it is available only while both say `Online`.
- Turning discovery off, or a unit this firmware doesn't support, clears that unit's configs.

**Discovery waits for the old topics to go.** Home Assistant refuses a config whose unique ID another discovery topic already has. So each connection first clears, for every unit, the retained `LWT` and discovery configs 0.2 versions published under `<prefix>_<unit>` (with QoS 0, so nothing waits in the outbox), and publishes discovery two seconds later; a unit that first answers after that gets its config when it does. This also tidies up after a bridge that went back to 0.2 and forward again. **Changing the device name** while connected clears the units' and the bridge's retained topics under the old name before reconnecting; changed while MQTT is off or disconnected, the old ones stay on the broker.

**Removed units.** When a unit is removed, the bridge clears its retained `LWT` and its discovery configs (the main entity and its sensors), and stops listening to its commands. It can only do that for units it has published since it started or since the MQTT settings last changed, because it keeps that list in RAM: a unit removed during a broker outage is cleared when the connection is back, but one removed while MQTT was off, or before a restart, leaves its retained topics on the broker.

**Unsupported units.** A unit whose integration or kind this firmware doesn't support still gets its `LWT`, which stays `Offline`, but no `STATE` and no discovery config. Commands to it are refused ([architecture.md](architecture.md#compatibility-across-versions)).

## Connection

- Broker host, port (1883, or 8883 with TLS), optional username and password. Saving with MQTT on and no broker fails, on the page and on the bridge ([settings-page.md](settings-page.md#mqtt)). The client ID is the device topic, `<topic>`, with a keep-alive of 60 s.
- TLS is offered on a full bridge only. A [reduced bridge](architecture.md#full-and-reduced-bridges) connects without it, and an MQTT document with TLS on (restored from a full bridge) leaves MQTT off with the error `needs_full`.
- With TLS, the broker certificate is verified against ESP-IDF's bundle of public certificate authorities. A broker with a self-signed certificate needs a custom build whose build options name its CA certificate (`KB_MQTT_CA_FILE` in `config/user_config.h`, see [custom-builds.md](guide/custom-builds.md)). Verification can't be switched off.
- A TLS connection holds one of `kb_core`'s bridge-wide TLS slots for as long as the client runs ([architecture.md](architecture.md#flash-and-memory)). When no slot frees up within 10 s, the state is `error` with the code `tls`, and the bridge tries again every 30 s, as it does when the client or its task doesn't fit in memory (`no_memory`). It counts against the connection limit: saving MQTT on with TLS past it is refused (`connection_limit`), and the page says "Not saved. The bridge has reached its connection limit, so it has no resources for MQTT over TLS. Sign out of an account first, or turn off TLS."
- The MQTT password is write-only in the API. The settings page never receives it back.
- Before it closes a connection, for new settings or with MQTT turned off, the bridge waits up to 3 s for the broker to acknowledge what it sent. Closing with the broker's replies unread resets the connection, which loses what is still unsent and makes the broker publish the last will.
- Once started, the client reconnects every 10 s after a lost or failed connection (esp-mqtt's own retry). The state shown is `connecting`, `connected`, or `error` with a code: `unreachable`, `dns`, `tls`, `auth`, `refused`, `no_memory` or `needs_full`. State changes are logged under the `mqtt` tag.
- A first-boot preset in the build options can turn MQTT on with a broker for a new bridge (`KB_MQTT_*` in `config/user_config.h`); it applies only while the bridge has no MQTT settings.
