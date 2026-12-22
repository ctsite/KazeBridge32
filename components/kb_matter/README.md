# kb_matter

Matter Aggregator built on `esp-matter`: one bridged endpoint per unit (Thermostat for climate units, Air Purifier, Fan for ventilators and fans; dehumidifiers aren't exposed), which is also an Electrical Sensor when the unit meters its energy, and an outdoor temperature sensor of its own for up to 8 units where it is turned on, commissioned over the LAN (no BLE). Makes the passcode, discriminator and salt on first start and keeps them in the `fctry` partition. Starts only when the platform setting is Matter. Built only into images with Matter: the root `CMakeLists.txt` leaves it out of 4 MB builds and of builds with `KB_MATTER 0`.

Depends on: `kb_core`, `kb_net`, `kb_settings`.

Spec: [homekit-matter.md](../../docs/homekit-matter.md#matter)
