# SPDX-License-Identifier: GPL-3.0-or-later
#
# KazeBridge32 firmware. Build with tools/build.sh, which picks the chip,
# the sdkconfig defaults and whether Matter is linked in.

cmake_minimum_required(VERSION 3.16)

# Build options from config/user_config.h and the optional, git-ignored
# config/user_config_override.h (docs/guide/custom-builds.md). tools/kb_config.py
# turns them into an sdkconfig fragment (listed last among the defaults,
# and written into an existing sdkconfig so a changed header always
# applies), a CMake file and the C header kb_config_gen.h.
find_program(KB_PYTHON NAMES python3 python REQUIRED)
set(KB_CONFIG_DIR "${CMAKE_BINARY_DIR}/kb_config")
if(DEFINED SDKCONFIG)
    set(kb_sdkconfig "${SDKCONFIG}")
else()
    set(kb_sdkconfig "${CMAKE_SOURCE_DIR}/sdkconfig")
endif()
set(kb_target_arg)
if(DEFINED IDF_TARGET)
    set(kb_target_arg --target "${IDF_TARGET}")
elseif(DEFINED ENV{IDF_TARGET})
    set(kb_target_arg --target "$ENV{IDF_TARGET}")
endif()
execute_process(
    COMMAND "${KB_PYTHON}" "${CMAKE_SOURCE_DIR}/tools/kb_config.py" generate
            --out "${KB_CONFIG_DIR}" --sdkconfig "${kb_sdkconfig}" ${kb_target_arg}
    RESULT_VARIABLE kb_config_rc)
if(kb_config_rc)
    message(FATAL_ERROR "The build options in config/ are not valid; see the message above.")
endif()
include("${KB_CONFIG_DIR}/kb_config.cmake")
# Configure again when either header changes, the override appears, or a
# signing key comes or goes: with one the images are signed, without one not.
set(kb_keys_dir "${CMAKE_SOURCE_DIR}/keys")
if(NOT EXISTS "${kb_keys_dir}")
    set(kb_keys_dir "${CMAKE_SOURCE_DIR}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/config" "${kb_keys_dir}" ${KB_CFG_FILES})
if(NOT SDKCONFIG_DEFAULTS)
    if(DEFINED ENV{SDKCONFIG_DEFAULTS})
        set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS}")
    else()
        set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/config/sdkconfig.defaults")
    endif()
endif()
set(SDKCONFIG_DEFAULTS "${SDKCONFIG_DEFAULTS};${KB_CONFIG_DIR}/kb_config.sdkconfig")

# Matter is linked in unless the variant leaves it out (4 MB flash) or the
# build options switch it off. Both phases of the ESP-IDF build read it
# from the environment.
if(NOT DEFINED KB_WITH_MATTER)
    if(DEFINED ENV{KB_WITH_MATTER})
        set(KB_WITH_MATTER $ENV{KB_WITH_MATTER})
    else()
        set(KB_WITH_MATTER 1)
    endif()
endif()
if(NOT KB_CFG_MATTER)
    set(KB_WITH_MATTER 0)
endif()
set(ENV{KB_WITH_MATTER} ${KB_WITH_MATTER})

if(NOT DEFINED ENV{HOMEKIT_PATH})
    message(FATAL_ERROR "HOMEKIT_PATH is not set: source tools/env.sh first")
endif()

set(EXTRA_COMPONENT_DIRS
    "$ENV{HOMEKIT_PATH}/components/homekit")

if(KB_WITH_MATTER)
    if(NOT DEFINED ENV{ESP_MATTER_PATH})
        message(FATAL_ERROR "ESP_MATTER_PATH is not set: source tools/env.sh first")
    endif()
    set(ESP_MATTER_PATH $ENV{ESP_MATTER_PATH})
    set(MATTER_SDK_PATH ${ESP_MATTER_PATH}/connectedhomeip/connectedhomeip)
    list(APPEND EXTRA_COMPONENT_DIRS
        "${MATTER_SDK_PATH}/config/esp32/components"
        "${ESP_MATTER_PATH}/components")
else()
    # The esp-matter components are not in the build at all.
    set(EXCLUDE_COMPONENTS kb_matter)
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Every component can include kb_config_gen.h.
idf_build_set_property(INCLUDE_DIRECTORIES "${KB_CONFIG_DIR}" APPEND)

if(KB_WITH_MATTER)
    idf_build_set_property(CXX_COMPILE_OPTIONS "-std=gnu++17;-Os;-DCHIP_HAVE_CONFIG_H;-Wno-overloaded-virtual" APPEND)
    idf_build_set_property(COMPILE_OPTIONS "-Wno-format-nonliteral;-Wno-format-security" APPEND)
    idf_build_set_property(COMPILE_DEFINITIONS "KB_HAVE_MATTER=1" APPEND)
endif()

# Only the components main/ pulls in are built.
idf_build_set_property(MINIMAL_BUILD ON)

project(kazebridge32)

if(KB_WITH_MATTER)
    # ESP-IDF 6 turns every warning into an error, where 5.x did so only for
    # -Wall's; esp-matter's own sources still warn of a string constant
    # given to a char pointer, so only that stays a warning, and only there.
    idf_component_get_property(matter_lib esp_matter COMPONENT_LIB)
    target_compile_options(${matter_lib} PRIVATE -Wno-error=write-strings)
    # esp-matter compiles these three light servers whatever its cluster
    # options say (config/sdkconfig.defaults.matter), and the linker keeps
    # them: about 15 KB of internal RAM for clusters no endpoint here has.
    get_target_property(matter_srcs ${matter_lib} SOURCES)
    set(matter_kept ${matter_srcs})
    list(FILTER matter_kept EXCLUDE REGEX "/clusters/(on-off-server|level-control|color-control-server)/codegen/")
    if(matter_kept STREQUAL matter_srcs)
        message(FATAL_ERROR "esp_matter no longer lists the light clusters' servers; review this step.")
    endif()
    set_property(TARGET ${matter_lib} PROPERTY SOURCES ${matter_kept})
endif()

# mbedTLS 4 has no RSA key exchange, which some adapters need, and its receive
# buffer has to take messages split over several records; ESP-IDF's certificate
# bundle leaks with every connection it checks: build their sources from a
# changed copy (tools/patch_mbedtls.py says how and why).
# The certificate and crypto libraries stay the SDK's own.
set(kb_mbedtls_copy "${CMAKE_BINARY_DIR}/kb_mbedtls")
execute_process(
    COMMAND "${KB_PYTHON}" "${CMAKE_SOURCE_DIR}/tools/patch_mbedtls.py"
            --src "$ENV{IDF_PATH}/components/mbedtls/mbedtls/library" --out "${kb_mbedtls_copy}"
    RESULT_VARIABLE kb_patch_rc)
if(kb_patch_rc)
    message(FATAL_ERROR "mbedTLS could not be patched; see the message above.")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/tools/patch_mbedtls.py")
# The library's own sources are named without a directory; ESP-IDF's port
# files have theirs and stay.
get_target_property(kb_tls_srcs mbedtls SOURCES)
set(kb_tls_new)
set(kb_tls_moved 0)
foreach(src IN LISTS kb_tls_srcs)
    if(EXISTS "${kb_mbedtls_copy}/${src}")
        list(APPEND kb_tls_new "${kb_mbedtls_copy}/${src}")
        math(EXPR kb_tls_moved "${kb_tls_moved} + 1")
    else()
        list(APPEND kb_tls_new "${src}")
    endif()
endforeach()
if(NOT "${kb_mbedtls_copy}/ssl_tls12_client.c" IN_LIST kb_tls_new)
    message(FATAL_ERROR "The mbedtls target no longer lists ssl_tls12_client.c; see tools/patch_mbedtls.py.")
endif()
set_property(TARGET mbedtls PROPERTY SOURCES ${kb_tls_new})
# ssl_msg.c looks at the size ESP-IDF's dynamic buffer keeps with each buffer.
target_include_directories(mbedtls PRIVATE "$ENV{IDF_PATH}/components/mbedtls/port/dynamic")
message(STATUS "mbedtls: ${kb_tls_moved} sources from the changed copy")
idf_component_get_property(kb_port_lib mbedtls COMPONENT_LIB)
get_target_property(kb_port_srcs ${kb_port_lib} SOURCES)
set(kb_port_new ${kb_port_srcs})
list(FILTER kb_port_new EXCLUDE REGEX "(^|/)esp_crt_bundle\\.c$")
list(LENGTH kb_port_srcs kb_port_before)
list(LENGTH kb_port_new kb_port_after)
math(EXPR kb_port_gone "${kb_port_before} - ${kb_port_after}")
if(NOT kb_port_gone EQUAL 1)
    message(FATAL_ERROR "The mbedtls component no longer lists esp_crt_bundle.c; see tools/patch_mbedtls.py.")
endif()
set_property(TARGET ${kb_port_lib} PROPERTY SOURCES ${kb_port_new} "${kb_mbedtls_copy}/port/esp_crt_bundle.c")
