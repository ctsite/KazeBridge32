# SPDX-License-Identifier: GPL-3.0-or-later
#
# Air conditioners that speak ECHONET Lite. Sources are built only with
# CONFIG_KB_INT_ECHONET; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_ECHONET)
    list(APPEND srcs
        src/kb_int_echonet.c
        src/el_net.c
        src/el_proto.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_netif esp_timer lwip log freertos)
