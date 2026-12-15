# Architecture

KazeBridge32 is ESP-IDF firmware for a chip of the ESP32 family (ESP32, ESP32-S3, ESP32-C6) that sits on the home Wi-Fi network. It talks to Daikin Wi-Fi adapters over their local HTTP(S) protocols and exposes them to Apple Home (HomeKit) or Matter, and optionally to MQTT. A web UI served by the bridge handles first-time setup and later settings.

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
| `kb_settings` | Typed settings in NVS: Wi-Fi, units and keys, platform, UI language, admin password hash, MQTT; JSON documents that keep unknown keys; settings backup and restore | NVS |
| `kb_log` | 64 KB RAM ring buffer of log lines, hook on the ESP-IDF log output, live subscribers | none |
| `kb_net` | Wi-Fi AP+STA, scan, join with failure classification, setup hotspot lifecycle, captive DNS, Improv Wi-Fi over serial, mDNS hostname, SNTP | `kb_settings`, `kb_log` |
| `kb_core` | Brand-neutral device layer: unit registry, device kinds and their state models (climate first), polling schedule and rate limits, a task and command queue per unit with merging, health, state events | `kb_settings`, `kb_log` |
| `kb_int_daikin` | Daikin integration: UDP discovery and the dsiot, BRP069, AirBase, BRP072C and SkyFi protocols, translated into the climate kind | `kb_core` |
| `kb_homekit` | HAP bridge: one bridged accessory per unit | `kb_core`, `kb_settings` |
| `kb_matter` | Matter Aggregator: one bridged endpoint per unit | `kb_core`, `kb_settings` |
| `kb_mqtt` | Tasmota-style topics, Home Assistant discovery | `kb_core`, `kb_settings` |
| `kb_ota` | Release check for its own chip's asset, download and upload into the OTA slot, chip and signature checks, post-update self-test, rollback | `kb_net`, `kb_core` |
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
- **Per-unit serialization.** Requests to one unit go strictly one at a time, with the minimum gap its integration asks for. Commands that arrive while a request runs are merged into the next write. Units don't wait for each other: a slow or dead unit must not delay a command to another one. That is why **each unit has its own task**: it runs that unit's requests in order and waits out that unit's timeouts alone.
- **Platform layers are thin.** They translate between `kb_core`'s device kinds and their own data model. Everything protocol-specific stays in the integrations.
- **Health is part of the model.** Each unit tracks its last success, response time, errors today and last error. The Status page, the unit detail, MQTT LWT and the OTA self-test all read it.

## Integrations

An integration is one family of protocols together with its discovery, for example every Daikin Wi-Fi adapter (`kb_int_daikin`). The boundary is the protocol family, not the brand: Daikin alone speaks five protocols, while a cross-brand standard such as TaiSEIA would cover several brands with one integration.

- **Local network first.** An integration talks to the device over the local network whenever the device offers a usable local protocol. A cloud API is used only for devices or functions with no local path, and as a fallback when a local request fails. Units reached through a cloud are marked as such in the UI, because they stop working when the internet or the vendor's servers do.
- **Dependencies point inwards.** An integration depends only on `kb_core`'s public headers and ESP-IDF. HomeKit, Matter, MQTT and the web UI depend only on `kb_core`. Only `main/` knows which integrations exist, and it registers them at boot. Adding another air conditioner brand changes no platform code.
- **Several integrations on one bridge.** A bridge serves the units of every integration at once, side by side in the same HomeKit bridge or Matter aggregator. Nobody picks a brand, neither when flashing nor during setup, and a device of another brand can be added later without reflashing.
- **Every integration in the official image.** Each integration has a Kconfig switch (for example `CONFIG_KB_INT_DAIKIN`). Official release images turn all of them on, so the OTA release check never has to tell brand variants apart. The switches are for custom builds, for example to save flash on a 4 MB module.
- **Idle costs nothing.** An integration with no units allocates nothing at runtime: no task, no socket, no session. Discovery opens its sockets for the scan and closes them afterwards. A cloud integration starts its session only once an account is signed in.
- **Unit IDs are `<integration>:<id>`**, for example `daikin:001122aabbcc`. A unit's ID never changes. MQTT topics are derived from it. HomeKit accessory IDs and Matter endpoint numbers are stored with the unit instead ([stable platform IDs](#compatibility-across-versions)).
- **Device kinds instead of one climate model.** `kb_core` defines kinds, each with its state and capabilities: `climate`, `dehumidifier`, `air_purifier`, `ventilator` (heat exchangers) and `fan`. A kind arrives with the integration that needs it, together with its HomeKit, Matter and MQTT mappings. Kind names are stored in unit documents, so new kinds are appended and none is renamed.
- **Integration-owned settings.** `kb_settings` stores each unit as a JSON document. The document holds the unit ID, the shared fields, and an object that only the unit's integration reads ([compatibility](#compatibility-across-versions)).
- **Declared credentials.** An integration declares what a candidate needs before it can be added: nothing, a key of N digits, a password, or an account login. The setup page draws one generic credential sheet from that declaration, and Daikin's 13-digit adapter key is one case of it.
- **Scheduling stays in `kb_core`.** The integration states its minimum gap between requests per unit and the stack size its unit tasks need: TLS needs more. `kb_core` creates one task per unit and serializes, merges and tracks health the same way for every integration. An integration with a cloud account also runs one task for that account's session.

Planned integrations after Daikin:

- **Panasonic (Taiwan).** Cloud and local together, as in the reference plugin. Panasonic's cloud provides the device list, the names and each model's command list. Status and commands go to the Wi-Fi module's local TaiSEIA endpoint, and fall back to the cloud when a local request fails or the module can't be reached. Panasonic adds the dehumidifier and air purifier kinds.
- **Hitachi (Taiwan).** No local protocol is known, so it goes through its cloud.

Both are in [roadmap.md](roadmap.md).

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

An integration with a cloud account needs more than this sketch:

- start and stop around an account sign-in;
- for Hitachi, state pushed from the cloud instead of polled;
- a credential that belongs to the integration (the account) rather than to one unit (an adapter key).

Panasonic is the first to need an account, so settle this there.

**Where integrations live.** In this repository, as ESP-IDF components. If an integration ever needs its own release cycle or a second consumer, move it to its own repository with `git subtree split`, which keeps its history, and pull it in through the ESP-IDF Component Manager (a git dependency in `idf_component.yml`, or the component registry). Don't use git submodules.

## Boot sequence

1. Init NVS and `kb_settings`, which reads the JSON documents ([compatibility](#compatibility-across-versions)), then `kb_log`.
2. When a new image is pending verification, arm the OTA self-test timer.
3. `kb_net`: with no saved network, start the setup hotspot and captive DNS. Otherwise join as a station, and start mDNS (`kazebridge32-xxxx.local`) and SNTP.
4. `kb_web` starts in both cases and answers on both interfaces. Setup endpoints exist only until setup finishes (see [http-api.md](http-api.md#setup) for which side serves which).
5. With units configured: `main` registers the built-in integrations with `kb_core`, which starts polling, then the chosen platform starts (`kb_homekit` or `kb_matter`, never both), then `kb_mqtt` when enabled.
6. The OTA self-test passes once Wi-Fi is up and the expected units answer (see [firmware-update.md](firmware-update.md)).

## Wi-Fi and setup (`kb_net`)

- **AP+STA.** During setup the hotspot stays up while the station joins the chosen network. The page then shows the outcome live instead of losing the phone.
- **Handoff.** After joining, the page shows the station's IP address, and the rest of setup continues on the home network (Tasmota's pattern; [setup-flow.md](setup-flow.md#joined)). The web server tells the two sides apart by the client's address. `/api/reach` reports which side a request came from, so the hotspot page moves only once the phone is really on the home network.
- **Improv Wi-Fi over serial.** `kb_net` also answers Improv on the USB serial port, which carries the log output too. That is UART0 behind the board's USB-to-serial chip, or the chip's built-in USB Serial/JTAG port on ESP32-S3 and ESP32-C6 boards that use it. It reports the firmware name `KazeBridge32`, the version, the chip and the bridge name. It accepts a network and password, joins with the same failure classification as the setup page, and reports `http://<ip>/` ([setup-flow.md](setup-flow.md#wi-fi-from-the-installer)).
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

- One JSON document per area and per unit, stored in NVS. Readers get typed values through `kb_settings`, never raw NVS keys or JSON.
- Secrets: the Wi-Fi password, adapter keys and the MQTT password are stored, but the API never returns them. The admin password is stored only as a salted PBKDF2-SHA256 hash (mbedTLS).
- Factory data (HomeKit setup code and ID, Matter passcode, discriminator and attestation data) lives in its own `fctry` partition. Settings resets never touch it.

### Compatibility across versions

Settings and stored metadata must survive both directions: an update, and a return to an older version. That return can be the automatic rollback, the "Roll Back to X" button, an older signed `.bin` uploaded on the Firmware tab, or an older release installed from the browser without erasing ([firmware-update.md](firmware-update.md)). It can come long after the newer version wrote its data. Whichever version runs, it must not lose what another version stored. Every release can go back to any earlier release, as far back as the first one.

- **JSON documents.** Settings are stored as JSON documents, each in one NVS blob. Each bridge-wide area (network, platform, MQTT, UI language, admin password hash) has one document, and each unit has one. NVS keys are at most 15 characters, so documents live under short, permanent keys: area names, and slot keys such as `u00` for units, with the unit ID inside the document. The keys inside a document have no such limit.
- **Unknown keys are ignored, and kept.** A version reads the keys it knows and ignores the rest. When it saves a document, it changes only its own keys and writes every other key back as it found it. Otherwise an older version that saves one setting would drop what a newer version stored, and the data would be gone after the next upgrade. Firmware therefore edits the parsed document tree rather than serializing a struct of the fields it knows.
- **Missing keys take their default.** The default matches the behaviour from before the key existed.
- **Add, never change.** A key keeps its name, type and meaning for good. A new meaning gets a new key. A key that is no longer used stays reserved, and its name is never reused.
- **No migrations.** With these rules a document needs no schema version and no migration step. If a breaking change ever becomes unavoidable, the new form goes under a new key, and the old key keeps being written alongside it.
- **Safe writes.** A power cut during a save must leave the previous document intact. Check this against NVS's blob behaviour on the pinned ESP-IDF, or alternate between two keys.
- **Unknown integrations and kinds.** A unit whose integration or device kind this firmware lacks is kept as it is, and so is a unit whose document it can't use. This happens on an older version, or on a custom build without that integration. The unit shows on Status as not supported by this version, and isn't offered to HomeKit, Matter or MQTT. It comes back when firmware that knows it runs again.
- **Stable platform IDs.** Each unit's HomeKit accessory ID and Matter endpoint number are stored with the unit. An ID once given is never reused for another unit, even while an older version hides that unit, so rooms, scenes and automations in the home apps survive.
- **Caches versus choices.** Metadata the bridge can fetch again, such as a unit's model, adapter firmware or capabilities, may be dropped and rebuilt by asking the device. What the person entered or chose may not be dropped: names, the units they added, keys, the platform, MQTT settings.
- **Data owned by the SDKs.** ESP-IDF's Wi-Fi and NVS layers, `esp-matter` and `esp-homekit-sdk` keep their own data in their own formats. Before a release that bumps one of them, check its storage format: a rollback runs the old SDK on data the new one wrote. A broken Matter fabric or HomeKit pairing means pairing every controller again.
- **The partition table is fixed.** OTA doesn't rewrite it, so its layout and the size of `nvs` are settled before the first release, with room to grow. JSON takes more room than binary fields, so size `nvs` for the unit limit with a wide margin.
- **Tested both ways.** Each release adds the JSON documents it writes to the host-test fixtures. The current code must read every earlier release's fixtures (upgrade). CI also runs the previous release's reader on documents the current code writes, and checks that saving through it keeps the keys it doesn't know (downgrade).
- **Backup uses the same documents.** A settings backup is these documents as stored, unknown keys included, so it restores into newer and older versions alike ([settings-page.md](settings-page.md#settings-backup)).

## Logging (`kb_log`)

- ESP-IDF log output is hooked (`esp_log_set_vprintf`) into a 64 KB ring buffer of complete lines.
- Lines carry a timestamp (wall clock once SNTP has synced, uptime before that), a level `I/W/E`, a short tag, and an English message.
- The web UI receives new lines over WebSocket and can fetch the buffer when the page opens.

## Flash and memory

- Both platform stacks are in the image, so an app slot must hold esp-matter, esp-homekit-sdk, TLS and the web UI. Assume **8 MB flash** until measured. Measure the image size in the first milestone, before committing to a module.
- Draft partition table: `nvs`, `otadata`, `phy_init`, `ota_0`, `ota_1` (equal size), `fctry`, plus room for NVS growth. No `factory` app partition, so both slots can be as large as possible.
- RAM: only one platform stack is running. Keep TLS sessions short-lived and avoid running several at once. Proposed: integration requests over TLS go through one bridge-wide limit in `kb_core`, sized from measurements with OTA and MQTT in mind. A request over the limit waits its turn, and a cloud integration's permanent session counts against it ([roadmap.md](roadmap.md#open-questions)). Report current and lowest free heap on the Status page, so regressions show up in bug reports.
- **Units per bridge.** What runs out is counted in units, whatever their brands. The largest cost is each unit's task stack, which is larger for TLS integrations. Then come sockets, and Matter's dynamic endpoints, where extras such as a fan tile or an outdoor sensor each take an endpoint of their own ([homekit-matter.md](homekit-matter.md#matter)). The limit and how the UI shows it are open ([roadmap.md](roadmap.md#open-questions)).
- **Target chips: the ESP32 family**, as far as each chip can run the firmware: the classic ESP32, the ESP32-S3 and the ESP32-C6.
  - Each chip is its own build (`idf.py set-target`), with its own sdkconfig defaults, from the same source.
  - Milestone 0 builds all three and measures image size and free heap with each platform stack. A chip that can't run both stacks is dropped before the first release.
  - The unit limit is measured and set per chip. The classic ESP32 has the least free RAM.
  - Chip-specific code stays behind ESP-IDF's own abstractions.
  - Which modules, flash sizes and PSRAM to recommend per chip is open ([roadmap.md](roadmap.md#open-questions)).

## Security model

- **Setup mode** exposes only setup endpoints: on the hotspot, and after the handoff also on the home network, until setup finishes. Anyone on the home network could add units or pair during that window. It is short and ends at `done`.
- **After setup**, everything that changes state needs an admin session. A visitor on the LAN without the password sees only the password prompt.
- The admin password can be reset only with physical access (the 10-second button hold), and only the password is cleared.
- Network firmware updates are signature-checked. Serial flashing stays open (see the licence note in [firmware-update.md](firmware-update.md#licence-note-gpl-30)).
