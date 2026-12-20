# kb_int_mhi

Mitsubishi Heavy Industries air conditioners with a WF-RAC Wi-Fi module, the module of the Smart M-Air app, on the local network. The module is found by mDNS (`_beaver._tcp`) or by its address, and answers a small JSON API on port 51443, over HTTP or HTTPS depending on its firmware. Its state travels as a base64 blob that is the indoor unit's own CNS/SPI state block, so reading and writing come down to bits and their set-bits.

- `src/mhi_proto.c`: request envelopes, replies, the airconStat blob both ways (CRC16 per block), the account-management rule and the mapping to kb_core's climate kind. No ESP-IDF headers; host-tested in `test/host/test_mhi.c`.
- `src/mhi_tables.c`: the module's indoor and outdoor thermistor tables (generated data).
- `src/mhi_http.c`: one POST per connection, with a TLS slot over HTTPS and no certificate check (the modules' certificates are self-signed).
- `src/kb_int_mhi.c`: discovery, probing, the per-unit reads and writes, and registration with the unit, as the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_MHI` (default on, full bridges only).

Depends on: `kb_core`, and ESP-IDF's `mdns` (from `kb_net`'s manifest).

Spec: [docs/mhi-wfrac-protocols.md](../../docs/mhi-wfrac-protocols.md)
