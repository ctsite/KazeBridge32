// SPDX-License-Identifier: GPL-3.0-or-later
//
// Made-up Wi-Fi modules on a made-up network, under the real pn_lan.c.
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MOD_FINE,
    MOD_MUTE,     // takes the connection and never answers the status request
    MOD_REFUSING, // answers every request with FFFFFFFFFFFF
    MOD_WEB_PAGE, // answers as some other device's web server
} mod_way_t;

typedef struct {
    const char *ip;  // NULL: not on the network
    const char *mac; // what /device.xml gives; NULL: it has none
    mod_way_t way;
    int lose;        // this many status requests get no answer
    uint8_t power;   // register 0x00
    int reads, writes, xmls;
} module_t;

extern module_t modules[2];
extern int ssdp_searches;
