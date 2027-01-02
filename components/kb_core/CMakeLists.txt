# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_core.c" "src/kb_account_link.c" "src/kb_discovery.c" "src/kb_kinds.c" "src/kb_slug.c" "src/kb_platform.c" "src/kb_identity.c"
         "src/kb_crypto.c" "src/kb_crypto_util.c" "src/kb_tls_local.c" "src/kb_webauth.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES kb_settings esp_timer esp_hw_support freertos log mbedtls)
