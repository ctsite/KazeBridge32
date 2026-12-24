# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_homekit.c"
    INCLUDE_DIRS "include"
    REQUIRES kb_core
    PRIV_REQUIRES esp_hap_core esp_hap_apple_profiles esp_hap_platform esp_http_server kb_net kb_ota kb_settings
                  esp_timer esp_hw_support log freertos)
