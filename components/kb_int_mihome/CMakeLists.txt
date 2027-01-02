# SPDX-License-Identifier: GPL-3.0-or-later
#
# Xiaomi Home: air conditioners, dehumidifiers, fans, air purifiers and
# ventilation of a Xiaomi account, over the local network where the device
# allows it and through Xiaomi's cloud otherwise. Sources are built only
# with CONFIG_KB_INT_MIHOME; main/ registers the integration under the same
# switch.

set(srcs)
if(CONFIG_KB_INT_MIHOME)
    list(APPEND srcs
        src/xm_proto.c
        src/xm_spec.c
        src/xm_lan.c
        src/xm_cloud.c
        src/kb_int_mihome.c)
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS include
                       PRIV_INCLUDE_DIRS src
                       REQUIRES kb_core
                       PRIV_REQUIRES esp_http_client esp_timer mbedtls lwip log freertos esp_hw_support)

# The words specifications use for modes and speeds (vocab/vocab.json), as a
# C table for xm_spec.c, generated at build time by vocab/vocab.py.
if(CONFIG_KB_INT_MIHOME)
    idf_build_get_property(python PYTHON)
    set(vocab_dir "${CMAKE_CURRENT_BINARY_DIR}/vocab")
    set(vocab_h "${vocab_dir}/xm_vocab.h")
    add_custom_command(
        OUTPUT "${vocab_h}"
        COMMAND ${python} "${COMPONENT_DIR}/vocab/vocab.py" "${COMPONENT_DIR}/vocab/vocab.json" --out "${vocab_h}"
        DEPENDS "${COMPONENT_DIR}/vocab/vocab.json" "${COMPONENT_DIR}/vocab/vocab.py"
        COMMENT "Building the Xiaomi Home vocabulary"
        VERBATIM)
    add_custom_target(kb_int_mihome_vocab DEPENDS "${vocab_h}")
    add_dependencies(${COMPONENT_LIB} kb_int_mihome_vocab)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${vocab_dir}")
endif()
