# HTTP API (draft)

> **Status: draft.** This is a proposal derived from the screens in [setup-flow.md](setup-flow.md) and [settings-page.md](settings-page.md). Nothing implements it yet. Change it freely until the first release, and keep it in sync with the code afterwards.

The bridge serves the web UI at `/` and a JSON API under `/api/`. All bodies are UTF-8 JSON unless noted. Long-running actions return `202 Accepted`, and their progress arrives over the WebSocket, or by polling the matching `GET`.

## Conventions

- Errors return a 4xx/5xx status with `{"error": "<code>"}`. The `<code>` values are stable strings the UI maps to translated text, for example `wrong_password`, `credential_rejected` or `unsigned`.
- Secrets (the Wi-Fi password, adapter keys, the MQTT password) are write-only. `GET` responses never include them; they report `"set": true` instead. The settings backup is the one exception, and it needs the admin password again.
- Units are identified as `<integration>:<id>` ([architecture.md](architecture.md#integrations)), for example `daikin:a45b2c107f41` (adapter MAC in lowercase hex without separators). In paths the ID is URL-encoded.

## Common

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/info` | Bridge ID (last 4 MAC hex digits), mDNS hostname, firmware version, `mode` (`setup` or `normal`), saved UI language or `null`, platform, whether an admin password is set |
| `PUT` | `/api/lang` | `{"lang": "en" \| "zh-Hant" \| "ja" \| null}`. `null` goes back to auto-detection |
| `GET` | `/api/ws` | WebSocket: log lines, unit state changes, Wi-Fi and OTA progress events |

## Setup

Setup endpoints exist only until setup finishes. After that they return `403`. The Wi-Fi endpoints answer only to clients on the hotspot. The others also answer on the home network, where setup continues after the [handoff](setup-flow.md#joined).

**On the hotspot:**

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/wifi/scan` | Start a scan (`202`) |
| `GET` | `/api/wifi/scan` | `{"scanning": bool, "networks": [{"ssid", "rssi", "level": 1-3, "secure", "channel"}]}` |
| `POST` | `/api/wifi/connect` | `{"ssid", "password"}`, starts joining (`202`) |
| `GET` | `/api/wifi/status` | `{"phase": "joining" \| "dhcp" \| "joined" \| "failed", "error": "wrong_password" \| "not_found" \| "no_ip" \| null, "ip", "hostname"}` |

**On the hotspot and the home network:**

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/reach` | `{"via": "hotspot" \| "home"}`: which side the request came from, judged by the client's address. Sends `Access-Control-Allow-Origin: *`, because the `joined` page on `192.168.4.1` calls it on the bridge's home address to decide when to move there. Answers in every mode, not only during setup |

**On the home network:**

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/units/discover` | Start discovery in every local integration at once (`202`) |
| `GET` | `/api/units/discovered` | `[{"id", "integration", "name", "protocol", "ip", "status": "ready" \| "needs_credential" \| "unsupported", "credential": {"type": "digits", "length": 13} \| null, "credential_ok", "reason": "cloud_only" \| null}]`. The integration declares the credential type; the page draws the matching sheet |
| `POST` | `/api/units/{id}/credential` | `{"secret"}` → `200`, or `403 {"error": "credential_rejected"}` |
| `PUT` | `/api/units` | `{"ids": [...]}`: the units to add |
| `PUT` | `/api/platform` | `{"platform": "homekit" \| "matter"}` |
| `GET` | `/api/pairing` | `{"platform", "code", "setup_uri", "qr": {"size": n, "modules": "<base64 bitmap>"}}`. `setup_uri` is the QR payload (`X-HM://…` for HomeKit, `MT:…` for Matter); the page uses it for the "Open in Home" link. The page draws the QR code from the module matrix |
| `POST` | `/api/setup/finish` | Ends setup mode and starts the 5-minute hotspot shutdown |

## Admin

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/admin/password` | `{"password"}`. Only allowed while no password is set; logs in as well |
| `POST` | `/api/login` | `{"password"}` → session cookie (`HttpOnly`, `SameSite=Strict`) |
| `POST` | `/api/logout` | Ends the session |

Everything below needs a session. State-changing requests also need a custom header (for example `X-KazeBridge: 1`) as cheap CSRF protection on top of `SameSite`.

## Status and units

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/status` | Bridge rows (firmware, uptime, RSSI, free and lowest heap, platform with controller or fabric count, MQTT state) and a summary per unit |
| `GET` | `/api/bridge` | Bridge information: firmware, running, hardware, memory, network and services groups ([settings-page.md](settings-page.md#bridge-information)) |
| `GET` | `/api/bridge/debug` | Plain-text block for "Copy Information", English, without network name, BSSID, IP addresses, MAC and MQTT broker host |
| `GET` | `/api/units/{id}` | Connection details, health and current state |
| `POST` | `/api/units/{id}/poll` | Poll now (`202`); the result arrives as a state event and a log line |
| `GET` | `/api/units/{id}/debug` | Plain-text debug block for "Copy Debug Info" |
| `PUT` | `/api/platform` | Switch platform; the bridge restarts and must be paired again |

## Logs

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/logs` | The current ring buffer as `[{"t", "lv", "tag", "msg"}]`, newest first. New lines arrive over the WebSocket |

## MQTT

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/mqtt` | Settings (password reported as `set`) and connection state |
| `PUT` | `/api/mqtt` | Save and reconnect; state changes arrive over the WebSocket |

## Firmware

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/firmware` | Running version and slot, previous version, whether rollback is possible |
| `POST` | `/api/firmware/check` | `{"latest", "available": bool, "notes": [...]}` |
| `POST` | `/api/firmware/install` | Download and install the latest release (`202`) |
| `POST` | `/api/firmware/upload` | Raw `.bin` body, streamed into the OTA slot. Errors: `wrong_chip`, `unsigned`, `bad_signature` |
| `POST` | `/api/firmware/rollback` | Boot the previous slot |
| `POST` | `/api/backup` | `{"password"}` → the settings backup as a JSON file download, secrets included. `403 {"error": "wrong_password"}` |
| `POST` | `/api/restore/check` | Backup file body → `{"bridge_id", "firmware", "network", "units", "same_bridge": bool}`. Error: `not_a_backup` |
| `POST` | `/api/restore` | Backup file body → `202`; the bridge replaces its settings and restarts |

OTA progress events carry `phase` (`download` \| `upload` \| `verify` \| `restart` \| `confirm` \| `done` \| `rejected`) and, during transfer, `pct`.
