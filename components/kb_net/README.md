# kb_net

Wi-Fi in AP+STA mode: setup hotspot `KazeBridge32-XXXX` with captive DNS, network scan, joining with the failure classified as wrong password, network not found, or no IP. Also the hotspot's lifecycle (off 5 minutes after setup finishes, or 30 minutes after joining when setup is left unfinished; back after 5 minutes without the saved network), the mDNS hostname `kazebridge32-xxxx.local` (`xxxx` is the bridge ID from the base MAC), SNTP, a clock set from the browser before SNTP syncs, and the time zone. It also answers Improv Wi-Fi on the USB serial port, so the web installer can hand over the network.

Depends on: `kb_settings`.

Spec: [architecture.md](../../docs/architecture.md#wi-fi-and-setup-kb_net), [setup-flow.md](../../docs/setup-flow.md), [Wi-Fi from the installer](../../docs/setup-flow.md#wi-fi-from-the-installer)
