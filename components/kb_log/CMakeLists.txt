# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_log.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES log esp_timer freertos heap)
