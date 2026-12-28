# SPDX-License-Identifier: GPL-3.0-or-later
#
# Airzone's Local API: Aidoo Pro controllers and zone systems. Sources are
# built only with CONFIG_KB_INT_AIRZONE; main/ registers the integration
# under the same switch. mdns comes from kb_net's manifest.

set(srcs)
if(CONFIG_KB_INT_AIRZONE)
    list(APPEND srcs
        src/kb_int_airzone.c
        src/az_http.c
        src/az_proto.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_netif esp_timer mdns lwip log freertos)
