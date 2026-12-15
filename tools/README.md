# tools

Build and release helpers. Rows without a file name are still planned:

| Tool | Purpose |
|---|---|
| `build_web.py` | Inline, minify and gzip the web UI into `web/dist/index.html.gz`; fail above 64 KB or on mismatched string tables. `--out DIR` writes elsewhere ([web-ui.md](../docs/web-ui.md#source-layout-and-build)) |
| `mock_server.py` | Serve the web UI against a fake bridge in a desktop browser, with every success and failure outcome: `python3 tools/mock_server.py --port 8080`, `--help` lists the scenarios ([web/README.md](../web/README.md#mock-bridge)) |
| Release signing | Done by `.github/workflows/release.yml`: the project keys come from repository secrets and never enter the repository ([firmware-update.md](../docs/firmware-update.md#signing-keys)) |
| Factory data | Generate the per-bridge `fctry` partition: HomeKit setup code and ID, Matter passcode and discriminator |
| `setup_sdks.sh` | Install exactly the SDK versions pinned in `sdk_versions.sh` into `${KB_SDK_DIR:-~/esp}`, in the layout `env.sh` expects. Safe to run again: it skips what is installed and fetches a pinned commit that changed. `--no-matter` leaves out esp-matter. CI runs it on an SDK cache miss |
| `i18n.py` | The languages and their text in `i18n/`: `check` (tables, site text, and no language named in code), `stats` (what each language costs in the page), `pseudo` (a copy with a machine-made language), `selftest` (CI: a language is added by data alone) ([i18n/README.md](../i18n/README.md)) |
| `build_site.py` | Generate the `site/` pages for every language in `i18n/languages.json` from `i18n/site.json`. `--check` fails on stale pages (CI); `--out DIR --esp-web-tools` builds a deployable copy with the pinned ESP Web Tools bundle ([site/README.md](../site/README.md)) |
| `make_manifest.py` | `assets`: stage one build's release assets from an ESP-IDF build directory. `site`: lay out a release for the web installer and write its ESP Web Tools manifests. Offsets come from `flasher_args.json` ([firmware-update.md](../docs/firmware-update.md#release-source)) |

Tools use Python with the standard library where possible, because ESP-IDF already provides Python.
