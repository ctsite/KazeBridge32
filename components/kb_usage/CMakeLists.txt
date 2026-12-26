# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_usage.c" "src/kb_usage_report.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES kb_core kb_net kb_settings kb_ota kb_mqtt esp_http_client mbedtls esp_timer esp_hw_support heap log
                  freertos)
