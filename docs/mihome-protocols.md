# Xiaomi Home protocols

**Xiaomi Home** (米家, Mi Home) is the app of Xiaomi and of several hundred other makers whose devices run on Xiaomi's platform. This page is the spec of the `mihome` integration (`components/kb_int_mihome`), which reaches the app's devices that treat the air of a room: air conditioners, bathroom and room heaters, dehumidifiers, fans, air purifiers and ventilation.

The account gives the device list, each device's key and its type. The type's public specification says what it can do. Status and commands then go over the home network where the device takes them there, and through Xiaomi's cloud otherwise.

**No device has been tried, and one account only.** Its owner signed in to it from a bridge, and it had no device that treats the air. Besides that, only three things were asked of Xiaomi's servers: an address to sign in at, whether the cloud's hosts answer, and the public specifications of about 2,100 device models, which the specification reader was run over. Everything else was read from other people's programs ([Sources](#sources)). Reports from people with these devices decide what is right ([Not verified](#not-verified)).

| | |
|---|---|
| Integration | `mihome`, brand "Xiaomi Home", protocol "MIoT" |
| Unit ID | `mihome:<device ID>` (the `did`, which the account gives), never changes |
| Kinds | `climate`, `dehumidifier`, `fan`, `air_purifier`, `ventilator` |
| Bridges | full only, since it needs an account |

## Sources

| What | Used for |
|---|---|
| [go2rtc](https://github.com/AlexxIT/go2rtc) at `8d505ad`, MIT | The sign-in, the session, requests to the cloud |
| [hass-xiaomi-miot](https://github.com/al-one/hass-xiaomi-miot) at `10f3979`, Apache-2.0 | Device lists, error codes, which devices answer where |
| [mijia-api](https://github.com/Do1e/mijia-api) at `2cc61f2`, GPL-3.0 | The sign-in on Xiaomi's page, homes shared with an account |
| [micloud](https://github.com/Squachen/micloud) at `dc002b8` and [Xiaomi-cloud-tokens-extractor](https://github.com/PiotrMachowski/Xiaomi-cloud-tokens-extractor) at `c4db715`, MIT | Servers and how requests are signed |
| [python-miio](https://github.com/rytilahti/python-miio) at `9a00e08`, GPL-3.0 | The protocol on the home network |
| [miot-spec.org](https://miot-spec.org/) | The specifications themselves |

The behaviour was taken from them, not their code. Xiaomi's own integration for Home Assistant is licensed for use with Home Assistant only, so neither its code nor its way of signing in is used here.

## Which devices are listed

An account holds everything in a home: lamps, cameras, plugs, scales. **Only devices that treat the air are listed** (user's decision, 2027-01-02), an exception to listing every device an account returns. The log says how many others there were.

What a device is comes from the type the cloud gives it (`urn:miot-spec-v2:device:<type>:…`), and only where there is none from the middle part of its model name:

| Type | Kind | In the model name |
|---|---|---|
| `air-conditioner` | `climate` | `airc`, `aircondition`, `acpartner` |
| `bath-heater` | `climate`, a [bathroom heater](#bathroom-heaters) | `bhf_light` |
| `heater` | `climate`, [heating only](#room-heaters) | `heater` |
| `dehumidifier` | `dehumidifier` | `derh` |
| `fan`, `ceiling-fan` | `fan` | `fan`, `ven_fan` |
| `air-purifier` | `air_purifier` | `airpurifier`, `airp` |
| `air-fresh` | `ventilator` | `airfresh` |

Humidifiers, foot baths, towel rails and infrared remotes are left out. An air conditioner or a fan set up under an infrared remote has the type of the real thing, so it is listed, but as not supported: nothing says whether it is on, and its specification has buttons to press but no switch.

- A device whose specification has nothing the bridge can switch is listed as not supported.
- **A device the app shows as offline is listed but can't be added** (`reason: "offline"`), since nothing could be read from it. One the cloud says nothing about counts as online.
- At most 32 devices are listed (`CONFIG_KB_INT_MIHOME_MAX_DEVICES`).

## Signing in

**The person signs in on Xiaomi's own page**, in a browser tab of its own or on a phone by QR code. The bridge never sees the password, and Xiaomi's page deals with text message codes, picture puzzles and sign-ins through other services by itself.

| Step | Request | Answer |
|---|---|---|
| 1 | `GET https://account.xiaomi.com/longPolling/loginUrl?…&sid=xiaomiio…` | `loginUrl`, the page to open; `lp`, an address to wait at; `timeout`, 300 s |
| 2 | `GET <lp>` | Nothing until the person has signed in; then `userId`, `ssecurity`, `cUserId`, `passToken` and `location` |
| 3 | `GET <location>` | The cookie `serviceToken`, maybe after redirections |

- Answers of the account service begin with `&&&START&&&`, then JSON.
- Step 2 is asked again and again, 8 s at a time: a waiting request holds one of the bridge's TLS connections, and polls of other brands wait at most 10 s for one.
- Step 3 follows at most five addresses, all of them `https`, whole or given as a path. One may be a page that asks the person to confirm something and names the next address in its `skipUrl`. An answer without `ssecurity` has it in the head `Extension-Pragma` instead.
- A task of its own waits (`kb_account_link.c` in `kb_core`), however long the person takes. Phones often stop the settings page while the other tab is open, and the page picks up where the bridge is once it is back ([http-api.md](http-api.md#signing-in-on-a-services-page)).
- The requests carry the `User-Agent` of Xiaomi's app, as in all the programs above, and a random device name that each bridge makes once.

**What is kept**, in a document of its own beside the account's: the user's number, `passToken` and the device name, with the session's `serviceToken` and `ssecurity`. A settings backup contains none of the tokens, so after a restore the person signs in again. Signing out forgets them all. They are stored at the very end, so a sign-in the person gave up leaves nothing behind, and one that can't be stored is reported as failed.

**The session** is renewed with the `passToken` when the cloud refuses it (HTTP 401 or 403, code 2, 3 or -10030, or "auth err"): `GET https://account.xiaomi.com/pass/serviceLogin?_json=true&sid=xiaomiio` with `userId` and `passToken` as cookies, then step 3. A session younger than 5 minutes isn't renewed for one refusal, and a renewal nobody answered is tried again after 30 s. Only when the service says that the `passToken` is no longer good does the account need the person again. A renewal that arrives after a sign-out, or after another sign-in, is thrown away.

## Regions

A Xiaomi account has one user but a separate list of devices on each of Xiaomi's servers, and the app shows the one of the region set in it. **The person can choose the region** before signing in and afterwards (user's decision, 2027-01-02).

| Region | Code | Server |
|---|---|---|
| Taiwan | `TW` | `tw.api.io.mi.com` |
| Mainland China | `CN` | `api.io.mi.com` |
| Singapore (most of Asia) | `SG` | `sg.api.io.mi.com` |
| Europe | `EU` | `de.api.io.mi.com` |
| United States | `US` | `us.api.io.mi.com` |
| India | `IN` | `i2.api.io.mi.com` |
| Russia | `RU` | `ru.api.io.mi.com` |

"Find automatically", the default, asks the servers in this order and takes the first that has an air device. The page then shows which region it was. A server that doesn't answer is passed over; the devices found after it are listed, but the region isn't kept, so the next search asks again. An account that needs a new sign-in, or a limit reached, ends the search at once. So does a region the person chooses meanwhile: what the search still finds isn't listed, and the chosen region is asked next. Each unit keeps the region it was added from, so changing the account's region later doesn't move the units there are.

## Requests to the cloud

`POST https://<server>/app<path>` as a form, with the session in cookies. The JSON goes into the field `data`.

- **Nonce**: 8 random bytes and the time in minutes as 4 bytes, in base64. **Key**: SHA-256 of `ssecurity` and the nonce.
- **Signature**: SHA-1 over the method, the path, the fields and the key. It is made twice, before the encryption (`rc4_hash__`) and after it (`signature`).
- **Encryption**: RC4 with the key, whose first 1,024 bytes of output are thrown away, for every field and for the answer.

| Path | Gives |
|---|---|
| `/home/device_list` | The account's own devices |
| `/v2/homeroom/gethome_merged` | The homes, with those others share |
| `/v2/home/home_device_list` | The devices of one home, 200 at a time |
| `/miotspec/prop/get`, `/miotspec/prop/set` | Values |

- The requests of all units run one after the other in one task, at least 300 ms apart, and none for a minute after HTTP 429. The connection is closed after each.
- **A command never waits for a whole list.** Reading the lists takes three requests and more, and a unit that waits gets its turn after each of them.
- **Lists are read device by device as they arrive.** An account with a hundred devices has a list far larger than the memory the bridge could spare for it.
- A list that fails after the first one is logged, and the devices read so far are shown. A device in two lists is one device, with what either says about it.

## Specifications

`GET https://miot-spec.org/miot-spec-v2/instance?type=<type>` gives what a type can do, without an account: services, each with properties that have a number (`siid`, `piid`), a name, a format, a range or a list of values, and whether they can be read and written. The bridge reads it once, when the device is listed or first polled, and keeps what it needs as a compact profile in the unit's document (`profile`), with a revision number so that a later version of the firmware can read more from it.

**No model is named in the code.** Which property is which function follows from the names, in an order of preference (`RULES` in `xm_spec.c`): the switch, the mode, the target temperature or humidity, the fan speed, the swing, the readings (temperature, humidity, PM2.5, PM10, formaldehyde, outdoor temperature, electricity), energy saving, the buzzer and the indicator light.

**Words are data**, in `vocab/vocab.json`: what values of modes and speeds are called, in English and Chinese, misspellings included. Values are named differently by every maker, so "Cool", "cold", "setCoolMode" and "制冷" are one mode. Speeds known by words are ranked from the slowest to the fastest; those known by numbers alone keep their order.

Run over the published specifications on 2027-01-02:

| Type | Usable | Of them Xiaomi's own models |
|---|---|---|
| Air conditioners | 716 of 752 | all 234 |
| Bathroom heaters | 532 of 585 | all 11 |
| Room heaters | 146 of 148 | all 14 |
| Dehumidifiers | 80 of 81 | all 7 |
| Fans, ceiling fans | 178 of 272 | all 13 |
| Air purifiers | 164 of 167 | all 38 |
| Ventilation | 95 of 97 | none published |

What is left out has, as far as looked at, no switch that can be read and written, or for bathroom heaters only a lamp, or modes without one that means off.

### Bathroom heaters

A bathroom heater (浴霸) has no switch of its own. It heats, dries the room, blows cool air or ventilates, and it is on while it does one of them. Some specifications make each a switch (`heating`, `dryer`, `blow`, `ventilation`), others make them values of one mode with one that means idle, and some have both.

It is a climate unit with `caps.bath`:

| It does | Mode | On the page |
|---|---|---|
| Heat | `heat` | Heat |
| Dry the room | `dry` | Dry |
| Blow air | `cool` | Cool |
| Ventilate | `fan` | Vent |
| Keep a temperature by itself | `auto` | Auto |

- **Turning it on** starts the mode it ran last. When the bridge hasn't seen it run since it started itself, that is ventilation, the gentlest.
- **Before a command that starts or changes something**, the bridge asks the heater what it does now: it may have been switched off on the wall since the last poll. When nobody can say, a mode alone isn't sent; turning it on or off is.
- **Choosing a mode while it is off** only remembers it. Nothing starts to heat in an empty bathroom because somebody looked through the modes.
- **Changing the mode** ends everything that runs before the next begins. Turning it off ends everything.
- **It counts as off only when each of its functions says so.** An answer that leaves one out is no reading, unless the device says that it has no such function (codes -4003, -704040002 and -704040003).
- Heat comes first when several run at once.
- Its lamp is left out, and so is its timer.

### Room heaters

A heater is a climate unit that only heats: its levels, where it has any, stay in the app. One without a target temperature has no target on the page and over MQTT (`caps.target` is `false`). HomeKit and Matter have no heater without a target, so they show one that does nothing.

## On the local network

Devices with Wi-Fi answer the miIO protocol on UDP port 54321, encrypted with a key of 16 bytes (the `token`) that the account's list gives.

- **Packets**: a header of 32 bytes (`0x2131`, the length, the device's number, its clock in seconds, and an MD5 over the packet with the key), then JSON with AES-128-CBC, whose key and first block are MD5 sums made from the token.
- **Hello**: a header filled with `0xFF` asks a device for its number and clock, which the next request must carry. Three tries of 0.7 s.
- **Requests**: `get_properties` and `set_properties` with `did`, `siid` and `piid`, as through the cloud. Two tries of 2.5 s.
- **Ten properties at a time**, then five, then one: devices differ in how many they take, and one that is asked for too many doesn't answer at all. What worked is kept until the bridge restarts.
- **The number in the answer must be the unit's**, so an address that another device has taken over is noticed before anything is sent to it.

**When it is used.** Every unit with a key and a numeric device ID is asked on the home network first.

- A device that says it doesn't know the method (code -32601) is asked through the cloud from then on. Many newer models are like that, Xiaomi's own among them.
- After two failures in a row the cloud serves for 5 minutes, then the home network is tried again. From the poll after the first failure on, the bridge looks for the device at a new address by asking everybody on the network, and keeps the one it finds.
- The unit's page shows which of the two ways the last answer came.

## Polling

Every 30 s, or every 60 s for a unit that only the cloud can reach. The cloud may give the old values for a few seconds after a command, so for 10 s what was just set counts instead.

## Errors

- A poll that fails both ways names both reasons: "Cloud: …; local: …".
- Code -704042011 from the cloud means that the device is offline.
- A command the device refuses isn't repeated. The reason is the unit's last error. Each property has to be confirmed, by its number or, in an answer that names none, in the order asked: code 0 is done, and code 1 is taken and carried out later, so the page waits for the device's own word.
- **A mode the unit doesn't have refuses the whole command**, its power included: a heater that is asked to cool mustn't start. Only turning off is carried out whatever mode comes with it.
- A target for another mode than the one the unit is in isn't sent, since the specifications know one target for all modes.

## Not verified

A real account was signed in to from an ESP32-S3 on 2027-01-02: Xiaomi's page, the session, and the list of the account's devices in region TW, read again later and after a restart without a new sign-in. It had no device that treats the air, so nothing below the list has met a real device.

To find out first:

- how long a `passToken` stays good, and whether a session is renewed with it;
- how often the cloud may be asked;
- whether homes that others share are listed: the programs above ask for them in two ways, and the bridge uses one;
- which region's server holds the devices of accounts opened in Taiwan;
- which models answer on the home network, and which say that they don't;
- whether a command that the cloud reports as taken (code 0 or 1) always reached the device;
- how devices confirm a command, and with which code they say that they don't have a property (a bathroom heater that uses another one for a function has no readings at all);
- whether the cloud's HTTP 403 means the end of a session: the bridge then asks for a new one, every 5 minutes at most;
- whether bathroom heaters end one function by themselves when another starts, and whether all accept several changes in one request;
- what air conditioners do with a target that is sent while they are off.
