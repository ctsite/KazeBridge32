# kb_int_kumo

Mitsubishi Electric air conditioners sold in the United States and Canada, with a kumo adapter (PAC-USWHS002-WF-1 or -2): through the account of the Mitsubishi Comfort app (United States) or the kumo cloud app (Canada), and on the local network where that account gives a unit's local password. The adapters announce nothing, so a unit is reached on the network once its address was entered ("Enter IP Address"); before that, and when the adapter stops answering, it goes through the cloud. Full bridges only.

- `src/kumo_proto.c`: request bodies and replies of both clouds and the adapter, the local request's token, and the mapping to kb_core's climate kind. No ESP-IDF headers.
- `src/kumo_tree.c`: reads the units out of the Canadian sign-in's reply as it arrives, since the whole is too large to keep. No ESP-IDF headers.
- `src/kumo_model.c`: what the bridge knows of one unit and the rules for what is sent to it, the same on every path (a unit that is off gets nothing without a mode), and the timers and limits: which path to use, refused sign-ins, the request budget. No ESP-IDF headers.
- `src/kumo_cloud.c`: the account's session: sign-in, tokens, the one task that makes every request, the list of units, readings and commands.
- `src/kumo_local.c`: one request to an adapter, and recognising one.
- `src/kb_int_kumo.c`: the units' polls and commands on either path, discovery, the probe, and the `kb_integration_t`.

The first three are host-tested in `test/host/test_kumo.c` and `test/host/test_kumo_tree.c`.

Kconfig: `CONFIG_KB_INT_KUMO` (default on), `CONFIG_KB_INT_KUMO_SESSION_STACK` (the cloud task, 10 KB) and `CONFIG_KB_INT_KUMO_MAX_UNITS` (the most units of an account, 24).

Depends on: `kb_core`.

Spec: [docs/mitsubishi-comfort-protocols.md](../../docs/mitsubishi-comfort-protocols.md). Built from the notes and code of open-source clients; not yet run against the service or a unit.
