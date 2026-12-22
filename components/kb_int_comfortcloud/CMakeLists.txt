# SPDX-License-Identifier: GPL-3.0-or-later
#
# Panasonic air conditioners outside Taiwan, through the Comfort Cloud
# app's service. Sources are built only with CONFIG_KB_INT_COMFORTCLOUD;
# main/ registers the integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_COMFORTCLOUD)
    list(APPEND srcs
        src/cc_proto.c
        src/cc_sched.c
        src/cc_auth.c
        src/cc_session.c
        src/kb_int_comfortcloud.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer esp_app_format mbedtls log freertos esp_hw_support)
