# HTTP API (draft)

> **Status: draft.** The firmware and the web UI implement this page. Change it freely until the first release, together with both sides, and keep it in sync with the code afterwards. The mock server (`tools/mock_server.py`) implements it too, for UI work without hardware.

The bridge serves the web UI at `/` and a JSON API under `/api/`. All bodies are UTF-8 JSON unless noted. Long-running actions return `202 Accepted`; their progress arrives over the WebSocket, or by polling the matching `GET`.

## Conventions

- Errors return a 4xx/5xx status with `{"error": "<code>"}`. The `<code>` values are stable strings the UI maps to translated text, for example `wrong_password`, `credential_rejected` or `unsigned`. Codes used by every endpoint:
  - `401 {"error": "login_required"}`: the endpoint needs an admin session.
  - `403 {"error": "setup_finished"}`: a setup-only endpoint after setup.
  - `403 {"error": "hotspot_only"}`: a Wi-Fi setup endpoint called from the home network.
  - `400 {"error": "bad_request"}`: the body is missing or malformed.
  - `403 {"error": "csrf"}`: a state-changing request without the `X-KazeBridge: 1` header.
  - `404 {"error": "not_found"}`, `405 {"error": "bad_method"}`: no such endpoint, unit or integration, or not with this method.
  - `500 {"error": "storage"}`, `503 {"error": "no_memory"}`: the bridge could not save or had no memory for the request; try again.
  - `409 {"error": "busy"}`: another request of the same kind is still running (discovery, a firmware install or upload).
- Every `POST`, `PUT`, `PATCH` and `DELETE` carries the header `X-KazeBridge: 1`. It is cheap CSRF protection on top of `SameSite=Strict`, because a cross-site form can't set it.
- Secrets (the Wi-Fi password, adapter keys, account passwords, the MQTT password) are write-only. `GET` responses never include them; they report `"set": true` instead. The settings backup is the one exception, and it needs the admin password again.
- Units are identified as `<integration>:<id>` ([architecture.md](architecture.md#integrations)), for example `daikin:001122aabbcc`. In paths the ID is URL-encoded (`daikin%3A001122aabbcc`).
- Times: `*_s` fields are seconds (ages or durations); `*_at` fields are Unix times in seconds, or `null` while the clock is not synced.
- Temperatures are °C as numbers; unknown values are `null`.

## Access rules

| Mode | Client on the hotspot | Client on the home network |
|---|---|---|
| Setup | The Wi-Fi endpoints, `/api/reach`, `/api/info`, language and clock, `PUT /api/setup/screen`, the WebSocket | `/api/info`, `/api/reach`, language and clock, creating the admin password, login; everything else with a session |
| Normal (after setup) | `/api/info`, `/api/reach`, login; the Wi-Fi endpoints with a session | `/api/info`, `/api/reach`, login; everything else, the Wi-Fi endpoints included, with a session |

- **Open in every mode:** `/api/info`, `/api/reach`, `GET /api/lang`, `POST /api/admin/password` and `POST /api/admin/decline` (only while no password is set), `/api/login`, `/api/logout`.
- **Open during setup, a session after:** `PUT /api/lang`, `PUT /api/time`. The page uses them on the password screens.
- **The Wi-Fi endpoints:** during setup, hotspot clients only (`403 hotspot_only` elsewhere). After setup, a session on either side: on the home network for Change Network in the settings pages, on the hotspot for when it came back because the saved network is gone.
- **Setup only:** `PUT /api/setup/screen` and `POST /api/setup/finish` (`403 setup_finished` after setup), for hotspot clients or with a session.
- **The WebSocket:** a session. During setup hotspot clients may connect without one, and get only `hello` and `wifi` events. Ending sessions (a new password, signing out, a restored backup) closes every WebSocket, and each page connects again if it still may. A browser's request must also come from the bridge's own page (`Origin` naming the same host as `Host`), since browsers let any site open a WebSocket to any address and read it. One that is refused is closed without an answer, and the page falls back to polling.
- **Everything else needs a session, in setup mode too:** discovery, probe, candidate credentials, accounts, adding units, platform, pairing, status, units, bridge information, logs, MQTT, firmware, backup, restore and restart. That is why the admin password is created first on the home network ([setup-flow.md](setup-flow.md#protect)). During setup it can't be created over the hotspot (`403 home_network_only`).

A request without the session it needs gets `401 login_required`. Sessions live in RAM, so every restart ends them and the page signs in again, except on a device that stays signed in ([Admin](#admin)).

**Without a password.** When the admin password was declined (`"admin": "declined"` in `/api/info`), every request from the home network counts as having a session, and no request from the hotspot does. A hotspot visitor then creates a password first, as after a reset (`POST /api/admin/password` is open while there is no password, outside setup on the hotspot too). With no cookie to rely on, the bridge also checks the `Host` header of every `/api/` request and the WebSocket: it must name the bridge, as its IP address, its hostname with or without a domain (`kazebridge32-7f3a`, `kazebridge32-7f3a.local`, `kazebridge32-7f3a.lan`) or the hotspot address, else `403 {"error": "host"}`. This keeps a web page that rebinds its own domain name to the bridge's address from using the API.

## Common

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/info` | Bridge summary, below. Never needs a session |
| `GET` | `/api/lang` | `{"lang": "<code>" \| null}`: the stored choice, `null` while the page follows the browser |
| `PUT` | `/api/lang` | `{"lang": "<code>" \| null}`. `null` goes back to detection. Any language tag of at most 15 characters (`en`, `zh-Hant`, `pt-BR`) is stored, else `400`: the list of languages belongs to the page ([i18n/README.md](../i18n/README.md)), so a new one needs no firmware change. Needs a session after setup |
| `GET` | `/api/reach` | `{"via": "hotspot" \| "home", "product": "KazeBridge32", "name": "kazebridge32-7f3a", "version": "0.10.0"}`. `via` is the side the request came from, judged by the client's address. `product`, `name` (the bridge's name on the network, without `.local`) and `version` (new in 0.10.0) let a page that looks for bridges at home say which one it found. Sends `Access-Control-Allow-Origin: *`, because the `joined` page on `192.168.4.1` calls it on the bridge's home address. So any website can read the answer, and nothing about addresses, the Wi-Fi network, devices or accounts belongs in it. Answers in every mode |
| `PUT` | `/api/time` | `{"tz_offset_min", "now"}`, and from this version `"tz_name"` and `"tz_rule"`: the browser's UTC offset in minutes east (-840 to 840), its time zone and that zone's rule ([Time zone](#time-zone)), and its clock as a Unix time, used only while the bridge has no time from the network. The zone is taken only while the bridge's time zone is automatic. Needs a session after setup |
| `GET` | `/api/ws` | WebSocket, below. Needs a session after setup |

`GET /api/info`:

```json
{
  "name": "KazeBridge32",
  "bridge_id": "7F3A",
  "hostname": "kazebridge32-7f3a.local",
  "ip": "192.0.2.42",
  "hotspot": "KazeBridge32-7F3A",
  "via": "hotspot",
  "version": "0.1.0",
  "chip": "ESP32",
  "mode": "setup",
  "setup_screen": "discover",
  "wifi_ssid": "Home",
  "lang": null,
  "platform": "homekit",
  "platforms": ["homekit", "matter"],
  "platform_kinds": {"homekit": null, "matter": ["climate", "air_purifier", "ventilator", "fan"]},
  "platform_parts_max": {"homekit": null, "matter": 8},
  "edition": "full",
  "edition_reason": null,
  "admin": "unset",
  "admin_set": false,
  "logged_in": false,
  "integrations": [
    {"id": "daikin", "brand": "Daikin", "probe": true, "account": null, "units": 2},
    {"id": "panasonic", "brand": "Panasonic", "probe": false, "account": {"user_label": "email", "state": "none", "code": false, "keeps_password": true, "cloud": false, "units": 0, "user": null}, "units": 0}
  ]
}
```

- `mode`: `setup` until `/api/setup/finish`, then `normal`.
- `setup_screen`: the last setup screen reached on the home network (`name`, `choose`, `discover`, `pair` or `done`), or `null`. Opening the bridge's address continues there.
- `admin`: `unset` (no password, nothing decided), `set`, or `declined` (the person chose to go without one). `admin_set` is `admin == "set"`, kept for pages that read it. `logged_in` is `true` for a request that counts as signed in, which without a password is every request from the home network.
- `hostname`: the bridge's `.local` name as it actually got it ([Network](#network)).
- `ip`, `wifi_ssid`: the station's address and network, or `null` before joining.
- `hotspot`: the setup hotspot's name, or `null` while it is off.
- `update` (new in 1.0.2): the version that can be installed as an update, as the bridge's last look at its channel found it ([firmware-update.md](firmware-update.md#the-daily-look)), or `null`. Only for a request that counts as signed in. The page reads it and never asks for it to be looked up; `POST /api/firmware/check` does that, and its answer counts here too.
- `stay`: how many devices stay signed in ([Admin](#admin)). Only for a request that counts as signed in.
- `usage` (new in 1.0.0): the choice about [usage statistics](usage-statistics.md), only for a request from the home network that counts as signed in, and only in an image that has the feature. `{"share": true | false | null, "seen": bool}`: `share` is `null` until somebody answers, also when an earlier version's question told less than this one's (then with `"again": true`, from 1.0.3 on), and `false` after a yes that was given for another address than this build's; `seen` says whether the question has opened by itself. `{"ready": false}` for a few seconds after a start, while the bridge checks its own signature.
- `platform_kinds`: for each platform in `platforms`, the unit kinds it shows in the home app, or `null` for every kind. The page warns about units the chosen platform leaves out (a dehumidifier with Matter); they stay on the bridge and in MQTT.
- `platform_parts_max`: for each platform, how many units may show the parts it shows only when turned on (Matter's outdoor temperature sensors, each an endpoint of its own), or `null` for no limit.
- `platform`: `homekit`, `matter`, `off` when the person turned both off (from 1.0.4), or `null` before a choice is made. `platforms` lists the ones this image carries (a 4 MB build has no Matter). An image with one platform reports it as chosen from the start.
- `edition`: `full` or `reduced` ([architecture.md](architecture.md#full-and-reduced-bridges)). `edition_reason` says why a bridge is reduced, `flash` (the 4 MB build) or `no_psram`, and is `null` when it is full. `integrations` lists only what the edition runs, so a reduced bridge lists Daikin alone.
- `integrations[].account`: `null` when the integration has no account. `user_label` names the sign-in's user field, which the page labels and types to match: `email`, `phone`, `email_phone` (either; Mitsubishi Electric Taiwan, Hitachi airCloud Go) or another value for a user name. `state` is `none`, `connecting`, `connected` or `error`. `code` is `true` for a brand whose sign-in takes a code the service emails (Dyson), so the page asks for it in a second step. `keeps_password` is `true` when the bridge keeps the account's password to sign in again by itself, because the brand's session expires, and `false` for a brand that runs on what its sign-in handed out (Dyson, Panasonic Comfort Cloud, Hitachi airCloud Go); the sign-in sheet says which. `cloud` is `true` for a brand whose units are all reached through its cloud (Daikin Onecta, Daikin SkyportHome, Hitachi, Exosite, AIRMON, Mitsubishi Electric Taiwan, Panasonic Comfort Cloud, Hitachi airCloud Go), so the sheet doesn't promise the local network. `units` counts the units a sign-out removes: those that live on the account, fewer than the integration's own `units` when it also reaches units without the account (Mitsubishi Electric's added by address, and Mitsubishi Electric US/Canada's that have answered at their address). `user` is the signed-in account's user name, sent only to a page with a session (`null` otherwise), because `/api/info` answers anyone. A brand whose service asks at sign-in for the country the account was registered in, or serves its countries from different places (Dyson; Mitsubishi Electric US/Canada), adds `regions`, the ISO 3166 codes it accepts (`["AE", "AT", ...]`), and `region`, the one the kept account was signed in with, or `null`. `link` is `true` for a brand whose account is signed in to [on the service's own page](#signing-in-on-a-services-page) (Xiaomi Home); its `regions` are then optional, and `region` may be `""`, which lets the bridge find the one with devices.

## Setup

These endpoints serve the setup flow. Discovery, credentials, accounts, adding units, `GET /api/pairing` and `PUT /api/platform` serve the settings pages too, for adding units, showing the pairing code and switching platform. Who may call each is in [Access rules](#access-rules).

**On the hotspot** during setup (`403 hotspot_only` from the home network). After setup, with a session from either side, for Change Network ([settings-page.md](settings-page.md#name--network)):

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/wifi/scan` | Start a scan (`202`) |
| `GET` | `/api/wifi/scan` | `{"scanning": bool, "networks": [{"ssid", "rssi", "level": 1-3, "secure": bool, "channel"}]}`, strongest first, one entry per SSID |
| `POST` | `/api/wifi/connect` | `{"ssid", "password"}` starts joining (`202`). `password` is `""` for open networks, up to 63 characters, or the key as 64 hex digits |
| `GET` | `/api/wifi/status` | `{"phase": "idle" \| "joining" \| "dhcp" \| "joined" \| "failed", "error": "wrong_password" \| "not_found" \| "no_ip" \| null, "ssid", "ip", "hostname"}`. `ssid` is the network being joined or joined (`null` before any), `ip` is `null` until joined, `hostname` is the bridge's `.local` name |

**With a session** (on either side, in practice the home network):

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/units/discover` | Start discovery in every integration, one after another in `/api/info` order (`202`); candidates arrive as each finds them. `409 {"error": "busy"}` while one runs |
| `GET` | `/api/units/discovered` | `{"running": bool, "candidates": [...], "failed": [...], "probe": {"integration", "address", "result": "running" \| "found" \| "not_found" \| "failed", "error"} \| null}`, below. `failed` means the look-up ended without learning whether a unit is there, and `error` says why: `tls_failed` (something answered, but no secure connection came about), `no_memory` or `not_ready` (the network was down). `running` is also `true` while a probe runs, and while an integration looks for an account's devices after a sign-in; a new discovery clears `probe`. `failed` lists the integrations whose last search failed, such as an account whose device list couldn't be read or a search the network refused, so the page doesn't call the account or the network empty. The bridge forgets the candidates 15 minutes after a discovery or probe ends or the list was last read, to free their memory; the page searches again when the list it shows is gone |
| `POST` | `/api/units/probe` | `{"integration", "address"}`: look for a unit at one address (up to 63 characters), for units discovery can't reach (another subnet, SkyFi, and Mitsubishi Electric's interfaces and the kumo adapters, which announce nothing; for one already added, the unit moves to the address). `202`; the result shows in `probe` and what answered joins `candidates`. Only for integrations with `"probe": true` in `/api/info` (`400 bad_request` otherwise). `409 {"error": "busy"}` while discovery or another probe runs |
| `POST` | `/api/units/{id}/credential` | `{"secret"}` → `200`, `403 {"error": "credential_rejected"}`, `409 {"error": "busy"}` when the bridge has no secure connection free for the check, `502 {"error": "tls_failed"}` when the unit answered but no secure connection came about, or `504 {"error": "unreachable"}` |
| `PUT` | `/api/units` | `{"ids": [...]}`: add these candidates. Units already added stay. `200 {"added": 2}` once any is added, or when all were added already; with `"error"` (one of the codes below) when some couldn't be, so the page says how many were added and why the rest weren't. `404 {"error": "not_found"}` when none of the IDs is a candidate ready to add (still `needs_credential`, `unsupported`, or gone after a new discovery). `409 {"error": "unit_limit"}` when the bridge holds as many units as its chip allows, or its memory has no room for another ([architecture.md](architecture.md#flash-and-memory)). `409 {"error": "connection_limit"}` when a candidate would be its account's first unit and the [connection limit](architecture.md#flash-and-memory) leaves no connection for it; the others in the list are still added. These statuses answer only when nothing was added. |
| `POST` | `/api/accounts/{integration}` | `{"user", "password"}`, plus `"region"` for a brand that lists `account.regions` in `/api/info` (Dyson: the ISO 3166 code of the country the account was registered in, one of that list, in both steps; `400 bad_request` without it, or with one where none is asked), and `"code"` in the second step of a brand whose sign-in takes an emailed code (`account.code` in `/api/info`, Dyson): the first call answers `202 {"step": "code", "from": "email"}` once the service sent the code, and nothing is stored yet; `from` is `sms` when it was texted and `app` when the person's authenticator app shows it, which a brand may answer for some accounts only, without `account.code`; the second, with the code, signs in, and `403 account_rejected` then means the code or the password was wrong; `410 {"error": "code_expired"}` when the bridge no longer holds the sign-in the code belongs to, so a new code is needed; `423 {"error": "account_locked"}` when the service refuses the account for now whatever the password, after too many failed tries; `409 {"error": "account_terms"}` when the login is right but the service first wants something done in its app: new terms accepted, or two-factor authentication set up; `429 {"error": "too_many_codes"}` when the service refuses more codes or sign-in tries for now, or the bridge holds tries back for it (Dyson: an hour after the service answered HTTP 429 to the code, 15 minutes after a 429 before it or two refused codes in a row; nothing is sent then). → `200` once signed in, with that integration already looking for the account's devices (`running` is `true`; the other integrations' candidates stay, and their search isn't repeated), `403 {"error": "account_rejected"}`, `504 {"error": "unreachable"}`, `503 {"error": "no_memory"}` when memory ran out during the request (the TLS handshake to a cloud needs about 33 KB; polls pause while a sign-in runs); `409 {"error": "connection_limit"}` when the connections kept already leave none for this account's devices ([connection limit](architecture.md#flash-and-memory)); nothing is sent then; `409 {"error": "other_account"}` when the bridge keeps another account of this brand (one per brand; the same user, compared without case, may sign in again, as after a password change), so that one must be signed out first; nothing is sent then either |
| `DELETE` | `/api/accounts/{integration}` | Sign out, and remove the integration's units that live on the account as `DELETE /api/units/{id}` would, so they leave HomeKit, Matter and MQTT, and forget what the account listed in discovery: `200 {"removed": 3}`. Units the integration reaches without the account stay (Mitsubishi Electric's added by address, and Mitsubishi Electric US/Canada's that have answered at their address) |
| `PUT` | `/api/accounts/{integration}` | `{"region"}`: from now on list the devices of that region, one of `account.regions`, or `""` to let the bridge find it. Only for a brand with `account.link`, once it is signed in. `200`, with the integration already looking for the devices; what it listed before is forgotten. Units on the bridge keep the region they were added from. `400 bad_request` for another region, `404 not_found` without an account |
| `POST`, `GET`, `DELETE` | `/api/accounts/{integration}/link` | [Signing in on a service's own page](#signing-in-on-a-services-page) |
| `PUT` | `/api/platform` | `{"platform": "homekit" \| "matter" \| "off"}`. What is already chosen: `200`, nothing changes. In setup mode, while no platform runs, the choice is only stored (`200`); a platform starts with `POST /api/platform/start`. Any other change, to `off` and back too, restarts the bridge into the new choice (`202`): every change after setup, where the bridge must then be paired again, and in setup mode a change once a platform runs. `400 {"error": "bad_request"}` for a platform this image doesn't have (Matter in 4 MB builds; `/api/info` lists the ones it has) |
| `POST` | `/api/platform/start` | Start the chosen platform, which the `pair` screen does when it opens. `200` once it runs, also when it ran already; `409 {"error": "no_platform"}` before one is chosen and while off; `500 {"error": "platform_failed"}` |
| `GET` | `/api/pairing` | Pairing code and QR, below. `409 {"error": "no_platform"}` before one is chosen and while off, `503 {"error": "not_ready"}` while it is still starting |
| `DELETE` | `/api/pairing` | Remove every pairing of the running platform: all Matter fabrics, or all HomeKit controllers ([settings-page.md](settings-page.md#pairing-code)). With a session. `200 {"removed": 2, "restart": false}`; `restart` true means the bridge restarts about a second later to finish, as HomeKit's SDK does, with a new HomeKit identity so no controller still takes it for paired. Matter opens pairing as soon as the last fabric goes. `409 {"error": "no_platform"}`, `503 {"error": "not_ready"}` as above |
| `DELETE` | `/api/pairing/{id}` | Remove one Matter pairing, an `id` from `pairings`, with a session. `200 {"removed": 1, "restart": false}`; `404 {"error": "not_found"}` for no such fabric; `409 {"error": "unsupported"}` with HomeKit, whose controllers are the people of the home and are managed in the Home app |
| `PUT` | `/api/setup/screen` | `{"screen"}`: remember the screen reached |
| `POST` | `/api/setup/finish` | Ends setup mode and starts the 5-minute hotspot shutdown. `409 {"error": "no_password"}` while the admin password was neither created nor declined. The bridge also ends setup by itself once a HomeKit controller or Matter fabric has paired, if the password was created or declined; until then, the hotspot turns off 30 minutes after the bridge joined the network |

A device that two integrations found is listed once ([architecture.md](architecture.md#one-device-two-integrations)). A candidate in `/api/units/discovered`:

```json
{
  "id": "daikin:001122aabbcc",
  "integration": "daikin",
  "brand": "Daikin",
  "kind": "climate",
  "name": "Living Room",
  "product": null,
  "protocol": "DSIOT",
  "ip": "192.0.2.60",
  "status": "ready",
  "credential": null,
  "credential_ok": false,
  "reason": null,
  "cloud": false,
  "added": false
}
```

- `product`: what the maker's app calls the device (`"Purifier Hot+Cool"`; Dyson only so far), else `null`.
- `protocol`: the adapter's protocol, `""` when it isn't known.
- `status`: `ready`, `needs_credential` or `unsupported`. A candidate whose credential was accepted is `ready`, with `credential_ok: true`.
- `credential`: `{"type": "digits", "length": 13}` or `{"type": "password", "length": 64}` for a unit that takes a credential, else `null`; the page draws the matching sheet. `{"type": "account"}` for a device found on the network whose brand's account brings what it needs (a Dyson before the Dyson account is signed in, or one the sign-in didn't bring, such as a device bought later): the page offers that sign-in in its row, and after it the account lists the device as `ready`. It stays after the credential is accepted, so the page can still tell a key from a password.
- `reason`: `cloud_only` for unsupported cloud-only adapters (where accounts of the same maker may reach them, the page names those brands), `needs_full` for a Daikin adapter other than DSIOT found by a [reduced bridge](architecture.md#full-and-reduced-bridges), `tls` for a device that answered but with which no secure connection came about, `not_on_account` for a kumo adapter found by address that isn't on the account signed in to, `offline` for a unit on an account that its cloud can't reach now and the bridge has to read before adding (Daikin SkyportHome, Xiaomi Home), else `null`. A device on a vendor account that this firmware can't control, such as a washer, is `unsupported` with `reason` `null`, or `unsupported_type` from Daikin Onecta, Daikin SkyportHome, Hitachi airCloud Go, MELCloud Home and Airzone; the page words both the same. Every device an account returns is listed.
- `cloud`: the unit is reached through a vendor cloud.
- `added`: the unit is already on this bridge.

### Signing in on a service's page

Xiaomi Home's account is signed in to on Xiaomi's own page, so the bridge never has the password (`account.link`). `POST /api/accounts/mihome/link` with `{"region": "TW"}` (or `""`) starts it, `GET` says how it goes, `DELETE` gives it up. Every answer but `DELETE`'s has the same form:

```json
{
  "state": "waiting",
  "url": "https://account.example/login",
  "left_s": 287,
  "qr": {"size": 45, "modules": "<base64>"}
}
```

- `state`: `none`, `opening` (the bridge is getting the page's address), `waiting` (`url`, `left_s` and `qr` are there; the person signs in), `done` or `failed`. `error` comes with `failed` and is one of the codes of `POST /api/accounts/{integration}`; `code_expired` means that nobody signed in while the page was good.
- `qr`: the address as a QR code, in the form of `GET /api/pairing`; left out when it is too long for one.
- The bridge goes on by itself, whether the page that started it is still open or not. After `done` the integration is already looking for the account's devices. `done` and `failed` stay until the next start. A `POST` after a `done` that nobody has read yet answers `done` rather than starting again: a page that was away while the person signed in learns of it that way.
- `POST` while it runs only changes the region and keeps the address, so a page somebody has open stays good. `409 {"error": "busy"}` while another brand's sign-in runs, `503 {"error": "no_memory"}`.
- `404 {"error": "not_found"}` for a brand that isn't signed in to this way.

`GET /api/pairing`:

```json
{
  "platform": "homekit",
  "code": "123-45-678",
  "setup_uri": "X-HM://0023ISYWY1234",
  "qr": {"size": 25, "modules": "<base64>"},
  "factory": false,
  "paired": false,
  "controllers": 0
}
```

- `modules` is the QR module matrix as base64, row by row, one bit per module, most significant bit first, rows padded to whole bytes. The page draws it as one SVG path.
- `factory`: the codes come from the factory data (and so are printed on the bridge).
- `controllers`: HomeKit controllers, or Matter ecosystems: fabrics, with the iPhone's own (Apple Keychain, vendor 0x1384) counted with Apple Home's (0x1349) while both are there ([homekit-matter.md](homekit-matter.md#matter)). `paired` is true as soon as there is any controller or fabric. `/api/status` and `/api/bridge` report the same count.
- `pairings`, Matter only: every fabric, `{"id": 4, "vendor_id": 4937, "label": "Home"}`, where `id` is the fabric index (the ID for `DELETE /api/pairing/{id}`), `vendor_id` the commissioner's vendor ID and `label` the label it gave the fabric, possibly empty. HomeKit lists none.
- For Matter, asking opens commissioning for 15 minutes when it isn't open, also on a bridge that already has fabrics, so the code shown can be used to add the bridge to another ecosystem, or again after it was removed from one ([homekit-matter.md](homekit-matter.md#matter)).

## Admin

| Method | Path | Purpose |
|---|---|---|
| `POST` | `/api/admin/password` | `{"password"}`, at least 8 characters. Only while no password is set (`409 {"error": "password_set"}` otherwise), also after it was declined, which it ends; logs in as well. During setup only from the home network (`403 {"error": "home_network_only"}` on the hotspot) |
| `DELETE` | `/api/admin/password` | `{"password"}`: remove the password, from Name & Network ([settings-page.md](settings-page.md#admin-password)). The bridge then goes without one, as after `decline`, and every session ends. Needs a session; `409 {"error": "no_password"}` while none is set; only from the home network (`403 {"error": "home_network_only"}`); `403 {"error": "wrong_password"}`, counted toward the sign-in limit (`429` while locked out) |
| `POST` | `/api/admin/decline` | Go without a password ([setup-flow.md](setup-flow.md#protect)). Only while no password is set (`409 {"error": "password_set"}`), and only from the home network, in every mode (`403 {"error": "home_network_only"}`) |
| `POST` | `/api/login` | `{"password"}`, and `"stay": true` to stay signed in → `{"stay": false}` and the session cookie `kb_session` (`HttpOnly`, `SameSite=Strict`, `Path=/`). `stay` in the answer says whether the device does: `false` also when that couldn't be stored, with an ordinary session. `403 {"error": "wrong_password"}`. After 5 wrong attempts, `429 {"error": "too_many_attempts", "retry_s": n}` |
| `POST` | `/api/logout` | Ends the session, or this device's staying signed in. `{"all": true}` ends everybody's and needs a session (`401 login_required`); `500 {"error": "storage"}` when that couldn't be stored, and the devices that stay signed in are back after a restart |

Sessions end after 7 days, or 30 minutes without a request. The bridge keeps at most 4 sessions; a fifth login ends the oldest.

**Staying signed in** (`"stay": true`) has neither limit and survives restarts, until the device signs out or all are signed out. Every new password ends it, and so do removing the password, the button, a restored backup and Erase All Settings. The bridge has no clock it can rely on after a start, so it sets no date; the cookie itself lasts 400 days, the longest browsers allow, and `GET /api/info` starts them over. At most 8 devices stay signed in; a ninth takes the place of the one that signed in first. They take none of the 4 sessions. The bridge stores only a hash of each cookie ([architecture.md](architecture.md#settings-kb_settings)). Like every cookie and the password itself, it crosses the home network unencrypted.

## Network

The bridge's name and IP address settings ([settings-page.md](settings-page.md#name--network)). With a session.

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/network` | Below |
| `PUT` | `/api/network` | `{"hostname"}`, `{"ipv4"}` or both. `hostname`: 1 to 32 characters of `A`–`Z`, `a`–`z`, `0`–`9` and `-`, not starting or ending with `-`, or `null` for the default. Capitals are kept (lowercased before 0.9.1), so compare names without regard to case; `400 {"error": "bad_hostname"}` otherwise. It applies at once. `ipv4`: `{"mode": "dhcp"}` or `{"mode": "static", "ip", "netmask", "gateway", "dns"}` (`dns` may be `""`, meaning the gateway); `400 {"error": "bad_address"}` for addresses that don't make a subnet, a gateway off the subnet, or the hotspot's subnet. The reply (`200`, the `GET` body with the new settings) goes out first; the address changes about a second later |

`GET /api/network`:

```json
{
  "hostname": "kazebridge32-7f3a",
  "default_hostname": "kazebridge32-7f3a",
  "ipv4": {"mode": "dhcp", "ip": "", "netmask": "", "gateway": "", "dns": ""},
  "current": {"ip": "192.0.2.42", "netmask": "255.255.255.0", "gateway": "192.0.2.1", "dns": "192.0.2.1"}
}
```

- `ipv4` is what is saved; its addresses are `""` in `dhcp` mode. `current` is what the bridge uses now, `null` while it has no address.
- A static address is kept for the Wi-Fi network it was saved on. Joining another network (`POST /api/wifi/connect`, Improv) returns to `dhcp`, and so does holding the button for 10 seconds.
- **Changing network after setup.** `POST /api/wifi/connect` answers `202`, turns the hotspot on and leaves the saved network for the new one, which is saved only once the bridge has an address there. When joining fails, the bridge goes back to the saved network, and `/api/wifi/status` reports `failed` with the reason there. The hotspot turns off 5 minutes after the bridge is back on a network.

### Time zone

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/timezone` | `{"auto": bool, "name": "Europe/Berlin", "rule": "<+01>-1<+02>,M3.5.0,M10.5.0/3", "offset_min": 60}`. `name` and `rule` are `""` when only an offset is known (set by an older version); `offset_min` is the current UTC offset in minutes east |
| `PUT` | `/api/timezone` | `{"auto": true}`, or `{"auto": false, "name", "rule"}`. `rule` is a POSIX `TZ` string of up to 63 characters (letters, digits, `<>+-,.:/`), `400 {"error": "bad_request"}` otherwise; the bridge applies it at once. With a session |

- The page computes `rule` from the browser's own time zone data (`Intl`): the standard and daylight offsets of the zone this year, and the two changes between them as `Mm.w.d/time`. Abbreviations are written as offsets (`<+01>`), never as names.
- The bridge stores `name`, `rule` and `auto` in the `ui` document next to `tz`, the offset in minutes, which it keeps current for older versions that read only `tz`.

## Status and units

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/status` | `{"bridge": {...}, "units": [unit summary]}`, below |
| `GET` | `/api/bridge` | Bridge information, below |
| `GET` | `/api/bridge/debug` | `text/plain`: the "Copy Information" block, English, without network name, BSSID, IP addresses, MAC and MQTT broker host |
| `GET` | `/api/units/{id}` | Unit detail, below |
| `PATCH` | `/api/units/{id}` | `{"name"}`: rename. A name longer than 63 bytes of UTF-8 is cut at a character boundary. The MQTT topic stays. `{"show": {"humidity": true, "air": false}}`: show or hide [parts](homekit-matter.md#shown-parts) beside the unit in the home app, each one of the unit's `show` keys with a boolean (`400 bad_request` otherwise); the accessory is rebuilt. `{"cool_only": true}`: mark an air conditioner as [cooling only](homekit-matter.md#cooling-only), or not, where the unit has `cool_only` (`409 unsupported` otherwise); Heat and Auto leave its `caps.modes` at once, and come back with the poll this asks for when turned off. Any of them may come together |
| `DELETE` | `/api/units/{id}` | Remove the unit from the bridge and from HomeKit or Matter |
| `POST` | `/api/units/{id}/poll` | Poll now (`202`); the result arrives as a `unit` event and a log line |
| `POST` | `/api/units/{id}/command` | `{"power", "mode", "mode_name", "setpoint", "fan", "swing_v", "swing_h", "target_humidity", "features": {"econo": true}}`, any subset → `202`. `mode` is for climate units, `mode_name` (one of `caps.mode_names`) for the other kinds. `400 {"error": "bad_request"}` for an empty or malformed body or an unknown value, `409 {"error": "offline"}` when the unit is not responding, `409 {"error": "unsupported"}` for a value the unit doesn't offer. The unit's task writes the change a moment later; the result arrives as a `unit` event, carrying the new state once the unit took it and the old state when it didn't |
| `GET` | `/api/units/{id}/debug` | `text/plain`: the "Copy Debug Info" block |
| `POST` | `/api/restart` | Restart the bridge (`202`) |

`bridge` in `/api/status`:

```json
{
  "version": "0.1.0",
  "uptime_s": 187980,
  "rssi": -58,
  "rssi_level": "good",
  "heap_free": 184320,
  "heap_min": 144384,
  "heap_total": 307200,
  "platform": "homekit",
  "controllers": 2,
  "mqtt": "connected",
  "hotspot": false
}
```

- `rssi_level`: `excellent` (≥ -50), `good` (≥ -60), `fair` (≥ -70), `weak`.
- `mqtt`: `off`, `connecting`, `connected` or `error`.

`units` is in the order in which the bridge found their documents, which a restart can change. Sort them, by name or by `id`, before showing them.

A unit summary (in `/api/status` and the `unit` event):

```json
{
  "id": "daikin:001122aabbcc",
  "name": "Living Room",
  "brand": "Daikin",
  "kind": "climate",
  "product": null,
  "protocol": "DSIOT",
  "cloud": false,
  "supported": true,
  "reason": null,
  "health": "online",
  "updated_s": 12,
  "errors_today": 0,
  "silent_s": null,
  "cool_air": false,
  "bath": false,
  "state": {
    "power": true,
    "mode": "cool",
    "setpoint": 26,
    "room": 27.5,
    "outdoor": 31,
    "humidity": null,
    "target_humidity": null,
    "fan": "auto",
    "swing_v": false,
    "swing_h": false,
    "activity": "cooling",
    "pm25": null,
    "tank_full": false,
    "mode_name": null,
    "power_w": null,
    "features": {"econo": false}
  }
}
```

- `kind`: `climate`, `dehumidifier`, `air_purifier`, `ventilator` (a heat exchanger, whose `room` and `outdoor` are its indoor and outdoor air) or `fan` (an electric fan, whose `swing_h`/`swing_v` are its oscillation). A kind added by later firmware shows as `unknown` with `supported: false`.
- `health`: `unknown` (not polled yet), `online`, `errors` (answering, with errors in the last hour) or `offline` (not responding).
- `updated_s`: seconds since the last answer, or `null` (never).
- `silent_s`: while offline, seconds since the last answer (or since start).
- `supported`: `false` for a unit whose integration or kind this firmware doesn't have ([compatibility](architecture.md#compatibility-across-versions)); its `state` is `null`.
- `reason`: why an unsupported unit isn't run, when the firmware knows: `needs_full` for a unit a [reduced bridge](architecture.md#full-and-reduced-bridges) doesn't run (a Daikin adapter other than DSIOT, or a unit of any other brand); else `null`.
- `product`: as in a candidate.
- `cool_air`: `true` for a climate unit whose `cool` mode only moves air (Dyson's Hot+Cool), so it has no target in that mode; else `false`.
- `bath`: `true` for a bathroom heater, a climate unit whose `dry` mode dries the room, whose `fan` mode ventilates and whose `cool` mode only moves air; the page names them so. Else `false`.
- `protocol`: as in a candidate, `""` when it isn't known.
- `last_error`, `last_error_s` (one unit only): the reason of the last failure counted in `errors_today`, and how long ago it was; `null` when there was none since start. They stay when the unit answers again, so that a unit with errors now and then shows what they were.
- `state`: `null` before the first answer. `mode` is a climate mode (`auto`, `cool`, `heat`, `dry`, `fan`); for other kinds it is `null` and `mode_name` carries the unit's own mode name. `fan` is `auto`, `quiet` or `1`…`10` (up to the unit's levels: five for most, ten for Dyson), or `null` for a unit without fan control. `activity` is `off`, `idle`, `heating`, `cooling`, `drying` or `fan`. `power_w` is the power draw for units that measure it, else `null`. Units that meter their own energy (`caps.energy`) add `energy_wh` (the total, which only grows), `energy_today_wh` and `energy_month_wh` (by the unit's own calendar), whole Wh, each `null` while unknown. `features` holds the unit's features only (`caps.features`): `econo`, `comfort`, `streamer`, `led`, `powerful`, `nanoe`, `buzzer`, `night` (night mode), `focus` (focused airflow) and `monitor` (continuous monitoring). Units that measure them add `pm10` (µg/m³), `voc` and `no2` (indexes, 0–10), and `hcho` (formaldehyde, mg/m³), each `null` while the sensor gives no value; units without them leave the keys out.

`GET /api/units/{id}` adds:

```json
{
  "ip": "192.0.2.60",
  "mac": "00:11:22:aa:bb:cc",
  "firmware": "3.12.3",
  "model": "",
  "integration": "daikin",
  "updated_at": 1765700000,
  "resp_ms": 182,
  "last_error": "HTTP 429, retried after 2 s",
  "last_error_s": 3600,
  "mqtt_topic": "kaze_7F3A/living_room",
  "caps": {
    "modes": ["auto", "cool", "heat", "dry", "fan"],
    "mode_names": [],
    "fan": ["auto", "quiet", "1", "2", "3", "4", "5"],
    "swing_v": true,
    "swing_h": false,
    "room": true,
    "outdoor": true,
    "humidity": false,
    "target": true,
    "setpoint_min": 18,
    "setpoint_max": 32,
    "setpoint_step": 0.5,
    "features": ["econo", "comfort"],
    "pm25": false,
    "pm10": false,
    "voc": false,
    "no2": false,
    "hcho": false,
    "power_meter": true,
    "energy": true
  },
  "mode_by": null,
  "mode_by_id": null,
  "show": {"outdoor": true},
  "cool_only": false
}
```

- `show`: the parts the running platform can show beside the unit, among those the unit has, and whether each is shown now: every part with HomeKit; with Matter only `outdoor`, `true` only once turned on ([homekit-matter.md](homekit-matter.md#matter)).
- `mode_by`: the name of the zone that sets the mode for the whole system, for a zone that can't (Airzone); `""` where the system doesn't say which zone it is; `null` when the unit's mode is its own. `mode_by_id` is that zone's unit, or `null` when it isn't on the bridge. The settings page then shows the mode without buttons. A command with a mode the system isn't in is accepted, and carried out without that mode and the target that came with it.
- `cool_only`: present only for an air conditioner of an integration that offers it (Daikin); `true` while it is marked as cooling only, and `caps.modes` then lacks `heat` and `auto`.

- `ip`, `mac`, `firmware`: `null` when not known; `model` is `""` then.
- `caps.target`: `false` for a climate unit without a target temperature, such as some heaters: `state.setpoint` is then `null`, and the limits mean nothing.
- `caps.room`, `caps.outdoor`, `caps.humidity`, `caps.pm25`, `caps.pm10`, `caps.voc`, `caps.no2`, `caps.hcho`: which readings the unit reports. `caps.power_meter`: it reports its power draw; `caps.energy`: its own energy use (not a meter shared with other units). Units with a target humidity add `target_humidity_min`, `target_humidity_max` and `target_humidity_step`.
- `show`: each [part](homekit-matter.md#shown-parts) the unit can show beside it in Apple Home (`outdoor`, `temp`, `humidity`, `air`, `night`, `focus`, `monitor`), and whether it is shown. Parts the unit lacks are left out; `{}` when it has none. With Matter only `outdoor` is offered, off until it is turned on.

`GET /api/bridge`:

```json
{
  "firmware": {"version": "0.1.0", "slot": "ota_0", "built": "2026-12-15 10:00:00", "idf": "v6.0.2",
               "matter": "release/v1.6.1", "homekit": "613f0a7", "image_size": 1500000, "slot_size": 3932160},
  "running": {"uptime_s": 187980, "started_at": 1765500000, "restart_reason": "power_on", "boot_count": 12, "clock_synced": true,
              "brownouts": 0, "brownout_at": null},
  "hardware": {"chip": "ESP32", "revision": "1.0", "cores": 2, "mhz": 240, "flash": 4194304, "psram": 0,
               "mac": "02:00:00:00:7f:3a", "bridge_id": "7F3A"},
  "memory": {"heap_free": 184320, "heap_min": 144384, "heap_total": 307200, "heap_largest": 110592, "psram_free": null},
  "network": {"ssid": "Home", "rssi": -58, "rssi_level": "good", "channel": 6, "bssid": "...", "hostname": "kazebridge32-7f3a.local",
              "ip": "192.0.2.42", "netmask": "255.255.255.0", "gateway": "192.0.2.1", "dns": "192.0.2.1", "hotspot": false},
  "services": {"platform": "homekit", "controllers": 2, "mqtt": {"state": "connected", "broker": "host:1883", "tls": false, "client_id": "kaze_7F3A"},
               "integrations": [{"id": "daikin", "brand": "Daikin", "units": 2, "account": null}]}
}
```

- `services.mqtt`: `broker` and `client_id` are `null`, and `tls` is `false`, while MQTT is off.
- `services.integrations[].account`: as in `/api/info`.

`restart_reason`: `power_on`, `reset_button`, `update`, `rollback`, `platform_switch`, `restore`, `restart`, `watchdog`, `crash`, `brownout`, `unknown`.

After a crash, `running` also has `crash`: `{"task": "httpd", "why": "LoadProhibited", "pc": 1107558400, "trace": "0x42012345 0x42023456", "uptime_s": 4560}`: the task that ran, the exception or the text of `abort()`, its address, the callers' addresses (Xtensa chips only), and how long the bridge had run. The same is in the log's first lines. It is kept in RTC memory through the restart, without writing flash, and only the start right after the crash shows it. The addresses belong to that version's ELF file.

`brownouts`: restarts for low voltage since the power was last connected (a power-on start sets it to 0); `brownout_at`: the start time of the last one, `null` when there was none or the clock wasn't known since it. From 0.7.0.

## Logs

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/logs` | The ring buffer as `{"lines": [{"seq", "t", "lv", "tag", "msg"}]}`, newest first. `t` is `"HH:MM:SS"` (wall clock once synced, uptime before). `lv` is `I`, `W` or `E`. The answer's own `seq` is the latest line's. `?after=<seq>` gives only the lines after that one, or all of them when the bridge's latest is older, as after a restart. New lines arrive over the WebSocket. The log is kept in RAM, so `seq` starts over at every restart |

## MQTT

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/mqtt` | `{"enabled", "host", "port", "tls", "user", "password": {"set": bool}, "topic", "topic_default", "telemetry_s", "ha_discovery", "state", "error"}`: `topic` is the device topic in use, `topic_default` the one an empty name gives |
| `PUT` | `/api/mqtt` | The same fields, any subset; `password` is a string to change it, `null` to clear it, absent to keep it. Saves and reconnects (`202`); state changes arrive over the WebSocket. Errors, all `400`: `bad_host` (empty while enabled, 64 bytes or more, or with a `/`), `bad_port` (not 1 to 65535), `bad_topic` (not 1 to 32 letters, digits, `-` or `_`; `null`, `""` or the default itself restores the default), `bad_request` (`telemetry_s` not 10 to 3600, `user` or `password` of 64 bytes or more, a wrong type); `409 {"error": "needs_full"}` for `tls: true` on a [reduced bridge](architecture.md#full-and-reduced-bridges); `409 {"error": "connection_limit"}` when MQTT on with TLS would go past the [connection limit](architecture.md#flash-and-memory) |

`state` is `off`, `connecting`, `connected` or `error`. `error` comes with the `error` state as a code, else it is `null`: `unreachable`, `refused` (the broker refused the connection), `auth` (wrong user name or password), `dns` (the host name didn't resolve), `tls` or `no_memory`.

## Firmware

| Method | Path | Purpose |
|---|---|---|
| `GET` | `/api/firmware` | `{"version", "slot", "previous": "0.0.9" \| null, "source": "kazebridge32.ctsite.cc/firmware", "channel": "stable", "channels": ["stable"], "chip": "ESP32", "build": "esp32", "signed_only": true, "ota": {"phase", "pct", "error", "version"}}`. `chip` is named as in `/api/info`; `build` is the build's part of a release file's name (`esp32`, `esp32-4mb`, `esp32s3`, `esp32c6`), for naming the file to upload. `signed_only` is the switch [Official Versions Only](firmware-update.md#official-versions-only) |
| `PUT` | `/api/firmware` | `{"signed_only": bool}`: whether only images signed by the project are installed (from the start `true`, `false` in a build with its own update server). Answers like `GET /api/firmware`. `400 {"error": "bad_request"}` without a boolean, `409 {"error": "busy"}` while an update runs, `500 {"error": "storage"}` when it can't be saved |
| `PUT` | `/api/firmware/channel` | `{"channel": "stable" \| "beta"}`, one of `channels`. Answers like `GET /api/firmware`, whose `source` follows the channel. `400 {"error": "bad_channel"}` for a channel the build doesn't offer, `409 {"error": "busy"}` while an update runs |
| `POST` | `/api/firmware/check` | `{"latest", "available": bool, "newer": bool, "back": bool, "notes": [...]}` for the chosen channel. `notes` are the latest release's, whether or not it is newer; `newer` says it is newer than the running version, `back` that it isn't but may be installed all the same, because the bridge runs a build the project didn't sign ([firmware-update.md](firmware-update.md#going-back-to-an-official-version)), and `available` that one of the two holds and there is a file for this build. `502 {"error": "check_failed"}` |
| `POST` | `/api/firmware/install` | Download and install the latest release (`202`). Optional `{"version"}`: the release the page showed the notes of; when the channel's latest is another one (the channel changed, or a release came out since the check), nothing starts and the answer is `409 {"error": "changed"}`. `409 {"error": "busy"}` while an install or upload runs, `502 {"error": "check_failed"}` when no release for this build can be found |
| `POST` | `/api/firmware/upload` | Raw `.bin` body (`Content-Type: application/octet-stream`), streamed into the OTA slot. `200` then the bridge restarts. Errors are `400`: `wrong_chip` (with `"image_chip"` and `"chip"`, both chip names such as `"ESP32-S3"`), `wrong_build` (with `"image_flash"` and `"flash"`, flash sizes such as `"4MB"`: an image for another build of the same chip), `unsigned` and `bad_signature` (only while `signed_only`), `damaged` (not whole), `install_failed` (the bridge couldn't check or select the image, for want of memory), `not_firmware`, and `upload_failed` when the upload broke off; `409` for `busy`, `503` for `no_memory` |
| `GET` | `/api/usage` | `{"share", "seen", "host": "kazebridge32.ctsite.cc", "last_sent": 1798272953 \| null, "report": {...}}`: the choice, as in `/api/info`; where reports go; when the last one was sent; and the report the bridge would send now ([usage-statistics.md](usage-statistics.md#the-report)), its `id` `null` while sharing is off, except while an earlier yes waits for a new answer (`again`). Home network only (`403 {"error": "home_network_only"}`). `404 {"error": "not_found"}` in an image without the feature, or before the check after a start is over |
| `PUT` | `/api/usage` | `{"share": bool}` answers the question, `{"seen": true}` only notes that it was shown. Answers like `GET`. `400` for anything else, `500 {"error": "storage"}` when it can't be saved |
| `POST` | `/api/backup` | `{"password"}`, which a bridge without a password doesn't need, → the settings backup as a JSON file download (`Content-Disposition: attachment; filename="kazebridge32-7f3a-2026-12-15.json"`, without the date while the clock is not synced), secrets included. `403 {"error": "wrong_password"}`; wrong passwords count toward the login limit, so `429 {"error": "too_many_attempts", "retry_s": n}` as for `/api/login` |
| `POST` | `/api/restore/check` | Backup file body → `{"bridge_id", "firmware", "created_at", "network", "units", "same_bridge": bool, "newer": bool}`. `400 {"error": "not_a_backup"}` |
| `POST` | `/api/restore` | Backup file body → `202`; the bridge replaces its settings and restarts |
| `POST` | `/api/factory-reset` | `{"bridge_id", "password"}`: erase every setting and restart, as right after installing ([settings-page.md](settings-page.md#erase-all-settings)). `bridge_id` must be this bridge's ID, capitals ignored (`400 {"error": "bad_confirm"}`); with an admin password, `password` must be it (`403 {"error": "wrong_password"}`, counted toward the sign-in limit; `429` while locked out). `202`, then the bridge erases the `nvs` partition, HomeKit pairings and Matter fabrics included, and restarts about 1.5 s later. The firmware and `fctry` (the pairing code) stay |

OTA progress (in `ota` and the `ota` event): `phase` is `idle`, `download`, `upload`, `verify`, `restart`, `confirm`, `done` or `rejected`; `pct` during transfer, `null` for a download whose size neither the server nor `release.json` gives; `error` with `rejected` (`unsigned`, `bad_signature`, `damaged`, `install_failed`, `wrong_chip` and `wrong_build` with the fields an upload's answer has, `download_failed`, `not_firmware`, and `not_newer` when a downloaded release isn't newer than the running firmware); `version` of the image being installed.

## WebSocket

`/api/ws` sends JSON text frames, one event each. The client sends nothing.

| `type` | Fields | When |
|---|---|---|
| `hello` | `seq` (latest log line), `update` as in `/api/info` | On connect. A page that was away hears here what was found meanwhile. Without `update` for a hotspot client that isn't signed in |
| `log` | `seq`, `t`, `lv`, `tag`, `msg` | Every new log line |
| `unit` | `unit` (unit summary) | A unit's state or health changed |
| `units` | | Units were added, removed or renamed: re-read `/api/status` |
| `discovery` | `running` | Candidates changed: re-read `/api/units/discovered` |
| `account` | `integration`, `state` | An account's state changed |
| `wifi` | `phase`, `error`, `ssid` (the network being joined), `ip` | Joining progress |
| `mqtt` | `state`, `error` | MQTT state changed (values as in `/api/mqtt`) |
| `ota` | `phase`, `pct`, `error`, `version`, `update` | Firmware install progress, and the version that can be installed as in `/api/info`. Sent when either changes |
| `bridge` | `heap_free`, `heap_min`, `rssi`, `uptime_s` | Every 10 seconds |

## Settings backup file

```json
{
  "kazebridge32_backup": 1,
  "bridge_id": "7F3A",
  "firmware": "0.1.0",
  "created_at": 1765700000,
  "docs": {
    "net": {"ssid": "Home", "pass": "..."},
    "u00": {"id": "daikin:001122aabbcc", "...": "..."}
  }
}
```

`docs` holds every settings document as stored, keyed by its NVS key, unknown keys included ([architecture.md](architecture.md#compatibility-across-versions)). Account access tokens are stored under keys starting with `t_` and are left out.
