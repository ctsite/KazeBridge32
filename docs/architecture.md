# Architecture

KazeBridge32 is ESP-IDF firmware for a chip of the ESP32 family (ESP32, ESP32-S3, ESP32-C6) that sits on the home Wi-Fi network. It reaches devices through four integrations: Daikin Wi-Fi adapters over their local HTTP(S) protocols, Panasonic (Taiwan) appliances through their CZ-T006/T007 Wi-Fi module on the local network with the Panasonic cloud for the device list and as a fallback, Hitachi (Taiwan) air conditioners through Hitachi's cloud, and appliances on Exosite's cloud (Hotai's dehumidifiers, set up in HOTAI Smart Home). It exposes them to Apple Home (HomeKit) or Matter, and optionally to MQTT. A web UI served by the bridge handles first-time setup and later settings.

This page describes the design as the firmware implements it. The firmware is written but has not run on real hardware yet. Update this page in the same change as code that diverges from it.

## Repository layout

```
CMakeLists.txt     ESP-IDF project root: reads the build options, links Matter in or leaves it out
partitions_*.csv   partition tables: partitions_8mb.csv, and partitions_4mb.csv for 4 MB builds without Matter
config/            sdkconfig defaults and the build options (user_config.h)
main/              app_main: boot sequence and wiring between components
components/        one ESP-IDF component per responsibility (below)
web/               web UI source, built into one gzipped HTML file
i18n/              the languages and UI strings of the web UI and the site, as data
tools/             SDK setup, build, build options, web bundle, site and release helpers
test/              host-side tests, device fixtures and settings fixtures
docs/              specifications, developer docs, and the user guide
site/              project website (GitHub Pages; English, 繁體中文, 日本語)
.github/workflows/ CI, firmware builds, release signing, Pages
```

`config/` holds:

- `sdkconfig.defaults`, shared by every build (8 MB flash);
- `sdkconfig.defaults.esp32`, `.esp32s3` and `.esp32c6`, which ESP-IDF adds for the chip being built (signing scheme, console, button pin);
- `sdkconfig.defaults.4mb` for the 4 MB ESP32 build, and `sdkconfig.defaults.matter` for builds with Matter;
- `sdkconfig.defaults.psram` for the 8 MB ESP32 and ESP32-S3 builds, with `.psram.esp32s3` for the S3's octal PSRAM;
- `user_config.h`, the build options, Tasmota style: which integrations, platforms and UI languages are built in, where updates come from, CA certificates for a self-signed update server or MQTT broker, first-boot presets for Wi-Fi and MQTT, a hotspot password, and limits. It holds the values of the official images. A custom build changes them in `config/user_config_override.h`, which git ignores (`user_config_override_sample.h` is the starting point). `tools/kb_config.py` reads both files when the build is configured and turns them into an sdkconfig fragment, a CMake file and the C header `kb_config_gen.h` (`KB_CFG_*`). See [custom-builds.md](guide/custom-builds.md).

Release images are signed by the release workflow in `.github/workflows/`, with keys kept in repository secrets. There is no factory-data tool: the firmware makes its own pairing codes ([settings](#settings-kb_settings)).

## Components

| Component | Owns | Depends on |
|---|---|---|
| `kb_settings` | Settings as JSON documents in NVS that keep unknown keys: Wi-Fi, setup progress, units, platform, UI language and time zone, admin password hash, MQTT, account sign-ins and tokens; settings backup and restore; boot count and restart reason; the pairing codes in the `fctry` partition | none (ESP-IDF's NVS) |
| `kb_log` | Ring buffer of log lines (16 KB of internal RAM, or 64 KB in PSRAM), hook on the ESP-IDF log output, live subscribers | none |
| `kb_net` | Wi-Fi AP+STA, scan, join with failure classification, setup hotspot lifecycle, captive DNS, Improv Wi-Fi over serial, the hostname (mDNS and DHCP), a static IPv4 address, SNTP and the time zone | `kb_settings` |
| `kb_core` | Brand-neutral device layer: unit registry, device kinds and their state models, the integration interface, polling schedule and rate limits, a task and command queue per unit with merging, health, state events, discovery, accounts, the bridge-wide TLS slots, and the registry of platforms (HomeKit, Matter) | `kb_settings` |
| `kb_int_daikin` | Daikin integration: UDP discovery and the dsiot, BRP069, AirBase, BRP072C and SkyFi protocols, translated into the climate kind | `kb_core` |
| `kb_int_panasonic` | Panasonic (Taiwan) integration: the Smart App cloud account and device list, SSDP discovery of the CZ-T006/T007 module, TaiSEIA over HTTP, command-list profiles, translated into the climate, dehumidifier, air purifier, ventilator and fan kinds | `kb_core` |
| `kb_int_hitachi` | Hitachi (Taiwan) integration: AWS Cognito sign-in, the device list, AWS IoT MQTT over WebSocket, translated into the climate kind | `kb_core` |
| `kb_int_exosite` | Exosite cloud integration: sign-in to the app's solution, the device list, state and commands over one WebSocket, translated into the dehumidifier kind | `kb_core` |
| `kb_homekit` | HAP bridge: one bridged accessory per unit | `kb_core`, `kb_net`, `kb_ota`, `kb_settings` |
| `kb_matter` | Matter Aggregator: one bridged endpoint per unit (only in images with Matter) | `kb_core`, `kb_net`, `kb_settings` |
| `kb_mqtt` | Tasmota-style topics, Home Assistant discovery | `kb_core`, `kb_net`, `kb_settings` |
| `kb_ota` | Release check for its own build's asset, download and upload into the OTA slot, chip, flash-size and signature checks, post-update self-test, rollback | `kb_core`, `kb_net`, `kb_settings` |
| `kb_web` | HTTP server on port 80, the embedded UI, REST API, WebSocket push, admin sessions | `kb_core`, `kb_settings`, `kb_log`, `kb_net`, `kb_mqtt`, `kb_ota` |
| `kb_button` | Button handling: 10-second hold clears the admin password and returns the IP address settings to automatic | `kb_settings` |

The column lists project components only, from each component's `CMakeLists.txt`. `kb_web` reaches HomeKit and Matter through `kb_core`'s platform interface (`kb_platform.h`), never directly. `main/` wires the rest together: it registers the integrations and platforms, and hands `kb_button` the function that ends the web sessions.

Each component directory has a README with its scope. Specs: [setup-flow.md](setup-flow.md), [settings-page.md](settings-page.md), [daikin-protocols.md](daikin-protocols.md), [panasonic-protocols.md](panasonic-protocols.md), [hitachi-protocols.md](hitachi-protocols.md), [exosite-protocols.md](exosite-protocols.md), [homekit-matter.md](homekit-matter.md), [mqtt.md](mqtt.md), [firmware-update.md](firmware-update.md), [http-api.md](http-api.md).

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
- **Per-unit serialization.** Requests to one unit go strictly one at a time, with the minimum gap its integration asks for. Commands that arrive while a request runs are merged into the next write. Units don't wait for each other: a slow or dead unit must not delay a command to another one. That is why, on a full bridge, **each unit has its own task**: it runs that unit's requests in order and waits out that unit's timeouts alone.
- **Shared tasks on a reduced bridge.** A [reduced bridge](#full-and-reduced-bridges) has no room for a stack per unit, so its units share two tasks (user's decision, 2026-12-17): one polls every unit in turn, each when it is due, and one runs commands. A unit still has one request at a time, with its gap: a command waits for a poll of its own unit that is already running, never for another unit's poll. Commands to different units go one after another, so a command to a unit that isn't answering holds up the commands behind it for one timeout, and a unit that stops answering delays the others' polls by one timeout each time it is polled, which drops to every 2 minutes while it is offline. Six units on a classic ESP32 saved about 22 KB this way (measured 2026-12-17).
- **Platform layers are thin.** They translate between `kb_core`'s device kinds and their own data model. Everything protocol-specific stays in the integrations.
- **Health is part of the model.** Each unit tracks its last success, response time, errors today and last error. The Status page, the unit detail, MQTT LWT and the OTA self-test all read it.

## Integrations

An integration is one family of protocols together with its discovery, for example every Daikin Wi-Fi adapter (`kb_int_daikin`). The boundary is the protocol family, not the brand: Daikin alone speaks five protocols, while a cross-brand standard such as TaiSEIA would cover several brands with one integration.

- **Local network first.** An integration talks to the device over the local network whenever the device offers a usable local protocol. A cloud API is used only for devices or functions with no local path, and as a fallback when a local request fails. Units reached through a cloud are marked as such in the UI, because they stop working when the internet or the vendor's servers do.
- **Dependencies point inwards.** An integration depends only on `kb_core`'s public headers and ESP-IDF. HomeKit, Matter, MQTT and the web UI reach devices only through `kb_core`, and never depend on an integration. Only `main/` knows which integrations exist, and it registers them at boot. Adding another air conditioner brand changes no platform code.
- **Several integrations on one bridge.** A bridge serves the units of every integration at once, side by side in the same HomeKit bridge or Matter aggregator. Nobody picks a brand, neither when flashing nor during setup, and a device of another brand can be added later without reflashing. A reduced bridge serves Daikin units with a DSIOT adapter only ([below](#full-and-reduced-bridges)).
- **Every integration in the official image.** Each integration has a Kconfig switch (`CONFIG_KB_INT_DAIKIN`, `CONFIG_KB_INT_PANASONIC`, `CONFIG_KB_INT_HITACHI`, `CONFIG_KB_INT_EXOSITE`), set from the build options (`KB_INT_*` in `config/user_config.h`). Official release images turn all of them on, except the 4 MB build, which leaves out what a [reduced bridge](#full-and-reduced-bridges) never runs; it is a build of its own anyway, so the OTA release check still has no brand variants to tell apart. Otherwise the switches are for custom builds.
- **Idle costs nothing.** An integration with no units allocates nothing at runtime: no task, no socket, no session. Discovery opens its sockets for the scan and closes them afterwards. A cloud integration starts its session only once an account is signed in, and connects only while the account has units or discovery needs its device list: a signed-in account without units keeps no connection (user's decision, 2026-12-19). Its session task runs only then too: it starts when the first unit opens, which happens once the network is up, or when discovery wants the list, and ends a minute after neither needs it, so an idle account holds no task stack (8 KB of internal RAM each for Hitachi and Exosite) and makes no request before the bridge has an address.
- **Unit IDs are `<integration>:<id>`**, for example `daikin:001122aabbcc`. A unit's ID never changes. The HomeKit accessory ID, the Matter endpoint number and the MQTT topic part are stored with the unit ([stable platform IDs](#compatibility-across-versions), [unit topic part](mqtt.md#unit-topic-part)).
- **Device kinds instead of one climate model.** `kb_core` defines kinds, each with its state and capabilities: `climate`, `dehumidifier`, `air_purifier`, `ventilator` (heat exchangers) and `fan`. A kind arrives with the integration that needs it, together with its HomeKit, Matter and MQTT mappings. Kind names are stored in unit documents, so new kinds are appended and none is renamed.
- **Integration-owned settings.** `kb_settings` stores each unit as a JSON document. The document holds the unit ID, the shared fields, and an object that only the unit's integration reads ([compatibility](#compatibility-across-versions)).
- **Declared credentials.** An integration declares what a candidate needs before it can be added: nothing, a key of N digits, or a password. Daikin's 13-digit adapter key and SkyFi password are the cases so far. An account login is declared separately, because it belongs to the whole integration rather than to one unit. The setup page draws one generic credential sheet from these declarations.
- **Scheduling stays in `kb_core`.** The integration states its minimum gap between requests per unit, its poll interval, and the stack size its unit tasks need: TLS needs more. `kb_core` creates one task per unit on a full bridge, or the two shared tasks on a reduced one ([data flow](#data-flow)), and serializes, merges and tracks health the same way for every integration. An integration with a cloud account runs its own task for that account's session.

The three integrations:

- **Daikin** (`kb_int_daikin`). Local network only: UDP discovery and five HTTP(S) protocols ([daikin-protocols.md](daikin-protocols.md)).
- **Panasonic (Taiwan)** (`kb_int_panasonic`). Cloud and local together, as in the reference plugin. Panasonic's cloud provides the device list, the names and each model's command list. Status and commands go to the Wi-Fi module's local TaiSEIA endpoint, and fall back to the cloud when a local request fails or the module can't be reached. Panasonic brings the dehumidifier, air purifier, ventilator (heat exchanger) and fan kinds ([panasonic-protocols.md](panasonic-protocols.md)).
- **Hitachi (Taiwan)** (`kb_int_hitachi`). No local protocol is known, so it goes through its cloud: state is pushed over MQTT and wakes the unit's poll ([hitachi-protocols.md](hitachi-protocols.md)).
- **Exosite** (`kb_int_exosite`). Appliances whose app runs on Exosite's platform, HOTAI Smart Home first. No local protocol is known, so it goes through the app's cloud: one WebSocket lists the devices, pushes their changes, which wake the unit's poll, and takes commands ([exosite-protocols.md](exosite-protocols.md)).

The interface is `kb_integration_t` in `components/kb_core/include/kb_integration.h`. In short:

- **Fields.** `id` (the unit ID prefix), `brand` (shown in the UI, never translated), `unit_stack` (with an optional `unit_stack_for` that picks a larger stack per unit, such as a TLS adapter's), `min_gap_ms`, `poll_ms`, and `account` (the account declaration: whether the user name is an email or a phone number, and the longest password; `NULL` without an account).
- **`discover`** reports candidates through a callback, within a time limit, closing every socket it opened. **`probe`** does the same for one address that discovery can't reach. Each candidate carries its ID, name, kind, status (ready, needs a credential, unsupported with a reason such as `cloud_only`), whether it is reached through a cloud, and the integration's own object for the unit document.
- **`verify_credential`** checks a key or password and stores what the unit needs in the candidate's object.
- **`open`** and **`close`** create and free the per-unit state in the task that runs the unit: its own, or a shared one on a reduced bridge. No integration assumes a task of its own per unit.
- **`poll`** fills the unit's state and capabilities (`kb_caps_t`: modes, fan speeds, swing axes, features, readings, ranges). It returns `KB_POLL_SKIPPED` when the poll wasn't made for a reason outside the unit, such as a busy shared cloud; health and state then stay as they were.
- **`apply`** writes one merged change; `kb_core` then polls again soon after.
- **`account_sign_in`**, **`account_start`** and **`account_stop`** check a login and run the account's session around it.

`kb_core` also offers calls to integrations: connection details and errors for the unit page, a per-unit gap or poll interval, the cloud-reached flag, saving the unit's object, finding a unit and asking for a poll (for pushed state), the TLS slots, the bridge MAC, whether the clock is set, and the account and token documents.

**Where integrations live.** In this repository, as ESP-IDF components. If an integration ever needs its own release cycle or a second consumer, move it to its own repository with `git subtree split`, which keeps its history, and pull it in through the ESP-IDF Component Manager (a git dependency in `idf_component.yml`, or the component registry). Don't use git submodules.

## Full and reduced bridges

A bridge offers every feature when its RAM and flash are enough for them, and a reduced set when they aren't (user's decision, 2026-12-17, after a classic ESP32 without PSRAM ran out of memory signing in to cloud accounts).

| | Full | Reduced |
|---|---|---|
| Devices | Every integration: every Daikin adapter, Panasonic, Hitachi, Exosite | Daikin air conditioners with a DSIOT adapter only (`dsiot`, [daikin-protocols.md](daikin-protocols.md)) |
| Accounts | Panasonic, Hitachi and Exosite | None, and no account brand appears |
| MQTT | With or without TLS | Without TLS |
| Platform | HomeKit or Matter, as the build carries them | The same; the 4 MB build has HomeKit only |
| Unit tasks | One per unit | Two shared: polls in turn, and commands ([data flow](#data-flow)) |

- **Which one is decided at boot** and never stored, so one image runs either way, and upgrading or moving settings to another bridge loses nothing:
  - The 4 MB build (`esp32-4mb`) is always reduced. Its app slot has no room for the rest, which it leaves out (`CONFIG_KB_REDUCED_ONLY` in `config/sdkconfig.defaults.4mb` turns Panasonic, Hitachi and Exosite off).
  - Otherwise, PSRAM found at boot makes the bridge full.
  - Without PSRAM it is reduced, unless its chip's internal RAM has been measured to be enough for a full bridge (`CONFIG_KB_FULL_WITHOUT_PSRAM`, off until a measurement turns it on for a chip). The classic ESP32 isn't: with six units and HomeKit about 48 KB stay free, while one TLS handshake to a cloud takes 25–37 KB at its peak (Panasonic's chain, which ends in an RSA-4096 root, the most), on top of the sign-in's own task, and a signed-in Hitachi account keeps a TLS connection and two tasks, about 40 KB, for as long as it runs (measured 2026-12-17). An ESP32-S3 without PSRAM and the ESP32-C6, which has no PSRAM at all, run reduced until they are measured ([roadmap.md](roadmap.md#open-questions)).
- **Official images enable PSRAM and carry on without it** (`CONFIG_SPIRAM` with `CONFIG_SPIRAM_IGNORE_NOTFOUND`): quad PSRAM on the classic ESP32 (WROVER modules), octal on the ESP32-S3 (R8 modules, such as N16R8). An ESP32-S3 with quad PSRAM (R2) isn't found, so it runs reduced. What depends on PSRAM (the log ring, poll slots, TLS slots, the unit limit) follows what is found at boot, not the build options: `kb_core_edition()` and its limits are settled in `kb_core_init`.
- **What a reduced bridge does with the rest.**
  - `main` registers Daikin only, and Daikin's discovery reports adapters other than DSIOT as unsupported with the reason `needs_full`, so a device found on the network is still listed and explained.
  - Panasonic, Hitachi and Exosite don't appear anywhere: no section on Discover, no Accounts group, no sign-in.
  - Units and accounts it doesn't run, restored from a full bridge or left by a board whose PSRAM stopped answering, are kept and shown as unsupported ("Needs a bridge with more memory"), never deleted, so they are back on a full bridge ([compatibility](#compatibility-across-versions)).
  - An MQTT document with TLS on is kept; MQTT stays off with the error `needs_full`, and the TLS switch isn't offered.
- **People are told.** `/api/info` reports `edition` (`full` or `reduced`) and why (`flash`, `no_psram`). Bridge information shows it, and on a reduced bridge Discover and Add Devices say in one line that it controls Daikin air conditioners with a DSIOT adapter only. The website's install page explains both and which boards make a full bridge, and the web installer warns before installing when a board will run reduced ([firmware-update.md](firmware-update.md#first-install-from-the-browser)).

## Boot sequence

`app_main` in `main/kazebridge32.c`:

1. `kb_log` hooks the ESP-IDF log output first, so every later line lands in the ring buffer.
2. `kb_settings` opens NVS and counts the start. When NVS can't be read (for example, it was written by a newer ESP-IDF), the bridge starts without stored settings, as a new bridge would, so the web UI and serial flashing stay reachable. A log line gives the version, the chip, the start count and the restart reason; a custom build also logs which build options differ from the official ones (names only, never values).
3. `kb_ota` notes whether this image is on trial (pending verification) and which version is in the other slot.
4. **Presets.** The first-boot presets from the build options are saved: the Wi-Fi network when none is saved, and the MQTT settings when no MQTT document exists. Saved settings always win.
5. `kb_net` initializes the network interfaces and the Wi-Fi driver, which keeps nothing in its own storage, and derives the bridge ID and names from the base MAC. The stored time zone is applied, and the platform document gets its first free accessory ID.
6. `kb_core` loads the unit documents. `main` then checks for PSRAM, which settles the [edition](#full-and-reduced-bridges), and registers every integration built in (each under its `CONFIG_KB_INT_*` switch) that the edition runs, and every platform in the image (HomeKit always, Matter when linked in).
7. `kb_net` starts Wi-Fi. With a saved network and setup finished, it runs as a station only. Otherwise it starts the setup hotspot and captive DNS (AP+STA), and joins the saved network if there is one. mDNS (`kazebridge32-xxxx.local`, or the name the bridge was given) and SNTP start once the station has an address. Improv Wi-Fi starts on the serial port.
8. `kb_web` starts and answers on both interfaces. Setup endpoints exist only until setup finishes (see [http-api.md](http-api.md) for which side serves which).
9. `kb_core` starts: a unit whose integration or kind this image lacks is marked unsupported, signed-in accounts start their sessions, and each supported unit gets its task.
10. The chosen platform starts (`kb_homekit` or `kb_matter`, never both), if one has been chosen. `kb_mqtt` starts its task only when MQTT is enabled (or once it is enabled later). `kb_button` reads the button from a timer.
11. On a trial image, the OTA self-test starts. It passes once Wi-Fi is up and the expected units answer (see [firmware-update.md](firmware-update.md)).

## Wi-Fi and setup (`kb_net`)

- **AP+STA.** During setup the hotspot stays up while the station joins the chosen network. The page then shows the outcome live instead of losing the phone.
- **Handoff.** After joining, the page shows the station's IP address, and the rest of setup continues on the home network (Tasmota's pattern; [setup-flow.md](setup-flow.md#joined)). The web server tells the two sides apart by the client's address. `/api/reach` reports which side a request came from, so the hotspot page moves only once the phone is really on the home network.
- **Improv Wi-Fi over serial.** `kb_net` also answers Improv on the USB serial port, which carries the log output too. That is UART0 behind the board's USB-to-serial chip, or the chip's built-in USB Serial/JTAG port on ESP32-S3 and ESP32-C6 boards that use it. It reports the firmware name (`KazeBridge32`, or `KazeBridge32 (4 MB)` for the 4 MB build, from `CONFIG_KB_FIRMWARE_NAME`), the version, the chip and the bridge name. It accepts a network and password and joins it as the setup page does, then reports `http://<ip>/` ([setup-flow.md](setup-flow.md#wi-fi-from-the-installer)). Improv has a single error for a failed join, so every failure (wrong password, network not found, no IP) is reported as "unable to connect"; the log tells them apart. An SSID over 32 bytes or a password over 63 bytes is refused as an invalid request.
- **Channel constraint.** An ESP32 has one radio, so in AP+STA mode the SoftAP follows the station's channel. When the station joins a network on a different channel, the hotspot moves and the phone may drop off briefly. The hotspot always starts on channel 1, and the page survives the move by reconnecting and reading the status again; the AP is not restarted on the target network's channel. Test this with real iOS and Android phones.
- **Failure classification.** Map disconnect reasons and timeouts to the three outcomes the UI distinguishes: wrong password (authentication failure or handshake timeout), network not found (no AP found), no IP (associated, but DHCP timed out).
- **2.4 GHz only.** Say so in the UI. Mixed-band SSIDs work through their 2.4 GHz side.
- **Hotspot lifecycle.** It stays up through the handoff, so the person can come back for the address, and turns off 5 minutes after setup finishes. A setup that is never finished doesn't keep it up for good: it turns off 30 minutes after the station joined the network. It comes back when the saved network has been unreachable for 5 minutes (also right after a start), so the bridge can still be reached when the router or password changed, and after setup it turns off again 5 minutes after the network is back. The roadmap lists this as a proposed default ([roadmap.md](roadmap.md)). It is open unless the build options give it a password (`KB_HOTSPOT_PASSWORD`, WPA2).
- **Bridge ID.** The last 4 hex digits of the bridge's base MAC address (the Wi-Fi station MAC). Several bridges, and other ESP32 devices, can share one network, so every name the bridge shows or advertises carries this ID. ESP-IDF derives the SoftAP MAC as base + 1 by default, so always take the ID from the base MAC; otherwise the hotspot name and the hostname would differ by one digit. The ID is used in:
  - the hotspot SSID: `KazeBridge32-7F3A`;
  - the default hostname: `kazebridge32-7f3a.local`, until the person names the bridge ([setup-flow.md](setup-flow.md#name));
  - the bridge name shown in Apple Home and Matter apps: `KazeBridge32 7F3A`;
  - the MQTT device topic: `kaze_7F3A`, unless named on the MQTT tab;
  - the label printed on the bridge.
- **Hostname.** By default `kazebridge32-xxxx`, with no unsuffixed alias. Two bridges with the same last 4 MAC digits are unlikely. The person can name the bridge during setup or later (`net.host`): 1 to 32 characters of `a`–`z`, digits and hyphens, ESP-IDF's hostname limit. The name is the bridge's hostname only, for mDNS and the DHCP hostname option; the hotspot, Apple Home, Matter and MQTT keep the bridge ID. A new name takes effect at once in mDNS (the delegated hostname too, when Matter runs its own mDNS) and at the next address renewal on the router. If mDNS probing finds the name taken, the bridge takes the next free one, and the UI always shows the name the bridge actually got (`hostname` in [http-api.md](http-api.md)), never a name built from the ID or the settings.
- **Static IPv4.** The settings may hold a static address for the saved network (`net.ipv4`, with the SSID it belongs to). On joining that network the station stops its DHCP client and sets the address, mask, gateway and DNS server; ESP-IDF then raises the same got-IP event as DHCP does, so the rest of `kb_net` sees no difference. Joining another network, from the setup page or Improv, drops the static address, and so does the 10-second button hold. A change from the settings page applies about a second after the reply.

## Settings (`kb_settings`)

- One JSON document per area and per unit, stored in NVS: `net` (Wi-Fi network, hostname, static IPv4 address), `setup` (setup progress), `plat` (platform and ID counters), `ui` (UI language and time zone: the zone's name, its POSIX rule, and the UTC offset older versions read), `admin` (admin password hash, or `declined` when the person chose to go without one), `mqtt`, `ota` (the update channel), `u00`, `u01`… (one per unit), `a_<integration>` (an account sign-in) and `t_<integration>` (that account's tokens). Components load a document as a parsed tree, change their own keys, and save the tree; none of them touches NVS keys directly.
- Secrets: the Wi-Fi password, adapter keys and passwords, account passwords and the MQTT password are stored, but the API never returns them. The admin password is stored only as a salted PBKDF2-SHA256 hash (mbedTLS). Account tokens are left out of settings backups, because signing in again gets new ones.
- Pairing codes (HomeKit setup code and setup ID; Matter passcode, discriminator and salt) live in their own `fctry` partition. There is no factory provisioning: the firmware makes them the first time each platform starts (HomeKit's also when its pairing code is first asked for) and writes them there. Settings resets, backups and restores never touch them; only erasing the flash makes new ones. The roadmap lists this as a proposed default ([roadmap.md](roadmap.md)).
- System records (start count, the reason for a deliberate restart, the units an update's self-test waits for) live in their own NVS namespace, outside the settings and the backups.

### Compatibility across versions

Settings and stored metadata must survive both directions: an update, and a return to an older version. That return can be the automatic rollback, an older signed `.bin` uploaded on the Firmware tab, or an older release installed from the browser without erasing ([firmware-update.md](firmware-update.md)). It can come long after the newer version wrote its data. Whichever version runs, it must not lose what another version stored. Every release can go back to any earlier release, as far back as the first one.

- **JSON documents.** Settings are stored as JSON documents, each in one NVS blob. Each bridge-wide area (network, platform, MQTT, UI language, admin password hash) has one document, and each unit has one. NVS keys are at most 15 characters, so documents live under short, permanent keys: area names, and slot keys such as `u00` for units, with the unit ID inside the document. The keys inside a document have no such limit.
- **Unknown keys are ignored, and kept.** A version reads the keys it knows and ignores the rest. When it saves a document, it changes only its own keys and writes every other key back as it found it. Otherwise an older version that saves one setting would drop what a newer version stored, and the data would be gone after the next upgrade. Firmware therefore edits the parsed document tree rather than serializing a struct of the fields it knows.
- **Missing keys take their default.** The default matches the behaviour from before the key existed.
- **Add, never change.** A key keeps its name, type and meaning for good. A new meaning gets a new key. A key that is no longer used stays reserved, and its name is never reused.
- **No migrations.** With these rules a document needs no schema version and no migration step. If a breaking change ever becomes unavoidable, the new form goes under a new key, and the old key keeps being written alongside it.
- **Safe writes.** A power cut during a save must leave the previous document intact. `kb_settings` relies on NVS for this: NVS writes the new blob completely before it drops the old one. Confirm this on the pinned ESP-IDF whenever it is bumped.
- **Unknown integrations and kinds.** A unit whose integration or device kind this firmware lacks is kept as it is, and so is a unit whose document it can't use. This happens on an older version, or on a custom build without that integration. The unit shows on Status as not supported by this version, and isn't offered to HomeKit or Matter. Over MQTT it keeps its retained `LWT` topic, which stays `Offline`, but gets no `STATE` and no Home Assistant discovery config, and commands to it are refused ([mqtt.md](mqtt.md)). It comes back when firmware that knows it runs again.
- **Stable platform IDs.** Each unit's HomeKit accessory ID and Matter endpoint number are stored with the unit. An ID once given is never reused for another unit, even while an older version hides that unit, so rooms, scenes and automations in the home apps survive.
- **Caches versus choices.** Metadata the bridge can fetch again, such as a unit's model, adapter firmware or capabilities, may be dropped and rebuilt by asking the device. What the person entered or chose may not be dropped: names, the units they added, keys, the platform, MQTT settings.
- **Data owned by the SDKs.** ESP-IDF's Wi-Fi and NVS layers, `esp-matter` and `esp-homekit-sdk` keep their own data in their own formats. Before a release that bumps one of them, check its storage format: a rollback runs the old SDK on data the new one wrote. A broken Matter fabric or HomeKit pairing means pairing every controller again.
- **The partition table is fixed.** OTA doesn't rewrite it, so its layout and the size of `nvs` are settled before the first release, with room to grow. JSON takes more room than binary fields, so `nvs` is sized for the unit limit with a wide margin: 128 KB in the 8 MB table, 64 KB in the 4 MB one.
- **Tested both ways.** Each release adds the JSON documents it writes to the host-test fixtures (`test/fixtures/settings/<version>/`). The current code must read every earlier release's fixtures (upgrade). The host tests also check that a document written by a newer version keeps its unknown keys when this version edits it. Running the previous release's reader on documents the current code writes (downgrade) is planned for CI once there is a first release to run.
- **Backup uses the same documents.** A settings backup is these documents as stored, unknown keys included, so it restores into newer and older versions alike ([settings-page.md](settings-page.md#settings-backup)).

## Logging (`kb_log`)

- ESP-IDF log output is hooked (`esp_log_set_vprintf`) into a ring buffer of complete lines: 64 KB in PSRAM, or 16 KB of internal RAM on a board without it, about 200 lines. A classic ESP32 without PSRAM needs the rest for its units and the platform ([memory](#flash-and-memory)).
- Lines carry a timestamp, a level `I/W/E`, a short tag, and an English message. The timestamp is the wall clock once the clock reads later than September 2020, uptime before that. The clock is set by SNTP, or, until SNTP has synced, from the browser (`PUT /api/time`, which takes only times from late 2023 on).
- Tags: `boot`, `wifi`, `poll`, `http`, `cloud`, `mqtt`, `hap`, `matter`, `ota`.
- The web UI receives new lines over WebSocket and can fetch the buffer when the page opens.

## Flash and memory

- Both platform stacks are in the 8 MB images, so an app slot must hold esp-matter, esp-homekit-sdk, TLS and the web UI. The 4 MB ESP32 build leaves Matter out, and so can a custom build (`KB_MATTER 0`). Measure the image sizes before committing to a module.
- The partition tables are fixed: `partitions_8mb.csv` (`nvs` 128 KB, `otadata`, `phy_init`, `fctry` 24 KB, `ota_0` and `ota_1` of 3.75 MB each) and `partitions_4mb.csv` (`nvs` 64 KB, the same small partitions, `ota_0` and `ota_1` of 1.875 MB each). There is no `factory` app partition, so both slots can be as large as possible.
- RAM: only one platform stack is running. TLS sessions are expensive, so every TLS user holds one of a bridge-wide number of slots in `kb_core` (`CONFIG_KB_TLS_SLOTS`: 2 without PSRAM, 4 with it). A request over the limit waits its turn. Daikin BRP072C sessions, Panasonic cloud requests, Hitachi's and Exosite's sessions and discovery, MQTT over TLS and OTA all take slots; Hitachi's and Exosite's permanent connections and an MQTT TLS connection each hold one for as long as they are up. **Connection limit** (user's decision, 2026-12-19): all slots but one may be kept by such connections, so requests always have one. An integration declares whether its signed-in account keeps one (`keeps_tls`, Hitachi and Exosite); it counts only while the account has units, since one without keeps no connection. MQTT counts while it is on with TLS. Adding an account's first unit, a sign-in, or an MQTT save that would go past the limit is refused before anything is sent (`connection_limit`), and the page says to sign out of another account. Nothing stored is refused at boot. With today's brands and 4 slots every combination fits (two accounts plus MQTT keep 3), so the limit shows on a full bridge with 3 slots, or once more brands keep connections. TLS connections don't keep the server's certificate after the handshake (`CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE` off, about 4 KB less per open connection; only an error message read it). Measured on an ESP32-S3 with PSRAM (2026-12-19): an open connection costs about 8 KB of internal RAM, a handshake about 21 KB while it runs, and starting discovery in every integration at once took internal RAM from about 98 KB free to about 18 KB for a second, with no allocation failing. So one task now searches the integrations in turn, in registration order, and a search an account's sign-in asks for waits its turn in the same queue (user's decision, 2026-12-19); sampled the same way (every 100 ms), internal RAM then stayed above about 70 KB free, and a full search took about 14 s instead of 7. Sampling misses short dips: the allocator's own low-water mark over a search in turn was about 40 KB. The size is a proposed default ([roadmap.md](roadmap.md#open-questions)). Report current and lowest free heap on the Status page, so regressions show up in bug reports.
- **Units per bridge.** What runs out is counted in units, whatever their brands. On a full bridge the largest cost is each unit's task stack, which is larger for TLS integrations; on a reduced bridge the units share two tasks, so a unit costs its state alone. Then come sockets and Matter's dynamic endpoints. Matter uses one endpoint per unit, with no extra endpoints for fan tiles or sensors ([homekit-matter.md](homekit-matter.md#matter)); its table of dynamic endpoints also holds the root and the aggregator, so it has room for the unit limit plus two (`CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT`, 26, which `tools/kb_config.py` raises for a custom limit; 0.3 had 24, so units 23 and 24 got no endpoint). `CONFIG_KB_MAX_UNITS` sets the limit: 8 on a classic ESP32 without PSRAM (user's decision, 2026-12-17, from the measurement below), 12 on one with PSRAM, and 24 on the other chips, the last two proposed until measured ([roadmap.md](roadmap.md#open-questions)). Below the limit, memory decides.
- **Measured on a classic ESP32 without PSRAM** (the 4 MB build, 2026-12-17): about 254 KB of internal RAM is free when `app_main` starts. Wi-Fi takes about 40 KB, the network services and the web server about 45 KB, each Daikin unit about 5.5 KB, and HomeKit about 34.5 KB plus 2.4 KB per accessory. With six units, HomeKit and the setup hotspot, about 48 KB stay free, and a poll, a page load and Wi-Fi's receive buffers together dip to about 18 KB. 0.1.0, with a 64 KB log buffer and every unit polling at the same moment, ran out: Wi-Fi could no longer receive, and the page never loaded.
- **PSRAM first where it is there.** Internal RAM is what runs short on a full bridge: Wi-Fi, TLS and every task stack need it, while malloc sends blocks under 4 KB there too (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL`). Two users of many small blocks therefore prefer PSRAM and fall back to internal RAM when there is none or it is full, so one image still serves boards without PSRAM: cJSON (settings, device lists, the found list and API answers; `cJSON_InitHooks` in `main/` when PSRAM is found), and esp-matter's data model, several KB per bridged unit, which its own options put in internal RAM only or PSRAM only (the linker sends its allocator to `kb_matter.cpp` instead). Measured on an ESP32-S3 with Matter, five Hitachi units and one Exosite unit (2026-12-19): 79 KB of internal RAM free after a start instead of 44 KB, and discoveries stayed above about 36 KB. Task stacks stay in internal RAM, since a task whose stack is in PSRAM can't write to flash.
- **Memory is kept for what must always work.** A unit starts, and can be added, only while the internal RAM left after it covers the network, the web UI and a TLS session (40 KB), plus what the platform still needs: one more accessory or endpoint when it runs, all of it when it doesn't yet (`mem_base` and `mem_per_unit` in `kb_platform_t`). A unit that doesn't fit at a start stays in the list as not responding, "Not enough memory"; adding one is refused as `unit_limit`. So the web UI and firmware updates stay reachable whatever is stored. HomeKit also checks its own need before it starts, and a platform that fails to start during setup isn't kept as the choice.
- **Polls take turns** where memory is short. On a reduced bridge the shared poll task does this by itself. On a full bridge: units make their first request once the station has an address, 2 s apart, and only `CONFIG_KB_POLL_SLOTS` units whose last poll succeeded poll at once (1 on a classic ESP32 without PSRAM, 2 on the other chips without it, 4 with it). A reply needs several KB for a moment. Commands never wait for a slot. A unit whose last poll failed polls without one, since it holds little memory while it waits for an answer, so a unit that stops answering holds up the others for one request timeout at most. Integrations size a reply's buffer from its `Content-Length` rather than doubling into it.
- **Target chips: the ESP32 family**, as far as each chip can run the firmware: the classic ESP32, the ESP32-S3 and the ESP32-C6.
  - Each chip is its own build (`tools/build.sh <variant>` sets the target), with its own sdkconfig defaults, from the same source.
  - Milestone 0 builds all three and measures image size and free heap with each platform stack. A chip that can't run both stacks is dropped before the first release.
  - The unit limit is measured and set per chip. The classic ESP32 has the least free RAM.
  - Chip-specific code stays behind ESP-IDF's own abstractions.
  - A full bridge needs 8 MB of flash and PSRAM, or a chip measured to manage without ([full and reduced bridges](#full-and-reduced-bridges)). Which modules to recommend per chip is open ([roadmap.md](roadmap.md#open-questions)).

## Security model

- **Setup mode.** The hotspot serves only the Wi-Fi steps and the handoff, plus the page's language and clock. The admin password is created first, on the home network; during setup it can't be created over the hotspot. Discovery, adding units, choosing the platform and pairing then need that admin session. Setup finishes at `done`, or by itself once the first HomeKit controller or Matter fabric has paired; both need the admin password to be created or declined. The access rules per endpoint are in [http-api.md](http-api.md).
- **After setup**, everything that changes state needs an admin session. A visitor on the LAN without the password sees only the password prompt.
- **Without a password.** The person may decline the password, after a warning, and only from the home network. Every request from the home network then counts as signed in, and none from the hotspot, which anyone nearby can join. With no cookie to rely on, the bridge checks that each API request's `Host` header names the bridge, so a web page that rebinds its own domain name to the bridge's address can't use the API. 0.1.0 doesn't know the `declined` key, so going back to it asks for a password ([compatibility](#compatibility-across-versions)).
- The admin password can be reset only with physical access (the 10-second button hold). The hold clears the password, or the choice to go without one, and returns the IP address settings to automatic, so a static address that doesn't fit the network can be undone; everything else is kept.
- Network firmware updates are signature-checked. Serial flashing stays open (see the licence note in [firmware-update.md](firmware-update.md#licence-note-gpl-30)).
