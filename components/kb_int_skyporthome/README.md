# kb_int_skyporthome

Daikin mini splits in North America registered in the SkyportHome app (once called Daikin One Home), through the app's cloud: HTTPS for the sign-in, the account's list, each unit's reading and commands. There is no push channel, so every unit is marked as reached through the cloud and polled. The account's session is renewed with a token; the password is kept only to sign in again when that isn't taken any more. Thermostats on the same account are listed as unsupported. Full bridges only.

Many of these adapters also answer on the home network. A unit that `kb_int_daikin` reaches there is listed there alone (`yields`).

- `src/skyporthome_proto.c`: what the service's answers mean, tokens, the account's list, a unit's reading, the mapping to kb_core's climate kind, and commands. No ESP-IDF headers; host-tested in `test/host/test_skyporthome.c`.
- `src/skyporthome_session.c`: the tokens in use, the cloud task that runs every request, discovery and the per-unit calls.
- `src/kb_int_skyporthome.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_SKYPORTHOME` (default on), the cloud task's stack, and the most devices per account.

Depends on: `kb_core`.

Spec: [docs/skyporthome-protocols.md](../../docs/skyporthome-protocols.md). Written from what other clients have published; no account and no unit has been tried yet.
