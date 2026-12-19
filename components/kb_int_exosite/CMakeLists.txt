# SPDX-License-Identifier: GPL-3.0-or-later
#
# Appliances on the Exosite home appliance cloud (HOTAI Smart Home first).
# Sources are built only with CONFIG_KB_INT_EXOSITE; main/ registers the
# integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_EXOSITE)
    list(APPEND srcs
        src/exosite_proto.c
        src/exosite_session.c
        src/kb_int_exosite.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp_timer tcp_transport esp-tls log freertos)
