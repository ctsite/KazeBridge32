# Custom builds

The official images carry every brand, both smart home platforms and every UI language, and update from this project's website. A build of your own can change that, Tasmota style: you change a few lines in one header file, build, and flash over USB.

## How it works

- [`config/user_config.h`](../../config/user_config.h) lists every option with the value of the official images. Don't edit it.
- Your changes go in `config/user_config_override.h`, which git ignores. Start from [`config/user_config_override_sample.h`](../../config/user_config_override_sample.h): copy it, then change each option with `#undef` first:

  ```c
  #undef  KB_INT_HITACHI
  #define KB_INT_HITACHI 0
  ```

- The build doesn't compile these files. `tools/kb_config.py` reads them when the build is configured, checks every value, and turns them into the ESP-IDF configuration and a small C header. So they may hold only `#define` and `#undef` lines and comments. Values are numbers (`0` off, `1` on) or `"strings"`; a long string can be split into `"several" "parts"`.
- `python3 tools/kb_config.py show` prints what a build will use, with a `*` beside each changed option.
- A changed option takes effect at the next build, in an existing build directory too:

  ```sh
  . tools/env.sh
  KB_BUILD_ROOT=~/esp/build tools/build.sh esp32 build
  KB_BUILD_ROOT=~/esp/build tools/build.sh esp32 -p /dev/cu.usbserial-XXXX flash monitor
  ```

- The boot log names the options the build changed, never their values, so a log tells a custom build apart from an official one.

## Options

| Option | Official value | What it does |
|---|---|---|
| `KB_INT_DAIKIN`, `KB_INT_PANASONIC`, `KB_INT_COMFORTCLOUD`, `KB_INT_HITACHI`, `KB_INT_AIRCLOUD`, `KB_INT_EXOSITE`, `KB_INT_MHI`, `KB_INT_ECHONET`, `KB_INT_AIRMON`, `KB_INT_DYSON`, `KB_INT_MELECTW`, `KB_INT_MELEC`, `KB_INT_KUMO` | `1` | `0` leaves a brand out, to save flash. At least one stays on. Devices of a brand left out stay stored on the bridge, shown as not supported, until an image with that brand runs again |
| `KB_MATTER` | `1` | `0` leaves Matter out of an 8 MB build. HomeKit is always in; 4 MB builds never have Matter |
| `KB_UI_LANGUAGES` | `""` | `""` builds in every language. A space-separated list of codes from `i18n/languages.json` builds only those; each language left out saves about 14 KB. With one language the page has no language button |
| `KB_UI_DEFAULT_LANGUAGE` | `""` | The language the page falls back to. `""` means the registry's default when it is built in, else the first one listed |
| `KB_OTA_URL` | this project's `release.json` | Where Check for Updates looks. See [Your own update server](#your-own-update-server) |
| `KB_OTA_BETA_URL` | the site's `beta.json` | A second address of the same shape. When set, the Firmware tab offers a Beta channel next to Stable (`KB_OTA_URL`); `""` offers Stable only |
| `KB_OTA_CA_FILE` | `""` | The CA certificate of an update server with a self-signed certificate |
| `KB_OTA_BUILD` | `""` | The `<build>` part of the asset name the bridge looks for; `""` means the chip, or `esp32-4mb` |
| `KB_FIRMWARE_NAME` | `""` | The name reported to the web installer, which offers an update without erasing only when it matches its manifest |
| `KB_SIGNING_KEY` | `""` | The private key that signs your images. See [Signing](#signing) |
| `KB_MQTT_CA_FILE` | `""` | The CA certificate of an MQTT broker with a self-signed certificate. With it, only brokers that CA signed are accepted |
| `KB_WIFI_SSID`, `KB_WIFI_PASSWORD` | `""` | First boot only: join this network at once |
| `KB_MQTT_HOST`, `KB_MQTT_PORT`, `KB_MQTT_TLS`, `KB_MQTT_USER`, `KB_MQTT_PASSWORD`, `KB_MQTT_PREFIX` | empty | First boot only: start with MQTT on and these settings. Port `0` means 1883, or 8883 with TLS. The prefix makes each bridge's device topic `<prefix>_<bridge ID>`, so bridges sharing the build keep apart ([mqtt.md](../mqtt.md#topic-names)) |
| `KB_HOTSPOT_PASSWORD` | `""` | Protects the `KazeBridge32-XXXX` setup hotspot with WPA2 (8 to 63 characters). Put it on the bridge's label |
| `KB_MAX_UNITS` | `0` | Devices per bridge; `0` means 8 on a classic ESP32 without PSRAM, 12 on one with PSRAM, and 24 on other chips. Below the limit, a device is added only while the bridge has memory for it. Matter's endpoint table is sized to match |
| `KB_TLS_SLOTS` | `0` | TLS sessions open at once; `0` means 2 without PSRAM and 4 with it |
| `KB_BUTTON_GPIO` | `-1` | The reset button; `-1` means the board's boot button |

File options (`KB_OTA_CA_FILE`, `KB_MQTT_CA_FILE`, `KB_SIGNING_KEY`) take a file name in `config/` or an absolute path. Certificates are public and may sit in `config/`. A private key must not: git ignores only the override header there, so give the key as an absolute path outside the repository.

## First-boot presets

The Wi-Fi and MQTT presets only fill settings a bridge doesn't have yet, after flashing with erase. They never change saved settings, which belong to the bridge's own pages. With a Wi-Fi preset, a new bridge joins the network at once and setup continues at `http://kazebridge32-xxxx.local`, starting with the admin password. The setup hotspot still comes up, so a wrong preset can be corrected from a phone.

Presets put their passwords into the firmware image and the build directory. Don't share such an image or publish such a build.

## Signing

The bridge installs updates over the network only when they are signed with the same key as the image it runs. A custom build is signed with your key, so:

- it can't install the official releases, and official images can't install yours;
- if you lose the key, bridges running your build can only be updated over USB. Back it up.

Each chip needs its own kind of key: ECDSA P-256 for the classic ESP32, RSA-3072 for the ESP32-S3 and ESP32-C6. The build checks the key against the chip and stops with the command that makes the right kind:

```sh
espsecure.py generate_signing_key --version 1 my_esp32_key.pem                    # classic ESP32
espsecure.py generate_signing_key --version 2 --scheme rsa3072 my_s3_c6_key.pem   # ESP32-S3, ESP32-C6
```

With `KB_SIGNING_KEY ""` the build uses `keys/` in the repository, which `tools/build.sh` fills with a development key on the first build.

## Your own update server

`KB_OTA_URL` points at a JSON file in the shape of a GitHub release. The bridge reads only these fields:

```json
{
  "tag_name": "1.2.0",
  "body": "- What changed\n- Another change",
  "assets": [
    {"name": "kazebridge32-1.2.0-esp32.bin", "browser_download_url": "https://ota.example.net/kb/kazebridge32-1.2.0-esp32.bin"}
  ]
}
```

- GitHub, Gitea or Forgejo releases work as they are, and so does a static file on any web server. `tools/make_manifest.py release-json` writes such a file for a release.
- The bridge installs the asset named `kazebridge32-<version>-<build>.bin`, and only when the version is newer than the one running. Uploading a file on the Firmware tab still installs an older version.
- A URL starting with `http://` is allowed, and then its downloads may be `http://` too. Images are signature-checked either way, so plain http can at worst hold an update back. With an `https://` URL every download must be https.
- For a server with a self-signed certificate, set `KB_OTA_CA_FILE` to the CA certificate that signed it, or to the server's own certificate. It is trusted for the hosts in `KB_OTA_URL` and `KB_OTA_BETA_URL` only; a redirect to another host is checked against the public certificate authorities.
- The Firmware tab names the source: `github.com/<owner>/<repo>` for GitHub, otherwise the server's host and folder, without the file name.
- `KB_OTA_BETA_URL` adds a Beta channel, chosen on the Firmware tab. A beta must still be newer than the running version, so switching back to Stable offers nothing until a stable release passes the beta.

## Checking a build

- Build with the SDK versions in `tools/sdk_versions.sh`. The build changes a copy of ESP-IDF's mbedTLS for older adapters and stops when it finds another version ([why](../architecture.md#tls-for-old-adapters)).
- `python3 tools/kb_config.py show` lists the options and marks the changed ones.
- `python3 tools/kb_config.py selftest` checks the parser itself.
- To go back to the official options, delete `config/user_config_override.h` and build again.
