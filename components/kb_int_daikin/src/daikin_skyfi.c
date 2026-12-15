// SPDX-License-Identifier: GPL-3.0-or-later
//
// SkyFi units: GET on port 2000 with the password as the first parameter.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "daikin_kv.h"
#include "daikin_priv.h"
#include "daikin_skyfi_codec.h"
#include "esp_log.h"

#define PATH_MAX_LEN 384

typedef struct {
    char *text;
    dk_kv_t kv;
} kvdoc_t;

void dk_skyfi_free(dk_unit_t *u)
{
    free(u->p);
    u->p = NULL;
}

// GET `res` with the password and `query` into `doc`. The log shows the
// resource only.
static esp_err_t get_state(dk_http_t *h, const char *res, const char *pass, const char *query, kvdoc_t *doc,
                           int *status, char *err, size_t n)
{
    *status = 0;
    char *path = malloc(PATH_MAX_LEN);
    if (!path) {
        snprintf(err, n, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    snprintf(path, PATH_MAX_LEN, "%s?", res);
    // The password goes first.
    char *q = path + strlen(path);
    size_t qcap = PATH_MAX_LEN - (size_t)(q - path);
    q[0] = '\0';
    bool ok = dk_query_append(q, qcap, "pass", pass ? pass : "");
    if (ok && query && query[0]) {
        size_t used = strlen(q);
        ok = used + 1 + strlen(query) < qcap;
        if (ok) {
            q[used] = '&';
            strcpy(q + used + 1, query);
        }
    }
    if (!ok) {
        free(path);
        snprintf(err, n, "Command too long");
        return ESP_ERR_INVALID_SIZE;
    }
    dk_reply_t r;
    esp_err_t e = dk_http_request(h, path, NULL, res, &r, err, n);
    free(path);
    if (e != ESP_OK) {
        return e;
    }
    *status = r.status;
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
    dk_kv_parse(doc->text, '&', &doc->kv);
    return ESP_OK;
}

esp_err_t dk_skyfi_check(dk_http_t *h, const char *pass, char *err, size_t err_len)
{
    kvdoc_t *doc = calloc(1, sizeof(*doc));
    if (!doc) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    int status;
    esp_err_t e = get_state(h, SKYFI_STATE, pass, NULL, doc, &status, err, err_len);
    if (status > 0 && (e != ESP_OK || !skyfi_is_state(&doc->kv))) {
        // It answered HTTP, but not with the state: the password is wrong.
        if (e == ESP_OK) {
            snprintf(err, err_len, "Wrong password");
        }
        e = ESP_ERR_INVALID_ARG;
    }
    free(doc->text);
    free(doc);
    return e;
}

esp_err_t dk_skyfi_poll(dk_unit_t *u, kb_state_t *st, kb_caps_t *caps)
{
    kvdoc_t *doc = calloc(1, sizeof(*doc));
    dk_http_t *h = doc ? dk_session(u, false, false) : NULL;
    if (!h) {
        free(doc);
        kb_unit_set_error(u->unit, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    char err[KB_ERR_LEN] = "";
    int status;
    esp_err_t e = get_state(h, SKYFI_STATE, u->c.pass, NULL, doc, &status, err, sizeof(err));
    if (e == ESP_OK && !skyfi_is_state(&doc->kv)) {
        snprintf(err, sizeof(err), "No state in the answer (wrong password?)");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK) {
        skyfi_fill(&doc->kv, st, caps);
    }
    dk_http_free(h);
    free(doc->text);
    free(doc);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "%s", err);
    }
    return e;
}

esp_err_t dk_skyfi_apply(dk_unit_t *u, const kb_state_t *cur, const kb_change_t *chg)
{
    (void)cur;
    kvdoc_t *docs = calloc(2, sizeof(*docs));
    char *query = docs ? malloc(128) : NULL;
    dk_http_t *h = query ? dk_session(u, false, false) : NULL;
    if (!h) {
        free(query);
        free(docs);
        kb_unit_set_error(u->unit, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    char err[KB_ERR_LEN] = "";
    char why[96] = "";
    // set.cgi takes the whole state: start from the unit's own.
    int status;
    esp_err_t e = get_state(h, SKYFI_STATE, u->c.pass, NULL, &docs[0], &status, err, sizeof(err));
    if (e == ESP_OK && !skyfi_is_state(&docs[0].kv)) {
        snprintf(err, sizeof(err), "No state in the answer (wrong password?)");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK) {
        int n = skyfi_build_set(&docs[0].kv, chg, query, 128, why, sizeof(why));
        if (n < 0) {
            snprintf(err, sizeof(err), "State incomplete, nothing sent");
            e = ESP_ERR_INVALID_RESPONSE;
        } else if (n == 0) {
            snprintf(err, sizeof(err), "%.63s", why[0] ? why : "Nothing to change");
            e = ESP_ERR_NOT_SUPPORTED;
        } else if (why[0]) {
            ESP_LOGI(DK_TAG, "%s: not sent: %s", kb_unit_id(u->unit), why);
        }
    }
    if (e == ESP_OK) {
        e = get_state(h, SKYFI_SET, u->c.pass, query, &docs[1], &status, err, sizeof(err));
        // A command answers with the new state; anything else is a refusal.
        if (e == ESP_OK && !skyfi_is_state(&docs[1].kv)) {
            snprintf(err, sizeof(err), "Refused by the unit");
            e = ESP_ERR_INVALID_RESPONSE;
        }
    }
    dk_http_free(h);
    free(docs[0].text);
    free(docs[1].text);
    free(docs);
    free(query);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "%s", err);
    }
    return e;
}
