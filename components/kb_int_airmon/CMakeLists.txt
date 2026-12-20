# SPDX-License-Identifier: GPL-3.0-or-later
#
# Mitsubishi Heavy Industries air conditioners on the AIRMON cloud (Taiwan).
# Sources are built only with CONFIG_KB_INT_AIRMON; main/ registers the
# integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_AIRMON)
    list(APPEND srcs
        src/airmon_proto.c
        src/airmon_session.c
        src/kb_int_airmon.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls mqtt log freertos esp_event)
