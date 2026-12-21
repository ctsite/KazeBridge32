# kb_int_melec

Mitsubishi Electric air conditioners with a MAC-5x7 or MAC-5x8 Wi-Fi interface (MELCloud, MELCloud Home, MELView), on the local network: the interface's `/smart` endpoint takes the unit's own bus frames, AES-encrypted, over plain HTTP. The interfaces announce nothing, so units are added by address ("Enter IP Address"); a probe of an added unit's new address moves it there. A MELCloud Home account lists the units and reaches those the local network can't (the MAC-597IF-E has no `/smart`; others when their interface stops answering). Full bridges only.

- `src/melec_proto.c`: the status reply and its frames, merging replies group by group, the mapping to kb_core's climate kind, and settings commands. No ESP-IDF headers; host-tested in `test/host/test_melec.c`.
- `src/melec_crypt.c`: the `/smart` envelope, on mbedtls alone, so the host tests run it too.
- `src/melec_home_proto.c`: MELCloud Home's pieces that need no network: PKCE, URLs and forms, the login page's `_csrf`, the cookie jar, tokens, the account context, the mapping, commands and energy. No ESP-IDF headers; host-tested in `test/host/test_melec_home.c`.
- `src/melec_home.c`: the MELCloud Home session: the sign-in walk, tokens, the session task, the shared context, discovery, and the cloud half of a unit.
- `src/kb_int_melec.c`: requests, the probe, the units' polls and commands on either path, and the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_MELEC` (default on), `CONFIG_KB_INT_MELEC_SESSION_STACK` (the MELCloud Home task, 10 KB) and `CONFIG_KB_INT_MELEC_MAX_UNITS` (the most units read from an account, 16).

Depends on: `kb_core`.

Spec: [docs/mitsubishi-electric-protocols.md](../../docs/mitsubishi-electric-protocols.md), Parts 2 (MELCloud Home) and 3 (`/smart`). Built from open-source clients and run against stand-ins; not yet against a unit or the service.
