# Web UI

One page serves both the [setup flow](setup-flow.md) and the [settings pages](settings-page.md). The firmware embeds it and serves it from flash.

## Hard constraints

These are product requirements, not preferences. A change that breaks one needs a decision recorded in [roadmap.md](roadmap.md).

1. **One HTML file, at most 64 KB after gzip.** CSS and JavaScript are inlined. The build fails when the budget is exceeded.
2. **No external requests.** No CDN, no web fonts, no analytics. The setup page is served on a hotspot with no internet, and the settings page must work on a LAN without one.
3. **System fonts only.** Use the platform font stack per language (San Francisco/PingFang TC/Hiragino on Apple devices, Roboto/Noto on Android, Segoe UI/Microsoft JhengHei/Yu Gothic on Windows). No embedded fonts, because CJK fonts alone would blow the size budget.
4. **UTF-8 end to end.** SSIDs, unit names from the Daikin app, and translated copy can all be Chinese or Japanese. The firmware must not truncate a string in the middle of a multi-byte character.
5. **English by default**, switching to Traditional Chinese or Japanese from the phone's language (below).
6. **Works inside captive portal browsers.** On iOS and Android the setup page opens in a restricted mini-browser. Downloads, `localStorage` and pop-ups may not work there, so the flow must not depend on them.

## Language

Three UI languages: `en`, `zh-Hant`, `ja`.

Detection, from the browser's language tag, case-insensitive:

| Tag | Language |
|---|---|
| starts with `ja` | `ja` |
| `zh-TW`, `zh-HK`, `zh-MO`, or starts with `zh-Hant` | `zh-Hant` |
| anything else, including `zh-CN` and `de-DE` | `en` |

A globe button in the top-right corner opens a menu (English, 繁體中文, 日本語). A manual choice is **saved on the bridge**, not in the browser, and overrides detection for every visitor from then on. The button label shows the current language (`EN`, `繁中`, `日本語`).

Set `lang` on the root element (`en`, `zh-Hant-TW`, `ja`) so the browser picks the right CJK glyphs. Give SSIDs and other user-supplied text their own `lang` when it is known.

Log lines stay in English in every language (see [settings-page.md](settings-page.md#logs)).

### Writing the copy

- Each language is written natively, not translated word for word. Japanese uses the Apple Home names 「ホーム」 and 「認定されていないアクセサリ」; Traditional Chinese uses 「家庭」 and 「仍要加入」, matching what people see on their own devices.
- Use full-width punctuation in CJK copy (「」、。).
- Plurals and counts are separate strings (`add1` vs `addN`), not string surgery.
- Placeholders use `{name}` syntax.

## Look and feel

- An iOS-settings look: grouped cards on a light gray background (light) or black (dark), 16 px corner radius, separators between rows, a blue accent, large bold titles.
- Light and dark themes follow `prefers-color-scheme`.
- The phone width (390 px) is the main target, and the layout must also work on desktop browsers.
- Touch targets are at least 44 px. Buttons are real `<button>`s, inputs have `<label>`s, switches use `role="switch"` and `aria-checked`, icon-only buttons have `aria-label`, decorative SVG is `aria-hidden`.
- Icons are inline stroke SVG. No emoji and no icon fonts.
- Status colours always come with text ("Online", "Not responding"), so colour alone never carries the meaning.

## Source layout and build (planned)

```
web/
  src/            HTML template, CSS, JS modules
  i18n/           en.json, zh-Hant.json, ja.json
tools/build_web.py
```

`tools/build_web.py` will inline the CSS, JS and the three string tables into one HTML file, minify it, gzip it, and fail when the result is over 64 KB. The output goes to `web/dist/`, which is not committed. The `kb_web` component embeds the file at firmware build time and serves it with `Content-Encoding: gzip`.

The tool is written in Python with the standard library only, because ESP-IDF already provides Python. Building the firmware then needs no Node.js.

For UI work without hardware, a small mock of the [HTTP API](http-api.md) is planned. It will serve the page in a desktop browser and act out each outcome: wrong password, network not found, no IP, adapter key rejected, unsigned firmware, and so on.

## Size budget notes

- Ship all three string tables inside the one file. 64 KB gzip is plenty for text, and fetching a language later would break offline captive portals.
- Draw QR codes as one SVG path computed from a module matrix. Do not ship a QR library if the firmware can send the matrix (see [http-api.md](http-api.md)).
- No framework. Plain DOM code with a small state-to-screen renderer is enough for about 15 screens.
