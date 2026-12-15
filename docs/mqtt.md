# MQTT

MQTT is optional and runs alongside HomeKit or Matter. It publishes each air conditioner's state and accepts commands, using Tasmota's topic layout so existing tools and habits carry over. Settings are on the MQTT tab ([settings-page.md](settings-page.md#mqtt)).

## Topic names

Each air conditioner gets a device topic `<prefix>_<unit>`, and the bridge itself gets `<prefix>_<XXXX>`, where `XXXX` is the [bridge ID](architecture.md#wi-fi-and-setup-kb_net), the same as in the hotspot name. The default prefix is `kaze`.

| Topic | Direction | Payload |
|---|---|---|
| `cmnd/<prefix>_<unit>/Power` | to bridge | `ON` or `OFF` |
| `cmnd/<prefix>_<unit>/SetTemp` | to bridge | setpoint in °C, for example `26` or `25.5` |
| `stat/<prefix>_<unit>/RESULT` | from bridge | JSON result of the last command |
| `tele/<prefix>_<unit>/STATE` | from bridge | JSON state, every telemetry interval (default 60 s) and after each change |
| `tele/<prefix>_<unit>/LWT` | from bridge, retained | `Online` or `Offline`: whether the **air conditioner** answers |
| `tele/<prefix>_<XXXX>/LWT` | from bridge, retained | `Online` or `Offline`: the bridge itself (MQTT last will) |
| `homeassistant/climate/<prefix>_<unit>/config` | from bridge, retained | Home Assistant discovery, when enabled |

## Unit topic part

The `<unit>` part is ASCII and fixed when the unit is added. It is a slug of the unit's name when the name has enough ASCII letters, else the integration plus the end of the unit's local ID (for example `daikin_7f41`). A clash gets a number. Renaming a unit never changes it, because automations depend on it.

## Commands (proposed)

Payloads follow Tasmota: commands are case-insensitive, `ON`, `OFF` and `TOGGLE` switch, and an empty payload asks for the current value. Every command is answered on `stat/<prefix>_<unit>/RESULT` with `{"<Command>": <value>}`, or `{"Command": "Error", "Error": "<code>", "Input": "<Command>"}`, where the code is `offline` (the unit is not responding; the command is not queued), `unsupported` or `bad_value`.

| Command | Payload | Kinds |
|---|---|---|
| `Power` | `ON`, `OFF`, `TOGGLE` | all |
| `SetTemp` | °C, rounded to the unit's step and limits | climate |
| `Mode` | `auto`, `cool`, `heat`, `dry`, `fan` | climate |
| `HAMode` | Home Assistant's `off`, `auto`, `cool`, `heat`, `dry`, `fan_only`; anything but `off` also turns the unit on | climate |
| `ModeName` | one of the unit's mode names, as `STATE` shows them | dehumidifier, air purifier, ventilator, fan |
| `FanSpeed` | `auto`, `quiet`, `1` to `5` | units whose fan speed can be set |
| `SwingV`, `SwingH` | `ON`, `OFF`, `TOGGLE` | units with that swing |
| `TargetHumidity` | % | dehumidifier |
| `Econo`, `Comfort`, `Powerful`, ... | `ON`, `OFF`, `TOGGLE`: one command per feature the unit has, named as in `STATE` | per unit |

## STATE (proposed)

`tele/<prefix>_<unit>/STATE` carries only what the unit has:

```json
{"Power": "ON", "Mode": "cool", "HAMode": "cool", "SetTemp": 26, "Temp": 27.5, "OutdoorTemp": 33,
 "FanSpeed": "auto", "SwingV": "OFF", "Econo": "OFF", "Activity": "cooling"}
```

Other kinds add `ModeName`, `Humidity`, `TargetHumidity`, `TankFull` (dehumidifier), `PM25` (air purifier) and `PowerW` (units with a power meter). A ventilator's `Temp` and `OutdoorTemp` are its indoor and outdoor air readings. `Activity` is `off`, `idle`, `heating`, `cooling`, `drying` or `fan`. The bridge's own `tele/<prefix>_<XXXX>/STATE` has its uptime (`UptimeSec`), free heap (`Heap`), Wi-Fi signal (`RSSI`) and unit count (`Units`).

## Home Assistant discovery (proposed)

When enabled, each unit publishes one retained discovery config: a `climate` entity for air conditioners, `humidifier` (device class `dehumidifier`) for dehumidifiers and `fan` for air purifiers, ventilators and fans, plus `sensor` entities for indoor temperature (kinds other than climate, whose entity shows it), outdoor temperature and PM2.5 when the unit has them. The main entity takes the device's name (`name: null`). A sensor takes the device's own name for it when the device gives one, such as a Panasonic command list's 室外溫度, and otherwise `Indoor temperature`, `Outdoor temperature` or `PM2.5`, so indoor and outdoor stay apart. A `fan` entity offers the unit's mode names as preset modes and, when the fan speed can be set, a speed range from 1 to the unit's number of speeds, sent as `FanSpeed`; automatic speed shows as no percentage. A unit that oscillates gets the fan entity's oscillation switch, sent as `SwingH` (or `SwingV` when it only swings up and down). Every entity uses the unit's `LWT` for availability, reads `STATE`, and sends the commands above. Removing a unit clears its retained configs.

## Connection

- Broker host, port (1883, or 8883 with TLS), optional username and password.
- With TLS, the broker certificate is verified against the built-in CA bundle. Self-signed brokers need a decision: a fingerprint pin, or an explicit "don't verify" switch.
- The MQTT password is write-only in the API. The settings page never receives it back.
- Reconnect with backoff, and log state changes under the `mqtt` tag.
