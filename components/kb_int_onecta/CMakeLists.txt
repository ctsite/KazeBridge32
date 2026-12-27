# SPDX-License-Identifier: GPL-3.0-or-later
#
# Daikin air conditioners and air purifiers on the cloud of the Onecta app.
# Sources are built only with CONFIG_KB_INT_ONECTA; main/ registers the
# integration under the same switch.

set(srcs)
set(embed)
if(CONFIG_KB_INT_ONECTA)
    list(APPEND srcs
        src/onecta_proto.c
        src/onecta_session.c
        src/kb_int_onecta.c)
    # The app's client ID and secret. The website serves the same file, for
    # bridges whose own copy Daikin no longer takes.
    set(embed onecta-app.json)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       EMBED_TXTFILES ${embed}
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format mbedtls log freertos)
