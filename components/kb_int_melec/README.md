# kb_int_melec

Mitsubishi Electric air conditioners with a MAC-5x7 or MAC-5x8 Wi-Fi interface (MELCloud, MELCloud Home, MELView), on the local network: the interface's `/smart` endpoint takes the unit's own bus frames, AES-encrypted, over plain HTTP. The interfaces announce nothing, so units are added by address ("Enter IP Address"); a probe of an added unit's new address moves it there. No account, no TLS. Full bridges only.

- `src/melec_proto.c`: the status reply and its frames, merging replies group by group, the mapping to kb_core's climate kind, and settings commands. No ESP-IDF headers; host-tested in `test/host/test_melec.c`.
- `src/melec_crypt.c`: the `/smart` envelope, on mbedtls alone, so the host tests run it too.
- `src/kb_int_melec.c`: requests, the probe, the units' polls and commands, and the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_MELEC` (default on).

Depends on: `kb_core`.

Spec: [docs/mitsubishi-electric-protocols.md](../../docs/mitsubishi-electric-protocols.md#part-3-local-smart). Built from open-source clients and probed against a stand-in; not yet run against a unit. MELCloud Home sign-in, for the MAC-597IF-E, which has no `/smart`, is researched in the same spec and will join this integration.
