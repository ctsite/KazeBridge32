// SPDX-License-Identifier: GPL-3.0-or-later
//
// The JSON API of docs/http-api.md: access rules and every endpoint.

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_log.h"
#include "kb_mqtt.h"
#include "kb_net.h"
#include "kb_ota.h"
#include "kb_platform.h"
#include "kb_settings.h"
#include "kb_usage.h"
#include "kb_web_priv.h"
#include "sdkconfig.h"

static const char *TAG = "http";

// Who may call what (docs/http-api.md#access-rules). Setup creates the
// admin password first on the home network (the `protect` screen), so
// everything after it there runs with a session; the hotspot only does
// Wi-Fi and the handoff.
typedef enum {
    ACC_OPEN,           // always
    ACC_SESSION,        // an admin session, always
    ACC_SETUP_OPEN,     // open in setup mode (language, clock); a session afterwards
    ACC_SETUP_SESSION,  // an admin session (setup steps that also work after setup)
    ACC_SETUP_ONLY,     // setup mode only: a hotspot client or a session
    ACC_WIFI,           // hotspot clients during setup; a session, from either side, after
} access_t;

typedef esp_err_t (*handler_t)(web_ctx_t *ctx);

// ---- Helpers ------------------------------------------------------------------

static esp_err_t ok(web_ctx_t *ctx, int status)
{
    return web_json(ctx->req, status, NULL);
}

static esp_err_t bad(web_ctx_t *ctx)
{
    return web_error(ctx->req, 400, "bad_request");
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static void restart_later(const char *reason)
{
    kb_sys_set_restart_reason(reason);
    ESP_LOGI("boot", "Restarting (%s)", reason);
    if (xTaskCreate(restart_task, "kb_restart", 2048, NULL, 5, NULL) != pdPASS) {
        esp_restart(); // without the answer reaching the page
    }
}

static void url_decode(const char *in, size_t n, char *out, size_t len)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < len; i++) {
        if (in[i] == '%' && i + 2 < n + 0 && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char hex[3] = {in[i + 1], in[i + 2], 0};
            out[o++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = '\0';
}

static size_t utf8_chars(const char *s)
{
    size_t n = 0;
    for (; *s; s++) {
        if (((unsigned char)*s & 0xC0) != 0x80) {
            n++;
        }
    }
    return n;
}

// Copies at most len - 1 bytes of `in` without splitting a UTF-8 sequence.
static void utf8_copy(char *out, size_t len, const char *in)
{
    size_t n = strlen(in);
    if (n >= len) {
        n = len - 1;
        while (n > 0 && ((unsigned char)in[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, in, n);
    out[n] = '\0';
}

// ---- Common ------------------------------------------------------------------------

static esp_err_t get_info(web_ctx_t *ctx)
{
    auth_renew_cookie(ctx);
    return web_json(ctx->req, 200, json_info(ctx));
}

// Any website can read this answer, so it says which bridge this is and
// nothing about the network, the devices or the accounts.
static esp_err_t get_reach(web_ctx_t *ctx)
{
    httpd_resp_set_hdr(ctx->req, "Access-Control-Allow-Origin", "*");
    char name[48];
    kb_net_hostname(name, sizeof(name));
    name[strcspn(name, ".")] = '\0'; // without ".local"
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "via", ctx->hotspot ? "hotspot" : "home");
    cJSON_AddStringToObject(o, "product", "KazeBridge32");
    cJSON_AddStringToObject(o, "name", name);
    cJSON_AddStringToObject(o, "version", kb_ota_version());
    return web_json(ctx->req, 200, o);
}

static esp_err_t get_lang(web_ctx_t *ctx)
{
    char lang[KB_LANG_MAX + 1] = "";
    kb_settings_get_str("ui", "lang", lang, sizeof(lang));
    cJSON *o = cJSON_CreateObject();
    if (lang[0]) {
        cJSON_AddStringToObject(o, "lang", lang);
    } else {
        cJSON_AddNullToObject(o, "lang");
    }
    return web_json(ctx->req, 200, o);
}

static esp_err_t put_lang(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *l = cJSON_GetObjectItemCaseSensitive(b, "lang");
    const char *lang = cJSON_IsString(l) ? l->valuestring : NULL;
    // Any well-formed code is stored: the page owns the list of languages.
    if (!b || !(cJSON_IsNull(l) || kb_settings_lang_valid(lang))) {
        cJSON_Delete(b);
        return bad(ctx);
    }
    esp_err_t err = kb_settings_set_str("ui", "lang", lang);
    cJSON_Delete(b);
    return err == ESP_OK ? ok(ctx, 200) : web_error(ctx->req, 500, "storage");
}

static esp_err_t put_time(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    if (!b) {
        return bad(ctx);
    }
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(b, "tz_offset_min");
    const cJSON *now = cJSON_GetObjectItemCaseSensitive(b, "now");
    // The clock first: a zone's offset depends on the date.
    if (cJSON_IsNumber(now)) {
        kb_net_set_time((int64_t)now->valuedouble);
    }
    if (cJSON_IsNumber(tz)) {
        kb_net_browser_timezone(tz->valueint, kb_json_str(b, "tz_name", NULL), kb_json_str(b, "tz_rule", NULL));
    }
    cJSON_Delete(b);
    return ok(ctx, 200);
}

// ---- Wi-Fi --------------------------------------------------------------------------

static esp_err_t post_wifi_scan(web_ctx_t *ctx)
{
    return kb_net_scan_start() == ESP_OK ? ok(ctx, 202) : web_error(ctx->req, 409, "busy");
}

static esp_err_t get_wifi_scan(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_net_scan_json());
}

static esp_err_t post_wifi_connect(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const char *ssid = kb_json_str(b, "ssid", NULL);
    const char *pass = kb_json_str(b, "password", "");
    esp_err_t err = !ssid ? ESP_ERR_INVALID_ARG : ctx->setup ? kb_net_join(ssid, pass) : kb_net_change(ssid, pass);
    if (err == ESP_OK && !ctx->setup) {
        ESP_LOGI(TAG, "Changing Wi-Fi network");
    }
    cJSON_Delete(b);
    return err == ESP_OK ? ok(ctx, 202) : bad(ctx);
}

static esp_err_t get_wifi_status(web_ctx_t *ctx)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "phase", kb_wifi_phase_name(kb_net_phase()));
    const char *e = kb_wifi_error_name(kb_net_error());
    if (e) {
        cJSON_AddStringToObject(o, "error", e);
    } else {
        cJSON_AddNullToObject(o, "error");
    }
    const char *ssid = kb_net_join_ssid();
    if (ssid[0]) {
        cJSON_AddStringToObject(o, "ssid", ssid);
    } else {
        cJSON_AddNullToObject(o, "ssid");
    }
    char ip[16];
    if (kb_net_sta_ip(ip, sizeof(ip))) {
        cJSON_AddStringToObject(o, "ip", ip);
    } else {
        cJSON_AddNullToObject(o, "ip");
    }
    char host[48];
    kb_net_hostname(host, sizeof(host));
    cJSON_AddStringToObject(o, "hostname", host);
    return web_json(ctx->req, 200, o);
}

// ---- Discovery and units --------------------------------------------------------------

static esp_err_t post_discover(web_ctx_t *ctx)
{
    esp_err_t err = kb_core_discover_start();
    return err == ESP_OK ? ok(ctx, 202) : web_error(ctx->req, 409, "busy");
}

static esp_err_t get_discovered(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_core_candidates_json());
}

static esp_err_t post_probe(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const char *integ = kb_json_str(b, "integration", NULL);
    const char *addr = kb_json_str(b, "address", NULL);
    esp_err_t err = integ && addr ? kb_core_probe_start(integ, addr) : ESP_ERR_INVALID_ARG;
    cJSON_Delete(b);
    if (err == ESP_ERR_INVALID_STATE) {
        return web_error(ctx->req, 409, "busy");
    }
    if (err == ESP_ERR_NO_MEM) {
        return web_error(ctx->req, 503, "no_memory");
    }
    return err == ESP_OK ? ok(ctx, 202) : bad(ctx);
}

static esp_err_t put_units(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *ids = cJSON_GetObjectItemCaseSensitive(b, "ids");
    int n = cJSON_GetArraySize(ids);
    if (!cJSON_IsArray(ids) || n > 64) {
        cJSON_Delete(b);
        return bad(ctx);
    }
    const char **list = calloc((size_t)n + 1, sizeof(char *));
    if (!list) {
        cJSON_Delete(b);
        return web_error(ctx->req, 503, "no_memory");
    }
    int k = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, ids)
    {
        if (cJSON_IsString(it)) {
            list[k++] = it->valuestring;
        }
    }
    int added = 0;
    esp_err_t err = k ? kb_core_add_units(list, k, &added) : ESP_OK;
    free(list);
    cJSON_Delete(b);
    const char *why = err == ESP_OK ? NULL : err == ESP_ERR_NO_MEM ? "unit_limit" : err == ESP_ERR_NOT_FOUND ? "not_found"
                      : err == ESP_ERR_NOT_ALLOWED ? "connection_limit" : "storage";
    if (why && !added) {
        return web_error(ctx->req, err == ESP_ERR_NOT_FOUND ? 404 : !strcmp(why, "storage") ? 500 : 409, why);
    }
    // Some were added: the page says how many, and why not the others.
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "added", added);
    if (why) {
        cJSON_AddStringToObject(o, "error", why);
    }
    return web_json(ctx->req, 200, o);
}

static esp_err_t unit_credential(web_ctx_t *ctx, const char *id)
{
    cJSON *b = web_read_json(ctx->req);
    const char *secret = kb_json_str(b, "secret", NULL);
    if (!secret) {
        cJSON_Delete(b);
        return bad(ctx);
    }
    char why[64] = "";
    esp_err_t err = kb_core_candidate_credential(id, secret, why, sizeof(why));
    cJSON_Delete(b);
    switch (err) {
    case ESP_OK:
        return ok(ctx, 200);
    case ESP_ERR_INVALID_ARG:
        return web_error(ctx->req, 403, "credential_rejected");
    case ESP_ERR_NOT_FOUND:
        return web_error(ctx->req, 404, "not_found");
    case ESP_ERR_NO_MEM:
        return web_error(ctx->req, 503, "no_memory");
    case ESP_ERR_INVALID_STATE:
        return web_error(ctx->req, 409, "busy");
    case KB_ERR_TLS:
        return web_error(ctx->req, 502, "tls_failed");
    default:
        return web_error(ctx->req, 504, "unreachable");
    }
}

// A malformed body is a bad request; a value this unit doesn't offer is
// "unsupported".
typedef enum {
    CMD_OK,
    CMD_BAD,
    CMD_UNSUPPORTED,
} cmd_result_t;

static cmd_result_t parse_command(const cJSON *b, const kb_unit_info_t *u, kb_change_t *c)
{
    kb_change_init(c);
    const cJSON *v;
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "power"))) {
        if (!cJSON_IsBool(v)) {
            return CMD_BAD;
        }
        c->mask |= KB_CHG_POWER;
        c->power = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "mode")) && !cJSON_IsNull(v)) {
        int m = cJSON_IsString(v) ? kb_mode_from_name(v->valuestring) : -1;
        if (m < 0) {
            return CMD_BAD;
        }
        if (u->kind != KB_KIND_CLIMATE || !(u->caps.modes & KB_MODE_BIT(m))) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_MODE;
        c->mode = (uint8_t)m;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "mode_name")) && !cJSON_IsNull(v)) {
        if (!cJSON_IsString(v)) {
            return CMD_BAD;
        }
        int found = -1;
        for (int i = 0; u->kind != KB_KIND_CLIMATE && i < u->caps.modes && i < KB_MAX_MODES; i++) {
            if (strcmp(u->caps.mode_names[i], v->valuestring) == 0) {
                found = i;
            }
        }
        if (found < 0) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_MODE;
        c->mode = (uint8_t)found;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "setpoint"))) {
        if (!cJSON_IsNumber(v)) {
            return CMD_BAD;
        }
        if (u->kind != KB_KIND_CLIMATE || u->caps.no_target) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_SETPOINT;
        c->setpoint = kb_caps_clamp_setpoint(&u->caps, (float)v->valuedouble);
        c->setpoint_mode = -1;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "fan"))) {
        int f = cJSON_IsString(v) ? kb_fan_from_name(v->valuestring) : -1;
        if (f < 0) {
            return CMD_BAD;
        }
        if (!u->caps.fan_control) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_FAN;
        c->fan = (uint8_t)f;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "swing_v"))) {
        if (!cJSON_IsBool(v)) {
            return CMD_BAD;
        }
        if (!u->caps.swing_v) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_SWING_V;
        c->swing_v = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "swing_h"))) {
        if (!cJSON_IsBool(v)) {
            return CMD_BAD;
        }
        if (!u->caps.swing_h) {
            return CMD_UNSUPPORTED;
        }
        c->mask |= KB_CHG_SWING_H;
        c->swing_h = cJSON_IsTrue(v);
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "target_humidity"))) {
        if (!cJSON_IsNumber(v)) {
            return CMD_BAD;
        }
        if (!u->caps.target_humidity_max) {
            return CMD_UNSUPPORTED;
        }
        double h = v->valuedouble;
        if (h < u->caps.target_humidity_min) {
            h = u->caps.target_humidity_min;
        }
        if (h > u->caps.target_humidity_max) {
            h = u->caps.target_humidity_max;
        }
        c->mask |= KB_CHG_TARGET_HUMIDITY;
        c->target_humidity = (float)h;
    }
    if ((v = cJSON_GetObjectItemCaseSensitive(b, "features"))) {
        if (!cJSON_IsObject(v)) {
            return CMD_BAD;
        }
        const cJSON *f;
        cJSON_ArrayForEach(f, v)
        {
            uint32_t bit = kb_feature_from_name(f->string);
            if (!bit || !cJSON_IsBool(f)) {
                return CMD_BAD;
            }
            if (!(u->caps.features & bit)) {
                return CMD_UNSUPPORTED;
            }
            c->feature_mask |= bit;
            if (cJSON_IsTrue(f)) {
                c->feature_values |= bit;
            }
        }
        if (c->feature_mask) {
            c->mask |= KB_CHG_FEATURES;
        }
    }
    return c->mask != 0 ? CMD_OK : CMD_BAD;
}

static esp_err_t unit_command(web_ctx_t *ctx, const kb_unit_info_t *u)
{
    cJSON *b = web_read_json(ctx->req);
    kb_change_t c;
    cmd_result_t parsed = b ? parse_command(b, u, &c) : CMD_BAD;
    cJSON_Delete(b);
    if (parsed == CMD_BAD) {
        return bad(ctx);
    }
    if (parsed == CMD_UNSUPPORTED) {
        return web_error(ctx->req, 409, "unsupported");
    }
    esp_err_t err = kb_core_command(u->id, &c, NULL, NULL);
    switch (err) {
    case ESP_OK:
        return ok(ctx, 202);
    case ESP_ERR_INVALID_STATE:
        return web_error(ctx->req, 409, "offline");
    case ESP_ERR_NOT_SUPPORTED:
        return web_error(ctx->req, 409, "unsupported");
    default:
        return web_error(ctx->req, 404, "not_found");
    }
}

static esp_err_t units_path(web_ctx_t *ctx)
{
    // units/<id>[/<action>]
    const char *rest = ctx->path + 6;
    const char *slash = strchr(rest, '/');
    size_t n = slash ? (size_t)(slash - rest) : strlen(rest);
    const char *action = slash ? slash + 1 : "";
    char id[KB_ID_LEN];
    url_decode(rest, n, id, sizeof(id));
    int m = ctx->req->method;

    if (!strcmp(action, "credential")) {
        return m == HTTP_POST ? unit_credential(ctx, id) : web_error(ctx->req, 405, "bad_method");
    }
    kb_unit_info_t *u = malloc(sizeof(*u));
    if (!u) {
        return web_error(ctx->req, 503, "no_memory");
    }
    esp_err_t res;
    if (!kb_core_unit_find(id, u)) {
        res = web_error(ctx->req, 404, "not_found");
    } else if (!action[0] && m == HTTP_GET) {
        res = web_json(ctx->req, 200, json_unit_detail(u));
    } else if (!action[0] && m == HTTP_PATCH) {
        // {"name"} renames; {"show": {"humidity": true}} chooses the parts
        // the home apps show, among those the unit has; {"cool_only"} marks
        // an air conditioner as cooling only, where its integration offers it.
        cJSON *b = web_read_json(ctx->req);
        const char *in = kb_json_str(b, "name", NULL);
        const cJSON *show = cJSON_GetObjectItemCaseSensitive(b, "show");
        const cJSON *cool = cJSON_GetObjectItemCaseSensitive(b, "cool_only");
        uint32_t on = 0, off = 0, has = kb_show_available(u->kind, &u->caps);
        if (u->endpoint_outdoor) {
            has |= KB_SHOW_OUTDOOR; // a Matter sensor kept while its reading is missing
        }
        bool good = in ? in[0] != '\0' : cJSON_IsObject(show) || cJSON_IsBool(cool);
        good = good && (!cool || cJSON_IsBool(cool));
        const cJSON *it, *parts = cJSON_IsObject(show) ? show : NULL;
        cJSON_ArrayForEach(it, parts)
        {
            uint32_t bit = kb_show_from_name(it->string);
            good = good && bit && (has & bit) && cJSON_IsBool(it);
            if (cJSON_IsTrue(it)) {
                on |= bit;
            } else {
                off |= bit;
            }
        }
        if (!good) {
            res = bad(ctx);
        } else if (cool && !kb_core_cool_only_offered(u)) {
            res = web_error(ctx->req, 409, "unsupported");
        } else {
            esp_err_t e = ESP_OK;
            if (cool && cJSON_IsTrue(cool) != u->cool_only) {
                e = kb_core_unit_set_cool_only(id, cJSON_IsTrue(cool));
            }
            if (e == ESP_OK && in) {
                char name[KB_NAME_LEN];
                utf8_copy(name, sizeof(name), in);
                e = kb_core_unit_rename(id, name);
            }
            if (e == ESP_OK && (on | off)) {
                e = kb_core_unit_set_show(id, on, off);
            }
            res = e == ESP_OK ? ok(ctx, 200) : web_error(ctx->req, 500, "storage");
        }
        cJSON_Delete(b);
    } else if (!action[0] && m == HTTP_DELETE) {
        res = kb_core_unit_remove(id) == ESP_OK ? ok(ctx, 200) : web_error(ctx->req, 404, "not_found");
    } else if (!strcmp(action, "poll") && m == HTTP_POST) {
        esp_err_t err = kb_core_poll_now(id);
        res = err == ESP_OK ? ok(ctx, 202) : web_error(ctx->req, 409, "unsupported");
    } else if (!strcmp(action, "command") && m == HTTP_POST) {
        res = unit_command(ctx, u);
    } else if (!strcmp(action, "debug") && m == HTTP_GET) {
        char *t = text_unit_debug(u);
        res = web_text(ctx->req, t);
        free(t);
    } else {
        res = web_error(ctx->req, 404, "not_found");
    }
    free(u);
    return res;
}

// ---- Accounts ------------------------------------------------------------------------

// What the page is told when a sign-in failed.
static const char *sign_in_error(esp_err_t err, int *status)
{
    static const struct {
        esp_err_t err;
        int status;
        const char *code;
    } ERRORS[] = {
        {KB_ACCOUNT_TOO_MANY, 429, "too_many_codes"},
        {KB_ACCOUNT_CODE_EXPIRED, 410, "code_expired"},
        {KB_ACCOUNT_LOCKED, 423, "account_locked"},
        {KB_ACCOUNT_TERMS, 409, "account_terms"},
        {KB_ACCOUNT_OTHER, 409, "other_account"},
        {ESP_ERR_INVALID_ARG, 403, "account_rejected"},
        {ESP_ERR_NOT_FOUND, 404, "not_found"},
        {ESP_ERR_NO_MEM, 503, "no_memory"},
        {ESP_ERR_NOT_ALLOWED, 409, "connection_limit"},
    };
    for (size_t i = 0; i < sizeof(ERRORS) / sizeof(ERRORS[0]); i++) {
        if (ERRORS[i].err == err) {
            *status = ERRORS[i].status;
            return ERRORS[i].code;
        }
    }
    *status = 504;
    return "unreachable";
}

// Signing in on the service's own page: POST starts it, GET says how it
// goes, DELETE leaves it.
static esp_err_t account_link(web_ctx_t *ctx, const char *integ)
{
    const kb_integration_t *in = kb_core_integration_find(integ);
    if (!in || !in->account || !in->account->link) {
        return web_error(ctx->req, 404, "not_found");
    }
    int m = ctx->req->method;
    if (m == HTTP_DELETE) {
        kb_core_account_link_stop(integ);
        return ok(ctx, 200);
    }
    if (m == HTTP_POST) {
        cJSON *b = web_read_json(ctx->req);
        esp_err_t err = b ? kb_core_account_link_start(integ, kb_json_str(b, "region", "")) : ESP_ERR_INVALID_ARG;
        cJSON_Delete(b);
        if (err == ESP_ERR_INVALID_ARG) {
            return bad(ctx);
        }
        if (err != ESP_OK) {
            return err == ESP_ERR_INVALID_STATE ? web_error(ctx->req, 409, "busy") : web_error(ctx->req, 503, "no_memory");
        }
    } else if (m != HTTP_GET) {
        return web_error(ctx->req, 405, "bad_method");
    }
    kb_link_info_t l;
    kb_core_account_link_info(integ, &l);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "state", kb_link_state_name(l.state));
    if (l.url) {
        cJSON_AddStringToObject(o, "url", l.url);
        cJSON_AddNumberToObject(o, "left_s", l.left_s);
        cJSON *qr = qr_json(l.url);
        if (qr) {
            cJSON_AddItemToObject(o, "qr", qr);
        }
        free(l.url);
    }
    if (l.state == KB_LINK_FAILED) {
        int status;
        cJSON_AddStringToObject(o, "error", sign_in_error(l.err, &status));
    }
    return web_json(ctx->req, m == HTTP_POST ? 202 : 200, o);
}

// The region whose devices the account lists, once it is signed in.
static esp_err_t account_region(web_ctx_t *ctx, const char *integ)
{
    cJSON *b = web_read_json(ctx->req);
    const char *region = kb_json_str(b, "region", NULL);
    const kb_integration_t *in = kb_core_integration_find(integ);
    esp_err_t err = region && in && in->account && in->account->link ? kb_core_account_set_region(integ, region)
                                                                     : ESP_ERR_INVALID_ARG;
    cJSON_Delete(b);
    if (err == ESP_OK) {
        kb_core_discover_integration(integ);
        return ok(ctx, 200);
    }
    return err == ESP_ERR_INVALID_ARG ? bad(ctx)
           : err == ESP_ERR_NOT_FOUND ? web_error(ctx->req, 404, "not_found")
                                      : web_error(ctx->req, 500, "storage");
}

static esp_err_t accounts_path(web_ctx_t *ctx)
{
    char integ[KB_INTEG_ID_MAX + 1];
    const char *p = ctx->path + 9, *slash = strchr(p, '/');
    size_t n = slash ? (size_t)(slash - p) : strlen(p);
    if (n >= sizeof(integ) || (slash && strcmp(slash, "/link") != 0)) {
        return web_error(ctx->req, 404, "not_found");
    }
    memcpy(integ, p, n);
    integ[n] = '\0';
    if (slash) {
        return account_link(ctx, integ);
    }
    if (ctx->req->method == HTTP_PUT) {
        return account_region(ctx, integ);
    }
    if (ctx->req->method == HTTP_DELETE) {
        int removed = 0;
        if (kb_core_account_sign_out(integ, &removed) != ESP_OK) {
            return web_error(ctx->req, 404, "not_found");
        }
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "removed", removed);
        return web_json(ctx->req, 200, o);
    }
    if (ctx->req->method != HTTP_POST) {
        return web_error(ctx->req, 405, "bad_method");
    }
    cJSON *b = web_read_json(ctx->req);
    const char *user = kb_json_str(b, "user", NULL);
    const char *pass = kb_json_str(b, "password", NULL);
    const char *code = kb_json_str(b, "code", NULL);
    const char *region = kb_json_str(b, "region", NULL);
    if (!user || !pass || !user[0] || !pass[0] || !kb_core_account_region_ok(integ, region)) {
        cJSON_Delete(b);
        return kb_core_integration_find(integ) ? bad(ctx) : web_error(ctx->req, 404, "not_found");
    }
    char why[64] = "";
    esp_err_t err =
        kb_core_account_sign_in(integ, user, pass, code && code[0] ? code : NULL, region, why, sizeof(why));
    cJSON_Delete(b);
    switch (err) {
    case ESP_OK:
        return ok(ctx, 200);
    case KB_ACCOUNT_CODE_SENT:
    case KB_ACCOUNT_CODE_APP:
    case KB_ACCOUNT_CODE_SMS: {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "step", "code");
        cJSON_AddStringToObject(o, "from", err == KB_ACCOUNT_CODE_APP ? "app" : err == KB_ACCOUNT_CODE_SMS ? "sms" : "email");
        return web_json(ctx->req, 202, o);
    }
    default: {
        int status;
        const char *e = sign_in_error(err, &status);
        return web_error(ctx->req, status, e);
    }
    }
}

// ---- Platform and setup --------------------------------------------------------------

static esp_err_t put_platform(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const char *id = kb_json_str(b, "platform", NULL);
    if (!id || (strcmp(id, KB_PLATFORM_OFF) != 0 && !kb_platform_find(id))) {
        cJSON_Delete(b);
        return bad(ctx);
    }
    const char *chosen = kb_platform_choice();
    bool same = chosen && strcmp(chosen, id) == 0;
    const kb_platform_t *active = kb_platform_active();
    esp_err_t res;
    if (same && kb_platform_stored()) {
        res = ok(ctx, 200);
    } else if (kb_platform_choose(id) != ESP_OK) {
        res = web_error(ctx->req, 500, "storage");
    } else if (ctx->setup && !active) {
        // It starts at `pair` (POST /api/platform/start), once the devices
        // are on the bridge; until then a change of mind costs nothing.
        ESP_LOGI(TAG, "Platform: %s", id);
        res = ok(ctx, 200);
    } else if (same) {
        res = ok(ctx, 200);
    } else {
        // A stack that runs can't be stopped, and one that starts gets the
        // memory it needs before anything else: only a restart changes it.
        ESP_LOGI(TAG, "Platform changes to %s", id);
        res = ok(ctx, 202);
        restart_later("platform_switch");
    }
    cJSON_Delete(b);
    return res;
}

static esp_err_t post_platform_start(web_ctx_t *ctx)
{
    if (kb_platform_active()) {
        return ok(ctx, 200);
    }
    const char *id = kb_platform_chosen();
    if (!id) {
        return web_error(ctx->req, 409, "no_platform");
    }
    if (!kb_platform_stored() && kb_platform_choose(id) != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    ESP_LOGI(TAG, "Starting %s", id);
    if (kb_platform_start() != ESP_OK) {
        return web_error(ctx->req, 500, "platform_failed");
    }
    return ok(ctx, 200);
}

static esp_err_t get_pairing(web_ctx_t *ctx)
{
    const kb_platform_t *p = kb_platform_find(kb_platform_chosen());
    if (!p) {
        return web_error(ctx->req, 409, "no_platform");
    }
    kb_pairing_t pr = {0};
    if (!p->pairing || p->pairing(&pr) != ESP_OK) {
        return web_error(ctx->req, 503, "not_ready");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "platform", p->id);
    cJSON_AddStringToObject(o, "code", pr.code);
    cJSON_AddStringToObject(o, "setup_uri", pr.setup_uri);
    cJSON *qr = qr_json(pr.setup_uri);
    if (qr) {
        cJSON_AddItemToObject(o, "qr", qr);
    } else {
        cJSON_AddNullToObject(o, "qr");
    }
    cJSON_AddBoolToObject(o, "factory", pr.factory);
    cJSON_AddBoolToObject(o, "paired", pr.paired);
    cJSON_AddNumberToObject(o, "controllers", pr.controllers);
    if (!strcmp(p->id, "matter")) {
        cJSON *list = cJSON_AddArrayToObject(o, "pairings");
        for (int i = 0; list && i < pr.n_list; i++) {
            cJSON *e = cJSON_CreateObject();
            cJSON_AddNumberToObject(e, "id", pr.list[i].id);
            cJSON_AddNumberToObject(e, "vendor_id", pr.list[i].vendor_id);
            cJSON_AddStringToObject(e, "label", pr.list[i].label);
            cJSON_AddItemToArray(list, e);
        }
    }
    return web_json(ctx->req, 200, o);
}

// DELETE /api/pairing (id -1) and /api/pairing/<id>.
static esp_err_t unpair(web_ctx_t *ctx, int id)
{
    const kb_platform_t *p = kb_platform_find(kb_platform_chosen());
    if (!p) {
        return web_error(ctx->req, 409, "no_platform");
    }
    int removed = 0;
    bool restarts = false;
    esp_err_t err = p->unpair ? p->unpair(id, &removed, &restarts) : ESP_ERR_NOT_SUPPORTED;
    if (err == ESP_ERR_NOT_FOUND) {
        return web_error(ctx->req, 404, "not_found");
    }
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return web_error(ctx->req, 409, "unsupported");
    }
    if (err != ESP_OK) {
        return web_error(ctx->req, 503, "not_ready");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "removed", removed);
    cJSON_AddBoolToObject(o, "restart", restarts);
    return web_json(ctx->req, 200, o);
}

static esp_err_t delete_pairing(web_ctx_t *ctx)
{
    return unpair(ctx, -1);
}

static esp_err_t pairing_path(web_ctx_t *ctx)
{
    const char *s = ctx->path + 8;
    char *end = NULL;
    long id = strtol(s, &end, 10);
    if (!isdigit((unsigned char)s[0]) || *end || id > 254) {
        return web_error(ctx->req, 404, "not_found");
    }
    if (ctx->req->method != HTTP_DELETE) {
        return web_error(ctx->req, 405, "bad_method");
    }
    return unpair(ctx, (int)id);
}

static esp_err_t put_setup_screen(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const char *screen = kb_json_str(b, "screen", NULL);
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (screen && strlen(screen) < 16) {
        err = kb_settings_set_str("setup", "screen", screen);
    }
    cJSON_Delete(b);
    return err == ESP_OK ? ok(ctx, 200) : bad(ctx);
}

esp_err_t web_finish_setup(const char *why)
{
    if (auth_admin() == WEB_ADMIN_UNSET) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_settings_load_obj("setup");
    if (!doc) {
        return ESP_FAIL;
    }
    kb_json_set_bool(doc, "done", true);
    esp_err_t err = kb_settings_save("setup", doc);
    cJSON_Delete(doc);
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "Setup finished (%s)", why);
    kb_net_setup_done();
    kb_net_hotspot_stop_after(300);
    return ESP_OK;
}

static esp_err_t post_setup_finish(web_ctx_t *ctx)
{
    esp_err_t err = web_finish_setup("by the page");
    if (err == ESP_ERR_INVALID_STATE) {
        return web_error(ctx->req, 409, "no_password");
    }
    return err == ESP_OK ? ok(ctx, 200) : web_error(ctx->req, 500, "storage");
}

// ---- Admin ---------------------------------------------------------------------------

static esp_err_t post_admin_password(web_ctx_t *ctx)
{
    if (auth_admin_set()) {
        return web_error(ctx->req, 409, "password_set");
    }
    // During setup the hotspot is open to anyone in range, so the password
    // is created on the home network. After setup (a button-hold reset) it
    // may be set from either side.
    if (ctx->setup && ctx->hotspot) {
        return web_error(ctx->req, 403, "home_network_only");
    }
    cJSON *b = web_read_json(ctx->req);
    const char *pw = kb_json_str(b, "password", NULL);
    if (!pw || utf8_chars(pw) < 8 || strlen(pw) > 128) {
        cJSON_Delete(b);
        return bad(ctx);
    }
    esp_err_t err = auth_set_password(pw);
    cJSON_Delete(b);
    if (err != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    ESP_LOGI(TAG, "Admin password set");
    auth_new_session(ctx, false);
    return ok(ctx, 200);
}

static esp_err_t post_admin_decline(web_ctx_t *ctx)
{
    if (auth_admin_set()) {
        return web_error(ctx->req, 409, "password_set");
    }
    // Without a password, home-network requests count as signed in; one
    // made over the hotspot would hand that to anyone in range.
    if (ctx->hotspot) {
        return web_error(ctx->req, 403, "home_network_only");
    }
    if (auth_decline() != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    ESP_LOGW(TAG, "Going without an admin password");
    auth_end_all();
    return ok(ctx, 200);
}

static esp_err_t too_many(web_ctx_t *ctx, int secs)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", "too_many_attempts");
    cJSON_AddNumberToObject(o, "retry_s", secs);
    return web_json(ctx->req, 429, o);
}

// Removing the password, from Name & Network: the bridge then goes
// without one, as if it had been declined in setup. It asks for the
// password again, as Erase All Settings does.
static esp_err_t delete_admin_password(web_ctx_t *ctx)
{
    if (!auth_admin_set()) {
        return web_error(ctx->req, 409, "no_password");
    }
    if (ctx->hotspot) {
        return web_error(ctx->req, 403, "home_network_only");
    }
    int locked = auth_locked_s(ctx->client_ip);
    if (locked) {
        return too_many(ctx, locked);
    }
    cJSON *b = web_read_json(ctx->req);
    const char *pw = kb_json_str(b, "password", NULL);
    bool good = pw && auth_check_password(pw);
    cJSON_Delete(b);
    if (!good) {
        auth_failed(ctx->client_ip);
        ESP_LOGW(TAG, "Removing the admin password: wrong password");
        locked = auth_locked_s(ctx->client_ip);
        return locked ? too_many(ctx, locked) : web_error(ctx->req, 403, "wrong_password");
    }
    auth_succeeded(ctx->client_ip);
    if (auth_decline() != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    ESP_LOGW(TAG, "Admin password removed");
    auth_end_all();
    return ok(ctx, 200);
}

static esp_err_t post_login(web_ctx_t *ctx)
{
    int locked = auth_locked_s(ctx->client_ip);
    if (locked) {
        return too_many(ctx, locked);
    }
    cJSON *b = web_read_json(ctx->req);
    const char *pw = kb_json_str(b, "password", NULL);
    bool good = pw && auth_check_password(pw);
    bool stay = kb_json_bool(b, "stay", false);
    cJSON_Delete(b);
    if (!good) {
        auth_failed(ctx->client_ip);
        ESP_LOGW(TAG, "Wrong admin password");
        locked = auth_locked_s(ctx->client_ip);
        return locked ? too_many(ctx, locked) : web_error(ctx->req, 403, "wrong_password");
    }
    auth_succeeded(ctx->client_ip);
    stay = auth_new_session(ctx, stay) && stay;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "stay", stay);
    return web_json(ctx->req, 200, o);
}

static esp_err_t post_logout(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    bool all = kb_json_bool(b, "all", false);
    cJSON_Delete(b);
    if (all && !ctx->session) {
        return web_error(ctx->req, 401, "login_required");
    }
    esp_err_t err = all ? auth_end_all() : ESP_OK;
    if (err != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    if (all) {
        ESP_LOGW(TAG, "Every device signed out");
    }
    auth_end_session(ctx);
    return ok(ctx, 200);
}

// ---- Status --------------------------------------------------------------------------

static esp_err_t get_status(web_ctx_t *ctx)
{
    // Sent one unit at a time, so the reply never holds every unit's JSON
    // at once: the page asks for it often.
    httpd_req_t *req = ctx->req;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = web_json_part(req, "{\"bridge\":", json_bridge_status(), ",\"units\":[");
    kb_unit_info_t *u = malloc(sizeof(*u));
    bool first = true;
    for (int i = 0; err == ESP_OK && u && i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u)) {
            err = web_json_part(req, first ? NULL : ",", json_unit_summary(u), NULL);
            first = false;
        }
    }
    free(u);
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, "]}", HTTPD_RESP_USE_STRLEN);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static esp_err_t get_bridge(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, json_bridge_info());
}

static esp_err_t get_bridge_debug(web_ctx_t *ctx)
{
    char *t = text_bridge_debug();
    esp_err_t err = web_text(ctx->req, t);
    free(t);
    return err;
}

static esp_err_t post_restart(web_ctx_t *ctx)
{
    restart_later("restart");
    return ok(ctx, 202);
}

// ---- Logs ---------------------------------------------------------------------------
// Sent newest first in batches. The log is read under its lock, so each
// batch is copied out before it goes on the wire.

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    uint32_t before; // only lines older than this
    uint32_t after;  // and newer than this
    uint32_t last;
    int n;
} log_batch_t;

static bool log_collect(const kb_log_line_t *line, void *arg)
{
    log_batch_t *b = arg;
    if (line->seq >= b->before) {
        return true;
    }
    if (line->seq <= b->after) {
        return false;
    }
    char t[9];
    kb_log_format_time(line, t);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "seq", line->seq);
    cJSON_AddStringToObject(o, "t", t);
    char lv[2] = {line->level, 0};
    cJSON_AddStringToObject(o, "lv", lv);
    cJSON_AddStringToObject(o, "tag", line->tag);
    cJSON_AddStringToObject(o, "msg", line->msg);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!s) {
        return false;
    }
    size_t l = strlen(s);
    if (b->len + l + 2 > b->cap) {
        free(s);
        return false;
    }
    if (b->len || b->n) {
        b->buf[b->len++] = ',';
    }
    memcpy(b->buf + b->len, s, l);
    b->len += l;
    free(s);
    b->last = line->seq;
    b->n++;
    return true;
}

esp_err_t api_logs(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    log_batch_t b = {.cap = 4096, .before = UINT32_MAX};
    char query[32], after[12];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "after", after, sizeof(after)) == ESP_OK) {
        b.after = strtoul(after, NULL, 10);
        if (b.after > kb_log_last_seq()) {
            b.after = 0; // the bridge restarted since, and the numbers with it
        }
    }
    b.buf = malloc(b.cap);
    if (!b.buf) {
        return web_error(req, 503, "no_memory");
    }
    esp_err_t err = httpd_resp_send_chunk(req, "{\"lines\":[", HTTPD_RESP_USE_STRLEN);
    int total = 0;
    while (err == ESP_OK) {
        b.len = 0;
        b.n = total;
        int before_n = b.n;
        kb_log_foreach_newest(log_collect, &b);
        if (b.n == before_n) {
            break;
        }
        total = b.n;
        b.before = b.last;
        err = httpd_resp_send_chunk(req, b.buf, b.len);
    }
    free(b.buf);
    if (err == ESP_OK) {
        char end[24];
        int n = snprintf(end, sizeof(end), "],\"seq\":%lu}", (unsigned long)kb_log_last_seq());
        err = httpd_resp_send_chunk(req, end, n);
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static esp_err_t get_logs(web_ctx_t *ctx)
{
    return api_logs(ctx->req);
}

// ---- MQTT ------------------------------------------------------------------------------

static esp_err_t get_mqtt(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_mqtt_config_json());
}

static esp_err_t put_mqtt(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    if (!b) {
        return bad(ctx);
    }
    char why[32] = "bad_request";
    esp_err_t err = kb_mqtt_config_put(b, why, sizeof(why));
    cJSON_Delete(b);
    if (err == ESP_OK) {
        return ok(ctx, 202);
    }
    int status = strcmp(why, "storage") == 0      ? 500
                 : strcmp(why, "needs_full") == 0 ? 409
                 : strcmp(why, "connection_limit") == 0 ? 409
                 : strcmp(why, "no_memory") == 0  ? 503
                                                  : 400;
    return web_error(ctx->req, status, why);
}

// ---- Firmware ------------------------------------------------------------------------

static esp_err_t get_firmware(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_ota_firmware_json());
}

// The update channel; answers with the firmware state, whose source
// follows the channel.
static esp_err_t put_firmware_channel(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(b, "channel");
    esp_err_t err = kb_ota_set_channel(cJSON_IsString(c) ? c->valuestring : NULL);
    cJSON_Delete(b);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return web_error(ctx->req, 400, "bad_channel");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return web_error(ctx->req, 409, "busy");
    }
    if (err != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    return web_json(ctx->req, 200, kb_ota_firmware_json());
}

// {"signed_only"}: Official Versions Only.
static esp_err_t put_firmware(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *on = cJSON_GetObjectItemCaseSensitive(b, "signed_only");
    const bool given = cJSON_IsBool(on), want = cJSON_IsTrue(on);
    cJSON_Delete(b);
    if (!given) {
        return web_error(ctx->req, 400, "bad_request");
    }
    esp_err_t err = kb_ota_set_signed_only(want);
    if (err == ESP_ERR_INVALID_STATE) {
        return web_error(ctx->req, 409, "busy");
    }
    if (err != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    return web_json(ctx->req, 200, kb_ota_firmware_json());
}

static esp_err_t post_firmware_check(web_ctx_t *ctx)
{
    cJSON *result = NULL;
    if (kb_ota_check(&result) != ESP_OK) {
        cJSON_Delete(result);
        return web_error(ctx->req, 502, "check_failed");
    }
    return web_json(ctx->req, 200, result);
}

// ---- Usage statistics --------------------------------------------------------

static esp_err_t get_usage(web_ctx_t *ctx)
{
    if (ctx->hotspot) {
        return web_error(ctx->req, 403, "home_network_only");
    }
    cJSON *o = kb_usage_json();
    return o ? web_json(ctx->req, 200, o) : web_error(ctx->req, 404, "not_found");
}

// {"share": true|false}, or {"seen": true} once the page has asked.
static esp_err_t put_usage(web_ctx_t *ctx)
{
    if (ctx->hotspot) {
        return web_error(ctx->req, 403, "home_network_only");
    }
    cJSON *b = web_read_json(ctx->req);
    const cJSON *share = cJSON_GetObjectItemCaseSensitive(b, "share");
    const bool seen = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(b, "seen"));
    const int want = cJSON_IsBool(share) ? cJSON_IsTrue(share) : -1;
    const bool good = share ? want >= 0 : seen;
    cJSON_Delete(b);
    if (!good) {
        return bad(ctx);
    }
    const esp_err_t err = kb_usage_set(want, seen);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return web_error(ctx->req, 404, "not_found");
    }
    return err == ESP_OK ? get_usage(ctx) : web_error(ctx->req, 500, "storage");
}

// {"version"}, optional: the release whose notes the page showed.
static esp_err_t post_firmware_install(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(b, "version");
    esp_err_t err = kb_ota_install_latest(cJSON_IsString(v) ? v->valuestring : NULL);
    cJSON_Delete(b);
    if (err == ESP_ERR_INVALID_STATE) {
        return web_error(ctx->req, 409, "busy");
    }
    if (err == ESP_ERR_INVALID_VERSION) {
        return web_error(ctx->req, 409, "changed");
    }
    return err == ESP_OK ? ok(ctx, 202) : web_error(ctx->req, 502, "check_failed");
}

static esp_err_t upload_error(web_ctx_t *ctx, const char *why)
{
    // "wrong_chip ESP32-S3" carries the image's chip, "wrong_build 4MB" its flash size.
    char code[24];
    const char *space = strchr(why, ' ');
    size_t n = space ? (size_t)(space - why) : strlen(why);
    if (n >= sizeof(code)) {
        n = sizeof(code) - 1;
    }
    memcpy(code, why, n);
    code[n] = '\0';
    if (!code[0]) {
        strlcpy(code, "not_firmware", sizeof(code));
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", code);
    if (!strcmp(code, "wrong_chip")) {
        cJSON_AddStringToObject(o, "image_chip", space ? space + 1 : "unknown");
        cJSON_AddStringToObject(o, "chip", kb_ota_chip_name());
    } else if (!strcmp(code, "wrong_build")) {
        // "wrong_build 4MB": the flash size the image was built for.
        cJSON_AddStringToObject(o, "image_flash", space ? space + 1 : "unknown");
        cJSON_AddStringToObject(o, "flash", CONFIG_ESPTOOLPY_FLASHSIZE);
    }
    return web_json(ctx->req, strcmp(code, "busy") == 0 ? 409 : 400, o);
}

static esp_err_t post_firmware_upload(web_ctx_t *ctx)
{
    httpd_req_t *req = ctx->req;
    char why[48] = "";
    if (req->content_len == 0) {
        return upload_error(ctx, "not_firmware");
    }
    if (kb_ota_upload_begin(req->content_len, why, sizeof(why)) != ESP_OK) {
        return upload_error(ctx, why);
    }
    char *buf = malloc(4096);
    if (!buf) {
        kb_ota_upload_abort();
        return web_error(req, 503, "no_memory");
    }
    size_t left = req->content_len;
    int timeouts = 0;
    esp_err_t err = ESP_OK;
    while (left > 0) {
        int r = httpd_req_recv(req, buf, left < 4096 ? left : 4096);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) {
            continue;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            strlcpy(why, "upload_failed", sizeof(why));
            break;
        }
        timeouts = 0;
        err = kb_ota_upload_write(buf, (size_t)r, why, sizeof(why));
        if (err != ESP_OK) {
            break;
        }
        left -= (size_t)r;
    }
    free(buf);
    if (err != ESP_OK) {
        kb_ota_upload_abort();
        return upload_error(ctx, why);
    }
    if (kb_ota_upload_end(why, sizeof(why)) != ESP_OK) {
        return upload_error(ctx, why);
    }
    return ok(ctx, 200);
}

// ---- Network and time zone ---------------------------------------------------------------

static esp_err_t get_network(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_net_network_json());
}

static esp_err_t put_network(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    if (!b) {
        return bad(ctx);
    }
    const cJSON *host = cJSON_GetObjectItemCaseSensitive(b, "hostname");
    const cJSON *v4 = cJSON_GetObjectItemCaseSensitive(b, "ipv4");
    esp_err_t res = ESP_OK;
    // Both are checked before either changes.
    if (host && !cJSON_IsNull(host) && !(cJSON_IsString(host) && kb_net_hostname_valid(host->valuestring))) {
        res = web_error(ctx->req, 400, "bad_hostname");
    } else if (v4 && !cJSON_IsObject(v4)) {
        res = bad(ctx);
    } else {
        esp_err_t err = v4 ? kb_net_set_ipv4(v4) : ESP_OK;
        if (err == ESP_OK && host) {
            err = kb_net_set_hostname(cJSON_IsString(host) ? host->valuestring : NULL);
        }
        if (err == ESP_ERR_INVALID_ARG) {
            res = web_error(ctx->req, 400, "bad_address");
        } else if (err != ESP_OK) {
            res = web_error(ctx->req, 500, "storage");
        } else {
            res = web_json(ctx->req, 200, kb_net_network_json());
        }
    }
    cJSON_Delete(b);
    return res;
}

static esp_err_t get_timezone(web_ctx_t *ctx)
{
    return web_json(ctx->req, 200, kb_net_timezone_json());
}

static esp_err_t put_timezone(web_ctx_t *ctx)
{
    cJSON *b = web_read_json(ctx->req);
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(b, "auto");
    esp_err_t err = !cJSON_IsBool(a) ? ESP_ERR_INVALID_ARG
                                     : kb_net_set_timezone(cJSON_IsTrue(a), kb_json_str(b, "name", ""),
                                                           kb_json_str(b, "rule", NULL));
    cJSON_Delete(b);
    if (err == ESP_ERR_INVALID_ARG) {
        return bad(ctx);
    }
    return err == ESP_OK ? web_json(ctx->req, 200, kb_net_timezone_json()) : web_error(ctx->req, 500, "storage");
}

// ---- Erase all settings -------------------------------------------------------------------

static void erase_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500)); // the reply goes out first
    ESP_LOGW("boot", "Erasing every setting");
    esp_err_t err = kb_settings_erase_all();
    if (err != ESP_OK) {
        ESP_LOGE("boot", "Erasing the settings failed: %s", esp_err_to_name(err));
    }
    esp_restart();
}

static esp_err_t post_factory_reset(web_ctx_t *ctx)
{
    int locked = auth_locked_s(ctx->client_ip);
    if (locked) {
        return too_many(ctx, locked);
    }
    cJSON *b = web_read_json(ctx->req);
    const char *id = kb_json_str(b, "bridge_id", "");
    const char *pw = kb_json_str(b, "password", NULL);
    esp_err_t res = ESP_OK;
    if (strcasecmp(id, kb_net_bridge_id()) != 0) {
        res = web_error(ctx->req, 400, "bad_confirm");
    } else if (auth_admin_set() && !(pw && auth_check_password(pw))) {
        auth_failed(ctx->client_ip);
        ESP_LOGW(TAG, "Erase all settings: wrong admin password");
        locked = auth_locked_s(ctx->client_ip);
        res = locked ? too_many(ctx, locked) : web_error(ctx->req, 403, "wrong_password");
    } else {
        auth_succeeded(ctx->client_ip);
        // Before the task exists: this may write the "admin" document, which
        // must not come back once everything was erased.
        auth_end_all();
        if (xTaskCreate(erase_task, "kb_erase", 3072, NULL, 5, NULL) != pdPASS) {
            res = web_error(ctx->req, 503, "no_memory");
        } else {
            ESP_LOGW(TAG, "Every setting will be erased");
            res = ok(ctx, 202);
        }
    }
    cJSON_Delete(b);
    return res;
}

// ---- Backup and restore ------------------------------------------------------------------

static esp_err_t post_backup(web_ctx_t *ctx)
{
    int locked = auth_locked_s(ctx->client_ip);
    if (locked) {
        return too_many(ctx, locked);
    }
    cJSON *b = web_read_json(ctx->req);
    const char *pw = kb_json_str(b, "password", NULL);
    // Without a password, the session is all a backup needs.
    bool good = !auth_admin_set() || (pw && auth_check_password(pw));
    cJSON_Delete(b);
    if (!good) {
        auth_failed(ctx->client_ip);
        return web_error(ctx->req, 403, "wrong_password");
    }
    auth_succeeded(ctx->client_ip);
    time_t now = time(NULL);
    size_t len = 0;
    char *text = kb_settings_backup(kb_net_bridge_id(), kb_ota_version(), kb_net_time_synced() ? (int64_t)now : 0, &len);
    if (!text) {
        return web_error(ctx->req, 503, "no_memory");
    }
    char id[5];
    strlcpy(id, kb_net_bridge_id(), sizeof(id));
    for (char *p = id; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    static char disp[96];
    if (kb_net_time_synced()) {
        struct tm tm;
        localtime_r(&now, &tm);
        snprintf(disp, sizeof(disp), "attachment; filename=\"kazebridge32-%s-%04d-%02d-%02d.json\"", id,
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    } else {
        snprintf(disp, sizeof(disp), "attachment; filename=\"kazebridge32-%s.json\"", id);
    }
    ESP_LOGI(TAG, "Settings backup downloaded");
    httpd_resp_set_type(ctx->req, "application/json");
    httpd_resp_set_hdr(ctx->req, "Content-Disposition", disp);
    httpd_resp_set_hdr(ctx->req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(ctx->req, text, (ssize_t)len);
    memset(text, 0, len);
    free(text);
    return err;
}

static esp_err_t post_restore_check(web_ctx_t *ctx)
{
    size_t len = 0;
    char *text = web_read_body(ctx->req, WEB_MAX_BACKUP, &len);
    if (!text) {
        return web_error(ctx->req, 400, "not_a_backup");
    }
    cJSON *summary = NULL;
    esp_err_t err = kb_settings_restore_check(text, len, kb_net_bridge_id(), kb_ota_version(), &summary);
    memset(text, 0, len);
    free(text);
    if (err != ESP_OK) {
        cJSON_Delete(summary);
        return web_error(ctx->req, 400, "not_a_backup");
    }
    return web_json(ctx->req, 200, summary);
}

static esp_err_t post_restore(web_ctx_t *ctx)
{
    size_t len = 0;
    char *text = web_read_body(ctx->req, WEB_MAX_BACKUP, &len);
    if (!text) {
        return web_error(ctx->req, 400, "not_a_backup");
    }
    cJSON *summary = NULL;
    esp_err_t err = kb_settings_restore_check(text, len, kb_net_bridge_id(), kb_ota_version(), &summary);
    bool same = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(summary, "same_bridge"));
    cJSON_Delete(summary);
    // Another bridge's name and static address would clash with that
    // bridge's own: this one keeps its own (settings-page.md#settings-backup).
    cJSON *mine = same ? NULL : kb_settings_load("net");
    if (err == ESP_OK) {
        err = kb_settings_restore(text, len);
    } else {
        err = ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_OK && !same) {
        cJSON *net = kb_settings_load_obj("net");
        static const char *const keep[] = {"host", "ipv4"};
        for (int i = 0; net && i < 2; i++) {
            const cJSON *v = cJSON_GetObjectItemCaseSensitive(mine, keep[i]);
            if (v) {
                kb_json_set_item(net, keep[i], cJSON_Duplicate(v, true));
            } else {
                cJSON_DeleteItemFromObjectCaseSensitive(net, keep[i]);
            }
        }
        if (net) {
            kb_settings_save("net", net);
        }
        cJSON_Delete(net);
    }
    cJSON_Delete(mine);
    memset(text, 0, len);
    free(text);
    if (err == ESP_ERR_INVALID_ARG) {
        return web_error(ctx->req, 400, "not_a_backup");
    }
    if (err != ESP_OK) {
        return web_error(ctx->req, 500, "storage");
    }
    ESP_LOGI(TAG, "Settings restored from a backup");
    auth_end_all();
    restart_later("restore");
    return ok(ctx, 202);
}

// ---- Dispatch ------------------------------------------------------------------------------

typedef struct {
    int method;
    const char *path;
    access_t access;
    handler_t fn;
} route_t;

static const route_t ROUTES[] = {
    {HTTP_GET, "info", ACC_OPEN, get_info},
    {HTTP_GET, "reach", ACC_OPEN, get_reach},
    {HTTP_GET, "lang", ACC_OPEN, get_lang},
    {HTTP_PUT, "lang", ACC_SETUP_OPEN, put_lang},
    {HTTP_PUT, "time", ACC_SETUP_OPEN, put_time},
    {HTTP_POST, "wifi/scan", ACC_WIFI, post_wifi_scan},
    {HTTP_GET, "wifi/scan", ACC_WIFI, get_wifi_scan},
    {HTTP_POST, "wifi/connect", ACC_WIFI, post_wifi_connect},
    {HTTP_GET, "wifi/status", ACC_WIFI, get_wifi_status},
    {HTTP_POST, "units/discover", ACC_SETUP_SESSION, post_discover},
    {HTTP_GET, "units/discovered", ACC_SETUP_SESSION, get_discovered},
    {HTTP_POST, "units/probe", ACC_SETUP_SESSION, post_probe},
    {HTTP_PUT, "units", ACC_SETUP_SESSION, put_units},
    {HTTP_PUT, "platform", ACC_SETUP_SESSION, put_platform},
    {HTTP_POST, "platform/start", ACC_SETUP_SESSION, post_platform_start},
    {HTTP_GET, "pairing", ACC_SETUP_SESSION, get_pairing},
    {HTTP_DELETE, "pairing", ACC_SESSION, delete_pairing},
    {HTTP_PUT, "setup/screen", ACC_SETUP_ONLY, put_setup_screen},
    {HTTP_POST, "setup/finish", ACC_SETUP_ONLY, post_setup_finish},
    {HTTP_POST, "admin/password", ACC_OPEN, post_admin_password},
    {HTTP_POST, "admin/decline", ACC_OPEN, post_admin_decline},
    {HTTP_DELETE, "admin/password", ACC_SESSION, delete_admin_password},
    {HTTP_POST, "login", ACC_OPEN, post_login},
    {HTTP_POST, "logout", ACC_OPEN, post_logout},
    {HTTP_GET, "status", ACC_SESSION, get_status},
    {HTTP_GET, "bridge", ACC_SESSION, get_bridge},
    {HTTP_GET, "bridge/debug", ACC_SESSION, get_bridge_debug},
    {HTTP_POST, "restart", ACC_SESSION, post_restart},
    {HTTP_GET, "logs", ACC_SESSION, get_logs},
    {HTTP_GET, "mqtt", ACC_SESSION, get_mqtt},
    {HTTP_PUT, "mqtt", ACC_SESSION, put_mqtt},
    {HTTP_GET, "firmware", ACC_SESSION, get_firmware},
    {HTTP_PUT, "firmware", ACC_SESSION, put_firmware},
    {HTTP_PUT, "firmware/channel", ACC_SESSION, put_firmware_channel},
    {HTTP_POST, "firmware/check", ACC_SESSION, post_firmware_check},
    {HTTP_POST, "firmware/install", ACC_SESSION, post_firmware_install},
    {HTTP_POST, "firmware/upload", ACC_SESSION, post_firmware_upload},
    {HTTP_GET, "usage", ACC_SESSION, get_usage},
    {HTTP_PUT, "usage", ACC_SESSION, put_usage},
    {HTTP_POST, "backup", ACC_SESSION, post_backup},
    {HTTP_POST, "restore/check", ACC_SESSION, post_restore_check},
    {HTTP_POST, "restore", ACC_SESSION, post_restore},
    {HTTP_POST, "factory-reset", ACC_SESSION, post_factory_reset},
    {HTTP_GET, "network", ACC_SESSION, get_network},
    {HTTP_PUT, "network", ACC_SESSION, put_network},
    {HTTP_GET, "timezone", ACC_SESSION, get_timezone},
    {HTTP_PUT, "timezone", ACC_SESSION, put_timezone},
};

static esp_err_t check_access(web_ctx_t *ctx, access_t a)
{
    switch (a) {
    case ACC_OPEN:
        return ESP_OK;
    case ACC_SESSION:
        if (!ctx->session) {
            web_error(ctx->req, 401, "login_required");
            return ESP_FAIL;
        }
        return ESP_OK;
    case ACC_SETUP_OPEN:
        if (!ctx->setup && !ctx->session) {
            web_error(ctx->req, 401, "login_required");
            return ESP_FAIL;
        }
        return ESP_OK;
    case ACC_SETUP_SESSION:
        if (!ctx->session) {
            web_error(ctx->req, 401, "login_required");
            return ESP_FAIL;
        }
        return ESP_OK;
    case ACC_SETUP_ONLY:
        if (!ctx->setup) {
            web_error(ctx->req, 403, "setup_finished");
            return ESP_FAIL;
        }
        if (!ctx->hotspot && !ctx->session) {
            web_error(ctx->req, 401, "login_required");
            return ESP_FAIL;
        }
        return ESP_OK;
    case ACC_WIFI:
        // Change Network after setup runs from the settings pages, on
        // either side.
        if (ctx->setup && !ctx->hotspot) {
            web_error(ctx->req, 403, "hotspot_only");
            return ESP_FAIL;
        }
        if (!ctx->setup && !ctx->session) {
            web_error(ctx->req, 401, "login_required");
            return ESP_FAIL;
        }
        return ESP_OK;
    }
    return ESP_FAIL;
}

esp_err_t api_dispatch(web_ctx_t *ctx)
{
    bool path_known = false;
    for (size_t i = 0; i < sizeof(ROUTES) / sizeof(ROUTES[0]); i++) {
        const route_t *r = &ROUTES[i];
        if (strcmp(r->path, ctx->path) != 0) {
            continue;
        }
        path_known = true;
        if (r->method != ctx->req->method) {
            continue;
        }
        if (check_access(ctx, r->access) != ESP_OK) {
            return ESP_OK;
        }
        return r->fn(ctx);
    }
    if (path_known) {
        return web_error(ctx->req, 405, "bad_method");
    }
    if (!strncmp(ctx->path, "units/", 6) && ctx->path[6]) {
        // Checking a candidate's key is part of setup; everything else on a
        // unit needs a session.
        const char *slash = strrchr(ctx->path + 6, '/');
        bool credential = slash && !strcmp(slash + 1, "credential");
        if (check_access(ctx, credential ? ACC_SETUP_SESSION : ACC_SESSION) != ESP_OK) {
            return ESP_OK;
        }
        return units_path(ctx);
    }
    if (!strncmp(ctx->path, "pairing/", 8) && ctx->path[8]) {
        if (check_access(ctx, ACC_SESSION) != ESP_OK) {
            return ESP_OK;
        }
        return pairing_path(ctx);
    }
    if (!strncmp(ctx->path, "accounts/", 9) && ctx->path[9]) {
        if (check_access(ctx, ACC_SETUP_SESSION) != ESP_OK) {
            return ESP_OK;
        }
        return accounts_path(ctx);
    }
    return web_error(ctx->req, 404, "not_found");
}
