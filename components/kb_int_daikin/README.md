# kb_int_daikin

The Daikin integration. It covers UDP discovery and the five local protocols (dsiot, BRP069, AirBase, BRP072C, SkyFi). It translates them into `kb_core`'s climate kind, and declares the credential each adapter needs: a 13-digit key for BRP072C, a password for SkyFi. Unit IDs are `daikin:<adapter MAC>`, or `daikin:skyfi-<host>` for SkyFi.

Depends on: `kb_core` only (and ESP-IDF). Enabled with `CONFIG_KB_INT_DAIKIN`; `main/` calls `kb_core_register(kb_int_daikin())` under the same switch.

| File | What |
|---|---|
| `src/daikin_kv.c` | `key=value` replies, URL coding, UTF-8 |
| `src/daikin_json.c` | A JSON scanner that reads replies in place, without a tree |
| `src/daikin_disc.c` | Discovery replies, unit IDs, the unit's cfg object |
| `src/daikin_dsiot_codec.c` | dsiot requests, reading, decoding, writes |
| `src/daikin_brp069_codec.c` | BRP069 and AirBase state, full-state writes, the half-degree retry |
| `src/daikin_skyfi_codec.c` | SkyFi state and `set.cgi` |
| `src/daikin_http.c` | HTTP(S) sessions on `esp_http_client` |
| `src/daikin_udp.c` | The UDP probe on lwIP sockets |
| `src/daikin_dsiot.c`, `daikin_brp069.c`, `daikin_skyfi.c` | Per-protocol poll and apply |
| `src/kb_int_daikin.c` | The integration: discover, probe, credentials, units |

The codec files use no ESP-IDF headers and are tested on the host: `make -C test/host` (`test/host/daikin.mk`, fixtures in `test/fixtures/daikin/`).

Spec: [daikin-protocols.md](../../docs/daikin-protocols.md), [architecture.md](../../docs/architecture.md#integrations)
