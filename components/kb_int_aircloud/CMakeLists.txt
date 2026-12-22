# SPDX-License-Identifier: GPL-3.0-or-later
#
# Hitachi room air conditioners on the clouds of the airCloud Go app and
# its Japanese counterpart. Sources are built only with
# CONFIG_KB_INT_AIRCLOUD; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_AIRCLOUD)
    list(APPEND srcs
        src/aircloud_proto.c
        src/aircloud_session.c
        src/kb_int_aircloud.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls log freertos)
