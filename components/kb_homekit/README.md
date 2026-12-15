# kb_homekit

HAP bridge built on `esp-homekit-sdk`: one bridged accessory per unit, for every kind: climate (HeaterCooler, a Fan service, swing, an outdoor TemperatureSensor), dehumidifier (HumidifierDehumidifier), air purifier (AirPurifier, AirQualitySensor), ventilator and fan (Fanv2, temperature sensors). Translates between HAP characteristics and `kb_core`'s device kinds. Makes the setup code and setup ID on first use and keeps them in the `fctry` partition. Starts only when the platform setting is HomeKit, and listens on port 51827, not 80.

Depends on: `kb_core`, `kb_net`, `kb_ota`, `kb_settings`.

Spec: [homekit-matter.md](../../docs/homekit-matter.md#homekit)
