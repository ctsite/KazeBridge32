# AIRMON cloud protocol

Mitsubishi Heavy Industries' Taiwanese distributor, Up Young (上洋), sells the **AIRMON** smart remote controller for the company's home air conditioners, together with the **AIRMON iLIVING** app. The controller is a small box that plugs into the indoor unit's CNS connector and joins the home Wi-Fi. No local protocol is known: the box talks only to the cloud, so under the local-first rule the bridge reaches these units through the cloud, and none counts for the OTA self-test.

This page is the spec of the `airmon` integration (`components/kb_int_airmon`). It was read from the app. On 2026-12-20 a bridge signed in to a test account with no devices: sign-in, the token's claims, the profile and the empty device list were checked. The same day a tester ran the 0.5.0 beta with real units (device list, status, MQTT and commands) and reported them working. Reports from more units still help (see [What testers should report](#what-testers-should-report)).

## Hardware

| | |
|---|---|
| Model | MHICAD-WF100 (wall and ceiling home units; commercial DXK/FDK wall units) |
| Connection to the AC | CNS connector on the indoor unit's control board, which also powers it (DC 12 V, 250 mA at most) |
| Network | Wi-Fi 2.4 GHz only; Bluetooth 4.2 for pairing with the phone |
| Supported series | ZSXT/ZSXT2, ZST/ZST2, ZRT/ZRT2, ZTLT/ZTLT2, ZTNT, YVST, YXST (wall); ZST (ceiling concealed) |

The vendor's FAQ says both the phone and the controller need internet access to control the AC. The sample MAC address in the manual starts with `CC:A6:14`, a prefix registered to AIFA Technology in Kaohsiung, which suggests AIFA builds the box. That is not confirmed.

A second model, MHIXAD-DM100, serves ducted and commercial units and also has wired LAN. The app treats it as another model type (`XY_SLAVE`); the bridge lists such units like any other, but they have not been looked at.

## Source

The app (iOS 1.10.6, build 206) is written in Flutter. Its Dart code (package `mitsubishi_app`) is not obfuscated, and the iOS store build encrypts only the native wrapper, so the Dart snapshot can be read with a Dart AOT decompiler. Names below are the app's own.

## In the bridge

| | |
|---|---|
| Integration id | `airmon` |
| Brand shown | AIRMON |
| Protocol shown | AIRMON |
| Account | email and password (at most 64 bytes); Google and Apple sign-in are not supported |
| Bridges | full only: sign-in and REST need TLS. A reduced bridge skips it and keeps its units |
| Unit ID | `airmon:<mac>`: the MAC's 12 hex digits in lowercase, separators removed. It never changes |
| Unit settings | `mac`, exactly as the cloud writes it (used in topics and paths); `id`, the device id (commands carry it) |
| Kind | `climate`, always reached through the cloud |
| Kconfig | `KB_INT_AIRMON` (depends on `!KB_REDUCED_ONLY`), `KB_INT_AIRMON_SESSION_STACK` (8192), `KB_INT_AIRMON_MQTT_STACK` (6144), `KB_INT_AIRMON_MAX_DEVICES` (16) |

## Hosts

| Purpose | Address |
|---|---|
| REST API | `https://api.wificontrolbox.com`; its chain ends at Amazon Root CA 1, which is in ESP-IDF's certificate bundle |
| MQTT broker | `appbroker.wificontrolbox.com`, TCP port 1883, **without TLS** (the port answers) |

The app also uses Firebase (project `upyoung-bb219`) for push notifications and for Google and Apple sign-in. The bridge uses neither.

Each REST request takes one of the bridge's TLS slots and gives it back when done. The MQTT link is plain TCP, so a signed-in account keeps no slot (`keeps_tls` is false) and the connection limit never refuses it. The link sends the access token in clear text; that is the vendor's design, and the app does the same.

## Sign-in

`POST /v1/users/auth`, JSON body:

```json
{"email": "<email>", "password": "<password>", "grant_type": "password", "client_id": "cngP1ABZCe96KmyE"}
```

The `client_id` is a constant in the app. The reply carries `access_token` and `refresh_token` at the top level, with `token_type` and `expires_in` (86400: the access token lasts a day; checked 2026-12-20). Signing in from the settings makes only this request; an HTTP 4xx other than 408 and 429 is a rejected login.

The access token is a JWT. The bridge reads two of its claims and never checks its signature:

- `exp` (and `iat`): when to renew. The token is renewed ten minutes before `exp`, or a fifth of its lifetime before when that is shorter. No lifetime is assumed: a token without `exp` is used until the service refuses it.
- `acl.all`: the MQTT topics the account may use, one `devices/<mac>/#` per unit (MAC in hex). The bridge accepts a list of entries or one text, and compares MACs without regard to case or separators.

Renewing posts to the same path:

```json
{"grant_type": "refresh_token", "refresh_token": "<refresh token>", "client_id": "cngP1ABZCe96KmyE"}
```

Checked 2026-12-20: the renewal answers like a sign-in, with a new pair of tokens. The token's other claims are `iss`, `user` (the email) and `id` (the profile's `id`, as text); the bridge doesn't use them.

The bridge renews with the refresh token first, and signs in with the password only when the service refuses the refresh token. A refused password is never sent again until the next sign-in from the settings, so a changed password doesn't lock the account; the account shows an error until then.

The refresh token is kept in the account's token document (`t_airmon`, left out of backups), together with the email it belongs to, and saved again only when the service hands out a different one. A start with another email ignores it. Access tokens are never stored.

Every other request carries `Authorization: Bearer <access token>`. On HTTP 401 the bridge renews the token and tries once more. (The app also adds a random six-digit `uid` to each request for its own logs; the bridge doesn't.)

After the token, the session reads the profile, `GET /v1/users`, whose top level has `id` and `email` (and `username`, `phone` and more). The `id` goes into every command; the `email` is the broker's user name, with the sign-in email standing in until the profile is read. A profile that can't be read doesn't stop the session: reads go on, commands wait, and the profile is tried again every five minutes.

## The session

The account's session task exists only while units are open or discovery wants the device list, as for Exosite: an account without units holds no task, no stack and no connection. It waits for the clock (token expiry and certificates need it), signs in, then serves reads, and connects to the broker once a unit is open. With no units and no list wanted for a minute, it ends. If the first sign-in fails, the session tries again after 30 s, doubling up to 10 minutes. Later, a failed REST read fails only the poll that asked for it.

Every unit's poll may need a token, so token renewals and password sign-ins pause after each failure: 30 s, doubling up to 10 minutes, until one succeeds. One unit failing doesn't make the bridge sign in once a minute per unit. Likewise a token under five minutes old isn't dropped when a request or the broker refuses it, so a refusal that a new token wouldn't cure doesn't renew it at every poll.

The broker is separate from that: when it can't be reached, REST reads go on and only commands fail ("AIRMON broker not connected"); the broker is retried after 30 s, doubling up to 10 minutes. A connection that drops after a minute or more is made again at once.

## REST

| Request | Use |
|---|---|
| `GET /v1/devices` | The account's units, in `devices[]` (a bare list is accepted too). An account without devices gets HTTP 504 at once with no body (checked 2026-12-20); the bridge reads that as an empty list, while a 504 with a body is still an error |
| `GET /v1/devices/mac/<mac>` | One unit's full state (the app's `ACStatus`) |

Each unit in `devices[]` has `id`, `mac`, `name`, `firmware`, `model`, `acErrorCode`, `status`, `homeLeave`, `features`, `roomTemperature`, `isOnline`, `filterExpired`, `group`, `confirmed`, `confirmation`, `iuVer`, `hwVer` and `family`. Entries without a `mac` are skipped.

The full state has `id`, `mac`, `name`, `firmware`, `status` (below), `roomTemperature`, `isOnline`, `acErrorCode`, `model`, `iuVer`, `hwVer`, `group`, `family`, `homeLeave` and `silentMode`. A reply without a `status` object is unreadable.

Discovery lists every device of the account as ready to add, of the climate kind and marked as reached through the cloud, with model and firmware when the list has them.

## MQTT

The bridge connects as the app does:

- `mqtt://appbroker.wificontrolbox.com:1883`, MQTT 3.1.1, clean session, keep-alive 60 s.
- Client id `User_<milliseconds since 1970>` (uptime milliseconds if the clock isn't set).
- User name: the profile's email. Password: the current access token.
- No automatic reconnect: the session reconnects itself, with a fresh token when the old one nears expiry (at most once a minute) or when the broker refused the login (CONNACK 4 or 5 also drops a token over five minutes old).
- The outgoing buffer is sized from the token, since CONNECT carries it whole.

| Topic | Direction | QoS | Payload |
|---|---|---|---|
| `devices/<mac>/status/json` | subscribe, for each open unit | 0 | The unit's state, either `{"status": {...}, ...}` or the `status` object on its own |
| `devices/<mac>/control/json` | publish | 0 | A command (below) |

The app's QoS could not be read from the code; the bridge uses 0 for both until a tester shows otherwise.

A message with a `status` object is the first form; `roomTemperature` and `isOnline` beside it are read too. Otherwise a message with `energySaving`, `operation` or `operationMode` at the top is the status on its own (the app checks only `energySaving`); the device's own keys (`id`, `mac`, `name`, `roomTemperature`, `isOnline` and the like) are taken out of it. Anything else is ignored.

Before subscribing, the bridge checks that the token's `acl.all` lists the unit. If it doesn't, it renews the token once and connects again, as the app does after adding a unit; if the new token still doesn't list it, the bridge subscribes anyway and logs a warning. A token without `acl.all` is taken as covering every unit.

## Status

`status` holds:

| Key | Values | In the bridge |
|---|---|---|
| `operation` | `OPERATION`, `STOP` | power |
| `operationMode` | `AUTO`, `COOLING`, `HEATING`, `DRY`, `FAN` | auto, cool, heat, dry, fan |
| `setPoint` | number, 18–30 °C, half-degree steps | the target of every mode but fan |
| `fanSpeed` | `AUTO`, `LOW`, `MID`, `HI`, `POWERFUL` | auto, levels 1–4; offered only when the key is there |
| `louverSwinging` | `ON`, `OFF` (up/down swing) | vertical swing, when the key is there |
| `louverPosition` | `P1`–`P4` (up/down position) | kept, not shown |
| `leftRightSwing` | `ON`, `OFF` | horizontal swing, when the key is there |
| `louverLeftRightFixedPosition` | `P1`–`P5`, `WIDE`, `SPOT` | kept, not shown |
| `mode3DAuto` | `ON`, `OFF` | kept, logged |
| `energySaving` | `NORMAL`, `ENERGY SAVING` | kept, logged |
| `powerfulMode` | `NORMAL`, `POWERFUL MODE` | kept, logged |
| `errorReset` | not read yet | kept |

`roomTemperature` sits beside `status`, not in it; values outside −40 to 70 °C are ignored. Outdoor silent mode (`silentMode`) is a separate setting made through REST, which the bridge doesn't touch. `setPoint` is read as a number or as numeric text.

Every status key the bridge has seen is kept, unknown ones included: a pushed status is merged into the last one, key by key, so a key seen once stays. `action` is never kept.

Energy saving, powerful mode and 3D auto are not exposed in this version; their raw values are logged so testers can report them.

## Polls

A unit is polled every 60 s (500 ms between requests). A poll answers from the last status when it came after the last command, is under two minutes old, and the last REST read is under ten minutes old (the room temperature may come only that way). Otherwise it asks for `GET /v1/devices/mac/<mac>` and waits up to 20 s for it or a push. If that fails, a status under five minutes old still stands. `isOnline: false` makes the poll fail with "The unit is offline in the AIRMON cloud"; a push for a unit marked offline that doesn't say whether it is online asks REST again. Model and firmware from the cloud go to the unit's detail page.

A pushed status for an open unit asks kb_core to poll it at once, so changes made in the app or by remote show up quickly.

## Commands

Nothing is sent to a unit until a status has been read for it, and until its device id and the profile id are known. Each command copies the **last raw status** the bridge holds, every key kept, applies the change, and adds an `action` object describing it, published to `devices/<mac>/control/json`:

```json
{
  "operation": "OPERATION",
  "operationMode": "COOLING",
  "setPoint": 26.0,
  "fanSpeed": "AUTO",
  "powerfulMode": "NORMAL",
  "energySaving": "NORMAL",
  "mode3DAuto": "OFF",
  "...": "the other status keys, unchanged",
  "action": {"key": "operationMode", "status": "COOLING", "userId": 123, "deviceId": 456}
}
```

- `action.key` names the changed status key and `action.status` its new value.
- `userId` is the profile's `id`, and `deviceId` the unit's `id` from `/v1/devices`.
- The server's history ("Set by …") seems to come from `action`.

The app changes one key per message. A change of several keys therefore becomes one message per key, 300 ms apart, in the order `operation`, `operationMode`, `setPoint`, `fanSpeed`, `louverSwinging`, `leftRightSwing`; each carries the keys changed before it too. Keys the unit's status doesn't have (`fanSpeed`, the swings) are never sent.

- Picking a mode also sets `powerfulMode` and `energySaving` to `NORMAL` and `mode3DAuto` to `OFF`, as the app does.
- The setpoint is rounded to half a degree and kept between 18 and 30 °C. It is sent in the form the status has it (number, or text with one decimal). One value serves every mode, so a target for another mode than the unit's is left alone, except in auto; in fan mode it is never sent.
- Fan levels: quiet and 1 → `LOW`, 2 → `MID`, 3 → `HI`, 4 and 5 → `POWERFUL`.

After sending, the bridge merges the last message into its status, so the next command builds on it, and waits up to 5 s for the unit's own report.

### Not to send

These requests change the account, family or unit, so the bridge never sends them, and has no code for them:

- `DELETE`-style calls on `/v1/devices` (`/devices/delete`, `transfer`, `transfer-and-remove`)
- `/v1/users/delete`
- `/v1/families` writes and `/v1/shared-units` writes
- Schedules (`/v1/schedules`)
- Firmware (`/v1/devices/firmware`)
- LED and voltage settings
- `silentMode` and `errorReset`

## Logs

Under the `cloud` tag, in English: the HTTP status of every request (with its path), the broker's CONNACK refusal code, the token's lifetime, each unit's status key names the first time a status arrives, the raw `energySaving`, `powerfulMode` and `mode3DAuto` values whenever they change, and the unused stack of the session and MQTT tasks, once each. A sent command is logged under `poll` with the keys it changed, and whether the unit reported back. Tokens, passwords and email addresses are never logged.

## What testers should report

- Whether sign-in and the device list work, and the HTTP statuses logged on the way.
- The "status keys" line of each unit, and the `energySaving`/`powerfulMode`/`mode3DAuto` lines.
- Whether the broker accepts the login (a CONNACK refusal code would say why not), and whether changes made in the app reach the bridge within seconds.
- Whether each command works, and whether the unit reports back ("no status reported yet" means it didn't within 5 s).
- How long the token lasts ("access token valid for … s").

## Open

- Whether the box accepts a partial `status`; the bridge always sends the whole object, as the app does.
- The QoS the app uses.
- What `errorReset` does.
- How often the box publishes its state, and whether a fresh subscriber gets the current state (retained message) or has to read it through REST.
- How long refresh tokens last. Access tokens last a day (`expires_in` 86400 and the JWT's `exp`).
