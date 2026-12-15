# kb_int_hitachi

Hitachi (Taiwan) air conditioners registered in the AirCloud Home app, through the vendor's cloud: AWS Cognito sign-in, the device list over HTTPS, and AWS IoT Core MQTT over WebSocket for status and commands. There is no known local protocol, so every unit is marked as reached through the cloud.

- `src/hitachi_proto.c`, `src/hitachi_sigv4.c`: request bodies, replies, topics, payloads, the mapping to kb_core's climate kind, and SigV4 presigning. No ESP-IDF headers; host-tested in `test/host/test_hitachi.c`. `src/hitachi_crypto.h` is the hash interface they use (mbedTLS on the device, a reference implementation in the tests).
- `src/hitachi_https.c`: one HTTPS POST with the certificate bundle.
- `src/hitachi_session.c`: the session task, the MQTT client and the per-unit calls.
- `src/kb_int_hitachi.c`: the `kb_integration_t`.

Kconfig: `CONFIG_KB_INT_HITACHI` (default on), the session and MQTT task stacks, and the most devices per account. The bridge needs `CONFIG_WS_BUFFER_SIZE=4096` and `CONFIG_WS_DYNAMIC_BUFFER=y` for the signed WebSocket URL.

Depends on: `kb_core`.

Spec: [docs/hitachi-protocols.md](../../docs/hitachi-protocols.md)
