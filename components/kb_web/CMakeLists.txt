# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_web.c" "src/kb_web_api.c" "src/kb_web_auth.c" "src/kb_web_json.c" "src/kb_web_ws.c"
         "src/kb_web_qr.c" "src/kb_web_stay.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES kb_core kb_settings kb_log kb_net kb_mqtt kb_ota kb_usage esp_app_format esp_http_server esp_timer esp_system
                  esp_hw_support heap mbedtls lwip log freertos spi_flash espressif__qrcode)

# The one-file web UI, built from web/src/ and the language data in i18n/
# by tools/build_web.py at build time, with the languages the build
# options pick (KB_UI_LANGUAGES in config/user_config.h; empty: all).
idf_build_get_property(python PYTHON)
set(page_dir "${CMAKE_CURRENT_BINARY_DIR}/page")
set(page "${page_dir}/index.html.gz")
file(GLOB_RECURSE page_sources CONFIGURE_DEPENDS
    "${PROJECT_DIR}/web/src/*" "${PROJECT_DIR}/i18n/ui/*")
add_custom_command(
    OUTPUT "${page}"
    COMMAND ${python} "${PROJECT_DIR}/tools/build_web.py" --out "${page_dir}"
            --langs "${KB_CFG_UI_LANGUAGES}" --default-lang "${KB_CFG_UI_DEFAULT_LANGUAGE}"
    DEPENDS ${page_sources} "${PROJECT_DIR}/i18n/languages.json" "${PROJECT_DIR}/tools/build_web.py"
            "${PROJECT_DIR}/tools/i18n.py" "${PROJECT_DIR}/site/assets/icon.svg"
    COMMENT "Building the web UI"
    VERBATIM)
add_custom_target(kb_web_page DEPENDS "${page}")
add_dependencies(${COMPONENT_LIB} kb_web_page)
target_add_binary_data(${COMPONENT_LIB} "${page}" BINARY DEPENDS kb_web_page)
