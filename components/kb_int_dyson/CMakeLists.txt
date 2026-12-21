# SPDX-License-Identifier: GPL-3.0-or-later
#
# Dyson fans, purifiers and Hot+Cool heaters, on full bridges only. Sources
# are built only with CONFIG_KB_INT_DYSON; main/ registers the integration
# under the same switch. mdns comes from kb_net's manifest.

set(srcs)
if(CONFIG_KB_INT_DYSON)
    list(APPEND srcs
        src/kb_int_dyson.c
        src/dyson_proto.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp-tls esp_netif esp_timer mbedtls mdns log lwip)
