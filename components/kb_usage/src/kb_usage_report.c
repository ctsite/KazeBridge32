// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_usage_report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

const char *usage_kind_name(usage_kind_t kind)
{
    switch (kind) {
    case USAGE_FIRST:
        return "first";
    case USAGE_UPDATE:
        return "update";
    default:
        return "daily";
    }
}

// ---- The report -------------------------------------------------------------

void usage_add_unit(usage_report_t *r, const char *brand, const char *kind, bool cloud)
{
    usage_group_t *g = NULL;
    for (int i = 0; i < r->n_groups && !g; i++) {
        if (strcmp(r->groups[i].brand, brand) == 0 && strcmp(r->groups[i].kind, kind) == 0) {
            g = &r->groups[i];
        }
    }
    if (!g) {
        if (r->n_groups == USAGE_GROUPS_MAX) {
            return;
        }
        g = &r->groups[r->n_groups++];
        memset(g, 0, sizeof(*g));
        snprintf(g->brand, sizeof(g->brand), "%s", brand);
        g->kind = kind;
    }
    g->units++;
    g->cloud_units += cloud;
}

// The length of a number of up to three digits, 0 when there is none.
static size_t number(const char *p)
{
    const size_t n = strspn(p, "0123456789");
    return n <= 3 ? n : 0;
}

void usage_version(const char *version, char out[USAGE_VERSION_LEN])
{
    static const char beta[] = "-beta.";
    const char *p = version;
    for (int i = 0; i < 3; i++) {
        const size_t n = number(p);
        if (!n || (i < 2 && p[n] != '.')) {
            strcpy(out, "0.0.0");
            return;
        }
        p += n + (i < 2);
    }
    if (strncmp(p, beta, sizeof(beta) - 1) == 0 && number(p + sizeof(beta) - 1)) {
        p += sizeof(beta) - 1;
        p += number(p);
    }
    snprintf(out, USAGE_VERSION_LEN, "%.*s", (int)(p - version), version);
}

static int by_brand_then_kind(const void *a, const void *b)
{
    const usage_group_t *x = a, *y = b;
    const int c = strcmp(x->brand, y->brand);
    return c ? c : strcmp(x->kind, y->kind);
}

cJSON *usage_report_json(usage_report_t *r, usage_kind_t kind)
{
    qsort(r->groups, (size_t)r->n_groups, sizeof(r->groups[0]), by_brand_then_kind);
    int units = 0;
    for (int i = 0; i < r->n_groups; i++) {
        units += r->groups[i].units;
    }

    cJSON *o = cJSON_CreateObject();
    bool ok = o && cJSON_AddNumberToObject(o, "schema", USAGE_SCHEMA) &&
              cJSON_AddStringToObject(o, "report", usage_kind_name(kind));
    if (kind == USAGE_UPDATE) {
        ok = ok && cJSON_AddStringToObject(o, "updated_from", r->updated_from);
    }
    ok = ok && (r->id[0] ? cJSON_AddStringToObject(o, "id", r->id) : cJSON_AddNullToObject(o, "id")) &&
         cJSON_AddStringToObject(o, "firmware", r->firmware) && cJSON_AddBoolToObject(o, "official", r->official) &&
         cJSON_AddStringToObject(o, "build", r->build) &&
         cJSON_AddStringToObject(o, "channel", r->channel) && cJSON_AddStringToObject(o, "edition", r->edition) &&
         cJSON_AddBoolToObject(o, "psram", r->psram) &&
         cJSON_AddStringToObject(o, "platform", r->platform ? r->platform : "none") &&
         cJSON_AddBoolToObject(o, "paired", r->paired) && cJSON_AddBoolToObject(o, "mqtt", r->mqtt) &&
         cJSON_AddNumberToObject(o, "units", units);
    cJSON *list = ok ? cJSON_AddArrayToObject(o, "groups") : NULL;
    ok = list != NULL;
    for (int i = 0; ok && i < r->n_groups; i++) {
        const usage_group_t *g = &r->groups[i];
        cJSON *e = cJSON_CreateObject();
        ok = e && cJSON_AddItemToArray(list, e) && cJSON_AddStringToObject(e, "brand", g->brand) &&
             cJSON_AddStringToObject(e, "kind", g->kind) && cJSON_AddNumberToObject(e, "units", g->units) &&
             cJSON_AddNumberToObject(e, "cloud_units", g->cloud_units);
    }
    if (!ok) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

// The form Analytics' own documentation gives a client ID: two positive
// 31-bit numbers.
void usage_make_id(uint32_t a, uint32_t b, char out[USAGE_ID_LEN])
{
    snprintf(out, USAGE_ID_LEN, "%u.%u", (unsigned)(a % 2147483647u + 1), (unsigned)(b % 2147483647u + 1));
}

// ---- When --------------------------------------------------------------------

// Days change at midnight in UTC+8, wherever the bridge is: that is the
// Analytics property's time zone, so every bridge counts once in each of
// its days.
#define DAY_S 86400
#define DAY_SHIFT_S (8 * 3600)
// How long to wait for the clock before reporting without it.
#define NO_CLOCK_S 3600

int64_t usage_day(int64_t now, int64_t uptime_s)
{
    return now > 0 ? (now + DAY_SHIFT_S) / DAY_S : -1 - uptime_s / DAY_S;
}

usage_kind_t usage_due(const usage_when_t *w)
{
    if (!w->share || !w->ready || w->refused || w->failures >= USAGE_MAX_FAILURES) {
        return USAGE_NONE;
    }
    if (!w->sent_version[0]) {
        return USAGE_FIRST;
    }
    if (strcmp(w->sent_version, w->version) != 0) {
        return USAGE_UPDATE;
    }
    const int64_t since = w->sent_uptime_s < 0 ? -1 : w->uptime_s - w->sent_uptime_s;
    if (w->now <= 0) {
        return w->uptime_s >= NO_CLOCK_S && (since < 0 || since >= DAY_S) ? USAGE_DAILY : USAGE_NONE;
    }
    // A report sent before the clock was set has only its uptime.
    const int64_t sent = since < 0 ? w->sent_at : w->now - since;
    return usage_day(w->now, 0) != usage_day(sent > 0 ? sent : 1, 0) ? USAGE_DAILY : USAGE_NONE;
}

usage_result_t usage_result(int status)
{
    if (status >= 200 && status < 300) {
        return USAGE_SENT;
    }
    // 429 is about the moment, not about the report.
    return status >= 400 && status < 500 && status != 429 ? USAGE_REFUSED : USAGE_FAILED;
}

void usage_host(const char *url, char *out, size_t len)
{
    const char *h = strstr(url, "://");
    h = h ? h + 3 : "";
    snprintf(out, len, "%.*s", (int)strcspn(h, "/:?"), h);
}

bool usage_covers(const char *agreed, const char *url)
{
    const char *h = strstr(url, "://");
    if (!agreed || !agreed[0] || !h) {
        return false;
    }
    const size_t len = strcspn(h + 3, "/:?");
    return strlen(agreed) == len && strncasecmp(agreed, h + 3, len) == 0;
}
