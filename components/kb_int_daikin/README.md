# kb_int_daikin

The Daikin integration. It covers UDP discovery and the five local protocols (dsiot, BRP069, AirBase, BRP072C, SkyFi). It translates them into `kb_core`'s climate kind, and declares the credential each adapter needs: a 13-digit key for BRP072C, a password for SkyFi. Unit IDs are `daikin:<adapter MAC>`. Parsing and encoding code stays free of ESP-IDF headers, so it can be tested on the host.

Depends on: `kb_core` only. Enabled with `CONFIG_KB_INT_DAIKIN`.

Spec: [daikin-protocols.md](../../docs/daikin-protocols.md), [architecture.md](../../docs/architecture.md#integrations)
