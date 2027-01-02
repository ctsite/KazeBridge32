# kb_int_mihome

Air conditioners, bathroom and room heaters, dehumidifiers, fans, air purifiers and ventilation in a Xiaomi Home (Mi Home) account. The person signs in on Xiaomi's own page; the bridge gets the device list, each device's key and its type, reads the type's public specification, and then controls the device on the home network where it allows that, and through Xiaomi's cloud otherwise.

- `src/xm_proto.c`: miIO packets, the cloud's signed and encrypted requests, the account service's answers, and the device list read as it arrives. No ESP-IDF headers; host-tested in `test/host/test_mihome.c`.
- `src/xm_spec.c`: a MIoT specification to a compact profile, and values to and from kb_core's state. No model is named in it. Host-tested there too.
- `vocab/`: the words specifications use for modes and speeds, as data.
- `src/xm_cloud.c`: the sign-in, the session and its renewal, lists, specifications and properties over HTTPS, in one task. `test/host/test_mihome_cloud.c` runs it against a made-up service.
- `src/xm_lan.c`: requests over UDP, and finding a device whose address changed.
- `src/kb_int_mihome.c`: discovery and the units. `test/host/test_mihome_unit.c` runs it over a made-up device.

Kconfig: `CONFIG_KB_INT_MIHOME` (default on, full bridges only).

Depends on: `kb_core`.

Spec: [docs/mihome-protocols.md](../../docs/mihome-protocols.md)
