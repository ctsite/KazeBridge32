# Architecture

KazeBridge32 is ESP-IDF firmware for an ESP32 that sits on the home Wi-Fi network. It talks to Daikin Wi-Fi adapters over their local HTTP(S) protocols and exposes them to Apple Home (HomeKit) or Matter, and optionally to MQTT. A web UI served by the bridge handles first-time setup and later settings.

This page describes the **planned** design. Code does not exist yet, so update this page whenever the code diverges from it.

## Repository layout

```
CMakeLists.txt, sdkconfig.defaults, partitions.csv   ESP-IDF project root (to be added)
main/            app_main: boot sequence and wiring between components
components/      one ESP-IDF component per responsibility (below)
web/             web UI source, built into one gzipped HTML file
tools/           build and release helpers (web bundle, signing, factory data)
test/            host-side tests and anonymized device fixtures
docs/            specifications, developer docs, and the user guide
site/            project website (GitHub Pages; English, 繁體中文, 日本語)
```

## Components

| Component | Owns | Depends on |
|---|---|---|
| `kb_settings` | Typed settings in NVS: Wi-Fi, units and keys, platform, UI language, admin password hash, MQTT; schema version and migrations | NVS |
| `kb_log` | 64 KB RAM ring buffer of log lines, hook on the ESP-IDF log output, live subscribers | none |
| `kb_net` | Wi-Fi AP+STA, scan, join with failure classification, setup hotspot lifecycle, captive DNS, mDNS hostname, SNTP | `kb_settings`, `kb_log` |
| `kb_core` | Brand-neutral device layer: unit registry, device kinds and their state models (climate first), polling schedule and rate limits, per-unit command queue with merging, health, state events | `kb_settings`, `kb_log` |
| `kb_int_daikin` | Daikin integration: UDP discovery and the dsiot, BRP069, AirBase, BRP072C and SkyFi protocols, translated into the climate kind | `kb_core` |
| `kb_homekit` | HAP bridge: one bridged accessory per unit | `kb_core`, `kb_settings` |
| `kb_matter` | Matter Aggregator: one bridged endpoint per unit | `kb_core`, `kb_settings` |
| `kb_mqtt` | Tasmota-style topics, Home Assistant discovery | `kb_core`, `kb_settings` |
| `kb_ota` | Release check, download and upload into the OTA slot, signature result, post-update self-test, rollback | `kb_net`, `kb_core` |
| `kb_web` | HTTP server on port 80, the embedded UI, REST API, WebSocket push, admin sessions | all of the above |
| `kb_button` | Button handling: 10-second hold clears the admin password | `kb_settings` |

Each component directory has a README with its scope. Specs: [setup-flow.md](setup-flow.md), [settings-page.md](settings-page.md), [daikin-protocols.md](daikin-protocols.md), [homekit-matter.md](homekit-matter.md), [mqtt.md](mqtt.md), [firmware-update.md](firmware-update.md), [http-api.md](http-api.md).

## Data flow

```
               commands                        state changes
 HomeKit ─┐                      ┌──────────────────────────────► HomeKit
 Matter  ─┼──► kb_core queue ───►│ integration ── LAN ──► devices
 MQTT    ─┤   (per unit, merged) │  (kb_int_*)               │
 Web UI  ─┘                      └──── device state ◄────────┘ polls
                                        │
                                        └──► Matter, MQTT, Web UI (WebSocket)
```

- **`kb_core` is the only owner of unit state.** HomeKit, Matter, MQTT and the web UI never talk to a device themselves. They send commands to `kb_core` and subscribe to its state-change events.
- **Per-unit serialization.** Requests to one unit go strictly one at a time, with the minimum gap its integration asks for. Commands that arrive while a request runs are merged into the next write. Units don't wait for each other: a slow or dead unit must not delay a command to another one.
- **Platform layers are thin.** They translate between `kb_core`'s device kinds and their own data model. Everything protocol-specific stays in the integrations.
- **Health is part of the model.** Each unit tracks its last success, response time, errors today and last error. The Status page, the unit detail, MQTT LWT and the OTA self-test all read it.

## Integrations

An integration is one family of protocols together with its discovery, for example every Daikin Wi-Fi adapter (`kb_int_daikin`). The boundary is the protocol family, not the brand: Daikin alone speaks five protocols, while a cross-brand standard such as TaiSEIA would cover several brands with one integration.

- **Local network first.** An integration talks to the device over the local network whenever the device offers a usable local protocol. A cloud API is used only for devices or functions with no local path. Units reached through a cloud are marked as such in the UI, because they stop working when the internet or the vendor's servers do.
- **Dependencies point inwards.** An integration depends only on `kb_core`'s public headers and ESP-IDF. HomeKit, Matter, MQTT and the web UI depend only on `kb_core`. Only `main/` knows which integrations exist, and it registers them at boot. Adding another air conditioner brand changes no platform code.
- **Selected at build time.** Each integration has a Kconfig switch (for example `CONFIG_KB_INT_DAIKIN`), so a build carries only what it needs.
- **Unit IDs are `<integration>:<id>`**, for example `daikin:a45b2c107f41`. HomeKit accessory IDs, Matter endpoints and MQTT topics are derived from it, so a unit's ID never changes.
- **Device kinds instead of one climate model.** `kb_core` defines kinds, each with its state and capabilities. The first release implements only `climate`. A kind such as dehumidifier or air purifier arrives with the integration that needs it, together with its HomeKit, Matter and MQTT mappings.
- **Integration-owned settings.** `kb_settings` stores each unit as its integration ID plus a versioned blob that only that integration reads.
- **Declared credentials.** An integration declares what a candidate needs before it can be added: nothing, a key of N digits, a password, or an account login. The setup page draws one generic credential sheet from that declaration, and Daikin's 13-digit adapter key is one case of it.
- **Scheduling stays in `kb_core`.** The integration states its minimum gap between requests per unit. `kb_core` serializes, merges and tracks health the same way for every integration.

Planned integrations after Daikin: Panasonic (Taiwan) over its Wi-Fi module's local TaiSEIA endpoint, then Hitachi (Taiwan), which has no known local protocol and so goes through its cloud ([roadmap.md](roadmap.md)). Panasonic adds the dehumidifier and air purifier kinds.

Interface sketch (draft; settle it with the Panasonic integration):

```c
typedef struct {
    const char *id;                                         // "daikin"
    esp_err_t (*discover)(kb_discover_cb cb, void *ctx);
    esp_err_t (*verify_credential)(const kb_candidate *c, const char *secret);
    esp_err_t (*open)(const kb_unit_cfg *cfg, kb_unit **out);
    esp_err_t (*poll)(kb_unit *u, kb_state *out);            // kb_core schedules and rate-limits
    esp_err_t (*apply)(kb_unit *u, const kb_change *change);
    void      (*close)(kb_unit *u);
} kb_integration_t;
```

**Where integrations live.** In this repository, as ESP-IDF components. If an integration ever needs its own release cycle or a second consumer, move it to its own repository with `git subtree split`, which keeps its history, and pull it in through the ESP-IDF Component Manager (a git dependency in `idf_component.yml`, or the component registry). Don't use git submodules.

## Boot sequence

1. Init NVS and `kb_settings` (migrate the schema when needed), then `kb_log`.
2. When a new image is pending verification, arm the OTA self-test timer.
3. `kb_net`: with no saved network, start the setup hotspot and captive DNS. Otherwise join as a station, and start mDNS (`kazebridge32-xxxx.local`) and SNTP.
4. `kb_web` starts in both cases and answers on both interfaces. Setup endpoints exist only until setup finishes (see [http-api.md](http-api.md#setup) for which side serves which).
5. With units configured: `main` registers the built-in integrations with `kb_core`, which starts polling, then the chosen platform starts (`kb_homekit` or `kb_matter`, never both), then `kb_mqtt` when enabled.
6. The OTA self-test passes once Wi-Fi is up and the expected units answer (see [firmware-update.md](firmware-update.md)).

## Wi-Fi and setup (`kb_net`)

- **AP+STA.** During setup the hotspot stays up while the station joins the chosen network. The page then shows the outcome live instead of losing the phone.
- **Handoff.** After joining, the page shows the station's IP address, and the rest of setup continues on the home network (Tasmota's pattern; [setup-flow.md](setup-flow.md#joined)). The web server tells the two sides apart by the client's address. `/api/reach` reports which side a request came from, so the hotspot page moves only once the phone is really on the home network.
- **Channel constraint.** An ESP32 has one radio, so in AP+STA mode the SoftAP follows the station's channel. When the station joins a network on a different channel, the hotspot moves and the phone may drop off briefly. Either restart the AP on the target network's channel (known from the scan) before joining, or make the page reconnect and re-read the status. Probably both. Test with real iOS and Android phones.
- **Failure classification.** Map disconnect reasons and timeouts to the three outcomes the UI distinguishes: wrong password (authentication failure or handshake timeout), network not found (no AP found), no IP (associated, but DHCP timed out).
- **2.4 GHz only.** Say so in the UI. Mixed-band SSIDs work through their 2.4 GHz side.
- **Hotspot lifecycle.** It stays up through the handoff, so the person can come back for the address, and turns off 5 minutes after setup finishes. When it comes back after a saved network stops working is an open question ([setup-flow.md](setup-flow.md#open-questions)).
- **Bridge ID.** The last 4 hex digits of the bridge's base MAC address (the Wi-Fi station MAC). Several bridges, and other ESP32 devices, can share one network, so every name the bridge shows or advertises carries this ID. ESP-IDF derives the SoftAP MAC as base + 1 by default, so always take the ID from the base MAC; otherwise the hotspot name and the hostname would differ by one digit. The ID is used in:
  - the hotspot SSID: `KazeBridge32-7F3A`;
  - the mDNS hostname: `kazebridge32-7f3a.local`;
  - the bridge name shown in Apple Home and Matter apps: `KazeBridge32 7F3A`;
  - the MQTT bridge topic: `<prefix>_7F3A`;
  - the label printed on the bridge.
- **mDNS.** The hostname is `kazebridge32-xxxx.local`, with no unsuffixed alias. Two bridges with the same last 4 MAC digits are unlikely. If mDNS probing still finds the name taken, the bridge takes the next free one, and the UI always shows the name the bridge actually got (`hostname` in [http-api.md](http-api.md)), never a name built from the ID.

## Settings (`kb_settings`)

- One NVS namespace per area, each with a schema version. Readers get typed structs, never raw NVS keys.
- Secrets: the Wi-Fi password, adapter keys and the MQTT password are stored, but the API never returns them. The admin password is stored only as a salted PBKDF2-SHA256 hash (mbedTLS).
- Factory data (HomeKit setup code and ID, Matter passcode, discriminator and attestation data) lives in its own `fctry` partition. Settings resets never touch it.

## Logging (`kb_log`)

- ESP-IDF log output is hooked (`esp_log_set_vprintf`) into a 64 KB ring buffer of complete lines.
- Lines carry a timestamp (wall clock once SNTP has synced, uptime before that), a level `I/W/E`, a short tag, and an English message.
- The web UI receives new lines over WebSocket and can fetch the buffer when the page opens.

## Flash and memory

- Both platform stacks are in the image, so an app slot must hold esp-matter, esp-homekit-sdk, TLS and the web UI. Assume **8 MB flash** until measured. Measure the image size in the first milestone, before committing to a module.
- Draft partition table: `nvs`, `otadata`, `phy_init`, `ota_0`, `ota_1` (equal size), `fctry`, plus room for NVS growth. No `factory` app partition, so both slots can be as large as possible.
- RAM: only one platform stack is running. Keep TLS sessions short-lived and avoid running several at once. Report current and lowest free heap on the Status page, so regressions show up in bug reports.
- Target chip (ESP32, ESP32-S3 or ESP32-C6) is not decided yet; see [roadmap.md](roadmap.md#open-questions).

## Security model

- **Setup mode** exposes only setup endpoints: on the hotspot, and after the handoff also on the home network, until setup finishes. Anyone on the home network could add units or pair during that window. It is short and ends at `done`.
- **After setup**, everything that changes state needs an admin session. A visitor on the LAN without the password sees only the password prompt.
- The admin password can be reset only with physical access (the 10-second button hold), and only the password is cleared.
- Network firmware updates are signature-checked. Serial flashing stays open (see the licence note in [firmware-update.md](firmware-update.md#licence-note-gpl-30)).
