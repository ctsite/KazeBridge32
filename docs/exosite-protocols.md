# Exosite cloud protocol

Some appliance makers run their app on Exosite's home appliance platform: each app is an Exosite "solution" with its own host, and the appliances connect to it through a Wi-Fi module that carries TaiSEIA's service numbers into the cloud. The first such app the bridge supports is **HOTAI Smart Home** (和泰智慧家), for Hotai's dehumidifiers. No local protocol is known, so under the local-first rule `kb_int_exosite` reaches them through the cloud, and every unit is marked as reached through the cloud (none counts for the OTA self-test). If a local path turns up, it takes precedence ([roadmap.md](roadmap.md)).

People sign in under the **Exosite** brand with the account of the app they use (user's decision, 2026-12-19). The bridge finds out which app's solution the account belongs to by trying them in turn.

The behaviour below was read from the HOTAI Smart Home app (version 4.0.0) and checked against the real cloud with an account a device was shared with: reading on an ESP32-S3, and commands, which the user reported working (2026-12-19).

The code is split as in the other integrations: `src/exosite_proto.c` holds everything that can be pure C (the sign-in body and reply, requests, replies, events, the mapping) and is host-tested in `test/host/test_exosite.c`; `src/exosite_session.c` holds the transport and the kb_core glue.

## Apps

| App (`app` in the account document) | Solution host | Devices |
|---|---|---|
| HOTAI Smart Home (`hotai`) | `karos.apps.exosite.io` | Hotai's dehumidifiers: the solution's model covers HT016A, HT046A, HT046A1, HT046SCT and HT070SCT |

The app is published by Karo's Industrial, and the solution's model is named after it. Its certificate chains to Amazon Root CA 1, which is in ESP-IDF's common certificate bundle; the firmware verifies every connection against the bundle. Adding an app is one row in `EX_APPS`; its `app` name is stored in the account document and never changes.

## Sign-in

`POST https://<host>/api:1/session` with `Content-Type: application/json; charset=utf-8`:

```json
{"email": "<email>", "password": "<password>"}
```

- `200` with `{"id", "token", "encoded_user_id"}`. The token is a JWT valid for 30 days (`exp` minus `iat` is 2,592,000 s).
- `400` with the text `Auth fail.` for a wrong password and for an unknown email alike.

Sign-in tries every known app in order and keeps the first that answers `200`; when every app answers 4xx the login is rejected (except 408 and 429, which say nothing about the password and are tried again). The bridge stores the token with the user and app in the account's token document, so restarts reuse it, and signs in again a day before it expires, or when the cloud refuses it. A rejected password stops the retries until someone signs in from the settings, as for the other account brands.

The app also has Google, Apple and Facebook sign-in (`/api:1/social/handle/...`) and `POST /api:1/refreshSession`. The bridge uses neither: only email and password accounts work.

## WebSocket

`wss://<host>/api:1/phone`. Every message is a JSON text frame. Requests carry an `id`, and the reply carries the same `id`:

```json
{"id": 1, "request": "login", "data": {"token": "<token>"}}
{"status": "ok", "response": "login", "id": 1}
```

A refused request has a `status` other than `ok` and a `code`; code `100` is an invalid token. The server sends a WebSocket ping every 30 seconds, which ESP-IDF's transport answers. The upgrade works with the `Host: <host>:443` that ESP-IDF sends.

| Request | Data | Reply `data` |
|---|---|---|
| `login` | `{"token"}` | none |
| `lst_device` | none | `[{"device", "owner", "role", "properties": {"displayName"}}]`; `role` is `owner` or `guest` |
| `get` with `"device"` | none | `{"device", "status", "fields", "profile", "connected", "device_state", "users", "calendar"}` |
| `set` with `"device"` | the fields to change, e.g. `{"H00": 1}` | none |

The bridge sends only these four. The app also has requests to share, rename, schedule, update and delete devices (`add_user`, `rem_user`, `set_properties`, `calendar`, `ota`, `del_device` and others); the bridge never sends them.

A `get` also subscribes the connection to the device: the cloud then pushes every change as an event, starting with one that repeats the whole status:

```json
{"event": "device_change", "data": {"device": "<id>", "changes": {"status": {"H00": 1, "H0E": 2}}}}
```

`changes` can also carry `connected`, `properties`, `profile` and `users`. Other events: `add_device`, `del_device`, `user_removed` (the bridge reads the device list again) and `token_expired` (it signs in again).

## Devices

`profile.esh` names the appliance: `model` (`HT016A`), `brand` (`HOTAI`) and `device_id`, TaiSEIA's appliance class as a hexadecimal string (`4` is a dehumidifier). `profile.module` has the Wi-Fi module's `firmware_version` and `mac_address`. `fields` lists the status fields the device has; `connected` is `1` while the device is online.

The status fields are TaiSEIA's service numbers of the class, as `H` and two hexadecimal digits. `-32767` means no reading. For Hotai's dehumidifiers, as the solution's model declares them and the cloud reports them:

| Field | Meaning | kb_core |
|---|---|---|
| `H00` | Power, 0 or 1 | `power` |
| `H02` | Off timer in hours, 0 when off | not used |
| `H03` | Target humidity, 30–80 % in steps of 1 | `target_humidity` |
| `H06` | Room temperature, °C, a signed byte (values over 127 are negative) | `room_temp` |
| `H07` | Humidity, % | `humidity` |
| `H0E` | Fan: 0 automatic, 1 low, 2 medium, 3 high | `fan`: auto and levels 1–3 |
| `H12` | Fault bits (below) | logged |

These units have no operating mode and no tank field. TaiSEIA's dehumidifier class also has `H01` (mode) and `H0A` (tank full); the bridge reads `H0A` when a device declares it and doesn't use `H01` yet. A `set` carries every changed field at once, as the app sends them.

`H12` bits, as the solution's model names them: 1 room too hot, 2 room too cold, 4 anti-freeze fault, 8 intake temperature sensor, 16 outlet temperature sensor, 32 fan failure, 64 humidity sensor, 128 outlet overheat protection, 256 high-pressure switch, 512 low-pressure switch, 1024 drain pump or water level switch. The bridge logs them when they change.

Every device on the account is listed in discovery. Dehumidifiers that declare power and target humidity can be added; other classes (air conditioners are class 1) are listed as unsupported until their fields are known. Unit IDs are `exosite:` and the device id in lowercase (24 hexadecimal digits, the module's MAC first); the unit's integration object keeps the device id as the cloud spells it (`{"device": "<id>"}`).

## Session behaviour

- **Idle costs nothing.** Nothing is allocated until an account is signed in. An account without units keeps no connection (user's decision, 2026-12-19): the sign-in checks the login over HTTPS, and the session task runs and connects only when discovery wants the device list or a unit opens (which kb_core does once the network is up), not at boot. The WebSocket stays open while at least one Exosite unit exists or discovery wants the list, and closes a minute after neither does; the task then ends, and the next unit or search starts a new one. A unit's poll that comes while the session is still connecting, as the first one after a start does, waits up to 20 s for it rather than count as a failed poll; once an attempt has failed, polls fail at once until it connects.
- **One task owns the socket.** The session task signs in, connects, reads and writes; unit tasks and discovery leave requests in the device table and wait for the reply, so the TLS context is never used from two tasks. It looks at the table every 200 ms.
- **TLS slot.** The session holds one `kb_core_tls_acquire` slot per connection attempt: the HTTPS sign-in, when needed, then the WebSocket until it closes. Sign-in from the settings takes a slot of its own.
- **Discovery** asks the session for the list (connecting if needed), which reads it and then `get`s every device for its model and class. A list read in the last 30 seconds is reused.
- **Polling.** Every 60 s. The cloud pushes every change, so a status under 2 minutes old answers the poll directly. Otherwise the unit asks for a `get` and waits up to 10 s; a lost reply is forgiven while the last status is under 3 minutes old. Two `get`s in a row without a reply close the connection. A device the cloud reports offline fails its poll, so it shows as not responding.
- **Pushed state** reaches kb_core within a second: an event wakes the unit's task (`kb_unit_request_poll()`), whose poll answers from the status just received.
- **Commands** wait up to 10 s for the cloud's reply. A second reply with the same id, which a client of another Exosite solution reports (the device's acknowledgement), is ignored.
- **Reconnects.** Failures back off 30 s, doubling to 10 minutes, and start over when the bridge itself comes back to its network. A connection that lasted a minute or more and then dropped reconnects at once. TCP keepalive (60 s idle, three probes 10 s apart) finds a connection that died silently.

## Memory

The session task's stack is 8 KB (`CONFIG_KB_INT_EXOSITE_SESSION_STACK`); on an ESP32-S3 about 4 KB of it was left after the first connection. The receive buffer is 8 KB, allocated while the WebSocket is open; replies seen so far are under 1.1 KB. Unit tasks need 4 KB, because poll and apply only leave requests. Like the other account brands it runs on full bridges only.

## Fixtures

`test/fixtures/exosite/` holds replies of the real cloud with the device id, MAC, emails, IP address, SSID and certificate fingerprint replaced, and a made-up token.

## Unverified against the real cloud

- The shape of a refused request (`status` and `code` as the app reads them).
- Whether a `set` of the target humidity is taken while the unit is off (the app greys it out then).
- How the cloud reports a device that goes offline (`connected` in `device_change` is the app's reading).
- Whether the token survives the full 30 days, and what `token_expired` carries.
- A local interface: the app has code that browses for `_exosh1._tcp` services on the network, but nothing calls it.
