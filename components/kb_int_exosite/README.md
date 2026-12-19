# kb_int_exosite

Appliances whose app runs on Exosite's home appliance platform, through the app's cloud: an HTTPS sign-in to the app's solution, then one WebSocket to its phone API for the device list, pushed changes and commands. The first app is HOTAI Smart Home, for Hotai's dehumidifiers. There is no known local protocol, so every unit is marked as reached through the cloud.

- `src/exosite_proto.c`: the known apps, the sign-in body and reply, WebSocket requests, replies and events, and the mapping to kb_core's dehumidifier kind. No ESP-IDF headers; host-tested in `test/host/test_exosite.c`.
- `src/exosite_session.c`: the HTTPS sign-in, the session task that owns the WebSocket, discovery and the per-unit calls.
- `src/kb_int_exosite.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_EXOSITE` (default on), the session task stack, and the most devices per account.

Depends on: `kb_core`.

Spec: [docs/exosite-protocols.md](../../docs/exosite-protocols.md)
