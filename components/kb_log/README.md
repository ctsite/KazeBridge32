# kb_log

Keeps the last 64 KB of log lines in a RAM ring buffer by hooking the ESP-IDF log output, and fans new lines out to live subscribers (the web UI WebSocket). Lines are English, with a timestamp, a level `I/W/E` and a short tag (`boot`, `wifi`, `poll`, `http`, `cloud`, `mqtt`, `hap`, `matter`, `ota`).

Depends on: no other project component.

Spec: [architecture.md](../../docs/architecture.md#logging-kb_log), [settings-page.md](../../docs/settings-page.md#logs)
