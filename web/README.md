# web

Source of the bridge's web UI: the first-time setup flow and the settings pages in one page. `tools/build_web.py` turns it into a single gzipped HTML file of at most 128 KB, which the `kb_web` component embeds.

```
src/    index.html template, style.css, scripts
dist/   build output (not committed)
```

The strings and the languages themselves are in [`i18n/`](../i18n/README.md) at the top of the repository, shared with the project site.

Constraints, languages and look: [docs/web-ui.md](../docs/web-ui.md). Screens: [docs/setup-flow.md](../docs/setup-flow.md), [docs/settings-page.md](../docs/settings-page.md). API: [docs/http-api.md](../docs/http-api.md).

## Build

```
python3 tools/build_web.py            # writes web/dist/index.html and index.html.gz
python3 tools/build_web.py --out DIR  # writes DIR/index.html and DIR/index.html.gz
```

It prints the gzipped size and fails above 65536 bytes. Python 3 with the standard library is enough; there is no Node.js step.

## Mock bridge

```
python3 tools/mock_server.py --port 8080
```

It rebuilds the page whenever a file under `web/src/` or `i18n/` changes and answers the whole API, WebSocket included, with made-up data. Open:

- `http://localhost:8080/`: the page as seen from the setup hotspot (Wi-Fi setup).
- `http://127.0.0.1:8080/`: the page as seen from the home network. After joining Wi-Fi, the mock reports this address as the bridge's new one, so the `joined` screen's automatic move works in one desktop browser.

The admin password is `kazebridge` when a scenario starts with one set. A key of 13 equal digits is always rejected.

Scenarios choose the outcome of each action. Start with `--scenario wifi=no_ip,update=latest`, or change them while it runs by opening `http://127.0.0.1:8080/api/mock?wifi=not_found` (or `POST /api/mock` with a JSON object). `/api/mock/reset` starts over. Changing `mode`, `admin` or `integrations` resets the fake bridge. `python3 tools/mock_server.py --help` lists them all:

| Scenario | Values (first is the default) |
|---|---|
| `mode` | `setup`, `normal` |
| `admin` | `unset`, `set` |
| `via` | `auto` (by host name), `hotspot`, `home` |
| `wifi` | `ok`, `wrong_password`, `not_found`, `no_ip` |
| `credential` | `ok`, `rejected`, `unreachable` |
| `account` | `ok`, `rejected`, `unreachable` |
| `probe` | `found`, `not_found` |
| `upload` | `auto`, `ok`, `unsigned`, `bad_signature`, `damaged`, `install_failed`, `wrong_chip`, `wrong_build`, `not_firmware`. `auto` decides by content: no `0xE9` first byte is `not_firmware`; the text `DAMAGED`, `UNSIGNED`, `BADSIG`, `CHIP-S3` or `FLASH-4MB` in the file picks the matching rejection. With Official Versions Only off, `UNSIGNED` and `BADSIG` install |
| `build` | `official`, `own`: whether the running version is the project's, or somebody's own build, which may always go back |
| `update` | `available`, `latest`, `check_failed` |
| `platforms` | `both`, `homekit` (a 4 MB image without Matter) |
| `integrations` | `all` (every integration, as official images: Panasonic, Hitachi and Exosite with accounts, and units of other kinds), `daikin` (a Daikin-only custom build) |
| `sessions` | `drop`, `keep`: whether restarts end the login session |
| `mqtt` | `ok`, `error` |
| `command` | `ok`, `ignored`: unit controls take effect after 0.8 s, or are accepted but never confirmed by the unit |
| `ws` | `on`, `off`: live updates over the WebSocket, or none, so the page falls back to polling |

Restarts (firmware install, platform switch, restore, Restart Bridge) take the mock offline for a few seconds, like the real bridge.

## How the page works

- State lives in one object `S`. Each screen is a function in `V` that returns an HTML string; `R()` schedules a redraw and `morph()` patches the live DOM, so focus, caret and scroll positions survive the once-a-second refresh.
- Events are delegated: `data-a` names a click action in `A`, `data-f` a form submit action, `data-i` an input handler in `I`.
- `ENTER[screen]` runs on entering a screen, `POLL[screen]` polls the API (slower while the WebSocket is up), `EV[type]` handles WebSocket events.
- Setup screens live in state only; the settings pages use the URL hash (`#status`, `#unit/<id>`, `#net`, `#info`, `#logs`, `#mqtt`, `#fw`, `#add`, `#pairing`).
- Strings come from `t('key', {placeholder})`. `tn('key', n)` picks `key0` (if present) or the form for the language's plural category (`key1`, `keyN`, `keyFew`…). `te('rr.', code)` shows a code the bridge reports, and the code itself when no key exists. `T()` and `Tn()` return HTML-escaped text. Table rules, plural forms and how to add a language are in [i18n/README.md](../i18n/README.md); the build checks them. Never write a language code, a language's name or translated text in a script: they come from `i18n/`.
- No `localStorage` or pop-up windows, and nothing in setup depends on a file download, so the page works in captive-portal mini-browsers. The pair screen offers the pairing QR code as an optional PNG download; the code is also shown on the page.
