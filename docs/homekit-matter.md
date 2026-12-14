# HomeKit and Matter

The bridge exposes its air conditioners either to Apple Home over HomeKit (HAP over IP), or to any Matter controller. **Only one platform is active at a time.** The person picks it in the setup flow and can switch later, which means pairing again.

On either platform the bridge appears as `KazeBridge32 XXXX`, with its [bridge ID](architecture.md#wi-fi-and-setup-kb_net), so the nearby-accessories list in the Home app can tell several bridges apart.

## Why one at a time

- Both stacks advertise over mDNS and need their own sockets, tasks and RAM. Running only one keeps the heap within budget on an ESP32.
- Having both active would make every air conditioner appear twice in Apple Home.
- The platform choice is stored in settings and read at boot, and only the chosen stack starts. Switching saves the new choice and restarts the bridge.

Both stacks are still in the same firmware image, so flash size must allow for both (see [architecture.md](architecture.md#flash-and-memory)).

## HomeKit

- Stack: Espressif's `esp-homekit-sdk`. The bridge is a HAP **bridge accessory** with one bridged accessory per air conditioner.
- It is not MFi-certified, so Apple Home shows "Uncertified Accessory" and the person taps "Add Anyway". The setup flow warns about this.
- It works on the home network without a home hub. Remote access needs an Apple TV or HomePod, as with any HomeKit accessory.
- The setup code is `XXX-XX-XXX`, with a setup ID for the QR payload. Both are unique per bridge and stored in the factory data partition (see [architecture.md](architecture.md#flash-and-memory)).
- **Port 80 belongs to the web UI.** Give the HAP server its own port. HAP advertises its port over mDNS, so any free port works.

Service mapping, following the reference plugin's `src/accessories/climate.ts`:

| Air conditioner | HomeKit |
|---|---|
| Power, mode | `HeaterCooler`: `Active`, `TargetHeaterCoolerState`. The valid modes are limited to what the unit supports |
| Heating / cooling / idle | `CurrentHeaterCoolerState`, from compressor activity |
| Room temperature | `CurrentTemperature` |
| Setpoints | `CoolingThresholdTemperature`, `HeatingThresholdTemperature` |
| Fan speed | `RotationSpeed` (only when the unit supports fan control) |
| Swing | `SwingMode` (only when the unit has a swing axis) |
| Outdoor temperature | `TemperatureSensor` service |

## Matter

- Stack: `esp-matter` (Espressif's SDK on top of the Matter reference implementation).
- The bridge is a Matter **Aggregator**, with one bridged node endpoint per air conditioner. Each appears on its own in the controller, so rooms can be assigned per unit.
- **On-network commissioning.** By the time pairing starts, the bridge is already on the home Wi-Fi from the setup flow. Commissioning happens over the LAN, so Bluetooth LE is not needed and can be left out of the image.
- The manual pairing code has 11 digits (`XXXX-XXX-XXXX`), with a QR payload `MT:…`. The passcode and discriminator are unique per bridge and stored in the factory data partition.
- The bridge has no certified device attestation, so controllers show it as uncertified. Apple Home needs a home hub (Apple TV or HomePod) for any Matter device.
- Multi-admin: the same bridge can be added to Apple Home, Google Home and Alexa at once. The Status page shows the number of fabrics as "ecosystems".

Device type: start with **Thermostat** on each bridged endpoint (system mode, setpoints, local temperature, running state), as the reference plugin does. That plugin moved away from Room Air Conditioner for a Homebridge-specific caching reason. Check whether Apple Home handles Room Air Conditioner and Fan Control well on a native endpoint before deciding.

From the reference plugin's experience: Apple Home ignores the names of child endpoints under a bridged node, and shows a unit with outlet children as a power strip. Anything extra, such as a separate fan tile, an outdoor sensor or swing, must be its own bridged node, not a child endpoint.

## Pairing state shown in the UI

| Platform | Shown as | Source |
|---|---|---|
| HomeKit | "Apple Home, N controllers" | Number of paired HAP controllers |
| Matter | "Matter, N ecosystems" | Number of commissioned fabrics |

## Open questions

- When switching platform, should the other platform's pairing data be kept (so switching back needs no new pairing) or wiped?
- Which optional features (fan tile, swing, outdoor sensor, Econo/Comfort switches) belong in the first release, and which later? See [roadmap.md](roadmap.md).
