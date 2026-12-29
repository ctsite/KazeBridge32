// SPDX-License-Identifier: GPL-3.0-or-later
//
// The admin password (a salted PBKDF2-SHA256 hash in the "admin"
// document) or the choice to go without one ("declined" there), login
// sessions in RAM, the devices that stay signed in ("stay" there, see
// kb_web_stay.h), and the lockout after wrong passwords.

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "kb_settings.h"
#include "kb_web_priv.h"
#include "kb_web_stay.h"
#include "kb_crypto.h"

static const char *TAG = "http";

#define PBKDF2_ITER 10000
#define MAX_SESSIONS 4
#define SESSION_MAX_US (7LL * 24 * 3600 * 1000000)
#define SESSION_IDLE_US (30LL * 60 * 1000000)
// As long as browsers keep a cookie; every visit to the page starts it over.
#define STAY_COOKIE_S 34560000
#define FREE_ATTEMPTS 5
#define MAX_TRACKED 8

typedef struct {
    char token[33];
    int64_t created_us;
    int64_t used_us;
} session_t;

static session_t s_sessions[MAX_SESSIONS];
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

// The "stay" entries, read once and kept: every request may ask. The count
// of changes lets a reading that was overtaken by one be thrown away.
static stay_t s_stay;
static bool s_stay_known;
static unsigned s_stay_changes;

static struct {
    uint32_t ip;
    int fails;
    int64_t until_us;
} s_fails[MAX_TRACKED];

static void to_hex(const uint8_t *in, size_t n, char *out)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[2 * i] = hex[in[i] >> 4];
        out[2 * i + 1] = hex[in[i] & 15];
    }
    out[2 * n] = '\0';
}

static bool from_hex(const char *in, uint8_t *out, size_t n)
{
    if (strlen(in) != 2 * n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(in + 2 * i, "%2x", &v) != 1) {
            return false;
        }
        out[i] = (uint8_t)v;
    }
    return true;
}

static bool derive(const char *password, const uint8_t *salt, size_t salt_len, unsigned iter, uint8_t out[32])
{
    return kb_pbkdf2_sha256(password, strlen(password), salt, salt_len, iter, out, 32);
}

// Read once and kept: every request asks.
static int s_admin = -1;

web_admin_t auth_admin(void)
{
    int a = s_admin;
    if (a < 0) {
        cJSON *doc = kb_settings_load("admin");
        if (!doc && kb_settings_exists("admin")) {
            return WEB_ADMIN_SET; // no memory to read it: locked, and read again next time
        }
        a = doc && kb_json_str(doc, "hash", "")[0] ? WEB_ADMIN_SET
            : kb_json_bool(doc, "declined", false) ? WEB_ADMIN_DECLINED
                                                    : WEB_ADMIN_UNSET;
        cJSON_Delete(doc);
        s_admin = a;
    }
    return (web_admin_t)a;
}

const char *auth_admin_name(web_admin_t a)
{
    return a == WEB_ADMIN_SET ? "set" : a == WEB_ADMIN_DECLINED ? "declined" : "unset";
}

bool auth_admin_set(void)
{
    return auth_admin() == WEB_ADMIN_SET;
}

void auth_admin_forget(void)
{
    s_admin = -1;
    taskENTER_CRITICAL(&s_mux);
    s_stay_known = false;
    s_stay_changes++;
    taskEXIT_CRITICAL(&s_mux);
}

esp_err_t auth_decline(void)
{
    cJSON *doc = kb_settings_load_obj("admin");
    if (!doc) {
        return ESP_ERR_NO_MEM;
    }
    // Also how a password is removed: auth_admin() reads the hash first.
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "hash");
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "salt");
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "iter");
    stay_clear(doc);
    kb_json_set_bool(doc, "declined", true);
    esp_err_t err = kb_settings_save("admin", doc);
    cJSON_Delete(doc);
    auth_admin_forget();
    return err;
}

bool auth_check_password(const char *password)
{
    cJSON *doc = kb_settings_load("admin");
    if (!doc) {
        return false;
    }
    uint8_t salt[16], want[32], got[32];
    unsigned iter = (unsigned)kb_json_num(doc, "iter", PBKDF2_ITER);
    bool ok = iter > 0 && iter <= 1000000 && from_hex(kb_json_str(doc, "salt", ""), salt, sizeof(salt)) &&
              from_hex(kb_json_str(doc, "hash", ""), want, sizeof(want)) &&
              derive(password, salt, sizeof(salt), iter, got);
    cJSON_Delete(doc);
    if (!ok) {
        return false;
    }
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++) {
        diff |= got[i] ^ want[i];
    }
    return diff == 0;
}

esp_err_t auth_set_password(const char *password)
{
    uint8_t salt[16], hash[32];
    esp_fill_random(salt, sizeof(salt));
    if (!derive(password, salt, sizeof(salt), PBKDF2_ITER, hash)) {
        return ESP_FAIL;
    }
    char salt_hex[33], hash_hex[65];
    to_hex(salt, sizeof(salt), salt_hex);
    to_hex(hash, sizeof(hash), hash_hex);
    cJSON *doc = kb_settings_load_obj("admin");
    if (!doc) {
        return ESP_ERR_NO_MEM;
    }
    kb_json_set_str(doc, "salt", salt_hex);
    kb_json_set_num(doc, "iter", PBKDF2_ITER);
    kb_json_set_str(doc, "hash", hash_hex);
    cJSON_DeleteItemFromObjectCaseSensitive(doc, "declined");
    stay_clear(doc);
    esp_err_t err = kb_settings_save("admin", doc);
    cJSON_Delete(doc);
    auth_admin_forget();
    return err;
}

// ---- Devices that stay signed in -------------------------------------------------

static void stay_load(void)
{
    taskENTER_CRITICAL(&s_mux);
    bool known = s_stay_known;
    unsigned changes = s_stay_changes;
    taskEXIT_CRITICAL(&s_mux);
    if (known) {
        return;
    }
    cJSON *doc = kb_settings_load("admin");
    if (!doc && kb_settings_exists("admin")) {
        return; // no memory to read it: nobody stays, and read again next time
    }
    stay_t s;
    stay_read(doc, &s);
    cJSON_Delete(doc);
    taskENTER_CRITICAL(&s_mux);
    if (s_stay_changes == changes) {
        s_stay = s;
        s_stay_known = true;
    }
    taskEXIT_CRITICAL(&s_mux);
}

static bool stay_hash(const char token[33], uint8_t h[32])
{
    return kb_sha256(token, 32, h);
}

static bool stay_valid(const char token[33])
{
    stay_load();
    taskENTER_CRITICAL(&s_mux);
    bool ok = s_stay_known && s_stay.n > 0;
    taskEXIT_CRITICAL(&s_mux);
    uint8_t h[32];
    if (!ok || !stay_hash(token, h)) {
        return false;
    }
    taskENTER_CRITICAL(&s_mux);
    ok = s_stay_known && stay_has(&s_stay, h);
    taskEXIT_CRITICAL(&s_mux);
    return ok;
}

int auth_stay_count(void)
{
    stay_load();
    taskENTER_CRITICAL(&s_mux);
    int n = s_stay_known ? s_stay.n : 0;
    taskEXIT_CRITICAL(&s_mux);
    return n;
}

// Takes one token out and puts another in; either may be NULL. The
// document is written only when that changes it.
static esp_err_t stay_change(const char *drop, const char *add)
{
    cJSON *doc = kb_settings_load("admin");
    if (!doc) {
        return ESP_ERR_NO_MEM;
    }
    uint8_t h[32];
    bool changed = drop && stay_hash(drop, h) && stay_drop(doc, h);
    esp_err_t err = ESP_OK;
    if (add) {
        if (stay_hash(add, h) && stay_add(doc, h)) {
            changed = true;
        } else {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (changed && err == ESP_OK) {
        err = kb_settings_save("admin", doc);
        auth_admin_forget();
    }
    cJSON_Delete(doc);
    return err;
}

static void set_cookie(web_ctx_t *ctx, const char *token, long max_age)
{
    snprintf(ctx->cookie, sizeof(ctx->cookie), "kb_session=%s; Path=/; HttpOnly; SameSite=Strict; Max-Age=%ld", token,
             max_age);
    httpd_resp_set_hdr(ctx->req, "Set-Cookie", ctx->cookie);
}

// ---- Sessions ------------------------------------------------------------------

static bool cookie_token(httpd_req_t *req, char out[33])
{
    char cookie[33];
    size_t len = sizeof(cookie);
    if (httpd_req_get_cookie_val(req, "kb_session", cookie, &len) != ESP_OK || strlen(cookie) != 32) {
        return false;
    }
    memcpy(out, cookie, 33);
    return true;
}

bool auth_session_valid(httpd_req_t *req)
{
    char token[33];
    if (!cookie_token(req, token)) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    bool ok = false;
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < MAX_SESSIONS; i++) {
        session_t *s = &s_sessions[i];
        if (!s->token[0] || strcmp(s->token, token) != 0) {
            continue;
        }
        if (now - s->created_us > SESSION_MAX_US || now - s->used_us > SESSION_IDLE_US) {
            s->token[0] = '\0';
        } else {
            s->used_us = now;
            ok = true;
        }
        break;
    }
    taskEXIT_CRITICAL(&s_mux);
    return ok || stay_valid(token);
}

void auth_renew_cookie(web_ctx_t *ctx)
{
    char token[33];
    if (cookie_token(ctx->req, token) && stay_valid(token)) {
        set_cookie(ctx, token, STAY_COOKIE_S);
    }
}

bool auth_new_session(web_ctx_t *ctx, bool stay)
{
    // The browser forgets the cookie it had, so its entry goes.
    char old[33];
    bool had = cookie_token(ctx->req, old) && stay_valid(old);
    uint8_t raw[16];
    esp_fill_random(raw, sizeof(raw));
    char token[33];
    to_hex(raw, sizeof(raw), token);
    if (stay || had) {
        esp_err_t err = stay_change(had ? old : NULL, stay ? token : NULL);
        if (stay && err == ESP_OK) {
            ESP_LOGI(TAG, "A device stays signed in (%d of %d)", auth_stay_count(), STAY_MAX);
            set_cookie(ctx, token, STAY_COOKIE_S);
            ctx->session = true;
            return true;
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Can't store who stays signed in: %s", esp_err_to_name(err));
        }
    }
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_mux);
    int slot = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!s_sessions[i].token[0]) {
            slot = i;
            break;
        }
        if (s_sessions[i].created_us < s_sessions[slot].created_us) {
            slot = i; // the oldest goes
        }
    }
    memcpy(s_sessions[slot].token, token, sizeof(token));
    s_sessions[slot].created_us = now;
    s_sessions[slot].used_us = now;
    taskEXIT_CRITICAL(&s_mux);
    set_cookie(ctx, token, (long)(SESSION_MAX_US / 1000000));
    ctx->session = true;
    return !stay;
}

void auth_end_session(web_ctx_t *ctx)
{
    char token[33];
    if (cookie_token(ctx->req, token)) {
        taskENTER_CRITICAL(&s_mux);
        for (int i = 0; i < MAX_SESSIONS; i++) {
            if (strcmp(s_sessions[i].token, token) == 0) {
                s_sessions[i].token[0] = '\0';
            }
        }
        taskEXIT_CRITICAL(&s_mux);
        if (stay_valid(token)) {
            esp_err_t err = stay_change(token, NULL);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Can't store who stays signed in: %s", esp_err_to_name(err));
            }
        }
    }
    set_cookie(ctx, "", 0);
    ctx->session = false;
    ws_close_all();
}

esp_err_t auth_end_all(void)
{
    // Stored first: a restart must not bring anybody back.
    esp_err_t err = ESP_OK;
    cJSON *doc = kb_settings_load("admin");
    if (stay_clear(doc)) {
        err = kb_settings_save("admin", doc);
    } else if (!doc && kb_settings_exists("admin")) {
        err = ESP_ERR_NO_MEM;
    }
    cJSON_Delete(doc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Can't store who stays signed in: %s", esp_err_to_name(err));
    }
    taskENTER_CRITICAL(&s_mux);
    for (int i = 0; i < MAX_SESSIONS; i++) {
        s_sessions[i].token[0] = '\0';
    }
    s_stay.n = 0;
    s_stay_known = true;
    s_stay_changes++;
    taskEXIT_CRITICAL(&s_mux);
    ws_close_all();
    return err;
}

// ---- Lockout ---------------------------------------------------------------------

static int find_ip(uint32_t ip, bool create)
{
    int oldest = 0;
    for (int i = 0; i < MAX_TRACKED; i++) {
        if (s_fails[i].ip == ip && s_fails[i].fails) {
            return i;
        }
        if (s_fails[i].fails == 0 || s_fails[i].until_us < s_fails[oldest].until_us) {
            oldest = i;
        }
    }
    if (!create) {
        return -1;
    }
    s_fails[oldest].ip = ip;
    s_fails[oldest].fails = 0;
    s_fails[oldest].until_us = 0;
    return oldest;
}

int auth_locked_s(uint32_t ip)
{
    int i = find_ip(ip, false);
    if (i < 0) {
        return 0;
    }
    int64_t left = s_fails[i].until_us - esp_timer_get_time();
    return left > 0 ? (int)((left + 999999) / 1000000) : 0;
}

void auth_failed(uint32_t ip)
{
    int i = find_ip(ip, true);
    s_fails[i].fails++;
    if (s_fails[i].fails >= FREE_ATTEMPTS) {
        // 30 s after the fifth, doubling each time up to 15 minutes.
        int extra = s_fails[i].fails - FREE_ATTEMPTS;
        int64_t secs = 30LL << (extra > 5 ? 5 : extra);
        if (secs > 900) {
            secs = 900;
        }
        s_fails[i].until_us = esp_timer_get_time() + secs * 1000000;
    }
}

void auth_succeeded(uint32_t ip)
{
    int i = find_ip(ip, false);
    if (i >= 0) {
        s_fails[i].fails = 0;
        s_fails[i].until_us = 0;
    }
}
