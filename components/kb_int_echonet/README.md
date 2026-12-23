# kb_int_echonet

Home air conditioners that speak ECHONET Lite, the Japanese standard for home appliances, on the local network; Panasonic's Eolia first. Units are found by multicast or by address, need no account, and announce their changes.

- `src/el_proto.c`: frames, property maps, the identification number, and the home air conditioner class to and from kb_core's climate kind. No ESP-IDF headers; host-tested in `test/host/test_echonet.c`.
- `src/el_net.c`: the bridge's one ECHONET Lite socket (UDP 3610), open while something uses it, and the task that receives from it.
- `src/kb_int_echonet.c`: discovery, probing, the per-unit reads and writes, and registration with the unit, as the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_ECHONET` (default on, full bridges only).

Depends on: `kb_core`.

Spec: [docs/echonet-protocols.md](../../docs/echonet-protocols.md)
