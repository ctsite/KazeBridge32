# SPDX-License-Identifier: GPL-3.0-or-later
# Only in images with Matter linked in; the root CMakeLists.txt leaves this
# component out of the others.
idf_component_register(
    SRCS "src/kb_matter.cpp"
    INCLUDE_DIRS "include"
    REQUIRES kb_core
    PRIV_REQUIRES esp_matter kb_net kb_settings log freertos esp_hw_support)
