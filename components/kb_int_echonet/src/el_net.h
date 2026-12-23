// SPDX-License-Identifier: GPL-3.0-or-later
//
// The bridge's one ECHONET Lite socket. Nodes answer to UDP port 3610 only,
// whatever port asked, so discovery, every unit and the notifications share
// it: one task receives, and hands each answer to whoever asked for it.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "el_proto.h"
#include "esp_err.h"

#define EL_IP_LEN 16
#define EL_FRAME_MAX 512

// Called in the receiving task, with the network's lock held, for every
// notification (INF, INFC): must not block nor ask for anything.
typedef void (*el_heard_cb)(const char *ip, const el_frame_t *f);

void el_net_init(el_heard_cb heard);

// The socket is open while someone uses it: each successful use needs one
// done.
esp_err_t el_net_use(void);
void el_net_done(void);

typedef struct {
    uint8_t buf[EL_FRAME_MAX];
    el_frame_t f;                 // into buf
} el_reply_t;

// Ask one object, and wait for its answer: any of the answers to `esv`,
// refusals included. One request at a time per node: others wait their
// turn. ESP_ERR_TIMEOUT when nothing came.
esp_err_t el_net_ask(const char *ip, uint32_t obj, uint8_t esv, const el_prop_t *props, int n, el_reply_t *reply,
                     uint32_t timeout_ms);

// A node that answered a search. It may have left out its number (id_len
// 0) or its objects (have_objs false): some answer only the first property.
typedef struct {
    char ip[EL_IP_LEN];
    uint8_t id[EL_NODE_ID_LEN];
    uint8_t id_len;
    bool have_objs;
    uint8_t n_objs;            // those for the air
    uint32_t objs[EL_NODE_OBJS];
} el_seen_t;

// Ask every node on the network, or the one at `ip`, who it is and what it
// has; for all of them the whole time is waited out. Returns how many
// answered, at most `cap`.
int el_net_search(const char *ip, uint32_t timeout_ms, el_seen_t *out, int cap);

// The MAC address behind an address on this network that answered lately.
bool el_net_mac(const char *ip, uint8_t mac[6]);
