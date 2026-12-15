# Roadmap

## Decisions so far

| Decision | Choice | Why |
|---|---|---|
| Firmware framework | ESP-IDF with `esp-matter` and `esp-homekit-sdk` | Matter needs ESP-IDF. Signed OTA and app rollback are built in |
| Platforms | HomeKit **or** Matter, one active at a time | RAM, and no duplicate accessories ([homekit-matter.md](homekit-matter.md)) |
| Web UI | One HTML file, gzip ≤ 64 KB, no CDN, system fonts | Works offline in captive portals and fits in flash ([web-ui.md](web-ui.md)) |
| UI languages | English (default), 繁體中文, 日本語 | Detected from the phone, overridable on the bridge |
| Languages as data | Every language, its names, detection rules, fonts, plural forms and site folder live in `i18n/languages.json`; strings in `i18n/ui/` and `i18n/site.json`. No code names a language (`tools/i18n.py check`), the firmware stores any well-formed code, and CI adds a machine-made language to prove a new one needs no code change (decided 2026-12-15) | Adding a language must never mean editing code in several places ([i18n/README.md](../i18n/README.md)) |
| Names in Apple Home and Home Assistant | They don't follow the UI language. Services and entities take the device's own names: the unit's name, and for separate parts what the device calls them, such as a Panasonic command list's 室外溫度. Where a device names nothing, the bridge's English fallbacks stay (`Fan`, `Indoor`, `Outdoor`, `Indoor temperature`…), so indoor and outdoor stay apart (decided 2026-12-15) | The names people see should be the ones their device and its app use ([homekit-matter.md](homekit-matter.md), [mqtt.md](mqtt.md)) |
| Vendor vocabulary | A Panasonic command's meaning is read from its name first, as the reference does, then from its code (the TaiSEIA service id) and the DeviceType. The words are data: one vocabulary file per integration lists every word in every language seen, matched without any language setting, and built into a table. A list whose names match no word falls back to the codes, and is logged so its words can be added. Firmware sources hold no text in a language (`tools/i18n.py check`); cloud errors are told apart without matching their text. Models that break the value rules with unknown names are listed by `ModelType` (decided 2026-12-15, replacing the same day's "codes only") | Names are what the reference relies on with real devices, but vendor wording must not live in code, and a new wording or language must need data only ([vocab/README.md](../components/kb_int_panasonic/vocab/README.md)) |
| Single-brand copy | The UI strings shown only by single-brand custom builds (such as "Looking for Daikin units on your network…") stay, and are translated with the rest (decided 2026-12-15) | Custom builds are supported, and the text costs little |
| Site and UI copy | Where the site says what the UI says, it uses the UI's words, through the `@ui` block of `i18n/site.json` (decided 2026-12-15) | One wording to translate and keep right ([i18n/README.md](../i18n/README.md#sitejson)) |
| Log language | English only | Easy to search and to share in issues |
| Network updates | Project-signed images only, automatic rollback | [firmware-update.md](firmware-update.md) |
| Licence | GPL-3.0-or-later | Maintainer's choice. Compatible with the Apache-2.0 Espressif SDKs |
| Docs language | English; the website in English, 繁體中文, 日本語 | |
| Device layer | Brand-neutral `kb_core` plus one component per integration (`kb_int_daikin` first), all in this repository. Extract later through the ESP-IDF Component Manager, never git submodules | Other brands and device kinds can be added without touching HomeKit, Matter or MQTT ([architecture.md](architecture.md#integrations)) |
| Connection priority | Local network first. A cloud API only for devices or functions with no usable local path, and as a fallback when a local request fails | Local control keeps working without internet and without a vendor's servers; some brands leave no other way |
| Brands per bridge | One bridge serves several integrations at once. Official images include every integration, so nobody picks a brand when flashing or during setup | Homes mix brands, for example a Daikin air conditioner next to a Panasonic dehumidifier. A bridge limited to a brand chosen at setup would run the same image, so it would save no flash, and no RAM either, because an idle integration allocates nothing. Images per brand would multiply releases and the variants the OTA check must tell apart ([architecture.md](architecture.md#integrations)) |
| Settings across versions | Settings and stored metadata survive upgrade and downgrade, back to the first release. JSON documents in NVS: unknown keys are ignored and kept when saving, keys are only added, never changed. Host tests in both directions | Updates roll back on their own and can be rolled back by hand, so an older version must run on data a newer one wrote without losing any of it ([architecture.md](architecture.md#compatibility-across-versions)) |
| Settings backup | Tasmota-style backup and restore of every settings document, secrets included, as plain JSON behind the admin password | A safety net beyond the compatibility rules, and a way to move to a new bridge ([settings-page.md](settings-page.md#settings-backup)) |
| First install | A web installer on the project's GitHub Pages site, modelled on [tasmota/install](https://github.com/tasmota/install): ESP Web Tools over Web Serial, and Improv Wi-Fi over serial in the firmware | Flashing from a browser with no toolchain or `esptool`, and Wi-Fi handed over in the same step; the friendly side of serial flashing, which stays open ([firmware-update.md](firmware-update.md#first-install-from-the-browser)) |
| Erasing on install | The installer page says to remove the old accessory from the home apps and pair again with the new code | Erasing clears the pairings and the factory codes, and the bridge generates new codes ([firmware-update.md](firmware-update.md#first-install-from-the-browser)) |
| Target chips | The ESP32 family, as far as each chip can run the firmware: classic ESP32, ESP32-S3, ESP32-C6. One build per chip, and the OTA asset name carries the chip from the first release | People use whichever board they have. Shipped firmware looks for its asset by name, so the per-chip naming can't be added later ([firmware-update.md](firmware-update.md#release-source), [architecture.md](architecture.md#flash-and-memory)) |
| Unit tasks | One task per unit | A unit waiting out a timeout never delays another ([architecture.md](architecture.md#data-flow)) |
| OTA self-test | Counts only units that answer on the local network | An internet or vendor outage must not roll back a working image ([firmware-update.md](firmware-update.md#self-test-after-an-update)) |
| Panasonic path | Cloud and local together, as in the reference plugin: the cloud for the device list, names and command lists; the local module for status and commands, with the cloud as fallback | The local module reports no names or command lists ([architecture.md](architecture.md#integrations)) |
| Panasonic device types | Air conditioners, dehumidifiers, air purifiers, heat exchangers (ERV) and electric fans (fans added 2026-12-15). Every device an account returns is listed in discovery, for every brand (decided 2026-12-15, reversing the same day's choice to leave them out): washers, dryers, refrigerators, smart switches and other types show as unsupported rows, as do Hitachi's dehumidifiers and purifiers until their payloads are known, and Panasonic models with built-in Wi-Fi until they have an ID rule | Maintainer's choice: the bridge is for air conditioning and air handling ([panasonic-protocols.md](panasonic-protocols.md#supported-devices)). Listing what can't be added shows the bridge found it and says why |
| Repository | `tasict/KazeBridge32` on GitHub | Brand-neutral like the product. Fixed before the first release, because the OTA release check is built with this slug and a later rename would leave shipped firmware unable to find updates |
| Bridge names | Every name carries the bridge ID, the last 4 hex digits of the base MAC: hotspot, `kazebridge32-xxxx.local`, platform name, MQTT | Several ESP32 devices can share one network ([architecture.md](architecture.md#wi-fi-and-setup-kb_net)) |

## Milestones (proposed)

Each milestone ends with something runnable on hardware. The order puts the biggest unknowns first.

0. **Toolchain and skeleton.** Pin the ESP-IDF and esp-matter versions, add the project files and partition table, and set up a CI build for the ESP32, ESP32-S3 and ESP32-C6. Measure the image size with both platform stacks linked in, and free heap with each stack running, on each chip. Drop a chip that can't run them, and choose the flash size.
1. **Hardware spikes.** BRP072C over mbedTLS (TLS 1.2), dsiot and BRP069 polling from the ESP32, and AP+STA channel switching with real phones. These decide what the first release can promise.
2. **Device core and Daikin integration.** `kb_core` (registry, climate kind, a task and queue per unit, health) and `kb_int_daikin` (discovery, dsiot and BRP069 drivers). Host tests run against anonymized fixtures. `kb_settings` with its JSON documents and the first settings fixtures, so the upgrade and downgrade tests exist before the first release ([architecture.md](architecture.md#compatibility-across-versions)). Keep the integration interface minimal; it is settled only when a second integration is written.
3. **Setup flow.** `kb_net` and `kb_web` with the setup screens, all three languages and the size-budget build. Improv Wi-Fi over serial in `kb_net` ([setup-flow.md](setup-flow.md#wi-fi-from-the-installer)). A mock API for UI work.
4. **Platform.** The HomeKit bridge, then the Matter aggregator, with pairing data in the factory partition. Test the experimental "Open in Home" link (`X-HM://` setup URI) in Safari on an iPhone and an iPad. Keep it only if it opens the Home app's add flow for this bridge ([setup-flow.md](setup-flow.md#pair)).
5. **Settings pages.** Admin password, Status, unit detail, Bridge information, Logs, settings backup and restore.
6. **Firmware updates.** Signed OTA, upload, self-test, rollback, GitHub Releases. Release CI builds every chip and also attaches the web installer's other parts for each: bootloader, partition table, initial `otadata`.
7. **MQTT.** Topics, Home Assistant discovery.
8. **Release.** User guide in `docs/guide/`, website in `site/` with the web installer, and the Pages workflow that copies each release's parts into the site ([firmware-update.md](firmware-update.md#first-install-from-the-browser)). First tagged release.

After the Daikin release, the next integrations are planned:

9. **Panasonic (Taiwan).** Cloud and local together, as in the reference plugin.
   - **Cloud:** a Panasonic account provides the device list, the names and each model's command list.
   - **Local:** status and commands go to the CZ-T006/T007 Wi-Fi module's TaiSEIA endpoint. The module is found by SSDP, matched to its cloud device by MAC through `/device.xml`, and spoken to over HTTP on TCP 57223.
   - **Fallback:** the cloud, when a local request fails or the module can't be reached.

   It brings the first new device kinds, dehumidifier, air purifier and heat exchanger (ventilator), with their HomeKit, Matter and MQTT mappings. It is also the first integration with an account. So it is where the integration interface gets settled, account credentials included, and the first time discovery shows two integrations side by side ([setup-flow.md](setup-flow.md#discover)). Reference: [homebridge-panasonic-smart-app](https://github.com/tasict/homebridge-panasonic-smart-app).
10. **Hitachi (Taiwan).** No local protocol is known, so under the local-first rule it goes through Hitachi's cloud: AWS Cognito sign-in, AWS IoT Core MQTT over WebSocket. It is the first cloud-only integration, and the first whose state the cloud pushes (below). If a local path turns up, it takes precedence. Reference: [homebridge-jci-hitachi-platform](https://github.com/tasict/homebridge-jci-hitachi-platform).

BRP072C, AirBase and SkyFi can follow in later releases if a spike shows they need more work.

## Proposed defaults in the first implementation

The first full implementation had to pick an answer for several open questions below. These are proposals, chosen to be conservative, and wait for confirmation; change them freely before the first release.

| Question | Proposed default |
|---|---|
| Unit limit per chip | 12 on the classic ESP32, 24 on chips with more RAM (`CONFIG_KB_MAX_UNITS`). The setup page shows `unit_limit` when it is reached. To be set again from measurements |
| Bridge-wide TLS limit | A counting semaphore in `kb_core` with 2 slots without PSRAM, 4 with it (`CONFIG_KB_TLS_SLOTS`). Hitachi's permanent connection holds one slot while connected; discovery, sign-in, BRP072C, the Panasonic cloud, MQTT over TLS and OTA share the rest |
| Hotspot after the saved network is lost | It comes back after 5 minutes without the network and goes away 5 minutes after the network returns |
| Self-provisioned codes | HomeKit setup code and ID, Matter passcode, discriminator and salt are made on first boot and kept in the `fctry` partition, so they survive settings resets and restores; only erasing the flash changes them |
| Capabilities cache | A unit's last known capabilities are kept in its document (`caps`), so HomeKit and Matter can build its accessory before it first answers after a restart |
| Outdoor temperature in HomeKit | A Temperature Sensor service on the unit's own accessory, not a separate accessory |
| Matter and mDNS | Matter names its mDNS host after the MAC; the bridge adds `kazebridge32-xxxx` as a delegated host so the documented name still answers |
| Matter device types | Climate units are Thermostats, air purifiers are Air Purifiers, and ventilators and fans are Fans (all on and off only). Dehumidifiers are not exposed over Matter until controllers show a device type for them |
| Modes in HomeKit | Dehumidifier, ventilator and fan modes are not shown in HomeKit (the reference adds one switch per mode); they can be set over MQTT |
| Matter vendor and product ID | The test IDs of the default device instance provider, until the project has its own |
| Cloud-reached flag | Kept in RAM and shown live; only the way a unit was added is stored |
| Panasonic cloud budget | At least 2 s between cloud requests across the bridge, and none for 60 s after an HTTP 429 ([panasonic-protocols.md](panasonic-protocols.md)) |
| Switching platform | On the Status page's Bridge section: "Switch to …", a confirmation, a restart, then the pairing page. The other platform's pairing data stays on the bridge, so switching back may need no new pairing |
| Access in setup mode | Only the setup endpoints are open while setup runs; status, logs, MQTT, firmware, backup, restore and restart need the admin session from the start ([http-api.md](http-api.md#access-rules)) |
| Rejected account passwords | Panasonic and Hitachi stop signing in again after the cloud rejects the stored password, until someone signs in from settings, so a changed password can't lock the account |

## Open questions

- **Chips, modules and flash size**: which of the ESP32, ESP32-S3 and ESP32-C6 pass the Milestone 0 measurements; 4 MB or 8 MB flash; and per chip, whether a module with PSRAM is needed or recommended. Check that `esp-matter` and `esp-homekit-sdk` both support each chip on the pinned versions.
- **Signing scheme across chips**: one scheme for every chip, which may exclude ESP32 revisions before 3, or a scheme per chip. Fixed before the first release ([firmware-update.md](firmware-update.md#mechanism-esp-idf)).
- **Cloud accounts** (Panasonic first, then Hitachi):
  - how the setup page and Status show whether a unit is reached locally or through the cloud;
  - how account sign-in fits the credential sheet, given that an account belongs to the integration while an adapter key belongs to one unit;
  - where the account tokens are stored;
  - how the Panasonic fallback stays within the cloud's rate limit;
  - whether Hitachi's permanent TLS session plus MQTT over WebSocket fits in RAM on each chip, next to HomeKit or Matter, BRP072C polling and the MQTT client ([architecture.md](architecture.md#flash-and-memory)).
- **Units per bridge and the TLS limit** ([architecture.md](architecture.md#flash-and-memory)):
  - the unit limit per chip, set from measurements once a platform stack runs; each unit's task stack is the largest cost;
  - whether a bridge-wide TLS limit in `kb_core` is needed, and how large;
  - what the setup page shows when the unit limit is reached.
- **One integration failing**: a crash or heap fragmentation in one integration restarts the bridge and takes every brand offline with it. Host tests and health per integration help. Should an integration also be possible to switch off in settings?
- **Daikin cloud-only adapters** are listed but can't be added today. Under the local-first rule, Daikin's cloud API could serve them later as a separate, cloud-marked path.
- **Setup handoff**: what starts the 5-minute hotspot timer, how long to wait for a handoff that never happens, and how the handoff behaves with Android's "no internet" prompts and with routers that isolate clients ([setup-flow.md](setup-flow.md#open-questions)).
- **Setup hotspot**: open or protected by a printed password, and when it returns after the saved network is lost.
- **Factory reset**: the 10-second hold clears only the admin password. Is there also a full reset (for example a longer hold), and what does it clear?
- **MQTT unit IDs and commands**: the proposed topic part for non-ASCII names, command set, `STATE` schema and Home Assistant discovery wait for confirmation ([mqtt.md](mqtt.md#commands-proposed)).
- **More than five languages**: each language adds about 6–7 KB to the 64 KB page, so about two more fit. Beyond that, the bridge could serve extra string tables as separate files, which the one-file rule ([web-ui.md](web-ui.md#size-budget-notes)) doesn't allow yet.
- **Self-provisioned codes**: when someone flashes the firmware themselves there is no printed label, so the pairing codes must be generated on first boot and shown only in the UI.
