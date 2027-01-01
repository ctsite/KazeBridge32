// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Panasonic Smart App cloud's JSON (ems2.panasonic.com.tw/api).
//
//   POST /userlogin1                 {"MemId","PW","AppToken"} -> {"CPToken","RefreshToken"}
//   POST /RefreshToken1              (cptoken header)          -> {"CPToken","RefreshToken"}
//   GET  /UserGetRegisteredGwList2   -> {"GwList": [...], "CommandList": [...]}
//   POST /DeviceGetInfo              [{"DeviceID":1,"CommandTypes":[{"CommandType":"0x00"}]}]
//                                    -> {"devices":[{"Info":[{"CommandType","status"}]}]}
//   GET  /DeviceSetCommand?DeviceID=1&CommandType=0x00&Value=1
//
// Errors come as HTTP 417 with a Chinese "StateMsg" (the device list sends
// the bare message as plain text instead), and HTTP 429 when the rate limit
// is reached.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pn_proto.h"

#define MAX_DEVICES 32
#define MAX_MODELS 16
#define CAPTURE_SIZE 3072

bool pn_cloud_tokens(const char *body, size_t len, char *cp, size_t cp_cap, char *rt, size_t rt_cap)
{
    cJSON *j = cJSON_ParseWithLength(body, len);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(j, "CPToken");
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(j, "RefreshToken");
    bool ok = cJSON_IsString(c) && c->valuestring[0] && strlen(c->valuestring) < cp_cap && cJSON_IsString(r) &&
              r->valuestring[0] && strlen(r->valuestring) < rt_cap;
    if (ok) {
        strcpy(cp, c->valuestring);
        strcpy(rt, r->valuestring);
    }
    cJSON_Delete(j);
    return ok;
}

// Copies n bytes of text, cut short at a character boundary to fit cap.
static size_t copy_text(const char *text, size_t n, char *out, size_t cap)
{
    if (n > cap - 1) {
        n = cap - 1;
        // Don't end inside a UTF-8 sequence.
        while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, text, n);
    out[n] = '\0';
    return n;
}

size_t pn_cloud_msg_text(const char *body, size_t len, char *out, size_t cap)
{
    if (!cap) {
        return 0;
    }
    out[0] = '\0';
    if (!body || !len) {
        return 0;
    }
    cJSON *j = cJSON_ParseWithLength(body, len);
    size_t n = 0;
    if (j) {
        // {"StateMsg": "..."}, or a bare JSON string.
        const cJSON *m = cJSON_IsString(j) ? j : cJSON_GetObjectItemCaseSensitive(j, "StateMsg");
        if (cJSON_IsString(m)) {
            n = copy_text(m->valuestring, strlen(m->valuestring), out, cap);
        }
        cJSON_Delete(j);
        return n;
    }
    // Not JSON: the device list answers an expired session with the bare
    // message as plain text. An HTML error page carries none.
    while (len && (*body == ' ' || *body == '\t' || *body == '\r' || *body == '\n')) {
        body++;
        len--;
    }
    while (len && (body[len - 1] == ' ' || body[len - 1] == '\t' || body[len - 1] == '\r' || body[len - 1] == '\n')) {
        len--;
    }
    if (!len || *body == '<' || memchr(body, '\0', len)) {
        return 0;
    }
    return copy_text(body, len, out, cap);
}

pn_msg_t pn_cloud_msg(const char *body, size_t len)
{
    char s[256];
    if (!pn_cloud_msg_text(body, len, s, sizeof(s))) {
        return PN_MSG_NONE;
    }
    // The token messages are worded in Chinese, and each names the token
    // it is about, so that name is matched rather than the text.
    if (strstr(s, "CPToken") || strstr(s, "RefreshToken")) {
        return PN_MSG_TOKEN;
    }
    if (strcmp(s, "deviceOffline") == 0 || strcmp(s, "deviceNoResponse") == 0) {
        return PN_MSG_OFFLINE;
    }
    return PN_MSG_OTHER;
}

int pn_cloud_info_parse(const char *body, size_t len, pn_status_t *st)
{
    pn_status_clear(st);
    cJSON *j = cJSON_ParseWithLength(body, len);
    const cJSON *devices = cJSON_GetObjectItemCaseSensitive(j, "devices");
    const cJSON *info = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(devices, 0), "Info");
    if (!cJSON_IsArray(info)) {
        cJSON_Delete(j);
        return -1;
    }
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, info)
    {
        const cJSON *ct = cJSON_GetObjectItemCaseSensitive(it, "CommandType");
        const cJSON *sv = cJSON_GetObjectItemCaseSensitive(it, "status");
        if (!cJSON_IsString(ct)) {
            continue;
        }
        char *end = NULL;
        long code = strtol(ct->valuestring, &end, 16);
        if (end == ct->valuestring || code < 0 || code > 0x7F) {
            continue;
        }
        long v;
        if (cJSON_IsNumber(sv)) {
            v = (long)sv->valuedouble;
        } else if (cJSON_IsString(sv) && sv->valuestring[0]) {
            v = strtol(sv->valuestring, &end, 10);
            if (end == sv->valuestring) {
                continue;
            }
        } else {
            continue;
        }
        pn_status_set(st, (uint8_t)code, (uint16_t)v);
        n++;
    }
    cJSON_Delete(j);
    return n;
}

size_t pn_cloud_info_body(const uint8_t *codes, int n, char *out, size_t cap)
{
    size_t w = 0;
    int r = snprintf(out, cap, "[{\"DeviceID\":1,\"CommandTypes\":[");
    if (r < 0 || (size_t)r >= cap) {
        return 0;
    }
    w = (size_t)r;
    for (int i = 0; i < n; i++) {
        r = snprintf(out + w, cap - w, "%s{\"CommandType\":\"0x%02X\"}", i ? "," : "", codes[i]);
        if (r < 0 || (size_t)r >= cap - w) {
            return 0;
        }
        w += (size_t)r;
    }
    r = snprintf(out + w, cap - w, "]}]");
    if (r < 0 || (size_t)r >= cap - w) {
        return 0;
    }
    return w + (size_t)r;
}

char *pn_cloud_login_body(const char *user, const char *password)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "MemId", user ? user : "");
    cJSON_AddStringToObject(j, "PW", password ? password : "");
    cJSON_AddStringToObject(j, "AppToken", "D8CBFF4C-2824-4342-B22D-189166FEF503");
    char *s = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return s;
}

// ---- Device list ------------------------------------------------------------------

typedef struct {
    char model_type[PN_MTYPE_LEN];
    int type;
    bool resolved;              // from a command list
    pn_profile_t prof;
} model_t;

struct pn_devlist {
    pn_jscan_t scan;
    char capture[CAPTURE_SIZE];
    pn_device_t *dev;
    int n_dev;
    model_t *models;
    int n_models;
    // the command list element being read
    pn_model_acc_t acc;
    char cur_model[PN_MTYPE_LEN];
    bool saw_list;              // "GwList" seen
    bool failed;                // "State" reported something other than success
};

static bool key_is(const pn_js_frame_t *f, int i, const char *key)
{
    return strcmp(f[i].key, key) == 0;
}

static bool in_gwlist(const pn_js_frame_t *f, int depth)
{
    return depth == 2 && !f[0].is_array && key_is(f, 0, "GwList") && f[1].is_array;
}

// CommandList[i] is f[2]; JSON[0] f[4]; list f[5]; a command is at depth 6.
static bool in_cmdlist(const pn_js_frame_t *f, int depth)
{
    return depth >= 3 && !f[0].is_array && key_is(f, 0, "CommandList") && f[1].is_array && !f[2].is_array;
}

static bool dl_want(void *ctx, const pn_js_frame_t *f, int depth)
{
    if (in_gwlist(f, depth)) {
        return true;
    }
    return depth == 6 && in_cmdlist(f, depth) && key_is(f, 2, "JSON") && f[3].is_array && f[3].index == 0 &&
           key_is(f, 4, "list") && f[5].is_array;
}

static void copy_str(char *dst, size_t cap, const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(it) && it->valuestring) {
        pn_copy_utf8(dst, it->valuestring, cap);
    } else if (cJSON_IsNumber(it)) {
        snprintf(dst, cap, "%d", (int)it->valuedouble);
    } else {
        dst[0] = '\0';
    }
}

static bool fits(const cJSON *obj, const char *key, size_t cap)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return !cJSON_IsString(it) || strlen(it->valuestring) < cap;
}

static void add_device(pn_devlist_t *d, const cJSON *o)
{
    if (d->n_dev >= MAX_DEVICES) {
        return;
    }
    if (d->n_dev % 4 == 0) {
        pn_device_t *grown = realloc(d->dev, (size_t)(d->n_dev + 4) * sizeof(*grown));
        if (!grown) {
            return;
        }
        d->dev = grown;
    }
    pn_device_t *dev = &d->dev[d->n_dev];
    memset(dev, 0, sizeof(*dev));
    copy_str(dev->gwid, sizeof(dev->gwid), o, "GWID");
    copy_str(dev->auth, sizeof(dev->auth), o, "Auth");
    copy_str(dev->name, sizeof(dev->name), o, "NickName");
    copy_str(dev->model_type, sizeof(dev->model_type), o, "ModelType");
    copy_str(dev->model, sizeof(dev->model), o, "Model");
    copy_str(dev->module, sizeof(dev->module), o, "ModelID");
    char type[8];
    copy_str(type, sizeof(type), o, "DeviceType");
    dev->type = atoi(type);
    dev->cut = !fits(o, "GWID", sizeof(dev->gwid)) || !fits(o, "Auth", sizeof(dev->auth));
    if (dev->gwid[0]) {
        d->n_dev++;
    }
}

static void dl_object(void *ctx, const pn_js_frame_t *f, int depth, const char *json, size_t len)
{
    pn_devlist_t *d = ctx;
    if (!json) {
        return; // too large to be one we need
    }
    cJSON *o = cJSON_ParseWithLength(json, len);
    if (!o) {
        return;
    }
    if (in_gwlist(f, depth)) {
        add_device(d, o);
    } else {
        pn_acc_add(&d->acc, o);
    }
    cJSON_Delete(o);
}

static void dl_scalar(void *ctx, const pn_js_frame_t *f, int depth, const char *raw, size_t len, bool is_string)
{
    pn_devlist_t *d = ctx;
    if (depth == 1 && !f[0].is_array && key_is(f, 0, "State") && is_string) {
        d->failed = strcmp(raw, "success") != 0;
    } else if (depth == 3 && in_cmdlist(f, depth) && key_is(f, 2, "ModelType") && is_string) {
        pn_copy_utf8(d->cur_model, raw, sizeof(d->cur_model));
    } else if (depth == 5 && in_cmdlist(f, depth) && key_is(f, 2, "JSON") && f[3].index == 0 &&
               key_is(f, 4, "DeviceType")) {
        d->acc.type = atoi(raw);
    }
    (void)len;
}

static int model_type_of(const pn_devlist_t *d, const char *model_type)
{
    for (int i = 0; i < d->n_dev; i++) {
        if (strcmp(d->dev[i].model_type, model_type) == 0) {
            return d->dev[i].type;
        }
    }
    return -1;
}

static void dl_end(void *ctx, const pn_js_frame_t *f, int depth)
{
    pn_devlist_t *d = ctx;
    if (depth == 2 && !f[0].is_array && key_is(f, 0, "GwList") && f[1].is_array) {
        d->saw_list = true;
    }
    if (depth != 3 || !in_cmdlist(f, depth)) {
        return;
    }
    // A command list element closes: keep its resolved profile.
    int type = d->acc.type > 0 ? d->acc.type : model_type_of(d, d->cur_model);
    if (d->cur_model[0] && type > 0 && d->n_models < MAX_MODELS) {
        model_t *grown = d->models;
        if (d->n_models % 4 == 0) {
            grown = realloc(d->models, (size_t)(d->n_models + 4) * sizeof(*grown));
        }
        if (grown) {
            d->models = grown;
            model_t *m = &d->models[d->n_models++];
            memcpy(m->model_type, d->cur_model, sizeof(m->model_type));
            m->type = type;
            m->resolved = d->acc.any;
            memcpy(d->acc.model_type, d->cur_model, sizeof(d->acc.model_type));
            pn_profile_resolve(&d->acc, type, &m->prof);
        }
    }
    pn_acc_init(&d->acc);
    d->cur_model[0] = '\0';
}

pn_devlist_t *pn_devlist_new(void)
{
    pn_devlist_t *d = calloc(1, sizeof(*d));
    if (!d) {
        return NULL;
    }
    static const pn_js_cb_t cb = {
        .want = dl_want,
        .object = dl_object,
        .scalar = dl_scalar,
        .end = dl_end,
    };
    pn_jscan_init(&d->scan, &cb, d, d->capture, sizeof(d->capture));
    pn_acc_init(&d->acc);
    return d;
}

void pn_devlist_feed(pn_devlist_t *d, const char *data, size_t len)
{
    pn_jscan_feed(&d->scan, data, len);
}

bool pn_devlist_ok(const pn_devlist_t *d)
{
    return d->saw_list && !d->failed && !d->scan.error && d->scan.depth == 0;
}

int pn_devlist_count(const pn_devlist_t *d)
{
    return d->n_dev;
}

const pn_device_t *pn_devlist_get(const pn_devlist_t *d, int i)
{
    return i >= 0 && i < d->n_dev ? &d->dev[i] : NULL;
}

bool pn_devlist_profile(const pn_devlist_t *d, const pn_device_t *dev, pn_profile_t *out)
{
    for (int i = 0; i < d->n_models; i++) {
        const model_t *m = &d->models[i];
        if (strcmp(m->model_type, dev->model_type) == 0 && m->type == dev->type) {
            *out = m->prof;
            return m->resolved;
        }
    }
    pn_profile_default(dev->type, out);
    return false;
}

void pn_devlist_free(pn_devlist_t *d)
{
    if (d) {
        free(d->dev);
        free(d->models);
        free(d);
    }
}
