# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_mqtt.c" "src/kb_mqtt_rules.c"
    INCLUDE_DIRS "include"
    REQUIRES json esp_common
    PRIV_REQUIRES kb_core kb_net kb_settings mqtt mbedtls esp_timer log freertos)
