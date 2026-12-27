# SPDX-License-Identifier: GPL-3.0-or-later
#
# Daikin mini splits in North America, through the cloud of the SkyportHome
# app. Sources are built only with CONFIG_KB_INT_SKYPORTHOME; main/
# registers the integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_SKYPORTHOME)
    list(APPEND srcs
        src/skyporthome_proto.c
        src/skyporthome_session.c
        src/kb_int_skyporthome.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format mbedtls log freertos)
