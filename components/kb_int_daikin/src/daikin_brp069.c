// SPDX-License-Identifier: GPL-3.0-or-later
//
// BRP069 family units: GET requests with key=value replies. AirBase puts
// every path under skyfi/; BRP072C speaks the same over HTTPS, after
// registering this bridge's uuid with the adapter key.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daikin_brp069_codec.h"
#include "daikin_kv.h"
#include "daikin_priv.h"
#include "esp_log.h"
#include "esp_timer.h"

#define BASIC_EVERY 120        // polls between two basic_info reads (LED, firmware)
#define QUERY_MAX 512

typedef struct {
    char *text;
    dk_kv_t kv;
    int status;               // of the last answer, 0 when none came
} kvdoc_t;

typedef struct {
    brp_dialect_t d;
    bool tls;                  // BRP072C
    bool registered;
    bool have_static;
    brp_static_t s;
    brp_step_t step;
    bool seen_running;
    brp_learn_t learn;
    uint32_t basic_age;
} dk_brp_t;

// What one poll or command needs, on the heap rather than the unit stack.
typedef struct {
    kvdoc_t ctrl;
    kvdoc_t sensor;
    kvdoc_t basic;
    kvdoc_t model;
    kvdoc_t reply;
    brp_params_t ovr;
    brp_params_t params;
    char query[QUERY_MAX];
    char path[QUERY_MAX + 48];
} scratch_t;

static void scratch_free(scratch_t *s)
{
    if (!s) {
        return;
    }
    free(s->ctrl.text);
    free(s->sensor.text);
    free(s->basic.text);
    free(s->model.text);
    free(s->reply.text);
    free(s);
}

static dk_brp_t *state_of(dk_unit_t *u)
{
    if (!u->p) {
        dk_brp_t *b = calloc(1, sizeof(*b));
        if (!b) {
            return NULL;
        }
        b->d = u->proto == DK_PROTO_AIRBASE ? BRP_AIRBASE : BRP_BRP069;
        b->tls = u->proto == DK_PROTO_BRP072C;
        b->step = u->c.whole ? BRP_STEP_WHOLE : BRP_STEP_UNKNOWN;
        u->p = b;
    }
    return u->p;
}

void dk_brp_free(dk_unit_t *u)
{
    free(u->p);
    u->p = NULL;
}

// GET a resource into `doc`. `query` is never logged.
static esp_err_t get_doc(dk_http_t *h, bool airbase, const char *res, const char *query, char *path, size_t path_cap,
                         kvdoc_t *doc, bool need_ok, char *err, size_t n)
{
    const char *prefix = airbase ? "skyfi/" : "";
    char shown[48];
    snprintf(shown, sizeof(shown), "%s%s", prefix, res);
    int len = snprintf(path, path_cap, "%s%s%s%s", prefix, res, query && query[0] ? "?" : "", query ? query : "");
    if (len < 0 || (size_t)len >= path_cap) {
        snprintf(err, n, "Command too long");
        return ESP_ERR_INVALID_SIZE;
    }
    dk_reply_t r;
    doc->status = 0;
    esp_err_t e = dk_http_request(h, path, NULL, shown, &r, err, n);
    if (e != ESP_OK) {
        return e;
    }
    doc->status = r.status;
    if (r.status != 200) {
        snprintf(err, n, "HTTP %d", r.status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    free(doc->text);
    doc->text = dk_strdup_n(r.body, r.len);
    if (!doc->text) {
        doc->kv.n = 0;
        snprintf(err, n, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    dk_kv_parse(doc->text, ',', &doc->kv);
    if (need_ok && !dk_kv_is(&doc->kv, "ret", "OK")) {
        const char *ret = dk_kv_get(&doc->kv, "ret");
        snprintf(err, n, "Refused by the unit (ret=%s)", ret ? ret : "missing");
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t dk_brp_register(dk_http_t *h, const char *key, char *err, size_t err_len)
{
    char path[64];
    snprintf(path, sizeof(path), "%s?key=", BRP_REGISTER);
    if (!dk_url_encode_append(path, sizeof(path), key)) {
        snprintf(err, err_len, "Key too long");
        return ESP_ERR_INVALID_ARG;
    }
    dk_reply_t r;
    esp_err_t e = dk_http_request(h, path, NULL, BRP_REGISTER, &r, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    if (r.status == 403) {
        snprintf(err, err_len, "Key rejected (HTTP 403)");
        return ESP_ERR_INVALID_ARG;
    }
    if (r.status != 200) {
        snprintf(err, err_len, "HTTP %d", r.status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t dk_brp_ident(dk_http_t *h, bool airbase, int64_t deadline_us, dk_ident_t *out, bool *secure,
                       bool *cloud_only, int *status)
{
    memset(out, 0, sizeof(*out));
    *secure = false;
    *cloud_only = false;
    *status = 0;
    scratch_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    char err[KB_ERR_LEN];
    esp_err_t e = get_doc(h, airbase, BRP_BASIC_INFO, NULL, s->path, sizeof(s->path), &s->basic, true, err, sizeof(err));
    if (e == ESP_OK) {
        const dk_kv_t *kv = &s->basic.kv;
        dk_mac_norm(dk_kv_get(kv, "mac"), out->mac);
        const char *name = dk_kv_get(kv, "name");
        if (name) {
            dk_url_decode(name, out->name, sizeof(out->name));
        }
        dk_firmware(dk_kv_get(kv, "ver"), out->firmware, sizeof(out->firmware));
        *secure = dk_kv_is(kv, "en_secure", "1");
        *cloud_only = dk_cloud_only(dk_kv_get(kv, "protocol"), dk_kv_get(kv, "ver"), dk_kv_get(kv, "en_secure"));
        if (!*secure && !*cloud_only) {
            int64_t left_ms = deadline_us ? (deadline_us - esp_timer_get_time()) / 1000 : INT32_MAX;
            if (left_ms < 300) {
                e = ESP_ERR_TIMEOUT;
            } else {
                if (deadline_us) {
                    dk_http_cap_timeout(h, (uint32_t)left_ms);
                }
                e = get_doc(h, airbase, BRP_CONTROL_INFO, NULL, s->path, sizeof(s->path), &s->ctrl, true, err,
                            sizeof(err));
                *status = s->ctrl.status;
            }
        }
    } else {
        *status = s->basic.status;
    }
    scratch_free(s);
    if (e == ESP_ERR_INVALID_RESPONSE) {
        return ESP_ERR_NOT_FOUND;
    }
    return e;
}

static esp_err_t ensure_registered(dk_unit_t *u, dk_brp_t *b, dk_http_t *h, char *err, size_t n)
{
    if (!b->tls || b->registered) {
        return ESP_OK;
    }
    if (!dk_key_valid(u->c.key)) {
        snprintf(err, n, "Adapter key needed");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = dk_brp_register(h, u->c.key, err, n);
    b->registered = e == ESP_OK;
    return e;
}

static esp_err_t read_static(dk_unit_t *u, dk_brp_t *b, dk_http_t *h, scratch_t *s, char *err, size_t n)
{
    bool airbase = b->d == BRP_AIRBASE;
    esp_err_t e = get_doc(h, airbase, BRP_BASIC_INFO, NULL, s->path, sizeof(s->path), &s->basic, true, err, n);
    if (e != ESP_OK) {
        return e;
    }
    if (!b->have_static) {
        // Optional: older adapters lack it.
        char ignored[KB_ERR_LEN];
        bool model_ok =
            get_doc(h, airbase, BRP_MODEL_INFO, NULL, s->path, sizeof(s->path), &s->model, true, ignored, sizeof(ignored)) ==
            ESP_OK;
        brp_static_from(b->d, &s->basic.kv, model_ok ? &s->model.kv : NULL, &b->s);
    } else {
        // Only what basic_info can change.
        brp_static_t t;
        brp_static_from(b->d, &s->basic.kv, NULL, &t);
        b->s.led_known = t.led_known;
        b->s.led_on = t.led_on;
        memcpy(b->s.firmware, t.firmware, sizeof(t.firmware));
        memcpy(b->s.mac, t.mac, sizeof(t.mac));
    }
    if (!dk_check_mac(u, b->s.mac)) {
        b->have_static = false;
        return ESP_ERR_INVALID_STATE;
    }
    b->have_static = true;
    b->basic_age = 0;
    kb_unit_set_info(u->unit, NULL, NULL, NULL, b->s.firmware[0] ? b->s.firmware : NULL,
                     b->s.model[0] ? b->s.model : NULL);
    return ESP_OK;
}

static void finish(dk_unit_t *u, dk_brp_t *b, dk_http_t *h, scratch_t *s, esp_err_t e, const char *err)
{
    dk_http_free(h);
    scratch_free(s);
    if (e != ESP_OK) {
        // An adapter that rebooted forgets the uuid: register again next time.
        if (b && e != ESP_ERR_NOT_SUPPORTED) {
            b->registered = false;
        }
        if (err && err[0]) {
            kb_unit_set_error(u->unit, "%s", err);
        }
    }
}

esp_err_t dk_brp_poll(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps)
{
    dk_brp_t *b = state_of(u);
    scratch_t *s = b ? calloc(1, sizeof(*s)) : NULL;
    dk_http_t *h = s ? dk_session(u, b->tls, b->tls) : NULL;
    if (!h) {
        finish(u, b, NULL, s, ESP_ERR_NO_MEM, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    bool airbase = b->d == BRP_AIRBASE;
    char err[KB_ERR_LEN] = "";
    esp_err_t e = ensure_registered(u, b, h, err, sizeof(err));
    // After a failure the adapter may be another one at the same address:
    // its MAC is checked again.
    if (e == ESP_OK && (!b->have_static || u->fails > 0 || ++b->basic_age >= BASIC_EVERY)) {
        e = read_static(u, b, h, s, err, sizeof(err));
    }
    if (e == ESP_OK) {
        e = get_doc(h, airbase, BRP_CONTROL_INFO, NULL, s->path, sizeof(s->path), &s->ctrl, true, err, sizeof(err));
    }
    if (e == ESP_OK) {
        e = get_doc(h, airbase, BRP_SENSOR_INFO, NULL, s->path, sizeof(s->path), &s->sensor, true, err, sizeof(err));
    }
    if (e == ESP_OK) {
        // The first read after a setpoint write settles what the unit takes.
        brp_step_t before = b->step;
        b->step = brp_learn(b->d, &b->learn, &s->ctrl.kv, b->step);
        b->learn.pending = false;
        if (b->step == BRP_STEP_WHOLE && before != BRP_STEP_WHOLE) {
            ESP_LOGI(DK_TAG, "%s: the unit takes whole degrees only; setpoints are rounded from now on",
                     kb_unit_id(u->unit));
            dk_cfg_set_bool(u->cfg, "whole", true);
            u->c.whole = true;
            kb_unit_save_cfg(u->unit);
        }
        brp_fill(b->d, &s->ctrl.kv, &s->sensor.kv, &b->s, b->step, &b->seen_running, st, caps);
    }
    finish(u, b, h, s, e, err);
    return e;
}

esp_err_t dk_brp_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg)
{
    (void)cur;
    dk_brp_t *b = state_of(u);
    scratch_t *s = b ? calloc(1, sizeof(*s)) : NULL;
    dk_http_t *h = s ? dk_session(u, b->tls, b->tls) : NULL;
    if (!h) {
        finish(u, b, NULL, s, ESP_ERR_NO_MEM, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    bool airbase = b->d == BRP_AIRBASE;
    char err[KB_ERR_LEN] = "";
    char why[128] = "";
    esp_err_t e = ensure_registered(u, b, h, err, sizeof(err));
    if (e == ESP_OK && !b->have_static) {
        e = read_static(u, b, h, s, err, sizeof(err));
    }
    // set_control_info takes the whole state: start from the unit's own.
    if (e == ESP_OK) {
        e = get_doc(h, airbase, BRP_CONTROL_INFO, NULL, s->path, sizeof(s->path), &s->ctrl, true, err, sizeof(err));
    }
    int n = 0, nf = 0;
    brp_feature_req_t req[4];
    if (e == ESP_OK) {
        n = brp_overrides(b->d, &s->ctrl.kv, &b->s, b->step, chg, &s->ovr, why, sizeof(why));
        nf = brp_feature_requests(&s->ctrl.kv, &b->s, chg, req, why, sizeof(why));
        if (n == 0 && nf == 0) {
            snprintf(err, sizeof(err), "%.63s", why[0] ? why : "Nothing to change");
            e = ESP_ERR_NOT_SUPPORTED;
        } else if (why[0]) {
            ESP_LOGI(DK_TAG, "%s: not sent: %s", kb_unit_id(u->unit), why);
        }
    }
    if (e == ESP_OK && n > 0) {
        if (brp_build(b->d, &s->ctrl.kv, &s->ovr, &s->params) != 0) {
            snprintf(err, sizeof(err), "Control info incomplete, nothing sent");
            e = ESP_ERR_INVALID_RESPONSE;
        } else if (brp_query(&s->params, s->query, sizeof(s->query)) < 0) {
            snprintf(err, sizeof(err), "Command too long");
            e = ESP_ERR_INVALID_SIZE;
        }
        if (e == ESP_OK) {
            e = get_doc(h, airbase, BRP_SET_CONTROL, s->query, s->path, sizeof(s->path), &s->reply, false, err,
                        sizeof(err));
        }
        const char *ret = e == ESP_OK ? dk_kv_get(&s->reply.kv, "ret") : NULL;
        bool retried = false;
        if (e == ESP_OK && ret && strcmp(ret, "PARAM NG") == 0 && brp_may_retry_whole(b->d, &s->ctrl.kv, &s->ovr, b->step)) {
            // Perhaps refused for the half degree. Retry with the whole
            // one, unless another controller changed the unit meanwhile.
            kvdoc_t *fresh = &s->sensor;
            char ignored[KB_ERR_LEN];
            if (get_doc(h, airbase, BRP_CONTROL_INFO, NULL, s->path, sizeof(s->path), fresh, true, ignored,
                        sizeof(ignored)) == ESP_OK &&
                brp_still_same(&s->ctrl.kv, &fresh->kv, &s->params)) {
                brp_round_whole(&s->params);
                if (brp_query(&s->params, s->query, sizeof(s->query)) >= 0) {
                    e = get_doc(h, airbase, BRP_SET_CONTROL, s->query, s->path, sizeof(s->path), &s->reply, false, err,
                                sizeof(err));
                    ret = e == ESP_OK ? dk_kv_get(&s->reply.kv, "ret") : NULL;
                    retried = true;
                }
            }
        }
        if (e == ESP_OK && (!ret || strcmp(ret, "OK") != 0)) {
            snprintf(err, sizeof(err), "Refused by the unit (ret=%s)", ret ? ret : "missing");
            e = ESP_ERR_INVALID_RESPONSE;
        }
        if (e == ESP_OK && brp_params_get(&s->ovr, "stemp")) {
            const char *mode = brp_params_get(&s->params, "mode");
            float t;
            if (mode && dk_parse_num(brp_params_get(&s->params, "stemp"), &t)) {
                b->learn.pending = true;
                snprintf(b->learn.mode, sizeof(b->learn.mode), "%s", mode);
                b->learn.stemp = t;
                b->learn.retried = retried;
            }
        }
    }
    for (int i = 0; e == ESP_OK && i < nf; i++) {
        e = get_doc(h, airbase, req[i].path, req[i].query, s->path, sizeof(s->path), &s->reply, true, err, sizeof(err));
        if (e == ESP_OK && strcmp(req[i].path, BRP_SET_LED) == 0) {
            // basic_info is read rarely: keep its LED state in step.
            b->s.led_on = strcmp(req[i].query, "led=1") == 0;
        }
    }
    finish(u, b, h, s, e, err);
    return e;
}
