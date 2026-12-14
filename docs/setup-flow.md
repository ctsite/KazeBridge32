# First-time setup flow

This is the specification for what a person sees between unboxing the bridge and controlling their air conditioners from a smart home app. The settings pages used after setup are specified in [settings-page.md](settings-page.md). Visual and copy rules shared by both are in [web-ui.md](web-ui.md).

## Where it runs

- On first boot, or whenever no Wi-Fi network is saved, the bridge starts a setup hotspot named `KazeBridge32-XXXX`. `XXXX` is the last four hex digits of the bridge's MAC address, so several bridges in one home can be told apart.
- Joining the hotspot opens the setup page through the phone's captive portal. The page is the same single HTML file as the settings pages (see [web-ui.md](web-ui.md)).
- The bridge runs in AP+STA mode while it joins the home network. The hotspot stays up, so the result of every step is shown on the page the person already has open. They never have to guess whether it worked.
- The hotspot switches itself off 5 minutes after setup finishes.

## Screens

Progress dots at the top show four steps. The welcome screen shows none of them filled.

| Screen | Step | Back goes to | Purpose |
|---|---|---|---|
| `welcome` | 0 | none | Explains the three steps; shows which hotspot the phone is on |
| `wifi` | 1 | `welcome` | Pick the home network from a scan |
| `pw` | 1 | `wifi` | Enter the Wi-Fi password |
| `connecting` | 1 | none | Live progress of joining the network |
| `error` | 1 | `pw` | Why joining failed and what to try |
| `discover` | 2 | `wifi` | Choose which air conditioners to add |
| `key` (sheet over `discover`) | 2 | `discover` | Enter a secure adapter's 13-digit key |
| `choose` | 3 | `discover` | Pick Apple Home (HomeKit) or Matter |
| `pair` | 3 | `choose` | Show the pairing QR code and code |
| `done` | 4 | `pair` | Summary, link to the settings page |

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

Three rows, each shown as not started, in progress, done or failed:

1. Join "<network>" (checking the Wi-Fi password)
2. Get an IP address (assigned by the router)
3. Look for air conditioners (broadcasting Daikin's discovery packet)

When all three finish, the page moves on to `discover` by itself. When a row fails it turns red, and after a short pause the page moves to `error`.

### error

Each failure has its own title, explanation, tips, and primary action. A secondary button, "Choose Another Network", always goes back to `wifi`.

| Outcome | Fails at | Primary action | Tips |
|---|---|---|---|
| Wrong password | row 1 | "Enter Password Again" → `pw` | Case-sensitive; default password is often on the router's sticker; use the new one if changed recently |
| Network not found | row 1 | "Scan Again" → `wifi` | Move closer to the router; make sure it is 2.4 GHz; on a mesh router check that 2.4 GHz is on |
| No IP address | row 2 | "Try Again" → `connecting` | DHCP pool may be full; check MAC address filtering; restart the router |

The firmware must report which of the three happened, not a generic failure (see [architecture.md](architecture.md#wi-fi-and-setup-kb_net)).

### discover

- While searching: spinner and "Looking for Daikin units on your network…". Then the title becomes "Found N Air Conditioners" with the lead line "Connected to <network>. Choose which ones to add."
- Each unit row shows its name (as set in the Daikin app), protocol and IP address, and one of these states:
  - **Ready**: a switch to include it. Ready units start switched on.
  - **Needs adapter key**: a warning badge and an "Enter Key" button that opens the `key` sheet. No switch until the key is verified.
  - **Key verified**: a success badge and the switch, switched on.
  - **Cloud-only adapter**: shown dimmed with "Cloud-only adapter. It can't be controlled on your local network." No switch. These are listed so people understand why the unit is missing later.
- Under the list: "Don't see yours? Search Again".
- The bottom button reads "Add N Air Conditioners", "Add 1 Air Conditioner", or "Select at Least One" (disabled when nothing is selected), and goes to `choose`.

### key (bottom sheet)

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

### pair

- Title "Add to Apple Home" or "Add to Your Smart Home App".
- Warning banner: switch the phone back to "<network>" before scanning. The page closes when you do. The QR code is also printed on the bottom of the bridge.
- QR code, the code beneath it ("HomeKit Setup Code" `XXX-XX-XXX`, or "Matter Manual Pairing Code", 11 digits shown as `XXXX-XXX-XXXX`), and "Save QR Code Image".
- Three numbered steps specific to the chosen platform (Home app → + → Add Accessory; or Add Device → Matter in any Matter app; each air conditioner appears separately so rooms can be assigned).
- "I've Added It" goes to `done`.

### done

- Title "You're All Set", and "N air conditioners can now be controlled in <app>."
- Summary rows: Wi-Fi network, the names of the added air conditioners, platform, settings page address (`kazebridge32.local`), and "Setup hotspot: turns off in 5 minutes".
- Note: to add units or update firmware later, open `kazebridge32.local` in a browser on the same network.
- "Open Settings Page" goes to the admin password screen ([settings-page.md](settings-page.md#admin-password)). "Done" ends setup.

## Open questions

- **Reaching `done`.** The pair screen tells people to leave the hotspot, which closes the captive portal page. How does the person get to `done` afterwards? Options: the page on `kazebridge32.local` shows the summary until it is dismissed; or setup is marked finished when the first controller pairs (HomeKit controller count or Matter fabric count goes above zero).
- **Hotspot timer.** Does the 5 minutes start at "I've Added It", at the first successful pairing, or both?
- **Saving the QR image** from inside the iOS and Android captive portal browsers may not be possible. Check on real phones, and fall back to the printed label.
- **AP channel.** In AP+STA mode the hotspot has to move to the home network's channel when the station connects, and that can drop the phone for a moment. The page must survive this (reconnect and re-read the status), or the bridge can restart the AP on the target channel before joining. See [architecture.md](architecture.md#wi-fi-and-setup-kb_net).
- **Losing the network later.** When should the bridge bring the setup hotspot back after a saved network stops working (router replaced, password changed)?
- **Hotspot security.** Should the setup hotspot be open, or protected by a password printed on the label?
