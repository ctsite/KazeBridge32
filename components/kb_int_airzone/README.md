# kb_int_airzone

Air conditioners of any make with an Airzone Aidoo Pro controller, and the zones of an Airzone system, over the devices' own Local API on the home network. No account.

- `src/az_proto.c`: HTTP replies, the JSON of zones, systems and web servers, and a zone to and from kb_core's climate kind. No ESP-IDF headers; host-tested in `test/host/test_airzone.c`.
- `src/az_http.c`: one request on a socket of its own, sent in one piece.
- `src/kb_int_airzone.c`: discovery, probing, and the devices: all zones of one share its connection and its readings.

Kconfig: `CONFIG_KB_INT_AIRZONE` (default on, full bridges only).

Depends on: `kb_core`.

Spec: [docs/airzone-protocols.md](../../docs/airzone-protocols.md)
