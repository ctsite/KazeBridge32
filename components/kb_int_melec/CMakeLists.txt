# SPDX-License-Identifier: GPL-3.0-or-later
#
# Mitsubishi Electric air conditioners through their Wi-Fi interfaces
# (MAC-5x7 and MAC-5x8) on the local network. Sources are built only with
# CONFIG_KB_INT_MELEC; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_MELEC)
    list(APPEND srcs
        src/melec_proto.c
        src/melec_crypt.c
        src/kb_int_melec.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls log freertos esp_hw_support)
