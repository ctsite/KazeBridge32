# Firmware updates

The settings pages can update the firmware from GitHub Releases or from an uploaded `.bin` file ([settings-page.md](settings-page.md#firmware)). Two promises shape the design:

1. **Only firmware signed by the KazeBridge32 project is installed over the network.** Unsigned or modified images are always rejected, with no override, and the running version stays untouched.
2. **A bad update undoes itself.** If the new version can't reach Wi-Fi or the air conditioners, the bridge goes back to the previous version without anyone touching it.

## Mechanism (ESP-IDF)

- **Two app slots**, `ota_0` and `ota_1`, plus `otadata`. The new image goes into the slot that isn't running. The Firmware tab shows the running slot.
- **Signature check before switching slots.** Build with signed app images and verify on update (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` and `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`). The running firmware checks the new image against the project's public key after it is written and before the boot slot changes. Which signing scheme is available depends on the chip and its revision; check the ESP-IDF docs for the chosen target.
- **App rollback** (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). A new image boots in the pending-verify state. The firmware runs a self-test, then calls `esp_ota_mark_app_valid_cancel_rollback()` on success, or `esp_ota_mark_app_invalid_rollback_and_reboot()` on failure or timeout. A reset before the image is marked valid also rolls back.
- **Manual rollback** boots the other slot when it still holds a valid image. This is the "Roll Back to X" button.
- Downloads use `esp_https_ota` with the built-in certificate bundle. Uploads stream the request body straight into the OTA slot, so the image never has to fit in RAM.

## Self-test after an update

The new version is marked valid only when, within a time limit:

1. Wi-Fi is connected and has an IP address, and
2. the air conditioners answer: at least the units that answered before the update.

Open question: if every unit was already offline before the update (for example a power cut), the second check must not cause a pointless rollback. Record the reachable set before rebooting into the new image.

The phases shown on the Firmware tab map to: Downloading/Uploading (writing the slot) → Checking signature → Restarting → Checking the new version works (the self-test) → Updated.

## Release source

- The bridge checks the latest GitHub release of the project repository, `tasict/KazeBridge32`. The slug is a build-time setting, so forks point it at their own repository. The project's own slug must never change after the first release.
- Asset naming: `kazebridge32-<version>.bin`, signed. Release notes come from the release body and are shown as bullets.
- Versions use semantic versioning (`0.4.1`). A release is a tagged commit named after the version.

## Signing keys

- The private signing key never enters the repository. `/keys/` is git-ignored for local builds.
- Release builds are signed by CI, with the key held as a repository secret.
- Builds signed with a different key (forks, local development) are rejected by official firmware, and the other way round. A fork ships its own public key.

## Licence note (GPL-3.0)

GPL-3.0 requires that people who receive the firmware on a consumer device can install modified versions of it. Signature checking applies to **network updates only**. Do not enable Secure Boot or flash encryption in a way that locks serial flashing, so anyone can still flash their own build over USB. If bridges are ever sold with the firmware preinstalled, check this point again with someone qualified.
