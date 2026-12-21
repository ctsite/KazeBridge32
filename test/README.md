# test

- `host/`: unit tests for the code that needs no hardware: each integration's parsing and encoding (`kb_int_daikin`, `kb_int_panasonic`, `kb_int_hitachi`, `kb_int_exosite`), `kb_core`'s device kinds (write merging, capabilities), and settings documents across versions. That code includes no ESP-IDF header, so it builds and runs on the development machine. Run every test with `make -C test/host`, or one with `make -C test/host <test>`, for example `test_kinds`. Each `<area>.mk` lists its tests. The tests compile cJSON from `$IDF_PATH` (default `~/esp/esp-idf-v5.5.5`), and `test_melec` its mbedtls AES and base64; nothing else of the SDK is needed.
- `fixtures/`: device replies and stored documents the tests read:
  - `daikin/`: replies per protocol (UDP discovery, dsiot, BRP069, AirBase, SkyFi);
  - `panasonic/`: cloud replies, a `/device.xml` and SSDP answers. They are synthesized, following the reference plugin's examples ([panasonic-protocols.md](../docs/panasonic-protocols.md));
  - `hitachi/`: Cognito, device list and MQTT payloads, synthesized from the reference plugin's types ([hitachi-protocols.md](../docs/hitachi-protocols.md));
  - `exosite/`: sign-in, device list, device and change replies of the real cloud, with every identifier replaced ([exosite-protocols.md](../docs/exosite-protocols.md));
  - `melec/`: Mitsubishi Electric `/smart` status replies made up byte by byte with fake MACs and serials, and two encrypted with `openssl` as another implementation would ([mitsubishi-electric-protocols.md](../docs/mitsubishi-electric-protocols.md#part-3-local-smart)); and `context.json`, a MELCloud Home account context written in the recorded shape with made-up values: one unit in both the own and a shared building, settings as words and as digits, an identifier that isn't a MAC, and a heat pump ([Part 2](../docs/mitsubishi-electric-protocols.md#part-2-melcloud-home));
  - `settings/<version>/`: the settings documents each release writes (`0.1.0` for the first one), which every later version must still read ([compatibility](../docs/architecture.md#compatibility-across-versions)).

Fixtures must be anonymized before they are committed. Replace MAC addresses, IP addresses, SSIDs, unit names, adapter keys, account names, tokens and device IDs with neutral values.
