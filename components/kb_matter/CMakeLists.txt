# SPDX-License-Identifier: GPL-3.0-or-later
# Only in images with Matter linked in; the root CMakeLists.txt leaves this
# component out of the others.
idf_component_register(
    SRCS "src/kb_matter.cpp"
    INCLUDE_DIRS "include"
    REQUIRES kb_core
    PRIV_REQUIRES esp_matter kb_net kb_settings log freertos esp_hw_support heap)

# esp-matter's allocator, by its C++ symbol names, goes to kb_matter.cpp,
# which prefers PSRAM (see there).
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=_Z21esp_matter_mem_callocjj"
    "-Wl,--wrap=_Z22esp_matter_mem_reallocPvj")
