# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_core.c" "src/kb_discovery.c" "src/kb_kinds.c" "src/kb_slug.c" "src/kb_platform.c"
    INCLUDE_DIRS "include"
    REQUIRES json esp_common
    PRIV_REQUIRES kb_settings esp_timer esp_hw_support freertos log)
