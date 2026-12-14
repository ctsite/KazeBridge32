# Firmware install and updates

The settings pages can update the firmware from GitHub Releases or from an uploaded `.bin` file ([settings-page.md](settings-page.md#firmware)). Two promises shape the design:

1. **Only firmware signed by the KazeBridge32 project is installed over the network.** Unsigned or modified images are always rejected, with no override, and the running version stays untouched.
2. **A bad update undoes itself.** If the new version can't reach Wi-Fi or the air conditioners, the bridge goes back to the previous version without anyone touching it.

## Mechanism (ESP-IDF)

- **Two app slots**, `ota_0` and `ota_1`, plus `otadata`. The new image goes into the slot that isn't running. The Firmware tab shows the running slot.
- **Signature check before switching slots.** Build with signed app images and verify on update (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` and `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`). The running firmware checks the new image against the project's public key after it is written and before the boot slot changes. Which signing scheme is available depends on the chip and its revision. On the classic ESP32, the RSA scheme needs chip revision 3 or later, while the ECDSA scheme works on every revision. The ESP32-S3 and ESP32-C6 have their own lists; confirm all three in the ESP-IDF docs. The choice is one scheme for every chip, which may exclude older ESP32 revisions, or a scheme per chip. Choose before the first release, because shipped firmware keeps the scheme and the key ([roadmap.md](roadmap.md#open-questions)).
- **App rollback** (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). A new image boots in the pending-verify state. The firmware runs a self-test, then calls `esp_ota_mark_app_valid_cancel_rollback()` on success, or `esp_ota_mark_app_invalid_rollback_and_reboot()` on failure or timeout. A reset before the image is marked valid also rolls back.
- **Manual rollback** boots the other slot when it still holds a valid image. This is the "Roll Back to X" button.
- **Settings survive both directions.** The older version that a rollback starts reads the settings the newer one wrote, and loses nothing the newer one stored. The rules are in [architecture.md](architecture.md#compatibility-across-versions).
- **Chip check.** An image built for another chip is rejected before anything is written. The bridge reads the chip ID from the image header at the start of the transfer. ESP-IDF's own image verification checks it again.
- Downloads use `esp_https_ota` with the built-in certificate bundle. Uploads stream the request body straight into the OTA slot, so the image never has to fit in RAM.

## Self-test after an update

The new version is marked valid only when, within a time limit:

1. Wi-Fi is connected and has an IP address, and
2. the units on the local network answer: at least those that answered over the local network before the update.

Units reached through a vendor's cloud don't count, so an internet or vendor outage during the self-test can't roll back a working image. A Panasonic unit counts when it answered locally before the update.

Open question: if every unit was already offline before the update (for example a power cut), the second check must not cause a pointless rollback. Record the reachable set before rebooting into the new image.

The phases shown on the Firmware tab map to: Downloading/Uploading (writing the slot) → Checking signature → Restarting → Checking the new version works (the self-test) → Updated.

## Release source

- The bridge checks the latest GitHub release of the project repository, `tasict/KazeBridge32`. The slug is a build-time setting, so forks point it at their own repository. The project's own slug must never change after the first release.
- Asset naming: `kazebridge32-<version>-<chip>.bin`, signed, with `<chip>` one of `esp32`, `esp32s3` and `esp32c6`. Each build looks only for the asset of its own chip. Like the slug, the naming is fixed from the first release, because shipped firmware looks for its asset by name. A chip added later only adds a name. Release notes come from the release body and are shown as bullets.
- The release also carries the web installer's other parts for each chip: bootloader, partition table and initial `otadata` ([below](#first-install-from-the-browser)).
- Versions use semantic versioning (`0.4.1`). A release is a tagged commit named after the version.

## Signing keys

- The private signing key never enters the repository. `/keys/` is git-ignored for local builds.
- Release builds are signed by CI, with the key held as a repository secret.
- Builds signed with a different key (forks, local development) are rejected by official firmware, and the other way round. A fork ships its own public key.

## First install from the browser

The project website on GitHub Pages has an install page modelled on Tasmota's web installer ([tasmota/install](https://github.com/tasmota/install)). The person plugs the ESP32 into a computer by USB and presses Install. The page flashes the latest release over Web Serial with ESPHome's upstream [ESP Web Tools](https://github.com/esphome/esp-web-tools); tasmota/install uses a fork of it. It is the easy path to the serial flashing that stays open ([licence note](#licence-note-gpl-30)).

- **Browsers.** ESP Web Tools lists Chrome, Edge and Firefox on a computer, and Chrome on Android; iPhone and iPad can't flash. Other browsers see an explanation and a link to flashing with `esptool`. Boards with a CP210x or CH34x USB-to-serial chip may need a driver, and the page names it. ESP32-S3 and ESP32-C6 boards that use the chip's own USB port need none.
- **A build per chip.** The manifest lists a build for each supported chip family (`ESP32`, `ESP32-S3`, `ESP32-C6`), and ESP Web Tools picks the one matching the connected chip. Every integration is in the official image ([architecture.md](architecture.md#integrations)), so there is nothing to choose. A board with an unsupported chip gets a clear message instead of a failed flash.
- **New install or update.** ESP Web Tools treats an install as new unless the device reports, over Improv Serial, firmware with the manifest's name (`KazeBridge32`). A new install erases the whole flash by default. The manifest sets `new_install_prompt_erase`, so the person can choose to keep the data instead. Since the firmware speaks Improv (below), reinstalling over a running bridge is offered as an update, which keeps the settings and the pairing.
- **Separate parts, not one merged image.** Each build lists the bootloader (at `0x1000` on the classic ESP32, `0x0` on the ESP32-S3 and ESP32-C6), the partition table, the initial `otadata` and the app for `ota_0`, each at its own offset. A merged image written from offset 0 would fill the gap over `nvs` and wipe the settings even when the person chose not to erase.
- **Files served by the site.** The Pages workflow copies the parts from the GitHub release into the site, and the manifest points at them with relative paths, as tasmota/install does, so the page never fetches release assets from another origin.
- **The same signed app.** The app part is the signed image that network updates install, so a bridge installed from the browser takes later updates over the network.
- **Own builds.** A second option flashes a merged image from the computer at offset 0, for custom builds and forks. Like an erase, it overwrites the settings, so the page suggests a [settings backup](settings-page.md#settings-backup) first.
- **Source.** Each release offered on the page links to its tagged source.
- **Languages.** The page is part of the website, so it comes in English, 繁體中文 and 日本語, from the website's text file.
- **Pinned tooling.** ESP Web Tools is pinned to a version and served from the site, not loaded from a CDN.
- **Improv Wi-Fi.** Like Tasmota, the firmware answers [Improv Wi-Fi](https://www.improv-wifi.com/) over serial, so right after flashing the installer asks for the Wi-Fi network and password and hands them over. The bridge joins and reports its address, and the installer's link continues setup at `discover` on the home network ([setup-flow.md](setup-flow.md#wi-fi-from-the-installer)). The first boot must answer Improv within the manifest's `new_install_improv_wait_time`, so set that to cover a first boot.
- **Without Improv.** When the person skips the Wi-Fi step, or flashes from a browser that can't, the bridge starts its setup hotspot and setup goes on as in [setup-flow.md](setup-flow.md).

**Erasing resets the pairing.** Erasing clears the whole flash. That includes the HomeKit pairings and Matter fabrics in `nvs`, and the pairing codes in `fctry`; the bridge then generates new codes on first boot. Next to the install button, the page says what to do after an erase. In Apple Home or the Matter apps, remove the old KazeBridge32 accessory, which no longer responds. Then pair again with the new code shown in the bridge's web UI. A code printed on the bridge no longer applies.

## Licence note (GPL-3.0)

GPL-3.0 requires that people who receive the firmware on a consumer device can install modified versions of it. Signature checking applies to **network updates only**. Do not enable Secure Boot or flash encryption in a way that locks serial flashing, so anyone can still flash their own build over USB. If bridges are ever sold with the firmware preinstalled, check this point again with someone qualified.
