# First-time setup flow

This is the specification for what a person sees between unboxing the bridge and controlling their air conditioners from a smart home app. The settings pages used after setup are specified in [settings-page.md](settings-page.md). Visual and copy rules shared by both are in [web-ui.md](web-ui.md).

## Where it runs

- On first boot, or whenever no Wi-Fi network is saved, the bridge starts a setup hotspot named `KazeBridge32-XXXX`. `XXXX` is the bridge ID, the last 4 hex digits of its MAC address. The same ID appears in its hostname and on its label, so several bridges in one home can be told apart ([architecture.md](architecture.md#wi-fi-and-setup-kb_net)). The hotspot is open, unless a custom build gives it a password ([custom-builds.md](guide/custom-builds.md)).
- Joining the hotspot opens the setup page through the phone's captive portal. The page is the same single HTML file as the settings pages (see [web-ui.md](web-ui.md)).
- The bridge runs in AP+STA mode while it joins the home network. The hotspot stays up, so the result of joining is shown on the page the person already has open. They never have to guess whether it worked.
- **Only Wi-Fi happens on the hotspot.** Once the bridge has joined and has an IP address, the page shows that address. The person switches the phone back to the home network and continues setup there, by tapping the address or by being moved there automatically. Tasmota uses the same pattern. Everything after joining runs on the home network, where the phone has to be anyway for HomeKit and Matter pairing, and in a normal browser instead of the captive portal mini-browser.
- **The admin password comes first on the home network.** Every screen after it can see or change the bridge's devices and accounts, so the person creates the password before anything else, and the rest of setup runs in that admin session. During setup the password can't be created over the hotspot, where anyone nearby could connect first. The person may also go without a password, after a warning ([protect](#protect)); the bridge then trusts every device on the home network, never the hotspot.
- **Then the bridge itself:** its name, which is its address on the network, and the smart home platform. Devices come after that, and pairing last.
- The hotspot stays up after the handoff, so a person who can't reach the new address can rejoin it and read the address again. It switches itself off 5 minutes after setup finishes. If setup is never finished, it switches off 30 minutes after the bridge joined the network.

### Wi-Fi from the installer

A bridge flashed from the [web installer](firmware-update.md#first-install-from-the-browser) can get its Wi-Fi network over USB instead, through Improv Wi-Fi over serial:

- Right after flashing, the installer asks for the network and password and sends them to the bridge. The bridge joins in station mode, as it would from the `pw` screen. Improv has a single "unable to connect" error, so the installer can't say which of the three failures happened.
- On success the bridge reports `http://<ip>/` as its address, and the installer's link opens it. The computer is on the home network already, so setup continues there at `protect`. The screens `welcome` to `joined` are skipped, and nobody needs to join the hotspot.
- On failure the person can try again in the installer, or close it and use the hotspot as usual.
- Improv over USB also works after setup, to move the bridge to another network. Physical access already allows reflashing, so this exposes nothing new.

### Wi-Fi from the build

A custom build can carry the network in its build options (`KB_WIFI_SSID`). The bridge joins it on first boot, and setup continues at `protect` on the home network. The hotspot still comes up, in case the preset is wrong.

## Screens

A bar of five segments at the top shows the step, captioned with its name: "Step 2 of 5: Password". The steps are Wi-Fi, Password, Bridge, Devices and Home App. `welcome` lists the same five steps instead, and `done` shows none. The bar appears only in setup mode; the same screens reached after setup (`create`, `login`, `wifi`) have none.

| Screen | Served on | Step | Back goes to | Purpose |
|---|---|---|---|---|
| `welcome` | hotspot | none | none | Lists the five steps; shows which hotspot the phone is on |
| `wifi` | hotspot | 1 | `welcome` | Pick the home network from a scan |
| `pw` | hotspot | 1 | `wifi` | Enter the Wi-Fi password |
| `connecting` | hotspot | 1 | none | Live progress of joining the network |
| `error` | hotspot | 1 | `pw` | Why joining failed and what to try |
| `joined` | hotspot | 1 | none | The bridge's new address, and the handoff to it |
| `protect` | home network | 2 | none | Create the admin password, or go without one |
| `login` | home network | 2 | none | Sign in again, when the session ended (for example after a restart) |
| `name` | home network | 3 | none | Name the bridge: its address on the network |
| `choose` | home network | 3 | `name` | Pick Apple Home (HomeKit), Matter, or neither. Skipped when the image carries one platform |
| `discover` | home network | 4 | `choose` (`name` when it was skipped) | Find devices, sign in to accounts, choose what to add |
| `key` (sheet over `discover`) | home network | 4 | `discover` | Enter an adapter's key or password |
| `acct` (sheet over `discover`) | home network | 4 | `discover` | Sign in to a brand's account |
| `probe` (sheet over `discover`) | home network | 4 | `discover` | Add a device by its address |
| `pair` | home network | 5 | `discover` | Start the platform; show the pairing code and QR code. Skipped when neither was picked, or no device was added |
| `done` | home network | none | none | Summary; setup is finished |

Opening the bridge's address on the home network while setup is unfinished goes to `protect` when the admin password was neither created nor declined, to `login` when there is a password and this browser has no session, and otherwise to the screen the person last reached there (`name` by default).

A language button sits in the top-right corner of every screen (see [Language](web-ui.md#language)). An image built with one language has no button.

### welcome

- Title "Set Up KazeBridge32" and a one-line pitch: your air conditioners and other appliances in a smart home app without Homebridge. An image with Daikin's integration alone names Daikin air conditioners.
- Five numbered steps, the same as the bar: connect to your home Wi-Fi (2.4 GHz only); protect the bridge (a password for its settings); name the bridge and pick your smart home app (HomeKit or Matter); add your devices (found on your network, or through your account); add to your smart home app (by QR code).
- Primary button "Get Started" goes to `wifi`.
- Footnote "Connected to setup hotspot KazeBridge32-XXXX".

### wifi

- A scan starts when the screen opens. While it runs, the list shows a spinner and "Looking for networks…". "Scan Again" starts a new scan and is disabled while one runs.
- Each row shows the SSID (ellipsized, UTF-8 safe: SSIDs in Chinese or Japanese are common), a lock icon for secured networks, and a 3-bar signal meter. Each element has an accessible label ("Secured", "Weak/Fair/Strong signal").
- Picking a secured network goes to `pw`. Picking an open network starts `connecting` directly.
- The last row, "Other Network…", is for a network that hides its name or that the scan missed (user's decision, 2026-12-17, after Tasmota's Wi-Fi page, where the name is typed). It goes to `pw` with a "Network Name" field above the password, 1 to 32 bytes; the password may stay empty for an open network, else it needs at least 8 characters. The same row is in Change Network after setup.
- A tip below the list explains that only 2.4 GHz works, and that a router that uses one name for 2.4 and 5 GHz usually works when that name is chosen.

### pw

- Title "Enter the password for "<network>"".
- Reassurance line: the password stays on the bridge and is never sent to the cloud.
- Password field with a show/hide toggle. "Join", right under it, is disabled until at least 8 characters are entered (the WPA2 minimum).

### connecting

Two rows, each shown as not started, in progress, done or failed:

1. Join "<network>" (checking the Wi-Fi password)
2. Get an IP address (assigned by the router)

When both finish, the page moves on to `joined` by itself. When a row fails it turns red, and after a short pause the page moves to `error`.

### error

Each failure has its own title, explanation, tips, and primary action. A secondary button, "Choose Another Network", always goes back to `wifi`.

| Outcome | Fails at | Primary action | Tips |
|---|---|---|---|
| Wrong password | row 1 | "Enter Password Again" → `pw` | Case-sensitive; default password is often on the router's sticker; use the new one if changed recently |
| Network not found | row 1 | "Scan Again" → `wifi` | Move closer to the router; make sure it is 2.4 GHz; on a mesh router check that 2.4 GHz is on |
| No IP address | row 2 | "Try Again" → `connecting` | DHCP pool may be full; check MAC address filtering; restart the router |

The firmware must report which of the three happened, not a generic failure (see [architecture.md](architecture.md#wi-fi-and-setup-kb_net)).

### joined

- Title "Connected to "<network>"".
- The bridge's new address, large and tappable: `http://<ip>`. Below it the alternative `kazebridge32-xxxx.local` (this bridge's ID, matching the hotspot name), which is easier to type on iPhones but doesn't resolve on every Android phone.
- Two numbered steps: switch this phone to "<network>"; then tap the address. If this page is still open, it moves there by itself.
- Reassurance: the setup hotspot stays on until you get there, so you can come back to this page.
- Secondary button "Choose Another Network" goes back to `wifi`, for when the wrong network was picked.
- A bridge that is already set up and opened on its hotspot shows this screen too, after the admin password, titled "This Bridge Is Set Up", with its address and without "Choose Another Network". When the bridge has lost its network instead, that visitor gets `wifi` to choose the network again, led by "The bridge lost its Wi-Fi network".

**Automatic move.** While `joined` is open, the page asks `http://<ip>/api/reach` every 2 seconds. It moves to `http://<ip>/` as soon as the bridge answers that the request came from the home network, not from the hotspot (see [http-api.md](http-api.md#setup)). Without that check, the page would move while the phone is still on the hotspot, because the bridge can answer on its home address through the hotspot too, and then lose the page when the phone switches networks.

The automatic move only works where the page survives the network switch: a normal browser tab opened on `192.168.4.1`. iOS and Android close their captive portal mini-browser when the phone leaves the hotspot. There, the person opens the address in their browser by hand, which is why the address has to be easy to read and type.

### protect

- Lock icon, title "Protect This Bridge", and why: the password keeps others on the network from changing the settings or reading the Wi-Fi and account passwords stored on the bridge.
- A password field with a show/hide toggle, and the primary button "Save and Continue" right under it, enabled at 8 characters.
- Note: holding the bridge's button for 10 seconds clears the password and the IP address settings, and keeps everything else.
- Success signs this browser in and goes on to `name`. Password managers file the password under the bridge's hostname.
- **Going without a password.** A text button, "Skip", sits under the primary button. It opens a sheet, "Use Without a Password?": anyone on your home network will be able to change the bridge's settings and read the Wi-Fi and account passwords stored on it; a password can be set later in the settings. "Use Without a Password" (red) and "Cancel". Confirming goes on to `name`. The bridge then treats every device on the home network as signed in, and never a device on the setup hotspot, which anyone nearby can join. Skipping is refused over the hotspot, like creating the password.

### login

The settings pages' sign-in screen ([settings-page.md](settings-page.md#admin-password)), shown during setup when the session is gone, for example after the restart that switches platform. After signing in the page continues where it was.

### name

- Title "Name This Bridge". Lead: the name is the bridge's address on your network, so you can open its settings at `http://<name>.local`.
- One field, filled in with the current name (`kazebridge32-7f3a` by default), followed by a fixed `.local`. A hostname: 1 to 32 letters, digits and hyphens, not starting or ending with a hyphen. Capitals stay as typed, and the address works with and without them. Anything else, Chinese or Japanese characters included, shows "Use letters, digits and hyphens." under the field and disables the button. "Continue" sits right under the field.
- The name changes only the hostname, for `.local` and for the router (DHCP). The setup hotspot keeps `KazeBridge32-XXXX`, and Apple Home, Matter and MQTT keep `KazeBridge32 XXXX` and the bridge ID, so several bridges stay apart there.
- When the image carries one platform (a 4 MB build carries only HomeKit), a note under the field says so: "This bridge uses Apple Home (HomeKit). This firmware build doesn't include Matter." `choose` is skipped, and the platform is already chosen.
- A page opened at the old `.local` name moves to the new one after saving. The session cookie belongs to the old name, so with a password the person signs in again there (`login`), and setup continues where it was.

### choose

Two radio cards; "Continue" is disabled until one is picked.

| Apple Home (HomeKit) | Matter | Off |
|---|---|---|
| ✓ Simplest if everyone uses iPhone, iPad or Mac | ✓ Pairs with Apple Home, Google Home and Alexa | ✓ Nothing to pair, and more memory stays free |
| ✓ Works at home without an Apple TV or HomePod | ✓ Can be added to several apps at once | ✓ MQTT and Home Assistant still work |
| ! Shows "Uncertified Accessory"; tap Add Anyway | ! Apple Home needs an Apple TV or HomePod as a home hub | ! Apple Home, Google Home and Alexa can't control the devices |

Lead line: choose one; the choice can be changed later in the settings pages, followed by pairing again. At most one is active at a time (see [homekit-matter.md](homekit-matter.md)).

**Off** (user's decision, 2026-12-29, from 1.0.4) means no home app: the devices are controlled on the bridge's own page ([settings-page.md](settings-page.md#without-a-home-app)). Setup then has four steps, because there is nothing to pair: the bar drops its last segment, and `discover` leads straight to `done`. An image with one platform still skips this screen; its settings can turn the platform off.

The choice is stored, and the platform starts at `pair`, once the devices are on the bridge. Until then a change of mind costs nothing. Once the platform runs, coming back here and picking the other one restarts the bridge into it, because only one stack can run; the page waits for the restart and continues where it was.

### discover

The screen groups devices by how the bridge reaches them, not by brand (user's request, 2026-12-21, replacing one section per integration): with six brands and more, a section each for brands nobody uses filled the screen. Brands are marked with their first letter on a tinted tile, never a vendor logo.

- **Title row.** While searching: "Searching for Devices" (or "…Air Conditioners" in a Daikin-only image). Then "Found N Devices". Below the lead line ("Connected to <network>. Choose which ones to add."), "On your network" heads the first list, with a single "Search Again" at its right; it shows a spinner and is disabled while a search runs.
- **On your network**: one list for every brand that searches the network (Daikin, Mitsubishi Heavy Industries, Dyson), and the devices of an account brand found there before its account is signed in. Rows name the brand before the protocol and address ("Daikin, DSIOT, 192.0.2.41") when the image has more than one brand. Skeleton rows while the search runs (one under the rows found so far), "None found on this network." when nothing answered, or "The search for <brand> devices failed." with "Search Again". It ends with one "Enter IP Address" for every brand that can look at an address, which opens the `probe` sheet.
- **A signed-in account** follows as its own section, in `/api/info` order: the brand's mark and name over "Signed in as <user>" (or "Signing in…", or "Sign-in failed." in red with "Sign In Again"), the whole heading a button that opens the `acct` sheet to sign out; then the account's devices, without the brand repeated in their rows. Skeleton rows while the bridge reads the account's device list (a sign-in starts that by itself). "No devices on this account." only when the list was read and is empty, or the service said the account holds none (Mitsubishi Electric Taiwan: in no family); a brand may add where its devices come from (`acctNone.<integration>` in the string tables: for Mitsubishi Electric Taiwan, to create or join a family in its app). When the list couldn't be read, "Couldn't get the device list from <brand>." with "Search Again".
- **Accounts not signed in** share one card under the lists, whatever their number: a cloud mark, "Devices on a brand account", "Sign in to the brand's account, the one you use in its app, and its devices are listed here.", and "Sign In", which opens the `acctPick` sheet. The page speaks of brand accounts, never of apps, in its actions (user's wording, 2026-12-21). In an image with a single account brand the card names it ("<brand> Account", "Sign in to list the devices on your <brand> account.") and opens its `acct` sheet directly. The card goes once every account is signed in.
- **Device rows**, within a list ordered: ready to add, needing a key or a sign-in, already added, can't be used, and by brand in `/api/info` order within each. Each row shows the device's own name, its protocol and address, and a cloud mark when the bridge reaches it through the vendor's cloud:
  - **Ready**: a switch to include it. Ready devices start switched on.
  - **Needs adapter key** or **Needs password**: a warning badge and a button that opens the `key` sheet. No switch until the key is verified.
  - **Key verified**: a success badge and the switch, switched on.
  - **Needs the brand's account**: a device found on the network whose password comes from its brand's account (a Dyson): a warning badge, "Needs your <brand> account", and "Sign In", which opens that brand's `acct` sheet at the sign-in form, also when the account is signed in already: a device bought later, or whose password changed, needs a new sign-in. After the sign-in the device moves to the account's section, ready to add.
  - **Added**: a badge; it is already on this bridge.
  - **Cloud-only adapter**: dimmed, "Works only through its maker's cloud, which this bridge doesn't use." Where the bridge has brands of the same maker that sign in to a cloud, the line names them instead: "Works only through its maker's cloud. If you use it with one of these apps, sign in to add it: Daikin Onecta, Daikin SkyportHome." No switch. Listed so people understand why the unit is missing later.
  - **No secure connection**: a device that answered but whose encryption the bridge can't agree on, dimmed, "The bridge can't make the secure connection this adapter needs." No switch.
  - **Not supported**: a device on a signed-in account that this firmware can't control, such as a washer, dimmed with "This firmware can't control it." No switch. Every device an account returns is listed (owner's decision, 2026-12-15), except Dyson's, where only air devices are (user's decision, 2026-12-21; [dyson-protocols.md](dyson-protocols.md#discovery)), and Xiaomi Home's, where only devices that treat the air are (user's decision, 2027-01-02; [mihome-protocols.md](mihome-protocols.md#which-devices-are-listed)). The account's section says so.
  - **Offline**: a device its cloud can't reach now and the bridge has to read first (Daikin SkyportHome, Xiaomi Home), dimmed, "Offline in its app right now. Once it's back online there, search again." No switch.
  - **Not on the account**: a kumo adapter found by address that the signed-in account doesn't list, dimmed, "It isn't on the account you signed in with." No switch.
  - **Not in the home app**: a device whose kind the chosen platform doesn't show (a dehumidifier with Matter, which has no dehumidifier device type) keeps its switch and can be added, with a warning under it: "Matter doesn't support this kind of device, so it won't appear in your smart home app." (user's decision, 2026-12-19). The kinds come from `platform_kinds` in `/api/info`.
  - **Checking**: on opening the page, what the last finished search found shows at once, kept in the browser for each bridge (at most seven days, nothing on the bridge): dimmed, with a spinner labelled "Checking" in place of the switch, and not selectable, until the page's own search finishes. Rows turn live as the search finds them; one it doesn't find leaves the list when it ends (user's request, 2026-12-21). An empty list is kept only from a search the page saw finish. When the bridge has forgotten its candidates (15 minutes after the list was last read), the page keeps its rows and searches again.
- **On a reduced bridge** ([architecture.md](architecture.md#full-and-reduced-bridges)) only the Daikin section is there, and the lead line adds "This bridge controls Daikin air conditioners with a DSIOT adapter. Other devices need a bridge with more memory." Other Daikin adapters it finds are dimmed, "Needs a bridge with more memory." No switch.
- When nothing at all was found: a note to check that the devices are on and on the same network, then search again.
- **The bottom bar** stays in view while the list scrolls. Its button reads "Add N Devices" ("Add 1 Air Conditioner" and so on in a Daikin-only image); "Continue" when nothing is selected but devices were added before; otherwise "Select at Least One", disabled. It goes to `pair`.
- **Going on without a device** (user's decision, 2027-01-01, from 1.0.5). Until a device was added, a text button "Add Later" sits under the button. Setup used to need one, so a person whose devices were all unsupported or switched off could neither finish it nor open Settings to update the firmware ([issue 35](https://github.com/ctsite/KazeBridge32/issues/35)). It leads straight to `done`, with HomeKit and Matter too: with nothing to control there is nothing to pair yet. It stays a text button, because signing in to a brand's account is the next step for many, and a button that stands out would lead past it. Add Devices on the settings pages has none; its tabs lead away.
- When only some of the chosen devices could be added, the page stays, says how many were added and why the rest weren't, and switches the rest off.

The settings pages reuse this screen as "Add Devices" ([settings-page.md](settings-page.md)), where the bar sits above the tab bar.

### key (bottom sheet)

This is the generic credential sheet, configured by the integration's declared credential type ([architecture.md](architecture.md#integrations)). For Daikin's secure adapters it is a 13-digit key:

- Title "Enter the Key for <unit>". Lead: the 13-digit number marked KEY on the adapter or indoor unit label.
- Numeric input that accepts digits only, capped at 13, with a "n / 13" counter.
- "Verify" is enabled only at exactly 13 digits and shows "Verifying…" while the bridge registers with the adapter.
- When the adapter rejects the key, the field turns red and shows: "The adapter rejected this key (HTTP 403). Check the digits on the label." When it is accepted, the sheet closes and the unit becomes Key verified and selected. An adapter that can't be reached, a secure connection that fails and a bridge that is busy each say so instead of blaming the key.

A SkyFi adapter asks for its password instead, in a password field.

### acctPick (bottom sheet)

- Title "Sign In to a Brand Account". Lead: "Choose your device's brand and sign in with the account you use in its app. The bridge lists the devices on that account."
- One row per brand that signs in, in `/api/info` order: the brand's mark and name, and under it whose account that is, from the string tables (`app.<integration>`): "The account of Onecta" under Daikin Onecta, SkyportHome, "The account of Panasonic Smart App", airCloud Home (Taiwan), "airCloud Go, 白くまくんアプリ", HOTAI Smart Home, AIRMON iLIVING, MyDyson, Xiaomi Home, 三菱電機空調, MELCloud Home, "Comfort, kumo cloud". The app's name matters where the platform behind it isn't the name people know (HOTAI Smart Home runs on Exosite's). A brand without an app name in the tables shows its name alone, as Panasonic Comfort Cloud does, whose app has the same name. A signed-in account carries a "Signed in" badge. A row opens the `acct` sheet, whose left button then reads "Back" and returns here. "Close" ends the list.

### acct (bottom sheet)

- Title "Sign In to <brand>". Lead: the bridge uses this account to find the brand's devices, and to reach them when they can't be reached on the network. A brand may say otherwise in the tables (`acctLead.<integration>`): Dyson's says the bridge reads the devices and their local passwords from the account and then controls them on the network only. For a brand whose units are all reached through its cloud (`account.cloud`) it says that the bridge controls them through that cloud.
- The integration's user field (email, phone number or username, with the matching keyboard) and a password field. "Cancel" and "Sign In" sit under the fields; "Sign In" shows "Signing in…" while the bridge waits for the vendor (up to 45 seconds).
- Under the buttons, with a lock icon, whether the bridge keeps the password (`account.keeps_password`; user's decisions, 2026-12-21 and 2026-12-27): "<brand>'s sign-in expires, so your account and password are kept on this bridge. They're used only to sign in again and keep the connection, for nothing else, and are sent only to <brand>'s servers." For a brand that keeps none (Dyson, Panasonic Comfort Cloud, Hitachi airCloud Go): "Your password is sent only to <brand>'s servers, and isn't kept on this bridge."
- **A brand that asks for the account's country** (`account.regions`, Dyson and Mitsubishi Electric US/Canada; user's request, 2026-12-21): above the email, "Country or region of the account", a list of the brand's countries, each named in the page's language by the browser (`Intl.DisplayNames`, the code where it can't) and sorted by that name. It starts at the country the kept account was signed in with, else at the country in the browser's language setting when the list has it, else at "Choose…", and the button stays off until one is chosen. Both steps send it. A rejected sign-in then says: "The account details were rejected. Check the email, the password and the country, then try again."
- **A brand whose sign-in takes an emailed code** (`account.code`, Dyson; user's request, 2026-12-21): the button reads "Continue" ("Sending code…" while it waits). Once the service sent the code, the sheet turns to "Enter the Code": "<brand> emailed a code to <user>. It can take a minute to arrive.", a numeric field with one-time-code autofill, "Back" (to the user name and password) and "Sign In", and "Send a New Code" under them. A wrong code or password: "<brand> didn't accept the password or the code. Check the password first: <brand> checks it only at this step." (Dyson gives the same answer for both, and checks the password only with the code.) When the service, or the bridge on its behalf, refuses more tries: "Too many tries, so <brand> has paused sign-in for a while, up to about an hour. Try once more later." The bridge never asks for a code by itself. A brand without `account.code` may ask some accounts for a code too (Panasonic Comfort Cloud): the sheet then says whether it is in the authenticator app or a text message, offers no "Send a New Code" for an authenticator app, and answers a wrong one with "<brand> didn't accept the code. Check it, or wait for the next one, and try again."
- **After signing in** the sheet stays open and turns to the account's devices, wherever the sign-in started: setup, Add Devices, or the brand accounts on Settings (user's request, 2026-12-21). The brand's mark, with a green tick, heads "Your <brand> Devices". "Signed in as <user>. Getting the device list from <brand>…" and skeleton rows show while the bridge reads the list, which it starts before it answers the sign-in. The rows then follow, as on the discover page but without the key or sign-in buttons: ready to add first, switched on, then added, then those that can't be used. The lead becomes "Signed in as <user>. Choose the devices to add to this bridge." "Not Now" and "Add <n> Devices" ("Select at Least One" with every switch off) sit in a bar that stays at the bottom of the sheet, however long the list. Adding sends only these devices, closes the sheet with "<n> devices added", and leaves the screen under it as it was; during setup the discover page then shows them as Added, and its button reads "Continue". A refusal, such as the unit or connection limit, shows in the sheet. With nothing to add, one "Done" ends it: "No devices on this account."; "Couldn't get the device list from <brand>." with "Search Again"; or, after signing in again, "The devices on this account that the bridge can use are all added." "Not Now" leaves the devices in the account's section on Add Devices.
- A brand may add a tip, taken from the string tables (`acctTip.<integration>`). Panasonic's: the app on the phone may be signed out while the bridge uses the same account, and a second account that the main one shares its devices with avoids that.
- Errors in the sheet: the details were rejected; the code is no longer valid, so a new one is needed; the service has locked the account for a while, and trying again can prolong it; the service first wants new terms accepted or two-factor authentication set up in its app; the sign-in didn't finish (check the internet connection; Logs has the reason).
- Opened on a signed-in account whose password the bridge doesn't keep (Dyson, Panasonic Comfort Cloud, Hitachi airCloud Go), the sheet offers "Sign In Again" first, for a device that asks for it, and "Sign Out of <user>" under it.
- Opened on another signed-in account, the sheet asks "Sign Out of <brand>?" and says what follows: "Its 3 devices are removed from this bridge and from Apple Home, along with their rooms and automations there." ("None of its devices are on this bridge." when it has none). Signing out removes them, as removing each would, so they leave HomeKit, Matter and MQTT too (user's decision, 2026-12-19, replacing "the devices stay on the bridge"). Only signing out does this: a rejected password or an expired session never removes anything. "Sign Out" is red.
- **One account per brand** (user's decision, 2026-12-21, so that accounts can't take the memory the units need). Opened from the picker on a signed-in brand, the sheet adds "The bridge keeps one <brand> account. To use another one, sign out of this one first." above the sign-out text, with Back to the picker. An account the bridge keeps but can't reach (`error` or `connecting`) opens the sign-in form with its user filled in, to sign in again after a password change, and "Sign Out of <user>" under the form leads to the same sign-out text, with Back. Signing in to another user of that brand is refused (`409 other_account`): "The bridge is signed in to another <brand> account (<user>). Sign out of it first to use this one."
- Signing in, or adding an account's first device, past the bridge's connection limit is refused before anything is sent, with "Not enough resources: the bridge has reached its connection limit. Sign out of another account before adding more." (user's decision, 2026-12-19; [architecture.md](architecture.md#flash-and-memory)). An account without devices keeps no connection, so it doesn't count.

### Signing in on the service's page

Xiaomi Home's `acct` sheet has no fields for a user name and a password (`account.link`; user's requests, 2027-01-02: a choice of region, easy to follow and good to look at). The person signs in on Xiaomi's own page, which also asks for codes and pictures when it wants them, and the bridge never sees the password.

- **Title and lead**: "Sign In to Xiaomi Home", "Sign in on Xiaomi's own page, then come back here."
- **App region**: a list with "Find automatically" first, then the regions by name. It can be changed while the other page is open, which stays good.
- **Open Page** opens Xiaomi's page in a tab of its own. It reads "Preparing…" for the second or two until the bridge has the address. On a screen wide enough for it, the address is also there as a QR code, "Or scan this to sign in on your phone."; on a phone, which can't scan itself, it isn't.
- **"Once you've signed in, this page goes on by itself."** with a dot that breathes. The bridge waits, not the page: a phone may stop the page while the other tab is open. When it comes back, even reloaded, it opens the sheet again and goes on from where the bridge is.
- **The page is good for five minutes.** Somebody still looking gets a new one without asking, twice. After that, or when they were away: "The sign-in page has expired. Try again to get a new one.", with "Try Again" in the button's place.
- Under it, with a lock icon: "You type your password on Xiaomi Home's page only, so this bridge never sees it. It keeps the sign-in it is given, until you sign out."
- **Then the devices**, as after any sign-in, with the region over them, set to the one that was found. Choosing another lists that region's devices at once. With none there: "No air devices in this region. Choose the region set in the Xiaomi Home app, or add them in the app and search again." A note says which kinds are listed.
- **Opened on a signed-in account** the sheet has the region, "If a device is missing, choose the region set in the app.", "Show Devices", and "Sign Out" under them.
- Cancel, or leaving the sheet any other way, gives the sign-in up.

### probe (bottom sheet)

- Title "Add by IP Address", for a device that search can't find, for example on another subnet, or of a brand that announces nothing (Mitsubishi Electric's Wi-Fi interfaces and the kumo adapters of the United States and Canada). It is opened from the one "Enter IP Address" row; with more than one brand that can look at an address, the sheet first lists them ("Brand", one row each with its mark, a tick on the chosen one), and Look Up waits for a choice. With one, it needs no choice.
- One address field ("Look Up"). While the bridge asks, a spinner and "Looking at <address>…". Found: the sheet closes and the device appears in the list. Not found: "Nothing answered at <address>." A look-up that failed for another reason says which: no secure connection, no memory, or the network not ready.
- Under the field, the chosen brand may say where its address is found (`probeTip.<integration>` in the string tables): for Mitsubishi Electric, that search can't find its interfaces, that the router's device list shows the address, and to reserve it there; for Mitsubishi Electric US/Canada, to sign in first as well, since the bridge needs the adapter's local password from the account.
- Entering a new address for a Mitsubishi Electric unit already added moves the unit there. For a Mitsubishi Electric US/Canada unit it moves the unit from the cloud to the network.

### pair

- Opening the screen starts the chosen platform (`POST /api/platform/start`), unless it runs already. While it starts, the code area shows a skeleton. When it fails, the screen says "The bridge couldn't start <platform>." with "Restart Bridge", and the log has the details: a stack that failed halfway can only start again after a restart. The choice is kept, and the platform starts on its own after the restart, before anything else takes memory.
- Title "Add to Apple Home" or "Add to Your Smart Home App".
- The phone is already on the home network, which pairing needs. The page is usually open on the same phone that does the pairing, which can't scan its own screen. So the **code** comes first:
  - "HomeKit Setup Code" `XXX-XX-XXX`, or "Matter Manual Pairing Code", 11 digits shown as `XXXX-XXX-XXXX`;
  - a "Copy Code" button.
- **"Open in Home" (experimental, HomeKit on iPhone and iPad only).** A button that links to the bridge's HomeKit setup URI, `X-HM://…`, which is the same payload as the QR code. The Home app handles that URI scheme when the camera reads a HomeKit QR code. The hope is that Safari hands the link over the same way, so the Home app goes straight to adding this bridge with no code to type.
  - Copy: "Open in Home", 「在「家庭」App 中開啟」, 「「ホーム」App で開く」.
  - Shown only on iOS and iPadOS. iPadOS Safari reports itself as a Mac, so detect it by touch support too.
  - Matter has no known link that opens a pairing flow, so the button is HomeKit only.
  - It stays only once it is confirmed on real iPhones and iPads ([roadmap.md](roadmap.md)). If Safari doesn't open the Home app's add flow, the button is removed. The copy-code steps remain the path that always works.
- The QR code sits below, for scanning from another device, with "Save QR Code Image". A line notes that the QR code is also printed on the bottom of the bridge. It appears only when the codes come from the factory data, not when the bridge generated them itself after an erase or a self-flash.
- Numbered steps specific to the chosen platform:
  - HomeKit: in the Home app, + → Add Accessory → more options → pick the bridge → enter the code.
  - Matter: in Apple Home, Google Home or Alexa, Add Device → Matter → enter the pairing code.
  - Each device appears separately, so rooms can be assigned.
- The page asks the bridge every few seconds. Once a controller has paired, it shows "Paired with N controllers" and moves on to `done` by itself.
- "I've Added It" goes to `done` without waiting; "Pair Later" goes there too. Pairing later works from the settings pages' Pairing Code.

### done

Reaching `done` finishes setup (`POST /api/setup/finish`): the settings pages take over and the hotspot turns off 5 minutes later. The bridge also finishes setup by itself once the first controller pairs, if the admin password was created or declined, so a person who closes the page after pairing isn't left in setup mode.

- Title "You're All Set", and "N devices can now be controlled in <app>.", counting only the devices the platform shows. Added devices it doesn't show are named in a warning: "Matter doesn't support <names>, so they won't appear in <app>. You can use them on the settings pages and over MQTT." After "Pair Later" with nothing paired, the lead says instead that the devices are on the bridge, and that its code is under Pairing Code in the settings. With the platform off, it says that the devices are controlled on the bridge's web page, at the address below, and that a home app can be turned on later in the settings. After "Add Later" it says that there are no devices yet, to add them on the Status tab, and, unless the platform is off, where the pairing code is then. As `pair` was passed over, this screen starts the chosen platform, so that the code is there; when that fails, it says so as `pair` does, with "Restart Bridge".
- Summary rows: Wi-Fi network, the names of the added devices, platform, settings page address (the bridge's `.local` name and the IP address), and "Setup hotspot: turns off in 5 minutes".
- Note: to add units or update firmware later, open the `.local` name or the IP address in a browser on the same network. To keep the IP address the same, reserve it in the router's DHCP settings, or give the bridge a static address in its settings ([Name & Network](settings-page.md#name--network)).
- Note for Home Assistant: turn on MQTT in the settings to add the devices there.
- One button, "Open Settings Page", goes to Status. There is no back.

## Open questions

- **Unreachable new address.** Routers with client isolation or a guest network block the phone from reaching the bridge. `joined` should say what to check when the address doesn't open.
- **Android "no internet" behaviour.** Some Android phones stay on, or switch back to, a network without internet only after asking. Check that the handoff instructions match what Android shows.
- **Copying from the captive portal browser.** Copy buttons and long-press on the address may not work inside the captive portal browser. Check on real phones.
- **AP channel.** The hotspot starts on channel 1 and follows the station's channel when it joins, which can drop the phone for a moment; the page reconnects and reads the status again ([architecture.md](architecture.md#wi-fi-and-setup-kb_net)). Check with real iOS and Android phones.
- **Hotspot security.** The hotspot is open in official images, and only the Wi-Fi steps run on it. A custom build can give it a password; a password printed on the label would need factory data.
