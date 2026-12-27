# Daikin SkyportHome protocol

Daikin's newer ductless units in North America are registered in the **SkyportHome** app, called Daikin One Home until 2025. This page is the spec of the `skyporthome` integration (`components/kb_int_skyporthome`), which reaches them through the app's cloud: JSON over HTTPS with bearer tokens.

**Try the home network first.** Owners in the United States control adapters with the firmware these units have (`3_2_0`) on their own network, through DSIOT ([daikin-protocols.md](daikin-protocols.md)). A unit that answers there belongs to the `daikin` integration, without an account. This integration is for the units that don't.

**No account and no unit has been tried.** What was sent to the service were a few requests without an account, to see how it refuses them ([Refusals](#refusals)). The rest was read from other people's clients and from answers of real units that their users posted ([Sources](#sources)).

Marking used below: **seen** = the service's own answer, posted by a source or received without an account; **read** = taken from a client's code or notes; **inferred** = concluded, not stated anywhere; **unknown** = needs an account or a unit.

## Sources

| | What | Used for |
|---|---|---|
| F | [frogfrogfrogfrogfrogfrog/daikinskyport-deneb](https://github.com/frogfrogfrogfrogfrogfrog/daikinskyport-deneb) at `e979ed9` (2026-07-12), MIT | The requests, the fields of a unit, power together with the mode |
| J | [joshabb/skyport](https://github.com/joshabb/skyport) at `86e4879` (2026-07-09), MIT | A second client for the same units |
| B | [jeffschubert/homebridge-daikin-oneplus #93](https://github.com/jeffschubert/homebridge-daikin-oneplus/pull/93), Apache-2.0 | A third, tried on units of the FTXV class; what the app sends |
| P | [apetrycki/daikinskyport #171](https://github.com/apetrycki/daikinskyport/pull/171), no licence | Facts only: tried on seven units |
| Z | [zlangbert/ha-daikinone #132](https://github.com/zlangbert/ha-daikinone/issues/132) | A unit's whole reading, posted by its owner |

No code was taken from any of them.

## In the bridge

| | |
|---|---|
| Integration id | `skyporthome` |
| Brand / app line | Daikin SkyportHome / SkyportHome |
| Maker | Daikin |
| Protocol shown | SkyportHome |
| Account | Email address and password of the SkyportHome app |
| Password | Kept, only to sign in again when the service no longer takes the refresh token; the sign-in sheet says so |
| Bridges | Full only (TLS) |
| Unit ID | `skyporthome:<MAC of the adapter>`, 12 lower-case hex digits |
| Kinds | `climate`. Heating and auto are offered to every unit, since the reading doesn't say whether it has them; **Cooling only** on its page takes them away. Thermostats and whatever else the account has are listed as unsupported (`unsupported_type`), and a unit that is offline in the app as `offline` |
| `cloud_only` | true |
| `keeps_tls` | false: there is no push channel, and each job closes its connection |
| One device, two integrations | `yields`: a unit that the `daikin` integration reaches on the home network is listed there alone ([architecture.md](architecture.md#one-device-two-integrations)) |
| Status | Every unit once a minute, all of them on one connection |
| Not shown | Electricity ([Not verified](#not-verified)), schedules, timers |

**Why the MAC address.** The cloud's id belongs to the registration: a unit removed from the account and added again may get a new one (inferred). The MAC address comes from the adapter, and is what the rule in the row "One device, two integrations" compares. The cloud's id is kept beside the unit for the requests, and looked up in the account's list, at most once an hour, when the service no longer knows it.

## Requests

Host: `https://api.daikinskyport.com`. Its certificate is Amazon's (`Amazon RSA 2048 M01`, which leads to Amazon Root CA 1), and it speaks TLS 1.3 (seen, 2026-12-27).

| | Request | Answer |
|---|---|---|
| Sign in | `POST /users/auth/login` `{"email":…,"password":…}` | `accessToken`, `accessTokenExpiresIn` (3600), `refreshToken`, `tokenType` (`Bearer`) |
| Renew | `POST /users/auth/token` `{"email":…,"refreshToken":…}` | The same without `refreshToken`: the old one stays |
| List | `GET /devices` | A list with `id`, `name`, `model`, `firmwareVersion`, … |
| Read | `GET /deviceData/<id>` | One flat object, 6 to 7 KB |
| Write | `PUT /deviceData/<id>` with the settings to change only | `{"message":"Write sent"}` |

Only the refresh token is stored on the bridge, so a renewal writes nothing to flash. The access token is renewed two minutes before its end, or when it is refused, unless it is younger than five minutes. While a renewal fails for the service's own trouble, the old one is used to its end.

`Write sent` means that the cloud passed the settings on, not that the unit took them. The bridge reads the unit again every few seconds until its reading shows them, for 25 seconds at most, then shows what the unit says and logs it. A command that meets the service's own trouble (5xx) is sent once more.

No limit on requests is published (unknown). Requests keep 0.3 seconds between each other, and after "too many requests" the bridge asks nothing for two minutes.

### Refusals

The service answers a refused token, a malformed request and a unit that is offline with HTTP 400 alike, so the `message` in the body counts before the status.

| Answer | | Taken as |
|---|---|---|
| 401 `Unauthorized` | seen: a request without a token, or with a made-up one | The access token isn't good: renewed once |
| 400 `NotAuthorizedException` | seen: a renewal with a made-up token | The refresh token isn't good: the stored password signs in, once |
| 400 `Invalid request body` | seen: a sign-in with an empty object | Refused, for a reason not known |
| 400 `DeviceOfflineException` | read (B) | The unit is offline in the app |
| `TooManyRequests…`, `LimitExceeded…`, 429 | inferred from the names of the service behind it, Amazon Cognito | Two minutes of silence |
| `UserNotConfirmed…`, `PasswordResetRequired…` | inferred, as above | Something to do in the app |
| 5xx | | The service's own trouble |

What a wrong password gets is unknown. A person who signs in is told to check what they typed for every refusal without a known reason; the stored password is given up for one that names it, or after three without a known reason.

A stored password that was given up isn't sent again until a person signs in, not even after a restart. While the service isn't reached, the bridge tries again after a minute, three times, then every ten minutes; when it answers with trouble of its own, after ten minutes, three times, then every hour.

## The list

`model` is `DENEB` for a ductless unit's adapter (seen, Z), and another name for thermostats (`ONEPLUS`, …). Its `name` is the network name of the adapter's own hotspot (`DaikinAP…`); the name given in the app is the reading's `adptDeviceName`. So discovery reads each ductless unit once: for its name, its MAC address and to see that it is online.

## A unit's reading

| Field | |
|---|---|
| `iduOnOff` | Power, a boolean |
| `iduOperatingMode` | 0 fan, 1 heat, 2 cool, 3 auto, 5 dry, as in DSIOT. **3 while the unit is off** (read, B) |
| `iduCoolSetpoint`, `iduHeatSetpoint`, `iduAutoSetpoint` | Target in °C, in steps of 0.5 |
| `iduCoolFanSpeed`, `iduHeatFanSpeed`, `iduAutoFanSpeed`, `iduDryFanSpeed`, `iduFanModeFanSpeed` | 3 to 7 are the five speeds, 10 automatic, 11 quiet |
| `idu…AirDirectionUpDown`, `idu…AirDirectionLeftRight` (Cool, Heat, Auto, Dry, Fan) | 15 swings; 0 and 23 were seen on vanes that stand still |
| `iduEconoModeSetting`, `oduPowerfulOperationRequest` | Econo and Powerful |
| `iduRoomTemp`, `iduRoomHum`, `oduOutdoorTemp` | °C, %, °C |
| `iduThermoState` | The unit is heating or cooling at this moment |
| `iduErrorCode` | `00-00` without an error |
| `adptMACaddress`, `adptDeviceName`, `adptSWversion` | The adapter's MAC address, the name in the app, the firmware (`3_2_0`) |

A field that a unit doesn't have is missing from its reading. The bridge offers only what is there, and writes only fields the reading has.

## Commands

- **On.** Power goes out together with the mode, since the reading doesn't keep the mode while the unit is off. The bridge remembers the last mode it saw, over a restart too. Where it has seen none, only the power is sent and the unit decides. The app itself writes power and mode together (read, B).
- **Off.** Power alone.
- **Target, fan, vanes.** Each mode has its own field, so the one of the mode the unit is in, or is changed to, is written. Dry and fan have no target.
- **Targets** are kept within 18–32 °C for cooling, 10–30 °C for heating and 18–30 °C for auto.
- **Swing off** puts the vane back where it stood before, or to 0.
- **Econo and Powerful** exclude each other; there is no Econo in fan mode.

## Not verified

- Everything, on a real unit: this was built without one.
- Whether these units take fan speeds from the cloud. The author of P says the app doesn't offer them.
- **Electricity.** `oduConsumedPower`, `oduIntPowerConsumption` and `iduPPDIntCoolPowerConsumption` are in the readings, but nobody has compared them with a meter, and the fields that begin with `odu` belong to the outdoor unit, which several indoor units may share. Not shown.
- `iduCoolHeat`, which might say that a unit only cools. It decides nothing on the bridge until somebody knows.
- Whether a second sign-in, on the phone, ends the bridge's session.

## What testers should report

1. The indoor unit's model, and the adapter's firmware from the unit's page.
2. Whether the unit answers on the home network ([how to tell](guide/supported-devices.md#daikin)). If it does, the bridge lists it under Daikin, and this integration isn't needed.
3. Whether the sign-in worked. If not, the log's lines with `SkyportHome`: they give the service's own word for it.
4. For each mode: whether power, target, fan and vanes do what was asked, and after how many seconds the unit reacts.
5. Whether the bridge is still signed in after a day, a week and a power cut.
