# kb_settings

Typed settings stored in NVS: Wi-Fi network, added units and their adapter keys, platform choice, UI language, admin password hash, MQTT. Each area has a schema version and migrations. Secrets are write-only towards the API. Factory data (pairing codes) lives in the separate `fctry` partition and is never touched by a settings reset.

Depends on: NVS.

Spec: [architecture.md](../../docs/architecture.md#settings-kb_settings)
