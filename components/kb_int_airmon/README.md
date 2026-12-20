# kb_int_airmon

Mitsubishi Heavy Industries air conditioners with the AIRMON Wi-Fi controller (Taiwan, app AIRMON iLIVING), through the app's cloud: HTTPS for sign-in, the device list and a unit's state, and the vendor's MQTT broker (plain TCP) for pushed state and commands. There is no known local protocol, so every unit is marked as reached through the cloud. Full bridges only.

- `src/airmon_proto.c`: sign-in bodies and replies, the access token's claims, the device list, unit status in both message forms, the mapping to kb_core's climate kind, and the command messages. No ESP-IDF headers; host-tested in `test/host/test_airmon.c`.
- `src/airmon_session.c`: tokens, the session task (REST reads, the MQTT client), discovery and the per-unit calls.
- `src/kb_int_airmon.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_AIRMON` (default on), the session and MQTT task stacks, and the most devices per account.

Depends on: `kb_core`.

Spec: [docs/airmon-protocols.md](../../docs/airmon-protocols.md). Nothing in it has been checked against the real cloud yet.
