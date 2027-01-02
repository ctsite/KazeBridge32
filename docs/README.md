# KazeBridge32 documentation

## User guide

The user guide is written as features ship: [guide/](guide/README.md).

## Specifications

What the product does, screen by screen and behaviour by behaviour.

- [First-time setup flow](setup-flow.md)
- [Settings pages](settings-page.md)
- [Web UI](web-ui.md): constraints, languages, look and feel
- [HomeKit and Matter](homekit-matter.md)
- [MQTT](mqtt.md)
- [Firmware install and updates](firmware-update.md)
- [Usage statistics](usage-statistics.md): what a bridge reports once its owner agreed, and where it goes

## Developer documentation

- [Architecture](architecture.md): components, data flow, boot sequence, memory
- [Daikin local protocols](daikin-protocols.md)
- [Daikin Onecta protocol](onecta-protocols.md): the app's sign-in and the cloud's API, for adapters without a local interface
- [Daikin SkyportHome protocol](skyporthome-protocols.md): the cloud of the North American app, for ductless units that don't answer on the home network
- [Panasonic protocols](panasonic-protocols.md): the TaiSEIA module and the Smart App cloud
- [Panasonic Comfort Cloud protocol](comfort-cloud-protocols.md): the Panasonic ID sign-in and the cloud's API, outside Taiwan
- [Hitachi protocols](hitachi-protocols.md): the cloud sign-in and its MQTT connection, Taiwan
- [Hitachi airCloud Go protocol](aircloud-protocols.md): the global and the Japanese cloud
- [Exosite protocols](exosite-protocols.md): the sign-in to an app's solution and its WebSocket
- [Mitsubishi Heavy Industries WF-RAC protocol](mhi-wfrac-protocols.md): the Wi-Fi adapter's local HTTP(S) API
- [ECHONET Lite protocol](echonet-protocols.md): the Japanese standard for home appliances, for Panasonic Eolia and other air conditioners
- [Airzone Local API](airzone-protocols.md): Aidoo Pro controllers on any make of air conditioner, and zone systems
- [AIRMON protocols](airmon-protocols.md): the AIRMON cloud's sign-in, REST and MQTT
- [Mitsubishi Electric protocols](mitsubishi-electric-protocols.md): the Taiwan cloud of Mitsubishi Electric Taiwan's app, the Wi-Fi interfaces' local `/smart` interface, and MELCloud Home's cloud
- [Comfort and kumo cloud protocols](mitsubishi-comfort-protocols.md): the clouds of the United States and Canada, and the adapter's local interface
- [Dyson protocol](dyson-protocols.md): the account sign-in with an emailed code, and the units' own MQTT broker
- [Xiaomi Home protocols](mihome-protocols.md): the sign-in on Xiaomi's own page, its cloud, the public device specifications, and the devices' local protocol
- [HTTP API (draft)](http-api.md)
- [Roadmap](roadmap.md): decisions, milestones, open questions
