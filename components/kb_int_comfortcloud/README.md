# kb_int_comfortcloud

Panasonic air conditioners on the Comfort Cloud app (Europe, Oceania and much of Asia, among others), through the app's cloud: HTTPS for sign-in, the device list, each unit's status and commands. There is no known local protocol and no push channel, so every unit is marked as reached through the cloud and polled, sparingly: the service blocks accounts that ask too much. The Taiwanese Panasonic app is another integration, `kb_int_panasonic`. Full bridges only.

- `src/cc_proto.c`: the request key, error answers, the device list, unit status, the mapping to kb_core's climate kind, and command bodies.
- `src/cc_sched.c`: the account's request budget, pauses after HTTP 429, and when each unit is read, from which source.
- `src/cc_auth.c`: the sign-in as a machine without a network, second factor included, and which hosts may receive anything of an account.
- `src/cc_session.c`: the tokens, the cloud task that runs every request, discovery and the per-unit calls.
- `src/kb_int_comfortcloud.c`: the `kb_integration_t`.

The first three have no ESP-IDF headers and are host-tested in `test/host/test_comfortcloud.c` and `test/host/test_comfortcloud_auth.c`.

Kconfig: `CONFIG_KB_INT_COMFORTCLOUD` (default on), the cloud task's stack, and the most devices listed per account. The brand's name is one `#define`, `CC_BRAND` in `src/cc_proto.h`.

Depends on: `kb_core`, and two certificate authorities in `config/certs/extra_roots.pem`, which ESP-IDF's bundle lacks.

Spec: [docs/comfort-cloud-protocols.md](../../docs/comfort-cloud-protocols.md). Nothing in it has been checked against an account or a unit yet.
