// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_ota_rules.h"

#include <stdio.h>
#include <string.h>

const char *otar_channel(const char *stored, bool beta_offered)
{
    return stored && strcmp(stored, "beta") == 0 && beta_offered ? "beta" : "stable";
}

bool otar_channel_offered(const char *id, bool beta_offered)
{
    return id && (strcmp(id, "stable") == 0 || (beta_offered && strcmp(id, "beta") == 0));
}

int otar_next_record(int active, uint32_t active_seq, int slot, int slots, uint32_t *seq)
{
    if (active < 0) {
        *seq = (uint32_t)slot + 1;
        return 0;
    }
    if ((active_seq - 1) % (uint32_t)slots == (uint32_t)slot) {
        *seq = active_seq;
        return active;
    }
    uint32_t n = active_seq + 1;
    while ((n - 1) % (uint32_t)slots != (uint32_t)slot) {
        n++;
    }
    *seq = n;
    return active == 0 ? 1 : 0;
}

otar_offer_t otar_offer(bool newer, bool own, bool official)
{
    return newer ? OTAR_UPDATE : own && official ? OTAR_BACK : OTAR_NONE;
}

int64_t otar_look_in(int64_t now_s, int64_t answered_s, bool ready)
{
    if (answered_s >= 0 && now_s - answered_s < OTAR_LOOK_EVERY) {
        return answered_s + OTAR_LOOK_EVERY - now_s;
    }
    return ready ? 0 : OTAR_LOOK_LATER;
}

bool otar_signed_only(int any, bool official)
{
    return any < 0 ? official : !any;
}

void otar_source_name(const char *url, char *out, size_t len)
{
    if (!len) {
        return;
    }
    out[0] = '\0';
    if (!url) {
        return;
    }
    const char *u = strstr(url, "://");
    u = u ? u + 3 : url;
    size_t n = strcspn(u, "?#");

    static const char api[] = "api.github.com/repos/", web[] = "github.com/";
    const char *slug = strncmp(u, api, sizeof(api) - 1) == 0   ? u + sizeof(api) - 1
                       : strncmp(u, web, sizeof(web) - 1) == 0 ? u + sizeof(web) - 1
                                                               : NULL;
    const char *end = slug ? strstr(slug, "/releases") : NULL;
    if (end && end < u + n) {
        snprintf(out, len, "github.com/%.*s", (int)(end - slug), slug);
        return;
    }
    // Drop the file name: the last part of the path, when it has a dot.
    const char *path = memchr(u, '/', n);
    if (path) {
        const char *last = path;
        for (const char *p = path; p < u + n; p++) {
            if (*p == '/') {
                last = p;
            }
        }
        if (memchr(last, '.', (size_t)(u + n - last))) {
            n = (size_t)(last - u);
        }
    }
    while (n && u[n - 1] == '/') {
        n--;
    }
    snprintf(out, len, "%.*s", (int)n, u);
}
