# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(
    SRCS "src/kb_ota.c" "src/kb_ota_rules.c" "src/kb_ota_slot.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common
    PRIV_REQUIRES kb_core kb_net kb_settings app_update esp_https_ota esp_http_client bootloader_support
                  esp_app_format esp_partition esp_rom mbedtls esp_timer log freertos)

# The project's public key, in every build whoever signs it (kb_ota_slot.c):
# for the ESP32-S3 and ESP32-C6 its hash, as the signature carries the key.
# Under a name of its own, since ESP-IDF adds the ECDSA file itself to an
# unsigned build, and two rules can't make the same source from it.
if(CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME)
    set(project_key signing_key_rsa3072_digest.bin)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_secure_boot_init_checks")
else()
    set(project_key signing_key_ecdsa_public.bin)
endif()
configure_file("${PROJECT_DIR}/config/certs/${project_key}" "${CMAKE_CURRENT_BINARY_DIR}/kb_project_key.bin" COPYONLY)
target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_BINARY_DIR}/kb_project_key.bin" BINARY)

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
