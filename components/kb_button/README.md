# kb_button

Button handling. A 10-second hold clears the admin password, returns the IP settings to DHCP, and keeps the Wi-Fi network, units and pairing.

Depends on: `kb_settings`. `main/` hands it the function that ends the web UI's sessions. The pin is `CONFIG_KB_BUTTON_GPIO` (the build option `KB_BUTTON_GPIO`), by default the board's boot button.

Spec: [settings-page.md](../../docs/settings-page.md#admin-password)
