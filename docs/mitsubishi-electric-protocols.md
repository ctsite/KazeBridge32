# Mitsubishi Electric protocols

Mitsubishi Electric air conditioners reach a network in three unrelated ways, depending on where they were sold:

| Path | Who has it | Reached | Account |
|---|---|---|---|
| [Taiwan cloud](#part-1-taiwan) | Taiwanese units with Mitsubishi Electric Taiwan's IoT module (IoT模組) and the **三菱電機空調** app | Cloud only (no local control known) | The app's own: email or mobile number, password |
| [MELCloud Home](#part-2-melcloud-home) | European units on MAC-567/577/587/597 Wi-Fi interfaces with the **MELCloud Home** app | Cloud | MELCloud Home (Cognito behind an OAuth front) |
| [Local `/smart`](#part-3-local-smart) | MAC-567/577/587 (Europe), MAC-568/578/588 (Australia, New Zealand) and some Japanese built-in units, whatever cloud they use | Local network, plain HTTP | None |

This page is the spec of the `melectw` integration (`components/kb_int_melectw`, Part 1) and of the international one's local path (`components/kb_int_melec`, Part 3), with the research for its MELCloud Home sign-in (Part 2, not built yet). Part 1 was read from the Taiwanese app. On 2026-12-21 a bridge signed in to an account without devices (see [Sign-in](#sign-in) and [Device lists](#device-lists)); no unit has been reached. Reports from people with these units help (see [What testers should report](#what-testers-should-report)).

Marking used below: **read** = read from the app or a reference's code; **inferred** = concluded from what was read, not seen on the wire; **unknown** = needs an account or a unit.

## Two integrations

The user's rule: one integration for several protocols when that works, separate ones when it would make the setup harder to use or the code harder to keep. Here it is two (proposal, awaiting the user's confirmation; an integration's id and brand become permanent with the first release that carries them):

| | Taiwan | International |
|---|---|---|
| Integration id | `melectw` (built) | `melec` (local `/smart` built; MELCloud Home not yet) |
| Brand shown | Mitsubishi Electric Taiwan | Mitsubishi Electric |
| App line in the account picker (`app.<id>`) | 三菱電機空調 | MELCloud Home |
| Protocols inside | Taiwan cloud | Local `/smart` (no account); later MELCloud Home (account) |
| Add Devices | "Devices on a brand account" → picker row "Mitsubishi Electric Taiwan · 三菱電機空調" | "Enter IP Address" → brand Mitsubishi Electric; later also the picker row "Mitsubishi Electric · MELCloud Home" |
| Unit ID | `melectw:<device id>`, the cloud's id in lower case (the API gives no MAC); one too long for `KB_ID_LEN` (48) is cut and ends in a hash of the whole | `melec:<mac>`, the adapter MAC as 12 lowercase hex digits, for both paths. If MELCloud Home's identifier proves not to be the MAC, cloud-only units take the cloud `id` |

**Distinct brand strings.** The page shows the brand alone in several places: the section of a signed-in account, the Accounts and integrations rows on Status, the "Signed in to <brand>" toast, and "The bridge keeps one <brand> account". Two integrations both called "Mitsubishi Electric" would read the same there. Brand strings live in C and must be ASCII, so the Taiwanese name can't be used; "Mitsubishi Electric Taiwan" is the app's publisher.

**Why `/smart` and MELCloud Home belong together,** as Panasonic's cloud and local paths do:

- They are the same hardware. A MAC-5x7 on MELCloud Home also answers `/smart` (one confirmed report).
- MELCloud Home gives each air-to-air unit a 12-hex-digit `connectedInterfaceIdentifier`. It is presumably the adapter's MAC: the clients' anonymizers treat it as one. No unredacted value was seen, so this is unconfirmed.
- Keyed on that MAC, a unit found both ways is one unit, so it never shows twice in Apple Home, and the local-first rule picks the path per unit: `/smart` where the adapter answers, the cloud for MAC-597 (no open port) and as a fallback.
- Two separate integrations couldn't coordinate this, since integrations depend only on kb_core.

**Why Taiwan stays separate.** One integration covering all three is technically feasible: `kb_account_decl_t.regions` offers a country list and hands the choice to `account_sign_in`, as Dyson does. The setup would suffer:

- **The country would be a hidden switch.** Neither cloud asks for a country, so the list would exist only to route. People would choose by geography, and the choice would silently swap the service, its user field, lead, tip and errors.
- **The picker would lose the app name.** One integration has one `app.<id>` line and one `user_label`, while people find their account by recognising their app. The user fields also differ: email or mobile number for Taiwan, email only for MELCloud Home.
- **Merging buys nothing technically.** Taiwan shares nothing with the other two: a different vendor platform (see Part 1), different hardware, a different account, different JSON, no local path, and no common unit identity.

**Per app or per platform (awaiting the user's confirmation).** The Taiwan backend is a white-label platform with a `brandType` switch, much as Exosite serves HOTAI Smart Home. The bridge has an integration per app (`melectw`; perhaps another brand's app later, sharing the client code), which keeps the Mitsubishi name where people in Taiwan look for it. The alternative, one platform integration trying each `brandType` at sign-in, would need a neutral brand that Mitsubishi customers wouldn't recognise, and `melectw` rules it out once released.

**Order of work.** `melectw` first: it is light and serves the Taiwanese audience. Then `/smart` in `melec`, then MELCloud Home sign-in, the heaviest of any integration, needed under local-first only for MAC-597 units.

---

## Part 1: Taiwan

### What it is

- **Publisher.** Mitsubishi Electric Taiwan.
- **App.** iOS `com.mitsubishi.electric.mdss`, version 2.0.1 (build 2).
- **Platform.** A white-label of a Taiwanese platform (inferred from the app; no public source names the vendor):
  - The app carries build configurations for two brands and sends `brandType` at sign-in, with the values `lifeGear` and `mitsubishi`.
  - The module's setup hotspot is named `LIFEGEAR-AP-…`.

  So the backend is very probably the one behind LifeGear's (樂奇) LIFEGEAR HOME app, and the IoT module is LifeGear's.
- **Device types on the platform** (`MachineType`, read): air conditioner; Mitsubishi's Lossnay; LifeGear's ventilation range (fresh-air unit, heat recovery ventilator, bathroom heater, exhaust fan, air deflector, clothes dryer); and a sensor hub (`smartHub`) that reads temperature, humidity, PM2.5 and CO2.
- **Local network.** The app uses it only to set up the module: it joins the module's hotspot and sends the Wi-Fi details to `http://192.168.4.1/` as the query `?ssid=<ssid>&pwd=<password>`, then confirms with `?mac=<mac>`. Back on the home network, the app binds the module to the account by MAC through the cloud. The app has no other local-network code, so **no local control path is known**. Whether the module serves anything on the home network is unknown.

### Source

The App Store bundle (`Info.plist`, build configurations, `zh-Hant.lproj/Localizable.strings`, Swift reflection metadata, protocol-conformance tables and string literals) was read without running the app:

- Model field names: from Swift reflection metadata.
- Endpoint paths: from string literals.
- The HTTP method of each request: from the conformance tables (each request type's `method` witness).
- Enum raw values: from the tables their `rawValue` getters index.

The app is proprietary. The bridge implements the protocol from this description and copies nothing.

### In the bridge

| | |
|---|---|
| Integration id | `melectw` |
| Brand / app line | Mitsubishi Electric Taiwan / 三菱電機空調 |
| Protocol shown | IoT Module (cloud) |
| Account | Email or mobile number (`user_label` `email_phone`), password. Accounts made with Apple, Google or Facebook have no password and can't be used |
| Bridges | Full only (TLS) |
| Unit ID | `melectw:<device id>` as in [Two integrations](#two-integrations); the cloud's id is kept as it came in the unit's `cfg` (`id`). Whether it survives re-binding the module is unknown |
| Kind | `climate` for air conditioners. Every other device on the account is listed as unsupported |
| `keeps_tls` | false: there is no push channel, so the session holds no connection |
| Room temperature | None. HomeKit, which needs one, shows the target instead (see [homekit-matter.md](homekit-matter.md)); Matter and MQTT show none |

### Hosts

| Purpose | Address |
|---|---|
| REST | `https://api.lifegearapp.com/api/app/` + path |
| Setup (never used by the bridge) | `http://192.168.4.1/` on the module's hotspot |

- **Push.** Firebase Cloud Messaging carries the app's notifications (air-quality alerts). It is not a device-state channel; the bridge doesn't use it.
- **TLS.** The app pins nothing. On 2026-12-21 the host served a Let's Encrypt certificate for `*.lifegearapp.com`, chained to ISRG Root X1 and X2, both in ESP-IDF's common bundle.

### Requests

- **Headers.** `Authorization: Bearer <access token>` and `Content-Type: application/json`, nothing else (read). The bridge sends its own User-Agent (`KazeBridge32/<version>`).
- **GET with an id.** The id is appended to a path that ends in `/`, for example `UserDevice/GetAirConditioner/<device id>`. The bridge only uses ids of letters, digits, `-` and `_`, which need no escaping.
- **Request bodies** use **camelCase** keys as the app's models name them (`deviceId`, `isPower`, `acMode`); absent fields are omitted (read).
- **Replies** use **PascalCase** keys (`DeviceId`, `ACMode`): the app decodes them by lowering the first letter (read). The bridge reads keys without regard to case, so either works.
- **Envelope:** `{"Status": {"Success", "Code", "Message"}, "Data": <payload>}`. Seen on the wire on 2026-12-21: a request without a token answers HTTP 401 with `{"Status":{"Success":false,"Code":"40101","Message":"…"}}`, the message saying that the access token is invalid or expired. Success carries the code `200` (seen). The app also handles the codes `40019`, `40044`, `40064`, `40102` and `40301` (read; 401xx presumably token problems, `40301` an account in no family, see [Device lists](#device-lists)). The bridge counts a reply as refused when the HTTP status isn't 2xx or `Success` is false, and treats HTTP 401 or a `401xx` code as a token refusal.
- **No polling in the app.** The app reads a unit when its page opens or is pulled to refresh (read). The cloud keeps the module's last report.

### Sign-in

`POST UserAuth/Login` (read):

```json
{"brandType": 1, "loginType": 0, "account": "<email or mobile>", "password": "<password>",
 "deviceKey": "<installation id>", "osType": 0, "deviceModel": "KazeBridge32", "deviceSystemVersion": "<firmware version>", "notifyToken": ""}
```

| Field | Values |
|---|---|
| `brandType` | `0` LifeGear, `1` Mitsubishi |
| `loginType` | `0` phone or email, `1` Apple, `2` Google, `3` Meta |
| `osType` | `0` iOS, `1` Android. The bridge sends `0`, as the app it was read from does |
| `deviceKey` | A per-installation identifier, also sent with renewals. The bridge makes a random UUID once and keeps it in the account document (`device_key`, so a restored backup keeps it) and the token document |
| `notifyToken` | The push token. The bridge has none and sends `""`; whether the service accepts that is unknown |
| `deviceModel`, `deviceSystemVersion` | Free text: the bridge names itself and its version rather than pose as a phone |

Reply `Data`: `UserId`, `AccessToken`, `AccessTokenExpiresAt`, `RefreshToken`, `RefreshTokenExpiresAt` (expiry formats unknown, so the bridge doesn't read them) and `HasGroup`, whether the account is in a family (below); the bridge logs it. Seen on 2026-12-21: HTTP 200, about 600 bytes, PascalCase, `Success` true, code `200`.

**Renewal.** `POST UserAuth/RefreshToken` with `{"refreshToken", "deviceKey"}` returns `Data` `{AccessToken, RefreshToken}` (seen working on 2026-12-21). The bridge sends the old access token with it too, keeps a new refresh token when one comes, and stores both. A token refusal renews and repeats the request once; when renewal is refused, the stored login signs in again, at most every ten minutes and never after the service rejected the stored password.

**Profile.** `GET General/GetUserInfo` returns `UserId`, `NickName`, `PhoneNumber`, `Email` and more. The bridge doesn't use it.

**Unknown:** token lifetimes; whether a bridge sign-in signs the phone out, or how many `deviceKey`s an account may hold; whether accounts are shared between the two brands' apps. The app's family groups (joined by invitation code) offer a way round a sign-out: a second account invited into the family sees the same units, which the sign-in tip suggests.

### Device lists

`GET UserDevice/GetAirConditionerDevices` returns `Data` as a list of `{DeviceId, DeviceName, DeviceStatus, MachineType, MediaUrl}`. `GET UserDevice/GetVentilationDevices` lists the rest, which the bridge shows as unsupported rows, as it does any entry of the first list whose `MachineType` isn't 6.

| `MachineType` | Type |
|---|---|
| 0 | unknown |
| 1 | fresh air |
| 2 | heat recovery ventilator |
| 3 | heater |
| 4 | exhaust fan |
| 5 | sensor hub |
| 6 | air conditioner |
| 7 | air deflector |
| 8 | Lossnay |
| 9 | dryer |

The lists have no model and no MAC. `Data` null or absent reads as no devices.

**Families.** Devices belong to a family (`UserGroup`), which the app asks a new account to create or join before anything else ("create or join a family to manage devices together"). On 2026-12-21 both lists answered an account without devices HTTP 403 with code `40301`, read as "in no family" (inferred from the app's screen and `HasGroup`; the sign-in that would show `HasGroup` false came before the bridge logged it). The bridge keeps `HasGroup` with the tokens. On a list refused this way it renews the token once, in case one issued before the family was made doesn't reach it, then, unless the sign-in said the account is in a family, counts it as having no devices, not as a list it couldn't read; the page tells the person to create or join a family in the app. Other requests refused with `40301` are ordinary failures. Never create or join one from the bridge.

### Status

`GET UserDevice/GetAirConditioner/<device id>` returns `Data` (read):

| Key | Type | Meaning |
|---|---|---|
| `DeviceId`, `DeviceName`, `DeviceCode` | string | Id, name, product code (`DeviceCode` is probably the model; the bridge shows it as such) |
| `DeviceStatus` | int | `1` on, `2` off, `0` disconnected. **This is the power state**; there is no separate power key |
| `ACMode` | int | `0` auto, `1` cool, `2` heat, `3` dry, `4` fan |
| `ACModeList` | int[]? | Modes the unit has, in the same values |
| `SetTemp` | number | Target °C |
| `SupportsHalfDegree` | bool | 0.5 °C steps |
| `CoolingTempList`, `HeatingTempList`, `AutoTempList` | number[]? | The app turns each into a range from its smallest to its largest value. There is none for dry |
| `WindSpeedMode` | int | Fan level; numbering unknown |
| `WindSpeedModeList` | int[]? | Manual levels offered |
| `IsAutomaticAirVolume` | bool | Fan on auto |
| `WindDirectionMode` | int? | Vane: `0` auto, `1`–`5` positions, `6` swing |
| `WindDirectionModeList` | int[]? | Vane values offered |
| `ConsumablePercent` | int? | Pre-filter dirt % |

**Absent:** room temperature, outdoor temperature, power, energy and error codes. Room conditions belong to the room, not the unit: `GET UserSpace/GetSpaces` gives a room's `IndoorAirData {Pm25, CO2, Temperature, Humidity}` when a sensor hub is in it (inferred). The app's charts are air quality per room, not energy, so these units can't feed energy statistics.

### Mapping to `kb_kinds`

| `kb_caps_t` / `kb_state_t` | From |
|---|---|
| `power` | `DeviceStatus == 1`. `0` fails the poll ("offline in the cloud") |
| `modes`, `mode` | `ACModeList` (all five when absent); `ACMode` |
| `setpoint[]` | `SetTemp` for every mode but fan, as in `kb_int_mhi` |
| `setpoint_min/max/step` | The span of the three lists together, else 16–31 °C; 0.5 with `SupportsHalfDegree`, else 1. A command is clamped to its mode's own list (dry: the span) |
| `fan_levels`, `fan` | Levels are `WindSpeedModeList` in ascending order: level *n* is its *n*th value. Without the list there are no manual levels |
| `fan_auto`, `fan` | Offered when `IsAutomaticAirVolume` is there; `true` reads as auto |
| `swing_v` | Offered when `WindDirectionModeList` has `6` (or, without the list, when `WindDirectionMode` is there); on when it is `6`. One axis only, presumably vertical. Swing off returns to the last fixed position read, else `0` (auto) |
| `room_temp`, `outdoor_temp`, `compressor`, `power_w`, energy, errors | None |

### Commands

`PUT UserDevice/UpdateAirConditioner` (read) with the device id and only the fields that change:

```json
{"deviceId": "<id>", "isPower": true, "acMode": 1, "setTemp": 26.0,
 "windSpeedMode": 3, "isAutomaticAirVolume": false, "windDirectionMode": 6}
```

- A manual fan level also sends `isAutomaticAirVolume: false`; auto sends `true` alone.
- A setpoint goes out only for the mode the unit is in after the change (or auto), never in fan mode.
- Several fields go in one request (inferred: the app's model makes every field but `deviceId` optional; whether the service applies several at once is unknown).
- The reply's `Data` is empty and means only "accepted". kb_core polls again two seconds later; for ten seconds after a command the bridge lays the values it sent over what the cloud reports, in case its state follows late.

### Polls and limits

- A poll every 60 s per unit, at least 500 ms between requests bridge-wide, and none for 60 s after HTTP 429. No rate limit is known.
- Every request runs in one cloud task (8 KB stack, gone after two idle minutes). The requests of one job share one connection and one TLS slot, held until the job ends: a device list refused for no family, the token renewal and the list again cost one TLS handshake (about 2 s on the chip) instead of three, which brought this integration's part of a search, for an account in no family, from about 11 s to about 5 s (measured on an ESP32-S3, 2026-12-21; the cloud kept the connection open). When the cloud closes the connection after an answer, or has closed the kept one before reading the next request, the bridge connects again, once. A poll that can't get its turn within 6 s is skipped, not failed.
- Cost: one HTTPS request per unit per minute; the session keeps no memory between requests beyond the tokens.

### Never send

- `UserAuth/DeleteAccount`, and `UserAuth/Logout` for any `deviceKey` but the bridge's own (the bridge sends no logout at all: sign-out forgets the tokens).
- `UserDevice/DeleteDevice/*`, `UserDevice/BindDeviceByMac`, `UserDevice/RenameDevice`, `UserDevice/UpdateDeviceSpace`.
- `UserSpace/*` and `UserGroup/*` writes, schedules, sleep mode, notifications, filters (`UserFilter/CreateOrder` places an order), repair tickets and `General/SendVerificationCode`.
- Anything to `192.168.4.1`.

### Logs

The protocol was read from the app and not seen on the wire, so the bridge logs what each sign-in reply looked like, never the account or the tokens: the HTTP status, the length, whether it succeeded, whether the keys came in PascalCase, and the code. A refused request logs its HTTP status and code; the cloud task logs its unused stack once.

### What testers should report

- Whether sign-in works, and what the log says about it (the lines `sign-in reply HTTP …` and `signed in to the cloud; …`).
- Whether an account in a family lists its devices, and whether one that has just made a family does without signing in again.
- Whether the app on the phone stays signed in while the bridge uses the same account.
- How many fan levels Apple Home or the bridge's page offers, and whether each matches a level in the app.
- Whether swing, the setpoint range and half degrees match the app.
- How long a command takes to show in the app, and whether a change made with the remote shows on the bridge.
- What the unit's page shows as its model.

---

## Part 2: MELCloud Home

Mitsubishi Electric Europe's cloud (Android `com.me.melcloud.home.app`, iOS `mitsubishi.wifi.app`). It is not offered in Taiwan. Condensed from three open-source clients (see [Sources](#sources)); port behaviour and copy no code. Not built yet.

### Hosts

| Purpose | Address |
|---|---|
| OAuth front | `https://auth.melcloudhome.com` (Duende IdentityServer) |
| Login page | `https://live-melcloudhome.auth.eu-west-1.amazoncognito.com` (Cognito hosted UI) |
| REST | `https://mobile.bff.melcloudhome.com` |
| Push (optional) | `wss://ws.melcloudhome.com/?hash=…`, the hash from an AWS Lambda URL with the bearer token |

All use Amazon-issued certificates.

### Sign-in (read; the heaviest of any integration so far)

OAuth 2.0 authorization code with PKCE (S256) and a pushed authorization request:

- public client `homemobile`;
- redirect `melcloudhome://`;
- scopes `openid profile email offline_access IdentityServerApi`;
- the app's User-Agent.

The steps:

1. `POST /connect/par` returns a `request_uri`.
2. `GET /connect/authorize` follows about five 302s to the Cognito `/login` page, about 14 KB of HTML, from which `_csrf` is scraped.
3. `POST` the form (`_csrf`, `username`, `password`, `cognitoAsfData` empty).
4. About four more 302s lead to a ~2.3 KB page naming `/connect/authorize/callback`.
5. The callback answers a 302 to `melcloudhome://?code=…`.
6. `POST /connect/token` returns the tokens.

That is about 12 HTTPS requests over two hosts. Cookies must be carried per host across redirects, which `esp_http_client` doesn't do by itself. A wrong password shows only as landing on the login page again.

**Tokens:**

- The access token is a JWT that lasts 3600 s.
- **The refresh token rotates on every refresh**, and the old one dies.
- The service revokes the sign-in every few weeks, so the stored password and the whole chain are needed again.
- None of the clients handles MFA or a captcha.

### REST (read)

- **State.** `GET /context` returns the whole account: buildings, `guestBuildings`, and per air-to-air unit:
  - `id` (UUID), `givenDisplayName`, `connectedInterfaceIdentifier` (12 hex digits; air-to-water units carry `macAddress` instead), `connectedInterfaceType`;
  - `settings` as name/value strings (`Power`, `OperationMode`, `SetTemperature`, `RoomTemperature`, `SetFanSpeed`, `VaneVerticalDirection`, `VaneHorizontalDirection`, `InStandbyMode`, `IsInError`, `ErrorCode`);
  - `capabilities` (modes, `numberOfFanSpeeds`, ranges per mode, half degrees, swing, `supportsWideVane`, `hasEnergyConsumedMeter`, `isMultiSplitSystem`).

  That is about 2.5–3.5 KB per unit, so PSRAM is needed for larger accounts.
- **Commands.** `PUT /monitor/ataunit/<id>` with all fields, `null` for unchanged ones:

  | Field | Values |
  |---|---|
  | `power` | |
  | `operationMode` | `Heat`, `Cool`, `Automatic`, `Dry`, `Fan` |
  | `setFanSpeed` | `Auto`, `One`–`Five` |
  | `setTemperature` | 0.5 steps |
  | `vaneVerticalDirection` | `Auto`, `Swing`, `One`–`Five` |
  | `vaneHorizontalDirection` | `Auto`, `Swing`, `Left`, `LeftCentre`, `Centre`, `RightCentre`, `Right` |
  | `temperatureIncrementOverride`, `inStandbyMode` | |

  - Send one vane axis per request: both together are ignored on units without a wide vane.
  - The reply is 200 with an empty body.
  - Enum values come back as words or digits depending on the source (`7` means `Swing`, as in CN105), so coerce both.
- **Energy.** `GET /telemetry/telemetry/energy/<id>?from&to&interval=Hour&measure=cumulative_energy_consumed_since_last_upload` returns hourly Wh buckets, labelled in UTC, with the current hour still growing. There are no live watts.

  kb_core already keeps the total that only grows (`kb_unit_set_energy` takes a meter that may start again from zero), so no ledger of the integration's own is needed. The meter fed to kb_core is the sum of today's buckets. It drops back at midnight, and kb_core counts a drop as a fresh start, so that also gives `energy_today_wh`.

  Set `caps.energy` only when `hasEnergyConsumedMeter` is true and `isMultiSplitSystem` is false. On a multi-split, some indoor units report nothing, and a reading may not be the unit's own.
- **Limits.** HTTP 429 when requests come too close. The clients space requests at least 0.5 s apart and poll `/context` every 60 s.

### Mapping

| `kb_kinds` | From |
|---|---|
| modes | Five, from `capabilities` |
| fan | Auto plus 1–5 |
| setpoint | Ranges: heat 10–31, cool and dry 16–31 |
| swing | `swing_v`; `swing_h` on wide-vane units |
| `room_temp`, errors | From `settings` |
| outdoor temperature | Not in `/context`: a separate report |
| `energy_wh`, `caps.energy` | The day's hourly buckets through `kb_unit_set_energy`, as above; only with `hasEnergyConsumedMeter` and not `isMultiSplitSystem` |
| `power_w`, `power_meter` | None (no live watts) |

### Shape in `melec` (proposal)

- **Discovery.** The account's units are listed with `connectedInterfaceIdentifier`.
- **Local path.** A unit whose adapter answers `/smart` at a known address is polled locally; the cloud then serves only as a fallback. The address comes from "Enter IP Address" (the probe's `MAC` matches the cloud's), or later from an ARP sweep of the bridge's subnet. The sweep sends nothing to unknown devices beyond ARP.
- **Cloud.** MAC-597 units stay cloud-only.
- **Connections.** Poll only, so `keeps_tls` is false. Push would keep a connection that counts toward the limit; leave it for later.
- **Token storage.** To decide, between two options. The first saves the rotating refresh token in NVS about hourly, around 9k writes a year. The second keeps it in RAM and signs in with the password after every restart.

**Unknown:**

- whether `connectedInterfaceIdentifier` equals the adapter MAC that `/smart` reports, and is unique per indoor unit (inferred from its format and from the clients' anonymizer; the samples are anonymized, and they show one value for every unit);
- if it isn't, the fallback: match on the address a person enters, and key the unit on the `/smart` MAC;
- whether an account can be made outside Europe;
- the behaviour of MAC-597 units.

---

## Part 3: Local `/smart`

The spec of `melec`'s local path (`components/kb_int_melec`), built from open-source clients (see [Sources](#sources)). It hasn't reached a real unit yet: on 2026-12-21 a bridge probed a stand-in on a computer that answered with the test fixture, so HTTP, the envelope and the parser ran on the chip, but no unit's timing or replies. Reports help (see [What testers should report](#what-testers-should-report-1)).

### Coverage

| Hardware | Region | `/smart` |
|---|---|---|
| MAC-567IF-E, MAC-577IF(2)-E, MAC-587IF-E | Europe; MELCloud or MELCloud Home | Yes |
| MAC-568IF-E, MAC-578IF-E, MAC-588IF-E | Australia, New Zealand; MELView | Yes |
| Built-in wireless LAN on Japanese 霧ヶ峰 units | Japan; 霧ヶ峰REMOTE | Yes (one model confirmed) |
| **MAC-597IF-E** | Europe; MELCloud Home only | **No open port** |
| kumo cloud adapters | North America | No (a different API) |
| **Taiwan's IoT module** | Taiwan | **No** (inferred; Part 1) |

A firmware update can close `/smart` on an adapter that is online. One firmware already dropped the web pages while keeping `/smart`.

### In the bridge

| | |
|---|---|
| Integration id, brand | `melec`, Mitsubishi Electric |
| Protocol shown | Wi-Fi Interface |
| Bridges | Full only; the 4 MB build leaves it out |
| Adding | Enter IP Address, brand Mitsubishi Electric. The interfaces announce nothing, so there is no search. The probe sends one status request and lists the unit as `Mitsubishi` and the MAC's last four hex digits |
| Unit ID | `melec:<mac>`, the reply's `MAC` as 12 lowercase hex digits |
| `cfg` | `ip`; `wide` once the unit has shown a horizontal vane position, `meter` and `energy` once it has reported power or energy above 0, so its capabilities stay the same across restarts; `key` (optional, 32 hex digits) in place of the default key, for an interface that needs another (none seen) |
| A new address | Entering the new address finds the unit again, and the unit moves there at its next poll. The guide asks people to reserve the address in the router |
| Polls | Every 30 s, one request at a time and 1 s apart, 6 s timeout. A request whose connection fails outright is sent once more a second later, as a maintained client does: every request reads, or sets absolute values |
| OTA self-test | The units count as answering on the local network |

### Transport and envelope

- `POST http://<ip>/smart`, port 80, plain HTTP. Every request has its own connection (`Connection: close`), with `Content-Type: text/plain;chrset=UTF-8` spelled as every client known to work sends it.
- Request body: `<?xml version="1.0" encoding="UTF-8"?><ESV>BASE64</ESV>`. The reply uses the same wrapper.
- **AES-128-CBC.**
  - The key is ASCII `unregistered` padded with four NUL bytes.
  - The BASE64 decodes to a 16-byte random IV followed by the ciphertext.
  - The bridge pads with ISO/IEC 7816-4 (`0x80`, then zeros, always adding a block). A reply ends at `</LSV>`, whatever follows (one client allows for stray bytes there); without it, the padding is dropped either way.
  - A reply that doesn't decrypt to text starting with a tag came from another device or needs another key: the probe reports nothing found.
- **Plaintext:**
  - Status request: `<CSV></CSV>`. The vendor app sends `<CSV><CONNECT>ON</CONNECT></CSV>`, but `CONNECT` is a stored setting (see [Never send](#never-send-1)); a maintained client documents that the status comes back the same without it.
  - Command: `<CSV><CODE><VALUE>hex</VALUE></CODE></CSV>`. Its reply is a status.
  - Reply: `<LSV>` holding `MAC`, `SERIAL`, `APP_VER`, `RSSI`, `PROFILECODE/VALUE` (identify frames, including the `0xC9` capabilities) and `CODE/VALUE` (state frames). The bridge scans it by tag. A reply without a `MAC` isn't an interface's.
  - Every reply must carry the unit's own MAC. Another one means another interface took the address: the poll fails with "Another interface answers here". After any failed request, a command first reads the status again, so it never goes to an interface that took the address.
- **Frames.** Each is a 22-byte CN105 frame:
  - `FC`, a packet type, `01 30`, `10`, a group code, 15 data bytes, then a checksum.
  - The checksum is `(0x100 − sum(bytes 1..20)) & 0xFF`. A frame with a wrong checksum or length is skipped.
  - Offsets count from `FC` = 0.

### State groups (packet type `0x62`)

| Group | Contents |
|---|---|
| `0x02` settings | 8 power; 9 mode; 10 legacy setpoint (`31 − (x & 0x0F)`, plus 0.5 when `x & 0x10`); 11 fan (0 auto, 1, 2, 3, 5, 6); 12 vertical vane (0 auto, 1–5, 7 swing); 15 horizontal vane (low nibble: 0 auto, 1–9, 12 swing); 16 setpoint `(x−0x80)/2` (0 = absent, use 10) |
| `0x03` temperatures | 11 room `(x−0x80)/2` (else 8: `10+x`); 10 outdoor `(x−0x80)/2` (`0x00` and `0x01` mean none) |
| `0x04` errors | 9–10 code, `0x8000` = none |
| `0x06` operation | 9 compressor running; 10–11 power W, big-endian; 12–13 energy in 100 Wh steps |
| `0x09` run state | 8 defrost and similar flags; 10 auto's heating or cooling |
| `0xC9` capabilities (identify, `0x7B`) | 12: `0x02` cooling only, `0x20` vertical vane, `0x40` swing, `0x10` fan bit A. 13: `0x01` no dry, `0x02` no fan mode, `0x04` ranges below, `0x08` fan bit B, `0x10` no auto fan. 14: `0x02` fan bit C, `0x20` outdoor sensor. 15–20: cool, heat and auto minimum and maximum, `(x−0x80)/2`. Fan speeds from `(A<<2)+(B<<1)+C`: 1→1, 2→2, 0→3, 4→4, else 5 |

A reply missing a group, or whose frame for it was skipped, keeps that group's last values. Capabilities stay once read; a unit without `0xC9` gets 16–31 °C, five speeds and every mode.

### Commands (packet type `0x41`, group `0x01`)

- Byte 6 flags: `0x01` power, `0x02` mode, `0x04` setpoint, `0x08` fan, `0x10` vertical vane (`0x40`, the lock, is never set). Byte 7: `0x01` horizontal vane, and `0x02` always.
- Values: 8 power, 9 mode (auto written as 8), 10 legacy setpoint `31 − t` (whole degrees, 16–31), 11 fan, 12 vertical vane, 18 horizontal vane, 19 setpoint `0x80 + 2t` (0 for a unit without the half-degree byte, which gets whole degrees), 20 `0x41`.
- Fields without their flag carry the unit's current values, which it ignores; byte 16 (the lock) stays 0. The host tests compare whole frames with those a maintained client's tests fix.
- A change the unit can't take (a fan level it lacks, a setpoint in fan mode, the heating setpoint while it cools) is dropped from the frame, and a command with nothing left isn't sent.
- **Lag.** The status after a command can still show the old values for about 5 s. What the command asked for, as encoded (clamped and rounded), is laid over the polls until the unit shows it, for 8 s at most, and the next command builds on it, so mode then setpoint in quick succession works.

### Mapping to `kb_kinds`

| `kb_caps_t` / `kb_state_t` | From |
|---|---|
| `power`, `mode` | `0x02` bytes 8, 9. 1 heat, 2 dry, 3 cool, 7 fan, 0 or 8 auto; 9–11 are heat, dry and cool with i-See on; `0x19` and `0x1B` (auto while heating or cooling) read as auto |
| `modes` | `0xC9`: cool and auto always; heat unless cooling-only; dry and fan unless flagged absent |
| `setpoint[]` | `0x02` byte 16, else byte 10. One setpoint for every mode but fan, as in `kb_int_mhi` |
| `setpoint_min/max/step` | The union of the `0xC9` ranges (heating's only on units that heat); a command is clamped to the range of the mode it runs in, dry using cooling's. Step 0.5 with the half-degree byte, else 1 |
| `fan_auto`, `fan_quiet`, `fan_levels`, `fan` | 0 is auto, unless `0xC9` says the unit has none. Five speeds: quiet plus levels 1–4, written 1, then 2, 3, 5, 6. Four: levels 2, 3, 5, 6 (inferred). Three: 2, 3, 5 (seen). Two: 2, 5 (inferred). One: no fan control. A reading snaps to the nearest value |
| `swing_v` | `0x02` byte 12 == 7 (when `0xC9` lists swing). Off returns to the last position other than swing, auto at first |
| `swing_h` | `0x02` byte 15 low nibble == 12, offered once the unit has shown a horizontal position other than 0 (`wide`). Off returns to the last position other than swing |
| `room_temp` | `0x03` byte 11, else byte 8 |
| `outdoor_temp` | `0x03` byte 10, when `0xC9` lists an outdoor sensor |
| `compressor` | `0x06` byte 9 |
| `power_w`, `power_meter` | `0x06` bytes 10–11. Some units always send 0: `power_meter` only after a reading above 0 |
| `energy_wh`, `caps.energy` | `0x06` bytes 12–13 × 100 Wh, passed to `kb_unit_set_energy`, which handles a counter that rolls over or restarts. Offered once the counter has read above 0, and read only from a reply that carries the group with a count above 0, so a reply without it never looks like a restart |
| Firmware on the unit page | `APP_VER` |
| Errors | `0x04` bytes 9–10, logged when they change (`error code 1234`), as `kb_int_mhi` does |

**Multi-split (awaiting the user's confirmation).** On a multi-split the outdoor unit's draw is reported on the first indoor unit, and `/smart` has no flag that tells. The bridge offers the readings as they come and the guide says so; a per-unit "Part of a multi-split" choice can follow if reports show it's needed. MELCloud Home's `isMultiSplitSystem` will answer it for units on that account, once matched.

### Never send

- `CONNECT` or `ECHONET`: stored cloud settings.
- `RESET`.
- `0x07` remote temperature: it overrides the sensor and is linked to adapter hangs.
- The prohibit flags, and group `0x08` commands.
- Any of the adapter's password-protected web pages.

### Logs

`poll` tag, English: `Mitsubishi Electric: interface <mac> found at <ip> (firmware <version>)` on a probe, `<unit>: interface moved to <ip> (was <ip>)`, `<unit>: error code <code>` when the unit's error changes, and the request failures on the unit page ("No answer", "No connection", "Answer not readable", "Another interface answers here").

### Limits and cost

| Item | Value |
|---|---|
| Polling | Every 30 s, one request at a time, 1 s apart |
| Request timeout | 6 s; 5 s for a probe |
| Outages | Seen lasting 10–45 s and up to 20 minutes; kb_core marks a unit offline after three failed polls |
| TLS | None |
| Reply size | About 1.5 KB; the bridge accepts up to 6 KB |
| Discovery | None. Add by IP, and reserve the address in the router |
| Energy | Live W and a 100 Wh counter where the unit reports them |

### What testers should report

- The adapter model and its firmware (the unit page shows it), and whether Enter IP Address finds it.
- Whether modes, setpoint, fan levels (in particular quiet and the top level), and both swings act as on the remote.
- Whether the bridge shows a change made with the remote within a poll, and whether a command flickers back to the old value.
- Whether the power and energy rows appear, and whether their values match MELCloud; whether the unit is part of a multi-split.

---

## Cost on an ESP32, side by side

| | Taiwan cloud | MELCloud Home | `/smart` |
|---|---|---|---|
| Sign-in | 1 HTTPS POST, JSON | ~12 HTTPS requests, 2 hosts, cookies, 14 KB HTML scrape, PKCE | None |
| Session | Tokens with refresh (rotation unknown); password kept | Rotating refresh token; re-sign-in every few weeks | None |
| Kept TLS connection | None (no push) | None if poll-only (push would keep one) | None |
| Poll | 1 HTTPS GET per unit, ~1 KB (est.) | 1 HTTPS GET for the account, 2.5–3.5 KB per unit | 1 HTTP POST per unit, ~1.5 KB, AES |
| Room temperature | No (room M8 hub only) | Yes | Yes |
| Energy | No | Hourly Wh, fed to kb_core as today's sum; no W | Live W and a 100 Wh counter (unit-dependent; shared on multi-splits) |
| Bridges | Full | Full (PSRAM for big accounts) | Full |
| Rough size | 1.5–2k lines | 2.5–3.3k lines | 2–2.5k lines |

## Confidence

| Part | Confidence |
|---|---|
| Taiwan: host, paths, HTTP methods, request and response field names, enum values, auth fields | High (read from the binary) |
| Taiwan: wire key casing | High for responses (PascalCase), medium-high for requests (camelCase) |
| Taiwan: platform vendor (LifeGear / 達冠) | Medium-high (inferred from the bundle) |
| Taiwan: no local control | Medium: nothing in the app, module unseen |
| Taiwan: unit behaviour (fan numbering, ranges, latency, read-back) | Unknown |
| MELCloud Home | High: three maintained clients agree. Risk: the service changes without notice |
| `/smart` | High for listed adapters; firmware updates may close it |

## Sources

- Taiwan: the 三菱電機空調 2.0.1 App Store bundle, read as described under [Source](#source).
- MELCloud Home: andrew-blake/melcloudhome (MIT), aiomelcloudhome (MIT; used by Home Assistant core) and homebridge-melcloud-home (Apache-2.0).
- `/smart`: pymitsubishi and its Home Assistant integration (MIT; its tests fix the command frames the host tests compare), homebridge-mitsubishi-electric-aircon (Apache-2.0), MAC-577IF2-E-research (MIT), and the muart documentation (no licence: facts only, in our own words).
