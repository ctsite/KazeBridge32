# kb_int_onecta

Daikin air conditioners and air purifiers registered in the Onecta app (Europe, the Middle East and Africa), through the app's cloud: HTTPS for the sign-in, the account's list of units, and commands. It is the only way to adapters without a local interface, such as BRP069C4x. Every unit is marked as reached through the cloud and polled. The account runs on tokens; the password is kept only to sign in again when they aren't taken any more. Full bridges only.

A unit that `kb_int_daikin` reaches on the home network is listed there alone (`yields`).

- `src/onecta_proto.c`: the requests of the sign-in and what their answers mean, tokens, the request budget, the list cut into its units as it arrives, the mapping to kb_core's climate and air purifier kinds, and commands. No ESP-IDF headers; host-tested in `test/host/test_onecta.c`.
- `src/onecta_session.c`: the tokens in use, the cloud task that runs every request, the list shared by the units, discovery and the per-unit calls.
- `src/kb_int_onecta.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_ONECTA` (default on), the cloud task's stack, and the most units per account.

Depends on: `kb_core`.

Spec: [docs/onecta-protocols.md](../../docs/onecta-protocols.md). Written from Daikin's documentation and from what other clients have published; no account and no unit has been tried yet.
