# SPDX-License-Identifier: GPL-3.0-or-later
#
# Hitachi (Taiwan) through the AirCloud Home cloud. Sources are built only
# with CONFIG_KB_INT_HITACHI; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_HITACHI)
    list(APPEND srcs
        src/hitachi_crypto.c
        src/hitachi_https.c
        src/hitachi_proto.c
        src/hitachi_session.c
        src/hitachi_sigv4.c
        src/kb_int_hitachi.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls mqtt tcp_transport log freertos esp_event)
