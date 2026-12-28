# Installation

Check that your [devices and Wi-Fi adapters are compatible](supported-devices.md) before choosing a board. One low-cost ESP32 can serve multiple units. Install KazeBridge32 only on the ESP32. Leave the air conditioners and their Wi-Fi modules in place with their original firmware.

You can keep using the original app and remote. For Panasonic, share the devices with a second account for the bridge so the phone app stays signed in.

Install the firmware from your browser at the [project website](https://kazebridge32.ctsite.cc/install/), or build it from source and flash the ESP32 over USB as described below.

## Boards

| Board | Build | Platforms |
|---|---|---|
| Classic ESP32 with 8 MB flash | `esp32` | HomeKit or Matter |
| Classic ESP32 with 4 MB flash (for example NodeMCU-32S, ESP32-DevKitC with WROOM-32) | `esp32-4mb` | HomeKit only |
| ESP32-S3 with 8 MB flash | `esp32s3` | HomeKit or Matter |
| ESP32-C6 with 8 MB flash | `esp32c6` | HomeKit or Matter |

What a board can do depends on its memory:

- **Full**: every supported device and brand, with their accounts, and MQTT with or without TLS. It needs 8 MB of flash and PSRAM: a classic ESP32 on a WROVER module, or an ESP32-S3 with 8 MB of octal PSRAM (modules named N8R8 or N16R8, for example).
- **Reduced**: Daikin air conditioners with a DSIOT adapter (firmware 2.8.0 and later) only, no accounts, and MQTT without TLS. Every 4 MB board runs reduced, and so does a board without PSRAM, such as an ESP32-WROOM board, an ESP32-S3 without PSRAM or an ESP32-C6. The ESP32-S3 without PSRAM and the ESP32-C6 may move to full once they are measured.

The web installer reads the board and warns before installing when it will run reduced; after installing, Bridge information shows the edition.

## Building and flashing from source

On macOS or Linux, with git and Python 3 installed:

```sh
git clone https://github.com/ctsite/KazeBridge32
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

## Usage statistics

After setup, the settings page asks once whether the bridge may share anonymous usage statistics: its version and board, how many devices of which brands and models it controls and how it reaches them, how often it restarts or crashes, and where in the firmware. Nothing is sent before you choose **Share**. Version 1.0.3 asks once more on bridges that were asked before, since the models are new in its reports. **Share Usage Statistics** on Bridge Information turns it on or off at any time, and **What Is Sent** there shows the whole report. More on the [privacy page](https://kazebridge32.ctsite.cc/privacy/).
