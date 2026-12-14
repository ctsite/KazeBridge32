# KazeBridge32

ESP32 firmware that brings Daikin air conditioners into Apple Home (HomeKit) or any Matter app, over your local network. No Homebridge server, no cloud account.

> **Status: early development.** This repository holds the specifications and project layout. There is no firmware to flash yet. Progress is tracked in the [roadmap](docs/roadmap.md).

## What it will do

Planned for the first releases:

- **Install from your browser.** Plug the ESP32 into a computer and install the firmware from the project website in a desktop browser such as Chrome or Edge. No toolchain needed.
- **Setup from your phone.** Join the bridge's `KazeBridge32-XXXX` hotspot and pick your 2.4 GHz Wi-Fi. The hotspot stays up while the bridge joins your network, so you see the result as it happens, along with the bridge's new address. Switch your phone back to your network and continue at that address: choose from the air conditioners it finds, then pair with the code shown.
- **HomeKit or Matter.** Add the units to Apple Home directly, or over Matter to Apple Home, Google Home or Alexa. You can switch later and pair again.
- **Local Daikin protocols.** Newer adapters (firmware 2.8.0 and later) and BRP069-era adapters. Secure BRP072C adapters (with their 13-digit key), AirBase and SkyFi ducted systems are planned once they are confirmed on ESP32 hardware ([why](docs/daikin-protocols.md#esp32-specific-risks)). Cloud-only adapters are recognised and explained rather than silently missing.
- **Settings pages** at `kazebridge32-xxxx.local` (`xxxx` from the bridge's MAC address, so several bridges can share a network): live status of every unit and of the bridge, per-unit connection details, a Tasmota-style information page (firmware and ESP-IDF versions, chip, memory, uptime, last restart reason), and a live log for troubleshooting. They are protected by an admin password, which the bridge's button can reset.
- **MQTT** with Tasmota-style topics and Home Assistant discovery.
- **Safe firmware updates** from GitHub Releases or an uploaded file. Only signed releases are installed, and a bad update rolls itself back. Settings survive updates and rollbacks in either direction.
- **English, 繁體中文 and 日本語**, picked from your phone's language.

Daikin comes first. The device layer is brand-neutral, and Panasonic and Hitachi (Taiwan models) are planned next; see the [roadmap](docs/roadmap.md). One bridge serves every brand at once, so there is no brand to pick when installing. The rule for every brand: the local network first, and a vendor's cloud only where a device offers no local way in or as a fallback when the local path fails, clearly marked as such.

## Repository layout

| Path | Contents |
|---|---|
| `main/`, `components/` | ESP-IDF firmware: a brand-neutral device core, one component per device integration (Daikin first), and one per platform or service ([architecture](docs/architecture.md)) |
| `web/` | Source of the setup and settings UI, built into one gzipped HTML file |
| `tools/` | Build and release helpers |
| `test/` | Host-side tests and anonymized device fixtures |
| `docs/` | Specifications, developer docs and the user guide ([index](docs/README.md)) |
| `site/` | Project website in English, 繁體中文 and 日本語 |

## Building

The firmware will build with [ESP-IDF](https://docs.espressif.com/projects/esp-idf/), using [esp-matter](https://github.com/espressif/esp-matter) and [esp-homekit-sdk](https://github.com/espressif/esp-homekit-sdk). It targets the ESP32 family: the ESP32, ESP32-S3 and ESP32-C6, each as far as it can run the firmware. Pinned versions and the build steps arrive with the first milestone of the [roadmap](docs/roadmap.md).

## Related projects

- [homebridge-daikin-local-platform](https://github.com/tasict/homebridge-daikin-local-platform): the Homebridge plugin this firmware's Daikin support is ported from.

## License

KazeBridge32 is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See [LICENSE](LICENSE).

SPDX-License-Identifier: `GPL-3.0-or-later`

KazeBridge32 is an independent project and is not affiliated with or endorsed by Daikin Industries. Daikin, Apple Home, HomeKit and Matter are trademarks of their respective owners.
