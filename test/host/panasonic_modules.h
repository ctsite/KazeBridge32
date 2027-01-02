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
    // Connections it takes in a short time before it goes silent, for
    // QUIET_US; it gets over one in RECOVER_US. 0: it copes with any number.
    int copes;
    int delay_ms;    // how long a status request waits for its answer
    uint8_t power;   // register 0x00
    int reads, writes, xmls, silences;
    double load;     // connections it hasn't got over
    int64_t load_us, silent_until_us;
} module_t;

#define QUIET_US (4LL * 60 * 1000 * 1000)
#define RECOVER_US (30LL * 1000 * 1000)

extern module_t modules[2];
extern int ssdp_searches;
