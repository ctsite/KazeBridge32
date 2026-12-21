// SPDX-License-Identifier: GPL-3.0-or-later
//
// The ASCII topic part of a unit for MQTT. Unit names are often Chinese or
// Japanese, so a name with too few ASCII letters, or with no ASCII but the
// brand's name ("Dyson" plus Chinese words), falls back to the integration
// plus the end of the unit's local id. The part is fixed when the unit is
// added and never changes on its own, because automations depend on it.

#include <ctype.h>
#include <string.h>
#include <strings.h>

#include "kb_core.h"

// The name's ASCII letters and digits, lowercased, every run of other
// characters between them one "_", at most about 24 characters. Returns how
// many letters and digits it kept.
static int name_slug(const char *name, char *out, size_t out_len)
{
    size_t n = 0;
    int alnum = 0;
    bool sep = false;
    for (const char *p = name ? name : ""; *p && n + 1 < out_len && n < 24; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x80 && isalnum(c)) {
            if (sep && n > 0) {
                out[n++] = '_';
                if (n + 1 >= out_len) {
                    break;
                }
            }
            out[n++] = (char)tolower(c);
            alnum++;
            sep = false;
        } else {
            sep = true;
        }
    }
    out[n] = '\0';
    return alnum;
}

// Whether the slug says no more than which brand the unit is: two units
// named that way would differ only by "_2" (user's decision, 2026-12-21).
static bool only_brand(const char *slug, const char *integration, const char *brand)
{
    char b[33];
    if (integration && strcasecmp(slug, integration) == 0) {
        return true;
    }
    return brand && name_slug(brand, b, sizeof(b)) > 0 && strcmp(slug, b) == 0;
}

void kb_core_make_mqtt_slug(const char *integration, const char *brand, const char *local_id, const char *name,
                            char *out, size_t out_len)
{
    if (out_len == 0) {
        return;
    }
    if (name_slug(name, out, out_len) >= 3 && !only_brand(out, integration, brand)) {
        return;
    }
    // Fallback: "<integration>_<last 6 of local id>".
    const char *id = local_id ? local_id : "";
    size_t idlen = strlen(id);
    const char *tail = idlen > 6 ? id + idlen - 6 : id;
    size_t n = 0;
    for (const char *p = integration ? integration : "unit"; *p && n + 1 < out_len; p++) {
        out[n++] = (char)tolower((unsigned char)*p);
    }
    if (n + 1 < out_len) {
        out[n++] = '_';
    }
    for (const char *p = tail; *p && n + 1 < out_len; p++) {
        unsigned char c = (unsigned char)*p;
        out[n++] = isalnum(c) ? (char)tolower(c) : '_';
    }
    out[n] = '\0';
}
