# web

Source of the bridge's web UI: the first-time setup flow and the settings pages in one page. `tools/build_web.py` turns it into a single gzipped HTML file of at most 64 KB, which the `kb_web` component embeds.

Planned layout:

```
src/    HTML template, CSS, JS
i18n/   en.json, zh-Hant.json, ja.json
dist/   build output (not committed)
```

Constraints, languages and look: [docs/web-ui.md](../docs/web-ui.md). Screens: [docs/setup-flow.md](../docs/setup-flow.md), [docs/settings-page.md](../docs/settings-page.md).
