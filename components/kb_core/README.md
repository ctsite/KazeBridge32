# kb_core

The brand-neutral device layer and the only owner of unit state. It holds:

- the unit registry, with IDs of the form `<integration>:<id>`;
- the device kinds with their state and capabilities (`climate`, `dehumidifier`, `air_purifier`, `ventilator`, `fan`; `kb_kinds.h`, plain C that host tests use);
- the integration interface that `kb_int_*` components implement (`kb_integration.h`);
- the polling schedule, with each integration's minimum request gap and poll interval;
- one task per unit, with its command queue and merging;
- per-unit health and state-change events;
- discovery across every integration, adding units, and their MQTT topic part;
- integration accounts (sign-in, the account and token documents);
- the bridge-wide TLS slots (`CONFIG_KB_TLS_SLOTS`) and the unit limit (`CONFIG_KB_MAX_UNITS`);
- the platform registry (`kb_platform.h`), through which the web UI reaches HomeKit or Matter;
- what a unit is to the home apps: maker, model, serial number and firmware (`kb_identity.h`, plain C; [device details](../../docs/homekit-matter.md#device-details));
- helpers the integrations share: cryptography (`kb_crypto.h`), TLS for old adapters on the local network (`kb_tls_local.h`), and sign-ins made for a browser (`kb_webauth.h`).

HomeKit, Matter, MQTT and the web UI talk only to this component, never to an integration.

Depends on: `kb_settings`.

Spec: [architecture.md](../../docs/architecture.md#integrations)
