# i18n

Every language of the bridge's web UI and of the project site, as data. No code names a language: `tools/build_web.py`, `tools/build_site.py`, `tools/mock_server.py` and the page itself read this folder through `tools/i18n.py`, and the firmware checks only the form of a stored language code. `python3 tools/i18n.py check` fails when code does name one, and when firmware or page sources hold text in a language. A vendor's words, which an integration matches in device data, live in that integration's vocabulary file instead, such as [`components/kb_int_panasonic/vocab/`](../components/kb_int_panasonic/vocab/README.md).

```
languages.json   the registry: every language, in menu order
ui/<code>.json   the web UI strings, one table per language
site.json        the site copy, one block per language
```

Besides the data itself, `check` lints two sets of files:

- **A language named in code**: a quoted code of a language other than the default, a `:lang()` selector for one, or a language's name or label in its own script. It searches `web/src/` (scripts, styles and the HTML shell), `site/assets/` (scripts and styles), `tools/*.py` other than `i18n.py` itself, and the C sources of `kb_web` and `kb_settings`.
- **Text in a language** (Han, kana, hangul or full-width forms): it searches every firmware source (`.c`, `.h` and `.cpp` under `components/`, and `main/`) and the scripts and styles of `web/src/` and `site/assets/`.

Nothing else is searched: not the docs, not the integrations' vocabulary files, and for text, not the HTML shell (`web/src/*.html`).

## Adding a language

1. Add an entry to `languages.json`.
2. Copy `ui/en.json` to `ui/<code>.json` and translate the values.
3. Add a `<code>` block to `site.json`, translated from the `en` block. If the site should wait, the language still needs a block. Until it is translated, copy English into it.
4. Run `python3 tools/i18n.py check`, `python3 tools/build_web.py` and `python3 tools/build_site.py`, and commit the regenerated `site/` pages.

No other file changes. CI proves it on every push: `python3 tools/i18n.py selftest` adds a machine-made language (`en-XA`, accented English) to a copy of this folder and builds the page and the site from it. To see that language in the mock bridge, which shows any text that bypasses the tables, run:

```
python3 tools/i18n.py pseudo --out /path/outside/the/repo
python3 tools/mock_server.py --i18n /path/outside/the/repo
```

Then pick it in the language menu.

**Size is the real limit.** The page carries every table built into it and must stay within 128 KB gzipped (see [web-ui.md](../docs/web-ui.md#size-budget-notes)). A language costs about 6–7 KB. `python3 tools/i18n.py stats` shows what each one adds.

A custom build can leave languages out to make the page smaller: `KB_UI_LANGUAGES` in `config/user_config.h` lists the codes to build in, and `KB_UI_DEFAULT_LANGUAGE` the one the page falls back to ([custom builds](../docs/guide/custom-builds.md)). The firmware build passes them to `tools/build_web.py --langs` and `--default-lang`. This folder still holds every language; only that build's page leaves the others out. Official images build in all of them.

## languages.json

| Field | Meaning |
|---|---|
| `default` | The language used when nothing matches, and the reference table that every other table is checked against |
| `code` | The permanent ID: the value stored on the bridge (`ui.lang`), the table's file name and the site's block. Never change it after a release. It is a language tag of at most 15 characters (`en`, `zh-Hant`, `pt-BR`) |
| `label` | The short name on the globe button (`EN`, `繁中`) |
| `name` | The name in the language menu, written in the language itself |
| `html` | The root element's `lang` (`zh-Hant-TW`), so browsers pick the right glyphs |
| `match` | Lowercase prefixes of the browser's first language tag that select this language. The longest matching prefix wins, and a prefix may belong to one language only. `[]` for the default language |
| `plural` | The [CLDR plural categories](https://cldr.unicode.org/index/cldr-spec/plural-rules) the language's count strings have: `["one", "other"]` for English, `["other"]` for Chinese and Japanese, `["one", "few", "many", "other"]` for Russian. Always includes `other` |
| `han_text` | The `lang` given to user text written in Han characters only, such as a unit named in Chinese, while this UI language is shown. Han characters alone don't say which language they are |
| `cjk` | The site sets its tighter headline spacing for these languages |
| `font` | The page's font stack for this language. The build turns it into a `:lang()` rule |
| `site.dir` | The site folder: empty for the default language, else one name ending in `/`. Keep a folder once published, so links stay valid |
| `site.hreflang`, `site.og_locale` | The site's `hreflang` and Open Graph locale |
| `site.phrase_breaks` | The site breaks lines at phrase boundaries (`word-break: auto-phrase`), for languages written without spaces whose phrases browsers can find (Japanese) |

`text_scripts` gives user text a `lang` from its characters: kana is Japanese, hangul Korean, and `null` means "Han only": use the UI language's `han_text`.

`detect_tests` are browser tags and the language each must give. The check runs them against `match`, and they mirror the table in [web-ui.md](../docs/web-ui.md#language).

## ui/<code>.json

A flat object of keys to strings, or to lists of strings when the page shows a list (setup steps, tips). Every table has the default table's keys, the same list lengths and the same `{placeholders}`, except count strings. `tools/build_web.py` fails when a script asks for a key the default table lacks, or when no script mentions a key. A key that appears in a script only as some other string, such as an action name, still counts as mentioned.

**Count strings** (`tn('found', n)`) have one key per plural form: the stem plus `1` (one), `N` (other), `Zero`, `Two`, `Few` or `Many`, for exactly the categories the language lists in `plural`. The page asks the browser (`Intl.PluralRules`) which category a number falls in, and uses `N` when a form is missing. A form may leave out `{n}` (English `found1` is "Found 1 unit") but has the other form's other placeholders. A stem plus `0` is an optional text for none ("No units found"). It is not a plural form, so every table has it when the default table does.

**Codes the bridge reports** (a mode, a restart reason, an MQTT error) are key families such as `rr.power_on`, read with `te('rr.', code)`. A code a table doesn't have, for example from a newer bridge, shows as the code itself.

Text the page shows comes from here, never from a literal in the scripts. That includes units (`u.kb`: `{n} KB`) and labels that happen to read the same in every language today (`st.pm`: `PM2.5`), since another language may write them differently. The one exception is product and protocol names shown as they are, such as ESP-IDF, PSRAM, BSSID and TLS on the bridge information page.

## site.json

One block per language code, each with the default block's keys, shapes and placeholders. In copy, `` `code` ``, `**bold**` and `[text](url)` are the only markup, `{name}` fills in a value, and `\n` in a headline marks where it breaks. zh-Hant follows Taiwan usage (「家庭」, full-width punctuation), ja uses 「ホーム」, and both use the terms of the bridge's own UI.

Where the site says what the web UI says, it uses the UI's words (owner's decision, 2026-12-15). The `@ui` block at the top maps such site keys to UI keys, for every language at once, and the language blocks leave those keys out:

```json
"@ui": {
  "lang_menu": "langTitle",
  "tile_status": {"key": "to.cool", "args": {"t": 26}},
  "plats": ["optHome", "optMatter"]
}
```

A value is a UI key, a list of them, or `{"key", "args"}` to fill a UI string's placeholders. `check` fails on a UI key that doesn't exist, on placeholders left unfilled, and on a key that is in both `@ui` and a language block. Change the wording in `ui/<code>.json`, and the site follows on its next build. Text only the site needs stays in the language blocks, so it doesn't add bytes to the page.
