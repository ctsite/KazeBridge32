# HomeKit and Matter

The bridge exposes its air conditioners either to Apple Home over HomeKit (HAP over IP), or to any Matter controller. **Only one platform is active at a time.** The person picks it in the setup flow and can switch later, which means pairing again. From 1.0.4 both can be [off](#neither).

On either platform the bridge appears as `KazeBridge32 XXXX`, with its [bridge ID](architecture.md#wi-fi-and-setup-kb_net), so the nearby-accessories list in the Home app can tell several bridges apart.

## Why one at a time

- Both stacks advertise over mDNS and need their own sockets, tasks and RAM. Running only one keeps the heap within budget on an ESP32.
- Having both active would make every air conditioner appear twice in Apple Home.
- The platform choice is stored in settings and read at boot, and only the chosen stack starts. Switching saves the new choice and restarts the bridge. The other platform's pairing data is kept, so switching back may need no new pairing.

Both stacks are in the 8 MB images, so flash size must allow for both (see [architecture.md](architecture.md#flash-and-memory)). The 4 MB ESP32 build, and a custom build with `KB_MATTER 0`, have HomeKit only.

## Neither

With the platform off (user's decision, 2026-12-29) neither stack starts: no announcement, no port, none of their memory. The devices are controlled on the bridge's page, and over MQTT while it is on. Pairing data, accessory IDs and endpoint numbers stay stored, so a home app that is still paired finds the same accessories once its platform is turned on again. A device added in the meantime has its accessory ID from the start, and appears then too.

## HomeKit

- Stack: Espressif's `esp-homekit-sdk`. The bridge is a HAP **bridge accessory** with one bridged accessory per unit. A unit this firmware doesn't support gets none.
- It is not MFi-certified, so Apple Home shows "Uncertified Accessory" and the person taps "Add Anyway". The setup flow warns about this.
- It works on the home network without a home hub. Remote access needs an Apple TV or HomePod, as with any HomeKit accessory.
- HomeKit accepts a new pairing for 10 minutes after the bridge starts, as the HAP specification asks; after that the bridge stops announcing itself until it is paired or restarted. Showing the pairing code again, on the setup's pair screen or as Pairing Code in the settings, opens pairing for another 10 minutes.
- The setup code is `XXX-XX-XXX`, with a 4-character setup ID for the QR payload. They are not provisioned at the factory: the firmware makes them at random the first time HomeKit starts or its pairing code is asked for, and writes them to the `fctry` partition, where settings resets and restores don't reach them (see [architecture.md](architecture.md#settings-kb_settings)). Trivial codes such as `12345678` or eight equal digits are never made. The pairing information reports `factory` false for these generated codes; it would report true only for codes that something other than the firmware wrote to `fctry`.
- **Port 80 belongs to the web UI.** The HAP server listens on port 51827 and advertises it over mDNS.
- Accessory IDs come from each unit's settings document and never change. A unit's accessory is built from its last known capabilities, kept in the same document, so it looks the same right after a restart; a unit that has never answered gets the full climate set until its first answer, and its accessory is rebuilt under the same ID when its capabilities change. The new accessory is made before the old one is taken off the bridge, so a bridge short of memory keeps the old one rather than none.

Service mapping, following the reference plugin's `src/accessories/climate.ts`:

| Air conditioner | HomeKit |
|---|---|
| Power, mode | `HeaterCooler`: `Active`, `TargetHeaterCoolerState`. The valid modes are limited to what the unit supports |
| Heating / cooling / idle | `CurrentHeaterCoolerState`, from compressor activity |
| Room temperature | `CurrentTemperature`. A unit that has never reported one (Mitsubishi Electric Taiwan's cloud keeps it per room) shows its target instead, since HomeKit requires a value and 0 °C would mislead; one that has keeps its last reading while a reading is missing; Matter's `LocalTemperature` is null then (proposal, awaiting the user's confirmation, 2026-12-21) |
| Setpoints | `CoolingThresholdTemperature`, `HeatingThresholdTemperature` |
| Fan speed | A `Fan` service on the same accessory: `RotationSpeed` 0–6, where 0 is automatic, 1 quiet and 2–6 the five levels; 0–11 for a unit with ten levels (Dyson), where 1 is the lowest level. `On` off means automatic; on brings back the last speed (only when the unit supports fan control) |
| Swing | `SwingMode` (only when the unit has a swing axis); both axes together |
| Outdoor temperature | `TemperatureSensor` service on the same accessory (only when the unit reports one), a [shown part](#shown-parts) |

Modes HomeKit has no state for (dry, fan) show as auto when the unit has auto, else as cool or heat. A zone whose mode another one sets for the whole system (Airzone) has the system's modes as its valid ones too, so the accessory doesn't change with the season; choosing one the system isn't in turns the zone on in the system's mode ([airzone-protocols.md](airzone-protocols.md#changing)). The same holds for Matter. In auto the unit's single setpoint is the middle of the two thresholds.

| Other kinds | HomeKit |
|---|---|
| Dehumidifier | `HumidifierDehumidifier`, dehumidify only: `Active`, `CurrentRelativeHumidity`, `RelativeHumidityDehumidifierThreshold`, `WaterLevel` 100 when the tank is full |
| Air purifier | `AirPurifier`: `Active`, `TargetAirPurifierState` (auto or manual) when the unit has an automatic speed, `RotationSpeed` from 1 to the unit's number of levels, `SwingMode` when it oscillates. The air quality sensor is a [shown part](#shown-parts) |
| Ventilator (heat exchanger) | `Fanv2`: `Active`, `RotationSpeed` from 1 to the unit's number of speeds, and `TargetFanState` (auto or manual) when the unit has an automatic speed. A speed of 0 comes with `Active` off and only switches the unit off. While on auto the slider shows the last manual speed. Indoor and outdoor temperature sensors are [shown parts](#shown-parts) |
| Fan | The same `Fanv2` service, plus `SwingMode` when the fan oscillates. Turning it on or off sets every oscillation the unit has (side to side and up and down); it shows as on while either is on |
| Hot+Cool heater (Dyson) | A climate unit, since HomeKit has no other service with a heating target and a fan: `HeaterCooler` with heat and cool, where cool is Dyson's fan-only mode, and the heating target from 1 to 37 °C in whole degrees. Heating shows from the unit's own heating flag, cooling while air moves |
| Bathroom heater (Xiaomi Home) | A climate unit too: heat, cool (cool air) and auto, as far as it has them. Drying and ventilating have no state in HomeKit and show as the nearest it has; the page and MQTT set them. One that only ventilates and dries shows Auto in HomeKit and Cool in Matter, which both need one such state, and choosing it only switches the unit on |
| Room heater (Xiaomi Home) | A climate unit that only heats. One without a target temperature shows a target all the same, which HomeKit and Matter require, and setting it changes nothing |

The modes of a ventilator or a fan, like a dehumidifier's modes, are not in HomeKit yet (proposed): the reference shows one switch per mode, which adds a row of switches to the accessory. They can be set over MQTT (`ModeName`). The same goes for features such as Econo, Comfort or Powerful: HomeKit has no switches for them, and MQTT sets them ([mqtt.md](mqtt.md#commands-proposed)). Night mode, focused airflow and continuous monitoring are the exception: they can be shown as switches ([below](#shown-parts)).

### Shown parts

Besides its main service, a unit's accessory may carry more services, each chosen on the unit's page under "In Apple Home" (user's request, 2026-12-21, like homebridge-dyson-pure-cool's per-device options). Only parts the unit has are offered:

| Part | Offered when | Service |
|---|---|---|
| `outdoor` | the unit reports an outdoor temperature | `TemperatureSensor`, named Outdoor |
| `temp` | it reports a room temperature and isn't a climate unit (whose main service already shows it) | `TemperatureSensor`, named Indoor |
| `humidity` | it reports humidity and isn't a dehumidifier | `HumiditySensor` |
| `air` | it measures any of PM2.5, PM10, VOC, NO₂ or formaldehyde | `AirQualitySensor`: `AirQuality` is the worst of its readings, with `PM2.5Density` and `PM10Density` where measured. PM2.5 grades at 12, 35, 55 and 150 µg/m³, PM10 at 54, 154, 254 and 354, the VOC and NO₂ indexes at 3, 6 and 8, formaldehyde at 0.1, 0.3 and 0.5 mg/m³ |
| `night`, `focus`, `monitor` | the unit has the feature | a `Switch` each: Night Mode, Focused Airflow, Continuous Monitoring |

The defaults give 0.5's accessories: a climate unit shows its outdoor temperature; a fan or ventilator its outdoor and indoor temperatures; an air purifier its air quality. An integration may set its own defaults: Dyson's are temperature, humidity and air quality, as the Dyson app shows them. The choices are stored in the unit's document as `show` (`{"humidity": true}`, only what the person changed; unknown names are kept), sent with `PATCH /api/units/{id}` ([http-api.md](http-api.md#status-and-units)), and the accessory is rebuilt under the same ID, as for a change of capabilities. Matter shows only the outdoor temperature, and only once turned on ([below](#matter)); the choice is the same `show.outdoor` for both platforms, so one made with HomeKit carries over.

### Cooling only

Some Daikin adapters report heating and Auto on units that only cool (the reference plugin's `climateCoolingOnly`). The unit's page then offers **Cooling only** for each air conditioner of an integration that declares it (`offers_cool_only`; Daikin only so far; user's request, 2026-12-21). It is stored in the unit's document as `cool_only: true` and set with `PATCH /api/units/{id}`. While it is on:

- kb_core takes Heat and Auto out of the unit's capabilities after each poll (as long as the unit offers Cool), so this page, HomeKit's `TargetHeaterCoolerState`, Matter's Thermostat and Home Assistant's mode list offer Cool, Dry and Fan only. Integrations that derive more from the modes leave them out first: dsiot reads the setpoint limits and the swing from the cooling slot alone (the heating slot's 10 °C minimum no longer widens the range).
- A command for Heat or Auto is refused (`ESP_ERR_NOT_SUPPORTED`, 409 `unsupported` on the page), whichever app sends it.
- A unit set to Heat or Auto from its remote keeps reporting it (state, page, MQTT `STATE`), and the home apps show it as Cool: HomeKit's target state, Matter's `SystemMode` and Home Assistant's mode (`HAMode`) take only values they offer.
- Turning it on or off rebuilds the HomeKit accessory and the Matter endpoint under their IDs (HomeKit when the capabilities change, as before; Matter when the Thermostat's modes or limits change), and Home Assistant gets the unit's config again.

**Names.** The main service carries the unit's name, as the device or its app gives it. The separate services (the fan speed, and the indoor and outdoor temperature sensors) carry the device's own name for them when it gives one, such as a Panasonic command list's 室外溫度; otherwise `Fan`, `Indoor` and `Outdoor` (owner's decision, 2026-12-15: names follow the device, not the web UI's language). A new name from the device rebuilds the accessory under the same ID.

A unit that is not responding answers reads with an error, so Home shows "No Response".

## Device details

The home app's page about an accessory shows what the device says it is (user's request, 2026-12-23). Before 0.8.1, HomeKit had the bridge's own version as every unit's firmware, both had the brand as the manufacturer even where that is an app's name, and Matter had no model, serial number or firmware.

| Shown as | HomeKit | Matter (Bridged Device Basic Information) | From |
|---|---|---|---|
| Manufacturer | `Manufacturer` | `VendorName` | The maker where the brand names an app or a service: Daikin for Daikin Onecta and Daikin SkyportHome, Panasonic for Panasonic Comfort Cloud, Hitachi for Hitachi airCloud Go, Mitsubishi Electric for its Taiwanese and US/Canada apps, Mitsubishi Heavy Industries for AIRMON (`maker` in `kb_integration_t`), and what the device gives for Exosite. Else the brand |
| Model | `Model` | `ProductName` | The model code (`HP04`), else the protocol |
| Serial number | `SerialNumber` | `SerialNumber` | The device's own, where its protocol gives one: Dyson, Mitsubishi Electric's Wi-Fi interface, US/Canada units, and Panasonic Comfort Cloud (from the device's GUID). Else its MAC address, else its part of the unit ID. airCloud's serial number is masked, so it isn't used |
| Firmware | `FirmwareRevision` | `SoftwareVersionString` | The device's own version, or its network adapter's |

- **HomeKit takes only numbers** for the firmware, as `x[.y[.z]]`, so it gets the first run of up to three numbers in the device's version: `ECG2PF.02.04.003.0005` is `2.4.3`. It also requires a version, so a device that gives none (Panasonic Comfort Cloud, Hitachi airCloud Go, Mitsubishi Electric Taiwan) states the bridge's. Matter and the unit page have the version as the device writes it, and Matter leaves it out when there is none.
- The accessory's name is always the unit's own (`Name`, Matter's `NodeLabel`), as named on the bridge. The product's name (Purifier Hot+Cool) is for the settings page only and reaches no home app (user's decision, 2026-12-23).
- HomeKit refuses a model or a serial number of one character, so such a value counts as unknown.
- The texts are kept in the unit's document (`maker`, `serial`, beside `model` and `fw`), so the accessory has them from the next start on. When one changes, HomeKit's accessory is rebuilt under the same IDs (for its details alone, at most once an hour), as for a change of capabilities, since HAP's library frees a text it replaces while its server may still be sending it. Matter's attributes are updated in place; only the first version of a unit that had none builds the endpoint again.
- The log has each unit's maker, model and firmware when its accessory is made, but not its serial number.

## What a pairing rests on

Nobody should have to pair again because the router restarted, an address changed or something was renamed (user's requirement, 2026-12-24). So nothing a home app recognizes the bridge or a unit by comes from a name, an IP address, a model or a firmware version:

| | HomeKit | Matter |
|---|---|---|
| The bridge | The accessory's device ID and key pair: random, made at the first start with HomeKit, kept in `nvs` | The fabrics' credentials and node IDs, kept in `nvs` |
| Its pairing code | Kept in `fctry`, which a settings reset doesn't reach | The same |
| A unit | Its accessory ID (`aid` in the unit document), given when the unit is added and never given again | Its endpoint ID (`ep`), and `UniqueID`: the unit's ID, or its first 32 characters |
| A unit's parts | Fixed instance IDs ([above](#shown-parts)) | The outdoor sensor's endpoint ID (`ep_out`) and `UniqueID` |

- A unit's ID comes from the device: its MAC address, serial number or the number its cloud gives it. An adapter found at a new address keeps its unit.
- **The one exception is SkyFi**, which reports neither: its unit's ID is made from its address, and nothing tells the bridge that an adapter at another address is the same one. Reserve its address in the router. Should it change, that one unit has to be added again; the pairing stays.
- Renaming a unit or the bridge, updating either's firmware, and changing between HomeKit and Matter and back leave all of these as they are.
- After a new address, the bridge announces itself again under the same IDs, which is how a home app finds it.
- They end when the person ends them: Erase All Settings, Remove All Pairings, removing a unit (added again, it is a new accessory), or erasing the flash before installing. Beyond that only a damaged `nvs`, one that can't be opened, is erased at the start, which the log says.
- A unit ID may be 47 characters long, so an integration whose IDs differ only after the 32nd would give two units the same `UniqueID`. New integrations keep theirs to 32.

## Matter

- Stack: `esp-matter` (Espressif's SDK on top of the Matter reference implementation).
- The bridge is a Matter **Aggregator**, with one bridged node endpoint per unit and, for a unit whose outdoor temperature is turned on, a second one for that sensor ([below](#matter)); there are no endpoints for a fan or swing. Each unit appears on its own in the controller, so rooms can be assigned per unit.
- **On-network commissioning.** By the time pairing starts, the bridge is already on the home Wi-Fi from the setup flow. Commissioning happens over the LAN, so Bluetooth LE is not needed and is left out of the image.
- The manual pairing code has 11 digits (`XXXX-XXX-XXXX`), with a QR payload `MT:…`. They are not provisioned at the factory: the firmware makes the passcode, discriminator and salt at random the first time Matter starts, and writes them to the `fctry` partition, where settings resets and restores don't reach them. Trivial passcodes are never made. The pairing information always reports `factory` false.
- The bridge has no certified device attestation, so controllers show it as uncertified. Its vendor ID is a test one (`0xFFF1`, product `0x8000`), which Google Home adds only for members of a project in the Google Home Developer Console that has an integration with the same two IDs, or for its Field Trial users ([Google's rules](https://developers.home.google.com/matter/integration/pair)). The user paired a bridge with Google Home (told on 2026-12-27); Alexa has no such report yet. The website gives Google's rule under the HomeKit and Matter cards. Apple Home needs a home hub (Apple TV or HomePod) for any Matter device.
- Multi-admin: the same bridge can be added to Apple Home, Google Home and Alexa at once. Apple Home commissions twice for each home (seen 2026-12-18): one fabric for the home (vendor 0x1349) and one for the iPhone's own list of Matter accessories (Apple Keychain, 0x1384; Settings → General → Matter Accessories), which stays when the bridge is removed from Apple Home. The page counts fabrics as "ecosystems", Apple's two as one while both are there (user's question, 2026-12-18: one Apple Home pairing showed as two ecosystems). The fabric table holds 5 (`CONFIG_MAX_FABRICS`), so each Apple home takes two of them.
- **Names.** The bridge announces its name, `KazeBridge32 7F3A`, while it can be commissioned (DNS-SD `DN`, through `chip_project_config.h`), so controllers don't list it as a generic Matter accessory. Basic Information gives `KazeBridge32` as the vendor, `KazeBridge32 7F3A` as the product name and the base MAC as the serial number, as HomeKit does, instead of the SDK's test values. `NodeLabel` stays the controllers' to write. Each bridged endpoint is created with `bridged_node::create` or `resume`, which add its Descriptor cluster; 0.3.0 used `add` alone, so its endpoints had no Descriptor and Apple Home showed the bridge with no devices.
- **Removing pairings from the bridge.** `DELETE /api/pairing/{id}` deletes one fabric and `DELETE /api/pairing` every fabric, as a controller's RemoveFabric would, expiring their sessions; the last one's removal opens pairing. HomeKit's equivalent resets the HAP pairings and restarts; it has no single removal, since its controllers are the people of the home, which the Home app manages ([settings-page.md](settings-page.md#pairing-code)).
- **Removing the bridge in a home app** sends RemoveFabric for that app's fabric only; Apple Home leaves the iPhone's own. A controller still holding a session from before the bridge restarted sends it on a session the bridge no longer knows, which the bridge drops without an answer; the controller sets up a new session and tries again about a minute later (seen 2026-12-18). A home app that can't reach the bridge at all deletes it anyway, and the bridge never hears of it. The settings page's Remove covers these.
- **When pairing is open.** Matter opens commissioning by itself only when it starts with no fabric. The bridge also opens it, for 15 minutes (the longest Matter allows on a commissioned device), whenever its pairing code is shown (`GET /api/pairing`, behind the admin session; the page asks again every few seconds, so pairing stays open while the code is on screen), and as soon as the last fabric is removed. Without this a bridge could not be added again after being removed from a home app: Apple Home removes its own fabric but leaves the iPhone's (vendor 0x1384, seen 2026-12-18), so the bridge kept one fabric and never became commissionable.

Device type: start with **Thermostat** on each bridged endpoint (system mode, setpoints, local temperature), as the reference plugin does. The first implementation does this: heating, cooling and, when the unit has auto, the Auto feature with a dead band of 0. Air purifiers are **Air Purifier** endpoints, and ventilators and fans **Fan** endpoints, all on and off only. Dyson's Hot+Cool heaters are climate units, so they are Thermostats with heating and cooling, cooling being Dyson's fan-only mode. Of a unit's [shown parts](#shown-parts), Matter shows only the outdoor temperature, as a bridged node of its own (below); the others would each need an endpoint too, so the unit page says they appear with HomeKit only. A Thermostat whose modes or limits change (a unit marked [cooling only](#cooling-only), or capabilities first read after the endpoint was made) is destroyed and resumed on the same ID, as for energy (below).

**Outdoor temperature** (user's request, 2026-12-21, like the reference plugin's outdoor companion): a **Temperature Sensor** on a bridged node of its own, with `MeasuredValue` in centidegrees (null while the unit reports none) and `Reachable` following the unit's health. Its cluster keeps the reading itself and takes it only through `TemperatureMeasurement::SetMeasuredValue`: 0.7.0 to 0.8.1 set the attribute instead, which esp-matter 1.6 refuses, so controllers read null there. Its `NodeLabel` is the unit's name and the device's name for the sensor, else `Outdoor` ("Living Room Outdoor"), cut to 32 bytes at a character boundary; its `UniqueID` is `outdoor:<unit id>`, or `outdoor:` and a 64-bit FNV-1a hash of the ID when that exceeds 32 characters. Its endpoint ID is kept in the unit's document (`ep_out`) and resumed when it is turned on again. Once made it stays, across restarts too, while the unit reports no outdoor temperature (some integrations drop the capability when an outdoor unit stops reporting for a while), with a null `MeasuredValue`, since a controller would take a removed endpoint for a device gone from the home; only turning it off or removing the unit takes it away, and the unit page keeps its switch meanwhile. Unlike HomeKit, where a climate unit shows it by default, Matter shows it only once the person turned it on (`parts_opt_in` in `kb_platform_t`), so updating adds nothing to a paired home; the unit page offers the switch under "In Matter". The sensors take endpoints from a budget of their own, never a unit's: the dynamic endpoint table holds the unit limit, the root and the aggregator, plus 8 for these sensors (`CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT`: 34 on the ESP32-S3 and ESP32-C6, 22 on the classic ESP32, whose unit limit is 12). Each extra endpoint costs about 526 bytes of internal RAM in the SDK's static tables whether used or not (4208 bytes for the 8, measured on the ESP32-S3 build). A ninth sensor isn't made, and the log says so; the page names the limit (`platform_parts_max` in `/api/info`). Unit endpoints are made first at each start. Dehumidifiers aren't bridged over Matter: Matter has no dehumidifier device type (none up to the 1.6 data model), and dressing one up as a dry-only Room Air Conditioner would bring a temperature setpoint that does nothing and no target humidity, which the Thermostat cluster can't carry (user's decision, 2026-12-19). Each platform declares the kinds it shows (`kinds` in `kb_platform_t`, `platform_kinds` in `/api/info`), and the page warns about a dehumidifier wherever it would otherwise be expected in the home app: on the Devices step, on `done`, on the unit's page and before switching to Matter. Such units stay on the bridge and in MQTT. Each endpoint's ID is kept in the unit's document, and its `Reachable` attribute follows the unit's health. That plugin moved away from Room Air Conditioner for a Homebridge-specific caching reason. Check whether Apple Home handles Room Air Conditioner and Fan Control well on a native endpoint before deciding.

### Energy

A unit that meters its own energy (`caps.energy`, [architecture.md](architecture.md#energy)) is also an **Electrical Sensor** on its own bridged endpoint, beside its Thermostat (or other) device type:

- **Power Topology** with the TREE feature: the endpoint measures itself and its children, and it has none.
- **Electrical Energy Measurement** with imported and cumulative energy: `CumulativeEnergyImported` is the unit's total in mWh, which only grows, and each change raises a `CumulativeEnergyMeasured` event. The accuracy states a fixed error of 0.1 kWh, Daikin's step.
- **Electrical Power Measurement** with alternating current, when the unit also meters its power: `ActivePower` in mW (0 while the unit is off), every other measurement null.

Endpoints are built from the capabilities kept from the last start. A unit's first start on a version that reads its meter finds the meter only at its first poll: its endpoint is then destroyed and resumed once on the same ID with these clusters, so the controller sees the unit's device types change once, and keeps the endpoint. A meter that goes missing later leaves the clusters in place until the next start. Which controllers show energy, and how, was not tested before 0.7.0 (user's decision, 2026-12-21: support the clusters and ask people to report problems); HomeKit has no energy service.

From the reference plugin's experience: Apple Home ignores the names of child endpoints under a bridged node, and shows a unit with outlet children as a power strip. Anything extra, such as a separate fan tile, an outdoor sensor or swing, would have to be its own bridged node, not a child endpoint. The firmware has only the outdoor sensor, as such a node.

## Pairing state shown in the UI

| Platform | Shown as | Source |
|---|---|---|
| HomeKit | "Apple Home, N controllers" | Number of paired HAP controllers |
| Matter | "Matter, N ecosystems" | Commissioned fabrics, Apple Home's two counted as one |
| Neither | "Off" | The choice in the settings |

## Open questions

- Switching platform keeps the other platform's pairing data, so switching back may need no new pairing. This is a proposed default ([roadmap.md](roadmap.md)): confirm it, or wipe the data on a switch.
- Optional features: HomeKit has the fan service, swing and the outdoor sensor, but no switches for Econo, Comfort or other features; Matter has the outdoor sensor only. Whether any of them should be added, and when, is open. See [roadmap.md](roadmap.md).
