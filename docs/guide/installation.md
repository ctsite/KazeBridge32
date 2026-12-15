# Installation

KazeBridge32 runs on an ESP32 development board. Until the first release, it is installed by building it from source and flashing it over USB.

## Boards

| Board | Build | Platforms |
|---|---|---|
| Classic ESP32 with 8 MB flash | `esp32` | HomeKit or Matter |
| Classic ESP32 with 4 MB flash (for example NodeMCU-32S, ESP32-DevKitC with WROOM-32) | `esp32-4mb` | HomeKit only |
| ESP32-S3 with 8 MB flash | `esp32s3` | HomeKit or Matter |
| ESP32-C6 with 8 MB flash | `esp32c6` | HomeKit or Matter |

Which builds fit which modules for good, and whether PSRAM is needed, is still being measured.

## Building and flashing from source

On macOS or Linux, with git and Python 3 installed:

```sh
git clone https://github.com/tasict/KazeBridge32
cd KazeBridge32
tools/setup_sdks.sh            # once; add --no-matter if you only build esp32-4mb
. tools/env.sh
tools/build.sh esp32-4mb -p /dev/cu.usbserial-0001 erase-flash flash monitor
```

Replace `esp32-4mb` with the build for your board, and the port with your board's serial port (`ls /dev/cu.*` on macOS, `/dev/ttyUSB0` on Linux). If flashing doesn't start, hold the board's BOOT button while it connects.

`erase-flash` clears whatever was on the board before. Use it for the first install, and whenever you move between the 4 MB and 8 MB layouts. Leave it out to update a bridge you built yourself and keep its settings and pairing. Erasing also clears the HomeKit or Matter pairing and the pairing codes; afterwards, remove the old bridge from the Home app and pair again with the new code.

`monitor` shows the bridge's log; press Ctrl+] to leave it. The first lines show the version, the chip and the restart reason.

## After flashing

The bridge opens a Wi-Fi hotspot named `KazeBridge32-XXXX`, where `XXXX` is its bridge ID. Join it with a phone, and the setup page opens; if it doesn't, open `http://192.168.4.1/`.
