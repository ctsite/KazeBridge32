# kb_homekit

HAP bridge built on `esp-homekit-sdk`: one bridged accessory per unit (HeaterCooler and optional services). Translates between HAP characteristics and `kb_core`'s climate kind. Starts only when the platform setting is HomeKit, and must not use port 80.

Depends on: `kb_core`, `kb_settings`.

Spec: [homekit-matter.md](../../docs/homekit-matter.md#homekit)
