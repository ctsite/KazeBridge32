# site

The project website, published with GitHub Pages: what KazeBridge32 is, which air conditioners it supports, and how setup looks. It is written in three languages: English at the root, `zh-TW/` and `ja/`.

Plan:

- All copy for the three languages lives in one text file. A build script in `tools/` generates the HTML pages from it, so the generated HTML is never edited by hand. Stylesheets, scripts and images under `site/assets/` are edited directly.
- A GitHub Actions workflow deploys the site on pushes that touch `site/`.
- Like the bridge's own UI, the site uses no tracking and no external fonts.
- A web installer page flashes the latest release from the browser, modelled on tasmota/install. The deploy workflow copies each release's parts for every chip into the site ([firmware-update.md](../docs/firmware-update.md#first-install-from-the-browser)).

The detailed documentation stays in [docs/](../docs/README.md). The site links to it rather than duplicating it.
