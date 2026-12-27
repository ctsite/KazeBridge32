# site

The project website, published with GitHub Pages at <https://kazebridge32.ctsite.cc/> (a custom domain; `ctsite.github.io/KazeBridge32/` redirects there): what KazeBridge32 is, a 30-second film about it, which air conditioners it supports, how setup looks, and the web installer. It is written in three languages: English at the root, `zh-TW/` and `ja/`.

| Path | Contents | Edited |
|---|---|---|
| `index.html`, `zh-TW/index.html`, `ja/index.html` | Landing page | Generated |
| `sitemap.xml` | Canonical URLs for all languages | Generated |
| `install/index.html`, `zh-TW/install/`, `ja/install/` | Web installer | Generated |
| `privacy/index.html`, `zh-TW/privacy/`, `ja/privacy/` | What the bridge and the site send. The bridge's settings page links to `#statistics` | Generated |
| `assets/analytics.js` | The question about Google Analytics, and loading it after a yes | By hand |
| `assets/site.css`, `assets/site.js`, `assets/icon.svg` | Shared style; the language menu, the repository link's counts, the film and its loops, opening a brand from its app's icon; the mark | By hand |
| `assets/boba.png` | The icon of the support links | By hand |
| `assets/apps/<app>.png` | The App Store icons of the apps whose devices the bridge works with, 144×144, shown above the brands and in each brand's list (`APP_ICONS` in `tools/build_site.py`, names in `site.json`'s `app_alt`). They belong to the apps' makers, as the footer says | Taken from each app's App Store listing (its 144×144 artwork); fetch a new app's the same way |
| `assets/film/<language>-16x9.mp4`, `-4x5.mp4` and their `.jpg` | The film in each language, wide and, for phones, portrait, each with its poster. A language without one shows the default language's | Drawn outside the repository, with the same words as `site.json`'s `film_words` |
| `assets/film/keep.mp4`, `state.mp4`, `plug.mp4` and their `.jpg` | Wordless loops cut from the film, for every language: nothing is modified, the app follows the remote, and a USB cable is all it takes | The same |
| `assets/install.js` | Installer options, the own-build file check, and reading the board before installing | By hand |
| `assets/demo.js` | The demo's pretend bridge: answers the bridge page's API in the browser | By hand |
| `assets/og-<language>.png`, `assets/og.png` | Link preview images, 1200×630: each language's with its headline (`h1`), and one without words for a language that has none | Rendered by `python3 tools/og_image.py` from `tools/og_image.html` with headless Chrome; run it after changing a headline, then `tools/build_site.py` |
| `firmware/`, `assets/esp-web-tools/`, `assets/ewt-dialog.js`, `assets/esptool-js/` | Release parts, manifests, ESP Web Tools and esptool-js; added when deploying | Never committed |
| `demo/app.html` | The demo: the bridge's page from `tools/build_web.py`, with `assets/demo.js` loaded first; added when deploying | Never committed |

- **All copy lives in [`i18n/site.json`](../i18n/site.json)**, one object per language code with the same keys. Where the site says what the bridge's UI says (the HomeKit and Matter cards, the language menu, the demo tile), its `@ui` block takes the UI's own text from `i18n/ui/`, so the two never drift apart; the languages, their names and their folders come from [`i18n/languages.json`](../i18n/README.md), shared with the bridge's UI. [`tools/build_site.py`](../tools/build_site.py) generates the pages from them, so the generated HTML is never edited by hand. After changing the text or the generator, run `python3 tools/build_site.py` and commit the pages with it; CI fails when they are out of date. In the copy, `` `code` ``, `**bold**` and `[text](url)` are the only markup, `{name}` fills in a value, and `\n` in a headline marks where it breaks. zh-TW follows Taiwan usage (「家庭」, full-width punctuation), ja uses 「ホーム」, and both use the terms of the bridge's own UI.
- **Beta-only support.** A brand in `apps` or `brands`, or a single app's row, may end with `true`: it works with the current beta only. The page marks its heading, or the row, with the UI's word for the Beta channel (`beta` in the `@ui` block), explains under its apps how to install the beta (`beta_note`), and leaves its apps out of the row of icons above the brands. When that release becomes stable, drop the flags and the copy that mentions the beta, and name the brand where the site lists them (`home_desc`, `local_p`, `hw_rows`, the account lists in `feats` and `steps`).
- **The landing page's order** answers a visitor's questions in turn: what it is (the headline and the drawing of a unit at work), the film, *will it work with mine* (`#devices`: pick an app's icon, or a brand), why nothing has to be modified, how setup goes, the demo, HomeKit or Matter, the local network, the rest, the documentation. The film's own story goes from a room that is too warm to a cool one, and so do the page's two coloured bands (`--warm`, `--cool-room`). Every brand is a `<details>`, closed until picked; a link to an app's row (`#app-<slug>`) opens it.
- **The film** is a link to the video, with its first picture as part of the page; `site.js` puts the player in its place, so nothing is loaded before a click and it works without scripts. The loops load and play only while they are in view, have a pause button, and stay still for people who ask for less motion. The words on screen are also on the page (`film_words`), and the film is described to search engines (`film_title`, `film_desc`, `FILM_DATE`). After changing a claim here, check that the film doesn't say otherwise.
- **Names and trademarks.** The project is only an implementation of the Matter protocol, and neither its HomeKit nor its Matter support is certified: the film, the note under it, the notice under the HomeKit and Matter cards (`cert`, `#certification`) and the footer (`tm`) say so in each language, and must keep saying so. Use other makers' names only to say what the bridge works with. Don't use Apple's or Matter's logos or badges, nor wording that suggests a certified or endorsed product.
- **The installer** follows [tasmota/install](https://github.com/tasmota/install), with ESP Web Tools and esptool-js pinned in `tools/build_site.py` and served from the site. Before ESP Web Tools' dialog opens, the page reads the board's chip and flash size with esptool-js and moves to the build that fits. The spec, the asset names and the site paths are in [firmware-update.md](../docs/firmware-update.md#first-install-from-the-browser). The committed install pages have no release in them and say that none is out yet. The deployed ones offer the latest release.
- **Deploying.** [`.github/workflows/pages.yml`](../.github/workflows/pages.yml) runs on pushes to `main` that touch the site or its tools, after each release, and by hand. It downloads the latest release's assets, checks them against `SHA256SUMS`, lays them out with `tools/make_manifest.py site`, then builds the site with `tools/build_site.py --out _site --esp-web-tools`, which also builds the demo, and deploys it. The demo's pretend bridge runs the release before the latest (`--demo-version`), so its Firmware tab offers the latest, with its notes, as an update. The repository's Pages source must be set to GitHub Actions.
- **The repository link** at the right end of the header follows Tasmota's documentation: GitHub's mark, the repository's name and, below it, the release the pages offer (built in, so only in a deployable copy) with the stars and forks. `site.js` reads those two counts from GitHub's API (`api.github.com/repos/…`, no sign-in) once a browser session and keeps them in `sessionStorage`; zero counts stay hidden, and when the request fails the link shows without them. It is the site's only request to another origin before a visitor allows analytics. Below 600 px wide only the mark shows.
- **The demo** on the landing pages is the bridge's real page (`web/`) in a phone frame, so it never drifts from the firmware. [`assets/demo.js`](assets/demo.js) replaces its `fetch`, `WebSocket` and `XMLHttpRequest` for `/api/`, keeps a made-up bridge in memory (units, logs, MQTT, accounts, discovery, restarts) and answers as [docs/http-api.md](../docs/http-api.md) and `tools/mock_server.py` do. It covers the settings side, from Status on, not setup. Nothing leaves the browser, and reloading the frame starts over. Its words (unit and mode names, the network name) and the tips beside it are in `site.json` (`demo_*`); the tab names in the tips come from the UI through `@ui`. The frame passes the page's language as `?l=`. When the API changes, update `demo.js` with the mock.
- **Google Analytics only after the visitor allows it.** Until then nothing is loaded from Google and no cookie is set. `GA_ID` in `tools/build_site.py` is the site's own stream, apart from the bridges' ([docs/usage-statistics.md](../docs/usage-statistics.md)); empty means no script and no question at all, and on any host but the site's own the script does nothing. A changed mind (Analytics settings, at the foot of every page) stops it and removes its cookies.
  - `site.js` and `install.js` report events through `window.kbTrack`, which exists only after a yes: `lang_switch`, `app_pick`, `demo_use`, `link_click` (the kind of place, never the address), and `install_start`, `install_done` and `install_fail` with the build and the chip. On Android, where ESP Web Tools runs its own flow, only `install_start` is known.
  - The privacy page (`pv_*` in `site.json`) says all of this and must be kept true: a new event or a new outside request is added there in the same change.
- No external fonts or CDNs, like the bridge's own UI. Cloudflare, in front of the site, adds a bot-detection script that sets its own cookie while its JavaScript detections are on for the host, so the pages don't promise no cookies. Light and dark follow the system.

The detailed documentation stays in [docs/](../docs/README.md). The site links to it rather than duplicating it.

## Preview locally

```sh
python3 tools/build_site.py --out /tmp/kb-site --esp-web-tools
python3 -m http.server -d /tmp/kb-site 8000      # http://localhost:8000/
```

To try the installer with your own build as if it were a release, stage its parts and lay them out before building the site:

```sh
python3 tools/make_manifest.py assets --version 0.1.0 --build esp32 --build-dir build/esp32 --out /tmp/kb-rel
python3 tools/make_manifest.py site --version 0.1.0 --assets /tmp/kb-rel --out /tmp/kb-site/firmware
python3 tools/build_site.py --out /tmp/kb-site --esp-web-tools
```

Web Serial works on `localhost`, so the Connect button works in the preview.
