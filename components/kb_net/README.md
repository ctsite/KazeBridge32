# kb_net

Wi-Fi in AP+STA mode: setup hotspot `KazeBridge32-XXXX` with captive DNS, network scan, joining with the failure classified as wrong password, network not found, or no IP. Also the hotspot's 5-minute shutdown after setup, the mDNS hostname `kazebridge32-xxxx.local` (`xxxx` is the bridge ID from the base MAC), and SNTP.

Depends on: `kb_settings`, `kb_log`.

Spec: [architecture.md](../../docs/architecture.md#wi-fi-and-setup-kb_net), [setup-flow.md](../../docs/setup-flow.md)
