# test

Planned:

- `host/`: unit tests for the parts of `kb_core` and the integrations (`kb_int_*`) that need no hardware, such as response parsing, value encoding, write merging and capability detection. They build and run on the development machine.
- `fixtures/`: captured adapter responses per protocol and firmware version.

Fixtures must be anonymized before they are committed. Replace MAC addresses, IP addresses, SSIDs, unit names and adapter keys with neutral values.
