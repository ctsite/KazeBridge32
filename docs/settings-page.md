# Settings pages

After setup, the bridge serves its settings pages at `http://kazebridge32-xxxx.local` on the home network. `xxxx` is the bridge ID, which is also in the hotspot name and on the label. They use the same single HTML file as the [setup flow](setup-flow.md). Four tabs sit at the bottom: **Status**, **Logs**, **MQTT** and **Firmware**. Unit details open from Status.

## Admin password

- The first visit asks for an admin password before anything else: "Protect This Bridge. Create an admin password. You'll need it to change settings or update firmware." The minimum length is 8 characters. Button: "Save and Continue".
- Later visits ask for the same password.
- **Reset**: holding the button on the bridge for 10 seconds clears the admin password only. The Wi-Fi network, the added units and the HomeKit/Matter pairing are kept. The page says so under the password field.
- The password is stored as a salted hash, never in plain text (see [architecture.md](architecture.md#settings-kb_settings)).

## Status

Title "Status" with a pulsing **Live** indicator: the page receives updates without reloading.

**Air conditioners**, one row per added unit, each opening its unit detail:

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

## Unit detail

Header: status dot, unit name, and state text (Online / Online, with errors / Not responding).

**Connection**: Protocol, IP address, MAC address, adapter firmware, last update, response time, errors today, last error (for example "HTTP 429, retried after 2 s" or "Timeout after 20 s"), MQTT topic. Error values are shown in the status colour.

**Current state**: Power, Mode with setpoint, Fan, Room temperature, Outdoor temperature.

Buttons:

- **Poll Now** reads the unit right away and shows "Polling…" while it runs. The result also appears in the log.
- **Copy Debug Info** copies a text block with the unit's connection and state details, for bug reports. It shows "Copied" briefly.

## Logs

- A live list, newest first. Each line is `HH:MM:SS L tag message`, where `L` is `I` (info), `W` (warning) or `E` (error), each in its own colour.
- Filters: All, Warnings (warnings and errors), Errors.
- Pause / Resume freezes the list without losing lines.
- Log lines are always in English, whatever language the page uses, so they are easy to search and paste into an issue. The bridge keeps the last 64 KB in memory.
- Tags in use: `boot`, `wifi`, `poll`, `http`, `mqtt`, `hap`, `matter`, `ota`. Add new tags to this list.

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
| Topic prefix | `[A-Za-z0-9_-]` | `kaze` |
| Telemetry every (s) | digits | 60 |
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

Both end with "X is still running." A permanent footnote says that only firmware signed by the KazeBridge32 project can be installed, with no override. How that is enforced is in [firmware-update.md](firmware-update.md).

## Switching platform

The setup flow promises that HomeKit and Matter can be switched later "in settings" and paired again. The tabs above have no place for this yet. It needs a home, probably on Status next to the Platform row; see [roadmap.md](roadmap.md#open-questions).
