# Supported devices

One bridge serves every brand below at once; nothing is chosen when installing. That takes a board with PSRAM: a bridge without it, or on a 4 MB board, runs reduced and controls Daikin air conditioners with a DSIOT adapter only ([boards](installation.md#boards)). Daikin adapters with DSIOT, Panasonic, Hitachi, Mitsubishi Heavy Industries (WF-RAC and AIRMON), a HOTAI dehumidifier through Exosite's cloud and Dyson run on real devices; the other Daikin adapters, Mitsubishi Electric (every app), Daikin Onecta, Daikin SkyportHome, Panasonic Comfort Cloud, Hitachi airCloud Go, ECHONET Lite, Airzone and Xiaomi Home are written in the firmware but untested.

The quickest way to tell whether a device can work is the app it was set up with. The app says how the device talks to the world, and so how the bridge can reach it. Whatever the app, setup searches your network, lists every device it finds, and says why when one can't be added.

## Daikin

| App | Where | Works | Notes |
|---|---|---|---|
| Daikin Mobile Controller | Taiwan and many other regions | On your network | Units with built-in Wi-Fi and Daikin's Wi-Fi adapters answer on the network. Secure BRP072C adapters need the 13-digit key from their label |
| Daikin Online Controller, or Onecta with a BRP069A/B adapter | Europe | On your network | These earlier adapters keep their local interface, whichever app set them up |
| Onecta with a BRP069C adapter | Europe, the Middle East, Africa | Cloud account, untested | Air conditioners and air purifiers, new in 1.0.2. These adapters have no interface on your network that reads or controls the unit, up to firmware 2.6.2, the latest reported, so the bridge goes through Daikin's cloud. Air-to-water heat pumps (Altherma) and hot water tanks are listed but can't be added |
| SkyportHome, formerly Daikin One Home | North America | On your network or with a cloud account, untested | Ductless units with built-in Wi-Fi from about 2024 on, such as FTXV09AVJU9 and FTXF18BVJU9, new in 1.0.2. They may work without an account: owners in the United States control units with adapter firmware 3_2_0 on their own network, through an interface the bridge speaks (how to tell is below). One that doesn't answer there can be added with your SkyportHome account. A Daikin One thermostat, set up in the same app, is listed but can't be added |
| Daikin Comfort Control | United States | Some models | BRP072C42 adapters work, with the 13-digit key from their label. Units with built-in Wi-Fi set up in this app, such as ATMOSPHERA, work only through this app's cloud, which the bridge doesn't use |
| Daikin Airbase, Daikin SkyFi | Australia | On your network | Ducted systems with an AirBase (BRP15B61) or SkyFi adapter. SkyFi units are added by IP address, with their password. [Reserve that address](#when-your-router-restarts) in your router: if it changes, the unit has to be added again |

**Onecta.** Setup finds a BRP069C adapter on your network and says that it works only through Daikin's cloud. Sign in under **Daikin Onecta** with the app's email and password; the unit is then listed there and marked as reached through the cloud. An account that signs in with Google, Apple or Facebook has no password the bridge can use. The bridge keeps your account and password only to sign in again when Daikin ends the session. It reads the account every five minutes, so a change made with the remote can take that long to show; a change made on the bridge shows at once. This way in follows what Daikin and other open-source projects have published, and no one has tried it with the bridge yet: please [report](https://github.com/ctsite/KazeBridge32/issues) how it goes, with the lines about Daikin Onecta from Logs. Daikin can change its cloud at any time, which would stop these units for a while. New identifiers of the app reach the bridge by themselves; a larger change needs an update of the bridge.

**SkyportHome.** How a North American Daikin unit can be reached depends on its model and year, not on its series name. Try your own network first: it is quicker, and goes on working without the internet. To see whether yours answers on your own network, look up its IP address in your router and open these in a browser on the same network. Both only read:

- `http://<address>/dsiot/multireq`: "Method Not Allowed" is the good answer, since the interface is there and only expects another kind of request. "Not Found" means that this one is missing.
- `http://<address>/common/basic_info`: `protocol=DGC`, `ver=3_2_0` and `api_ver=2_1` are what units with the local interface answered; `type=aircon`, `ver=3_1_0` and `api_ver=1_0` belong to a unit that works only through Daikin's cloud. A page that isn't there says nothing either way. The answer also holds your Wi-Fi's name and a password, so don't post all of it.

Then search with the bridge, and choose **Enter IP Address** if the search doesn't find the unit.

If it doesn't answer, sign in under **Daikin SkyportHome** with the app's email and password. The account's ductless units are then listed and marked as reached through the cloud; one that is offline in the app has to come back online there first. The bridge keeps your account and password only to sign in again when Daikin ends the session. It reads each unit once a minute, so a change made with the remote can take that long to show. A unit that also answers on your network is listed once, under Daikin.

Both ways follow what others have published, and nobody has tried a SkyportHome unit with the bridge yet: please [report](https://github.com/ctsite/KazeBridge32/issues) how it goes, with the model on the indoor unit's label and only `type`, `protocol`, `reg`, `ver` and `api_ver` from the second page, or the lines about Daikin SkyportHome from Logs. Daikin can change its cloud at any time, which would stop units that use it until the bridge is updated.

Units of Daikin's other cloud apps (Daikin Comfort Control, and those of Japan and Australia) are in neither cloud. One that works only through such an app still appears in the list, dimmed, so it's clear why it can't be added.

**Electricity.** A unit with a DSIOT adapter that shows its electricity use in the Daikin app also shows it on its page: the power now, and the energy today and this month. Over MQTT, Home Assistant gets sensors for power and energy, the total for its energy dashboard. With Matter the unit also reports its power and total energy, for controllers that show them; this is new in 0.7.0 and untried with a controller, so please [report](https://github.com/ctsite/KazeBridge32/issues) what your Matter app shows, or anything that looks wrong. On a multi-split system, where one outdoor unit serves several rooms, a unit shows the outdoor unit's power but no energy, since the meter counts every room.

**Cooling only.** Some adapters report heating and Auto on units that only cool. On such a unit's page, turn on **Cooling only** under Unit type: Heat and Auto then leave the page, the home app and Home Assistant.

**Outdoor temperature.** In Apple Home with HomeKit, a unit shows its outdoor temperature beside it unless you turn it off on its page. With Matter it is off until you turn it on there (new in 0.7.0); it then appears as a temperature sensor of its own, for up to 8 units per bridge.

## Panasonic

| App | Where | Works | Notes |
|---|---|---|---|
| [Panasonic IoT TW](https://apps.apple.com/tw/app/id904484053) (Panasonic Smart App) | Taiwan | Account and your network | Air conditioners, dehumidifiers, air purifiers, heat exchangers and fans with the CZ-T006 or CZ-T007 Wi-Fi module. Models with built-in Wi-Fi through the cloud, untested; new in 1.0.5 |
| [Panasonic Comfort Cloud](https://apps.apple.com/app/id1348640525) | Most countries outside Taiwan and Japan | Cloud account, untested | Air conditioners, ducted ones included (their zones aren't controlled); new in 0.8.0 |
| [エオリア アプリ](https://apps.apple.com/jp/app/id1261216665) (Eolia) | Japan | On your network, untested | Room air conditioners with built-in wireless LAN, or with a CF-TA9, CF-TA10 or CF-TA11 adapter, through [ECHONET Lite](#echonet-lite-japan); new in 0.9.0 |
| Panasonic's other apps | Japan and other regions | No | Other cloud services and modules, which the bridge doesn't speak |

**Panasonic IoT TW.** Sign in on the bridge under **Panasonic** with the app's account, on the Devices step of setup or under Settings (on the Status page before 1.0.2). The account gives the bridge the device list and names; the bridge then controls the devices on your network and turns to Panasonic's cloud only when that fails. The bridge reaches some models with built-in Wi-Fi through the cloud only, and marks them so. Every device on the account is listed, including washers and other appliances it can't control.

Signing the bridge in with the same account as your phone may sign the phone's app out. A second account that your main account shares its devices with avoids that.

**Panasonic Comfort Cloud.** Sign in under **Panasonic Comfort Cloud** with the Panasonic ID of the app. If Panasonic asks for a code, the bridge asks you for it: from your authenticator app, or from a text message. An account whose two-factor authentication isn't set up yet needs that finished in the app first. No local interface is known for these units, so the bridge reaches them through Panasonic's cloud and marks them so. That cloud blocks accounts that ask too often, so the bridge reads a running unit about every 5 minutes and one that is off about every 15, less often with many units, and a change made with the remote shows after that time; commands go out at once. The password isn't kept. This integration was built without a unit or an account: if you have one, please try it and [report](https://github.com/ctsite/KazeBridge32/issues) what works.

## Hitachi

| App | Where | Works | Notes |
|---|---|---|---|
| [雲端智慧控](https://apps.apple.com/tw/app/id1359037577) (airCloud Home) | Taiwan | Cloud account | Air conditioners with built-in Wi-Fi or an RC-W02XE, RC-W02XE1, RC-W04XE or RC-W05XE cloud module |
| [airCloud Go](https://apps.apple.com/app/id1500009156) | Outside Taiwan and Japan | Cloud account, untested | Room air conditioners; new in 0.8.0 |
| [白くまくんアプリ](https://apps.apple.com/jp/app/id1489455551) | Japan | Cloud account, untested | Room air conditioners (白くまくん); new in 0.8.0 |
| airCloud Pro | Buildings | No | Another cloud service, which the bridge doesn't use |

No local interface is known for any of these units, so the bridge signs in to Hitachi's cloud with the app's account, and marks the units as reached through the cloud. If a local way is found, the bridge will prefer it.

**雲端智慧控** is under **Hitachi** on the bridge; **airCloud Go** and **白くまくんアプリ** are under **Hitachi airCloud Go**, where you sign in with the app's email address, or the mobile number with its country code, and password. An account made with Google, Apple or LINE has no password the bridge can use. The units are read every two minutes, so a change made with the remote shows after that time. This part was built without a unit or an account: if you have one, please try it and [report](https://github.com/ctsite/KazeBridge32/issues) what works.

## Mitsubishi Heavy Industries

Two ways in, depending on the Wi-Fi part fitted to the air conditioner. Both were tested on real units during the 0.5.0 betas.

| App | Where | Works | Notes |
|---|---|---|---|
| Smart M-Air | Japan, Europe and other regions | Local network | Air conditioners with the WF-RAC Wi-Fi adapter, found on the network by the bridge |
| [AIRMON iLIVING](https://apps.apple.com/tw/app/id6499217888) | Taiwan | Cloud account | Air conditioners with the AIRMON controller (MHICAD-WF100) sold by Up Young (上洋) |

**WF-RAC.** The bridge finds the adapters on your network, or you enter an address. It reads them freely; before its first command it registers with the adapter as a phone app does, and on older adapter firmware that takes one of the adapter's four slots. After an app changes a setting, the adapter may refuse other senders for up to a minute: the bridge waits when that ends within 15 seconds, and otherwise says another app is controlling the unit. Nothing is sent until the bridge has the time from the internet, because every request sets the adapter's clock.

**AIRMON.** The controller talks only to its cloud, so the bridge signs in with the app's email and password (Google and Apple sign-in can't be used) and marks the units as reached through the cloud. ECO, powerful and 3D auto modes aren't offered yet.

## Mitsubishi Electric

| App | Where | Works | Notes |
|---|---|---|---|
| [三菱電機空調](https://apps.apple.com/tw/app/id6762345623) | Taiwan | Cloud account, untested | Air conditioners with Mitsubishi Electric Taiwan's IoT module (IoT模組) |
| MELCloud Home, MELCloud, MELView | Europe, Australia, New Zealand | Local network, or a MELCloud Home account; untested | Wi-Fi interfaces MAC-567IF-E, MAC-577IF(2)-E, MAC-587IF-E, MAC-568IF-E, MAC-578IF-E and MAC-588IF-E on the local network; with a MELCloud Home account also the MAC-597IF-E, through the cloud. Heat pumps (air to water) are listed but not supported |
| [Comfort](https://apps.apple.com/us/app/id998509713) (by Mitsubishi Electric), earlier kumo cloud | United States | Cloud account, on your network for some; untested | Air conditioners with the kumo cloud Wi-Fi adapter; new in 0.8.0 |
| [kumo cloud Canada](https://apps.apple.com/ca/app/id6738711428) | Canada | Cloud account and your network; untested | The same adapter; new in 0.8.0 |

**三菱電機空調.** The module talks only to its cloud, so the bridge signs in with the app's email address or mobile number and password (Apple, Google and Facebook sign-in can't be used) and marks the units as reached through the cloud. The cloud reports no room temperature, so Apple Home shows the target temperature in its place, and no energy use. This integration was built from the app alone, without a unit: if you have one, please try it and [report](https://github.com/ctsite/KazeBridge32/issues) what works and what doesn't, with the bridge's log of the sign-in.

**Wi-Fi interfaces (MELCloud and others).** The bridge talks to the interface on your network, without any account, so add it under **Enter IP Address** with the brand Mitsubishi Electric: the interface doesn't announce itself, so a search can't find it. Its address is in your router's list of devices, or on the interface's own page. Reserve that address in your router; if it changes anyway, enter the new one the same way and the bridge moves the unit there. The interface keeps working with its app. Power and energy appear when the unit reports them; on a multi-split system the first indoor unit reports the whole system's use. Built from other open-source projects, without a unit: please [report](https://github.com/ctsite/KazeBridge32/issues) how it works, with the adapter model and the firmware shown on the unit's page.

**MELCloud Home.** Sign in under **Mitsubishi Electric** with the app's email address and password: the bridge lists the account's air conditioners and adds the ones you choose, and reaches them through MELCloud Home. To control one on your network instead, also enter its interface's address under **Enter IP Address**: the bridge then uses the interface, goes through MELCloud Home only when it doesn't answer, and the unit stays one unit. The MAC-597IF-E has no local interface and always goes through the cloud. The bridge keeps the password: MELCloud Home ends a sign-in every few weeks, and the bridge signs in again by itself. Through the cloud, changes take up to a minute to show, there is no outdoor temperature, and energy comes from MELCloud Home's hourly figures (not on multi-split systems). An account with a second sign-in step can't be used. Built from other open-source projects, without an account: please [report](https://github.com/ctsite/KazeBridge32/issues) how it works, with the bridge's log of the sign-in.

**Comfort and kumo cloud.** Sign in under **Mitsubishi Electric US/Canada** with the app's email address and password, and choose the country the app is for. The adapter also answers on your network, but only with a password of its own, which Mitsubishi's service no longer gives to accounts in the United States opened since the Comfort app. The bridge lists the account's units and reaches them through the cloud. To control one whose password the account still gives on your network, also enter its adapter's address under **Enter IP Address**: the bridge then uses the adapter, goes through the cloud only when it doesn't answer, and the unit stays one unit. Nothing announces an adapter, so the bridge can't find the address by itself; your router's list of devices shows it. Keep a settings backup: it may hold the only copy of those passwords. This part was built without a unit or an account: if you have one, please try it and [report](https://github.com/ctsite/KazeBridge32/issues) what works.

## Exosite

Some makers run their app on Exosite's platform. On the bridge they share one brand, **Exosite**: sign in there with the account of the app below. The first is HOTAI Smart Home, the app for the own-brand (OEM) appliances of Hotai (和泰興業), Daikin's distributor in Taiwan.

| App | Where | Works | Notes |
|---|---|---|---|
| [和泰智慧家](https://apps.apple.com/tw/app/id1563142024) (HOTAI Smart Home) | Taiwan | Cloud account | HOTAI dehumidifiers set up in the app, such as the HT016A; in Apple Home (HomeKit) and over MQTT, not over Matter, which has no dehumidifier type |

No local interface is known for these units, so the bridge signs in to the app's cloud and marks the units as reached through the cloud. Only email accounts work: an account opened with Google, Apple or Facebook sign-in can't be used, but its owner can share the devices with an email account. Air conditioners and other appliances on the account are listed, but can't be added yet. Dehumidifiers appear in Apple Home through HomeKit, and over MQTT. Matter has no dehumidifier device type, so with Matter they stay on the bridge's pages and MQTT, and the pages say so ([homekit-matter.md](../homekit-matter.md#matter)).

## ECHONET Lite (Japan)

ECHONET Lite is Japan's standard for home appliances on the home network, made for energy management systems (HEMS). Air conditioners that speak it need neither an account nor the internet, whatever their maker's app. The bridge finds them on your network, or you enter an address; both are under **ECHONET Lite**. New in 0.9.0 and built without a unit: if you have one, please [report](https://github.com/ctsite/KazeBridge32/issues) how it works.

- **Panasonic Eolia.** Models with built-in wireless LAN, from 2018 on, and those with a CF-TA9 (with its gateway), CF-TA10 or CF-TA11 adapter. On models from 2026 on, first turn HEMS on with the air conditioner's remote control.
- **Other makers.** Any air conditioner that answers the standard is controlled the same way. Some need ECHONET Lite, or HEMS, turned on in the maker's app or with the remote control. Air purifiers and ventilators that answer are listed, but can't be added yet.
- **One controller at a time.** Panasonic says its air conditioners don't support several ECHONET Lite controllers. In a home with an AiSEG, or with ECHONET Lite in Home Assistant, use only one of them.
- What the standard doesn't cover, such as nanoeX or the maker's own drying modes, stays in the maker's app.
- An air conditioner that the bridge can also control through its maker's own connection, such as Daikin's, is listed under its maker only, since that connection offers more. To add it through ECHONET Lite all the same, enter its IP address under **ECHONET Lite**.

## Airzone

| Device | Works | Notes |
|---|---|---|
| **Aidoo Pro** Wi-Fi controller | On your network, untested | For whichever make of air conditioner it is wired to: Airzone builds one for most of them, Fujitsu, Hitachi and LG among them |
| **Airzone systems with zones** (Flexa, Easyzone and others) with a web server | On your network, untested | Each room is a device of its own |
| **Aidoo** Wi-Fi without "Pro" | No | It talks only to Airzone's cloud |

Airzone makes controllers for other makers' air conditioners. They answer on your network, without an account or the internet, so with one of them the bridge reaches an air conditioner whose own maker offers no way in. The bridge finds them on your network, or you enter an address; both are under **Airzone**. New in 1.0.3 and built without a device: if you have one, please [report](https://github.com/ctsite/KazeBridge32/issues) how it works.

- **The mode belongs to the main zone.** In a system with zones, all rooms cool or all rooms heat, and only the main zone's thermostat chooses which. The bridge keeps to that: on another room's device you turn the room on or off and set its temperature, and its page leads to the room that sets the mode. A home app, a voice assistant or MQTT may still offer the modes there; choosing one the system isn't in turns the room on in the system's mode and changes nothing else. For a scene that switches the whole home, include the main zone.
- Ventilation with heat recovery, air-to-water heat pumps and hot water are listed, but can't be added yet.
- Other programs may use the device at the same time, Airzone's app and Home Assistant included.

## Dyson

| App | Where | Works | Notes |
|---|---|---|---|
| MyDyson (Dyson Link) | Everywhere but mainland China | Account once, then your network | Purifier fans (Pure Cool, Purifier Cool, Big+Quiet, HushJet), Hot+Cool heaters and Humidify+Cool purifiers with Wi-Fi |
| MyDyson China | Mainland China | No | Accounts there sign in by phone number, which the bridge doesn't support |

Each Dyson unit with Wi-Fi answers on your network, but only with a password that, on newer models, only Dyson's account knows. So the bridge signs in once with the MyDyson account: email and password, then the code Dyson emails you. It reads the device list and the units' passwords, keeps neither the account password nor the sign-in, and from then on talks to the units on your network alone. Units it sees on the network before the sign-in offer it. The search lists only the account's air treatment devices; robot vacuums, lamps, hair care and other Dyson products on the account stay out of it.

Hot+Cool heaters appear in Apple Home and Matter as air conditioners, with heat and Dyson's Cool mode, which only moves air. Turning one on from the home app leaves heating off unless you choose heat, as the Dyson app does. On each unit's page you choose which of its sensors (temperature, humidity, air quality) and switches (night mode, focused airflow, continuous monitoring) appear beside it in Apple Home. A bridge runs up to four Dyson units, on boards with PSRAM. Humidifier settings, oscillation angles and filter life aren't offered yet.

## Xiaomi Home

| App | Where | Works | Notes |
|---|---|---|---|
| Xiaomi Home (米家, Mi Home) | Every region of the app | Account, then your network where the device allows it, else the cloud; untested | The devices that treat the air, of Xiaomi and of other makers in the app |

| Device | In the bridge |
|---|---|
| Air conditioners | Mode, target, fan, swing, readings |
| Bathroom heaters (浴霸) | Heat, dry, cool air and vent, as far as the model has them |
| Heaters, fan heaters among them | On, off and the target temperature |
| Dehumidifiers | In Apple Home through HomeKit, and over MQTT; not over Matter, which has no dehumidifier type |
| Fans, ceiling fans, air purifiers, ventilation | On, off, speed and modes |

Sign in under **Xiaomi Home**. The bridge opens Xiaomi's own sign-in page, or shows a QR code for your phone, so it never sees your password. It keeps the sign-in Xiaomi gives it until you sign out. New in 1.1.0. Signing in has worked with a real account, but nobody has tried a device yet: if you have one, please [report](https://github.com/ctsite/KazeBridge32/issues) how it works.

- **The region.** The app keeps a list of devices for each region. The bridge finds yours by itself. If a device is missing, choose the region that is set in the app's settings.
- **Only devices that treat the air are listed.** Lamps, cameras, plugs and the rest of the account stay out of it, humidifiers too.
- **A device that is offline in the app** is listed, but can be added only once it is back.
- **Devices set up under an infrared remote** can't be added: nobody can ask them whether they are on.
- **Bathroom heaters** turn on in the mode they ran last. Choosing a mode while one is off starts nothing. Its light stays in the app.
- Many newer models take no commands on your network, so the bridge reaches them through Xiaomi's cloud and marks them so. That takes the internet.

## When your router restarts

You don't have to pair again. The home app knows the bridge and its devices by IDs that don't depend on a name or an IP address, so a restarted router, a new address, a new name or a firmware update leaves the pairing, rooms and automations as they are.

If a device gets another address:

| Devices | What happens |
|---|---|
| Most devices reached on your network: Daikin (except SkyFi), Panasonic, Mitsubishi Heavy Industries (WF-RAC), Dyson, ECHONET Lite, Airzone, Xiaomi Home | The bridge finds the device at its new address by itself, usually within a few minutes, sometimes after about ten |
| Mitsubishi Electric's Wi-Fi interfaces, and kumo cloud adapters added by address | Enter the new address under **Enter IP Address**. The device stays the same one in the home app |
| **Daikin SkyFi** | Remove the unit and add it again at its new address. The home app then sees a new accessory, so choose its room and set its automations again. The bridge's own pairing and the other devices aren't affected |
| Devices reached through a cloud | Nothing: their address doesn't matter |

SkyFi is the exception because its adapter tells the bridge nothing else to recognize it by, neither a MAC address nor a serial number. **Reserve its address in your router** (often called DHCP reservation, address reservation or static lease) and this never comes up. Reserving is worth doing for Mitsubishi Electric's interfaces and kumo cloud adapters too.
