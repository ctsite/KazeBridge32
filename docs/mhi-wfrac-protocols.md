# Mitsubishi Heavy Industries WF-RAC protocol

Mitsubishi Heavy Industries sells a Wi-Fi module for its home air conditioners, the **WF-RAC**, together with the **Smart M-Air** app (Japan, Europe and other regions). The module plugs into the indoor unit's CNS connector and answers a small JSON API on the local network, so under the local-first rule `kb_int_mhi` reaches these units locally: none is marked as reached through the cloud, and every one that answers counts for the OTA self-test.

This is a different product from the AIRMON controller sold in Taiwan, which has no known local API ([airmon-protocols.md](airmon-protocols.md)).

The behaviour below follows the community's module reference and the Home Assistant integration built on it (pywfrac): what the module does was read from its firmware and the official app there, and observed on real units. The bridge's implementation was first run against real modules by a tester during the 0.5.0 betas (2026-12-20), who reported it working.

The code is split as in the other integrations: `src/mhi_proto.c` holds everything that can be pure C (envelopes, replies, the state blob both ways, the account rule, the mapping) and is host-tested in `test/host/test_mhi.c`; `src/mhi_http.c` is the transport and `src/kb_int_mhi.c` the kb_core glue.

## Finding a module

- mDNS service `_beaver._tcp`, port 51443. The instance name is the module's MAC address in lowercase hex without colons. There is no other discovery.
- Discovery asks mDNS for `_beaver._tcp`, then sends `getDeviceInfo` to each answer while time allows. A module that doesn't answer in time is still listed, under its mDNS name; the first poll finds out the rest.
- "Enter IP Address" sends `getDeviceInfo` to the address (port 51443 unless one is given).
- A unit whose module stops answering is looked for again by its mDNS name, after three failed polls in a row and at most every ten minutes; a new address is stored.

| | |
|---|---|
| Integration | `mhi`, brand "Mitsubishi Heavy Industries", protocol "WF-RAC" |
| Unit ID | `mhi:<airconId in lowercase>` (the module's MAC-derived id), never changes |
| Kind | `climate` |
| Bridges | full only: HTTPS modules need a TLS handshake |

## Transport

`POST <scheme>://<ip>:51443/beaver/command/<command>` with a JSON body. Older modules (`WF-RAC`) speak plain HTTP, newer ones (`WF-RAC-HTTPS`, `WCBN4612L`) HTTPS with a self-signed certificate and an old TLS stack. The bridge tries HTTP, then HTTPS, keeps the one that answers in the unit's settings (`scheme`), and asks for TLS 1.2 without checking the certificate. HTTPS modules take only the RSA key exchange (a public report names `AES128-GCM-SHA256`), which mbedTLS 4 no longer has, so the build adds it back for these connections ([architecture](architecture.md#tls-for-old-adapters)); 0.7.0, the first release on mbedTLS 4, can't connect to them. A read whose stored scheme no longer connects tries the other one; a write never does.

- One connection per request, closed after the answer: the module serves one connection at a time, and a connection that sends nothing stalls it for about 18 s.
- One request at a time per unit, at least a second apart; each waits up to 20 s.
- The answer is parsed as JSON whatever its `Content-Type`, and on any HTTP status.

Every request carries the same envelope:

```json
{"apiVer": "1.0", "command": "getAirconStat", "deviceId": "<device id>",
 "operatorId": "<operator id>", "timestamp": 1766200000, "contents": {"airconId": "<airconId>"}}
```

- `timestamp` is the wall clock in Unix seconds. The module has no clock of its own and sets it from every request, so the bridge sends nothing until its clock is set (the unit shows "Waiting for the clock").
- `operatorId` is a UUID and `deviceId` a name of at most 36 characters (the module keeps no more), both derived from a hash of the bridge's MAC address, so they stay the same across restarts and updates.
- `getDeviceInfo` has no `contents`; every other command needs `airconId`.

The answers carry `result` (0 for success) and `contents`.

| Command | `contents` | Used for |
|---|---|---|
| `getDeviceInfo` | none | `airconId` and `macAddress`, when discovering and when a unit has neither |
| `getAirconStat` | `airconId` | every poll |
| `setAirconStat` | `airconId`, `airconStat` | commands |
| `updateAccountInfo` | `accountId`, `airconId`, `remote` 0, `timezone` | registering before writing |

`result` codes: 1, 11 and 12 on a write mean another client holds the write lock or the indoor unit declined (1 on `getAirconStat` means the module had no fresh data); 2 means not registered (on `updateAccountInfo`: the four account slots are full); 10 is an internal error; 20 means the firmware wants the other account format.

## State

`getAirconStat` answers `airconStat`, a base64 blob of two blocks: a COMMAND block (18 state bytes, a segment count, 4-byte segments, a CRC16) and a RECEIVE block of the same shape, which holds the unit's state. The RECEIVE block starts at `data[18] * 4 + 21`. Its 18 bytes are the indoor unit's CNS/SPI frame:

| Byte | Read as |
|---|---|
| 0 | model number: `& 0x7F` |
| 2 | power `(& 0x03) == 1`; mode `& 0x3C`: auto 0x00, dry 0x04, cool 0x08, fan 0x0C, heat 0x10; up/down swing `(& 0xC0) == 0x40` |
| 3 | fan `& 0x0F`: auto 7, levels 1-4 as 0, 1, 2, 6; up/down position `(>> 4) & 3` |
| 4 | setpoint × 2 |
| 5 | room temperature, through the indoor thermistor table |
| 6 | error code: `M<nn>` when bit 7 is set, else `E<n>`, `00` for none |
| 9 | compressor running `& 0x02`, defrost `& 0x01` |
| 11 | left/right position `& 0x1F` |
| 12 | left/right swing `(& 0x03) == 1`; 3D auto `(& 0x0C) == 0x04` |

The RECEIVE block's segments carry the indoor temperature (`80 20 <raw>`), the outdoor temperature (`80 10 <raw>`, its own table) and a per-run energy counter (`94 10 <lo> <hi>`, 0.25 kWh steps). The room temperature comes from the indoor segment, else from byte 5.

On units with the legacy bus signature the module overwrites byte 12 with 1, so their left/right vanes and 3D auto are never reported. The bridge offers left/right swing only once a unit has reported a byte 12 other than 1, and remembers that (`lr` in the unit's settings).

Mapping to `climate`: modes auto, cool, heat, dry and fan; one setpoint shared by every mode but fan, 18-30 °C in half degrees; fan auto plus four levels; up/down swing; left/right swing as above; room and outdoor temperature; compressor from byte 9.

## Commands

A command is a `setAirconStat` whose blob holds:

1. A COMMAND block that starts from `00 00 00 00 00 FF 00…` and sets, for each field the change touches, its value **and its set-bit**. A value without its set-bit is ignored, so fields the change doesn't touch are left as they are. Byte 5 stays `FF` (keep the unit's own room sensor).

   | Field | Bytes |
   |---|---|
   | Power | `[2] \|= 0x02`, plus `0x01` for on |
   | Mode | `[2] \|= 0x20 \| mode` (the read values above) |
   | Up/down swing on | `[2] \|= 0xC0`, `[3] \|= 0x80` |
   | Up/down swing off | `[2] \|= 0x80`, `[3] \|= 0x80 \| position << 4` (the last fixed position) |
   | Fan | `[3] \|= 0x08 \| fan` (the read values above) |
   | Setpoint | `[4] = setpoint × 2 \| 0x80` |
   | Left/right swing on | `[12] \|= 0x03`, `[11] \|= 0x10` |
   | Left/right swing off | `[12] \|= 0x02`, `[11] \|= 0x10 \| position` (the last fixed position) |

   Byte 8's bit 0x08 is copied from the state, as the app does.
2. The trailer `01 FF FF FF FF` (one segment with code `FF`: nothing asked) and the block's CRC16.
3. A RECEIVE block describing the state after the change, with the unit's model number in byte 0, the same trailer and its CRC.

The CRC is CRC16-CCITT (polynomial 0x1021, initial 0xFFFF, no reflection, no final XOR) over the block's own bytes, appended little-endian. The answer to `setAirconStat` carries the new state, which the bridge takes as the unit's.

The bridge never polls through `setAirconStat`: every accepted write gives its sender the module's write lock, 60 s on older firmware, during which other clients, the app included, are refused.

When a write is refused with 1, 11 or 12, the answer's `expires` tells when the lock ends. If that is within 15 s, the bridge waits, reads the state again, rebuilds the command on it and sends it once more; otherwise the command fails with "Another app is controlling the unit".

## Accounts on the unit

Writes need the sender to be known to the unit. Reads don't.

- **V1** (older firmware): the bridge registers its own `operatorId` with `updateAccountInfo` (`apiVer` "1.0", `accountId` = the operator id, `remote` 0, `timezone` "UTC") before its first write after a start. The unit has four slots and never frees one by itself; registering the same id again reuses its slot. When the four are taken, the unit shows "The unit's four account slots are full".
- **V2** (firmware from November 2026): every client writes under the unit's own MAC address: `apiVer` "2.0", `operatorId` = `macAddress`, and `setAirconStat` adds a top-level `"opemode": 0`. The app has already registered that account, so the bridge writes straight away and registers (in V2 form) only when a write is answered with 2.

Which one a unit needs follows the app's rule: ZT units (model 3) are V2 from wireless version 40; other units are V2 when their MCU version is 140-199 or 220-299 (`wireless.firmVer` and `mcu.firmVer` in `getAirconStat`). A registration answered with 10 or 20 is tried once in the other format, and a write answered with 20 or 10 is registered and sent once in the other format; either way the format that worked is stored with the unit (`acct`) and kept.

### Not sent

- `deleteAccountInfo`: under V2 it removes the account the app and every other client share. Under V1 the bridge's slot stays taken after the unit is removed; resetting the module's Wi-Fi (holding its button for three seconds) clears all four slots.
- `setNetworkInfo` and `updateFirmware`.
- Operation-data requests (trailer segments other than `FF`) and an external room temperature (byte 5): both are possible, but the first renews the write lock and the second replaces the unit's own room reading.

## Unit settings

The unit's integration object holds `ip`, `port`, `scheme` (`http` or `https`, once known), `aircon_id` and `mac` as the module gives them, `lr` (the unit has reported its left/right vanes) and `acct` (`v1` or `v2`, only when the unit proved to take a format other than the rule's).

## Open

- Run it against real modules of each firmware line (`WF-RAC`, `WF-RAC-HTTPS`, `WCBN4612L`, before and after the November 2026 firmware), including the HTTPS handshake with the bridge's TLS stack, which has run only against a stand-in that offers the module's cipher suite (2026-12-22).
- The `timezone` registered is always "UTC": integrations don't see the bridge's time zone name. Under V1 it is the bridge's own slot; whether the module uses it for anything is not known.
- Whether the module accepts a COMMAND block that sets only the changed fields as the reference says (the app and pywfrac set every field each time).
