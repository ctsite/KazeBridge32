# SPDX-License-Identifier: GPL-3.0-or-later
set(reqs kb_core kb_settings kb_log kb_net kb_web kb_ota kb_mqtt kb_usage kb_button kb_homekit
         kb_int_daikin kb_int_onecta kb_int_skyporthome kb_int_panasonic kb_int_hitachi kb_int_exosite kb_int_mhi kb_int_echonet kb_int_airzone kb_int_airmon kb_int_dyson kb_int_mihome kb_int_melectw kb_int_melec
         kb_int_comfortcloud kb_int_aircloud kb_int_kumo
         log esp_timer)
if("$ENV{KB_WITH_MATTER}" STREQUAL "1")
    list(APPEND reqs kb_matter)
endif()
idf_component_register(SRCS "kazebridge32.c" PRIV_REQUIRES ${reqs})
