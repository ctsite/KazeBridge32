# kb_int_panasonic

The Panasonic (Taiwan) integration. It signs in to a Panasonic Smart App account, which lists the devices, their names and each model's command list. Status and commands then go to the appliance's CZ-T006/T007 Wi-Fi module on the local network (TaiSEIA over HTTP on TCP 57223), found by SSDP and `/device.xml`, with the cloud as the fallback. Devices whose GWID is not a MAC address, such as some air conditioners with built-in Wi-Fi, are reached through the cloud only. It translates air conditioners, dehumidifiers, air purifiers, heat exchangers and electric fans into `kb_core`'s `climate`, `dehumidifier`, `air_purifier`, `ventilator` and `fan` kinds. Other appliance types on the account are listed as unsupported. Unit IDs are `panasonic:<module MAC>`, or `panasonic:gw` and a hash of the GWID where that is not a MAC address.

All cloud requests run in one task of the integration, which exists only while there is cloud work, so unit tasks never need a TLS-sized stack. Parsing and encoding code (`pn_proto.h` and the files without ESP-IDF headers) is tested on the host by `test/host/test_panasonic.c`.

What a command does is read from its name first, then from its code. The words live in [`vocab/vocab.json`](vocab/README.md), not in the code; the build turns them into `pn_vocab.h`.

Depends on: `kb_core` only. Enabled with `CONFIG_KB_INT_PANASONIC`.

Spec: [panasonic-protocols.md](../../docs/panasonic-protocols.md), [architecture.md](../../docs/architecture.md#integrations)
