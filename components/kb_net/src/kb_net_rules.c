// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_net_rules.h"

#include <ctype.h>
#include <string.h>

#define HOTSPOT_NET 0xC0A80400u // 192.168.4.0/24
#define HOTSPOT_MASK 0xFFFFFF00u

bool netr_hostname(const char *in, char out[NETR_HOST_MAX + 1])
{
    size_t n = in ? strlen(in) : 0;
    if (n < 1 || n > NETR_HOST_MAX || in[0] == '-' || in[n - 1] == '-') {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        char c = (char)tolower((unsigned char)in[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
        out[i] = c;
    }
    out[n] = '\0';
    return true;
}

bool netr_ipv4(const char *s, uint32_t *out)
{
    if (!s) {
        return false;
    }
    uint32_t v = 0;
    for (int part = 0; part < 4; part++) {
        if (!isdigit((unsigned char)*s)) {
            return false;
        }
        unsigned n = 0;
        int digits = 0;
        while (isdigit((unsigned char)*s)) {
            n = n * 10 + (unsigned)(*s++ - '0');
            if (++digits > 3 || n > 255) {
                return false;
            }
        }
        v = (v << 8) | n;
        if (part < 3 && *s++ != '.') {
            return false;
        }
    }
    if (*s) {
        return false;
    }
    *out = v;
    return true;
}

static bool on_hotspot(uint32_t a)
{
    return (a & HOTSPOT_MASK) == HOTSPOT_NET;
}

bool netr_static_ok(uint32_t ip, uint32_t mask, uint32_t gw, uint32_t dns)
{
    // A contiguous mask from /8 to /30.
    uint32_t inv = ~mask;
    if ((inv & (inv + 1)) != 0 || mask < 0xFF000000u || mask > 0xFFFFFFFCu) {
        return false;
    }
    uint32_t net = ip & mask, bcast = net | inv;
    if (ip == net || ip == bcast || ip == 0) {
        return false;
    }
    if ((gw & mask) != net || gw == net || gw == bcast || gw == ip) {
        return false;
    }
    if (on_hotspot(ip) || on_hotspot(gw) || (dns && on_hotspot(dns))) {
        return false;
    }
    return true;
}

bool netr_tz_rule(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 63) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && !strchr("<>+-,.:/", c)) {
            return false;
        }
    }
    return true;
}

bool netr_tz_name(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n < 1 || n > 47) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && !strchr("/_+-", c)) {
            return false;
        }
    }
    return true;
}
