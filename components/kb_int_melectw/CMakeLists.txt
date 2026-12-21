# SPDX-License-Identifier: GPL-3.0-or-later
#
# Mitsubishi Electric air conditioners in Taiwan, through the cloud of
# Mitsubishi Electric Taiwan's app. Sources are built only with
# CONFIG_KB_INT_MELECTW; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_MELECTW)
    list(APPEND srcs
        src/melectw_proto.c
        src/melectw_session.c
        src/kb_int_melectw.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format mbedtls log freertos esp_hw_support)
