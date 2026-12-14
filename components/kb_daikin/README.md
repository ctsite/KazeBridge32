# kb_daikin

Owns everything about the air conditioners: UDP discovery, the protocol drivers (dsiot, BRP069, AirBase, BRP072C, SkyFi), the shared climate model, the polling schedule, the per-unit command queue with merging and rate limiting, and per-unit health. Parsing and encoding code stays free of ESP-IDF headers, so it can be tested on the host.

Depends on: `kb_settings`, `kb_log`.

Spec: [daikin-protocols.md](../../docs/daikin-protocols.md)
