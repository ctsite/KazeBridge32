// SPDX-License-Identifier: GPL-3.0-or-later
//
// Checks for the network settings a person types: the bridge's name, a
// static IPv4 address and a time zone rule (http-api.md#network). No
// ESP-IDF headers, so they are host-tested.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NETR_HOST_MAX 32

// A hostname of 1 to 32 letters, digits and '-', not starting or ending with
// '-'. Capitals stay as typed in `out` (NETR_HOST_MAX + 1): names are the
// same with and without them, so compare them with strcasecmp().
bool netr_hostname(const char *in, char out[NETR_HOST_MAX + 1]);

// A dotted IPv4 address, in host byte order.
bool netr_ipv4(const char *s, uint32_t *out);

// Whether a static address makes sense: a contiguous mask, an address that
// is neither the subnet's network nor its broadcast address, a gateway on
// the subnet, and nothing on the setup hotspot's subnet (192.168.4.0/24).
// `dns` may be 0 (the gateway then serves). Host byte order.
bool netr_static_ok(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns);

// A POSIX TZ string as the page writes it: 1 to 63 characters of letters,
// digits and <>+-,.:/
bool netr_tz_rule(const char *s);

// An IANA time zone name as browsers give it ("Europe/Berlin",
// "America/Argentina/Buenos_Aires", "Etc/GMT+5"): 1 to 47 characters of
// letters, digits and /_+-
bool netr_tz_name(const char *s);

#ifdef __cplusplus
}
#endif
