# Dyson protocol

Dyson's connected purifier fans, Hot+Cool heaters and humidifiers each run a small MQTT broker of their own on the home network. The bridge talks to that broker directly, so these units are reached locally. Their password isn't printed on newer models, though: it comes from the Dyson account, which the bridge reads once at sign-in and never again until the person signs in anew.

This page is the spec of the `dyson` integration (`components/kb_int_dyson`). It follows the behaviour of [homebridge-dyson-pure-cool](https://github.com/lukasroegner/homebridge-dyson-pure-cool), [libdyson-neon](https://github.com/libdyson-wg/libdyson-neon), [ha-dyson](https://github.com/libdyson-wg/ha-dyson) and [opendyson](https://github.com/libdyson-wg/opendyson), where those agree; where they differ, the choice is noted. It runs on a purifier fan and a Hot+Cool heater.

## In the bridge

| | |
|---|---|
| Integration id | `dyson` |
| Brand and protocol shown | Dyson |
| Account | email, password and a code Dyson emails (`code` in `/api/info`'s account declaration). Mainland China's phone-number accounts are not supported |
| Bridges | full only. A reduced bridge skips it and keeps its units |
| Unit ID | `dyson:<serial>`, the serial exactly as Dyson writes it (for example `XXX-XX-XXXXXXXX`). It never changes |
| Unit settings | `root`, the MQTT topic root (product type with its variant letter, such as `438M`); `ip`, the last address it answered at |
| Kind | Hot+Cool heaters: `climate`. Every other model: `air_purifier` |
| Product name | "Purifier" and what the machine does to the air, as Dyson's app names it (user's decision, 2026-12-23): **Purifier Cool**, **Purifier Hot+Cool** for heaters, **Purifier Humidify+Cool** for humidifiers, and **Hot+Cool** for the HF1, which has no filter. The settings page shows it; the home apps show the unit's own name |
| Model and firmware | From the account's device list (`m`, `f`); the type's usual model where the list has none. Units don't report their firmware over MQTT, so an update of the unit shows after the next sign-in |
| Units per bridge | 4 at most, each holding one TCP connection ([Sockets](#sockets)) |
| Kconfig | `KB_INT_DYSON` (depends on `!KB_REDUCED_ONLY`) |

## Account

Every request goes to `https://appapi.cp.dyson.com` with `User-Agent: android client`. The server sends GTS Root R4 cross-signed by GlobalSign Root CA. ESP-IDF 6's bundle no longer has GlobalSign Root CA, so the firmware turns on cross-signed verification, which ends the chain at GTS Root R4, still in the bundle (see [firmware-update.md](firmware-update.md)). Each request takes one of the bridge's TLS slots and gives it back when done; nothing stays connected to Dyson's service, so the account keeps no slot (`keeps_tls` false).

Sign-in takes two calls of `POST /api/accounts/dyson` from the page, each with the country or region the account was registered in (`region`, below):

1. **Email and password.** The bridge makes three requests:
   - `GET /v1/provisioningservice/application/Android/version`, which answers the app's version as a JSON string. The references say it opens the service to the caller's address; anything but 200 fails the sign-in.
   - `POST /v3/userregistration/email/userstatus?country=<region>` with `{"email"}`. Only `"accountStatus": "ACTIVE"` goes on; otherwise the account is rejected.
   - `POST /v3/userregistration/email/auth?country=<region>&culture=en-US` with `{"email"}`. Dyson emails a code and answers `{"challengeId"}`, which the bridge keeps in RAM for 20 minutes (a code sent after that, or after a restart, gets `410 code_expired`, so the page asks for a new code instead of blaming the password). The page gets `202 {"step": "code"}`; HTTP 429 becomes `429 too_many_codes`, and the bridge never asks for another code by itself.
2. **The code.** `POST /v3/userregistration/email/verify?country=<region>` with `{"email", "password", "challengeId", "otpCode"}` answers `{"token"}`; HTTP 400 or 401 means a wrong code or password (`account_rejected`), and the service's answer goes to the log. The password is checked only here, and the answer is the same empty HTTP 401 for a wrong code, a wrong password and an account the service has locked after several wrong passwords. The code must come from a request for the same user and region. Then `GET /v3/manifest` with `Authorization: Bearer <token>` lists the account's devices (at most 48 KB). The token is dropped right after.

**Too many tries.** The service answers too many code requests with HTTP 429 for some minutes (they had cleared within 16 minutes on 2026-12-21). The Cloudflare in front of it answers too many code checks (`verify`) with HTTP 429 and `error code: 1015` for an hour or more; reports from other projects speak of up to a day, and of retries lengthening it. The service also locks an account after a few wrong passwords. So the bridge holds Dyson sign-in back by itself, without asking the service: for an hour after a 429 at `verify`, for 15 minutes after a 429 before it, and for 15 minutes after two refused codes in a row (`429 too_many_codes` to the page). The hold is kept in RAM, so a restart, a firmware update included, ends it.

**Region.** Accounts outside mainland China share this service, but every request names the country the account was registered in, which the person picks from a list on the sign-in sheet (user's request, 2026-12-21). The integration declares the list (`regions` in its account declaration, libdyson-neon's countries without mainland China), and the account document keeps the choice (`region`) so the list starts there next time. The 0.6.0 test build first sent `TW` on the first two requests and no country on `verify`, as libdyson-neon does; on 2026-12-21 a correct code was then refused with HTTP 401. The cause was most likely the password: several different ones had been tried, the same requests from a computer got the same answer, and the account was locked until the user reset the password. Later that day, once the service had stopped answering `429` (below), the reset password with the country on every request signed in, still as the Android app, and the account's two units connected on the local network. homebridge-dyson-pure-cool, updated most recently, asks for the country and sends it on `verify` too, as the bridge now does, and the bridge logs the account's `authenticationMethod` from `userstatus` (`EMAIL_PWD_2FA` is the password and a code) and the service's answer to a refused `verify`.

The account document (`a_dyson`) keeps the user name and, for each device the manifest lists, `s` (serial), `n` (name), `r` (topic root), `m` (model), `c` (category, from 0.7.0), `f` (firmware) and `p` (the unit's MQTT password). The account password isn't kept (`pass` is empty): the units need only what the device list brought, and a new list needs a new emailed code anyway. So a device bought after the sign-in, or whose password changed, is found on the network without one, and its row opens the sign-in again. Settings backups carry the MQTT passwords, like every other secret. The account's state is `connected` from the sign-in on; sign-out removes the account's units, as for every brand.

### The device list

`GET /v3/manifest` answers an array with one object per device:

```json
[{"serialNumber": "XXX-XX-XXXXXXXX", "name": "Living room", "type": "438", "variant": "M", "model": "TP11",
  "category": "ec", "connectionCategory": "lecAndWifi",
  "connectedConfiguration": {
    "firmware": {"version": "438MPF.00.01.003.0011"},
    "mqtt": {"localBrokerCredentials": "<base64>", "mqttRootTopicLevel": "438M"}}}]
```

- `mqttRootTopicLevel` is the topic root; when it's missing the bridge joins `type` and `variant`.
- `localBrokerCredentials` is base64 of AES-256-CBC ciphertext with the fixed key `01 02 … 1F 20` (32 bytes) and a zero IV, PKCS#7 padded. Decrypted it is `{"serial", "apPasswordHash"}`, and `apPasswordHash`, 88 characters of base64, is the MQTT password.
- `category` is `ec` (environment care: purifiers, fans, heaters, humidifiers), `flrc` (floor care), `hc` (hair care), `light`, `robot` or `wearable`.
- A device of a known type without `connectedConfiguration` or credentials (a model that isn't connected) is listed in discovery as unsupported (`cloud_only`).

## Discovery

Discovery lists only the account's air devices (user's decision, 2026-12-21, an exception to listing every device an account returns): a known product type, or category `ec` for a type the bridge doesn't know yet, which shows as unsupported so people can report it. Robots, lamps, hair and floor care and wearables are left out, and the log counts them. A device kept before 0.7.0 has no category and is listed only for a known type; signing in again stores the categories. The account document still keeps every device, so a later firmware that knows more types lists them without a new sign-in. Of the listed devices, those with a known product type and credentials are ready to add (the address comes from mDNS when it answers), the rest unsupported. Units on the network but not in the account, or seen before any sign-in, come from mDNS (`_dyson_mqtt._tcp`, instance `<type>_<serial>`) and are listed as `needs_credential` with credential type `account`, so the page offers the Dyson sign-in.

## Local MQTT

- TCP port 1883, no TLS, MQTT 3.1 (`MQIsdp`, level 3). User name: the serial. Password: `apPasswordHash`.
- Client id `kb32-<base MAC in hex>`: one per bridge, so a unit drops a connection it still holds for this bridge when a new one arrives. Some models keep dead connections until their broker refuses new clients (the ha-dyson README names TP07, TP09, HP07 and HP09; power-cycling clears it), so the bridge keeps **one** connection per unit, sends DISCONNECT before closing, and never opens a second.
- Keep-alive 60 s; the bridge pings after 45 s without sending anything, and after 45 s without hearing anything. A ping that nothing follows for 20 s ends the connection: sending goes on working for many minutes after a unit lost its power, so without this it would stay online with its last values.
- A connection that opens but gives no good poll is tried again after 10 s, then doubling to 5 minutes, like one that doesn't open.
- Until the first sensor readings after a start arrive, the unit keeps the sensors it is known to have, so they don't leave the home apps and come back.
- CONNACK 4 or 5 means the password was refused; the unit's error says to sign in to Dyson again.
- Subscribe to `<root>/<serial>/status/current`; publish to `<root>/<serial>/command`, QoS 0.
- The address is the one stored, or `<serial>.local` by mDNS when there is none or two connections in a row failed; a new address is saved.

### Messages

The bridge sends:

```json
{"msg": "REQUEST-CURRENT-STATE", "time": "2026-12-21T10:00:00Z"}
{"msg": "REQUEST-PRODUCT-ENVIRONMENT-CURRENT-SENSOR-DATA", "time": "2026-12-21T10:00:00Z"}
{"msg": "STATE-SET", "time": "…", "mode-reason": "LAPP", "data": {"fpwr": "ON", "auto": "OFF", "fnsp": "0005"}}
```

and reads, on `status/current`:

- `CURRENT-STATE`, with every value under `product-state` as a string;
- `STATE-CHANGE`, pushed whenever anything changes (the remote, the app, the bridge), with each changed value as an `[old, new]` pair: the bridge reads every key as "a string, or the second element of an array", and tolerates any key missing;
- `ENVIRONMENTAL-CURRENT-SENSOR-DATA`, under `data`. Each reading may also be `OFF` (the sensors rest while the fan is off and continuous monitoring is off), `INIT`, `FAIL` or `NONE`; the bridge then shows no value.

A message over 4 KB is dropped and the connection reopened.

### Timing

On connecting the bridge asks for both state and readings and waits up to 5 s for both, since the first answers decide the unit's capabilities. Then the unit's poll runs every 10 s, taking what the unit pushed in between; it asks for readings every 30 s and for the whole state every 5 minutes, to resynchronise. A command is one STATE-SET, the merged changes of the unit's queue, with 300 ms between requests.

### Fields

| Key | Values | Bridge |
|---|---|---|
| `fpwr` | `ON`/`OFF` | Power (newer models) |
| `fmod` | `OFF`/`FAN`/`AUTO` | Power and automatic speed in one key (Link models 475, 469, 455) |
| `auto` | `ON`/`OFF` | Automatic speed (newer models) |
| `fnsp` | `0001`–`0010`, `AUTO` | Fan speed, levels 1–10. HJ10 (897) sets `fnsp: AUTO` together with `auto: ON` |
| `fnst` | `FAN`/`OFF` | Whether air moves (read only) |
| `oson` | `ON`/`OFF` or `OION`/`OIOF` | Oscillation, side to side. Written back in the unit's own words |
| `nmod` | `ON`/`OFF` | Night mode (`night` feature) |
| `fdir` | `ON`/`OFF` | Front airflow on newer models (`focus` feature) |
| `ffoc` | `ON`/`OFF` | Focused airflow on the HP02 (`focus` feature) |
| `rhtm` | `ON`/`OFF` | Continuous monitoring (`monitor` feature): sensors keep running while the fan is off. Sent with the power key (`fpwr` or `fmod`), as the unit expects |
| `hmod` | `HEAT`/`OFF` | Heating (Hot+Cool models) |
| `hsta` | `HEAT`/`OFF` | Whether it heats right now (read only) |
| `hmax` | kelvin × 10 | Heating target, 1–37 °C in whole degrees, with 273 as the offset (22 °C is `2950`), as the references do |
| `tact` | kelvin × 10 | Room temperature, with 273.15 (`2977` is 24.6 °C) |
| `hact` | % | Humidity |
| `p25r`, `pm25` | µg/m³ | PM2.5 (`p25r` first) |
| `p10r`, `pm10` | µg/m³ | PM10 (`p10r` first) |
| `va10`, `vact` | index × 10; index | VOC index (`va10` on newer models, `vact` on Link models) |
| `noxl` | index × 10 | NO₂ index |
| `hchr` | µg/m³ | Formaldehyde, kept in mg/m³ (divided by 1000) |

The capabilities follow the keys a unit sends: a unit with no `hact` has no humidity, one with no `oson` no oscillation, and so on. Other keys (filters, humidifier settings, angles, sleep timer, error codes) are ignored for now.

## Units as the bridge shows them

**Purifier fans** (`air_purifier`): power, ten fan levels plus automatic, oscillation as horizontal swing, room temperature, humidity, PM2.5, PM10, VOC, NO₂ and formaldehyde where the unit measures them, and the features night mode, focused airflow and continuous monitoring.

**Hot+Cool heaters** (455, 527 and its variants, 635) are `climate` units, as the person asked: in Apple Home and Matter they appear as air conditioners, the only device type there with a heating target and a fan. The settings page names them by their product and never as air conditioners. Their two modes use Dyson's own words: **heat** heats to the target (`hmod: HEAT`), **cool** moves air only (`hmod: OFF`), as the Dyson app's Cool mode does. They show "heating" while `hsta` is `HEAT` in heat mode, and "cooling" while air moves in cool mode. Since nothing is cooled (`cool_air` in the capabilities), the settings page calls that mode "Cool air" and shows no target in it. Both modes share the one target, `hmax`. They have the purifiers' fan levels, oscillation, readings and features too; the HF1 (635), a heater fan without a filter, has no automatic speed.

**Heating safety.** Switching a heater on without choosing a mode sends `hmod: OFF` with the power, as the Dyson app does and homebridge-dyson-pure-cool does by default, so a heater never starts heating unseen. Choosing heat (in Apple Home, Matter, MQTT or the page) turns heating on.

What appears beside each unit in Apple Home (sensors and switches) is chosen on the unit's page ([homekit-matter.md](homekit-matter.md#shown-parts)); a Dyson unit starts with its temperature, humidity and air quality sensors shown, as the Dyson app shows them.

## Sockets

Each unit keeps a TCP socket open, and lwIP's socket table is shared with the web pages (7 connections), HomeKit (6), MQTT and the accounts' connections. Full bridges with PSRAM raise the table from 20 to 24 sockets and the active TCP connections from 16 to 20 (`config/sdkconfig.defaults.psram`), and the integration runs at most 4 units; a fifth shows the error "At most 4 Dyson units run on one bridge" and isn't polled. Matter uses raw UDP and takes no socket. See [roadmap.md](roadmap.md) ("Dyson on a bridge").

## Not supported

- Mainland China accounts (`appapi.cp.dyson.cn`, phone number and code).
- The Wi-Fi sticker password of pre-2020 models (base64 of SHA-512 of the sticker's password): the account route covers those models too.
- Dyson's cloud MQTT (AWS IoT): the bridge stays local.
- Humidifier controls of the Humidify+Cool models (`hume`, `haut`, `humt`): they show as purifiers.
- Oscillation angles, the sleep timer, filter life and error codes.
