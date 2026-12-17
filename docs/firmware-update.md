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
- **Build check.** An uploaded image for the same chip but another flash size (the 4 MB build on an 8 MB bridge, or the other way round) is rejected too (`wrong_build`), from the flash size in the same header, since the partition tables differ.
- **Newer only.** A release downloaded by the bridge must be newer than the running version (`not_newer`), so an update server can't push a bridge back. Uploading an older image and Roll Back still can.
- Downloads use `esp_https_ota` with the built-in certificate bundle, or the update server's own CA certificate in a custom build (below). Uploads stream the request body straight into the OTA slot, so the image never has to fit in RAM.

## Self-test after an update

The new version is marked valid only when, within a time limit:

1. Wi-Fi is connected and has an IP address, and
2. the units on the local network answer: at least those that answered over the local network before the update.

Units reached through a vendor's cloud don't count, so an internet or vendor outage during the self-test can't roll back a working image. A Panasonic unit counts when it answered locally before the update.

Open question: if every unit was already offline before the update (for example a power cut), the second check must not cause a pointless rollback. Record the reachable set before rebooting into the new image.

The phases shown on the Firmware tab map to: Downloading/Uploading (writing the slot) → Checking signature → Restarting → Checking the new version works (the self-test) → Updated.

## Release source

- The bridge reads one small JSON file, `release.json`, from a URL set at build time. Official images from 0.2 on use the project site, `https://kazebridge32.ctsite.cc/firmware/release.json`, whose images are the site's own copies of the release's (user's decision, 2026-12-17). The site is rebuilt from the latest release once the release workflow has finished, so a new version shows there a few minutes after the release.
- 0.1.0 reads `https://github.com/ctsite/KazeBridge32/releases/latest/download/release.json`, which GitHub redirects to the newest release's copy. Every release keeps attaching that file, so 0.1.0 bridges still find updates; their first update moves them to the site.
- Why the site: the domain belongs to the project, so the releases can move to another host without stranding bridges, and a check and a download each need one TLS connection to one host, where GitHub's redirect to its download host takes two. That matters on a classic ESP32 without PSRAM. It also lets an update be held back by not publishing the site. It depends on `ctsite.cc` being renewed and on the site answering bridges. The site is served through Cloudflare, and a bridge can't pass a Cloudflare challenge: on 2026-12-17 a bridge's check got HTTP 403 from a managed challenge. Cloudflare must therefore never challenge `/firmware/`, and before the first release that reads the site, a check from a real bridge must succeed. The URL must not change again; another host takes over the address, not the other way round.
- `release.json` has the shape of GitHub's release JSON, cut to the fields the bridge reads: `tag_name`, `name`, `body` (the release notes) and `assets`, each with `name` and `browser_download_url`. It lists the app images only, which keeps it small (the bridge accepts up to 48 KB). The release workflow writes it with `tools/make_manifest.py release-json` and attaches it to the release; the site's copy is the same file with the images' addresses moved to the site (`make_manifest.py site --base-url`). A URL on `api.github.com/repos/<owner>/<repo>/releases/latest` is read the same way, so forks can also point at GitHub's API.
- **Custom builds** point `KB_OTA_URL` at their own server, which serves a `release.json` of the same shape and the images it names ([custom-builds.md](guide/custom-builds.md)). `KB_OTA_CA_FILE` adds the server's own CA certificate, for a self-signed one; it is trusted for that server's host only, and every other connection keeps the certificate bundle. Plain `http://` works only when the URL itself is `http://`. The images must still be signed with the build's own key. The Firmware tab names the source: `github.com/<owner>/<repo>` for GitHub, else the host and path.
- Asset naming: `kazebridge32-<version>-<chip>.bin`, signed, with `<chip>` one of `esp32`, `esp32s3` and `esp32c6`. Each build looks only for the asset of its own build, matching the whole name, never a prefix: the installer parts below start with the same name. Like the URL, the naming is fixed from the first release, because shipped firmware looks for its asset by name. A chip added later only adds a name. Release notes come from the release body and are shown as bullets.
- The 4 MB custom build for the classic ESP32 (HomeKit only) is attached too, with `esp32-4mb` in place of `<chip>`. Its partition table differs from the 8 MB one, so a bridge running it looks for `kazebridge32-<version>-esp32-4mb.bin` and never installs the `esp32` image, and the other way round. Both are classic ESP32 images, so the chip check alone can't tell them apart.
- The release also carries the web installer's other parts for each build: bootloader, partition table and initial `otadata` ([below](#first-install-from-the-browser)). The full list, with `<build>` one of `esp32`, `esp32s3`, `esp32c6` and `esp32-4mb`:

  | Asset | Contents |
  |---|---|
  | `kazebridge32-<version>-<build>.bin` | The signed app. Network updates install it, and the installer writes it to `ota_0` |
  | `kazebridge32-<version>-<build>-bootloader.bin` | The second-stage bootloader |
  | `kazebridge32-<version>-<build>-partition-table.bin` | The partition table |
  | `kazebridge32-<version>-<build>-ota-data-initial.bin` | The initial `otadata`, which boots `ota_0` |
  | `kazebridge32-<version>-<build>-flasher-args.json` | ESP-IDF's `flasher_args.json` for the build, with the file names replaced by the asset names above. The installer and the `esptool` instructions take the offsets from it |
  | `kazebridge32-<version>-<build>-factory.bin` | The four parts above merged into one image that starts at flash offset 0, the gaps filled with `0xFF`, as `esptool merge_bin` makes it. For a first install with `esptool` or another flashing tool: one file, written at `0x0`. It covers `nvs` and `fctry`, so it erases the settings and pairing. The Firmware page refuses it by its name and says which file to upload instead. Added after 0.1.0, whose release got it afterwards (user's request, 2026-12-17, following Tasmota's `.factory.bin`) |
  | `SHA256SUMS` | Checksums of every asset |

  `tools/make_manifest.py assets` stages these from a build directory.
- Versions use semantic versioning (`0.4.1`). A release is a tagged commit named after the version. The tag is annotated, and its message holds the release notes, one `- ` bullet per line. Pushing it runs `.github/workflows/release.yml`, which checks that the tag equals `version.txt`, builds and signs every build, and publishes the release with the tag's message as its body.

## Signing keys

- The private signing key never enters the repository. `/keys/` is git-ignored for local builds.
- Release builds are signed by CI, with the key held as a repository secret. Each chip's sdkconfig defaults choose the scheme and the key file. The classic ESP32 builds use ECDSA P-256 (`keys/signing_key_ecdsa.pem`, secret `KB_SIGNING_KEY_ECDSA`). The ESP32-S3 and ESP32-C6 builds use RSA-3072 (`keys/signing_key_rsa3072.pem`, secret `KB_SIGNING_KEY_RSA3072`). The release workflow writes the key from the secret before building, so `tools/build.sh` never generates a development key for a release. It fails when a secret is missing, and checks each app's signature with `espsecure.py verify_signature` after the build.
- CI builds of pushes and pull requests are signed with throwaway development keys. Their images are for testing only.
- Builds signed with a different key (forks, local development) are rejected by official firmware, and the other way round. A fork ships its own public key.

## First install from the browser

The project website on GitHub Pages has an install page modelled on Tasmota's web installer ([tasmota/install](https://github.com/tasmota/install)). The person plugs the ESP32 into a computer by USB and presses Connect. The page reads the board, then flashes the latest release over Web Serial with ESPHome's upstream [ESP Web Tools](https://github.com/esphome/esp-web-tools); tasmota/install uses a fork of it. It is the easy path to the serial flashing that stays open ([licence note](#licence-note-gpl-30)).

- **Browsers.** ESP Web Tools lists Chrome, Edge and Firefox on a computer, and Chrome on Android; iPhone and iPad can't flash. Other browsers see an explanation and a link to flashing with `esptool`. Boards with a CP210x or CH34x USB-to-serial chip may need a driver, and the page names it. ESP32-S3 and ESP32-C6 boards that use the chip's own USB port need none.
- **A build per chip.** The manifest lists a build for each supported chip family (`ESP32`, `ESP32-S3`, `ESP32-C6`), and ESP Web Tools picks the one matching the connected chip. Every integration is in the official image ([architecture.md](architecture.md#integrations)), so there is nothing to choose. A board with an unsupported chip gets a clear message instead of a failed flash.
- **4 MB boards.** A second option, labelled "4 MB boards (HomeKit only)", installs the 4 MB build. ESP Web Tools picks a build by chip family alone, and both this build and the 8 MB `esp32` build are `ESP32`, so it has a manifest of its own. Moving a bridge between the 8 MB and the 4 MB build needs an erase, because their partition tables differ, and the page says so.
- **Reading the board first.** An 8 MB image on a 4 MB board installs without complaint and then restarts forever, because the app stops at boot when the flash is smaller than its header says (`Detected size(4096k) smaller than the size in the binary image header(8192k)`). So on a computer the page takes the Connect click from ESP Web Tools and reads the board itself before the dialog opens (`site/assets/install.js`):
  1. It opens the chosen port and asks for Improv's current state, waiting as long as ESP Web Tools' dialog does (1.5 s), to learn whether running firmware answers.
  2. With [esptool-js](https://github.com/espressif/esptool-js), pinned in `tools/build_site.py` like ESP Web Tools, it enters the bootloader as ESP Web Tools does before installing, reads the chip and the flash size (from the flash chip's JEDEC ID), and resets the board back to its firmware.
  3. It keeps the chosen option if that option's build for the chip fits the flash, and otherwise moves to the other option whose build fits, saying so on the page: a classic ESP32 with 4 MB gets the 4 MB build. A 4 MB build chosen by hand on a larger classic ESP32 stays, since it may be an update of a bridge already on that build. A chip with no build, or a board too small for every build, is refused on the page with the reason. For an own build, the chip and the flash size in the image's header must match the board. When the flash size can't be read, the choice stays and the page asks to check it.
  4. When firmware answered Improv in step 1, it waits until the firmware answers again after the reset, at most the manifest's `new_install_improv_wait_time`, so that the dialog finds it and offers the update that keeps the settings. Then it opens ESP Web Tools' dialog on the same port with the chosen manifest, as ESP Web Tools' own button does.

  Each build's flash size comes from its bootloader's image header when the site is built (`esp_image_flash_size_t`), so the manifests stay as they are. When the board can't be read (some boards need BOOT held), the page says so and goes on with the chosen option. Chrome on Android, where ESP Web Tools talks to the board over WebUSB, keeps ESP Web Tools' own flow and the option chosen by hand.
- **New install or update.** ESP Web Tools treats an install as new unless the device reports, over Improv Serial, firmware with the manifest's name. Such an install is an update, and runs without asking about erasing. The names are `KazeBridge32` for the official build and `KazeBridge32 (4 MB)` for the 4 MB build, so the firmware must report the name of its own build. Then moving between the two flash layouts is never taken for an update. A new install erases the whole flash by default. The manifest sets `new_install_prompt_erase`, so the person can choose to keep the data instead. Since the firmware speaks Improv (below), reinstalling the same build over a running bridge is offered as an update, which keeps the settings and the pairing. Moving to the other flash layout is a new install, where the installer asks about erasing.
- **Separate parts, not one merged image.** Each build lists the bootloader (at `0x1000` on the classic ESP32, `0x0` on the ESP32-S3 and ESP32-C6), the partition table, the initial `otadata` and the app for `ota_0`, each at its own offset. A merged image written from offset 0 would fill the gap over `nvs` and wipe the settings even when the person chose not to erase. So the factory image is only for the `esptool` instructions below the installer: each board there offers it as the one-file new install, then the separate parts as the update that keeps the settings.
- **Files served by the site.** The Pages workflow (`.github/workflows/pages.yml`) copies the parts of the latest GitHub release into the site, and the manifest points at them with relative paths, as tasmota/install does, so the page never fetches release assets from another origin. It runs after each release and on changes to the site. The layout, written by `tools/make_manifest.py site`:

  | Path on the site | Contents |
  |---|---|
  | `install/`, `zh-TW/install/`, `ja/install/` | The install page |
  | `firmware/manifest.json` | ESP Web Tools manifest: `ESP32`, `ESP32-S3` and `ESP32-C6` with 8 MB flash |
  | `firmware/manifest-4mb.json` | ESP Web Tools manifest: classic `ESP32` with 4 MB flash |
  | `firmware/<version>/<build>/` | The release's parts for that build, and its factory image, under their asset names |
  | `assets/esp-web-tools/` | ESP Web Tools' web bundle, with its licence |
  | `assets/ewt-dialog.js` | Loads ESP Web Tools' install dialog, whose file name changes with each ESP Web Tools release, under a stable name |
  | `assets/esptool-js/` | esptool-js's browser bundle, with its licence, to read the board before installing |
- **The same signed app.** The app part is the signed image that network updates install, so a bridge installed from the browser takes later updates over the network.
- **Own builds.** A third option flashes a merged image from the computer at offset 0, for custom builds and forks (`tools/build.sh <variant> merge-bin` makes one). Like an erase, it overwrites the settings, so the page suggests a [settings backup](settings-page.md#settings-backup) first. The page reads the image header before offering Install: it names the chip the image is for, and refuses an app image or anything else that doesn't start like a merged image.
- **Source.** Each release offered on the page links to its tagged source.
- **Languages.** The page is part of the website, so it comes in English, 繁體中文 and 日本語, from the website's text file.
- **Pinned tooling.** ESP Web Tools is pinned to a version and served from the site, not loaded from a CDN. `tools/build_site.py` pins the version (10.5.2) and the sha512 of its npm tarball. The Pages workflow downloads the tarball, checks it, and copies its `dist/web` bundle and Apache-2.0 licence to `assets/esp-web-tools/`; the bundle is never committed.
- **Improv Wi-Fi.** Like Tasmota, the firmware answers [Improv Wi-Fi](https://www.improv-wifi.com/) over serial, so right after flashing the installer asks for the Wi-Fi network and password and hands them over. The bridge joins and reports its address, and the installer's link continues setup on the home network, starting with the admin password ([setup-flow.md](setup-flow.md#wi-fi-from-the-installer)). The first boot must answer Improv within the manifest's `new_install_improv_wait_time`, which is set to 30 seconds to cover a first boot.
- **Without Improv.** When the person skips the Wi-Fi step, or flashes from a browser that can't, the bridge starts its setup hotspot and setup goes on as in [setup-flow.md](setup-flow.md).

**Erasing resets the pairing.** Erasing clears the whole flash. That includes the HomeKit pairings and Matter fabrics in `nvs`, and the pairing codes in `fctry`; the bridge then generates new codes on first boot. Next to the install button, the page says what to do after an erase. In Apple Home or the Matter apps, remove the old KazeBridge32 accessory, which no longer responds. Then pair again with the new code shown in the bridge's web UI. A code printed on the bridge no longer applies.

## Licence note (GPL-3.0)

GPL-3.0 requires that people who receive the firmware on a consumer device can install modified versions of it. Signature checking applies to **network updates only**. Do not enable Secure Boot or flash encryption in a way that locks serial flashing, so anyone can still flash their own build over USB. If bridges are ever sold with the firmware preinstalled, check this point again with someone qualified.
