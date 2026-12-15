# SPDX-License-Identifier: GPL-3.0-or-later
#
# Panasonic (Taiwan): the Smart App cloud for the device list and as a
# fallback, and the CZ-T006/T007 Wi-Fi module on the local network
# (TaiSEIA). Sources are built only with CONFIG_KB_INT_PANASONIC; main/
# registers the integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_PANASONIC)
    list(APPEND srcs
        src/kb_int_panasonic.c
        src/pn_cloud.c
        src/pn_cloud_parse.c
        src/pn_jscan.c
        src/pn_kind.c
        src/pn_lan.c
        src/pn_lan_parse.c
        src/pn_profile.c
        src/pn_taiseia.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp-tls mbedtls lwip esp_netif esp_timer log freertos)
