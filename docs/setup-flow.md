# First-time setup flow

This is the specification for what a person sees between unboxing the bridge and controlling their air conditioners from a smart home app. The settings pages used after setup are specified in [settings-page.md](settings-page.md). Visual and copy rules shared by both are in [web-ui.md](web-ui.md).

## Where it runs

- On first boot, or whenever no Wi-Fi network is saved, the bridge starts a setup hotspot named `KazeBridge32-XXXX`. `XXXX` is the bridge ID, the last 4 hex digits of its MAC address. The same ID appears in its hostname and on its label, so several bridges in one home can be told apart ([architecture.md](architecture.md#wi-fi-and-setup-kb_net)).
- Joining the hotspot opens the setup page through the phone's captive portal. The page is the same single HTML file as the settings pages (see [web-ui.md](web-ui.md)).
- The bridge runs in AP+STA mode while it joins the home network. The hotspot stays up, so the result of joining is shown on the page the person already has open. They never have to guess whether it worked.
- **Handoff to the home network.** Once the bridge has joined and has an IP address, the page shows that address. The person switches the phone back to the home network and continues setup there, by tapping the address or by being moved there automatically. Tasmota uses the same pattern. Everything after joining (finding air conditioners, choosing a platform, pairing) runs on the home network, where the phone has to be anyway for HomeKit and Matter pairing, and in a normal browser instead of the captive portal mini-browser.
- The hotspot stays up after the handoff, so a person who can't reach the new address can rejoin it and read the address again. It switches itself off 5 minutes after setup finishes.

### Wi-Fi from the installer

A bridge flashed from the [web installer](firmware-update.md#first-install-from-the-browser) can get its Wi-Fi network over USB instead, through Improv Wi-Fi over serial:

- Right after flashing, the installer asks for the network and password and sends them to the bridge. The bridge joins in station mode, as it would from the `pw` screen, and reports the same three failure kinds: wrong password, network not found, no IP.
- On success the bridge reports `http://<ip>/` as its address, and the installer's link opens it. The computer is on the home network already, so setup continues there at `discover`. The screens `welcome` to `joined` are skipped, and nobody needs to join the hotspot.
- On failure the person can try again in the installer, or close it and use the hotspot as usual.
- Improv over USB also works after setup, to move the bridge to another network. Physical access already allows reflashing, so this exposes nothing new.

## Screens

Progress dots at the top show four steps. The welcome screen shows none of them filled.

| Screen | Served on | Step | Back goes to | Purpose |
|---|---|---|---|---|
| `welcome` | hotspot | 0 | none | Explains the three steps; shows which hotspot the phone is on |
| `wifi` | hotspot | 1 | `welcome` | Pick the home network from a scan |
| `pw` | hotspot | 1 | `wifi` | Enter the Wi-Fi password |
| `connecting` | hotspot | 1 | none | Live progress of joining the network |
| `error` | hotspot | 1 | `pw` | Why joining failed and what to try |
| `joined` | hotspot | 1 | none | The bridge's new address, and the handoff to it |
| `discover` | home network | 2 | none | Choose which air conditioners to add |
| `key` (sheet over `discover`) | home network | 2 | `discover` | Enter a secure adapter's 13-digit key |
| `choose` | home network | 3 | `discover` | Pick Apple Home (HomeKit) or Matter |
| `pair` | home network | 3 | `choose` | Show the pairing code and QR code |
| `done` | home network | 4 | `pair` | Summary, link to the settings page |

Opening the bridge's address on the home network while setup is unfinished continues at `discover`, or at the screen the person last reached there.

A language button sits in the top-right corner of every screen (see [Language](web-ui.md#language)).

### welcome

- Title "Set Up KazeBridge32" and a one-line pitch: Daikin air conditioners in a smart home app without Homebridge.
- Three numbered steps: join your home Wi-Fi (2.4 GHz only), find your air conditioners (automatic, no wiring), add them to your smart home app (HomeKit or Matter, by QR code).
- Primary button "Get Started" goes to `wifi`.
- Footnote "Connected to setup hotspot KazeBridge32-XXXX".

### wifi

- A scan starts when the screen opens. While it runs, the list shows a spinner and "Looking for networks…". "Scan Again" starts a new scan and is disabled while one runs.
- Each row shows the SSID (ellipsized, UTF-8 safe: SSIDs in Chinese or Japanese are common), a lock icon for secured networks, and a 3-bar signal meter. Each element has an accessible label ("Secured", "Weak/Fair/Strong signal").
- Picking a secured network goes to `pw`. Picking an open network starts `connecting` directly.
- A tip below the list explains that only 2.4 GHz works, and that a router that uses one name for 2.4 and 5 GHz usually works when that name is chosen.

### pw

- Title "Enter the password for "<network>"".
- Reassurance line: the password stays on the bridge and is never sent to the cloud.
- Password field with a show/hide toggle. "Join" is disabled until at least 8 characters are entered (the WPA2 minimum).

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
- A bridge that is already set up and opened on its hotspot shows this screen too, titled "This Bridge Is Set Up", with its address and without "Choose Another Network".

**Automatic move.** While `joined` is open, the page asks `http://<ip>/api/reach` every 2 seconds. It moves to `http://<ip>/` as soon as the bridge answers that the request came from the home network, not from the hotspot (see [http-api.md](http-api.md#setup)). Without that check, the page would move while the phone is still on the hotspot, because the bridge can answer on its home address through the hotspot too, and then lose the page when the phone switches networks.

The automatic move only works where the page survives the network switch: a normal browser tab opened on `192.168.4.1`. iOS and Android close their captive portal mini-browser when the phone leaves the hotspot. There, the person opens the address in their browser by hand, which is why the address has to be easy to read and type.

### discover

- While searching: spinner and "Looking for Daikin units on your network…". Then the title becomes "Found N Air Conditioners" with the lead line "Connected to <network>. Choose which ones to add."
- Each unit row shows its name (as set in the Daikin app), protocol and IP address, and one of these states:
  - **Ready**: a switch to include it. Ready units start switched on.
  - **Needs adapter key**: a warning badge and an "Enter Key" button that opens the `key` sheet. No switch until the key is verified.
  - **Key verified**: a success badge and the switch, switched on.
  - **Cloud-only adapter**: shown dimmed with "Cloud-only adapter. It can't be controlled on your local network." No switch. These are listed so people understand why the unit is missing later.
  - **Not supported**: a device on a signed-in account that this firmware can't control, such as a washer, shown dimmed with "This firmware can't control it." No switch. Every device an account returns is listed (owner's decision, 2026-12-15).
- Under the list: "Don't see yours? Search Again".
- The bottom button reads "Add N Air Conditioners", "Add 1 Air Conditioner", or "Select at Least One" (disabled when nothing is selected), and goes to `choose`.

**Several integrations.** The first release has only Daikin's. Once the image carries more, discovery runs every local integration at once, and the list groups the rows by brand. An integration that needs an account finds nothing until it is signed in, so it appears below the list as an optional sign-in row, for example "Add a Panasonic account". After sign-in its units join the list. Panasonic units whose Wi-Fi module answers on the network are shown as local, and the rest are marked as reached through the cloud. Hitachi units are always marked as reached through the cloud. The search line, the name hint and the button then name no brand or device kind, for example "Looking for devices on your network…".

### key (bottom sheet)

This is the generic credential sheet, configured by the integration's declared credential type ([architecture.md](architecture.md#integrations)). For Daikin's secure adapters it is a 13-digit key:

- Title "Enter the Key for <unit>". Lead: the 13-digit number marked KEY on the adapter or indoor unit label.
- Numeric input that accepts digits only, capped at 13, with a "n / 13" counter.
- "Verify" is enabled only at exactly 13 digits and shows "Verifying…" while the bridge registers with the adapter.
- When the adapter rejects the key, the field turns red and shows: "The adapter rejected this key (HTTP 403). Check the digits on the label." When it is accepted, the sheet closes and the unit becomes Key verified and selected.

### choose

Two radio cards; "Continue" is disabled until one is picked.

| Apple Home (HomeKit) | Matter |
|---|---|
| ✓ Simplest if everyone uses iPhone, iPad or Mac | ✓ Works with Apple Home, Google Home and Alexa |
| ✓ Works at home without an Apple TV or HomePod | ✓ Can be added to several apps at once |
| ! Shows "Uncertified Accessory"; tap Add Anyway | ! Apple Home needs an Apple TV or HomePod as a home hub |

Lead line: the bridge supports both, and the choice can be changed later in the settings pages, followed by pairing again. Only one is active at a time (see [homekit-matter.md](homekit-matter.md)).

A platform the image doesn't carry (Matter on a 4 MB build, per `platforms` in `/api/info`) is shown disabled with "Not included in this firmware build." When the image carries only one, it is picked already.

The first choice starts at once. Coming back to `choose` after that and picking the other platform restarts the bridge into it, because only one stack can run; the page waits for the restart and continues at `pair`.

### pair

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
  - Each air conditioner appears separately, so rooms can be assigned.
- "I've Added It" goes to `done`.

### done

- Title "You're All Set", and "N air conditioners can now be controlled in <app>."
- Summary rows: Wi-Fi network, the names of the added air conditioners, platform, settings page address (`kazebridge32-xxxx.local` and the IP address), and "Setup hotspot: turns off in 5 minutes".
- Note: to add units or update firmware later, open `kazebridge32-xxxx.local` or the IP address in a browser on the same network. Suggest reserving the address in the router's DHCP settings, so the IP stays the same.
- "Open Settings Page" goes to the admin password screen ([settings-page.md](settings-page.md#admin-password)). "Done" ends setup.
- Both buttons end setup (`POST /api/setup/finish`). After "Done" the page says "Setup is finished. You can close this page." and keeps "Open Settings Page".

## Open questions

- **Hotspot timer.** Does the 5 minutes start at "I've Added It", at the first successful pairing, or both? And how long does the hotspot wait for the handoff when nobody ever arrives on the home network?
- **Unreachable new address.** Routers with client isolation or a guest network block the phone from reaching the bridge. `joined` should say what to check when the address doesn't open.
- **Android "no internet" behaviour.** Some Android phones stay on, or switch back to, a network without internet only after asking. Check that the handoff instructions match what Android shows.
- **Copying from the captive portal browser.** Copy buttons and long-press on the address may not work inside the captive portal browser. Check on real phones.
- **AP channel.** In AP+STA mode the hotspot has to move to the home network's channel when the station connects, and that can drop the phone for a moment. The page must survive this (reconnect and re-read the status), or the bridge can restart the AP on the target channel before joining. See [architecture.md](architecture.md#wi-fi-and-setup-kb_net).
- **Losing the network later.** When should the bridge bring the setup hotspot back after a saved network stops working (router replaced, password changed)?
- **Hotspot security.** Should the setup hotspot be open, or protected by a password printed on the label?
