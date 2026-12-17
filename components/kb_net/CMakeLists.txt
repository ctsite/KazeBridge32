# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_net.c" "src/kb_net_scan.c" "src/kb_net_dns.c" "src/kb_net_mdns.c" "src/kb_net_improv.c"
         "src/kb_net_cfg.c" "src/kb_net_rules.c"
    INCLUDE_DIRS "include"
    REQUIRES json esp_common
    PRIV_REQUIRES kb_settings esp_wifi esp_netif esp_event esp_timer lwip log freertos esp_driver_uart
                  esp_driver_usb_serial_jtag vfs mdns)
