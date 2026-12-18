# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_ota.c" "src/kb_ota_rules.c"
    INCLUDE_DIRS "include"
    REQUIRES json esp_common
    PRIV_REQUIRES kb_core kb_net kb_settings app_update esp_https_ota esp_http_client bootloader_support
                  esp_app_format mbedtls esp_timer log freertos)

# Versions of the SDKs, for Bridge information.
file(STRINGS "${PROJECT_DIR}/tools/sdk_versions.sh" sdk_lines REGEX "^KB_(MATTER_BRANCH|HOMEKIT_COMMIT)=")
foreach(line ${sdk_lines})
    if(line MATCHES "^KB_MATTER_BRANCH=\"?([^\"]*)\"?")
        set(matter_ref "${CMAKE_MATCH_1}")
    elseif(line MATCHES "^KB_HOMEKIT_COMMIT=\"?([0-9a-f]+)\"?")
        string(SUBSTRING "${CMAKE_MATCH_1}" 0 7 homekit_ref)
    endif()
endforeach()
if(NOT "$ENV{KB_WITH_MATTER}" STREQUAL "0")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE KB_MATTER_REF="${matter_ref}")
endif()
target_compile_definitions(${COMPONENT_LIB} PRIVATE KB_HOMEKIT_REF="${homekit_ref}")
