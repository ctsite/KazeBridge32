# KazeBridge32

**Add HomeKit or Matter to your existing Wi-Fi air conditioners with one low-cost ESP32.** Flash only the ESP32. You can keep using the original app and remote without opening the AC or changing its factory firmware.

One board can bridge multiple [compatible devices](docs/guide/supported-devices.md) from Daikin, Panasonic, Hitachi, Mitsubishi Heavy Industries and Mitsubishi Electric, air conditioners of any make with an Airzone Aidoo Pro controller, Airzone systems with zones, HOTAI dehumidifiers from Hotai, Daikin's distributor in Taiwan, through Exosite's cloud, Dyson purifier fans and Hot+Cool heaters, and the air conditioners, heaters, dehumidifiers, fans, air purifiers and ventilation of a Xiaomi Home account. It uses your local network whenever possible and needs no Homebridge server. Choose an [8 MB board](docs/guide/installation.md#boards) for HomeKit or Matter. The 4 MB build supports HomeKit only.

> **Status: test releases.** Running on real hardware so far: Daikin adapters with DSIOT, Panasonic (Taiwan) and Hitachi (Taiwan) units, Mitsubishi Heavy Industries units with the WF-RAC adapter and with the AIRMON controller, a HOTAI dehumidifier through Exosite's cloud, and a Dyson purifier fan and Hot+Cool heater; Apple Home over HomeKit and over Matter; and MQTT with Home Assistant. The other Daikin adapters, Daikin Onecta, Daikin SkyportHome, Mitsubishi Electric, Panasonic Comfort Cloud, Hitachi airCloud Go, ECHONET Lite, Airzone and Xiaomi Home are written but untested. Install it from the [website](https://kazebridge32.ctsite.cc/), or build and flash it as described under [Building](#building). Progress is tracked in the [roadmap](docs/roadmap.md).

KazeBridge32 is free and open source. To help me test more devices and maintain the firmware, you can [buy me a boba](https://tasict.bobaboba.me) by card without a PayPal account or [tip with PayPal](https://paypal.me/tasict).

## What it does

- **Install from your browser.** Plug the ESP32 into a computer and install the firmware from the [project website](https://kazebridge32.ctsite.cc/install/) in a desktop browser such as Chrome or Edge. No toolchain needed.
- **Setup from your phone.** Join the bridge's `KazeBridge32-XXXX` hotspot and pick your 2.4 GHz Wi-Fi. The hotspot stays up while the bridge joins your network, so you see the result as it happens, along with the bridge's new address. Switch your phone back to your network and continue at that address: choose from the air conditioners it finds, then pair with the code shown.
- **The unit's real state.** The bridge reads what each unit reports, so a change made with the remote or the official app shows up in your home app, and so does the room temperature where the unit reports it. A hub that only sends infrared can't do that. Units on your network usually update within 30 seconds; through a maker's cloud it takes a minute or more, with Panasonic Comfort Cloud 5 to 15 minutes or longer.
- **HomeKit or Matter.** Add the units to Apple Home directly, or over Matter to Apple Home, Google Home or Alexa. You can switch later and pair again, or turn both off and use only the bridge's own page and MQTT.
- **Daikin over the local network.** Newer adapters (firmware 2.8.0 and later), BRP069-era adapters, secure BRP072C adapters (with their 13-digit key), and AirBase and SkyFi ducted systems ([protocols](docs/daikin-protocols.md)). A BRP072C adapter that offers only TLS 1.0 or 1.1 can't be reached, since the ESP32's TLS library starts at 1.2 ([details](docs/daikin-protocols.md#esp32-specific-risks)). Cloud-only adapters are recognised and explained rather than silently missing.
- **Daikin Onecta.** Air conditioners and air purifiers sold in Europe, the Middle East and Africa whose adapter has no local interface (BRP069C), through Daikin's cloud with your Onecta account ([protocol](docs/onecta-protocols.md)). New in 1.0.2, built without a unit or an account: reports are welcome.
- **Daikin SkyportHome.** Ductless units sold in North America and set up in the SkyportHome app (once Daikin One Home), through its cloud with your account, for those that don't answer on your own network ([protocol](docs/skyporthome-protocols.md)). New in 1.0.2, built without a unit or an account: reports are welcome.
- **Panasonic (Taiwan).** Air conditioners, dehumidifiers, air purifiers, heat exchangers (ERV) and electric fans. With the CZ-T006 or CZ-T007 Wi-Fi module, status and commands go to the module on your network, and Panasonic's cloud steps in when that fails. Some models with built-in Wi-Fi are reached through the cloud only: new in 1.0.5, built without a unit, so reports are welcome. Your Panasonic account provides the device list and names ([protocols](docs/panasonic-protocols.md)). To avoid signing the phone app out, share the devices with a second Panasonic account and use that account on the bridge. Washers, dryers and other appliances on the account are listed too, but can't be added. Fan support is the least certain: no fan command list has been published, so it follows TaiSEIA's fan registers.
- **Panasonic Comfort Cloud.** Panasonic air conditioners outside Taiwan, through Panasonic's cloud with your Panasonic ID, since no local interface is known ([protocol](docs/comfort-cloud-protocols.md)). New in 0.8.0, built without a unit or an account: reports are welcome.
- **ECHONET Lite (Japan).** Air conditioners that speak Japan's home appliance standard, over the local network, without an account: Panasonic's Eolia first, and other makers' units that answer it ([protocol](docs/echonet-protocols.md)). New in 0.9.0, built without a unit: reports are welcome.
- **Airzone.** Air conditioners of any make with an Airzone Aidoo Pro controller, and each room of an Airzone system with zones, over the controller's own interface on the local network, without an account ([protocol](docs/airzone-protocols.md)). New in 1.0.3, built without a device: reports are welcome.
- **Xiaomi Home (米家, Mi Home).** Air conditioners, bathroom and room heaters, dehumidifiers, fans, air purifiers and ventilation in the app, of Xiaomi and other makers: you sign in on Xiaomi's own page, and the bridge then controls each device on the local network where it allows that, and through Xiaomi's cloud otherwise ([protocols](docs/mihome-protocols.md)). New in 1.1.0. Signing in has worked with a real account, but nobody has tried a device yet: reports are welcome.
- **Hitachi (Taiwan).** Air conditioners, through Hitachi's cloud with your account, since no local interface is known ([protocols](docs/hitachi-protocols.md)).
- **Hitachi airCloud Go.** Hitachi room air conditioners outside Taiwan, and those of Japan's 白くまくんアプリ, through Hitachi's cloud with your account, since no local interface is known ([protocol](docs/aircloud-protocols.md)). New in 0.8.0, built without a unit or an account: reports are welcome.
- **Mitsubishi Heavy Industries.** Air conditioners with the WF-RAC Wi-Fi adapter (the Smart M-Air app) over the local network ([protocols](docs/mhi-wfrac-protocols.md)), and air conditioners with the AIRMON controller (the AIRMON iLIVING app, Taiwan) through its cloud with your account, since that controller has no local interface ([protocols](docs/airmon-protocols.md)).
- **Exosite.** Appliances whose app runs on Exosite's platform, through the app's cloud with your account, since no local interface is known ([protocols](docs/exosite-protocols.md)). First: HOTAI Smart Home (和泰智慧家), the app for the own-brand (OEM) appliances of Hotai (和泰興業), Daikin's distributor in Taiwan. Its dehumidifiers are supported; on the bridge, sign in under Exosite.
- **Dyson.** Purifier fans and Hot+Cool heaters with Wi-Fi, over each unit's own connection on the local network. The bridge signs in to your Dyson account once, with a code Dyson emails, to read the device list and the units' passwords ([protocols](docs/dyson-protocols.md)). Hot+Cool heaters appear as air conditioners. New in 0.6, tested on a purifier fan and a Hot+Cool heater.
- **Mitsubishi Electric (Taiwan).** Air conditioners with Mitsubishi Electric Taiwan's IoT module (the 三菱電機空調 app), through its cloud with your account, since the module has no known local interface ([protocols](docs/mitsubishi-electric-protocols.md)). New in 0.7.0, built from the app without a unit: reports are welcome.
- **Mitsubishi Electric.** Air conditioners with a MAC-5x7 or MAC-5x8 Wi-Fi interface (MELCloud, MELCloud Home, MELView) over the local network, added by IP address, and the units of a MELCloud Home account, the MAC-597IF-E included, through its cloud where the local network can't reach them ([protocols](docs/mitsubishi-electric-protocols.md)). New in 0.7.0, built without a unit or an account: reports are welcome.
- **Mitsubishi Electric (United States and Canada).** Air conditioners with the Wi-Fi adapter of the Comfort app or of kumo cloud, with your account: over the local network when the account gives the bridge the adapter's password, otherwise through Mitsubishi's cloud ([protocols](docs/mitsubishi-comfort-protocols.md)). New in 0.8.0, built without a unit or an account: reports are welcome.
- **Settings pages** at `kazebridge32-xxxx.local` (`xxxx` from the bridge's MAC address, so several bridges can share a network), or at a name you give the bridge: live status of every unit and of the bridge, per-unit connection details, a Tasmota-style information page (firmware and ESP-IDF versions, chip, memory, uptime, last restart reason), and a live log for troubleshooting. They are protected by an admin password, which the bridge's button can reset; a phone or computer can stay signed in if you turn that on. Opened on a phone or tablet, the page shows how to add it to the home screen.
- **MQTT** with Tasmota-style topics and Home Assistant discovery.
- **Safe firmware updates** from the project website or an uploaded file. Only releases signed by the project are installed unless you switch that off for a build of your own, and a bad update rolls itself back. Settings survive updates and rollbacks in either direction.
- **English, 繁體中文 and 日本語**, picked from your phone's language.

All of these are written. DSIOT adapters, Panasonic, Hitachi, Mitsubishi Heavy Industries (WF-RAC and AIRMON), an Exosite dehumidifier and Dyson run on real hardware; BRP069, BRP072C, AirBase and SkyFi adapters, Daikin Onecta, Daikin SkyportHome, Mitsubishi Electric, Panasonic Comfort Cloud, Hitachi airCloud Go, ECHONET Lite, Airzone and Xiaomi Home are still untested ([roadmap](docs/roadmap.md)). The device layer is brand-neutral, and one bridge serves every brand at once, so there is no brand to pick when installing. That takes a board with PSRAM; a board without it, and every 4 MB board, runs a reduced bridge for Daikin DSIOT adapters only ([boards](docs/guide/installation.md#boards)). The rule for every brand: the local network first, and a vendor's cloud only where a device offers no local way in or as a fallback when the local path fails, clearly marked as such.

## Repository layout

| Path | Contents |
|---|---|
| `main/`, `components/` | ESP-IDF firmware: a brand-neutral device core, one component per device integration (Daikin, Daikin Onecta, Daikin SkyportHome, Panasonic, Panasonic Comfort Cloud, Hitachi, Hitachi airCloud Go, Exosite, Mitsubishi Heavy Industries WF-RAC, AIRMON, Dyson, ECHONET Lite, Airzone, Xiaomi Home, and Mitsubishi Electric in Taiwan, in the United States and Canada, and elsewhere), and one per platform or service ([architecture](docs/architecture.md)) |
| `config/` | sdkconfig defaults per build, and the build options in `user_config.h` |
| `web/` | Source of the setup and settings UI, built into one gzipped HTML file |
| `i18n/` | The languages and text of the UI and the website, as data ([i18n/README.md](i18n/README.md)) |
| `relay/` | The Cloudflare Worker that passes usage statistics on ([what and when](docs/usage-statistics.md)) |
| `tools/` | Build and release helpers |
| `test/` | Host-side tests, device fixtures and settings fixtures |
| `docs/` | Specifications, developer docs and the user guide ([index](docs/README.md)) |
| `site/` | Project website in English, 繁體中文 and 日本語 |

## Building

The firmware builds with [ESP-IDF](https://docs.espressif.com/projects/esp-idf/), [esp-matter](https://github.com/espressif/esp-matter) and [esp-homekit-sdk](https://github.com/espressif/esp-homekit-sdk), at the versions pinned in `tools/sdk_versions.sh`. Node.js is not needed.

```sh
tools/setup_sdks.sh                 # once: installs the pinned SDKs under ~/esp
. tools/env.sh                      # in every new shell
tools/build.sh esp32 build          # or esp32-4mb, esp32s3, esp32c6
tools/build.sh esp32-4mb -p /dev/cu.usbserial-0001 flash monitor
make -C test/host                   # host tests; see below for what they need
python3 tools/build_web.py --out /tmp/page   # the web UI alone; fails over 128 KB gzipped
python3 tools/mock_server.py        # the web UI against a mock API
```

| Variant | Chip | Flash | Platforms |
|---|---|---|---|
| `esp32` | ESP32 | 8 MB | HomeKit and Matter |
| `esp32-4mb` | ESP32 | 4 MB | HomeKit only |
| `esp32s3` | ESP32-S3 | 8 MB | HomeKit and Matter |
| `esp32c6` | ESP32-C6 | 8 MB | HomeKit and Matter |

`tools/build.sh` builds into `build/<variant>` (or `$KB_BUILD_ROOT/<variant>`). The app is unsigned unless you have a signing key; to install it over the network, turn off Official Versions Only on the bridge's Firmware page ([custom builds](docs/guide/custom-builds.md#signing)). See [tools/README.md](tools/README.md) for the scripts.

The host tests compile cJSON from `managed_components/` (a firmware build fetches it; `CJSON_DIR` names another copy) and ESP-IDF's AES from `$IDF_PATH` (default: the pinned ESP-IDF under `~/esp`); the rest of the SDK isn't needed, and CI checks out only ESP-IDF's `components/mbedtls`.

Custom builds (a brand or Matter left out, fewer UI languages, Wi-Fi and MQTT presets, your own update server) are configured in `config/user_config.h`, Tasmota style; see [custom builds](docs/guide/custom-builds.md).

## Privacy

The bridge shares usage statistics only after you agree on its settings page, and you can turn that off on Bridge Information at any time. A version you built yourself asks in the same way. What a report contains, and what the website records if you allow it, is on the [privacy page](https://kazebridge32.ctsite.cc/privacy/).

## Related projects

- [homebridge-daikin-local-platform](https://github.com/tasict/homebridge-daikin-local-platform): the Homebridge plugin this firmware's Daikin support is ported from.
- [homebridge-panasonic-smart-app](https://github.com/tasict/homebridge-panasonic-smart-app): the Homebridge plugin this firmware's Panasonic support is ported from.
- [homebridge-jci-hitachi-platform](https://github.com/tasict/homebridge-jci-hitachi-platform): the Homebridge plugin this firmware's Hitachi support is ported from.
- [Mitsubishi-WF-RAC-Integration](https://github.com/blues-sechseck/Mitsubishi-WF-RAC-Integration) and [pywfrac](https://github.com/blues-sechseck/pywfrac): the Home Assistant integration and library whose WF-RAC module reference this firmware's WF-RAC support follows, and whose thermistor tables it uses (MIT License).
- [homebridge-dyson-pure-cool](https://github.com/lukasroegner/homebridge-dyson-pure-cool), [libdyson-neon](https://github.com/libdyson-wg/libdyson-neon) and [ha-dyson](https://github.com/libdyson-wg/ha-dyson): the Homebridge plugin and the Home Assistant library and integration whose behaviour this firmware's Dyson support follows.
- [homebridge-daikin-cloud](https://github.com/mp-consulting/homebridge-daikin-cloud), [ha_onecta](https://github.com/ftagsold/ha_onecta) and [daikin_onecta](https://github.com/jwillemsen/daikin_onecta): the Homebridge plugin and the Home Assistant integrations whose behaviour and reports this firmware's Daikin Onecta support follows, beside Daikin's published documentation.
- [daikinskyport-deneb](https://github.com/frogfrogfrogfrogfrogfrog/daikinskyport-deneb), [skyport](https://github.com/joshabb/skyport), [homebridge-daikin-oneplus](https://github.com/jeffschubert/homebridge-daikin-oneplus) and [daikinskyport](https://github.com/apetrycki/daikinskyport): the clients whose behaviour and reports this firmware's Daikin SkyportHome support follows.
- [panasonic_cc](https://github.com/sockless-coding/panasonic_cc) (Panasonic Comfort Cloud), [ha_aircloudhome](https://github.com/nogic1008/ha_aircloudhome) and [aircloud_ha](https://github.com/svmironov/aircloud_ha) (Hitachi airCloud Go), and [mitsubishi-comfort](https://github.com/nikolairahimi/mitsubishi-comfort) and [hass-kumo](https://github.com/dlarrick/hass-kumo) (Mitsubishi Electric in the United States and Canada): the Home Assistant integrations and library whose behaviour this firmware's support for those apps follows.
- [pyhems](https://github.com/sayurin/pyhems) and [hems_echonet_lite](https://github.com/sayurin/hems_echonet_lite), [pychonet](https://github.com/scottyphillips/pychonet) and [echonetlite_homeassistant](https://github.com/scottyphillips/echonetlite_homeassistant), and [eolia_hems](https://github.com/manukurusu/eolia_hems): the libraries and Home Assistant integrations whose reports of real units this firmware's ECHONET Lite support follows, beside the ECHONET Consortium's published specifications.
- [aioairzone](https://github.com/Noltari/aioairzone): the library behind Home Assistant's Airzone integration, whose reports of real devices this firmware's Airzone support follows, beside Airzone's published description of its interface.
- [go2rtc](https://github.com/AlexxIT/go2rtc), [hass-xiaomi-miot](https://github.com/al-one/hass-xiaomi-miot), [mijia-api](https://github.com/Do1e/mijia-api), [micloud](https://github.com/Squachen/micloud), [Xiaomi-cloud-tokens-extractor](https://github.com/PiotrMachowski/Xiaomi-cloud-tokens-extractor) and [python-miio](https://github.com/rytilahti/python-miio): how Xiaomi's sign-in, cloud and local protocol work, which this firmware's Xiaomi Home support follows.
- [Mbed TLS](https://github.com/Mbed-TLS/mbedtls): ESP-IDF's TLS library. The build adds back the RSA key exchange some adapters need, adapted from Mbed TLS 3.6.6 (Apache-2.0 OR GPL-2.0-or-later; `tools/patch_mbedtls.py`).

## Thanks

- peggy_200107, for sharing a HOTAI dehumidifier to test the Exosite integration with.
- Sunicer, for testing both Mitsubishi Heavy Industries integrations, WF-RAC and AIRMON, on real units.

## License

KazeBridge32 is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version. See [LICENSE](LICENSE).

SPDX-License-Identifier: `GPL-3.0-or-later`

KazeBridge32 is an independent project and is not affiliated with or endorsed by Daikin Industries, Panasonic, Hitachi, Exosite, Hotai, Mitsubishi Heavy Industries, Up Young, Dyson or Mitsubishi Electric. Daikin, Panasonic, Hitachi, Exosite, Hotai, Mitsubishi Heavy Industries, AIRMON, Smart M-Air, Onecta, SkyportHome, Dyson, MyDyson, Mitsubishi Electric, MELCloud, kumo cloud, Comfort Cloud, airCloud, Apple Home, HomeKit and Matter are trademarks of their respective owners.
