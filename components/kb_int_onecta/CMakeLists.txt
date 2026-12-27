# SPDX-License-Identifier: GPL-3.0-or-later
#
# Daikin air conditioners and air purifiers on the cloud of the Onecta app.
# Sources are built only with CONFIG_KB_INT_ONECTA; main/ registers the
# integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_ONECTA)
    list(APPEND srcs
        src/onecta_proto.c
        src/onecta_session.c
        src/kb_int_onecta.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format mbedtls log freertos)
