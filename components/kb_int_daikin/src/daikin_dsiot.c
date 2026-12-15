// SPDX-License-Identifier: GPL-3.0-or-later
//
// dsiot units: JSON over POST /dsiot/multireq.
//
// Replies are read in place (daikin_json) from the session's bounded
// buffer; nothing builds a JSON tree. A status poll asks for values only;
// the metadata (accepted modes, setpoint ranges, swing support, power
// step) comes with the unfiltered resources, read once and refreshed
// rarely, one unit at a time across the bridge.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daikin_dsiot_codec.h"
#include "daikin_json.h"
#include "daikin_kv.h"
#include "daikin_priv.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define INFO_EVERY 60          // polls between two adapter info reads
#define MD_EVERY 720           // polls between two metadata reads
#define RATE_LIMIT_WAIT_MS 2000
#define WRITE_JSON_MAX 1024

typedef struct {
    dsiot_status_t st;
    dsiot_info_t info;
    dsiot_md_t md;
    bool have_info;
    bool md_indoor_done;       // read, or given up on (too large)
    bool md_outdoor_done;
    uint32_t info_age;
    uint32_t md_age;
} dk_dsiot_t;

// The metadata replies are the large ones: one at a time on the bridge.
static SemaphoreHandle_t s_big;
static portMUX_TYPE s_big_mux = portMUX_INITIALIZER_UNLOCKED;

static bool big_take(void)
{
    if (!s_big) {
        SemaphoreHandle_t m = xSemaphoreCreateMutex();
        if (!m) {
            return false;
        }
        taskENTER_CRITICAL(&s_big_mux);
        if (!s_big) {
            s_big = m;
            m = NULL;
        }
        taskEXIT_CRITICAL(&s_big_mux);
        if (m) {
            vSemaphoreDelete(m);
        }
    }
    return xSemaphoreTake(s_big, 0) == pdTRUE;
}

static dk_dsiot_t *state_of(dk_unit_t *u)
{
    if (!u->p) {
        dk_dsiot_t *d = calloc(1, sizeof(*d));
        if (!d) {
            return NULL;
        }
        dsiot_status_init(&d->st);
        dsiot_info_init(&d->info);
        dsiot_md_init(&d->md);
        u->p = d;
    }
    return u->p;
}

void dk_dsiot_free(dk_unit_t *u)
{
    free(u->p);
    u->p = NULL;
}

// POST with the one retry a rate-limited controller gets.
static esp_err_t post(dk_http_t *h, const char *body, const char *what, dk_reply_t *r, char *err, size_t n)
{
    esp_err_t e = dk_http_request(h, DSIOT_PATH, body, what, r, err, n);
    if (e == ESP_OK && r->status == 429) {
        vTaskDelay(pdMS_TO_TICKS(RATE_LIMIT_WAIT_MS));
        e = dk_http_request(h, DSIOT_PATH, body, what, r, err, n);
        if (e == ESP_OK && r->status == 429) {
            snprintf(err, n, "HTTP 429, retried after 2 s");
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (e == ESP_OK && r->status != 200) {
        snprintf(err, n, "HTTP %d", r->status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return e;
}

esp_err_t dk_dsiot_ident(dk_http_t *h, dk_ident_t *out, bool *rate_limited)
{
    memset(out, 0, sizeof(*out));
    *rate_limited = false;
    dk_reply_t r;
    char err[KB_ERR_LEN];
    esp_err_t e = dk_http_request(h, DSIOT_PATH, DSIOT_REQ_IDENT, NULL, &r, err, sizeof(err));
    if (e != ESP_OK) {
        return e;
    }
    if (r.status == 429) {
        *rate_limited = true;
        return ESP_OK;
    }
    if (r.status != 200) {
        return ESP_ERR_NOT_FOUND;
    }
    dsiot_info_t info;
    dsiot_info_init(&info);
    if (!dsiot_parse_info(r.body, r.len, &info) || !info.ok) {
        return ESP_ERR_NOT_FOUND;
    }
    memcpy(out->mac, info.mac, sizeof(out->mac));
    dk_utf8_copy(out->name, sizeof(out->name), info.name);
    dk_firmware(info.ver, out->firmware, sizeof(out->firmware));
    return ESP_OK;
}

static esp_err_t read_info(dk_unit_t *u, dk_dsiot_t *d, dk_http_t *h, char *err, size_t n)
{
    dk_reply_t r;
    esp_err_t e = post(h, DSIOT_REQ_INFO, "dsiot info", &r, err, n);
    if (e != ESP_OK) {
        return e;
    }
    dsiot_info_t info;
    dsiot_info_init(&info);
    if (!dsiot_parse_info(r.body, r.len, &info) || !info.ok) {
        snprintf(err, n, "Unreadable adapter info");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!dk_check_mac(u, info.mac)) {
        d->have_info = false;
        return ESP_ERR_INVALID_STATE;
    }
    d->info = info;
    d->have_info = true;
    d->info_age = 0;
    char fw[KB_FW_LEN];
    dk_firmware(info.ver, fw, sizeof(fw));
    kb_unit_set_info(u->unit, NULL, NULL, NULL, fw, NULL);
    return ESP_OK;
}

// One metadata resource. Too large a reply is given up on: the permissive
// defaults stand in for it.
static esp_err_t read_md(dk_unit_t *u, dk_dsiot_t *d, dk_http_t *h, bool outdoor, bool *got, char *err, size_t n)
{
    dk_reply_t r;
    *got = false;
    esp_err_t e = post(h, outdoor ? DSIOT_REQ_MD_OUTDOOR : DSIOT_REQ_MD_INDOOR, outdoor ? "dsiot outdoor" : "dsiot indoor",
                       &r, err, n);
    if (e == ESP_ERR_INVALID_SIZE || (e == ESP_ERR_INVALID_RESPONSE && r.status > 0 && r.status != 429)) {
        // Too large, or refused with an HTTP status: the values come with
        // the status read. Anything else is tried again next poll.
        ESP_LOGI(DK_TAG, "%s: no %s metadata (%s), using defaults", kb_unit_id(u->unit), outdoor ? "outdoor" : "indoor",
                 err);
        err[0] = '\0';
        return ESP_OK;
    }
    if (e != ESP_OK) {
        return e;
    }
    dsiot_parse_md(r.body, r.len, &d->md);
    *got = dsiot_parse_status(r.body, r.len, &d->st);
    return ESP_OK;
}

static esp_err_t read_status(dk_dsiot_t *d, dk_http_t *h, char *err, size_t n)
{
    dk_reply_t r;
    esp_err_t e = post(h, DSIOT_REQ_STATUS, "dsiot status", &r, err, n);
    if (e != ESP_OK) {
        return e;
    }
    dj_t root;
    int rsc = dj_root(r.body, r.len, &root) ? dsiot_rsc(root, DSIOT_FR_INDOOR) : -1;
    if (rsc < 0 || dsiot_rsc_refused(rsc)) {
        snprintf(err, n, rsc < 0 ? "No indoor status" : "Status refused (rsc %d)", rsc);
        return ESP_ERR_INVALID_RESPONSE;
    }
    dsiot_parse_status(r.body, r.len, &d->st);
    if (!d->st.indoor) {
        snprintf(err, n, "No indoor status");
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

esp_err_t dk_dsiot_poll(dk_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    dk_dsiot_t *d = state_of(u);
    dk_http_t *h = d ? dk_session(u, false, false) : NULL;
    if (!h) {
        kb_unit_set_error(u->unit, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    char err[KB_ERR_LEN] = "";
    esp_err_t e = ESP_OK;

    // After a failure the adapter may be another one at the same address:
    // its MAC is checked again.
    if (!d->have_info || u->fails > 0 || ++d->info_age >= INFO_EVERY) {
        e = read_info(u, d, h, err, sizeof(err));
    }
    bool indoor = false, outdoor = false;
    if (e == ESP_OK) {
        if (++d->md_age >= MD_EVERY) {
            d->md_indoor_done = false;
            d->md_outdoor_done = false;
            d->md_age = 0;
        }
        if ((!d->md_indoor_done || !d->md_outdoor_done) && big_take()) {
            if (!d->md_indoor_done) {
                e = read_md(u, d, h, false, &indoor, err, sizeof(err));
                d->md_indoor_done = e == ESP_OK;
            }
            if (e == ESP_OK && !d->md_outdoor_done) {
                e = read_md(u, d, h, true, &outdoor, err, sizeof(err));
                d->md_outdoor_done = e == ESP_OK;
            }
            xSemaphoreGive(s_big);
        }
    }
    // The metadata replies carry the values too.
    if (e == ESP_OK && !(indoor && outdoor && d->st.indoor)) {
        e = read_status(d, h, err, sizeof(err));
    }
    dk_http_free(h);
    if (e != ESP_OK) {
        if (err[0]) {
            kb_unit_set_error(u->unit, "%s", err);
        }
        return e;
    }
    dsiot_fill(&d->st, &d->info, &d->md, state, caps);
    kb_unit_set_info(u->unit, NULL, NULL, NULL, NULL, d->st.model[0] ? d->st.model : d->info.type);
    return ESP_OK;
}

esp_err_t dk_dsiot_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg)
{
    dk_dsiot_t *d = state_of(u);
    dsiot_plan_t *plan = d ? malloc(sizeof(*plan)) : NULL;
    char *json = plan ? malloc(WRITE_JSON_MAX) : NULL;
    dk_http_t *h = json ? dk_session(u, false, false) : NULL;
    if (!h) {
        free(plan);
        free(json);
        kb_unit_set_error(u->unit, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    char err[KB_ERR_LEN] = "";
    esp_err_t e = ESP_OK;
    // Which properties exist decides what is written.
    if (!d->st.indoor) {
        e = read_status(d, h, err, sizeof(err));
    }
    char why[96] = "";
    if (e == ESP_OK && dsiot_plan(&d->st, &d->md, cur, chg, plan, why, sizeof(why)) != 0) {
        snprintf(err, sizeof(err), "%.63s", why);
        e = ESP_ERR_NOT_SUPPORTED;
        why[0] = '\0';
    }
    if (e == ESP_OK && why[0]) {
        ESP_LOGI(DK_TAG, "%s: not sent: %s", kb_unit_id(u->unit), why);
    }
    if (e == ESP_OK) {
        // Switching off goes first, switching on last, so settings never
        // run the unit in the old mode.
        const dsiot_write_t *order[3];
        int n = 0;
        if (plan->power_first && plan->power.n) {
            order[n++] = &plan->power;
        }
        if (plan->settings.n) {
            order[n++] = &plan->settings;
        }
        if (plan->features.n) {
            order[n++] = &plan->features;
        }
        if (!plan->power_first && plan->power.n) {
            order[n++] = &plan->power;
        }
        for (int i = 0; i < n && e == ESP_OK; i++) {
            if (dsiot_write_json(order[i], json, WRITE_JSON_MAX) < 0) {
                snprintf(err, sizeof(err), "Command too long");
                e = ESP_ERR_INVALID_SIZE;
                break;
            }
            dk_reply_t r;
            e = post(h, json, "dsiot write", &r, err, sizeof(err));
            if (e != ESP_OK) {
                break;
            }
            // Each resource written answers with its own rsc; a reply
            // without one counts as accepted, as the reference does.
            dj_t root;
            int rsc = dj_root(r.body, r.len, &root) ? dsiot_rsc(root, DSIOT_FR_INDOOR) : -1;
            if (dsiot_rsc_refused(rsc)) {
                snprintf(err, sizeof(err), "Refused by the unit (rsc %d)", rsc);
                e = ESP_ERR_INVALID_RESPONSE;
                break;
            }
            dsiot_write_commit(&d->st, order[i]);
        }
    }
    dk_http_free(h);
    free(json);
    free(plan);
    if (e != ESP_OK && err[0]) {
        kb_unit_set_error(u->unit, "%s", err);
    }
    return e;
}
