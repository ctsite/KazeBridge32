# SPDX-License-Identifier: GPL-3.0-or-later
#
# Mitsubishi Electric air conditioners in the United States and Canada with
# a kumo adapter, through a Comfort or KUMO Cloud account and on the local
# network. Sources are built only with CONFIG_KB_INT_KUMO; main/ registers
# the integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_KUMO)
    list(APPEND srcs
        src/kumo_proto.c
        src/kumo_tree.c
        src/kumo_model.c
        src/kumo_cloud.c
        src/kumo_local.c
        src/kb_int_kumo.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format esp_netif lwip mbedtls log freertos esp_hw_support)
