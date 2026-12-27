# Daikin local protocols

This integration talks to Daikin Wi-Fi adapters on the local network only; adapters that have no interface there are reached through the `onecta` integration ([onecta-protocols.md](onecta-protocols.md)) or, in North America, `skyporthome` ([skyporthome-protocols.md](skyporthome-protocols.md)). This page lists what the firmware must support and the device quirks that are already known. Behaviour is ported from [homebridge-daikin-local-platform](https://github.com/tasict/homebridge-daikin-local-platform) (same author, TypeScript): `src/daikin-local.ts` (dsiot), `src/daikin-brp069.ts`, `src/daikin-brp072c.ts`, `src/daikin-airbase.ts`, `src/daikin-skyfi.ts`, and the UDP discovery in `homebridge-ui/discover.js`. It has been tested against real units, so port its behaviour rather than re-deriving it.

## Discovery

- Send the UDP broadcast `DAIKIN_UDP/common/basic_info` from source port 30000 to port 30050. If port 30000 is taken, any source port is used.
- Send it to `255.255.255.255` and to the home network's directed broadcast, because some routers filter the former.
- Repeat the probe 3 times, 1.2 s apart, because UDP replies get lost. The UDP phase takes 45 % of the discovery time, between 1.5 and 4 s.
- Parse each reply like `basic_info`: a comma-separated `key=value` list. Replies are deduplicated by IP and by MAC; at most 16 adapters are kept per scan.
- dsiot, BRP069, AirBase and BRP072C units answer it. SkyFi adapters don't; they are added by address.
- A reply with `en_secure=1` is a BRP072C-style adapter that needs its 13-digit key. It is reported at once, without HTTP.
- A reply with `protocol=DGC`, adapter firmware below 2.8 and no `en_secure` is a **cloud-only** adapter (BRP069C4x). It is listed in the setup flow (`reason: cloud_only`) but cannot be added here.
- **So is one that answers the search and then HTTP 404 to all three probes below** (from 1.0.2): BRP069C8x adapters answer `common/basic_info` over UDP like an older one, without `protocol=DGC`, and serve nothing over HTTP. Only a 404 to dsiot, to BRP069 and to AirBase says that; an adapter that is silent or busy is left unsettled, as before.
- The unit name in `basic_info` is URL-encoded UTF-8. Decode it before showing or storing it. When it is malformed, the raw text is kept; when it is empty, the name is `Daikin` plus the last 4 MAC digits.
- Every other unit is then probed over HTTP until the discovery time runs out, each request waiting at most 2 s: dsiot (`POST /dsiot/multireq`; an HTTP 429 also means dsiot), then BRP069 (`common/basic_info` and `aircon/get_control_info` with `ret=OK`), then AirBase (the same under `skyfi/`). A unit whose protocol isn't settled in time is reported without one, and its first poll finds it.

### Adding by address

`probe` takes `host`, `host:port` or `[v6]:port`:

- A port other than 80 and 443 means SkyFi: `ac.cgi` with an empty password. Anything that answers HTTP there is reported as a SkyFi unit that needs its password, or as ready if it answers with its state.
- Otherwise, when the host is an IPv4 address, the UDP probe is sent to the address itself. An answer is handled as in discovery.
- With port 443, that is all: a host name, or an address that doesn't answer the UDP probe, finds nothing.
- Without a UDP answer, and with no port or port 80, the HTTP probes above run on port 80. If none answers and no port was given, SkyFi is tried on port 2000.

### Credentials

- BRP072C: the key must be 13 digits. `GET https://<ip>/common/register_terminal?key=<key>` with this bridge's `X-Daikin-uuid`; HTTP 200 accepts it, HTTP 403 rejects it.
- SkyFi: `ac.cgi?pass=<password>`. An answer with `opmode` accepts it; any other HTTP answer rejects it.
- Keys and passwords never appear in the log; requests are logged by path only.

## Protocol families

| Family | Transport | Requests | Notes |
|---|---|---|---|
| **dsiot** (adapter firmware 2.8.0 and later) | HTTP | `POST /dsiot/multireq` with JSON | Nested response tree addressed by resource path (`fr`) and property path (`pn`) |
| **BRP069** (older adapters) | HTTP | `GET /common/basic_info`, `/aircon/get_control_info`, `/aircon/get_sensor_info`, `/aircon/get_model_info`, `/aircon/set_control_info` | Comma-separated `key=value` replies; `ret=OK` marks success |
| **AirBase** (BRP15B61, ducted) | HTTP | BRP069 paths with a `skyfi/` prefix | Different mode numbering, 3 fan speeds plus a separate auto flag, fixed parameter set on every write |
| **BRP072C** (secure adapters) | HTTPS | BRP069 paths, plus `X-Daikin-uuid` header | Register once with `GET /common/register_terminal?key=<13 digits>`. A wrong key returns HTTP 403 |
| **SkyFi** (ducted) | HTTP, port 2000 | `ac.cgi`, `zones.cgi`, `set.cgi`, `setzone.cgi` | Password as the first query parameter `pass`; `&`-separated replies; no MAC address |

A unit's protocol is stored in its cfg (`proto`) when it is added. A unit stored without one (the discovery deadline passed) is probed on its first poll in the order above, and the result is saved. A stored key means BRP072C, a stored password SkyFi. A `proto` value this firmware doesn't know (written by a newer one) is kept as it is; the protocol is then detected again on every start without overwriting it.

### The unit's cfg

The integration's object in the unit document. Keys are only ever added, never repurposed, and keys this firmware doesn't know are kept.

| Key | Type | Meaning |
|---|---|---|
| `ip` | string | Address of the adapter, IP or host name. Updated when the adapter is found at a new address |
| `port` | number | Only when not the protocol's default (80, 443 for BRP072C, 2000 for SkyFi) |
| `proto` | string | `dsiot`, `brp069`, `airbase`, `brp072c` or `skyfi`; missing until settled. A [reduced bridge](architecture.md#full-and-reduced-bridges) runs `dsiot` only |
| `key` | string | BRP072C adapter key, 13 digits |
| `pass` | string | SkyFi password, at most 64 bytes |
| `whole` | bool | The unit refused a half-degree setpoint and took the whole one: setpoints are rounded to whole degrees |

Unit IDs are `daikin:<adapter MAC, 12 lowercase hex digits>`. SkyFi reports no MAC, so its ID is `daikin:skyfi-<host>`: the host lowercased, its dots and other non-alphanumeric characters turned into `-`, with `-<port>` appended for a port other than 2000. SkyFi reports no name either, so a SkyFi unit is called `Daikin SkyFi` until it is renamed.

## Rules that bite

- **One request at a time per unit, with a minimum gap.** dsiot controllers answer bursts with HTTP 429, so use about 500 ms between requests to the same unit. The BRP069 family copes with about 150 ms. Separate units must not wait behind each other's polling.
- **BRP069 writes send the full state.** `set_control_info` needs `pow`, `mode`, `stemp` and `shum` (plus fan and direction where supported) in one request. Re-read the control info, merge the change, and send everything. If the pre-read lacks `pow`, `mode` or `stemp`, send nothing. Several changes that arrive together (HomeKit writes power, mode and setpoint as separate events) are merged into one write.
- **Half-degree setpoints.** Some BRP069 units refuse half degrees with `PARAM NG`. Retry once with the value rounded to a whole degree, and remember for that unit that it only takes whole degrees.
- **dsiot write results.** HTTP 200 does not mean success. Check the `rsc` code for each target: 2xxx means accepted, 4xxx means refused. A unit acknowledges properties it doesn't have and ignores them, so check that a property exists before writing it. For example, some units have no Auto-mode setpoint.
- **dsiot encodings.** Setpoints are hex of the temperature × 2. Indoor and outdoor readings are little-endian two's complement. Mode, fan and swing values live under mode-dependent property keys. See the reference implementation for the exact keys.
- **BRP072C registration slots.** An adapter keeps about 10 registered terminals. Derive the `X-Daikin-uuid` deterministically, for example from the bridge's MAC, so reflashing does not use up a slot. Register again after any failed request, because an adapter reboot forgets the registration.
- **Fetch only what you need from dsiot.** The whole `/dsiot/edge` tree is about 28 KB of JSON. Poll only the resources needed, and parse in a streaming or bounded way to fit ESP32 RAM.

## What the firmware does

### Requests

- One session per poll or command. Over plain HTTP every request asks for `Connection: close`, since small adapter servers handle kept connections badly. Over HTTPS the connection is kept for the session, and a kept connection that fails at once is retried on a new one.
- The User-Agent is the official app's. dsiot posts send `Accept: application/json; charset=UTF-8`.
- A reply without `Content-Length` (and not chunked) ends when the adapter closes the connection. `esp_http_client` reports that as incomplete data; the integration takes it as the whole reply.
- kb_core polls each unit every 30 s. It keeps the gap before a poll or command; the integration keeps it between the requests inside one (150 ms for the BRP069 family, 500 ms for dsiot, 300 ms for SkyFi).
- Finding the protocol of a unit stored without one gives each request at most 5 s, and the whole detection at most 15 s. During discovery and when adding by address, each request gets at most 2 s, except the SkyFi check by address, which gets 4 s.
- Requests time out after `CONFIG_KB_INT_DAIKIN_TIMEOUT_MS` (20 s) per connect and per read.
- Each reply is collected in one buffer that grows to at most `CONFIG_KB_INT_DAIKIN_MAX_REPLY` (16 KB). A larger reply fails the request ("Reply over 16 KB"), except dsiot metadata, which is then skipped.
- Errors shown on the unit page include, for example: `Timeout after 20 s`, `Connection failed`, `Connection failed (TLS -0x<mbedTLS code>)`, `No answer (…)`, `HTTP <status>`, `HTTP 429, retried after 2 s`, `Refused by the unit (rsc <n>)` or `(ret=<ret>)`, `Another adapter answers at <ip>`, `No TLS slot free`, `Adapter key needed`.

### dsiot

- Replies are read in place by a small JSON scanner; no JSON tree is built, so a reply costs its own size and no more.
- The first poll reads the adapter info (`adp_i`, `adp_d`, `dev_i`), then the indoor and outdoor status resources without `filter=pv`, which carry the metadata (`md`) as well as the values. Other polls read both status resources with `filter=pv` in one request. The adapter info is read again every 60 polls and after a failed poll, the metadata every 720 polls. Only one unit at a time reads metadata; a unit that finds another reading it uses `filter=pv` and tries next poll.
- The MAC in `adp_i` must match the unit ID, otherwise the poll fails with "Another adapter answers at <ip>".
- HTTP 429 is retried once after 2 s.
- Metadata: the mode property's `mx` is a little-endian bitmask of accepted mode codes; the setpoint properties' `mi`/`mx` give the range (their union is the unit's range, 10–32 °C when unknown); a swing property is offered when it exists and its `mx` accepts code `0x0F`; the outdoor power property's `md.st` is the step (low nibble × 10^(signed high nibble)). Missing metadata means "allowed".
- Mode codes (first byte of `e_3001/p_01`): 0 fan, 1 heat, 2 cool, 3 auto, 5 dry. Fan codes: `0A` auto, `0B` quiet, `03`–`07` levels 1–5. Swing is on when the first byte is `0F`.
- Readings: room temperature `e_A00B/p_01` (whole degrees), humidity `e_A00B/p_02` (0–100, else absent), outdoor temperature `e_1003/e_A00D/p_01` (half degrees), all little-endian two's complement.
- Compressor: run flag `e_1003/e_2006/p_01` and frequency `p_04` must agree. `00` with 0 Hz (or no frequency) is stopped; `01` with a frequency above 0 is running, but only on a single split (`dev_i` `is_multi=0`, `n_inu=1`), since otherwise the outdoor unit may run for another room. Anything else is unknown.
- Live power: with `adp_i` `func/en_ipower=1` and the metadata step known, the 3-byte little-endian count `e_1003/e_A005/p_01` times the step, in watts.
- Energy meter: `e_1003/e_A005/p_05`, a 3-byte little-endian count of `md.st` steps in kWh (`st` 241 = 0.1 kWh), which goes back to 0 past `md.mx` (`9F8601` = 99999, so after 9999.9 kWh). It belongs to the outdoor unit, so it is the unit's own only on a single split (`dev_i` `is_multi=0`, `n_inu=1`): only then does the unit report energy (`caps.energy`). kb_core turns the readings into a total that only grows ([architecture.md](architecture.md#energy)).
- Energy per day and month: units with the meter read `{"requests":[{"op":2,"to":"/dsiot/edge/adr_0100.i_power.week_power?filter=pv"},{"op":2,"to":"/dsiot/edge/adr_0100.i_power.year_power?filter=pv"}]}` (about 500 bytes back) at the first poll and every 30 polls (a quarter of an hour), and four polls later after a failure. `i_power` alone answers `rsc` 4041, and the whole `/dsiot/edge` tree is about 27 KB, so neither is read; an adapter that refuses the narrow paths isn't asked again until the unit opens again.
  - `week_power`: `datas`, the last 7 days in Wh (100 Wh steps), oldest first and today last; `datas2`, the 7 days before them; `today_runtime`, minutes.
  - `year_power`: `this_year` and `previous_year`, kWh per month (whole kWh, cut down), January first. Only December readings have been seen (twelve entries), so whether `this_year` always has twelve or as many as months so far is unverified; the bridge reads the month's own slot, right either way.
  - The figures are the adapter's own, by its calendar. Today is `datas`' last entry. This month is its slot in `this_year`, or the sum of the days since the 1st when that is more, until the 14th (the days since the 1st are all in the two lists). The largest such sum still counts for the rest of the month, since whole kWh cut down can be less. Without the date (the bridge's clock not set) there is no month figure.
  - The date of the figures comes from the bridge's clock moved by `adp_d` `timz/tmdf` (the unit's offset from UTC in minutes, read with the adapter info). When it turns, the next poll reads again; if the adapter's days haven't moved on yet (its clock is behind), the figures stay the old day's and the read is tried four polls later, up to five times. No figure is made up in between, so Home Assistant sees today go back to zero once.
  - The meter's count must be at most `md.mx`; `FFFFFF` or more is no reading, so it can't pass for a meter that started again.
- Writes, each one request to the indoor resource, checked by its `rsc` (2xxx accepted; a reply without one counts as accepted):
  - settings: `e_3003/p_2D` = `02` plus the `e_3001` properties for the mode the unit is in after the change: mode, setpoint (`round(t × 2)` as 2-digit lowercase hex; the cooling setpoint also sends `p_0B=0A` and `p_0C=01`), fan speed, swing (first byte flipped, the rest kept, `0000` when there is none);
  - power: `e_3003/p_2D` = `00` (on) or `01` (off) plus `e_A002/p_01`;
  - Econo and Comfort: `e_3003/p_24` and `p_1D` alone.
  Switching off goes first and switching on last. Only properties the status reported are written. A setpoint may be written for another mode than the current one.
- Powerful is not offered: every local write to `e_1003/e_3002/p_44` was refused on the units tested.

### BRP069, AirBase, BRP072C

- A poll reads `basic_info` and `model_info` once (`basic_info` again every 120 polls and after a failed poll, for the LED, the firmware and the MAC), then `get_control_info` and `get_sensor_info`. The MAC in `basic_info` must match the unit ID.
- Modes: BRP069 reads 0, 1 and 7 as auto, 2 dry, 3 cool, 4 heat, 6 fan, and writes auto as 0. AirBase: 0 fan, 1 heat, 2 cool, 3 auto, 7 dry.
- Setpoint per mode from the memory keys: BRP069 `dt1` auto, `dt2` dry, `dt3` cool, `dt4` heat; AirBase `dt1` heat, `dt2` cool, `dt3` auto, `dt7` dry. `stemp` wins for the current mode. Range 10–32 °C.
- Fan: BRP069 `f_rate` `A` auto, `B` quiet, `3`–`7` levels 1–5, offered when `f_rate` is reported. AirBase has three speeds, offered as levels 1–3 (`f_rate` 1, 3, 5), or two (`frate_steps=2`: 1 and 5), plus the separate `f_auto` flag; fan control is off with `en_frate=0` or `en_linear_zone=1`, auto with `en_frate_auto=0`. These flags are read from `model_info`, `basic_info` or the control info, whichever has them.
- Swing: split `f_dir_ud`/`f_dir_lr` (`S` or `0`) when reported, else the combined `f_dir` (0 off, 1 vertical, 2 horizontal, 3 both), which offers both axes. AirBase has no swing.
- Writes re-read the control info, put the change on top, fill what the change leaves out from the per-mode memory of the mode after the change (`dt`, `dh`, `dfr`, and AirBase `auto<mode>`), and send `pow`, `mode`, `stemp`, `shum`, plus `f_rate` and the vane keys the unit reports. AirBase always sends `f_airside`, `f_auto`, `f_dir`, `f_rate` (one character), `lpw=` (empty), `mode`, `pow`, `shum` and `stemp`. Nothing is sent when the control info lacks `pow`, `mode` or `stemp`.
- Choosing a mode switches the unit on, unless the same change switches it off. A setpoint can only be set for the mode the unit is in (or is put in by the same change).
- Setpoints are sent as `%.1f`, rounded half up to 0.5 °C, or to whole degrees for a unit marked `whole`.
- `PARAM NG` retry: only for a change of the setpoint alone, to x.5 strictly between 18 and 30 °C, in a mode with a setpoint, on a unit not known to take half degrees. The control info is read again; if any key of the refused command changed meanwhile, there is no retry. Otherwise the same command goes again with the setpoint rounded half up. The next poll settles it: a retried value read back marks the unit `whole` (saved in cfg), an accepted half degree read back marks it as taking half degrees (until restart).
- Special modes, offered when the control info has `adv`: Powerful (`set_special_mode?spmode_kind=1&set_spmode=0|1`), Econo (`spmode_kind=2`) and Streamer (`en_streamer=0|1`), read from the `/`-separated `adv` codes `2`, `12` and `13`. The adapter LED, offered when `basic_info` has `led`: `common/set_led?led=0|1`.
- Compressor: only "stopped", when `cmpfreq` is 0 after it was seen above 0. Nothing says whether the outdoor unit runs for another room.
- AirBase: every path under `skyfi/`. Outdoor temperature only when `otemp` is a number.
- BRP072C: the same over HTTPS on port 443, with `X-Daikin-uuid` on every request. The uuid is a version 3 UUID (OID namespace) of `kazebridge32-<bridge MAC>`, written as 32 hex digits. `register_terminal` runs before the first request of a unit task and again after any failed request. A session (one poll or command) takes one of kb_core's TLS slots at its first request and holds it until the session ends; with no slot free in time, the poll or command fails with `No TLS slot free`. The unit task gets 8 KB of stack instead of 5 KB.

### SkyFi

- `ac.cgi?pass=<password>` is the state: `&`-separated, `opmode` 1 on; `acmode` 1, 3 and 9 auto, 2 heat, 4 dry, 8 cool, 16 fan; `settemp` the one setpoint for every mode with one; `fanspeed` 1–3, offered as levels 1–3, with `fanflags=3` meaning automatic; `roomtemp`; `outsidetemp`.
- `set.cgi?pass=…&p=1&t=<°C>&f=<speed>&m=<acmode>` takes the whole state, from a fresh read with the change on top; the fan is speed + 4 while automatic. Switching off is `p=0` alone, and a setpoint or fan change while the unit stays off is not sent. Choosing a mode switches the unit on. Setpoints are whole degrees. The answer must be the new state.

### Moved adapters

With `CONFIG_KB_INT_DAIKIN_REDISCOVER`, a unit that failed 3 polls in a row with a timeout or connection failure, or that found another adapter at its address, is looked for by its MAC with a 3 s UDP discovery, at most every 10 minutes and only when no discovery is running. When it answers at a new IP, cfg `ip` is updated and saved, and the poll is tried again.

### Not ported yet

- BRP069 energy history (`get_week_power`/`get_year_power`), which also needs the adapter clock.
- Zones (AirBase `get_zone_setting`, SkyFi `zones.cgi`/`setzone.cgi`).
- Demand control (BRP069 `get_demand_control`).
- dsiot motion detection (`e_3003/p_27`), outdoor unit quiet, the humidify mode (`0800`).

## ESP32-specific risks

- **BRP072C TLS.** The Node.js implementation needs legacy TLS options to talk to these adapters: TLS 1.0 allowed, legacy renegotiation, `SECLEVEL=0`, certificate not verified. mbedTLS supports TLS 1.2 and 1.3 only. The firmware asks for TLS 1.2 without certificate verification (no CA given, with `CONFIG_ESP_TLS_INSECURE` and `CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY`). A server without renegotiation info is accepted, so that option needs no counterpart. Public reports show both kinds of adapter: some negotiate TLS 1.2 with `ECDHE-RSA-AES128-GCM-SHA256`, which the bridge offers, together with the RSA key exchange and SHA-1 signatures for older firmware ([architecture](architecture.md#tls-for-old-adapters)), and some offer TLS 1.0 and 1.1 only, which no version of the bridge can reach (the key check then says that no secure connection came about, and Logs shows `TLS -0x6e80`). Registering, polling and commands ran on an ESP32-S3 against a stand-in with TLS 1.2 (2026-12-22); no real BRP072C has been tried.
- **Unverified on hardware:** dsiot settings written together in one `e_3001` request (the reference sends each change on its own), `filter=pv` on the outdoor resource, and the HTTP 429 retry timing.
- **Memory.** Each TLS session costs tens of KB. kb_core's bridge-wide TLS slots (`CONFIG_KB_TLS_SLOTS`, 2 without PSRAM) bound how many BRP072C sessions, MQTT over TLS, cloud sessions and update downloads are open at once; whether that number fits the RAM budget is still to be measured.
- **Clock.** Some BRP069 features (energy history) depend on the adapter's clock. The bridge needs SNTP before it can set it.

## Climate kind

This integration is the `kb_int_daikin` component ([architecture.md](architecture.md#integrations)). Its drivers translate, at their boundary, to and from the brand-neutral `climate` kind defined by `kb_core`, as the reference implementation does with its shared mode and fan-speed codes:

- power, mode (auto, cool, heat, dry, fan), setpoint per mode, fan speed (auto, quiet, levels), swing per axis;
- room temperature, outdoor temperature, humidity where present;
- compressor activity (running, stopped, unknown), which drives "heating", "cooling" and "idle" in HomeKit and Matter;
- capabilities: which modes, fan speeds, swing axes and optional features the unit has.

The HomeKit, Matter, MQTT and web layers only ever see this kind, never a Daikin protocol. Unit IDs are `daikin:<adapter MAC>`, or `daikin:skyfi-<host>` for SkyFi, which has no MAC.
