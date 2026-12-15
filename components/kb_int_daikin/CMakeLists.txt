# SPDX-License-Identifier: GPL-3.0-or-later
#
# Daikin on the local network: UDP discovery, dsiot, BRP069, AirBase,
# BRP072C and SkyFi. Sources are built only with CONFIG_KB_INT_DAIKIN;
# main/ registers the integration under the same switch.

set(srcs)
if(CONFIG_KB_INT_DAIKIN)
    list(APPEND srcs
        src/kb_int_daikin.c
        src/daikin_brp069.c
        src/daikin_brp069_codec.c
        src/daikin_disc.c
        src/daikin_dsiot.c
        src/daikin_dsiot_codec.c
        src/daikin_http.c
        src/daikin_json.c
        src/daikin_kv.c
        src/daikin_skyfi.c
        src/daikin_skyfi_codec.c
        src/daikin_udp.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core json
                       PRIV_REQUIRES esp_http_client esp-tls mbedtls lwip esp_netif esp_timer log freertos)
