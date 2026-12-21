# kb_int_melectw

Mitsubishi Electric air conditioners in Taiwan with Mitsubishi Electric Taiwan's IoT module (app 三菱電機空調), through the app's cloud: HTTPS for sign-in, the device lists, each unit's state and commands. There is no known local protocol and no push channel, so every unit is marked as reached through the cloud and polled. Full bridges only.

- `src/melectw_proto.c`: request bodies, the reply envelope, tokens, the device lists, unit status, the mapping to kb_core's climate kind, and command bodies. No ESP-IDF headers; host-tested in `test/host/test_melectw.c`.
- `src/melectw_session.c`: tokens, the cloud task that runs every request, discovery and the per-unit calls.
- `src/kb_int_melectw.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_MELECTW` (default on), the cloud task's stack, and the most devices per account.

Depends on: `kb_core`.

Spec: [docs/mitsubishi-electric-protocols.md](../../docs/mitsubishi-electric-protocols.md). Read from the app; nothing in it has been checked against a signed-in account or a unit yet.
