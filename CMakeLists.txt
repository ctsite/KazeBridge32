# SPDX-License-Identifier: GPL-3.0-or-later
#
# KazeBridge32 firmware. Build with tools/build.sh, which picks the chip,
# the sdkconfig defaults and whether Matter is linked in.

cmake_minimum_required(VERSION 3.16)

# Matter is linked in unless the variant leaves it out (4 MB flash). Both
# phases of the ESP-IDF build read it from the environment.
if(NOT DEFINED KB_WITH_MATTER)
    if(DEFINED ENV{KB_WITH_MATTER})
        set(KB_WITH_MATTER $ENV{KB_WITH_MATTER})
    else()
        set(KB_WITH_MATTER 1)
    endif()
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

if(KB_WITH_MATTER)
    idf_build_set_property(CXX_COMPILE_OPTIONS "-std=gnu++17;-Os;-DCHIP_HAVE_CONFIG_H;-Wno-overloaded-virtual" APPEND)
    idf_build_set_property(COMPILE_OPTIONS "-Wno-format-nonliteral;-Wno-format-security" APPEND)
    idf_build_set_property(COMPILE_DEFINITIONS "KB_HAVE_MATTER=1" APPEND)
endif()

# Only the components main/ pulls in are built.
idf_build_set_property(MINIMAL_BUILD ON)

project(kazebridge32)
