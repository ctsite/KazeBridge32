# kb_core

The brand-neutral device layer and the only owner of unit state. It holds:

- the unit registry, with IDs of the form `<integration>:<id>`;
- the device kinds with their state and capabilities (`climate` first);
- the integration interface that `kb_int_*` components implement;
- the polling schedule, with each integration's minimum request gap;
- one task per unit, with its command queue and merging;
- per-unit health and state-change events.

HomeKit, Matter, MQTT and the web UI talk only to this component, never to an integration.

Depends on: `kb_settings`, `kb_log`.

Spec: [architecture.md](../../docs/architecture.md#integrations)
