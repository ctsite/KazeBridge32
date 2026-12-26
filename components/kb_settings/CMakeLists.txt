# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_settings.c" "src/kb_settings_doc.c" "src/kb_crash.c" "src/kb_restarts.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES esp_app_format nvs_flash log freertos esp_timer esp_system soc)
# kb_crash.c notes what a crash was before ESP-IDF prints it and restarts.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler" "-u __wrap_esp_panic_handler")
