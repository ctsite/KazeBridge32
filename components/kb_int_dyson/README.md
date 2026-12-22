# kb_int_dyson

Dyson purifier fans and Hot+Cool heaters. The MyDyson account is used at sign-in only, for the device list and each unit's local password; after that the bridge talks to each unit's own MQTT broker on the local network. The account's password isn't kept. Full bridges only, at most four units.

- `src/dyson_proto.c`: the account's bodies and replies, unit states and commands, and the mapping to kb_core's climate and air purifier kinds. No ESP-IDF headers; host-tested in `test/host/`.
- `src/kb_int_dyson.c`: the sign-in, discovery, the units' connections and the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_DYSON` (default on).

Depends on: `kb_core`.

Spec: [docs/dyson-protocols.md](../../docs/dyson-protocols.md).
