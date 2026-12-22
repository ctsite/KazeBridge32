# Hitachi airCloud Go protocol

Hitachi room air conditioners outside Taiwan are registered in the **airCloud Go** app or, in Japan, in **白くまくんアプリ** (Shirokuma-kun). Both apps talk to the same service, JSON over HTTPS with bearer tokens, which runs in two separate copies: one for Japan and one for everywhere else. This page is the spec of the `aircloud` integration (`components/kb_int_aircloud`).

Three services of similar names have nothing to do with it:

- **Taiwan's 雲端智慧控** is called airCloud Home in English, which was airCloud Go's name too until it changed. Its cloud and its units are other ones: `kb_int_hitachi`, [hitachi-protocols.md](hitachi-protocols.md).
- **airCloud Pro** is for buildings and isn't supported.

**No account and no unit has been tried.** What follows was read from other people's clients, their issues and their tests ([Sources](#sources)), and only the hosts' TLS was checked first-hand. The bridge is therefore built to explain itself in the log and to correct itself, and reports from people with these units decide what is right ([What testers should report](#what-testers-should-report)).

Marking used below: **seen** = a source reports the service's own answer; **read** = taken from a client's code or notes; **checked** = verified here; **inferred** = concluded, not stated anywhere; **unknown** = needs an account or a unit.

## In the bridge

| | |
|---|---|
| Integration id | `aircloud` |
| Brand / app line | Hitachi airCloud Go / airCloud Go, 白くまくんアプリ |
| Protocol shown | airCloud |
| Account | Email address, or mobile number with its country code (`user_label` `email_phone`), and password. Accounts made with Google, Apple or LINE have no password here and can't be used |
| Password | Not kept (`token_only`): the session goes on by renewing its tokens ([Renewal](#renewal)) |
| Bridges | Full only (TLS) |
| Unit ID | `aircloud:<vendorThingId>` in lower case, for example `aircloud:jch-0011aabb`; one longer than 38 characters is cut and ends in a hash of the whole |
| Kind | `climate` for room air conditioners. Packaged air conditioners, hot-water heat pumps and units without a `vendorThingId` are listed as unsupported |
| `keeps_tls` | false: the push channel isn't used, and each job closes its connection |
| Status | Each home's list every 120 s, shared by its units |
| Not shown | Humidity (the service reports a target, not the room's), outdoor temperature, energy |

**One integration for both clouds.** Paths, headers and bodies are the same on both, and people needn't know that there are two: the bridge finds out at sign-in ([Which cloud](#which-cloud)). The cost is that one bridge can't use a Japanese and a global account together.

## Hosts

| | Japan | Everywhere else |
|---|---|---|
| App | 白くまくんアプリ | airCloud Go |
| REST | `https://api-kuma.aircloudhome.com` | `https://api-global-prod.aircloudhome.com` |
| Push (not used) | Not named by any source | `notification-global-prod.aircloudhome.com` |
| In the account document (`cloud`) | `japan` | `global` |

**TLS** (checked on 2026-12-22 with handshakes only, no request sent; both REST hosts behave the same):

- TLS 1.2 only, ECDHE-RSA with AES-GCM, on P-256 or P-384 and not X25519. ESP-IDF 6.0.2 offers all of that by default.
- The certificate is `*.aircloudhome.com`, from Amazon Root CA 1, sent cross-signed by Starfield Services Root G2. Both roots are in ESP-IDF's common bundle. Certificate checks stay on.
- A handshake from the bridge itself works with both hosts (ESP32-S3, 2026-12-22).

## Requests

Every request carries what the vendor's Android app sends:

```text
Accept: application/json
Content-Type: application/json; charset=UTF-8
User-Agent: okhttp/4.9.1
Authorization: Bearer <access token>        (after sign-in)
```

**The User-Agent is a gate.** Without these headers the service answers HTTP 403 `{"error":"FORBIDDEN","message":"Access Denied"}` even to a good token (seen, global). It can change what it accepts: in February 2026 one client stopped working for everybody until it sent another User-Agent.

So a 403 can mean two things, and renewing the token fixes only one of them. The bridge takes a 403 for the gate unless the answer names a reason of the service's own (`errorState`, `stackTrace`, `type`, or an `error` other than "Forbidden"). A gate's 403 says nothing about the session: no token is touched, and the lists wait 10 minutes.

Requests are at least 500 ms apart. An answer over 32 KB is an error and not a shorter list (a unit takes about 0.7 KB). Free text in answers (`message`) isn't logged, since it may name the account.

## Sign-in

`POST /iam/auth/sign-in`:

```json
{"email": "<email>", "password": "<password>"}
```

or, for an account made with a mobile number:

```json
{"mobileNumber": "+<country code><number>", "password": "<password>"}
```

What has no `@` is taken as a number: spaces, dashes, dots and brackets are dropped, and a leading `00` becomes `+`. A number without a country code is refused by the bridge, with the reason in the log. The password goes out exactly as typed.

The answer, HTTP 200 (read):

```json
{"token": "<JWT>", "refreshToken": "<JWT>", "newUser": true, "errorState": "NONE",
 "access_token_expires_in": 1209600000, "refresh_token_expires_in": 7776000000}
```

The lifetimes are in **milliseconds**: 14 days for the access token, 90 days for the refresh token. `newUser` is `true` for old accounts as well. The bridge takes a pair only when both tokens are there and fit a request header (3500 characters; their real length is unknown and logged), and reads the times from the tokens themselves, which are JWTs, before trusting the answer's.

### Refusals

| Answer | Meaning | The bridge says |
|---|---|---|
| 401 `UNKNOWN_USER_OR_PASSWORD` (seen), `UNKNOWN_USER` and others (read) | Wrong login, **or the other cloud's account**: the answer is the same | Wrong password, if both clouds say so |
| 423 `SOFT_LOCK` (seen), any state with `LOCK` (read) | Locked after a few failed sign-ins. The right password is refused too, and more tries prolong it | Locked for now (`KB_ACCOUNT_LOCKED`) |
| 429 | Too many sign-ins (read) | The same |
| `USER_NOT_VERIFIED` (read) | The address or number isn't confirmed yet | Wrong password; the log says why |
| 403 without a reason | The gate | Failed, not a wrong password |
| 5xx, no answer, an answer without tokens | | Failed, not a wrong password |

How many failures lock an account, and for how long, is unknown. The bridge sends the password only when the person signs in, once to each cloud at most, and never by itself.

### Which cloud

An account exists in one cloud only. Other clients ask for the region, and their users took the wrong one for a wrong password. The bridge asks both clouds instead: the global one first, or the one stored from the last sign-in, and the other one unless the first accepts. On the other cloud the account doesn't exist, so the try there shouldn't add to a lock (inferred).

When neither accepts, the more telling answer wins: locked, then not confirmed, then too many tries, then the gate, then unreachable. "Wrong password" is said only when both clouds say so. If the first cloud takes more than 18 s to fail, the other isn't asked, which counts as unreachable.

The same email address and password in both clouds always gives the first one asked.

### Renewal

`POST /iam/auth/refresh-token` without a body, with

```text
Authorization: Bearer <refresh token>
isRefreshToken: true
```

The answer has the form of the sign-in's, with a new `token` **and** a new `refreshToken`, but no `refresh_token_expires_in` (read). Whether the old refresh token still works afterwards is unknown, so the bridge assumes that it doesn't: it **stores the new pair before using it**, and sends the renewal on a connection of its own, where it needn't be sent twice.

**When.** At half the access token's life, about every 7 days, so that a bridge switched off for a while still holds a young refresh token. After a start, the first request renews when half the life is over, as soon as the clock is set. The clients disagree on this point: some renew just before the end, others every five minutes. No source says that the service requires the latter, and one client runs on both clouds without it.

**What the answer means.** The refresh token is the only way back without the person, so it goes only when the service itself refuses it:

| Answer to a renewal | The bridge |
|---|---|
| New pair | Stores it, then uses it |
| 401, or a 403 that names a reason | The session is over. The refresh token is dropped, the account asks for a new sign-in, and nothing is retried. An access token that still has time left is used until it is refused |
| The gate's 403, 429, 5xx, any other 4xx, an unreadable or missing answer | Keeps both tokens and tries again after 1, 5, 15, then every 60 minutes. The old access token serves meanwhile. Once there is none left and three tries in a row have failed, the account shows an error; the tries go on |

A request refused with 401, or with a 403 that names a reason, renews once and is repeated once, at most every 10 minutes.

**A bridge that is off for longer than the refresh token lives (90 days) asks the person to sign in again.** So does a bridge restored from a settings backup, which leaves tokens out. An account without units makes no requests and isn't renewed either.

**Not verified:** whether a renewal gives the refresh token another full 90 days, or whether all of them end 90 days after the sign-in. The log line of every sign-in and renewal gives the days the refresh token has left, by its own `exp`: if that number falls from one renewal to the next, the person has to sign in every 90 days.

**The token document** (`t_aircloud`, left out of backups) holds `access`, `refresh` and `renew_at` (Unix time). The account document holds the user and `cloud`.

Whether the bridge signs the phone out is unknown. Nobody reports it: one source runs three clients on one account next to the app.

## Families

Units belong to a family (a home). An account can be in several: its own, and others shared with it. An invited account has an empty family of its own beside the shared one, so an empty family is normal.

`GET /iam/family-account/v2/groups` (read; both clouds):

```json
{"message": "", "result": [{"familyId": 100001, "familyName": "My Home", "role": {"name": "OWNER"}}]}
```

The bridge reads it at discovery and once an hour, and takes up to eight families. The profile (`/iam/user/v2/who-am-i`) names one family only and misses shared ones.

## Units

`GET /rac/ownership/groups/{familyId}/idu-list` answers an array with every unit of the family and its state (seen on both clouds):

```json
[{"userId": "000000", "serialNumber": "XXXX-XXXX-XXXX", "model": "HITACHI", "id": 10001,
  "vendorThingId": "JCH-xxxxxxxx", "name": "Living Room", "roomTemperature": 21.5, "mode": "HEATING",
  "iduTemperature": 21.0, "humidity": 50, "power": "ON", "relativeTemperature": 0.0, "fanSpeed": "AUTO",
  "fanSwing": "AUTO", "racTypeId": 6, "criticalError": false, "online": true}]
```

| Field | Meaning |
|---|---|
| `vendorThingId` | `JCH-` and 8 hex digits, part of the module's MAC address. The unit's id on the bridge: it comes from the hardware, so it should survive another account or family (inferred) |
| `id` | The cloud's own number, used in commands. It may change when a unit is paired again (unknown), so the bridge looks it up in the latest list every time and stores it nowhere |
| `model`, `serialNumber` | The maker, and usually a masked text. Useless as identity |
| `power` | `ON`, `OFF` |
| `mode` | `COOLING`, `HEATING`, `DRY`, `FAN`, `AUTO`; in Japan also `DRY_COOL` (涼快). `UNKNOWN` is reported at times |
| `iduTemperature` | The target, °C. **In `AUTO` it is an offset** ([Automatic mode](#automatic-mode)). 0 in modes without a target |
| `relativeTemperature` | The same offset in `AUTO`, 0 elsewhere. May be absent |
| `roomTemperature` | °C. May be absent; odd values occur (42 °C in one report). The bridge drops what is outside −50 to 80 |
| `humidity` | The **target** humidity on units that have one, not a measurement. 2147483647 means none |
| `fanSpeed` | `AUTO`, `LV1` (quiet) to `LV5`; also `LV6`, `LVA` (a low automatic step) and `NOWIND` |
| `fanSwing` | `OFF`, `VERTICAL`, `HORIZONTAL`, `BOTH`, `AUTO` |
| `online` | Whether the cloud reaches the unit. An offline unit stays in the list with its last state |
| `racTypeId` | The model's number |
| `criticalError` | A fault. No code comes with it; the bridge logs that there is one |

**Fields that may be missing.** On the push channel the same units also carry `cloudId`, the key to [what a model can do](#capabilities), and `SysType`, the kind of device (1 room air conditioner, 2 packaged, 3 hot-water heat pump). Whether the list has them is unknown, so both are optional, `modelTypeId` is read for `racTypeId`, and the bridge logs the names of a unit's fields once per start. Without `SysType`, a unit with `boost` or `boostTemperature` counts as a heat pump, one with `iduIndexPosition` or `indexPosition` as packaged, and any other as a room air conditioner.

**Fahrenheit.** The app's profile has a temperature unit. Whether the list and the commands stay in °C for an account set to °F is unknown; the bridge takes every value as °C.

### Reading

- **Every 120 s per family** (`AG_LIST_EVERY_S`), one request for all its units. The units' own poll runs every 60 s and takes the shared list while it is young enough. Other clients read every 5 minutes, the fastest every minute. The limit is unknown.
- **After HTTP 429** (but see `command_in_progress` [below](#answers)): a pause of `Retry-After`, kept between 1 and 30 minutes, or 5 minutes without it; then every 4 and at most every 5 minutes, until an hour has passed without another. Units keep their state meanwhile, and commands still go out.
- **After another failure**: the next request about a minute later, 10 minutes after a 403.
- **A unit missing from the lists** gets an error ("No longer on this airCloud Go account"), and all families are read again for it every 10 minutes at most.

### Mapping

- `DRY_COOL` shows as dry, `LVA` as automatic, `NOWIND` as quiet, and `UNKNOWN` as the last mode seen. `LV2` is level 1.
- A louver on `AUTO` shows as swinging in every direction the unit has, so that it can be switched off. Whether the louver swings then or holds a position is disputed.
- **Showing isn't sending.** The words as reported are kept, and a command replaces only what the person changed. Changing the target of a unit in `DRY_COOL` doesn't turn it to `DRY`.

### Automatic mode

In `AUTO` a unit has no target but an offset, usually −3 to +3 °C in steps of 0.5, from a temperature it chooses itself. Clients of both clouds agree that the offset is in `iduTemperature`, with `relativeTemperature` repeating it. What it counts from is disputed:

| Source | Offset from |
|---|---|
| aircloud_ha, an earlier version, global | 25 °C; that unit's app shows 22 to 28 |
| aircloud_ha today | `referenceTemperature` of the model's capabilities, when `temperatureSetting` is `RELATIVE` |
| my_homebridge, Japan | Shown around 25 °C, "matching the Hitachi remote" |
| kurashio, Japan | The room's temperature |

One unit had no temperature at all in `AUTO`, and another model a fixed 24 °C. The bridge does this:

| Case | Shown target | Sent when it changes |
|---|---|---|
| The model says `RELATIVE`, with a reference | Reference + offset | The offset, fitted to the model's range |
| The model says `ABSOLUTE` | `iduTemperature` | `iduTemperature` |
| The model has no temperature in `AUTO` | None | Nothing |
| Nothing known, a value within ±5 | None: showing 25 °C + offset would be a guess | Nothing; the offset is repeated |
| Nothing known, a value of 10 or more | That value | `iduTemperature` |

**The number never crosses modes.** An offset of 2 sent as a cooling target would become the lowest temperature. Leaving `AUTO` takes the new mode's last target, or its default (26 °C for cooling and 22 °C for heating without one); entering it starts from no offset, or from the one it had before.

## Capabilities

`POST /rac/model-wise/rac-configuration` with an array of cloud ids answers one entry per model (read, global):

```json
[{"cloudId": "155_RAK-50RPE", "swing": {"VERTICAL": true, "HORIZONTAL": false},
  "racOperationModes": [{"mode": "COOLING",
    "enableSettings": {"temperature": true, "humidity": false, "fan": true, "swing": true},
    "enableFanSpeed": {"AUTO": true, "LV1": true, "LV2": true}, "defaultFanSpeed": {"AUTO": true},
    "minTemperature": 16.0, "maxTemperature": 30.0, "defaultTemperature": 27.0,
    "temperatureSetting": "ABSOLUTE", "referenceTemperature": 0.0, "temperatureSettingPitchType": 0.5,
    "defaultHumidity": 0}]}]
```

- `cloudId` is `<racTypeId>_<model>`; the model can be empty. The bridge shows the part after `_` as the model.
- A mode the unit doesn't have has no entry. A key missing from `enableSettings` counts as on, humidity as off.
- With `RELATIVE`, the three temperatures are offsets from `referenceTemperature`.
- `temperatureSettingPitchType` is the step, 0.5 or 1.

**Finding the `cloudId`:** from the unit's list entry; otherwise `GET /rac/ownership/groups/cloudIds/{familyId}`, whose answer nobody describes. The bridge takes any text in it that starts with the unit's `racTypeId` and `_`, and none when there are several. Neither request is known to work in Japan.

**Without capabilities** the bridge offers every mode, 16 to 32 °C in steps of 0.5, automatic fan and five steps, and the vertical louver. The horizontal one appears once the unit has reported it. The unit's reports then correct this (a target of 0 in dry mode means that it has none there), and so do its refusals ([below](#after-a-refusal)). It asks again after 6 hours, or 10 minutes when the network failed.

**Why fixed defaults don't do**, from one unit's report:

| Mode | Temperature | Fan |
|---|---|---|
| Cooling | 16–30, default 27 | Automatic, 1–5 |
| Dry | None | Step 1 only |
| Fan | None | 1–5, **no automatic** |
| Automatic | None | Automatic, 1–5 |

## Commands

A command is the unit's **whole state**, `PUT /rac/basic-idu-control/<path>/{id}?familyId={familyId}`. Two paths are in use, with these bodies:

| | `general-control-command-status` | `general-control-command` |
|---|---|---|
| Body | The seven fields below, all of them; `humidity` is a **string** | Without `humidity` and `relativeTemperature` |
| Answer | `{"commandId": "…", "status": "DONE"}`: the unit has done it | `{"commandId": "…", "thingId": "…"}`: accepted |
| Refusal | 400 with a reason in `stackTrace` | 400, often without a body |
| Offset in `AUTO` | In `relativeTemperature` | In `iduTemperature` |

```json
{"power": "ON", "mode": "COOLING", "fanSpeed": "AUTO", "fanSwing": "OFF", "humidity": "0",
 "iduTemperature": 24.5, "relativeTemperature": 0.0}
```

The bridge uses the first: both clouds have been seen to take it, and its refusals say what is wrong. It changes to the short one after a 404, a 405 or a 400 without a reason, and keeps to the path that worked until it restarts.

**Because a command carries everything**, one built on an old list would undo what somebody changed with the remote since. So the bridge reads the list first when it is older than 30 s, on the same connection.

### Every value must fit the mode

This holds even for a command that switches the unit off (seen, on the unit of the table above, in `DRY`):

| Sent | Answer |
|---|---|
| 20 °C, fan `AUTO` | 400 `INVALID_IDU_TEMPERATURE` |
| 0 °C, fan `AUTO` | 400 `INVALID_FAN_SPEED` |
| 0 °C, fan `LV1` | 200 `DONE` |

So a wrong guess can make a unit impossible to switch off. The bridge fits every value to the mode first: 0 where the mode has no temperature, the nearest fan step the mode has, only the louver directions the unit has, humidity `"0"` or the mode's default. `UNKNOWN` is never sent.

### Answers

| Answer | The bridge |
|---|---|
| 2xx | Done |
| 429 with `command_in_progress` | This unit is still busy with the command before: again after 1, 1.5, 2.5 and 3 s. It says nothing about the account's limit |
| Other 429 | The command fails |
| 400 with a reason | [Changes the value it names](#after-a-refusal) |
| 400 without one, 404, 405 | The other path, once |
| 401 | Renews the token, repeats once |
| Anything else | The command fails, with the status and the reason on the unit page |

### After a refusal

The bridge changes the one value the reason names, to the next in this list that it hasn't tried, and sends again, at most eight times and for 20 s:

| Reason names | Next tries |
|---|---|
| The temperature, cooling or heating | The nearest end of the range (30 °C at most without capabilities), whole degrees, the mode's default |
| The temperature, dry or fan | 0, then the mode's default |
| The temperature, automatic | Beside an offset: 0, then the reference + offset. Without one: 0, then the default |
| The fan speed | The mode's default, `LV1`, `AUTO` |
| The humidity | `"0"`, or the mode's default (50 without one) if that was `"0"`; once |
| The louver | For `AUTO`, the unit's own directions; then `OFF` |
| The mode | `DRY` for `DRY_COOL`, which one source says can't be commanded; no other mode is ever replaced |

- **The power never changes**, and a target the person named isn't replaced by another temperature, only fitted to its limits: when nothing fits, the command fails.
- What worked is remembered per unit and mode until the bridge restarts, so it is found once. Each step is logged: that is the line testers should send.

### The list lags

After a command the list shows the old values for 15 to 30 s (seen). Every value a command changed stays as sent until a list read later agrees, or until 45 s have passed; then the list has the last word. The unit is polled every 15 s meanwhile.

One report from Brazil: some units needed a whole-numbered `iduTemperature` and an extra `adjustSwing` field to switch off. The bridge doesn't do this.

## Not used

**Energy.** `POST /rac/energy-consumptions/summary/v3` gives kWh per day and unit once the person has turned on "Energy Cost" in the app. On multi-split systems the numbers look like shares of the outdoor unit's use, with nothing to tell such systems apart, and its request limit is the tightest one known. `caps.energy` promises a unit's own meter, so it is left out.

**Push.** A WebSocket (STOMP) sends the units of a family when they change. It would hold one of the bridge's TLS connections all the time, its Japanese address is unknown, and the clients that use it reopen it all the time. What it would add is changes from the remote sooner.

**Local control.** There is none that a bridge can use. The unit's Wi-Fi module talks to Hitachi's cloud only, and its own hotspot serves only for setup. aircloud_ha describes replacement firmware for the module, which means opening the unit and soldering; a unit changed that way is an ESPHome device and no longer needs this integration.

**Never sent:** cleaning cycles (`/rac/clean/…`), `switch-on-off`, starting or stopping a whole home (`/rac/manage-idu/…`), energy settings, schedules, holiday mode, the command paths of packaged units and heat pumps, and anything under `/iam/` but the three calls above.

## Not verified

Nothing here has run against the service. These points matter most, and only an account or a unit settles them:

- Sign-in as a whole, on either cloud; mobile numbers on the Japanese one.
- Whether a renewal extends the refresh token's 90 days, and whether it ends the old token.
- Whether the phone stays signed in.
- The tokens' length.
- Which fields the list has: `cloudId`, `SysType`, `relativeTemperature`.
- The form of the `cloudIds` answer, and whether capabilities exist in Japan.
- Whether the seven-field command works on every model, and how long `DONE` takes.
- What the offset of automatic mode counts from, and what a louver on `AUTO` does.
- The request limits, and how long a lock lasts.
- Accounts set to °F.

## What testers should report

1. The app and the country, the indoor unit's model, and whether several indoor units share an outdoor unit.
2. Whether the phone stays signed in.
3. The log lines after the sign-in: which cloud took it, the days the refresh token has left, the unit's fields, and whether capabilities were found. A week later, the days left again.
4. Each mode: on, off, and changing between them; the temperature the app and the bridge show in automatic mode.
5. The fan steps the app offers against the bridge's, and what the louver does when the app shows it as automatic.
6. How long a change made on the remote takes to show.
7. Any line with "refused; trying".
8. Whether the app is set to Fahrenheit, and which temperatures the bridge then shows.

## Sources

Facts only; no code was taken from any of them.

- [nogic1008/ha_aircloudhome](https://github.com/nogic1008/ha_aircloudhome) (MIT): a Home Assistant integration for both clouds, with a description of the REST calls. Its issues are the source for the gate, the lock and the two clouds' equal refusals.
- [svmironov/aircloud_ha](https://github.com/svmironov/aircloud_ha) (MIT): a Home Assistant integration for the global cloud: capabilities, the seven-field command, energy, push. Its issue 69 is the unit whose modes are listed above.
- [amaumene/my_homebridge](https://github.com/amaumene/my_homebridge) (MIT) and [guchi-apps/kurashio](https://github.com/guchi-apps/kurashio): the Japanese cloud, the latter's commands checked on a unit.
- [Subham12R/airbar](https://github.com/Subham12R/airbar) (MIT), [ttwrpz/kaze](https://github.com/ttwrpz/kaze) (MIT), [ylemoigne/aircloudy](https://github.com/ylemoigne/aircloudy), [gboulvin/gladys-hitachi-aircloud-yutaki](https://github.com/gboulvin/gladys-hitachi-aircloud-yutaki) and [lb544/ha-aircloud](https://github.com/lb544/ha-aircloud): the global cloud.
