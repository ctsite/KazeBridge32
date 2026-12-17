# Settings pages

After setup, the bridge serves its settings pages at `http://kazebridge32-xxxx.local` on the home network. `xxxx` is the bridge ID, which is also in the hotspot name and on the label. They use the same single HTML file as the [setup flow](setup-flow.md). Four tabs sit at the bottom: **Status**, **Logs**, **MQTT** and **Firmware**. Unit details and Bridge information open from Status.

## Admin password

- The password is created during setup, on the home network, before devices are added ([setup-flow.md](setup-flow.md#protect)): "Protect This Bridge", with why it matters (others on the network could change the settings or read the Wi-Fi and account passwords stored on the bridge). The minimum length is 8 characters. Button: "Save and Continue", right under the field.
- Later visits ask for the same password. A visit after the password was cleared (see Reset) asks for a new one with the same screen.
- **Reset**: holding the button on the bridge for 10 seconds clears the admin password only. The Wi-Fi network, the added units and the HomeKit/Matter pairing are kept. The page says so under the password field.
- The password is stored as a salted hash, never in plain text (see [architecture.md](architecture.md#settings-kb_settings)).

## Status

Title "Status" with a pulsing **Live** indicator: the page receives updates without reloading.

An account the bridge can no longer sign in to puts an alert above the list: "Sign in to <brand> again: its devices reached through the cloud aren't answering." Tapping it opens the sign-in sheet.

**Air conditioners** (**Devices** when the bridge has other kinds), one row per added unit, each opening its unit detail:

- A status dot: green = Online, amber = Online, with errors, red = Not responding.
- Name and protocol (for example `DSIOT`, `BRP072C`, `BRP069`).
- What it is doing: "Cooling to 26° · Room 27.5°", "Heating to 22° · …", or "Off · …".
- Freshness: "updated 12 s ago", plus "2 errors today" when there were errors, or "no reply for 4 min" when not responding.

**Bridge**:

| Row | Example |
|---|---|
| Firmware | `0.4.1` |
| Uptime | 2 d 4 h 13 min |
| Wi-Fi signal | -58 dBm, good |
| Free memory | 180 KB (lowest 141 KB) |
| Platform | Apple Home, 2 controllers / Matter, 2 ecosystems |
| MQTT | Connected / Connecting… / Off |

The unit list ends with **Add Devices**, which runs the same discovery as [setup](setup-flow.md#discover) and adds the chosen units without leaving the settings pages.

**Accounts**, when the image has an integration that signs in: one row per such brand, with its mark, "<brand> Account", and "Signed in as <user>", "Signing in…", "Sign-in failed." or "Not signed in". A row opens the same sheet as in setup ([acct](setup-flow.md#acct-bottom-sheet)): sign in, or sign out after a confirmation that the devices stay but those reached through the cloud stop answering.

The section ends with links:

- **Pairing Code**: the current HomeKit setup code or Matter pairing code with its QR code, as on the setup [pair](setup-flow.md#pair) screen, for adding the bridge to a home app again.
- **Switch to Matter…** (or **Switch to Apple Home…**), see [Switching platform](#switching-platform).
- **Bridge Information**, which opens the page below.
- **Sign Out**.

## Bridge information

Everything about the bridge itself on one page, for troubleshooting and bug reports, modelled on Tasmota's Information page. It updates live like Status.

| Group | Rows |
|---|---|
| Firmware | Version and running slot (`0.4.1`, slot `ota_0`). Build date and time. ESP-IDF version. `esp-matter` and `esp-homekit-sdk` versions. Image size against the app slot size, so the room left for future versions shows |
| Running | Uptime (2 d 4 h 13 min). Started: date and time of the last start, or "clock not synced" before SNTP has synced. Last restart reason. Boot count. Clock: synced or not |
| Hardware | Chip: model, revision, cores and clock (`ESP32-S3 rev 0.2, 2 cores, 240 MHz`). Flash size. PSRAM size, or None. MAC address (the base MAC), with the bridge ID taken from it |
| Memory | Free heap, lowest since start, largest free block. Free PSRAM, when there is PSRAM |
| Network | Wi-Fi network, signal (dBm and level), channel, BSSID. Hostname, as the bridge actually got it. IP address, subnet mask, gateway, DNS server. Setup hotspot: on or off |
| Services | Platform, with controllers or ecosystems. MQTT: state, broker `host:port`, TLS, client ID. Integrations: each with its number of units (Daikin: 3 units) |

**Last restart reason.** Power on, reset button, firmware update, rollback, platform switch, watchdog, crash, or power supply too weak (brownout). The chip reports every deliberate restart only as a software restart, so the firmware records its own reason just before restarting and shows that.

**Restart Bridge**, after a confirmation, restarts the bridge; the page waits for it and reloads.

**Copy Information** copies the page as English text for bug reports. The copy leaves out the Wi-Fi network name, the BSSID, the IP addresses, the MAC address and the MQTT broker's host, and keeps the bridge ID. It shows "Copied" briefly.

Labels are translated like the rest of the UI. Versions, chip names and addresses are shown as they are. At every start, the `boot` log lines record the version, the chip and the restart reason, so copied logs carry them too.

## Unit detail

Header: status dot, unit name, and state text with its freshness, as in the Status row ("Online · updated 12 s ago · 2 errors today", "no reply for 4 min").

**Controls**, a card right under the header, for checking a unit and finding which one it is. It is the unit's state too, so there is no separate state card. Everything the unit offers is always drawn, and a control that can't be used is dimmed rather than hidden, so nothing moves under a finger:

- What the unit is doing ("Cooling to 26°", "Off", a dehumidifier's "Drying to 55%"), and under it the readings: room and outdoor temperature, humidity, PM2.5, "Tank full". The unit's mark moves while the unit reports that it is on and answers. It follows what the unit reports, not a change still on its way, so the mark starting or stopping is also the answer to a tap on power: air flows from an air conditioner, in the heat colour while heating; the water in a dehumidifier's drop rises and falls; the fan of an air purifier, heat exchanger or fan turns faster at higher fan speeds. On an air conditioner the small fan by the fan speed turns instead. The device lists in setup and discovery keep their marks still.
- **Power**, a round switch on the right.
- Climate units: the target temperature, large, between − and + buttons that step by the unit's own step within its range. Blue while cooling, orange while heating. Taps are collected and sent as one change once they stop for 0.7 s, or at once with any other change made meanwhile. Dry and fan modes have no target: "—".
- **Mode**: the climate modes the unit offers, or another kind's own mode names as the device gives them.
- **Fan**: one bar per speed the unit offers, rising from Quiet (the shortest) to the fastest level and lit up to the current one, with no digits on it. Tapping a bar or sliding across them picks a speed; a slide shows the speed under the finger and sends it once on release. A vertical swipe still scrolls the page. **Auto**, when the unit has it, is a chip beside the label, which says the setting in words ("Auto", "Quiet", "Level 3"). A small fan mark turns faster with the speed. Each bar is a button named after its speed, for keyboards and screen readers.
- Mode, fan and the target are dimmed while the unit is off; everything is dimmed while it isn't responding, with "Controls come back when the device answers."
- Below the card: "Not sure which device this is? Turn it on or off here and see which one responds."

Changes go through `POST /api/units/{id}/command` ([http-api.md](http-api.md#status-and-units)). The page shows a change at once, with "Sending…" in place of the readings, until the unit reports the new value (a setpoint that moved to the nearest whole degree counts). Then it shows "Confirmed by the device" for 3 s. A change the unit hasn't reported after 20 s, enough for a slow request with another queued ahead of it, is dropped, the page shows what the unit reports, and a note says the device hasn't confirmed it. A refused request (offline, unsupported) shows its error and drops the change at once. A unit this firmware doesn't support shows no controls.

**Connection**: Protocol, IP address, MAC address, adapter firmware, last update, response time, errors today, last error (for example "HTTP 429, retried after 2 s" or "Timeout after 20 s"), MQTT topic. Error values are shown in the status colour.

Buttons:

- **Poll Now** reads the unit right away and shows "Polling…" while it runs. The result also appears in the log.
- **Copy Debug Info** copies a text block with the unit's connection and state details, for bug reports. It shows "Copied" briefly.

## Logs

- A live list, newest first. Each line is `HH:MM:SS L tag message`, where `L` is `I` (info), `W` (warning) or `E` (error), each in its own colour.
- Filters: All, Warnings (warnings and errors), Errors.
- Pause / Resume freezes the list without losing lines.
- Log lines are always in English, whatever language the page uses, so they are easy to search and paste into an issue. The bridge keeps the last 64 KB in memory.
- Tags in use: `boot`, `wifi`, `poll`, `cloud`, `http`, `mqtt`, `hap`, `matter`, `ota`. `cloud` covers account sign-in and cloud connections. Add new tags to this list.

## MQTT

Lead: "Publish status and accept commands using Tasmota-style topics." The topic scheme is in [mqtt.md](mqtt.md).

A status line above the form: "Connected to host:port", "Connecting to host:port…" or "MQTT is off".

| Field | Type | Default |
|---|---|---|
| Enable MQTT | switch | off |
| Broker | text | |
| Port | digits | 1883 |
| Use TLS | switch | off. Turning it on changes a port of 1883 to 8883, and turning it off changes 8883 back. Any other port is left alone |
| Username | text | |
| Password | password | |
| Topic prefix | `[A-Za-z0-9_-]`, 1 to 16 characters | `kaze` |
| Telemetry every (s) | digits, 10 to 3600 | 60 |
| Home Assistant discovery | switch | on |

Below the form, a preview lists the topics of the first unit with the current prefix, so people can see the effect before saving. "Save" shows "Saving…" while the bridge reconnects.

## Firmware

Rows: **Running** (`0.4.1 (slot ota_0)`), **Previous** (the version in the other slot), **Update source** (GitHub Releases).

Actions while idle:

- **Check for Updates** shows "Checking…", then either "You're on the latest version." or a card: "Version X is available", the release notes as bullets, and "Install X".
- **Upload .bin File** installs a file from the computer.
- **Roll Back to X** boots the previous version. It is shown in red and is hidden while an update runs.

While installing, a card shows the phase, a percentage during transfer, and a progress bar:

1. Downloading, or Uploading `<file>`
2. Checking signature
3. Restarting
4. Checking the new version works

followed by "Updated to X" (or "Rolled back to X"). During the install the card says: keep the bridge plugged in; if the new version can't reach Wi-Fi or your air conditioners, it switches back to the previous one by itself.

Rejected files produce an alert and change nothing:

- Unsigned: "This firmware isn't signed. KazeBridge32 only installs signed releases. Nothing was changed."
- Bad signature: "Signature check failed. The file may have been modified or damaged. Nothing was changed."
- Wrong chip: "This firmware is for the <chip>, but this bridge is an <chip>. Nothing was changed."

All end with "X is still running." A permanent footnote says that only firmware signed by the KazeBridge32 project can be installed, with no override. How that is enforced is in [firmware-update.md](firmware-update.md).

## Settings backup

Tasmota-style backup and restore, on the Firmware tab below the firmware actions.

- **Back Up Settings** asks for the admin password again (wrong attempts count toward the sign-in limit), then downloads `kazebridge32-<id>-<date>.json`. The file holds every settings document as stored, keys unknown to this version included ([architecture.md](architecture.md#compatibility-across-versions)). It also records the bridge ID and the firmware version that wrote it.
- **Secrets are included:** the Wi-Fi password, adapter keys, the MQTT password, cloud account sign-ins and the admin password hash. The file is plain JSON, so the button says so: "This file contains your Wi-Fi password and device keys. Keep it private." Access tokens are left out, because the bridge gets new ones by signing in.
- **Not included:** the pairing codes in `fctry`, and the HomeKit pairings and Matter fabrics, which belong to the platform SDKs. Restoring onto the same bridge leaves its pairing alone. Restoring onto another bridge, or onto one that was erased, works like a fresh bridge: remove the old accessory from the home apps and pair again.
- **Restore Settings** takes such a file and shows what it holds before changing anything: bridge ID, firmware version, network name, number of units. "Restore and Restart" replaces the settings and restarts the bridge. The admin password is then the one stored in the backup, and the page says so.
  - A backup from another bridge is accepted, with a note that the bridge ID differs. Names follow this bridge's own ID.
  - A backup from a newer version is accepted. Keys this version doesn't know are stored and kept.
  - A backup from an older version gets the defaults for its missing keys.
- A file that isn't a KazeBridge32 backup changes nothing: "This isn't a KazeBridge32 settings backup. Nothing was changed."

## Switching platform

The setup flow promises that HomeKit and Matter can be switched later "in settings" and paired again. The page puts it on Status, in the Bridge section under the Platform row: "Switch to Matter…" asks first: the bridge restarts with the other platform; remove "KazeBridge32 xxxx" from the home app first, and pair again with the code shown afterwards; devices and settings are kept. It then calls `PUT /api/platform`, waits for the restart and opens the pairing code. A platform the image doesn't carry is not offered.
