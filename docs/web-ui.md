# Web UI

One page serves both the [setup flow](setup-flow.md) and the [settings pages](settings-page.md). The firmware embeds it and serves it from flash.

## Hard constraints

These are product requirements, not preferences. A change that breaks one needs a decision recorded in [roadmap.md](roadmap.md).

1. **One HTML file, at most 128 KB after gzip** (user's decision, 2026-12-17, raised from 64 KB once the page reached it). CSS and JavaScript are inlined. The build fails when the budget is exceeded. The page is sent from flash, so its size costs no RAM, only flash, which every build has room for, and load time over the hotspot.
2. **No external requests.** No CDN, no web fonts, no analytics. Usage statistics are sent by the bridge itself, never by the page ([usage-statistics.md](usage-statistics.md)), and links that leave the page open only when tapped. The setup page is served on a hotspot with no internet, and the settings page must work on a LAN without one.
3. **System fonts only.** Use the platform font stack per language (San Francisco/PingFang TC/Hiragino on Apple devices, Roboto/Noto on Android, Segoe UI/Microsoft JhengHei/Yu Gothic on Windows). No embedded fonts, because CJK fonts alone would blow the size budget.
4. **UTF-8 end to end.** SSIDs, unit names from the Daikin app, and translated copy can all be Chinese or Japanese. The firmware must not truncate a string in the middle of a multi-byte character.
5. **English by default**, switching to Traditional Chinese or Japanese from the phone's language (below).
6. **Works inside captive portal browsers.** On iOS and Android the setup page opens in a restricted mini-browser. Downloads, `localStorage` and pop-ups may not work there, so the flow must not depend on them.

## Language

Three UI languages: `en`, `zh-Hant`, `ja`. They are data, not code: the list, the names, the detection rules and the fonts live in [`i18n/languages.json`](../i18n/README.md), and adding a language changes no code (CI proves it with a machine-made language).

Detection, from the browser's first language tag, case-insensitive:

| Tag | Language |
|---|---|
| starts with `ja` | `ja` |
| `zh-TW`, `zh-HK`, `zh-MO`, or starts with `zh-Hant` | `zh-Hant` |
| anything else, including `zh-CN` and `de-DE` | `en` |

A globe button in the top-right corner opens a menu (English, 繁體中文, 日本語). A manual choice is **saved on the bridge**, not in the browser, and overrides detection for every visitor from then on. The button label shows the current language (`EN`, `繁中`, `日本語`). A custom build can carry fewer languages (`KB_UI_LANGUAGES`, [custom-builds.md](guide/custom-builds.md)); with only one there is nothing to choose, and the button is left out.

Set `lang` on the root element (`en`, `zh-Hant-TW`, `ja`) so the browser picks the right CJK glyphs. Give SSIDs and other user-supplied text their own `lang` when it is known.

The bridge stores any well-formed language code (a language tag of at most 15 characters) and never needs the list of languages. A page that doesn't know the stored code, for example after a downgrade from a version with more languages, follows the browser instead and keeps the stored choice for later.

Log lines stay in English in every language (see [settings-page.md](settings-page.md#logs)).

### Writing the copy

- Each language is written natively, not translated word for word. Japanese uses the Apple Home names 「ホーム」 and 「認定されていないアクセサリ」; Traditional Chinese uses 「家庭」 and 「仍要加入」, matching what people see on their own devices.
- Use full-width punctuation in CJK copy (「」、。).
- Plurals and counts are separate strings (`add1` vs `addN`), not string surgery.
- Placeholders use `{name}` syntax.

## Look and feel

Every screen has to be obvious to use and look finished (owner's rule, 2026-12-15): one clear next step per screen, its button where the thumb is, nothing that needs explaining twice.

- An iOS-settings look: grouped cards on a light gray background (light) or black (dark), 16 px corner radius, separators between rows, a blue accent, large bold titles.
- **Airflow identity.** The app mark on `welcome` is the air conditioner with moving air under it, on a blue-to-teal gradient, the same colours as the website. The gradient goes behind marks only, never behind text. The browser's tab shows the project's mark, the website's own icon (`site/assets/icon.svg`), which the build puts into the page.
- **The tab's title** is the product and the bridge's name, `KazeBridge32 - Hall`, the same on every screen, so that several bridges can be told apart (user's decision, 2026-12-25). The name is the one somebody gave, as typed and without `.local`; a bridge that still has the name it came with shows its ID, `KazeBridge32 - 7F3A`, and one named `KazeBridge32`, in capitals or not, shows the product alone. It changes as soon as a new name is saved. Until the bridge has answered, it is the product alone.
- **On a phone's home screen.** A mark beside the language on Status opens the steps for adding the page there ([settings-page.md](settings-page.md#add-to-home-screen)). The icon is the project's mark with its ground filling the square, a 180 px PNG in the page itself (`web/src/touch-icon.png`, drawn by `tools/touch_icon.py`), since phones take no SVG; its name is the one somebody gave the bridge, or the product's, without the tab's "KazeBridge32 -", which a phone would cut off.
- **Brand marks.** A brand is shown by its first letter on a tile tinted with the accent, never by a vendor logo. The one logo on the page is PayPal's, on the support button that leads there ([settings-page.md](settings-page.md#firmware)).
- **Device marks.** A device is drawn by its kind: an air conditioner, a drop for a dehumidifier, a fan for the other kinds, a warning mark for a kind the firmware doesn't know. A brand whose devices look nothing like that may have a mark of its own, drawn from the product's form, never from its logo, and used for all its devices whatever their kind (`ICONS['i.<integration>']`, chosen by data): Dyson's is a solid tower: the loop with an open slot, over a base whose top cradles it, with the base's light as a dot, for its purifiers and its Hot+Cool heaters alike (user's request, 2026-12-21). It is the third drawing that day: the first, a solid loop with a small opening floating over a flat base, blurred together on the bridge; the second, in line like the kind marks, the user found plain, and pointed to a solid icon to follow, which the mark takes its shape from without copying it. The slot is 2.6 units wide and the gap to the base 1.6, so both stay open at 24 px. It never turns; while the unit runs, air ripples out from the loop.
- **Waiting.** A list that is still loading shows skeleton rows in its own shape, not a page-wide spinner. Animations (screen fade, skeletons, the moving air, a running unit's mark, the turning fan, the air rippling from a brand's own mark, the live dot) stop under `prefers-reduced-motion`.
- **Sheets.** A question or a short form opens as a sheet from the bottom. The focus moves to its title, or to its first field, once when it opens or goes on to its next step, never on a later redraw, and stays in it: everything behind is `inert`. Escape, a tap beside the sheet and its left button close it, and the focus returns to what opened it, or to the page's title when that is gone. There is no grab handle, since a sheet can't be pulled.
- **Red** is for what can't be taken back or takes something away: removing, signing out, erasing, going without a password. A restart isn't.
- **Focus.** A field's row shows an accent bar, and a password field a ring, while it is typed in. Inside cards and the language menu, which clip what is outside them, the keyboard's ring is drawn inwards.
- **Separators** between rows start where the text does, past a mark or a number before it.
- **The primary button** sits right under a form's last field, where a phone's keyboard doesn't cover it. On long lists (Discover) it sits in a bar that stays at the bottom of the screen while the list scrolls. The bar is a solid colour: no `backdrop-filter`, which captive portal browsers may lack.
- Setup shows its progress as a bar of five segments captioned with the step's name ([setup-flow.md](setup-flow.md#screens)).
- Light and dark themes follow `prefers-color-scheme`.
- The phone width (390 px) is the main target, and the layout must also work on desktop browsers.
- **Passwords.** Every password or key field has an eye button that shows what was typed and hides it again (Wi-Fi, admin, account sign-in, adapter key, MQTT, backup). A field opened again starts hidden.
- Touch targets are at least 44 px. Buttons are real `<button>`s, inputs have `<label>`s, switches use `role="switch"` and `aria-checked`, icon-only buttons have `aria-label`, decorative SVG is `aria-hidden`.
- Icons are inline stroke SVG on a 24 px grid. No emoji and no icon fonts.
- Status colours always come with text ("Online", "Not responding"), so colour alone never carries the meaning.

## Source layout and build

```
web/
  src/            index.html template, style.css, and the scripts in load order:
                  core.js, views.js, setup.js, settings.js, usage.js,
                  homescreen.js, main.js; touch-icon.png
i18n/
  languages.json  the language registry
  ui/             one string table per language (en.json, zh-Hant.json, ja.json)
tools/build_web.py
tools/i18n.py
tools/mock_server.py
```

`tools/build_web.py` inlines the CSS, the scripts, every language's string table and what the page needs from the registry (codes, names, detection rules, fonts) into one HTML file, minifies it conservatively (indentation, blank lines and whole-line comments), gzips it reproducibly, and fails when the result is over 128 KB. It also fails when a table differs from the default language's in keys, in shape or in `{placeholders}` (count strings have the plural forms each language lists instead), when a script asks for a key the default table lacks, or when no script mentions a key. `tools/i18n.py check` also fails when code names a language itself. The format of the tables and how to add a language are in [i18n/README.md](../i18n/README.md). The output goes to `web/dist/` (`index.html` and `index.html.gz`), which is not committed. The `kb_web` component embeds the gzipped file at firmware build time and serves it with `Content-Encoding: gzip`. Its `ETag` is the firmware image's hash, so a browser that has the page asks whether it changed and gets a `304` instead of the whole page again, and never keeps an old page after an update. A page that is open while the bridge changes version loads itself again once.

The tool is written in Python with the standard library only, because ESP-IDF already provides Python. Building the firmware then needs no Node.js.

For UI work without hardware, `tools/mock_server.py` serves the page in a desktop browser against a fake bridge that implements the [HTTP API](http-api.md), WebSocket included, and acts out each outcome: wrong password, network not found, no IP, adapter key rejected, account rejected, unsigned firmware, and so on. Usage is in [web/README.md](../web/README.md).

## Size budget notes

- Keep the page under about 100 KB gzipped, leaving room under the 128 KB limit for fixes. A custom build that keeps fewer languages drops their tables (`build_web.py --langs`).
- Ship every string table inside the one file: fetching a language later would break offline captive portals. Each language costs about 6–7 KB gzipped (`python3 tools/i18n.py stats`), so the budget, not the code, limits how many languages the page can carry: with three, about two more fit. Going beyond that needs a decision recorded in [roadmap.md](roadmap.md), such as serving extra tables as separate files from the bridge.
- Draw QR codes as one SVG path computed from a module matrix. Do not ship a QR library if the firmware can send the matrix (see [http-api.md](http-api.md)).
- No framework. Plain DOM code with a small state-to-screen renderer is enough for about 15 screens.
