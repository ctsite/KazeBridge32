# Panasonic (Taiwan) protocols

Panasonic Taiwan appliances registered in the **Panasonic Smart App** reach the bridge two ways, and `kb_int_panasonic` uses both:

- **The cloud** (`ems2.panasonic.com.tw`) lists the account's devices with their names, and each model's **command list**: which codes the model has, their value ranges and value names. The appliance's local module reports none of that.
- **The local network.** The appliance's CZ-T006/T007 Wi-Fi module answers TaiSEIA requests over HTTP on TCP 57223. Under the local-first rule, status and commands go there first, and to the cloud only when the module can't be reached or refuses a request ([architecture.md](architecture.md#integrations)).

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

Unit IDs are `panasonic:<GWID>`, where the GWID is the module's MAC address as 12 lowercase hex digits. The cloud writes it with or without separators and in either case; the firmware normalizes it. Some models with built-in Wi-Fi have a GWID that is not a MAC address (base64-like text). They have no ID rule yet, so discovery lists them as unsupported, under a candidate ID that is never stored (`panasonic:gw` and an FNV-1a hash of the GWID; see [Open points](#open-points)).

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
| HTTP 417 with `StateMsg` `無法依據您的CPToken,auth取得相關資料`, `無效RefreshToken`, `此CPToken已經逾時`, or a message naming `CPToken` or `RefreshToken` | The session expired. Sign in again with the stored account and repeat the request once |
| HTTP 417 with `deviceOffline` or `deviceNoResponse` | The appliance is offline for the cloud |
| HTTP 429 | Rate limit. Make no cloud request for 60 s |
| Any other 4xx from `/userlogin1` | Wrong email or password (`ESP_ERR_INVALID_ARG` from sign-in) |
| Transport errors, 5xx, 408 or 429 from `/userlogin1` | The cloud is unreachable; the account stays as it is |

### Session behaviour

- The tokens are kept in RAM and saved with `kb_core_account_tokens_save`, which keeps them out of settings backups. On boot they are reused, and a session the cloud rejects signs in again with the stored account. Tokens, `Auth` values and passwords are never logged.
- **One task does every cloud request** of the integration. It is created when a request comes and ends after 2 idle minutes, so unit tasks never need a TLS-sized stack (8 KB). Requests of all Panasonic units therefore run one after the other. Each one holds a `kb_core_tls_acquire` slot only while it runs; no session stays open.
- At least **2 s between two cloud requests**, bridge-wide, as the reference spaces them (proposed as the rule for the bridge).
- After HTTP 429, **no cloud request for 60 s** (proposed). Polls in that time are skipped; commands fail at once with a clear error.
- A **poll waits at most 6 s** for its turn. When the cloud is still busy, or paused after a 429, the poll is dropped and the unit keeps its last state (proposed). After 3 dropped polls in a row the unit reports the failure. A command waits up to 30 s.
- **Signing in without being asked** (no session, or one the cloud rejected) happens at most once every 10 minutes, or 1 minute after the cloud couldn't be reached. After the cloud rejects the stored password, the bridge stops signing in on its own and shows the account error until someone signs in again, so a password changed in the app can't get the account locked (proposed).
- A 417 token error that a fresh session doesn't cure comes from a device's stale `Auth`, not from the session. The bridge then doesn't sign in again for token errors for an hour (proposed).

## Local: TaiSEIA over HTTP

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

The module's server ends header lines with a **bare LF** (`\n`). The reference had to tolerate that, and whether `esp_http_client` accepts it hasn't been tested, so the firmware speaks HTTP over a plain socket with a small parser (`pn_http_parse`) that accepts LF and CRLF line ends, `Content-Length`, chunked bodies, and bodies that end when the connection closes. Requests send `Connection: close`. Timeouts: 2 s to connect, 3 s for the reply. The module serves one request at a time, so writes to it are spaced 150 ms apart and every unit keeps a 300 ms gap between requests.

### Discovery and matching

1. **SSDP**: `M-SEARCH` to `239.255.255.250:1900`, twice each for `ST: urn:schemas-upnp-org:service:SwitchPower:1` and `ST: urn:schemas-upnp-org:device:airconditonDevice:1` (the vendor's spelling), sent from the station interface. A reply counts as a module when it mentions `switchpower`, `57223`, `airconditon` or `panasonic` (any case). The bridge listens for about 2.5 s.
2. **`GET /device.xml`** on port 57223 of each host that answered. The `UDN` ends with the module MAC after the last `-`. `modelName` is the module (for example CZ-T006), and the `SW_VER` value in `modelDescription` its firmware.
3. **Matching**: a cloud device whose GWID equals a module MAC gets that module's address. It is listed with protocol `TaiSEIA`. A cloud device without a module on the network is listed with protocol `Smart App` and marked as reached through the cloud.

The bridge keeps the modules it found in a small table shared by all units. A scan runs at most once a minute (discovery forces one). During discovery the scan runs while the cloud task fetches the device list, so both fit in the 8 s that `kb_core` gives discovery.

When a module stops answering at its address (DHCP may move it), the unit first asks `/device.xml` at the old address, then scans. A unit that answered locally before looks again at most every 5 minutes; one that was never seen locally, every 15 minutes. A new address is saved in the unit's document.

## Command-list profiles

Codes differ between models, so the reference reads each model's command list. Discovery resolves the list into a profile stored in the unit's document (`cfg.prof`). A unit then needs neither the cloud nor the list again. The profile has a version (`v`); newer firmware reads older profiles, and older firmware ignores keys it doesn't know. When a model has no command list, a default profile per type is used. It is the reference's fallback for legacy models.

**Fan speeds** come from the fan code's value names. A value named `自動` or `auto` (any case) is the automatic setting. The other values are the manual steps, ordered from slow to fast. Order them by these names when every name is known: 靜音 10, 微風 15, 微 15, 弱 20, 低 20, 標準 50, 中 50, 強 80, 高 80, 急速 100, 最強 100, 強力 100. Order them by number when every name is numeric. Otherwise keep the list's order. Without a list, the legacy fan has automatic value 0 and steps 3, 2, 1. `kb_core`'s fan scale has 5 levels, so a fan with more steps spreads them over the 5 levels, and quiet maps to the slowest step (proposed).

**Swing** (louvres): the value named 自動, auto, 擺動 or swing is "swing on"; the first other value is "swing off" (proposed; unverified on hardware).

### Air conditioner (type 1)

| Code | Meaning |
|---|---|
| `0x00` | Power (0 off, 1 on) |
| `0x01` | Mode: 0 cool, 1 dry, 2 fan, 3 auto, 4 heat. The list's values say which modes the model has |
| `0x02` | Fan speed (from the list; no fan control without one) |
| `0x03` | Setpoint, whole °C. Range from the list's `Min`/`Max`, else 16 to 30. One setpoint shared by every mode |
| `0x04` | Room temperature |
| `0x21` | Outdoor temperature, when listed |
| `0x11`, `0x0F` | Vertical and horizontal louvres, when listed with a swing value |
| `0x08` | nanoe X, when listed (else found by name) |
| `0x1A` | Powerful (turbo), when listed |
| `0x37` | PM2.5, when listed (else a code named PM2.5 that is a reading, not a level) |

### Dehumidifier (type 4)

| Code | Meaning |
|---|---|
| `0x00` | Power |
| `0x01` | Operating mode. Names come from the list, shown as they are |
| `0x04` | Target humidity, an index into the list's values. Their names give the percentages; without a list, 40% to 70% in 5% steps (value × 5 + 40) |
| `0x07` | Room humidity, % |
| `0x0A` | Tank full |
| `0x0E` | Fan speed (from the list, else the legacy fan) |
| `0x18` | Buzzer. On the models seen, 0 means on, so the value is inverted unless the list names value 1 "on" |
| `0x0D` | nanoe |
| PM2.5 | A code named PM2.5 that is a reading, when listed |

The reference reads the target humidity as an index (`value × 5 + 40`) but sets it as `percent - 40`. The firmware writes the index of the nearest listed percentage, which is consistent with how it is read. This is unverified on hardware.

### Air purifier (type 8)

Current models use `0x01` for the fan speed, `0x07` for nanoe and `0x50` for PM2.5; legacy models `0x0E`, `0x0D` and `0x53`. The firmware finds them by name in the command list: 風量 or 風速 for the fan, nanoe, and PM2.5 that is a reading rather than a level. Without a list, it uses the legacy codes and fan.

### Heat exchanger (type 14)

As the reference's accessory resolves it from the command list:

| What | Code |
|---|---|
| Fan speed | The enum named 風量 or 風速; else the enum at `0x56` (the FY-ZY series), then `0x02` (TaiSEIA's generic register). Ordered by speed name like the others |
| Ventilation mode | The enum named 換氣 or 模式; else the enum at `0x15` (FY-ZY), then `0x01`. Never the fan speed command, even when its name says 模式 |
| Indoor and outdoor temperature | `0x04` and `0x05` when listed as readings whose name contains 溫. A name with 外 is outdoor and one with 內 indoor; otherwise `0x04` is indoor and `0x05` outdoor |

Without a command list only power is known, as in the reference. The profile keeps the indoor reading under the key `indoor` and the outdoor one under `outdoor`. A profile stored before ventilators were supported has neither, which reads as no temperatures.

### Electric fan (type 15)

The reference has no fan accessory and no captured command list for one, so this mapping is a proposal. The fallback codes are TaiSEIA's generic fan registers (`0x00` power, `0x01` mode, `0x02` speed, `0x05` oscillation); names come first, as for the other types:

| What | Code |
|---|---|
| Fan speed | The command named 風量 or 風速, an enum or a range (`Min`/`Max`); else the enum at `0x02`, then a range at `0x02` that is not a timer (a name with 時 or "timer"). An enum is ordered by speed name. A range becomes its steps from `max(Min, 1)` to `Max`; more than 8 steps keep the slowest, the fastest and evenly spaced ones between |
| Oscillation | An enum named 擺頭 or 擺動 (首振 and "oscillation" also match): one with 上下 in its name is the vertical swing, any other the horizontal one; else the enum at `0x05` as the horizontal swing. The off value is the one named 關, 停 or 固定, else `0`; the on value is the first other one named 開 or 擺, else the first other one. An enum without both is no oscillation. Reading it, any value but the off one counts as oscillating, so lists of angles work |
| Mode | The first enum named 模式 that is neither the speed nor an oscillation; else the enum at `0x01` when that is neither |
| nanoe | By name, as for the other types |

Ion, light, timers, temperature and humidity are ignored. Without a command list only power is known. The fan uses the `swing_v`/`swing_h` profile keys of the climate louvres, so no new key was needed.
### Writes

One `kb_core` change can become several codes. They are sent in this order: power on, mode, setpoint, fan, louvres, features, target humidity, power off. Each write goes to the module first. A write the module refuses or can't receive is sent to the cloud. A climate setpoint is rounded to a whole degree and clamped to the model's range.

## Polling

- A unit reached locally is polled every 20 s with one read-all request. A unit reached through the cloud is polled every 60 s with a status request for the codes its profile uses.
- A local reply that holds none of those codes, a refused request, or a module that can't be reached sends that poll to the cloud. The unit is then shown as reached through the cloud until the module answers again.
- Codes the reply doesn't mention keep their last value.
- Without a signed-in account, units with a known module keep working locally; only the cloud fallback is gone (proposed).

## Memory (proposed, not measured)

| What | Size |
|---|---|
| Unit task stack | 6 KB (no TLS in unit tasks) |
| Cloud task stack | 8 KB, only while cloud work is pending |
| Device-list parser, during discovery only | about 4.5 KB (a 3 KB capture buffer and 1 KB for the command list being read), plus about 290 bytes per device and 310 per model, at most 32 devices and 16 models |
| Per unit, besides its task | about 600 bytes (the unit's resolved profile and addresses) |
| Module table | 8 entries, under 0.5 KB |

## Fixtures

`test/fixtures/panasonic/` holds synthesized replies: a device list with a dehumidifier, two purifiers, two air conditioners (one of them with a non-MAC GWID), a heat exchanger, a fan (12 speeds as a range, side-to-side oscillation, a timer) and a washer; a status reply; sign-in and error replies; a `/device.xml`; and SSDP answers. GWIDs and auth values are made up, and addresses are from the documentation range `192.0.2.0/24`. The command lists follow the structure of the reference's examples.

## Open points

- **Unverified against real devices**: climate fan, louvre, nanoe X and powerful codes; the dehumidifier humidity setter; the purifier's current codes; everything about heat exchangers (the reference has no captured command list for one, so the tests use lists synthesized from its accessory); everything about fans (no public command list exists, so the codes are TaiSEIA's generic registers and the tests use synthesized lists); RefreshToken1; the reply to a wrong password; and whether SSDP answers reach the bridge on every network.
- **Non-MAC GWIDs** (built-in Wi-Fi models) need an ID rule, for example a hash of the GWID, before they can be added. They have no local module, so they would be cloud-only units.
- **Profiles after a firmware update**: a unit keeps the profile resolved when it was added. A later discovery could refresh it, which needs a way for an integration to update an added unit's document.
- **Local units after sign-out**: they keep working without the account. Signing out could instead stop them; that needs a decision.
