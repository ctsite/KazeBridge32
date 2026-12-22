# kb_int_aircloud

Hitachi room air conditioners registered in the airCloud Go app, or in Japan's 白くまくんアプリ, through the app's cloud: HTTPS for sign-in, each home's unit list, what a model can do, and commands. The units have no local interface, so every one is marked as reached through the cloud and polled. The account runs on tokens; the password isn't kept. Full bridges only.

Taiwan's 雲端智慧控 (airCloud Home) uses another cloud: `kb_int_hitachi`.

- `src/aircloud_proto.c`: sign-in bodies, the choice between the two clouds, tokens and when a session is over, families, units, capabilities, the mapping to kb_core's climate kind, commands and what to try after a refusal. No ESP-IDF headers; host-tested in `test/host/test_aircloud.c`.
- `src/aircloud_session.c`: the tokens in use, the cloud task that runs every request, the lists shared by the units, discovery and the per-unit calls.
- `src/kb_int_aircloud.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_AIRCLOUD` (default on), the cloud task's stack, and the most units per account.

Depends on: `kb_core`.

Spec: [docs/aircloud-protocols.md](../../docs/aircloud-protocols.md). Written from what other clients have published; no account and no unit has been tried yet.
