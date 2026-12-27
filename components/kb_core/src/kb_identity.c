// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_identity.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

void kb_utf8_cut(char *out, size_t n, const char *s)
{
    size_t len = strlen(s);
    if (len >= n) {
        len = n - 1;
        while (len && ((unsigned char)s[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    // It may come already cut by a shorter buffer: HomeKit refuses a text
    // that ends inside a character.
    size_t start = len;
    while (start && ((unsigned char)s[start - 1] & 0xC0) == 0x80) {
        start--;
    }
    if (start) {
        unsigned char lead = (unsigned char)s[start - 1];
        size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (len - (start - 1) < need) {
            len = start - 1;
        }
    }
    memcpy(out, s, len);
    out[len] = '\0';
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool word(char c)
{
    return digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// The number a part of a version is ("007" -> "7"), its length without
// leading zeros in *len; NULL when the part isn't one, or is longer than
// HomeKit's 32 bits surely hold.
static const char *number(const char *p, size_t part, size_t *len)
{
    for (size_t i = 0; i < part; i++) {
        if (!digit(p[i])) {
            return NULL;
        }
    }
    while (part > 1 && *p == '0') {
        p++;
        part--;
    }
    *len = part;
    return part && part <= 9 ? p : NULL;
}

bool kb_fw_numeric(const char *version, char *out, size_t n)
{
    int count = 0;
    size_t used = 0;
    out[0] = '\0';
    for (const char *p = version; p && *p && count < 3;) {
        if (!word(*p)) {
            // Only one separator may stand between the numbers of a run.
            if (count && ((*p != '.' && *p != '_' && *p != '-') || !word(p[1]))) {
                break;
            }
            p++;
            continue;
        }
        size_t part = 0, len = 0;
        while (word(p[part])) {
            part++;
        }
        // "v1.2": the letter says it is a version.
        size_t skip = !count && part > 1 && (*p == 'v' || *p == 'V') ? 1 : 0;
        const char *num = number(p + skip, part - skip, &len);
        p += part;
        if (!num) {
            if (count) {
                break;
            }
            continue;
        }
        if (used + len + 2 > n) {
            break;
        }
        used += (size_t)snprintf(out + used, n - used, "%s%.*s", count ? "." : "", (int)len, num);
        count++;
    }
    return count > 0;
}

static bool known(const char *s)
{
    return s && s[0] && s[1];
}

bool kb_model_text(const char *model, const char *protocol, char *out, size_t n)
{
    kb_utf8_cut(out, n, known(model) ? model : known(protocol) ? protocol : "Unit");
    return known(model);
}

void kb_serial_text(const char *serial, const char *mac, const char *unit_id, char *out, size_t n)
{
    const char *colon = strchr(unit_id, ':');
    kb_utf8_cut(out, n, known(serial) ? serial : known(mac) ? mac : colon && known(colon + 1) ? colon + 1 : unit_id);
}

bool kb_same_device(const char *mac_a, const char *ip_a, const char *mac_b, const char *ip_b)
{
    return (known(mac_a) && known(mac_b) && strcasecmp(mac_a, mac_b) == 0) ||
           (known(ip_a) && known(ip_b) && strcmp(ip_a, ip_b) == 0);
}

bool kb_listed_by(const kb_listing_t *c, const kb_listing_t *other)
{
    // A device only another integration can control. The address a cloud
    // knows may have gone to another device, so the MAC address counts there.
    if (c->unusable && !c->kept && other->works) {
        return kb_same_device(c->mac, other->cloud ? NULL : c->ip, other->mac, other->ip);
    }
    // Through a cloud, the other is no better than the standard on the home
    // network, and the address it knows may have gone to another device.
    return c->yields && !c->kept && !other->yields && other->works && !other->cloud &&
           kb_same_device(c->mac, c->ip, other->mac, other->ip);
}
