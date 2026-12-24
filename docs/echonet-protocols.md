# ECHONET Lite protocol

ECHONET Lite is the Japanese standard for home appliances on a home network (ISO/IEC 14543-4-3), published by the ECHONET Consortium. Air conditioners sold in Japan answer it over Wi-Fi, without an account, the maker's cloud or the internet: energy management controllers (HEMS) use it. One integration, `kb_int_echonet`, therefore reaches units of several makers. The first target is **Panasonic's Eolia** (owner's decision, 2026-12-23), which has no other local interface; its app's cloud may follow for what ECHONET Lite doesn't offer.

Written from the consortium's published documents (the communication specification, and the machine-readable appendix of device objects), with what open-source clients report about real units: pyhems and hems_echonet_lite, pychonet and echonetlite_homeassistant, and eolia_hems. Run on an ESP32-S3 against a stand-in node on 2026-12-24: finding, adding, reading, commands, notifications, a new address, a node that answers a few properties at a time or refuses one, one without an identification number, and a restart of the bridge. It ran with HomeKit and with Matter, where the unit kept its endpoint through a restart and a new address, with no controller paired to either. **Never run on another chip, or against a real unit.**

The code is split as in the other integrations: `src/el_proto.c` holds everything that can be pure C (frames, property maps, identities, the air conditioner class both ways) and is host-tested in `test/host/test_echonet.c`; `src/el_net.c` is the bridge's one socket; `src/kb_int_echonet.c` is discovery, the units, and the kb_core glue.

| | |
|---|---|
| Integration | `echonet`, brand "ECHONET Lite", protocol "ECHONET Lite" (confirmed by the owner, 2026-12-24) |
| Unit ID | `echonet:<hash of the identification number, 16 hex digits>-<class and instance, 4 hex digits>`, never changes ([below](#identity)) |
| Kind | `climate`, for the home air conditioner class |
| Bridges | full only |

## Which units

- **Panasonic Eolia**: the models with built-in wireless LAN from 2018 on, and those with the adapters CF-TA9 (with its gateway), CF-TA10 and CF-TA11. On **models from 2026 on, HEMS must first be turned on with the remote control** (Menu, HEMS, or 遠隔 and HS, by series). Older ones answer once they are on Wi-Fi, which the router's WPS button is enough for.
- **Other makers**: any unit that answers the home air conditioner class. The bridge names Hitachi, Sharp, Mitsubishi Electric, Daikin, Panasonic, Toshiba, Corona and Fujitsu General by their codes; others are controlled the same way and named by the standard.
- **One controller at a time.** Panasonic says its air conditioners don't support several ECHONET Lite controllers. A home with an AiSEG, or with ECHONET Lite in Home Assistant, should use one of them.
- Air purifiers, ventilators and other air devices that answer are listed as not supported. Anything else on the network (lights, solar, water heaters) isn't listed.

## Transport

UDP port 3610, both ways. **A node answers to port 3610 whatever port asked**, and Eolia units answer nothing sent from another port, so the bridge has one socket, bound to 3610, for everything:

- It is open while a unit of this integration is open or a search runs, and closed otherwise, with the task that receives from it.
- It has joined the multicast group `224.0.23.0` on the home network's interface, where nodes announce changes.
- An answer goes to whoever asked: by transaction ID, the node's address and the object.
- **One request at a time per node.** Several units behind one gateway take turns, as adapters are often slower than the protocol allows.
- A request unanswered after half its time is sent once more, since datagrams get lost. A write states values rather than changes, so one that arrives twice does no harm.

### Frame

| Bytes | Field | |
|---|---|---|
| 2 | EHD | `10 81`: ECHONET Lite, format 1 |
| 2 | TID | repeated in the answer |
| 3 | SEOJ | who sends: the bridge is a controller, `05 FF 01` |
| 3 | DEOJ | who is meant: `01 30 01` the first home air conditioner, `0E F0 01` the node itself |
| 1 | ESV | the service, below |
| 1 | OPC | how many properties follow |
| n | | EPC (which property), PDC (its length), EDT (its data), for each |

| ESV | |
|---|---|
| `61` SetC, `62` Get | what the bridge sends |
| `71` Set_Res, `72` Get_Res | accepted |
| `51` SetC_SNA, `52` Get_SNA | at least one property was refused. In an answer to a write, those refused come with the data sent, those accepted without; in an answer to a read, the refused ones are empty |
| `73` INF, `74` INFC | a node announces values; INFC wants `7A` in return, which the bridge sends, with the same properties empty |

The bridge doesn't serve a node profile: it doesn't announce itself, and leaves other nodes' reads unanswered. Clients that do the same work with the units they were tried on.

## Finding units

- **Search**: a Get of `83` (identification number) and `D6` (instance list) to the node profile, by multicast, sent twice within three seconds. Each object of a class for the air is then asked for its maker (`8A`) and product code (`8C`), for its name in the list: "Panasonic CS-X404D2", or the maker and the last four digits of the MAC address.
- **Enter IP Address** asks one address the same.
- Some nodes answer only the first property of a read. What an answer leaves out is asked of the node alone; one that still doesn't say it isn't listed this time.
- A unit that failed three polls in a row is searched for by its [identity](#identity), at most every ten minutes, and its new address stored. So a router that gives out other addresses costs a unit a few minutes, never its ID, and nobody has to pair again ([homekit-matter.md](homekit-matter.md#what-a-pairing-rests-on)).

### Identity

The node profile's identification number (`83`) is 17 bytes: `FE`, the maker's code (3 bytes), and 13 bytes of the maker's own, which stay the same for the life of the unit. The unit's ID is `echonet:`, a 64-bit hash (FNV-1a) of those 17 bytes, and the object's class and instance: 29 characters, so it fits Matter's `UniqueID` whole, and two units of one node differ there too.

A node is known by its MAC address instead, `echonet:m<12 hex digits>-<class and instance>`, when it has no such number, its 13 bytes are all alike, or it doesn't begin with `FE`: a `00` there was never set, and earlier versions of the specification had other forms, one of them drawn at random. Without either the unit isn't listed.

Which of the two a unit gets is for good, so it never hangs on a lost or a short answer: a node that didn't give its number is asked for that alone, and only its own refusal counts as having none.

## Properties

What a unit can do comes **only from its property maps**, never from its model: `9F` lists what can be read, `9E` what can be written. A map of up to 15 properties is a count and a list; a longer one is a count and 16 bytes, where bit *b* of byte *n* stands for the property `0x80 + 16b + n`.

All objects:

| EPC | | Use |
|---|---|---|
| `80` | on `30`, off `31` | power |
| `84` | W, 2 bytes | power drawn, when the unit has it |
| `85` | 0.001 kWh, 4 bytes, up to 999,999,999 | energy ([architecture.md](architecture.md#energy)): kb_core keeps the total when it starts again |
| `8A` | 3 bytes | the maker, for the home apps' manufacturer |
| `8C`, `8D` | 12 characters each | model and serial number. Some give a placeholder (`CS-0000OOOO`), which counts as none |
| `8F` | saving `41`, normal `42` | Econo |

Home air conditioner, `0130`:

| EPC | Values | Use |
|---|---|---|
| `B0` | `41` auto, `42` cool, `43` heat, `44` dry, `45` fan, `40` other | mode. "Other" is a mode of the maker's own: the last one known stays |
| `B3` | 0 to 50 °C, `FD` unknown | target, one for every mode, whole degrees. Offered from 16 to 30°, or wider when the unit is set beyond that |
| `BB`, `BE` | signed °C, `7E` can't be measured, `7F`/`80` out of range | room and outdoor temperature |
| `BA` | %, `FD` can't be measured | room humidity |
| `A0` | `41` auto, `31` to `38` | fan, below |
| `B2` | `41` normal, `42` high speed, `43` silent | Powerful, and the quiet speed of units without one in `A0` |
| `A1` | automatic louvres: `41` both, `42` none, `43` vertical, `44` horizontal | swing, for units without `A3` |
| `A3` | swing: `31` off, `41` vertical, `42` horizontal, `43` both | swing |
| `A4` | `41` top, `44`, `43` middle, `45`, `42` bottom | where the louvre goes when `A1` ends |

- **Fan speeds.** Nothing says which of the eight a unit has. Panasonic's remote controls have a quiet speed and four, which are `31`, then `32`, `33`, `34` and `36`; for other makers all eight are offered.
- **Panasonic's louvre** has `A1` and `A4` but no `A3`. Swing is its automatic movement, `A1` = `43`. Ending it needs `A1` = `42` and a position in the same write: the one it last stood in, else the middle.
- **Horizontal swing** is offered when the horizontal direction (`A5`) can be written.
- **Fan only** (`45`) is part of the standard; whether an Eolia accepts it isn't known.
- What Eolia units don't offer here: nanoeX, the AI and Econavi modes, the kinds of drying, quiet and powerful operation, and the horizontal louvre. Those are in the app's cloud only.
- `93`, which says whether a command came over a public network, is left alone.

## Reading

Every 30 seconds, the properties above that the unit's map has. A notification changes the state at once, and no read follows it; the next is due 25 seconds after the last.

The specification lets a device limit how many properties it takes in one request. Most answer the first ones and leave out the rest, and some don't answer at all. The bridge starts with 14, takes over the number a shorter answer shows, and halves it when a read goes unanswered twice while the unit still answers for one property. When the bridge first reads a unit, an answer may take 30 seconds (the specification allows 20, and some units were seen to take longer); after that, six.

## Writing

One SetC with every property a change needs; power on comes first, power off last. The accepted values are the unit's state at once. It is read again four seconds later, since a unit accepts a write before it acts on it and still gives the old values meanwhile.

A property refused beside others is sent once more alone, which some adapters need. One refused again, or refused alone, is reported ("Refused property 0xB0").

## Units another integration reaches too

A Daikin or Mitsubishi Electric air conditioner sold in Japan may answer ECHONET Lite beside its maker's own protocol, which offers more. A unit the maker's integration can control is listed there alone ([architecture.md](architecture.md#one-device-two-integrations)). Entering its address under ECHONET Lite lists it here all the same.
