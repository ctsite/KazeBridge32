# SPDX-License-Identifier: GPL-3.0-or-later
#
# Mitsubishi Heavy Industries WF-RAC modules on the local network. Sources
# are built only with CONFIG_KB_INT_MHI; main/ registers the integration
# under the same switch. mdns comes from kb_net's manifest.

set(srcs)
if(CONFIG_KB_INT_MHI)
    list(APPEND srcs
        src/kb_int_mhi.c
        src/mhi_http.c
        src/mhi_proto.c
        src/mhi_tables.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp-tls esp_netif esp_timer mdns log freertos)
