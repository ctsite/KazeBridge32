# Daikin local protocols

KazeBridge32 talks to Daikin Wi-Fi adapters on the local network only. This page lists what the firmware must support and the device quirks that are already known. Behaviour is ported from [homebridge-daikin-local-platform](https://github.com/tasict/homebridge-daikin-local-platform) (same author, TypeScript): `src/daikin-local.ts` (dsiot), `src/daikin-brp069.ts`, `src/daikin-brp072c.ts`, `src/daikin-airbase.ts`, `src/daikin-skyfi.ts`, and the UDP discovery in `homebridge-ui/discover.js`. It has been tested against real units, so port its behaviour rather than re-deriving it.

## Discovery

- Send the UDP broadcast `DAIKIN_UDP/common/basic_info` from source port 30000 to port 30050.
- Repeat the probe 3 times, because UDP replies get lost.
- Parse each reply like `basic_info`: a comma-separated `key=value` list.
- dsiot, BRP069 and AirBase units answer it.
- A reply with `en_secure=1` is a BRP072C-style adapter that needs its 13-digit key.
- A reply with `protocol=DGC`, adapter firmware below 2.8 and no `en_secure` is a **cloud-only** adapter. It is listed in the setup flow but cannot be added.
- The unit name in `basic_info` is URL-encoded UTF-8. Decode it before showing or storing it.

## Protocol families

| Family | Transport | Requests | Notes |
|---|---|---|---|
| **dsiot** (adapter firmware 2.8.0 and later) | HTTP | `POST /dsiot/multireq` with JSON | Nested response tree addressed by resource path (`fr`) and property path (`pn`) |
| **BRP069** (older adapters) | HTTP | `GET /common/basic_info`, `/aircon/get_control_info`, `/aircon/get_sensor_info`, `/aircon/get_model_info`, `/aircon/set_control_info` | Comma-separated `key=value` replies; `ret=OK` marks success |
| **AirBase** (BRP15B61, ducted) | HTTP | BRP069 paths with a `skyfi/` prefix | Different mode numbering, 3 fan speeds plus a separate auto flag, fixed parameter set on every write |
| **BRP072C** (secure adapters) | HTTPS | BRP069 paths, plus `X-Daikin-uuid` header | Register once with `GET /common/register_terminal?key=<13 digits>`. A wrong key returns HTTP 403 |
| **SkyFi** (ducted) | HTTP, port 2000 | `ac.cgi`, `zones.cgi`, `set.cgi`, `setzone.cgi` | Password as the first query parameter `pass`; `&`-separated replies; no MAC address |

Probe order per unit: dsiot first, then BRP069. When a key is stored for the unit, BRP072C goes first. SkyFi is tried first for a non-digit key and last for a digit-only one.

## Rules that bite

- **One request at a time per unit, with a minimum gap.** dsiot controllers answer bursts with HTTP 429, so use about 500 ms between requests to the same unit. The BRP069 family copes with about 150 ms. Separate units must not wait behind each other's polling.
- **BRP069 writes send the full state.** `set_control_info` needs `pow`, `mode`, `stemp` and `shum` (plus fan and direction where supported) in one request. Re-read the control info, merge the change, and send everything. If the pre-read lacks `pow`, `mode` or `stemp`, send nothing. Several changes that arrive together (HomeKit writes power, mode and setpoint as separate events) are merged into one write.
- **Half-degree setpoints.** Some BRP069 units refuse half degrees with `PARAM NG`. Retry once with the value rounded to a whole degree, and remember for that unit that it only takes whole degrees.
- **dsiot write results.** HTTP 200 does not mean success. Check the `rsc` code for each target: 2xxx means accepted, 4xxx means refused. A unit acknowledges properties it doesn't have and ignores them, so check that a property exists before writing it. For example, some units have no Auto-mode setpoint.
- **dsiot encodings.** Setpoints are hex of the temperature × 2. Indoor and outdoor readings are little-endian two's complement. Mode, fan and swing values live under mode-dependent property keys. See the reference implementation for the exact keys.
- **BRP072C registration slots.** An adapter keeps about 10 registered terminals. Derive the `X-Daikin-uuid` deterministically, for example from the bridge's MAC, so reflashing does not use up a slot. Register again after any failed request, because an adapter reboot forgets the registration.
- **Fetch only what you need from dsiot.** The whole `/dsiot/edge` tree is about 28 KB of JSON. Poll only the resources needed, and parse in a streaming or bounded way to fit ESP32 RAM.

## ESP32-specific risks

- **BRP072C TLS.** The Node.js implementation needs legacy TLS options to talk to these adapters: TLS 1.0 allowed, legacy renegotiation, `SECLEVEL=0`, certificate not verified. ESP-IDF 5's mbedTLS supports TLS 1.2 and 1.3 only. Whether these adapters accept TLS 1.2 from mbedTLS must be tested on real hardware **before** BRP072C support is promised. This is the first hardware spike in [roadmap.md](roadmap.md).
- **Memory.** Each TLS session costs tens of KB. Do not hold a BRP072C session, an MQTT TLS session and a GitHub download open at the same time unless the RAM budget allows it.
- **Clock.** Some BRP069 features (energy history) depend on the adapter's clock. The bridge needs SNTP before it can set it.

## Climate kind

This integration is the `kb_int_daikin` component ([architecture.md](architecture.md#integrations)). Its drivers translate, at their boundary, to and from the brand-neutral `climate` kind defined by `kb_core`, as the reference implementation does with its shared mode and fan-speed codes:

- power, mode (auto, cool, heat, dry, fan), setpoint per mode, fan speed (auto, quiet, levels), swing per axis;
- room temperature, outdoor temperature, humidity where present;
- compressor activity (running, stopped, unknown), which drives "heating", "cooling" and "idle" in HomeKit and Matter;
- capabilities: which modes, fan speeds, swing axes and optional features the unit has.

The HomeKit, Matter, MQTT and web layers only ever see this kind, never a Daikin protocol. Unit IDs are `daikin:<adapter MAC>`, or `daikin:skyfi-<ip>` for SkyFi, which has no MAC.
