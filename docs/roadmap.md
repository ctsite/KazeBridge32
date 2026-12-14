# Roadmap

## Decisions so far

| Decision | Choice | Why |
|---|---|---|
| Firmware framework | ESP-IDF with `esp-matter` and `esp-homekit-sdk` | Matter needs ESP-IDF. Signed OTA and app rollback are built in |
| Platforms | HomeKit **or** Matter, one active at a time | RAM, and no duplicate accessories ([homekit-matter.md](homekit-matter.md)) |
| Web UI | One HTML file, gzip ≤ 64 KB, no CDN, system fonts | Works offline in captive portals and fits in flash ([web-ui.md](web-ui.md)) |
| UI languages | English (default), 繁體中文, 日本語 | Detected from the phone, overridable on the bridge |
| Log language | English only | Easy to search and to share in issues |
| Network updates | Project-signed images only, automatic rollback | [firmware-update.md](firmware-update.md) |
| Licence | GPL-3.0-or-later | Maintainer's choice. Compatible with the Apache-2.0 Espressif SDKs |
| Docs language | English; the website in English, 繁體中文, 日本語 | |
| Device layer | Brand-neutral `kb_core` plus one component per integration (`kb_int_daikin` first), all in this repository. Extract later through the ESP-IDF Component Manager, never git submodules | Other brands and device kinds can be added without touching HomeKit, Matter or MQTT ([architecture.md](architecture.md#integrations)) |
| Connection priority | Local network first. A cloud API only for devices that offer no usable local protocol | Local control keeps working without internet and without a vendor's servers; some brands leave no other way |
| Repository | `tasict/KazeBridge32` on GitHub | Brand-neutral like the product. Fixed before the first release, because the OTA release check is built with this slug and a later rename would leave shipped firmware unable to find updates |
| Bridge names | Every name carries the bridge ID, the last 4 hex digits of the base MAC: hotspot, `kazebridge32-xxxx.local`, platform name, MQTT | Several ESP32 devices can share one network ([architecture.md](architecture.md#wi-fi-and-setup-kb_net)) |

## Milestones (proposed)

Each milestone ends with something runnable on hardware. The order puts the biggest unknowns first.

0. **Toolchain and skeleton.** Pin the ESP-IDF and esp-matter versions, choose the target chip and flash size, add the project files and partition table, and set up a CI build. Measure the image size with both platform stacks linked in.
1. **Hardware spikes.** BRP072C over mbedTLS (TLS 1.2), dsiot and BRP069 polling from the ESP32, and AP+STA channel switching with real phones. These decide what the first release can promise.
2. **Device core and Daikin integration.** `kb_core` (registry, climate kind, per-unit queue, health) and `kb_int_daikin` (discovery, dsiot and BRP069 drivers). Host tests run against anonymized fixtures. Keep the integration interface minimal; it is settled only when a second integration is written.
3. **Setup flow.** `kb_net` and `kb_web` with the setup screens, all three languages and the size-budget build. A mock API for UI work.
4. **Platform.** The HomeKit bridge, then the Matter aggregator, with pairing data in the factory partition. Test the experimental "Open in Home" link (`X-HM://` setup URI) in Safari on an iPhone and an iPad. Keep it only if it opens the Home app's add flow for this bridge ([setup-flow.md](setup-flow.md#pair)).
5. **Settings pages.** Admin password, Status, unit detail, Logs.
6. **Firmware updates.** Signed OTA, upload, self-test, rollback, GitHub Releases.
7. **MQTT.** Topics, Home Assistant discovery.
8. **Release.** User guide in `docs/guide/`, website in `site/`, first tagged release.

After the Daikin release, the next integrations are planned:

9. **Panasonic (Taiwan).** Through the CZ-T006/T007 Wi-Fi module's local TaiSEIA endpoint: SSDP discovery, `/device.xml` for identity, commands over HTTP on TCP 57223. It brings the first new device kinds, dehumidifier and air purifier, with their HomeKit, Matter and MQTT mappings, and is where the integration interface gets settled. Reference: [homebridge-panasonic-smart-app](https://github.com/tasict/homebridge-panasonic-smart-app) (its local path).
10. **Hitachi (Taiwan).** No local protocol is known, so under the local-first rule it goes through Hitachi's cloud: AWS Cognito sign-in, AWS IoT Core MQTT over WebSocket. It is the first cloud integration and settles how those work (below). If a local path turns up, it takes precedence. Reference: [homebridge-jci-hitachi-platform](https://github.com/tasict/homebridge-jci-hitachi-platform).

BRP072C, AirBase and SkyFi can follow in later releases if a spike shows they need more work.

## Open questions

- **Target chip and module**: ESP32, ESP32-S3 or ESP32-C6, and 4 MB or 8 MB flash. Depends on the measured image size and free heap with each stack.
- **Cloud integrations** (allowed only where no local path exists):
  - how the setup page and Status mark cloud-connected units;
  - how account sign-in fits the credential sheet;
  - where the account tokens are stored;
  - whether a permanent TLS session plus MQTT over WebSocket fits in RAM next to HomeKit or Matter.
- **Daikin cloud-only adapters** are listed but can't be added today. Under the local-first rule, Daikin's cloud API could serve them later as a separate, cloud-marked path.
- **Switching platform**: where it lives in the settings pages, and whether the other platform's pairing data is kept.
- **Setup handoff**: what starts the 5-minute hotspot timer, how long to wait for a handoff that never happens, and how the handoff behaves with Android's "no internet" prompts and with routers that isolate clients ([setup-flow.md](setup-flow.md#open-questions)).
- **Setup hotspot**: open or protected by a printed password, and when it returns after the saved network is lost.
- **Factory reset**: the 10-second hold clears only the admin password. Is there also a full reset (for example a longer hold), and what does it clear?
- **MQTT unit IDs** for non-ASCII unit names, and the full command set ([mqtt.md](mqtt.md#still-to-define)).
- **Self-provisioned codes**: when someone flashes the firmware themselves there is no printed label, so the pairing codes must be generated on first boot and shown only in the UI.
