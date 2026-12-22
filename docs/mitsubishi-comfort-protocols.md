# Mitsubishi Comfort and kumo cloud protocols

Mitsubishi Electric air conditioners sold in the United States and Canada get their Wi-Fi from a kumo adapter (PAC-USWHS002-WF-1 or -2, or one built into the unit). The app is **Mitsubishi Comfort** in the United States and **kumo cloud** (in the App Store "Kumo Cloud Canada") in Canada. One adapter, two clouds, one local interface:

| Path | Who has it | Reached | What it needs |
|---|---|---|---|
| [Comfort](#part-1-the-united-states) | Accounts of the Comfort app | Cloud | The app's email and password |
| [kumo cloud](#part-2-canada) | Accounts of the Canadian app | Cloud | The app's email and password |
| [Local interface](#part-3-the-local-interface) | Every PAC-USWHS002 | Plain HTTP on the home network | Two secrets of the unit, which only a cloud hands out |

This page is the spec of the `kumo` integration (`components/kb_int_kumo`). It was put together from open-source clients and what their users reported (see [References](#references)). The integration ran only against stand-ins: no account was signed in to and no unit was reached. Reports from people with these units help (see [Not verified](#not-verified)).

Marking used below: **seen** = a reference shows it on a real account or unit; **inferred** = concluded, not seen; **unknown** = needs an account or a unit.

Units sold elsewhere have other adapters and other clouds: see [mitsubishi-electric-protocols.md](mitsubishi-electric-protocols.md).

## In the bridge

| | |
|---|---|
| Integration id | `kumo` |
| Brand | Mitsubishi Electric US/Canada |
| Account | Email and password, and the country (`regions` `US,CA`): the two services know nothing of each other's accounts |
| Protocol shown | `Kumo` on the network, `Comfort` or `kumo cloud` through the cloud |
| Bridges | Full only (TLS) |
| Unit ID | `kumo:<adapter serial>` in lower case, on every path. One that is too long for `KB_ID_LEN` is cut and ends in a hash of the whole |
| Kind | `climate`. A kumo station (a controller for other makers' equipment) is listed as unsupported |
| `keeps_tls` | false: readings are asked for, and the connection closes in between |
| Units | 24 of an account at most (`CONFIG_KB_INT_KUMO_MAX_UNITS`) |

**One integration for both countries.** The adapter, its local interface, the words for modes and fan speeds and the rules for commands are the same; only the cloud differs. The country decides which service is asked, so a wrong choice looks like a wrong password. The sign-in tip names both apps.

**The password is kept**, for both countries. Canada has nothing that would renew a session. In the United States a refresh token does, but the chain ends when the bridge is off for a month or the service ends it, and only the password starts a new one.

### Which way to a unit

The local network comes first, as everywhere on the bridge, but few people can have it:

| Person | Local secrets today |
|---|---|
| United States, units registered in the Comfort app | **None, by any known call** |
| United States, units registered in the old Kumo Cloud app, before Comfort | Usually, from the older service: a frozen copy, which may be out of date for a unit |
| Canada | Yes, with the ordinary sign-in |

The Comfort service gave the secrets until the end of July 2026 and then stopped, for every client. Those handed out earlier still work and can't be fetched again. So:

- The bridge keeps a unit's pair in the unit's own configuration. One the unit has answered to is replaced only when the adapter has refused it in five polls in a row and the account has another.
- **The older service is asked once, at a person's sign-in with a US account**, for the local secrets of the units the account lists. The log says so, and what came of it. Its answers to an account it doesn't know differ from report to report (HTTP 500, or 200 with `null`, which is also its answer to a wrong password), so they never count as a refusal and never fail the sign-in.
- **The address is entered by hand** ("Enter IP Address"). Nothing announces an adapter: no broadcast, mDNS or SSDP is known. An unsigned request tells whether a kumo adapter is at an address. Which unit it is follows from its MAC address, read from the network stack after that request, and otherwise from trying the local secrets the bridge knows: only the right pair gets an answer.
- A unit with an address and a pair is asked on the network every 30 seconds. After three failed polls in a row it goes through the cloud, and the network is tried again every five minutes; after refusals every 30 minutes. A command that fails on the network goes through the cloud at once, after a fresh reading there unless it switches the unit on or off itself. All values are absolute, so one that arrived twice does no harm.
- Neither the ID nor what a unit offers depends on the path.
- **After a sign-out** a unit whose pair was proved on the network stays and works locally. Every other unit is removed with the account.

The probe's answers:

| The adapter | Shown |
|---|---|
| Takes a known pair, or has the MAC address of a known unit and doesn't refuse its pair | A unit ready to add; one already added moves to the address at its next poll |
| Has the MAC address of a unit of the account that has no pair, or refuses it | That unit, through the cloud |
| Isn't recognised, signed out | "Sign in": the account can tell which unit it is |
| Isn't recognised, signed in | Unsupported (`not_on_account`) |

### A unit that is off gets nothing without a mode

On the local interface **any value written to a unit that is off switches it on**: a setpoint that followed an "off" by a moment started a unit again (seen). The US service refuses such a setpoint (HTTP 400 `modeRequiredWhenDeviceOff`); what Canada does is unknown. The bridge follows one rule on all three paths:

- What is asked of a unit that is off is kept, shown, and sent together with the next power-on.
- A command without a power switch rests on whether the unit is on. When the last reading is older than ten seconds, the unit is read first.
- A power-on always names the mode: the one the unit was last seen in (kept over a restart), else the one the cloud reports as the previous one, else auto when the unit has it.
- A unit that turns out to be off when the service refuses a value keeps the value instead.

Between that reading and the command a remote control can still switch the unit off. The window is a few seconds, and no interface has a conditional write to close it.

### Auto

In auto a unit heats below `spHeat` and cools above `spCool`, and keeps at least 1.5 °C between them. HomeKit, Matter and MQTT get one target:

- Shown: the middle of the band.
- Set: the band moves so that its middle is the target, and keeps its width, 1.5 °C at least. When the unit comes from another mode the band is 2 °C wide, since the two setpoints then belong to two modes. Both ends stay inside the range the unit has for auto.
- Entering auto always sends both setpoints. With the mode alone, the unit overwrites its heating setpoint.

### Temperatures

Everything on the wire is Celsius in steps of 0.5; the US service refuses anything else. The apps show Fahrenheit through a table of Mitsubishi's own, so 64 to 66 and 69 to 72 °F can read one degree apart between the app and Apple Home. The bridge uses plain Celsius.

### Fan and vane

| Fan speeds of the unit | Words, slowest first |
|---|---|
| 5 | `superQuiet`, `quiet`, `low`, `powerful`, `superPowerful` |
| 4 | `quiet`, `low`, `powerful`, `superPowerful` |
| 3 | `quiet`, `low`, `powerful` |

- For units with three speeds the references disagree: [pykumo](https://github.com/dlarrick/pykumo/blob/e756fd2/pykumo/py_kumo.py#L410-L417) offers all five and says that units take them, while [homebridge-mitsubishi-comfort](https://github.com/burtherman/homebridge-mitsubishi-comfort) tried the outer two on two such units and got the nearest of the three. The bridge offers three, which is right either way. A report may name any of the five.
- The words for a unit with four speeds are unknown; the row above is a guess.
- The vane has one axis: `vertical`, `midvertical`, `midpoint`, `midhorizontal`, `horizontal` (lowest to highest), `auto`, and `swing` when the unit has it. The bridge offers swing on and off, and goes back to the last fixed position.

### Humidity and room temperature

With a wireless sensor (PAC-USWHS003-TH-1) or a wall thermostat (MHK2) paired to the unit, the room temperature is theirs, and there is a humidity as well. On the network the bridge reads it every five minutes from whichever answers. No interface reports energy or power.

## Part 1: The United States

`https://app-prod.kumocloud.com`, JSON both ways. Every request carries `x-app-version` (`3.2.4` here; 3.0.3 and 3.6.0 work too) and `Accept: application/json, text/plain, */*`; all but the sign-in and the renewal carry `Authorization: Bearer <access token>`.

| Call | Use |
|---|---|
| `POST /v3/login` `{"username", "password", "appVersion"}` | → `{…, "token": {"access", "refresh"}}` |
| `POST /v3/refresh` `{"refresh"}` | → `{"access", "refresh"}`; the old refresh token is dead from then on |
| `GET /v3/sites/` | `[{"id", "name", …}]` |
| `GET /v3/sites/{site}/zones` | `[{"name", "adapter": {"deviceSerial", "isHeadless", "isSimulator", …}, …}]`. The zone's name is the unit's |
| `GET /v3/devices/{serial}` | The state |
| `GET /v3/devices/{serial}/profile` | What the unit can do: a list with one object |
| `GET /v3/devices/{serial}/status` | `mac`, `firmwareVersion`, `minSetPoint`, `maxSetPoint`. No `cryptoSerial` any more |
| `POST /v3/devices/send-command` `{"deviceSerial", "commands": {…}}` | → HTTP 200 `{"devices": ["<serial>"]}` |

### Sign-in and tokens

- An access token lasts about 20 minutes, a refresh token about a month. Both are JWTs with `iat` and `exp`; the bridge counts the difference from the moment the token arrived, which needs no clock. It renews five minutes early or on an HTTP 401, and repeats the request once.
- A refusal is HTTP 400, 401 or 403, with `{"error":"usernameOrPasswordIncorrect"}` (seen). **The right password gets the same answer after a few quick sign-ins**; waiting 15 to 30 minutes helps (seen). The two can't be told apart, so:
  - a person's first refusal reads as a wrong password. After the second within 15 minutes the page says to wait, and the bridge asks nothing until 15 minutes have passed;
  - a stored password that is refused is tried again after 30 minutes, 2 hours, 6 hours, and then once a day. The count and the time of the next try are stored, so restarts don't add tries. The account shows an error from the second refusal on.
- HTTP 5xx isn't a refusal. An account of the other country gets HTTP 500.
- Signing in doesn't sign the phone out (seen).

### State

| Field | Meaning |
|---|---|
| `power` | 0 is off, whatever the mode |
| `operationMode` | `off`, `cool`, `heat`, `dry`, `vent` (fan only), `auto`, `autoCool`, `autoHeat`. The last two are auto while it cools or heats: only reported |
| `previousOperationMode` | The mode before |
| `spCool`, `spHeat`, `roomTemp`, `humidity` | °C and %; `humidity` null without a sensor |
| `fanSpeed`, `airDirection` | See [Fan and vane](#fan-and-vane) |
| `connected` | The service's opinion of the adapter's connection. Can be wrong |
| `realValues` | The setpoints the unit itself last reported, only while they differ from the requested ones |
| `modelNumber` | The indoor unit's model |
| `updatedAt` | When the record last changed |

- **A stand-in record.** While an adapter reconnects, the service answers with `operationMode`, `fanSpeed` and `airDirection` all `"unset"` and a `roomTemp` of 0 (seen). The bridge keeps the last reading, and calls the unit unreachable after more than five in a row.
- **A unit that isn't there** can go on looking connected, and commands to it are answered with HTTP 200 (seen). Two commands in a row that never show in a reading, each given a minute, make the bridge call the unit unreachable until something in its readings changes.
- **After a local command** the service's record can be minutes behind. For five minutes the bridge ignores one that is older than the command.

### Capabilities

From the profile: `numberOfFanSpeeds`, `hasFanSpeedAuto`, `hasVaneSwing`, `hasModeDry`, `hasModeHeat`, `hasModeVent`, `usesSetPointInDryMode`, and `minimumSetPoints` and `maximumSetPoints` with the keys `cool`, `heat` and `auto`. There is no flag for auto: a unit has it when its ranges do. The person can narrow the cooling minimum and the heating maximum in the app (`minSetPoint`, `maxSetPoint`), so both are read again every six hours. Dry uses `spCool`.

### Commands

`operationMode`, `spCool`, `spHeat`, `fanSpeed`, `airDirection`, several at once. `operationMode: "off"` switches off, any other mode switches on. The answer means "queued" and nothing more; the next reading shows the new values after 2 to 6 seconds. A schedule set in the app can override a command at its next event (inferred).

### Limits

Replies carry `x-ratelimit-limit: 50`, which one reference reads as 50 a minute. Whether that counts by account or by address is unknown, so the bridge leaves room for the phone:

- One task makes every request, half a second apart: at most 30 a minute, however many units there are. Reads stop at 25, so a command always has room.
- Every unit is read about once a minute, the units that are due in one round over one connection. The round takes a TLS slot and gives it back afterwards.
- After an HTTP 429 the bridge waits for `Retry-After`, at least a minute.

The service also has a push channel (Socket.IO). It would show changes made elsewhere within a second, and hold a TLS connection open for good. Not used.

### The older service

`POST https://geo-c.kumocloud.com/login`, the sign-in the US used before Comfort. Request and reply are those of [Canada](#sign-in). For the units the account lists, the bridge takes `mac`, `password`, `cryptoSerial` and what the unit can do from it, matched by `serial`. When Comfort's own list couldn't be read, it takes the units themselves from it.

## Part 2: Canada

`https://mesca-prod.kumocloud.com`. Every call is a `POST` with JSON, and the token goes in the body.

### Sign-in

`POST /login/v2` with `{"username", "password", "appVersion": "2.2.0"}` → a list of five:

| Index | Content |
|---|---|
| 0 | `{"token", …}` |
| 2 | A tree: `{"children": […], "zoneTable": {"<serial>": {unit}}, …}`. Units are in the `zoneTable` of any node, at any depth |
| 1, 3, 4 | Not used |

- **Refused:** HTTP 401 or 403, or HTTP 200 with the body `null`. HTTP 5xx is no refusal.
- The server is known to refuse a first sign-in that works when repeated, even from its own app (seen). The bridge asks a second time before it believes a refusal.
- **The reply is large:** about 11 KB for each unit, most of it schedules. `kumo_tree.c` reads it as it arrives and keeps what it needs of each unit, whatever the order of the keys.
- How long the token lasts isn't documented. The bridge signs in again after 20 hours or when the token is refused, and at most every ten minutes. This reply is also the only list of the units.

A unit's record: `serial`, `label` (the name), `mac`, `password`, `cryptoSerial`, `unitType` (`headless` is a kumo station), `autoModeEnabled`, `minCoolSetpoint`, `maxHeatSetpoint`, `firmwareVersion`, and `reportedProfile` with `fan_speed_stages`, `has_auto_fan_speed`, `has_swing_direction`, `has_dry_function`, `has_heat_function`, `has_ventilation_function`, `display_setting_temp_of_dry` and the ranges `minimum_`/`maximum_` + `cool_or_dry_temp`, `heat_temp`, `auto_temp`. Auto is offered when `autoModeEnabled` is true; its range alone proves nothing here.

### State

`POST /getDeviceUpdates` with `["<token>", ["<serial>"]]` → the status at `[2][0][0]`:

| Field | Meaning |
|---|---|
| `power` | 0 or 1 |
| `operation_mode` | 1 heat, 2 dry, 3 cool, 7 fan only, 8 auto, 16 off, 33 auto heating, 35 auto cooling |
| `sp_cool`, `sp_heat`, `room_temp` | °C |
| `fan_speed` | 0 auto, 1 `superQuiet`, 2 `quiet`, 3 `low`, 5 `powerful`, 6 `superPowerful` |
| `air_direction` | 0 auto, 1 to 5 fixed, 7 swing. That 1 is the highest is inferred |
| `seconds_since_contact` | Unreachable from 900 |

There is no previous mode here. A refused token is HTTP 401 or 403, or a body of `[false]` or `null`; the bridge signs in again and repeats once.

### Commands

`POST /sendDeviceCommands/v2` with `["<token>", {"<serial>": {…}}]` → `[true, …]`. Keys as in the United States, with the numbers above for values. Off is `{"power": 0, "operationMode": 16}`, on `{"power": 1, "operationMode": n}`. Only sign-in, state and the heating setpoint were seen on a Canadian unit; the other commands come from clients of the time when the US used the same service.

The US service moved on when its app was renamed. Canada may follow.

## Part 3: The local interface

`PUT http://<address>/api?m=<token>` with a JSON body `{"c": {…}}`. An empty object asks for a node, a filled one sets values. The answer has the same shape under `r`, or is `{"_api_error": "…"}`; both are HTTP 200.

### Token

`W` is the constant `44c73283b498d432ff25f5c8e06a016aef931e68f0a00ea710e36e6338fb22db`, `P` the base64-decoded `password` (30 bytes), `C` the hex-decoded `cryptoSerial` (9 bytes used), `B` the body exactly as sent. The token is the SHA-256, in lower-case hex, of these 88 bytes:

| Offset | Length | Content |
|---|---|---|
| 0 | 32 | `W` |
| 32 | 32 | SHA-256(`P` ‖ `B`) |
| 64 | 3 | `08 40 00` |
| 67 | 12 | zero |
| 79 | 1 | `C[8]` |
| 80 | 4 | `C[4..7]` |
| 84 | 4 | `C[0..3]` |

There is no clock, nonce or session: the same body always has the same token, and whoever can listen on the home network can repeat a request. The host tests hold vectors made with invented secrets.

### Nodes

| Node | Used for |
|---|---|
| `indoorUnit.status` | The state, and commands: `mode`, `spCool`, `spHeat`, `fanSpeed`, `vaneDir`, with the words of the US service. `off` is a mode; there is no `power` |
| `indoorUnit.profile` | What the unit can do, as in the United States. `hasModeAuto` may be missing |
| `adapter.status` | What the owner allows: `autoModePrevention`, `userHasModeDry`, `userHasModeHeat`, `userMinCoolSetPoint`, `userMaxHeatSetPoint`. Read hourly with the profile |
| `sensors.0`, `mhk2.status` | `humidity`, `indoorHumid` |

- Some installers set `autoModePrevention` on units that the app still offers auto for. The bridge hides auto only when the profile has no range for it either.
- Names stored in a unit can hold bytes that aren't UTF-8. The bridge cleans a reply before it parses it.
- The answer to a command can show the old values. It isn't a confirmation: the next reading is, five seconds later.

### What the adapter bears

It has little memory, seems to leak it, and takes one connection at a time.

| Answer | Meaning | The bridge |
|---|---|---|
| `device_authentication_error` | A wrong pair, **or nothing at all**: adapters refuse right requests now and then, a few times an hour (seen) | Repeats once after a second. Five polls in a row: the pair is out of date |
| `serializer_error`, `__no_memory` | Short of memory | Leaves it alone for five minutes and uses the cloud. It never restarts an adapter |
| `__set_no_such_option`, `__set_out_of_bounds` | A bad value | The command fails and isn't repeated |
| No connection, or a dropped one | Busy, or gone | Repeats once after a second |
| No answer within eight seconds | | A failed poll, not repeated. A poll's request takes 12 seconds at most with its repeat, a command 15 with the reading before it |

## Never send

- **To either cloud:** anything not named above. In particular writes to the account, sites, zones, groups, sensors or contractors, `unregister`, `config-key`, `relay-command`, `PATCH /v3/devices/{serial}`, filter resets, holds, schedules, demand-response programs, `masquerade`, `logout` and notification calls. The body `{"siteId", "deviceCommands"}`, which the app sends, opens a hold in the schedule.
- **To the adapter:** `runState` `reboot` or any other write to `adapter.*`; `roomTemp` and `tempSource`, which replace the unit's own reading and mislead it when left behind; `mhk2.hold`; `rawITPFrame` or any raw frame, which can jam the unit's port; schedules; `password`.
- **A sign-in to the other country's service.**

## TLS

Bare handshakes on 2026-12-22: the hosts named above take TLS 1.2 at most, with ECDHE-RSA-AES128-GCM-SHA256 on P-256. The chain ends in Amazon Root CA 1, which ESP-IDF's bundle has.

## Not verified

Nothing below was tried on a real account or unit by this project. What a tester can tell, with the log of the bridge at hand:

1. **United States:** does the sign-in list every unit, and do mode, target, fan and swing arrive? Does a change made in the app or with the remote show within about a minute?
2. **United States, accounts from the time of the Kumo Cloud app:** what does the log say about the older service, and does "Enter IP Address" then find the unit?
3. **Canada:** does the sign-in work the first time, does the log count local passwords for all units, and do all commands work, auto and fan only included?
4. **Any unit that is off:** does it stay off when the target or the fan is changed on the bridge?
5. **Auto:** does the app show the band around the target set on the bridge?
6. **Units with built-in Wi-Fi:** do they answer to "Enter IP Address" at all?
7. **Four fan speeds:** which speed does the app show for each of the bridge's?
8. **A schedule in the app:** does its next event undo what the bridge set?
9. **Sensors and wall thermostats:** does the humidity appear, and does the room temperature match the app's when a correction is set there?
10. How many units an account has, and whether the log ever says that the request limit is reached.

Known to be unfinished: a unit's address isn't looked for, and one that changes has to be entered again (a fixed address in the router avoids that). Until then the unit goes through the cloud.

## References

Read on 2026-12-22 for the protocol's facts; no code was taken from any of them.

- [pykumo](https://github.com/dlarrick/pykumo) and [hass-kumo](https://github.com/dlarrick/hass-kumo): the local interface and both cloud versions, and in their issues the history of the local passwords (pykumo #62 and #78, hass-kumo #232 and #248).
- [mitsubishi-comfort](https://github.com/nikolairahimi/mitsubishi-comfort), the library of Home Assistant's [Mitsubishi Comfort](https://www.home-assistant.io/integrations/mitsubishi_comfort) integration.
- [comfortd](https://github.com/hughobrien/comfortd): a dated log of calls on two units.
- [homebridge-mitsubishi-comfort](https://github.com/burtherman/homebridge-mitsubishi-comfort): five units, local and cloud.
- [comfort_HA](https://github.com/JoeQuantum/comfort_HA), [ha_kumo_ws](https://github.com/EnumC/ha_kumo_ws), [mitsubishi-comfort-api-kumo](https://github.com/ventz/mitsubishi-comfort-api-kumo): the US service.
- [kumo-canada-homeassistant](https://github.com/zorxd/kumo-canada-homeassistant), [mitsubishi-comfort-canada](https://codeberg.org/DeathByDenim/mitsubishi-comfort-canada), [homebridge-kumo](https://github.com/fjs21/homebridge-kumo): the service Canada uses.
- [kumojs](https://github.com/sushilks/kumojs): the local interface.
