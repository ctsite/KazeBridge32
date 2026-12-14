# kb_settings

Typed settings stored in NVS: Wi-Fi network, added units and their adapter keys, platform choice, UI language, admin password hash, MQTT. Each area, and each unit, is one JSON document. Keys this version doesn't know are kept when saving, so settings survive upgrades and downgrades. It also builds and restores the settings backup. Secrets are write-only towards the API. Factory data (pairing codes) lives in the separate `fctry` partition and is never touched by a settings reset.

Depends on: NVS.

Spec: [architecture.md](../../docs/architecture.md#settings-kb_settings), [compatibility](../../docs/architecture.md#compatibility-across-versions), [settings backup](../../docs/settings-page.md#settings-backup)
