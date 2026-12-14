# tools

Build and release helpers. Planned:

| Tool | Purpose |
|---|---|
| `build_web.py` | Inline, minify and gzip the web UI into one file; fail above 64 KB ([web-ui.md](../docs/web-ui.md#source-layout-and-build-planned)) |
| Mock API server | Serve the web UI against a fake bridge in a desktop browser, with every success and failure outcome |
| Release signing | Sign firmware images in CI; the private key never enters the repository ([firmware-update.md](../docs/firmware-update.md#signing-keys)) |
| Factory data | Generate the per-bridge `fctry` partition: HomeKit setup code and ID, Matter passcode and discriminator |
| Website build | Generate `site/` pages in three languages from one text file |
| Installer manifest | Write the web installer's ESP Web Tools manifest from a release's parts for each chip ([firmware-update.md](../docs/firmware-update.md#first-install-from-the-browser)) |

Tools use Python with the standard library where possible, because ESP-IDF already provides Python.
