// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_usage_report.h"

#include <inttypes.h>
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

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool letter(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

// The text without spaces around it, when it is one the relay takes: it
// begins with a letter or a digit, and nothing in it needs explaining.
static bool plain(const char *s, char *out, size_t n)
{
    out[0] = '\0';
    s += strspn(s, " ");
    size_t len = strlen(s);
    while (len && s[len - 1] == ' ') {
        len--;
    }
    if (len < 2 || len >= n || (!digit(s[0]) && !letter(s[0]))) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (!digit(s[i]) && !letter(s[i]) && !strchr(" ./()+_-", s[i])) {
            return false;
        }
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

// Whether the text holds the other one, whatever the case. A short one
// could be part of a model by chance.
static bool holds(const char *s, const char *part)
{
    const size_t n = part ? strlen(part) : 0;
    for (; n >= 6 && *s; s++) {
        if (strncasecmp(s, part, n) == 0) {
            return true;
        }
    }
    return false;
}

bool usage_model(const char *model, const char *serial, const char *unit_id, char out[USAGE_MODEL_LEN])
{
    bool any = false, unique = !plain(model, out, USAGE_MODEL_LEN);
    int digits = 0, hex = 0;
    for (const char *p = out; *p; p++) {
        digits = digit(*p) ? digits + 1 : 0;
        hex = digit(*p) || (letter(*p) && (*p | 0x20) <= 'f') ? hex + 1 : 0;
        any |= digit(*p);
        unique |= digits >= 8 || hex >= 12; // a serial number, a MAC address
    }
    const char *local = strchr(unit_id, ':');
    if (!any || unique || holds(out, serial) || holds(out, local ? local + 1 : unit_id)) {
        out[0] = '\0';
    }
    return out[0] != '\0';
}

// The group of such units, made when there is room for it, else NULL.
static usage_group_t *group(usage_report_t *r, const usage_group_t *like)
{
    for (int i = 0; i < r->n_groups; i++) {
        usage_group_t *g = &r->groups[i];
        if (strcmp(g->brand, like->brand) == 0 && strcmp(g->kind, like->kind) == 0 &&
            strcmp(g->protocol, like->protocol) == 0 && strcmp(g->model, like->model) == 0) {
            return g;
        }
    }
    if (r->n_groups == USAGE_GROUPS_MAX) {
        return NULL;
    }
    usage_group_t *g = &r->groups[r->n_groups++];
    *g = *like;
    g->units = g->cloud_units = 0;
    return g;
}

static void drop_models(usage_report_t *r)
{
    const int n = r->n_groups;
    r->no_models = true;
    r->n_groups = 0;
    // Never ahead of the group it reads, so it can work in place.
    for (int i = 0; i < n; i++) {
        usage_group_t was = r->groups[i];
        was.model[0] = '\0';
        usage_group_t *g = group(r, &was);
        g->units += was.units;
        g->cloud_units += was.cloud_units;
    }
}

void usage_add_unit(usage_report_t *r, const char *brand, const char *kind, const char *protocol, const char *model,
                    bool cloud)
{
    usage_group_t like = {.kind = kind};
    snprintf(like.brand, sizeof(like.brand), "%s", brand);
    plain(protocol, like.protocol, sizeof(like.protocol));
    if (!r->no_models) {
        snprintf(like.model, sizeof(like.model), "%s", model);
    }
    usage_group_t *g = group(r, &like);
    if (!g && !r->no_models) {
        drop_models(r);
        like.model[0] = '\0';
        g = group(r, &like);
    }
    if (g) {
        g->units++;
        g->cloud_units += cloud;
    }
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

static int by_what_it_is(const void *a, const void *b)
{
    const usage_group_t *x = a, *y = b;
    int c = strcmp(x->brand, y->brand);
    c = c ? c : strcmp(x->kind, y->kind);
    c = c ? c : strcmp(x->protocol, y->protocol);
    return c ? c : strcmp(x->model, y->model);
}

static double at_most(int64_t n, int64_t max)
{
    return (double)(n < max ? n : max);
}

// An empty text is one that isn't known.
static bool add_text(cJSON *o, const char *name, const char *text)
{
    return text[0] ? cJSON_AddStringToObject(o, name, text) : cJSON_AddNullToObject(o, name);
}

// How long it runs, how often it restarted and why.
static bool add_health(cJSON *o, const usage_report_t *r)
{
    const kb_restarts_t *n = &r->restarts;
    bool ok = cJSON_AddNumberToObject(o, "uptime_h", at_most(r->uptime_s / 3600, USAGE_HOURS_MAX));
    cJSON *list = ok ? cJSON_AddObjectToObject(o, "restarts") : NULL;
    ok = list != NULL;
    for (int i = 0; ok && i < KB_RESTART_CAUSES; i++) {
        ok = cJSON_AddNumberToObject(list, kb_restart_cause_name(i), at_most(n->n[i], USAGE_RESTARTS_MAX));
    }
    const bool crashed = n->n[KB_RESTART_CRASH] || n->n[KB_RESTART_WATCHDOG];
    ok = ok && (crashed && n->crash_after_h != KB_CRASH_AFTER_UNKNOWN
                    ? cJSON_AddNumberToObject(o, "crash_after_h", n->crash_after_h)
                    : cJSON_AddNullToObject(o, "crash_after_h"));
    // Only the project's own builds can be looked up, so others don't tell.
    char at[KB_CRASH_AT * 9 + 1] = "";
    for (int i = 0, k = 0; crashed && r->official && i < KB_CRASH_AT && n->crash_at[i]; i++) {
        k += snprintf(at + k, sizeof(at) - (size_t)k, "%s%08" PRIx32, i ? " " : "", n->crash_at[i]);
    }
    return ok && add_text(o, "crash_at", at);
}

cJSON *usage_report_json(usage_report_t *r, usage_kind_t kind)
{
    qsort(r->groups, (size_t)r->n_groups, sizeof(r->groups[0]), by_what_it_is);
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
    ok = ok && add_text(o, "id", r->id) &&
         cJSON_AddStringToObject(o, "firmware", r->firmware) && cJSON_AddBoolToObject(o, "official", r->official) &&
         cJSON_AddStringToObject(o, "build", r->build) &&
         cJSON_AddStringToObject(o, "channel", r->channel) && cJSON_AddStringToObject(o, "edition", r->edition) &&
         cJSON_AddBoolToObject(o, "psram", r->psram) &&
         cJSON_AddStringToObject(o, "platform", r->platform ? r->platform : "none") &&
         cJSON_AddBoolToObject(o, "paired", r->paired) && cJSON_AddBoolToObject(o, "mqtt", r->mqtt) &&
         add_health(o, r) && cJSON_AddNumberToObject(o, "units", units);
    cJSON *list = ok ? cJSON_AddArrayToObject(o, "groups") : NULL;
    ok = list != NULL;
    for (int i = 0; ok && i < r->n_groups; i++) {
        const usage_group_t *g = &r->groups[i];
        cJSON *e = cJSON_CreateObject();
        ok = e && cJSON_AddItemToArray(list, e) && cJSON_AddStringToObject(e, "brand", g->brand) &&
             cJSON_AddStringToObject(e, "kind", g->kind) && add_text(e, "protocol", g->protocol) &&
             add_text(e, "model", g->model) && cJSON_AddNumberToObject(e, "units", g->units) &&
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

// ---- The question --------------------------------------------------------------

void usage_answer(const char *id, char out[USAGE_ANSWER_LEN])
{
    snprintf(out, USAGE_ANSWER_LEN, "%d %s", USAGE_QUESTION, id);
}

bool usage_answered(const char *noted, const char *id)
{
    char want[USAGE_ANSWER_LEN];
    usage_answer(id, want);
    return strcmp(noted, want) == 0;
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
