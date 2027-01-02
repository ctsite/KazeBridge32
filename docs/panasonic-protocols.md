# Panasonic (Taiwan) protocols

Panasonic Taiwan appliances registered in the **Panasonic Smart App** reach the bridge two ways, and `kb_int_panasonic` uses both:

- **The cloud** (`ems2.panasonic.com.tw`) lists the account's devices with their names, and each model's **command list**: which codes the model has, their value ranges and value names. The appliance's local module reports none of that.
- **The local network.** The appliance's CZ-T006/T007 Wi-Fi module answers TaiSEIA requests over HTTP on TCP 57223. Under the local-first rule, status and commands go there first, and to the cloud only when the module can't be reached or refuses a request ([architecture.md](architecture.md#integrations)). Models with built-in Wi-Fi whose GWID is not a MAC address are reached through the cloud only ([Unit IDs](#unit-ids)).

Behaviour is ported from [homebridge-panasonic-smart-app](https://github.com/tasict/homebridge-panasonic-smart-app) (same author, TypeScript): `src/smart-app.ts` (cloud) and `src/token-store.ts` (session), `src/taiseia.ts` (local protocol), `src/local-discovery.ts` (SSDP and `/device.xml`), and the accessories under `src/accessories/` (the mapping per device type). It runs against real devices, so port its behaviour rather than re-deriving it.

The code is split like the other integrations. `src/pn_proto.h` declares everything that can be pure C: JSON and XML parsing, the TaiSEIA codec, the HTTP response parser, command-list resolution and the mapping to `kb_core`'s kinds. Those files include no ESP-IDF header and are tested on the host by `test/host/test_panasonic.c`. `src/pn_cloud.c` (HTTPS, the session), `src/pn_lan.c` (sockets, SSDP) and `src/kb_int_panasonic.c` (the kb_core glue) hold the rest.

## Supported devices

| Cloud `DeviceType` | Device | `kb_core` kind |
|---|---|---|
| 1 | Air conditioner | climate |
| 4 | Dehumidifier | dehumidifier |
| 8 | Air purifier | air_purifier |
| 14 | Heat exchanger (ERV) | ventilator |
| 15 | Electric fan | fan |

The bridge supports these types only. Discovery still **lists every device on the account** (owner's decision, 2026-12-15): other types (refrigerators, washers, dryers, smart switches and so on) appear as unsupported rows that can't be added, so the person sees the bridge found them and why they can't be added. Each one is also logged (`Panasonic: a device of type 6 is not supported`).

### Unit IDs

A unit's ID never changes. It comes from the GWID (`pn_local_id` in `pn_profile.c`):

| GWID | Unit ID | Reached |
|---|---|---|
| The module's MAC address, with or without separators and in either case | `panasonic:` and the MAC address as 12 lowercase hex digits | On the local network, and through the cloud |
| Anything else: some models with built-in Wi-Fi have base64-like text with `+`, `/` and `=` | `panasonic:gw` and 16 hex digits, the 64-bit FNV-1a hash of the GWID as the cloud writes it (from 1.0.5; owner's decision, 2027-01-01) | Through the cloud only |

- The hash keeps the characters an ID can't have out of it, and the ID within the 32 characters of Matter's `UniqueID`. The unit document keeps the GWID as it came, because the cloud takes it back in the `gwid` header.
- Such a GWID doesn't say which module on the network is the unit's, and whether these models answer there at all is unknown ([Open points](#open-points)). So the bridge doesn't look for one. Each is logged when it is listed, with its module's name and the GWID's length but not the GWID (`Panasonic: a device of type 1 (module …) has an id of 44 characters that is not a MAC address, reached through the cloud`).
- Up to 1.0.4 these devices were listed as unsupported ([issue 35](https://github.com/ctsite/KazeBridge32/issues/35)).
- A GWID longer than 95 characters, or an `Auth` longer than 191, doesn't fit the unit document. Cut short it would be useless to the cloud, so such a device is listed as unsupported and logged. Up to 1.0.4 the limits were 47 and 95, so after going back to one of those a unit with a longer one can't be controlled.

## Cloud

| What | Value |
|---|---|
| Base URL | `https://ems2.panasonic.com.tw/api` |
| App token | `D8CBFF4C-2824-4342-B22D-189166FEF503` (the vendor app's public constant) |
| `User-Agent` | `okhttp/4.9.1` |
| Headers | `Accept: application/json; charset=UTF-8`, `Content-Type: application/json`; after sign-in `cptoken`; for device calls also `auth` and `gwid` |

The host chains to Let's Encrypt (ISRG Root X1), which is in ESP-IDF's common certificate bundle. The firmware verifies every connection against the bundle.

### Requests

1. **Sign-in**: `POST /userlogin1` with `{"MemId": "<email>", "PW": "<password>", "AppToken": "<app token>"}`. The reply holds `CPToken` and `RefreshToken`.
2. **Renewal**: `POST /RefreshToken1` with only the `cptoken` header. A reply with new tokens replaces them. The reference renews a session older than 7 days; the firmware does the same once the clock is set by SNTP, and signs in again if renewal fails.
3. **Device list**: `GET /UserGetRegisteredGwList2`. The reply has `GwList`, one entry per device, with `GWID`, `Auth`, `NickName`, `DeviceType`, `ModelType`, `Model` and `ModelID`, and `CommandList`, one entry per model with `ModelType` and `JSON[0]` holding `DeviceType` and `list`. Each `list` entry describes a code: `CommandType` (hex text, such as `"0x03"`), `CommandName`, and `Parameters` (value names with their values, or `Min`/`Max` for ranges).
4. **Status**: `POST /DeviceGetInfo` with `[{"DeviceID": 1, "CommandTypes": [{"CommandType": "0x00"}, ...]}]` and the device's `auth` and `gwid` headers. The reply's `devices[0].Info` lists `{CommandType, status}`.
5. **Command**: `GET /DeviceSetCommand?DeviceID=1&CommandType=0x03&Value=26` with the same headers.

The device list is the largest reply: about 3 KB per model for the command lists, with every name in Chinese. The firmware parses it as a stream (`src/pn_jscan.c`). It keeps each device's few fields, and resolves each model's command list into a small **profile** (below) as soon as that entry ends, so the whole reply is never held in RAM.

### Errors

| Reply | Meaning for the bridge |
|---|---|
| HTTP 417 with `StateMsg` `無法依據您的CPToken,auth取得相關資料`, `無效RefreshToken`, `此CPToken已經逾時`, or a message naming `CPToken` or `RefreshToken` | The session expired, or the device's `Auth` is stale: the cloud words both the same way. Sign in again with the stored account and repeat the request once, within the limits [below](#session-behaviour) |
| HTTP 417 with `deviceOffline` or `deviceNoResponse` | The appliance is offline for the cloud |
| HTTP 417 whose body is the bare message as plain text rather than JSON (the device list answers an expired session with `此CPToken已經逾時` this way, seen 2026-12-19) | Read like `StateMsg` above. A message the bridge doesn't know is put in the error, as `HTTP 417: <message>` |
| HTTP 429 | Rate limit. Make no cloud request for 60 s |
| Any other 4xx from `/userlogin1` | Wrong email or password (`ESP_ERR_INVALID_ARG` from sign-in) |
| Transport errors, 5xx, 408 or 429 from `/userlogin1` | The cloud is unreachable; the account stays as it is |
| None within 15 s, though the request was sent | `no answer in time` in the unit's last error, rather than `cloud unreachable`. Seen with `/DeviceGetInfo` for an appliance whose module had left the network, while requests for another device of the account were answered (2027-01-02). The cloud seems to wait for the appliance |

### Session behaviour

- The tokens are kept in RAM and saved with `kb_core_account_tokens_save`, which keeps them out of settings backups. On boot they are reused, and a session the cloud rejects signs in again with the stored account. Tokens, `Auth` values and passwords are never logged.
- **One task does every cloud request** of the integration. It is created when a request comes and ends after 2 idle minutes, so unit tasks never need a TLS-sized stack (8 KB). Requests of all Panasonic units therefore run one after the other. Each one holds a `kb_core_tls_acquire` slot only while it runs; no session stays open.
- At least **2 s between two cloud requests**, bridge-wide, as the reference spaces them (proposed as the rule for the bridge).
- After HTTP 429, **no cloud request for 60 s** (proposed). Polls in that time are skipped; commands fail at once with a clear error.
- A **poll waits at most 6 s** for its turn. When the cloud is still busy, or paused after a 429, the poll is dropped and the unit keeps its last state (proposed). After 3 dropped polls in a row the unit reports the failure. A unit with no state yet, such as on its first poll after a start, has nothing to keep, so a dropped poll counts as a failure straight away. A command waits up to 30 s.
- **Signing in without being asked** (no session, or one the cloud rejected) happens at most once every 10 minutes, or 1 minute after the cloud couldn't be reached. After the cloud rejects the stored password, the bridge stops signing in on its own and shows the account error until someone signs in again, so a password changed in the app can't get the account locked (proposed).
- **The session in hand stays until a new one replaces it**, also while the bridge may not sign in yet: when it was one device's `Auth` that the cloud refused, the account's other devices still work with it. Only a rejected password ends it.
- A 417 token error that a fresh session doesn't cure comes from a device's stale `Auth`, not from the session. The bridge then doesn't sign in again for that device's token errors for an hour (proposed); the other devices' still lead to a sign-in, so a session that expires meanwhile is renewed.

## Local: TaiSEIA over HTTP

TaiSEIA 101 (CNS 16014) defines how an appliance talks to a plug-in communication module: a wired serial link on the appliance's connector, and the frames and service ids sent over it. The CZ-T006/T007 is such a module. The bridge never touches the wire. It sends the module a TaiSEIA frame inside an HTTP request, and the module passes it to the appliance and returns the answer. So the bridge uses TaiSEIA's frame format and service ids, but not its physical layer. The cloud's `CommandType` is the same service id.

The module is a UPnP-style device on TCP 57223. Every request is a SOAP call:

```
POST /SmartHome/Control HTTP/1.1
Content-Type: text/xml; charset="utf-8"
SOAPACTION: "urn:schemas-upnp-org:service:SwitchPower:1#SetSaanet"

<?xml version="1.0"?><s:Envelope ...><s:Body>
<u:SetSaanet xmlns:u="urn:schemas-upnp-org:service:SwitchPower:1">
<NewSaanetValue>060008FFFF0E</NewSaanetValue>
</u:SetSaanet></s:Body></s:Envelope>
```

`NewSaanetValue` is a TaiSEIA PDU in hex: `[length, device type, service, value high, value low, checksum]`.

- `length` counts the whole PDU (6 for requests).
- `service` is the command code. A write sets bit 7 (`0x80 | code`).
- `checksum` is the XOR of all bytes before it.
- **Read all states**: device type 0, service `0x08`, value `0xFFFF`, so `060008FFFF0E`.
- **Write**: the unit's device type, `0x80 | code`, the value. Power on for a dehumidifier is `060480000183`.

The reply carries the answer PDU in `<RetSaanetValue>`:

- `FFFFFFFFFFFF` means the module refused the request.
- Otherwise `raw[0]` must equal the PDU length, and the last byte the XOR of the others. A PDU that fails either check is invalid.
- A service of `0x7F` (bit 7 ignored) means the module doesn't support the request.
- The read-all reply lists the states as 3-byte triples `[code, value high, value low]` from byte 3 up to the checksum. Triples whose code has bit 7 set are skipped.

### HTTP quirks

The module's server ends header lines with a **bare LF** (`\n`). The reference had to tolerate that, and whether `esp_http_client` accepts it hasn't been tested, so the firmware speaks HTTP over a plain socket with a small parser (`pn_http_parse`) that accepts LF and CRLF line ends, `Content-Length`, chunked bodies, and bodies that end when the connection closes. Requests send `Connection: close`. Timeouts: 2 s to connect, then 5 s for the reply to a status request and 3 s for any other. The module serves one request at a time, so writes to it are spaced 150 ms apart and every unit keeps a 300 ms gap between requests.

### Discovery and matching

1. **SSDP**: `M-SEARCH` to `239.255.255.250:1900`, twice each for `ST: urn:schemas-upnp-org:service:SwitchPower:1` and `ST: urn:schemas-upnp-org:device:airconditonDevice:1` (the vendor's spelling), sent from the station interface. A reply counts as a module when it mentions `switchpower`, `57223`, `airconditon` or `panasonic` (any case). A scan has a budget of 3.5 s: the bridge listens for five eighths of it, about 2.2 s, and uses the rest for `/device.xml`.
2. **`GET /device.xml`** on port 57223 of each host that answered. The `UDN` ends with the module MAC after the last `-`. `modelName` is the module (for example CZ-T006), and the `SW_VER` value in `modelDescription` its firmware.
3. **Matching**: a cloud device whose GWID equals a module MAC gets that module's address. It is listed with protocol `TaiSEIA`. A cloud device without a module on the network is listed with protocol `Smart App` and marked as reached through the cloud.

The bridge keeps the modules it found in a small table shared by all units. A scan runs at most once a minute (discovery forces one). During discovery the scan runs while the cloud task fetches the device list. The device list waits at most 4 s, half of the 8 s that `kb_core` gives discovery, for its turn at the cloud task, and discovery fails with "cloud busy" when the turn doesn't come; once it has started, the fetch itself is bounded only by the HTTP timeout.

A module's address may change (DHCP), and another module may get it. Modules answer status requests and commands without saying which one they are, so the address alone isn't trusted:

- **Whose address it is** is asked with `/device.xml`: before the address is used for the first time after a start, every 5 minutes while it is in use, and for every address a scan gives. Another module's MAC there, or an answer that is no TaiSEIA reply from something without a `/device.xml`, starts the search below. Until the module is found, the unit is read and controlled through the cloud, never at that address.
- **When a status request gets no answer**, the unit asks `/device.xml` at the same address. If its module is there, the request is repeated at once, and if that fails too, again with the next poll. If it isn't, the unit scans, and uses the address the module has now.
- **How often it looks**: after a minute the first two times, then every 5 minutes; a module that gives its `/device.xml` but missed three status requests in a row rests as long, because each miss holds the poll up for seconds. A unit that was never seen locally looks every 15 minutes.

- **A module that tires**: some answer after a rest and go silent again a few requests later. One that went silent within 30 minutes of starting to answer, twice in a row, is asked gently until the bridge restarts: every 60 s instead of 20 s, with 2 s between its `/device.xml` and the request that follows, and no second request right after one it didn't answer; it rests a minute instead. A silence during which the bridge itself lost its network doesn't count. Modules that cope keep the usual pace. The log says when this starts, and for every silence after how many answers and seconds it came (`silent after`), and whether the module took no connection or gave no answer.

A new address is saved in the unit's document.

## Command-list profiles

Codes differ between models, so the reference reads each model's command list. Discovery resolves the list into a profile stored in the unit's document (`cfg.prof`). A unit then needs neither the cloud nor the list again. The profile has a version (`v`); newer firmware reads older profiles, and older firmware ignores keys it doesn't know. When a model has no command list, a default profile per type is used. It is the reference's fallback for legacy models.

**Names first, then codes** (owner's decision, 2026-12-15). A command's code is a TaiSEIA service id and the DeviceType is the TaiSEIA appliance class, but models disagree on codes and on the order of enum values. So, as in the reference, the firmware first reads what a command or value is from its name, and uses the codes models are known to use where names don't say. Each feature is looked for in this order:

1. a command named for it;
2. the codes in the tables below, in their order;
3. without a command list, the default profile.

**The vocabulary.** Every word the firmware looks for is data, in [`components/kb_int_panasonic/vocab/vocab.json`](../components/kb_int_panasonic/vocab/README.md). The build turns it into a table, so firmware sources hold no vendor wording (`tools/i18n.py check` fails on text in a language there). Each role, such as `fan_speed`, `auto` or `off`, lists its words in every language and script seen together. Matching needs no language or country setting: a name either holds one of the words or it doesn't.

**Why the language doesn't matter.** The names come from the vendor's cloud for the account's region, not from the user's language. The Smart App cloud is Taiwan's (`ems2.panasonic.com.tw`). Its requests carry no language setting, and its names are Traditional Chinese. A Panasonic service for another region would be a different API, and so a different integration with its own vocabulary. If a list uses a wording the vocabulary lacks, its names match nothing, and the codes decide alone. The profile records this (`codes`), and the bridge logs a warning naming the model. The fix is to add the words to `vocab.json`, with no code change.

**Value rules**, used where value names don't say, and only for these codes:
- **Fan speed enum** (`0x01` on purifiers, `0x02`, `0x0E`, `0x56`):
  - The speeds are ordered by their speed words (`speeds` in the vocabulary: quiet ranks below standard, standard below strong) when every manual value has one. Plain numbers rank as themselves.
  - Otherwise the values order them: `0` is automatic unless a value is named automatic, and the others go from slow to fast by value, as TaiSEIA's own levels do.
  - When every speed is named, `0` is a speed like the others.
- **Louvre** (`0x0F` up and down, `0x11` left and right, unless its name says the other): an enum swings at the value named automatic or swinging, else at `0`. The first other value is the fixed position written to stop it. An enum without such a value only has positions, so it has no swing.
- **Ranges with an automatic value** (`ParameterType` `rangeA`: `[["Auto", 0], ["Min", 1], ["Max", 5]]`): the fan speed has one step per value from Min to Max, and is automatic at Auto. A louvre swings at Auto, and Min is the fixed position written to stop it.
- **Fan oscillation enum**: off at the value named off, stop or fixed, else `0`. On at the first value named on, else the first other value.
- **Dehumidifier buzzer** (`0x18`): it is inverted when its value named on is `0`. Without such a name, it is inverted, as the reference assumes.

**Model rules.** `MODEL_RULES` in `pn_profile.c` lists by `ModelType` the models known to break the value rules. Today it has only `GXW` (F-Y24GX), whose dehumidifier fan `0x0E` lists 1 fast, 2 normal, 3 quiet. A model rule corrects only an order the values gave; an order given by speed words stands. So GXW gets steps 3, 2, 1 from its names, or from its rule when its names are unknown. Without a list, the legacy fan has automatic value 0 and steps 3, 2, 1.

**Fan scale.** `kb_core`'s fan scale has 5 levels, so a fan with more steps spreads them over the 5 levels. Quiet maps to the slowest step (proposed).

**Evidence.** Only one list was captured from a real device: the GXW dehumidifier. The words come from the reference, which runs on real devices. The other lists in the tests are synthesized. The app's lists for 17 air conditioner models (GX, J, LJ, LX, PX, QX, UJ, UX, VX and others), as other open-source clients carry them, all give the fan speed (Auto, 1 to 5) and the louvres (Auto, 1 to 5 up and down, 1 to 7 left and right) as `rangeA`, with `0x0F` named 上下風向 and `0x11` named 左右風向. An independent TaiSEIA client ([taixia](https://github.com/tsunglung/taixia)) has the same two codes for the vertical and horizontal angle. The reference names them the other way round. Up to 1.0.4 the bridge read neither `rangeA` nor these two codes that way, so Taiwanese air conditioners had no fan speed and no swing.

**Names for separate parts.** The profile keeps the command list's names (`names`: `fan`, `in`, `out`, `pm25`) for the fan speed command and the temperature and PM2.5 readings it uses, whatever the vocabulary knows of them. They become `kb_core`'s part names, which Home and Home Assistant use for the services and entities they list separately, such as an outdoor temperature sensor named 室外溫度. A profile stored before they were kept has none, and the platforms use their own names.

### Air conditioner (type 1)

| Code | Meaning |
|---|---|
| `0x00` | Power (0 off, 1 on) |
| `0x01` | Mode: 0 cool, 1 dry, 2 fan, 3 auto, 4 heat. The list's values say which modes the model has |
| `0x02` | Fan speed (from the list, an enum or a range; no fan control without one) |
| `0x03` | Setpoint, whole °C. Range from the list's `Min`/`Max`, else 16 to 30. One setpoint shared by every mode |
| `0x04` | Room temperature |
| `0x21` | Outdoor temperature, when listed |
| `0x0F`, `0x11` | Louvres up and down, and left and right, when listed with a swing value |
| `0x08` | nanoe X, when listed; else an enum named nanoe |
| `0x1A` | Powerful (turbo), when listed |
| `0x37` | PM2.5, when listed as a reading; else a reading named PM2.5 (not its level) |

### Dehumidifier (type 4)

| Code | Meaning |
|---|---|
| `0x00` | Power |
| `0x01` | Operating mode. Names come from the list, shown as they are |
| `0x04` | Target humidity, an index into the list's values. Their names give the percentages; without a list, 40% to 70% in 5% steps (value × 5 + 40) |
| `0x07` | Room humidity, % |
| `0x0A` | Tank full |
| `0x0E` | Fan speed (from the list, else the legacy fan) |
| `0x18` | Buzzer. Inverted when its value named on is 0 (so on the one model whose list is known), and without such a name, as the reference assumes for all |
| `0x0D` | nanoe |
| `0x53` | PM2.5: a reading named PM2.5 (not its level), else `0x53` when listed as a reading (the reference's code) |

The reference reads the target humidity as an index (`value × 5 + 40`) but sets it as `percent - 40`. The firmware writes the index of the nearest listed percentage, which is consistent with how it is read. This is unverified on hardware.

### Air purifier (type 8)

Current models use `0x01` for the fan speed, `0x07` for nanoe and `0x50` for PM2.5; legacy models `0x0E`, `0x0D` and `0x53`. The firmware takes the fan speed from the enum named for it, else at `0x0E`, else at `0x01` (an earlier model may list something else at `0x01`); nanoe from the enum named nanoe, else `0x07` when listed, else `0x0D`; PM2.5 from the reading named PM2.5 but not its level, else `0x50` when listed as a reading, else `0x53` (on current models `0x53` is a PM2.5 level, not a reading). Without a list, it uses the legacy codes and fan.

### Heat exchanger (type 14)

As the reference's accessory resolves it from the command list:

| What | Code |
|---|---|
| Fan speed | The enum named for it, else at `0x56` (the FY-ZY series), else at `0x02` (TaiSEIA's register) |
| Ventilation mode | An enum named for a mode, else the enum at `0x15` (FY-ZY), else the operating mode at `0x01`. Never the fan speed command |
| Indoor and outdoor temperature | Readings at `0x04` and `0x05` named for a temperature, indoor or outdoor by their words, else `0x04` indoor and `0x05` outdoor. When the list's names match no word, readings at `0x04` and `0x05` by code |

Without a command list only power is known, as in the reference. The profile keeps the indoor reading under the key `indoor` and the outdoor one under `outdoor`. A profile stored before ventilators were supported has neither, which reads as no temperatures.

### Electric fan (type 15)

The reference has no fan accessory and no captured command list for one, so this mapping is a proposal. It uses TaiSEIA's fan registers (`0x00` power, `0x01` mode, `0x02` speed, `0x05` oscillation, `0x06` ion generator):

| What | Code |
|---|---|
| Fan speed | An enum named for it, else a range named for it, else at `0x02`: an enum, or a range (`Min`/`Max`) that isn't named or measured in a timer's words (as the dehumidifier class's off-timer at `0x02` is). A range becomes its steps from `max(Min, 1)` to `Max`; more than 8 steps keep the slowest, the fastest and evenly spaced ones between |
| Oscillation | An enum named for oscillation: up and down when named so, else side to side. Without one, the enum at `0x05`, side to side. An enum without an off and an on value is no oscillation. Reading it, any value but the off value counts as oscillating |
| Mode | An enum named for a mode, else the enum at `0x01`; never the speed or oscillation command |
| nanoe | An enum named nanoe, else `0x06` (TaiSEIA's ion generator) when listed |

Light, timers, temperature and humidity are ignored. TaiSEIA's fan registers have no up-and-down oscillation, so only a named one is found. Without a command list only power is known. The fan uses the `swing_v`/`swing_h` profile keys of the climate louvres, so no new key was needed.
### Writes

One `kb_core` change can become several codes. They are sent in this order: power on, mode, setpoint, fan, louvres, features, target humidity, power off. Each write goes to the module first. A write the module refuses or can't receive is sent to the cloud. A climate setpoint is rounded to a whole degree and clamped to the model's range.

## Polling

- A unit reached locally is polled every 20 s (60 s when its module [tires](#discovery-and-matching)) with one read-all request. A unit reached through the cloud is polled every 60 s with a status request for the codes its profile uses.
- A local reply that holds none of those codes, a refused request, or a module that can't be reached sends that poll to the cloud. The unit is then shown as reached through the cloud until the module answers again. The log says why: a module that doesn't answer each time it is tried, an answer of no use once an hour for the same reason.
- An answer of the cloud that holds none of those codes is no reading either: the poll fails, so that an old state isn't shown as a new one.
- A poll fails only when the cloud fails too, and that isn't an error at once: the module, the Wi-Fi and the cloud each lose a request now and then, and modules have been seen to leave the network for two minutes and come back by themselves, several times a day. The unit keeps its last state, whose age the page shows, and is asked again every 20 s, after three minutes every 60 s. When every poll has failed for five minutes, it is an error, and so is each failed poll after that. An appliance switched off at the wall is therefore shown as not answering after five to seven minutes. A module that tires isn't asked sooner for this, nor is a unit whose request the cloud had no time for, because it was busy with another one or paused. The log has a line for every failed poll, so nothing is hidden. A unit that hasn't answered since the bridge started has no state to keep: there, the first failure counts. A command that fails is always an error.
- The unit's last error gives the cloud's reason first, then as much of the module's as fits.
- Codes the reply doesn't mention keep their last value.
- Without a signed-in account, units with a known module keep working locally; only the cloud fallback is gone (proposed).

## Memory (proposed, not measured)

| What | Size |
|---|---|
| Unit task stack | 6 KB (no TLS in unit tasks) |
| Cloud task stack | 8 KB, only while cloud work is pending |
| Device-list parser, during discovery only | about 5 KB (a 3 KB capture buffer and 1.4 KB for the command list being read), plus about 290 bytes per device and 410 per model, at most 32 devices and 16 models |
| Per unit, besides its task | about 700 bytes (the unit's resolved profile and addresses) |
| Module table | 8 entries, under 0.5 KB |

## Fixtures

`test/fixtures/panasonic/` holds synthesized replies: a device list with a dehumidifier, two purifiers, two air conditioners (one of them with a non-MAC GWID), a heat exchanger, a fan (12 speeds as a range, side-to-side oscillation, a timer) and a washer; a status reply; sign-in and error replies; a `/device.xml`; and SSDP answers. GWIDs and auth values are made up, and addresses are from the documentation range `192.0.2.0/24`. The command lists follow the structure of the reference's examples.

## Open points

- **Unverified against real devices**: climate fan, louvre, nanoe X and powerful codes; the dehumidifier humidity setter; the purifier's current codes; everything about heat exchangers (the reference has no captured command list for one, so the tests use lists synthesized from its accessory); everything about fans (no public command list exists, so the codes are TaiSEIA's fan registers and the tests use synthesized lists); the words and value rules for models whose lists nobody has seen (a new wording is logged, and needs words in `vocab.json`; a model breaking the value rules with unknown names needs a `MODEL_RULES` entry); RefreshToken1; the reply to a wrong password; and whether SSDP answers reach the bridge on every network.
- **Models with a GWID that is not a MAC address** haven't run on a bridge yet. Unknown are how long their GWID and `Auth` get, whether the GWID stays the same when the unit is registered in the app again (a new one makes a new unit), whether the cloud has a command list for every model (without one the default codes apply: power, mode and target temperature), and whether any of them answers on TCP 57223. If one does, a later version can find it without changing its ID: the cloud's `/UserGetGWIP` returns the address a gateway last had on the home network, and the module's `/device.xml` there its MAC address.
- **Profiles after a firmware update**: a unit keeps the profile resolved when it was added. So an air conditioner added before 1.0.5 gets its fan speed and swing only when it is removed and added again. A later discovery could refresh it, which needs a way for an integration to update an added unit's document.
- **Local units after sign-out**: they keep working without the account. Signing out could instead stop them; that needs a decision.
