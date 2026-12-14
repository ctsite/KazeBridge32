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

## Still to define

- **The `<unit>` part.** It must be ASCII and stable, but unit names come from the Daikin app and are often Chinese or Japanese. Options: a slug from the name with a fallback to the last MAC digits, or a field the person can edit per unit. Once published, it must not change on its own, because automations depend on it.
- **The full command set** beyond `Power` and `SetTemp`: `Mode`, `FanSpeed`, `Swing`, and optional features. Payload casing and value names should follow Tasmota conventions.
- **The `STATE` and `RESULT` JSON schemas.**
- **Home Assistant discovery payload**: climate entity fields, plus optional sensor entities for outdoor temperature.
- **Commands for units that are not responding**: reply with an error in `RESULT` rather than queueing.

## Connection

- Broker host, port (1883, or 8883 with TLS), optional username and password.
- With TLS, the broker certificate is verified against the built-in CA bundle. Self-signed brokers need a decision: a fingerprint pin, or an explicit "don't verify" switch.
- The MQTT password is write-only in the API. The settings page never receives it back.
- Reconnect with backoff, and log state changes under the `mqtt` tag.
