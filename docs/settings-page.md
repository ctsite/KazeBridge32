# Settings pages

After setup, the bridge serves its settings pages at `http://kazebridge32-xxxx.local` on the home network, or at the name given to it ([Name & Network](#name--network)). `xxxx` is the bridge ID, which is also in the hotspot name and on the label. They use the same single HTML file as the [setup flow](setup-flow.md). Four tabs sit at the bottom: **Status**, **MQTT**, **Settings** and **Logs** (user's decision, 2026-12-27). Status shows how the units and the bridge are doing; unit details and Add Devices open from it. Settings has everything about the bridge that can be changed, on pages of their own: Firmware, Name & Network, Bridge Information and the pairing code. While a new version can be installed, the Settings tab carries a green dot, on every page, and is read out as "Settings, new firmware available" (user's decision, 2026-12-27).

## Admin password

- The password is created during setup, on the home network, before devices are added ([setup-flow.md](setup-flow.md#protect)): "Protect This Bridge", with why it matters (others on the network could change the settings or read the Wi-Fi and account passwords stored on the bridge). The minimum length is 8 characters. Button: "Save and Continue", right under the field.
- Later visits ask for the same password. A visit after the password was cleared (see Reset) asks for a new one with the same screen.
- **Staying signed in.** A login ends after 30 idle minutes, or when the bridge restarts. "Stay signed in on this device", a switch between the password and "Sign In", keeps this device signed in over both, until it signs out ([http-api.md](http-api.md#admin)). It is off every time. Turned on, the page says what it means before anybody signs in: "Anyone with this device can then change the bridge's settings without the password, until you sign out here." It is offered on the home network after setup, not on the hotspot, whose address goes away, and not while the password is being created. If the bridge can't store it, the page says so and the login is an ordinary one. What asks for the password again (a backup, erasing everything, removing the password) still does.
- **A lost phone.** While devices stay signed in, the Admin Password card on [Name & Network](#name--network) shows how many, with "Sign Out All Devices…". It asks first, then ends every login, this device's too. Removing the password, setting a new one, the button (see Reset), restoring a backup and Erase All Settings end them as well. The bridge remembers eight devices; a ninth takes the place of the one that signed in first.
- **No password.** Setup lets the person go without one, after a warning ([setup-flow.md](setup-flow.md#protect)). The bridge then treats every device on the home network as signed in. A device on the setup hotspot never is: when the hotspot comes back because the network was lost, its visitor creates a password first, as after a Reset. Status shows an alert at the top, "No admin password: anyone on your network can change these settings.", with "Set Password", which opens the create screen; once set, the bridge asks for it as usual. Sign Out is hidden while there is no password.
- **Set or remove it later**, on [Name & Network](#name--network) (user's request, 2026-12-18). Its Admin Password card says whether there is one. Without one, "Set Password" opens the create screen, and Back returns to the page it was opened from. With one, "Remove Password" opens a sheet with the same warning as going without one, and asks for the password again; wrong attempts count toward the sign-in limit. The bridge then goes without a password, as if it had been skipped in setup, and every session ends. Removing is refused over the hotspot. To change a password, remove it and set a new one.
- **Reset**: holding the button on the bridge for 10 seconds clears the admin password, or the choice to go without one, and returns the IP address settings to automatic (DHCP). The Wi-Fi network, the bridge's name, the added units and the HomeKit/Matter pairing are kept. The page says so under the password field.
- The password is stored as a salted hash, never in plain text (see [architecture.md](architecture.md#settings-kb_settings)).

## Status

Title "Status", with **Add** at its right. It opens **Add Devices**, which runs the same discovery as [setup](setup-flow.md#discover) and adds the chosen units without leaving the settings pages. It was the list's last row before 0.9.0, where a longer list pushed it off the screen (user's decision, 2026-12-24).

An account the bridge can no longer sign in to puts an alert above the list: "Sign in to <brand> again: its devices reached through the cloud aren't answering." Tapping it opens the sign-in sheet. Several such accounts are one alert, "<n> brand accounts need you to sign in again: …", which leads to their rows on [Settings](#settings), so that the units stay in sight.

While nobody has answered whether the bridge may share [usage statistics](#usage-statistics), a card above the list says "Share usage statistics?" and what they are for, with a **Choose** button. It goes away with the answer.

**Air conditioners** (**Devices** when the bridge has other kinds), one row per added unit, each opening its unit detail. The heading has a pulsing **Live** indicator at its right: the page receives updates without reloading. While they are lost it says **Reconnecting…**, and after 5 seconds the other settings pages say so too, at the top. A connection that brought nothing for 70 seconds counts as lost (the bridge sends something every 10).

- The device's mark ([web-ui.md](web-ui.md#look-and-feel)), lit while the unit runs and in warm colours while it heats; grey while it is off, doesn't answer or isn't supported. It replaced a status dot (user's decision, 2026-12-24): what is wrong is said by the facts below.
- Name and protocol (for example `DSIOT`, `BRP072C`, `BRP069`).
- What it is doing: "Cooling to 26°, Room 27.5°", "Heating to 22°, …", or "Off, …".
- The facts that tell whether to trust that, each in its own column so they read down the list (user's decision, 2026-12-24): when the unit last answered ("Updated 12 s ago"), then "2 errors today" when there were errors. Both are grey while all is well. The one that is wrong takes the colour: errors amber, and "No reply for 4 min" red in place of the update time.

The rows are in the order of the names (2026-12-28), numbers in them by their value, and equal names by unit ID. A unit that stops answering stays where it is, and only a new name moves one. Before 1.0.3 the page kept the bridge's own order, which could change with a restart.

A row has no switch (user's decision, 2026-12-24): a unit is controlled on its own page.

While the list loads, it shows skeleton rows. With no units, a card says "No devices yet" with an **Add Devices** button, and the title has none.

Under the devices, a row **Brand accounts** leads to that group on [Settings](#settings), for devices that can only be added once their brand's account is signed in to (user's request, 2026-12-27). It says so while no account is in use, and otherwise names the brands whose accounts are. A bridge without account brands has no such row.

**Bridge**, how the bridge is doing, to read only (user's decision, 2026-12-27; what can be changed is on [Settings](#settings), where the version stands too):

| Row | Example |
|---|---|
| Platform | Apple Home, 2 controllers / Matter, 2 ecosystems / Off |
| MQTT | Connected / Connecting… / Off |
| Wi-Fi signal | -58 dBm, good |
| Free memory | 180 KB (60%, lowest 141 KB) |
| Uptime | 2 d 4 h 13 min |

### Add to Home Screen

On a phone or tablet, a phone with a plus stands left of the language button on Status (user's request, 2026-12-29). It opens **Add to Home Screen**, a sheet with the steps for that phone and browser, in the words and with the marks they use themselves. A page can't do it for the person: over plain `http` no browser offers it a way to ask.

It is on Status alone, since the icon keeps the address the page is open at. It isn't there on a computer, during setup, over the hotspot, in the page started from the home screen, or in browsers inside other apps (LINE, Facebook, Instagram), which can't add anything.

| Where | Steps | The icon then opens |
|---|---|---|
| Safari on an iPhone, iOS 26 and later | The menu by the address (lines since 27, three dots before), Share, Add to Home Screen, Add | The page as an app, full screen |
| Safari on an iPad or an older iPhone, other browsers on either | Share in the toolbar, Add to Home Screen, Add | The same |
| Chrome on Android | The menu, Add to Home screen or Install and create shortcut, Create shortcut if asked, Add | The page in the browser |
| Other browsers on Android | The browser's menu, then the entry that adds the page or creates a shortcut | It depends on the browser |

The sheet promises no more than that: Android opens a page as an app only when it comes over `https`, which a bridge on the home network has no certificate for.

**The address.** Opened at the bridge's IP address, the sheet says that the icon keeps it and would have to be added again if the router gave the bridge another one, and offers its `.local` name instead. The page looks whether the phone finds that name only when it is tapped. If so, it moves there (`/#status/add`), where the admin password is asked for once more and the steps open again; if not, it says so and the steps go on with the address in use. It gives the name 9 seconds, because a Mac first waits 5 seconds for an IPv6 address, which the bridge doesn't have; closed meanwhile, the page stays where it is.

**In the app** the page is the same, without the mark. On iOS 27 a login made in Safari comes along when the page was added at its IP address, but not at its `.local` name, where the app asks for the password at its first start (seen on an iPhone and an iPad simulator). A backup and a link to another site open over the page, with a button to close them. A login ends there as in the browser, after 30 idle minutes.

The website's demo doesn't show the mark either: it stands in a frame, and the steps would add the website.

## Settings

Everything that is set up once and then left alone, in one list (user's decision, 2026-12-27; before that it was spread over Status, Bridge Information and a Firmware tab). Its rows lead to a page or ask first; nothing is typed or switched here. The groups whose length never changes come first, so that the accounts, however many there are, push only the last ones down.

**Bridge**:

- **Firmware**, with the version running at the right, and "Version X is available" in green under it while a newer one can be installed: [Firmware](#firmware).
- **Name & Network**, with the bridge's address and Wi-Fi network under it, or "No admin password" in amber while there is none: [Name & Network](#name--network).
- **Bridge Information**: [Bridge information](#bridge-information).

**Smart home**, once a platform is chosen:

- **Pairing Code**, with the platform and the number of controllers under it: [Pairing code](#pairing-code).
- **Switch to Matter…** (or **Switch to Apple Home…**), only when the image has both: [Switching platform](#switching-platform).
- **Turn Off Apple Home (HomeKit)…** (or **Turn Off Matter…**), from 1.0.4: [Without a home app](#without-a-home-app). While off, the group has the platform, "Off", in place of the pairing code, and **Turn On …** for each platform the image has.

**Brand accounts**, when the bridge runs an integration that signs in (never on a [reduced bridge](architecture.md#full-and-reduced-bridges)): one row per account in use, with its mark, the brand, and "Signed in as <user>", "Signing in…" or "Sign-in failed.", then one row for the rest, however many brands the image has (user's request, 2026-12-21): "Sign In to a Brand Account…" while none is signed in, "Sign In to Another Brand Account…" once one is (user's wording, 2026-12-21), which open the app picker ([discover](setup-flow.md#discover)); in an image with a single account brand, "Sign In to <brand>…". A row opens the same sheet as in setup ([acct](setup-flow.md#acct-bottom-sheet)): sign in, after which the sheet lists the account's devices to add, or sign out after a confirmation that says how many of its devices go with it: signing out removes the account's devices from the bridge, and so from the home app (with their rooms and automations there) and MQTT (user's decision, 2026-12-19).

**Backup**: **Back Up Settings** and **Restore Settings…**, see [Settings backup](#settings-backup).

Then **Restart Bridge…**, which asks first, restarts the bridge and comes back here; the page waits for it, and after a minute without the bridge the wait adds what to check. It isn't red: nothing is lost. Under it **Sign Out**, while the bridge has a password. Last, on a card of its own and in red, **Erase All Settings…** ([Erase all settings](#erase-all-settings)).

The four pages above have a Back arrow to Settings, and the Settings tab stays marked on them. Their addresses are the same as before (`#fw`, `#net`, `#info`, `#pairing`), so bookmarks go on working.

## Pairing code

The current HomeKit setup code or Matter pairing code with its QR code, as on the setup [pair](setup-flow.md#pair) screen, for adding the bridge to a home app again. The title is "Pairing Code", like the row that leads here; setup's says what the code is for.

- With Matter, an **Added To** group follows the QR code: one row per fabric, named after the ecosystem that added it (Apple Home; "Apple Devices (Matter Accessories)" for the iPhone's own; Google Home, Alexa, SmartThings, Home Assistant; otherwise "Matter App (Vendor XXXX)"), with the label it gave as a second line when that says something more, and a red **Remove** on each (user's request, 2026-12-18). Remove asks first: the bridge and its devices leave that app; remove "KazeBridge32 xxxx" there too; to add it again, use the code on this page. It then calls `DELETE /api/pairing/{id}` and shows "Pairing Removed". When the iPhone's own fabric is listed, a note says Apple Home adds the bridge twice, the two count as one ecosystem, and removing the bridge in the Home app leaves the second, to be removed here. The list follows the bridge: the page asks again every 5 seconds, so a pairing a home app removes disappears by itself. The vendor names are in the string tables (`vid.<vendor ID>`).
- Once a controller has paired, a red **Remove All Pairings…** row comes last (user's request, 2026-12-18, as Homebridge offers). It is for a home app that lost the bridge but left its pairing behind, such as the iPhone's own Matter pairing after the bridge was removed from Apple Home, which only an erase cleared before. It asks first: the bridge and its devices leave the home app ("every app it was added to" for Matter); remove "KazeBridge32 xxxx" there too, then add it again with the code on this page; with HomeKit the bridge also restarts. It then calls `DELETE /api/pairing`. Matter shows "Pairings Removed" and the code, with pairing open; HomeKit waits for the restart and comes back to the code. Devices, settings and the pairing code stay.

## Name & Network

The bridge's own settings, on a page of their own under Settings (user's decision, 2026-12-27; before that they stood on top of Bridge Information). One card each, with its own "Save" button right under it where it has one: name, IP address, Wi-Fi, admin password and time zone. They are read once, when the page opens; only the Wi-Fi signal is live. Changing the network, or an address the page has to follow, comes back here.

**Name.** The same field as in setup ([name](setup-flow.md#name)): the hostname, shown as `<name>.local`, 1 to 32 letters, digits and hyphens, with capitals kept as typed. "Reset to Default" puts back `kazebridge32-xxxx`. It changes only the hostname, at once for `.local` and at the next address renewal for the router; the hotspot, Apple Home, Matter and MQTT names keep the bridge ID. A page opened at the old `.local` name moves to the new one, where a bridge with a password asks to sign in again; when only capitals change, the address is the same and the page stays.

**Wi-Fi.** The network the bridge is on, with its signal, and **Change Network…**, which opens the same screens as setup ([wifi](setup-flow.md#wifi), [pw](setup-flow.md#pw), [connecting](setup-flow.md#connecting)) without the step bar.

- The bridge keeps the old network until the new one works (user's decision, 2026-12-17). It turns its hotspot on, leaves the old network and joins the new one. On success it saves the new network and the page shows [joined](setup-flow.md#joined): the new address, and switching this phone or computer to the new network if it isn't on it. On failure it saves nothing, returns to the old network, and the page, which reconnects there, says why: wrong password, network not found, or no IP address.
- The page loses the bridge while it tries, up to about 30 seconds, and says so first: "The bridge leaves <network> for a moment. If something goes wrong, it comes back by itself."
- The hotspot turns off again 5 minutes after the bridge is back on a network, as after setup.

**Admin password.** Whether the bridge has one, with "Set Password" or "Remove Password", and while devices stay signed in, how many, with "Sign Out All Devices…" ([Admin password](#admin-password)).

**IP address.** Two radio rows, "Automatic (DHCP)" and "Static". Static shows four fields, filled in with the current values: IP address, subnet mask, gateway and DNS server (optional; the gateway when empty).

- The page checks them before saving, and the bridge checks again (`bad_address`): dotted IPv4 addresses, a contiguous mask, an address that is neither the subnet's network nor its broadcast address, a gateway on the same subnet, and nothing on the setup hotspot's subnet (`192.168.4.0/24`).
- "Save" asks first: "The bridge moves to <address>. If it can't be reached there, hold its button for 10 seconds to return to automatic." The bridge answers, then switches about a second later. The page moves to the new address and waits until it answers; with a password, it asks to sign in there.
- The static address belongs to the Wi-Fi network it was saved on. Joining another network, from Change Network or over USB with Improv, returns to automatic, because the old address would rarely fit the new network.
- Holding the bridge's button for 10 seconds also returns to automatic ([Admin password](#admin-password)).

**Time zone.** Used for log times and for counting "errors today". A Wi-Fi network doesn't announce its time zone (DHCP can, but home routers don't), so it comes from the browser.

- "Automatic" (the default) follows the time zone of the browser that opens these pages, as during setup. Turning it off shows a list of time zones, each with its current UTC offset, starting with this browser's own.
- The page turns the chosen zone into a rule with its daylight saving changes (a POSIX `TZ` string such as `<+01>-1<+02>,M3.5.0,M10.5.0/3`), from the browser's own time zone data, so the bridge needs no table of zones and switches to and from daylight saving by itself. A browser that can't list time zones offers only its own.

## Bridge information

Everything about the bridge for troubleshooting and bug reports, modelled on Tasmota's Information page. It updates live like Status. Nothing is set here but the switch for the usage statistics, after everything there is to read.

### Usage statistics

What a report holds, and when one is sent, is in [usage-statistics.md](usage-statistics.md). Images that have no such feature show none of this, and neither does the setup hotspot.

**The question.** A sheet, "Share usage statistics?", opens by itself once, on the first visit to the settings pages after setup or after an update to a version that has it (user's request, 2026-12-26). Later updates or another build don't bring it back, unless a report tells more than it did when they answered: then everybody is asked once more, also after a no, with the same sheet as anybody else (user's decision, 2026-12-28: few bridges have been asked so far, so it says nothing of an earlier answer), and nothing is sent until they choose Share (user's decision, 2026-12-28; [usage-statistics.md](usage-statistics.md#asking-again)). It never opens over another sheet or while an update runs.

- It is in two layers (user's decision, 2026-12-28). The first says in a few lines that there are such statistics, and invites a yes: what they help with, what a report tells in broad terms, what it never contains, that it goes to Google Analytics through the project's website, and that it can be turned off on Bridge Information at any time. What nobody should find out only after agreeing is always there. It needs no answer from the bridge, so it shows and can be answered at once.
- **Details** opens the second layer, What Is Sent, in the same sheet, and **Back** returns. The answers are on the first layer only: three buttons don't fit on a narrow phone, and Share must never stand without Don't Share.
- For 0.4 seconds after the question comes up, by itself or through Back, the answers take no tap: they appear where something else was just tapped, and a double tap is no answer.
- **Don't Share** and **Share** stand side by side, equally large, and stay in view on a short screen. Closing the sheet any other way answers nothing: it doesn't open by itself again, and the card on Status stays until there is an answer.

**On Bridge Information**, a card with the switch **Share Usage Statistics**, which works at once, and **What Is Sent**. While the question has no answer, the switch opens it instead, so that nobody agrees without having read what to.

**What Is Sent**, from the question and from Bridge Information:

- This bridge's numbers now, under "This bridge would send": devices, brands with how many each, models and protocols as far as they are known, version and chip, platform, MQTT, uptime, restarts, crashes and the random ID. Until somebody shares, restarts and crashes say that they are counted from then on, and the ID that it is made then.
- That the project's website passes the report on and adds the country, but not the IP address; that no advertising features are used; what the ID is.
- The whole report as the bridge would send it, as text that can be selected, with what `protocol` and `model` are and, after a crash, `crash_at`.
- When the last report was sent, and the link to the privacy page, which opens in a new tab.

The report is read each time. While it loads, or when it can't be read, the lines that don't depend on it stay, and so does the way back.

### Information

| Group | Rows |
|---|---|
| Firmware | Version and running slot (`0.4.1`, slot `ota_0`). Build date and time. ESP-IDF version. `esp-matter` and `esp-homekit-sdk` versions. Image size against the app slot size, so the room left for future versions shows. Last, a link to the project site ([Firmware](#firmware)) |
| Running | Uptime (2 d 4 h 13 min). Started: date and time of the last start, or "clock not synced" before SNTP has synced. Last restart reason. Boot count. Low-voltage restarts, only when there were any. Clock: synced or not |
| Hardware | Chip: model, revision, cores and clock (`ESP32-S3 rev 0.2, 2 cores, 240 MHz`). Flash size. PSRAM size, or None. Edition: "Full", or "Reduced (no PSRAM)" or "Reduced (4 MB flash)", with a line on what a reduced bridge controls ([architecture.md](architecture.md#full-and-reduced-bridges)). MAC address (the base MAC), with the bridge ID taken from it, and a button that copies the address alone |
| Memory | Free heap and the lowest since start, each with its share of the whole heap, and the largest free block. Free PSRAM with its share, when there is PSRAM. With PSRAM the heap is both kinds of memory together |
| Network | Wi-Fi network, signal (dBm and level), channel, BSSID. Hostname, as the bridge actually got it. IP address, subnet mask, gateway, DNS server, and whether they are automatic (DHCP) or static. Setup hotspot: on or off |
| Services | Platform, with controllers or ecosystems, or Off. MQTT: state, broker `host:port`, TLS, client ID. Integrations: each with its number of units (Daikin: 3 units) |

**Last restart reason.** Power on, reset button, firmware update, rollback, platform switch, watchdog, crash, or power supply too weak (brownout). The chip reports every deliberate restart only as a software restart, so the firmware records its own reason just before restarting and shows that.

**Low-voltage restarts** (user's request, 2026-12-21). The chip tells a restart for low voltage (brownout) apart, but the last restart reason keeps only the latest start, and unsteady power also corrupts memory, so its crashes look like the firmware's. The bridge therefore counts low-voltage restarts since the power was last connected (a power-on start, which is when someone has moved or replugged it, starts over at zero) and keeps the time of the last one once the clock is known. While the count isn't zero, the Running group shows it, as "3 since the power was connected, last at …", with a warning under the group: the power dropped too low; plug the bridge into the computer's own USB port or a USB charger, or try another cable. Every start with a count logs it as a `boot` warning.

**Copy Information** copies the page as English text for bug reports. The copy leaves out the Wi-Fi network name, the BSSID, the IP addresses, the MAC address and the MQTT broker's host, and keeps the bridge ID. It shows "Copied" briefly.

Labels are translated like the rest of the UI. Versions, chip names and addresses are shown as they are. At every start, the `boot` log lines record the version, the chip and the restart reason, so copied logs carry them too.

## Unit detail

Header: a status dot (green = Online, amber = Online, with errors, red = Not responding), unit name, and state text with its freshness ("Online · updated 12 s ago · 2 errors today", "no reply for 4 min").

A unit whose kind the chosen platform doesn't show gets a warning under the header: "Matter doesn't support this kind of device, so it doesn't appear in your smart home app. You can still use it on this page and over MQTT." Today that is a dehumidifier with Matter, which has no dehumidifier device type (user's decision, 2026-12-19; [homekit-matter.md](homekit-matter.md#matter)). The platform's kinds come from `platform_kinds` in `GET /api/info`, so the page names no kind itself.

**Controls**, a card right under the header, for checking a unit and finding which one it is. It is the unit's state too, so there is no separate state card. Everything the unit offers is always drawn, and a control that can't be used is dimmed rather than hidden, so nothing moves under a finger:

- What the unit is doing ("Cooling to 26°", "Off", a dehumidifier's "Drying to 55%"), and under it the readings: room and outdoor temperature, humidity, PM2.5, "Tank full". A unit that measures more of the air than PM2.5 (Dyson) shows **Air** instead, a row of tiles in the card, each a figure over its name and unit: PM2.5, PM10, VOC index, NO₂ index, formaldehyde (µg/m³). A unit that meters its power or energy shows **Electricity**, tiles in the same style: the power now (W) and, when it meters its own energy, the energy today and this month (kWh), by the unit's own calendar ([architecture.md](architecture.md#energy)). The unit's mark moves while the unit reports that it is on and answers. It follows what the unit reports, not a change still on its way, so the mark starting or stopping is also the answer to a tap on power: air flows from an air conditioner, in the heat colour while heating; the water in a dehumidifier's drop rises and falls; the fan of an air purifier, heat exchanger or fan turns faster at higher fan speeds; air ripples out from the loop of a Dyson, whatever its kind, in the heat colour while it heats ([web-ui.md](web-ui.md#look-and-feel)). On an air conditioner the small fan by the fan speed turns instead. The device lists in setup and discovery keep their marks still.
- **Power**, a round switch on the right.
- Climate units: the target temperature, large, between − and + buttons that step by the unit's own step within its range. Blue while cooling, orange while heating. A heater whose cool mode only moves air (`cool_air`: Dyson's Hot+Cool) says "Cool air" there and has no target in it, like the fan mode. A heater without a target at all (`caps.target` is `false`) has no such row, and one that only heats has no mode row. Taps are collected and sent as one change once they stop for 0.3 s (0.7 s until 1.0), or at once with any other change made meanwhile; the bridge then waits for the last target before it tells the unit ([architecture.md](architecture.md#data-flow)), so slower taps are one change too. Dry and fan modes have no target: "—".
- **Mode**: the climate modes the unit offers, or another kind's own mode names as the device gives them. A zone whose mode another one sets for the whole system (`mode_by`, Airzone) shows the mode without buttons, and under it where to change it: the block leads to the page of the zone that sets it when the bridge has that zone, and Back returns to the first; where nobody knows which zone it is, it names the maker's thermostat and app. A bathroom heater's modes are named after what it does (`bath`): Heat, Dry, Cool, Vent and Auto, and what it is doing says "Drying" and "Ventilating".
- **Fan**: one bar per speed the unit offers, rising from Quiet (the shortest) to the fastest level and lit up to the current one, with no digits on it. Tapping a bar or sliding across them picks a speed; a slide shows the speed under the finger and sends it once on release. A vertical swipe still scrolls the page. **Auto**, when the unit has it, is a chip beside the label, which says the setting in words ("Auto", "Quiet", "Level 3"). A small fan mark turns faster with the speed. Each bar is a button named after its speed, for keyboards and screen readers.
- **Swing**, for a unit that has a swing axis: one chip per axis it has, **Up and down** and **Side to side**, lit while it swings; a tap turns that axis on or off (`swing_v`, `swing_h`). On a fan or an air purifier the row is called **Oscillation** (user's request, 2026-12-22: HomeKit and MQTT set the swing, and the page showed only the fan).
- **Options**: the unit's features (Econo, Night Mode, Focused Airflow, Continuous Monitoring…), one chip each, lit while on. A tap sends that one feature. They stay usable while the unit is off, which is when continuous monitoring matters.
- Mode, fan, swing and the target are dimmed while the unit is off; everything is dimmed while it isn't responding, with "Controls come back when the device answers."
- Below the card: "Not sure which device this is? Turn it on or off here and see which one responds."

**Unit type**, right under the controls, for an air conditioner of an integration that offers it (Daikin): a **Cooling only** switch, saved at once (`PATCH /api/units/{id}` with `cool_only`), and a note: for a unit that only cools but reports heating, Heat and Auto leave this page, the home app and MQTT ([homekit-matter.md](homekit-matter.md#cooling-only)). The mode row loses them as soon as it is on.

**In Apple Home**, under that, says how the unit appears in the home app (user's request, 2026-12-21, like homebridge-dyson-pure-cool's per-device options):

- **Category**: the kind of accessory the unit is there, by platform: Air conditioner, Air purifier, Dehumidifier or Fan in Apple Home; Thermostat, Air purifier or Fan in Matter. A Dyson Hot+Cool heater is an air conditioner in Apple Home, the only category with a heating target and a fan. The row was called "Shown as" before 0.8.1, which read as the name the home app gives the unit (user's correction, 2026-12-24); the name there is always the unit's own.
- With HomeKit, one switch per [part](homekit-matter.md#shown-parts) the unit can show beside it: Outdoor temperature, Temperature sensor, Humidity sensor, Air quality sensor, Night Mode switch, Focused Airflow switch, Continuous Monitoring switch. A switch saves at once (`PATCH /api/units/{id}` with `show`); the note under the group says what's on appears beside the unit in Apple Home a moment after a change. A unit with no parts says Apple Home shows it by itself.
- With Matter the group is titled "In Matter": Category, and for a unit that reports an outdoor temperature an Outdoor temperature switch, off until the person turns it on. The note says what's on appears in Matter as a sensor of its own, how many this bridge has room for (`platform_parts_max`), and that the other sensors and option switches appear in Apple Home when the bridge uses HomeKit; without the switch it says only the latter.
- A unit the chosen platform doesn't show (a dehumidifier with Matter) has the warning under the header instead of this group. While [no home app is used](#without-a-home-app) there is neither.

Changes go through `POST /api/units/{id}/command` ([http-api.md](http-api.md#status-and-units)). The page shows a change at once, with "Sending…" in place of the readings, until the unit reports the new value (a setpoint that moved to the nearest whole degree counts). Then it shows "Confirmed by the device" for 3 s. A change the unit hasn't reported after 20 s, enough for a slow request with another queued ahead of it, is dropped, the page shows what the unit reports, and a note says the device hasn't confirmed it. A refused request (offline, unsupported) shows its error and drops the change at once. A unit this firmware doesn't support shows no controls.

**Connection**: Product and Model where known, Protocol, IP address, MAC address with a button that copies it (for a unit that gives none, such as a Dyson, its device ID instead: the unit ID without the integration, a Dyson's serial number), adapter firmware, last update, response time, errors today, last error (for example "HTTP 429, retried after 2 s" or "Timeout after 20 s"), MQTT topic. Error values are shown in the status colour.

Buttons:

- **Poll Now** reads the unit right away and shows "Polling…" while it runs. The result also appears in the log.
- **Copy Debug Info** copies a text block with the unit's connection and state details, for bug reports. It shows "Copied" briefly.

## Logs

- A live list, newest first. Each line is `HH:MM:SS L tag message`, where `L` is `I` (info), `W` (warning) or `E` (error), each in its own colour.
- Filters: All, Warnings (warnings and errors), Errors.
- Pause View / Resume View freezes the list without losing lines. The bridge always keeps its log, and nothing on the page turns logging off, so a problem can always be looked into later (user's request, 2026-12-18); the button's name and the note under the list say that Pause only stops the view.
- Log lines are always in English, whatever language the page uses, so they are easy to search and paste into an issue. The bridge keeps the latest lines in memory until it restarts: 64 KB with PSRAM, 16 KB without.
- Tags in use: `boot`, `wifi`, `poll`, `cloud`, `http`, `mqtt`, `hap`, `matter`, `ota`. `cloud` covers account sign-in, cloud connections and usage statistics. Add new tags to this list.

## MQTT

Lead: "Publish status and accept commands using Tasmota-style topics." The topic scheme is in [mqtt.md](mqtt.md).

A status line above the form: "Connected to host:port", "Connecting to host:port…" or "MQTT is off".

| Field | Type | Default |
|---|---|---|
| Enable MQTT | switch | off |
| Broker | text | empty. Saving with MQTT on and no broker fails: the field turns red, "Enter the broker’s address." shows under the form, a toast says "Not saved." with the same reason, and the cursor moves to the field; nothing is filled in for the person (user's decision, 2026-12-18, replacing the same day's `homeassistant.local` default). The bridge refuses it too (`bad_host`) |
| Port | digits | 1883 |
| Use TLS | switch | off. Turning it on changes a port of 1883 to 8883, and turning it off changes 8883 back. Any other port is left alone. Not offered on a [reduced bridge](architecture.md#full-and-reduced-bridges). Saving it on past the [connection limit](architecture.md#flash-and-memory) saves nothing, and a toast says "Not saved. The bridge has reached its connection limit, so it has no resources for MQTT over TLS. Sign out of an account first, or turn off TLS." (user's decision, 2026-12-19) |
| Username | text | |
| Password | password | |
| Device name | `[A-Za-z0-9_-]`, up to 32 characters; the MQTT device topic ([mqtt.md](mqtt.md#topic-names)). Other characters are taken out as they are typed, and the line "Use up to 32 letters, digits, - or _ in the device name." says why. Left empty, its placeholder shows the default and saving restores it | `kaze_<bridge ID>`, or `<prefix>_<bridge ID>` with a prefix from 0.2 or a custom build |
| Telemetry every (s) | digits, 10 to 3600 | 60 |
| Home Assistant discovery | switch | on |

Below the form, a preview lists the topics of the first unit with the device name as typed, so people can see the effect before saving. "Save" shows "Saving…" while the bridge reconnects.

## Firmware

Rows: **Running** (`0.4.1 (slot ota_0)`), **Previous** (the version in the other slot), **Update source** (the channel's host and folder, `kazebridge32.ctsite.cc/firmware`; `github.com/<owner>/<repo>` for a GitHub address) and **Channel**, a drop-down list of the channels the build offers: Stable, and Beta when the build has a beta address (user's request, 2026-12-18). Official images offer Beta from 0.5.0-beta.1 on; older ones offer Stable only. Choosing another channel takes effect at once and is refused while an update runs ([firmware-update.md](firmware-update.md#channels)).

The card ends with a link to the project site, "News and guides on the website" over `kazebridge32.ctsite.cc`, which opens the site's page in the page's language in a new tab (user's request, 2026-12-18). Bridge information's Firmware group ends with the same link. The language's folder comes from `i18n/languages.json`, so a new language needs no code change.

**Latest on <channel>** (user's request, 2026-12-21, for 0.6.0): under the card, what the chosen channel offers, always with that version's release notes:

- The page asks the channel when it opens, unless it asked the same channel in the last 10 minutes, whenever another channel is chosen, and once the bridge is idle again after an install or upload. Each ask costs the bridge a TLS connection, so it doesn't ask on every visit. What the bridge finds on its [daily look](firmware-update.md#the-daily-look) while the page is open makes it ask once more, for the notes. "Check Again" at the right of the heading asks again; it shows a spinner while the bridge asks, and the card shows skeleton lines.
- The card shows the version in large type with a badge: **Newer**, **Running** (the version installed), **Older**, or **Not for this bridge** (newer, but the release has no file for this build). Below it the release notes as bullets, or "This version came without release notes."
- A bridge that runs a version the project didn't build has another badge, **Official**, when the channel's version isn't newer, with the line "This bridge runs a version the project didn't build. You can go back to the official one at any time." and the button **Install Official X** ([firmware-update.md](firmware-update.md#going-back-to-an-official-version)). It asks once more like an update: "Install the official X?", with **Install**.
- Otherwise only a newer version has a button, **Update to X**, at the bottom of the card. The others end with a line instead: "You're on the latest version.", "Older than the version running, so it isn't offered.", or "This release has no file for this bridge's build."
- **Update to X** asks once more, with nothing else on the sheet: "Update to X?", "The bridge downloads it and restarts. Settings, devices and pairings are kept.", Cancel and **Update**. Only Update starts the download. It names the version shown, and the bridge installs only that one: if the channel's latest release is another by then (the channel was changed, from another page too, or a release came out since), nothing starts, a toast says "Another version is now the latest. Read its notes first.", and the page asks the channel again, so the card shows the notes of what would be installed.
- When the bridge can't reach the update source, the card says so in red.

Actions while idle:

- **Upload .bin File** installs a file from the computer. An (i) beside it opens "Which File to Upload?" (user's request, 2026-12-18): the name of this bridge's file for the running version, `kazebridge32-<version>-<build>.bin` from `build` in `GET /api/firmware`, and that another version takes its own number; that the installer's parts (`-factory.bin`, bootloader, partition table, `otadata`) are not for uploading; that a damaged file or one for another chip or flash size is refused and changes nothing; and that an older version can be installed but isn't recommended. It ends with Close and "Open GitHub", the project's releases page.
- **Official Versions Only** (user's decision, 2026-12-26) is a switch on its own card below the upload button, on from the start, or off in a custom build with its own update server. It takes effect at once and is dimmed while an update runs. The line under its name says what holds now: "Firmware without the project's signature is refused" while on, "Versions you built yourself can be installed too, so check where each file comes from" while off. Changing it clears a refusal shown above. What each position installs is in [firmware-update.md](firmware-update.md#official-versions-only).
- There is no Roll Back button (user's decision, 2026-12-18): going back to an older version is not recommended, since it can bring back the faults the newer one fixed. An update that fails its self-test still returns to the previous version by itself ([firmware-update.md](firmware-update.md#mechanism-esp-idf)).

While installing, a card shows the phase, a percentage during transfer, and a progress bar:

1. Downloading, or Uploading `<file>`
2. Checking the firmware
3. Restarting
4. Checking the new version works

followed by "Updated to X" (or "Rolled back to X"). During the install the card says: keep the bridge plugged in; if the new version can't reach Wi-Fi or your air conditioners, it switches back to the previous one by itself.

Rejected files produce an alert and change nothing:

- Unsigned: "This firmware isn't signed by the project. To install a version you built yourself, first turn off "Official Versions Only" below. Nothing was changed."
- Bad signature: "The signature doesn't match: the file may have been modified or damaged, or somebody else built it. Nothing was changed."
- Damaged: "The file is damaged or not complete. Download it again. Nothing was changed."
- Not checked, when the bridge ran out of memory: "The bridge couldn't finish checking the file. Restart it, then try again. Nothing was changed."
- Wrong chip: "This firmware is for the <chip>, but this bridge is an <chip>. Nothing was changed."

All end with "X is still running."

**Support KazeBridge32.** At the end of the page, two outlined buttons to the project's support pages, the same two as on the site (user's request, 2026-12-26), each with its picture before the text (user's request the same day, for 1.0.1): the site's cup of boba, and PayPal's mark on a pale tile, so that it can be seen on a dark page. They are the one place where the page shows another company's logo. Side by side where both fit on a line, otherwise one above the other. The pictures are drawn in the page, which loads nothing from elsewhere. They open in a new tab and carry nothing about the bridge. Not shown over the hotspot, which has no internet.

## Settings backup

Tasmota-style backup and restore, on [Settings](#settings).

- **Back Up Settings** asks for the admin password again (wrong attempts count toward the sign-in limit), then downloads `kazebridge32-<id>-<date>.json`. A bridge without a password downloads it at once. The file holds every settings document as stored, keys unknown to this version included ([architecture.md](architecture.md#compatibility-across-versions)). It also records the bridge ID and the firmware version that wrote it.
- **Secrets are included:** the Wi-Fi password, adapter keys, the MQTT password, cloud account sign-ins and the admin password hash. The file is plain JSON, so the button says so: "This file contains your Wi-Fi password and device keys. Keep it private." Access tokens are left out, because the bridge gets new ones by signing in, and so are the devices that stay signed in: every device signs in again after a restore.
- **Not included:** the pairing codes in `fctry`, and the HomeKit pairings and Matter fabrics, which belong to the platform SDKs. Restoring onto the same bridge leaves its pairing alone. Restoring onto another bridge, or onto one that was erased, works like a fresh bridge: remove the old accessory from the home apps and pair again.
- **Restore Settings…** takes such a file and shows what it holds before changing anything: bridge ID, firmware version, network name, number of units, and whether it has an admin password. "Restore and Restart" replaces the settings and restarts the bridge. The admin password is then the one stored in the backup, and the page says so; a backup made without a password leaves the bridge without one, and the page warns about that.
  - A backup from another bridge is accepted, with a note that the bridge ID differs. Names follow this bridge's own ID: its name and static IP address are left out, so the two bridges don't share an address, and this bridge keeps its own.
  - A backup from a newer version is accepted. Keys this version doesn't know are stored and kept.
  - A backup from an older version gets the defaults for its missing keys.
- A file that isn't a KazeBridge32 backup changes nothing: "This isn't a KazeBridge32 settings backup. Nothing was changed.", under the two rows.

## Erase all settings

Last on [Settings](#settings) (user's request, 2026-12-17; on the Firmware tab before 1.0.2). **Erase All Settings…**, in red, returns the bridge to the state it was in right after installing: it forgets the Wi-Fi network, the admin password (or the choice to go without one), its name and IP address settings, the time zone and language, every device and account, MQTT, the platform choice, and the HomeKit pairings or Matter fabrics. The firmware stays, and so does the pairing code (`fctry`). Holding the bridge's button for 10 seconds is the lighter reset: it clears only the password and the IP address settings ([Admin password](#admin-password)).

It asks three times before anything is erased:

1. A sheet, "Erase All Settings?", lists what will be erased, says the bridge then starts its setup hotspot (`KazeBridge32-7F3A`) and has to be set up and paired again, and suggests backing up first, with "Back Up Settings" as a text button. "Continue" (red) and "Cancel".
2. A second sheet asks the person to type the bridge ID, which it shows (`7F3A`), and the admin password when the bridge has one. "Erase and Restart" (red) stays disabled until the ID matches; capitals don't matter. "Cancel".
3. "Erase and Restart" counts down for 5 seconds ("Erasing in 5 s…") with a large "Cancel" before the request goes out.

A wrong password says so under the field and counts toward the sign-in limit. Once the bridge accepts, the page shows "Settings Erased": the bridge is restarting with its setup hotspot; join `KazeBridge32-7F3A` to set it up again, and remove the old accessory from the Home app (or the Matter apps) before pairing it again. Nothing more can be done on this page, because the bridge leaves the network.

## Switching platform

The setup flow promises that HomeKit and Matter can be switched later "in settings" and paired again. The page puts it on [Settings](#settings), under the pairing code: "Switch to Matter…" asks first: the bridge restarts with the other platform; remove "KazeBridge32 xxxx" from the home app first, and pair again with the code shown afterwards; devices and settings are kept. When the other platform doesn't show some of the units, the question names them: "Matter doesn't support <names>: they will stay on the bridge, but not in the app." It then calls `PUT /api/platform`, waits for the restart and opens the pairing code. A platform the image doesn't carry is not offered.

### Without a home app

From 1.0.4 HomeKit and Matter can both be off (user's decision, 2026-12-29): the devices are controlled on these pages, and over MQTT while that is on. Nothing of HomeKit or Matter runs then, which leaves more memory for devices ([architecture.md](architecture.md#flash-and-memory)). In setup it is the third choice ([setup-flow.md](setup-flow.md#choose)).

- **Turn Off …** asks first. The bridge restarts without the platform, and the devices are controlled on this page; in the home app they stop responding until it is turned on again, and somebody who won't do that should remove "KazeBridge32 xxxx" there first. Pairings, devices and settings are kept. With MQTT on, it adds that MQTT keeps working. The page returns to Settings after the restart.
- **Turn On …** asks too, since it restarts the bridge: an app that is still paired finds the devices again, and otherwise the code is shown after the restart, on the pairing code page. It names the devices the platform doesn't show, as switching does.
- While off, the address of the pairing code page leads to Settings, a device's page has no group for its place in the home app, and the questions before removing a device or signing out of an account don't speak of a home app.
