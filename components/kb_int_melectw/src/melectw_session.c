// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Mitsubishi Electric Taiwan cloud. Every request runs in one task of
// this integration (created on demand, gone after two idle minutes), so
// TLS needs a large stack only there and never in the unit tasks, and the
// requests of all units are serialized:
//
//  - at least 500 ms between two requests, bridge-wide;
//  - after HTTP 429, no request for 60 s;
//  - a status poll waits a few seconds for its turn and is skipped when the
//    cloud is still busy or paused; commands wait longer.
//
// The service has no push channel, so the session keeps no connection:
// each request takes a TLS slot and gives it back. The tokens are kept in
// RAM and in kb_core's token document. A request refused for its token
// (HTTP 401, or a 401xx code) renews the tokens and repeats once; when the
// renewal is refused, the stored login signs in again, at most every ten
// minutes, and never after the service rejected the stored password, so a
// changed password can't get the account locked.

#include "melectw_session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "melectw_proto.h"

#define GAP_US (500LL * 1000)
#define PAUSE_US (60LL * 1000 * 1000)
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_MELECTW_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000
#define POLL_GATE_MS 6000
#define CMD_GATE_MS 30000
#define SIGN_IN_GATE_MS 15000 // kb_core gives sign-in 45 s in all
#define LIST_GATE_MS 15000
#define AUTO_LOGIN_GAP_US (10LL * 60 * 1000 * 1000)
#define AUTO_RETRY_US (60LL * 1000 * 1000)
#define TOKEN_KEEP_US (5LL * 60 * 1000 * 1000) // a token this young is not renewed for one refusal
#define RESP_CAP 16384
#define OVERLAY_MS 10000 // after a command, the cloud may still report the old values this long
#define MAX_DEVICES CONFIG_KB_INT_MELECTW_MAX_DEVICES

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

typedef enum { JOB_LOGIN, JOB_CALL } job_type_t;

typedef struct {
    job_type_t type;
    const char *user, *password;   // JOB_LOGIN
    esp_http_client_method_t method; // JOB_CALL
    const char *path;
    const char *body;
    bool list;                     // a device list: a refusal may mean no family
    int status;                    // the answer's HTTP status
    char *resp;                    // the answer, NUL-terminated; the submitter frees it
    esp_err_t result;
    char err[64];
} job_t;

static struct {
    SemaphoreHandle_t gate; // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock; // the session fields below
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;
    volatile bool bg_login;
    int64_t last_us;
    volatile int64_t paused_until_us;

    char *access, *refresh;
    char device_key[37]; // the bridge's installation id, kept across sign-ins
    int family;          // HasGroup at the last sign-in: 1, 0, or -1 unknown
    int64_t token_us;    // when this start got its tokens from the service, or 0
    bool tokens_loaded;
    bool login_rejected;
    int64_t next_auto_login_us;
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;
    bool stack_logged;
} g;

struct me_unit {
    kb_unit_t *unit;
    char id[ME_DEVICE_ID_LEN];
    me_ac_t ac;           // the last status, with recent commands laid over it
    bool have;
    int last_dir;         // the vane's last fixed position
    me_ac_t sent;         // the status as the last command left it
    uint32_t sent_mask;   // the fields that command changed (KB_CHG_*)
    int64_t sent_ms;
    char model[32];       // as given to kb_core
};

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void lock(void)
{
    xSemaphoreTake(g.lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(g.lock);
}

static void wipe_free(char *s)
{
    if (s) {
        memset(s, 0, strlen(s));
        free(s);
    }
}

static const char *version(void)
{
    return esp_app_get_description()->version;
}

void me_session_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        g.family = -1;
    }
}

// ---- Session -----------------------------------------------------------------------

static void free_tokens(void) // with the lock held
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    g.access = g.refresh = NULL;
}

// `own`: from an explicit sign-in. Tokens the cloud task obtained on its own
// are dropped when the account was signed out meanwhile.
static bool set_tokens(char *access, char *refresh, bool own)
{
    lock();
    if (!own && g.stopped) {
        unlock();
        wipe_free(access);
        wipe_free(refresh);
        return false;
    }
    free_tokens();
    g.access = access;
    if (refresh) {
        g.refresh = refresh;
    }
    g.token_us = esp_timer_get_time();
    g.tokens_loaded = true;
    unlock();
    return true;
}

static char *dup_locked(const char *s)
{
    return s ? strdup(s) : NULL;
}

static void save_tokens(void)
{
    cJSON *t = cJSON_CreateObject();
    if (!t) {
        return;
    }
    lock();
    bool ok = g.access != NULL;
    if (ok) {
        cJSON_AddStringToObject(t, "access", g.access);
        if (g.refresh) {
            cJSON_AddStringToObject(t, "refresh", g.refresh);
        }
        cJSON_AddStringToObject(t, "device_key", g.device_key);
        if (g.family >= 0) {
            cJSON_AddBoolToObject(t, "family", g.family > 0);
        }
    }
    unlock();
    if (ok && kb_core_account_tokens_save(ME_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, ME_BRAND ": could not store the cloud session");
    }
    cJSON_Delete(t);
}

static void set_device_key(const char *key) // with the lock held
{
    if (key && strlen(key) < sizeof(g.device_key) && key[0]) {
        strcpy(g.device_key, key);
    }
}

static void load_tokens(void)
{
    cJSON *t = kb_core_account_tokens_load(ME_INTEGRATION_ID);
    const cJSON *a = cJSON_GetObjectItemCaseSensitive(t, "access");
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(t, "refresh");
    const cJSON *f = cJSON_GetObjectItemCaseSensitive(t, "family");
    lock();
    if (!g.device_key[0]) {
        set_device_key(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "device_key")));
    }
    g.family = cJSON_IsBool(f) ? cJSON_IsTrue(f) : -1;
    unlock();
    if (cJSON_IsString(a) && a->valuestring[0]) {
        set_tokens(strdup(a->valuestring), cJSON_IsString(r) && r->valuestring[0] ? strdup(r->valuestring) : NULL,
                   false);
    } else {
        lock();
        g.tokens_loaded = true;
        unlock();
    }
    cJSON_Delete(t);
}

// The installation id: kept from before, else a new one.
static void ensure_device_key(void)
{
    lock();
    if (!g.device_key[0]) {
        uint8_t r[16];
        esp_fill_random(r, sizeof(r));
        me_uuid(r, g.device_key);
    }
    unlock();
}

static void report(kb_account_state_t state, const char *err)
{
    lock();
    bool stopped = g.stopped;
    bool changed = g.reported != state || state == KB_ACCOUNT_ERROR;
    if (!stopped) {
        g.reported = state;
    }
    unlock();
    if (!stopped && changed) {
        kb_core_account_set_state(ME_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS ---------------------------------------------------------------------------

// One request. On ESP_OK, *status and *resp (malloc'd, NUL-terminated) hold
// the answer; a reply longer than RESP_CAP is an error.
// One connection for the requests of one job, such as a device list, the
// token renewal it asks for and the list again: one TLS handshake, about
// 2 s on the chip, instead of one per request. It holds a TLS slot until
// the job ends. The cloud may close it after any answer; the next request
// then connects again.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;  // holds a TLS slot
    bool open;  // connected, and the last answer allows another request
} conn_t;

static void conn_close(conn_t *k)
{
    if (k->c) {
        esp_http_client_close(k->c);
        esp_http_client_cleanup(k->c);
        k->c = NULL;
    }
    if (k->slot) {
        kb_core_tls_release();
        k->slot = false;
    }
    k->open = false;
}

// A request on `k`, or on a connection of its own when `k` is NULL.
static esp_err_t https(conn_t *k, esp_http_client_method_t method, const char *path, const char *body,
                       const char *token, int *status, char **resp, char *err, size_t err_len)
{
    conn_t own = {0};
    if (!k) {
        k = &own;
    }
    *resp = NULL;
    int64_t now = esp_timer_get_time();
    if (now < g.paused_until_us) {
        snprintf(err, err_len, "cloud rate limit, paused for %d s", (int)((g.paused_until_us - now) / 1000000) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    int64_t wait = g.last_us + GAP_US - now;
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    char *buf = malloc(RESP_CAP);
    char *auth = token ? malloc(strlen(token) + 8) : NULL;
    if (!buf || (token && !auth)) {
        free(buf);
        free(auth);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!k->slot && !kb_core_tls_acquire(TLS_WAIT_MS)) {
        free(buf);
        free(auth);
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    k->slot = true;
    char url[192];
    snprintf(url, sizeof(url), ME_API_BASE "%s", path);
    if (!k->c) {
        char agent[48]; // the app description holds at most 31 characters of version
        snprintf(agent, sizeof(agent), "KazeBridge32/%s", version());
        esp_http_client_config_t cfg = {
            .url = url,
            .method = method,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = agent,
            .buffer_size = 1024,
            .buffer_size_tx = 2048, // the bearer token goes in a header
            .disable_auto_redirect = true,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else {
        // Same host: the connection stays.
        esp_http_client_set_url(k->c, url);
        esp_http_client_set_method(k->c, method);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
        free(buf);
        free(auth);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Accept", "application/json");
    if (body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
    } else {
        esp_http_client_delete_header(c, "Content-Type");
    }
    if (auth) {
        sprintf(auth, "Bearer %s", token);
        esp_http_client_set_header(c, "Authorization", auth);
    } else {
        esp_http_client_delete_header(c, "Authorization");
    }
    int blen = body ? (int)strlen(body) : 0;
    bool reused = k->open;
    esp_err_t e;
    for (;;) {
        g.last_us = esp_timer_get_time();
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, body, blen) != blen) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK && esp_http_client_fetch_headers(c) < 0) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK || !reused) {
            break;
        }
        // The cloud closed the connection kept from the last answer before
        // reading this request: connect again, once.
        ESP_LOGI(TAG_HTTP, ME_BRAND " cloud closed the kept connection; connecting again");
        esp_http_client_close(c);
        reused = false;
    }
    size_t len = 0;
    bool too_long = false;
    if (e == ESP_OK) {
        *status = esp_http_client_get_status_code(c);
        for (;;) {
            int n = esp_http_client_read(c, buf + len, (int)(RESP_CAP - 1 - len));
            if (n < 0) {
                e = esp_http_client_is_complete_data_received(c) ? ESP_OK : ESP_FAIL;
                break;
            }
            if (n == 0) {
                too_long = len == RESP_CAP - 1 && !esp_http_client_is_complete_data_received(c);
                break;
            }
            len += (size_t)n;
        }
        buf[len] = '\0';
    }
    // Kept only after a whole answer that allows another request.
    k->open = e == ESP_OK && !too_long && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    if (k == &own) {
        conn_close(k);
    }
    g.last_us = esp_timer_get_time();
    if (auth) {
        memset(auth, 0, strlen(auth));
        free(auth);
    }
    if (e != ESP_OK || too_long) {
        free(buf);
        ESP_LOGW(TAG_HTTP, ME_BRAND " cloud %s: %s", path, too_long ? "reply too long" : esp_err_to_name(e));
        snprintf(err, err_len, too_long ? "reply too long" : "cloud unreachable");
        return ESP_FAIL;
    }
    if (*status == 429) {
        g.paused_until_us = esp_timer_get_time() + PAUSE_US;
        ESP_LOGW(TAG, ME_BRAND ": cloud rate limit reached, pausing cloud requests for 60 s");
    }
    *resp = buf;
    return ESP_OK;
}

// What the first replies to a sign-in looked like, for a protocol read from
// the app and never seen on the wire. Never the account or the tokens.
static void log_reply(const char *what, int status, const char *resp, const me_reply_t *r, bool parsed)
{
    ESP_LOGI(TAG, ME_BRAND ": %s reply HTTP %d, %u bytes, %s, %s keys, code %s", what, status,
             (unsigned)(resp ? strlen(resp) : 0), parsed ? (r->success ? "success" : "refused") : "not JSON",
             parsed ? (r->pascal ? "PascalCase" : "other") : "no", parsed && r->code[0] ? r->code : "none");
}

static bool login_refused(int status)
{
    return status >= 400 && status < 500 && status != 408 && status != 429;
}

static esp_err_t do_login(conn_t *k, const char *user, const char *password, bool own, char *err, size_t err_len)
{
    ensure_device_key();
    lock();
    char key[sizeof(g.device_key)];
    strcpy(key, g.device_key);
    unlock();
    char *body = me_login_body(user, password, key, version());
    if (!body) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int status = 0;
    char *resp = NULL;
    esp_err_t e = https(k, HTTP_METHOD_POST, ME_PATH_LOGIN, body, NULL, &status, &resp, err, err_len);
    wipe_free(body);
    if (e == ESP_ERR_NOT_FINISHED) {
        return ESP_FAIL; // paused: the cloud is unreachable for now
    }
    if (e != ESP_OK) {
        return e;
    }
    me_reply_t r;
    cJSON *root = me_reply_parse(resp, &r);
    log_reply("sign-in", status, resp, &r, root != NULL);
    char *access = NULL, *refresh = NULL;
    if (status == 200 && root && r.success && me_parse_tokens(r.data, &access, &refresh)) {
        int family = me_parse_has_family(r.data);
        if (set_tokens(access, refresh, own)) {
            lock();
            g.family = family;
            unlock();
            save_tokens();
            ESP_LOGI(TAG, ME_BRAND ": signed in to the cloud; %s", family > 0 ? "the account is in a family"
                                                                  : family == 0 ? "the account is in no family yet"
                                                                                : "family not stated");
        } else {
            snprintf(err, err_len, "signed out");
            e = ESP_ERR_INVALID_STATE;
        }
    } else if (status == 200 && root && r.success) {
        snprintf(err, err_len, "no token in the sign-in reply");
        e = ESP_ERR_INVALID_RESPONSE;
    } else if (login_refused(status) || (status == 200 && root && !r.success)) {
        snprintf(err, err_len, "account or password rejected (HTTP %d, code %s)", status, r.code[0] ? r.code : "none");
        e = ESP_ERR_INVALID_ARG;
    } else {
        snprintf(err, err_len, "sign-in failed (HTTP %d)", status);
        e = ESP_FAIL;
    }
    cJSON_Delete(root);
    wipe_free(resp);
    return e;
}

// Sign in again with the stored login.
static esp_err_t login_stored(conn_t *k, char *err, size_t err_len)
{
    int64_t now = esp_timer_get_time();
    lock();
    bool rejected = g.login_rejected;
    bool too_soon = now < g.next_auto_login_us;
    if (!rejected && !too_soon) {
        g.next_auto_login_us = now + AUTO_LOGIN_GAP_US;
    }
    unlock();
    if (rejected) {
        snprintf(err, err_len, "the cloud rejected the stored password");
        return ESP_ERR_INVALID_STATE;
    }
    if (too_soon) {
        snprintf(err, err_len, "no cloud session, signing in again later");
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_core_account_doc(ME_INTEGRATION_ID);
    const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    if (!u || !u[0] || !p) {
        cJSON_Delete(doc);
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, ME_BRAND ": signing in to the cloud with the stored account");
    esp_err_t e = do_login(k, u, p, false, err, err_len);
    cJSON_Delete(doc);
    if (e == ESP_OK) {
        report(KB_ACCOUNT_CONNECTED, NULL);
        return e;
    }
    lock();
    if (e == ESP_ERR_INVALID_ARG) {
        g.login_rejected = true;
    } else {
        // Unreachable: try again sooner than after a completed sign-in.
        g.next_auto_login_us = esp_timer_get_time() + AUTO_RETRY_US;
    }
    unlock();
    if (e == ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, ME_BRAND ": the cloud rejected the stored password; sign in again in the settings");
    } else {
        ESP_LOGW(TAG, ME_BRAND ": cloud sign-in failed: %s", err);
    }
    report(KB_ACCOUNT_ERROR, err);
    return e;
}

static esp_err_t do_refresh(conn_t *k, char *err, size_t err_len)
{
    lock();
    char *rt = dup_locked(g.refresh);
    char *at = dup_locked(g.access);
    char key[sizeof(g.device_key)];
    strcpy(key, g.device_key);
    unlock();
    if (!rt) {
        wipe_free(at);
        snprintf(err, err_len, "no refresh token");
        return ESP_ERR_INVALID_STATE;
    }
    char *body = me_refresh_body(rt, key);
    wipe_free(rt);
    if (!body) {
        wipe_free(at);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int status = 0;
    char *resp = NULL;
    esp_err_t e = https(k, HTTP_METHOD_POST, ME_PATH_REFRESH, body, at, &status, &resp, err, err_len);
    wipe_free(body);
    wipe_free(at);
    if (e != ESP_OK) {
        return e;
    }
    me_reply_t r;
    cJSON *root = me_reply_parse(resp, &r);
    char *access = NULL, *refresh = NULL;
    if (status == 200 && root && r.success && me_parse_tokens(r.data, &access, &refresh)) {
        lock();
        if (!refresh && g.refresh) {
            refresh = strdup(g.refresh); // not rotated: keep the one we have
        }
        unlock();
        if (set_tokens(access, refresh, false)) {
            save_tokens();
            ESP_LOGI(TAG, ME_BRAND ": cloud session renewed");
        }
    } else {
        log_reply("renewal", status, resp, &r, root != NULL);
        snprintf(err, err_len, "session renewal refused (HTTP %d)", status);
        // Only the service's own refusal means the token is worthless.
        e = login_refused(status) || (status == 200 && root && !r.success) ? ESP_ERR_INVALID_ARG : ESP_FAIL;
    }
    cJSON_Delete(root);
    wipe_free(resp);
    return e;
}

static esp_err_t ensure_session(conn_t *k, char *err, size_t err_len)
{
    lock();
    bool stopped = g.stopped, have = g.access != NULL, loaded = g.tokens_loaded;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!have && !loaded) {
        load_tokens();
        lock();
        have = g.access != NULL;
        unlock();
    }
    return have ? ESP_OK : login_stored(k, err, err_len);
}

// A request with the access token; a refusal of the token renews it, or
// signs in again, and repeats the request once. ESP_ERR_NOT_ALLOWED: a
// device list refused for no family, even with a renewed token (one issued
// before the family was made may not reach it), unless the sign-in said
// the account is in one.
static esp_err_t call_on(conn_t *k, job_t *job)
{
    esp_err_t e = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        e = ensure_session(k, job->err, sizeof(job->err));
        if (e != ESP_OK) {
            return e;
        }
        lock();
        char *token = dup_locked(g.access);
        unlock();
        if (!token) {
            snprintf(job->err, sizeof(job->err), "out of memory");
            return ESP_ERR_NO_MEM;
        }
        wipe_free(job->resp);
        job->resp = NULL;
        e = https(k, job->method, job->path, job->body, token, &job->status, &job->resp, job->err, sizeof(job->err));
        wipe_free(token);
        if (e != ESP_OK) {
            return e;
        }
        me_reply_t r;
        cJSON *root = me_reply_parse(job->resp, &r);
        bool token_refused = job->status == 401 || (root && !r.success && me_code_is_token(r.code));
        bool no_family = job->list && root && !r.success && me_refusal_no_family(job->status, r.code);
        char code[ME_CODE_LEN];
        snprintf(code, sizeof(code), "%s", r.code);
        bool ok = job->status >= 200 && job->status < 300 && (!root || r.success);
        cJSON_Delete(root);
        if (ok) {
            report(KB_ACCOUNT_CONNECTED, NULL);
            return ESP_OK;
        }
        // One just renewed is refused for another reason: renewing at every
        // poll would only wear the flash and the account.
        lock();
        bool renew = !g.token_us || esp_timer_get_time() - g.token_us > TOKEN_KEEP_US;
        unlock();
        if (token_refused && attempt == 0 && renew) {
            ESP_LOGI(TAG, ME_BRAND ": the access token expired (code %s)", code[0] ? code : "none");
            esp_err_t re = do_refresh(k, job->err, sizeof(job->err));
            if (re == ESP_ERR_INVALID_ARG || re == ESP_ERR_INVALID_STATE) {
                lock();
                free_tokens();
                g.tokens_loaded = true; // don't reuse the stored, expired ones
                unlock();
            } else if (re != ESP_OK) {
                return re; // no answer: the tokens stay for the next poll
            }
            continue;
        }
        if (no_family && attempt == 0) {
            ESP_LOGI(TAG, ME_BRAND ": refused for no family (code %s); renewing the token once", code);
            if (do_refresh(k, job->err, sizeof(job->err)) == ESP_OK) {
                continue;
            }
        }
        if (no_family) {
            lock();
            bool in_family = g.family > 0;
            unlock();
            if (!in_family) {
                snprintf(job->err, sizeof(job->err), "the account is in no family (code %s)", code);
                return ESP_ERR_NOT_ALLOWED;
            }
        }
        if (job->status == 429) {
            snprintf(job->err, sizeof(job->err), "HTTP 429, cloud paused for 60 s");
            return ESP_ERR_NOT_FINISHED;
        }
        snprintf(job->err, sizeof(job->err), "HTTP %d, code %s", job->status, code[0] ? code : "none");
        return token_refused ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    return e;
}

static esp_err_t call(job_t *job)
{
    conn_t k = {0};
    esp_err_t e = call_on(&k, job);
    conn_close(&k);
    return e;
}

// ---- The cloud task ------------------------------------------------------------------

static void worker(void *arg)
{
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(g.bg_login ? 500 : WORKER_IDLE_MS)) > 0;
        job_t *job = g.job;
        if (job) {
            g.job = NULL;
            job->err[0] = '\0';
            if (job->type == JOB_LOGIN) {
                job->result = do_login(NULL, job->user, job->password, true, job->err, sizeof(job->err));
            } else {
                job->result = call(job);
            }
            if (!g.stack_logged) {
                g.stack_logged = true;
                ESP_LOGI(TAG, ME_BRAND ": cloud task has %u bytes of stack left",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            xSemaphoreGive(g.done);
            continue;
        }
        if (g.bg_login) {
            // account_start found no stored session: sign in now, between jobs.
            if (xSemaphoreTake(g.gate, 0) == pdTRUE) {
                g.bg_login = false;
                char err[64];
                ensure_session(NULL, err, sizeof(err));
                xSemaphoreGive(g.gate);
            }
            continue;
        }
        if (!woke && xSemaphoreTake(g.gate, 0) == pdTRUE) {
            // Idle: no job can be pending while the gate is free.
            g.worker = NULL;
            xSemaphoreGive(g.gate);
            vTaskDelete(NULL);
        }
    }
}

static bool ensure_worker(void) // with the gate held
{
    if (!g.worker && xTaskCreate(worker, "me_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        ESP_LOGE(TAG, ME_BRAND ": no memory for the cloud task");
        return false;
    }
    return true;
}

// Run a job in the cloud task and wait for it.
static esp_err_t submit(job_t *job, uint32_t gate_ms)
{
    if (!g.gate) {
        snprintf(job->err, sizeof(job->err), "not initialised");
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) != pdTRUE) {
        snprintf(job->err, sizeof(job->err), "cloud busy");
        return ESP_ERR_NOT_FINISHED;
    }
    if (!ensure_worker()) {
        xSemaphoreGive(g.gate);
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    g.job = job;
    xTaskNotifyGive(g.worker);
    xSemaphoreTake(g.done, portMAX_DELAY);
    xSemaphoreGive(g.gate);
    return job->result;
}

static esp_err_t get(const char *path, uint32_t gate_ms, job_t *job)
{
    memset(job, 0, sizeof(*job));
    job->type = JOB_CALL;
    job->method = HTTP_METHOD_GET;
    job->path = path;
    return submit(job, gate_ms);
}

// ---- Account ---------------------------------------------------------------------------

static bool signed_in(void)
{
    if (!g.lock) {
        return false;
    }
    lock();
    bool stopped = g.stopped, known = g.started || g.access, checked = g.doc_checked, has = g.has_doc;
    unlock();
    if (stopped) {
        return false;
    }
    if (known) {
        return true;
    }
    if (!checked) {
        // Units may poll before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(ME_INTEGRATION_ID);
        has = doc != NULL;
        lock();
        set_device_key(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "device_key")));
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
        cJSON_Delete(doc);
    }
    return has;
}

esp_err_t me_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len)
{
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "account and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    me_session_init();
    job_t job = {.type = JOB_LOGIN, .user = user, .password = password};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (e == ESP_OK) {
        lock();
        g.login_rejected = false;
        g.next_auto_login_us = 0;
        cJSON_AddStringToObject(doc, "device_key", g.device_key);
        unlock();
    }
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

esp_err_t me_session_start(const cJSON *doc)
{
    me_session_init();
    lock();
    set_device_key(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "device_key")));
    g.stopped = false;
    g.started = true;
    g.has_doc = true;
    g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    g.login_rejected = false;
    g.next_auto_login_us = 0;
    bool have = g.access != NULL;
    unlock();
    if (!have) {
        load_tokens();
        lock();
        have = g.access != NULL;
        unlock();
    }
    if (have) {
        // Checked when it is next used; an expired one is renewed then.
        report(KB_ACCOUNT_CONNECTED, NULL);
        return ESP_OK;
    }
    g.bg_login = true;
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (ensure_worker()) {
            xTaskNotifyGive(g.worker);
        }
        xSemaphoreGive(g.gate);
    }
    // Otherwise a job is running, and the cloud task signs in after it.
    return ESP_OK;
}

void me_session_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.stopped = true;
    g.started = false;
    g.has_doc = false;
    g.doc_checked = true;
    g.bg_login = false;
    free_tokens();
    g.tokens_loaded = false;
    g.family = -1;
    g.reported = KB_ACCOUNT_NONE;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

static void report_devices(const me_device_t *d, int n, bool ac_list, kb_found_cb found, void *ctx)
{
    for (int i = 0; i < n; i++) {
        char local[ME_LOCAL_ID_MAX + 1];
        me_local_id(d[i].id, local);
        if (!local[0]) {
            continue;
        }
        bool ac = ac_list && (d[i].machine == ME_MACHINE_AC || d[i].machine < 0);
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.id, sizeof(c.id), ME_INTEGRATION_ID ":%s", local);
        snprintf(c.name, sizeof(c.name), "%s", d[i].name[0] ? d[i].name : local);
        snprintf(c.protocol, sizeof(c.protocol), "%s", ME_PROTOCOL_NAME);
        c.kind = ac ? KB_KIND_CLIMATE : KB_KIND_UNKNOWN;
        // Every device on the account is listed; only air conditioners can
        // be added.
        c.status = ac ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
        c.cloud = true;
        c.cfg = cJSON_CreateObject();
        if (c.cfg) {
            cJSON_AddStringToObject(c.cfg, "id", d[i].id);
        }
        found(&c, ctx);
    }
}

#define LIST_NO_FAMILY (-2)

// The number of devices in a list, -1 when it couldn't be read, or
// LIST_NO_FAMILY when the account is in no family, and so has none.
static int read_list(const char *path, me_device_t *d, int max, char *err, size_t err_len)
{
    job_t job;
    memset(&job, 0, sizeof(job));
    job.type = JOB_CALL;
    job.method = HTTP_METHOD_GET;
    job.path = path;
    job.list = true;
    esp_err_t e = submit(&job, LIST_GATE_MS);
    int n = -1;
    if (e == ESP_ERR_NOT_ALLOWED) {
        n = LIST_NO_FAMILY;
    } else if (e == ESP_OK) {
        me_reply_t r;
        cJSON *root = me_reply_parse(job.resp, &r);
        if (root && (r.data == NULL || cJSON_IsNull(r.data))) {
            n = 0; // no devices of that list
        } else if (root) {
            n = me_parse_devices(r.data, d, max);
        } else {
            snprintf(job.err, sizeof(job.err), "unreadable device list");
        }
        cJSON_Delete(root);
    } else if (e == ESP_FAIL && job.status >= 500) {
        // AIRMON's cloud answers an empty account with a bare 504; take no
        // chances with an empty list here either, but say so.
        ESP_LOGW(TAG, ME_BRAND ": %s answered HTTP %d", path, job.status);
    }
    if (n < 0) {
        snprintf(err, err_len, "%s", job.err);
    }
    wipe_free(job.resp);
    return n;
}

esp_err_t me_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    if (!signed_in()) {
        return ESP_OK;
    }
    me_device_t *d = calloc(MAX_DEVICES, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    char err[64] = "";
    int n_ac = read_list(ME_PATH_AC_LIST, d, MAX_DEVICES, err, sizeof(err));
    if (n_ac > 0) {
        report_devices(d, n_ac, true, found, ctx);
    } else if (n_ac == -1) {
        ESP_LOGW(TAG, ME_BRAND ": air conditioner list not read: %s", err);
    }
    int n_other = 0;
    if (n_ac != LIST_NO_FAMILY) {
        // An account in no family has nothing in either list.
        n_other = read_list(ME_PATH_OTHER_LIST, d, MAX_DEVICES, err, sizeof(err));
        if (n_other > 0) {
            report_devices(d, n_other, false, found, ctx);
        } else if (n_other == -1) {
            ESP_LOGW(TAG, ME_BRAND ": ventilation list not read: %s", err);
        }
    }
    free(d);
    if (n_ac == LIST_NO_FAMILY) {
        ESP_LOGI(TAG, ME_BRAND ": the account is in no family, so it has no devices; "
                               "they appear once it makes or joins one in the app");
        return ESP_OK;
    }
    if (n_ac >= 0) {
        ESP_LOGI(TAG, ME_BRAND ": %d air conditioners, %d other devices on the account", n_ac,
                 n_other > 0 ? n_other : 0);
    }
    // An empty list that couldn't be read is not an account without devices.
    return n_ac == -1 && n_other <= 0 ? ESP_FAIL : ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

static bool id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) >= ME_DEVICE_ID_LEN) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

esp_err_t me_unit_open(kb_unit_t *unit, const char *device_id, me_unit_t **out)
{
    me_session_init();
    if (!id_ok(device_id)) {
        // The id goes into a URL path: only what needs no escaping.
        kb_unit_set_error(unit, "No usable " ME_BRAND " device id in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    me_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    snprintf(u->id, sizeof(u->id), "%s", device_id);
    me_ac_init(&u->ac);
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, ME_PROTOCOL_NAME, NULL, NULL);
    *out = u;
    return ESP_OK;
}

void me_unit_close(me_unit_t *u)
{
    free(u);
}

// Lay the fields of the last command over a status read soon after it,
// which may still show the old values.
static void overlay(me_unit_t *u, me_ac_t *ac)
{
    if (!u->sent_mask || now_ms() - u->sent_ms > OVERLAY_MS) {
        u->sent_mask = 0;
        return;
    }
    if (u->sent_mask & KB_CHG_POWER) {
        ac->status = u->sent.status;
    }
    if (u->sent_mask & KB_CHG_MODE) {
        ac->mode = u->sent.mode;
    }
    if (u->sent_mask & KB_CHG_SETPOINT) {
        ac->set_temp = u->sent.set_temp;
    }
    if (u->sent_mask & KB_CHG_FAN) {
        ac->wind = u->sent.wind;
        ac->auto_air = u->sent.auto_air;
    }
    if (u->sent_mask & KB_CHG_SWING_V) {
        ac->dir = u->sent.dir;
    }
}

esp_err_t me_unit_poll(me_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, ME_BRAND " account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (esp_timer_get_time() < g.paused_until_us) {
        return KB_POLL_SKIPPED;
    }
    char path[sizeof(ME_PATH_AC) + ME_DEVICE_ID_LEN];
    snprintf(path, sizeof(path), ME_PATH_AC "%s", u->id);
    job_t job;
    esp_err_t e = get(path, POLL_GATE_MS, &job);
    if (e == ESP_ERR_NOT_FINISHED) {
        wipe_free(job.resp);
        return KB_POLL_SKIPPED; // the cloud is busy with another unit, or paused
    }
    me_ac_t ac;
    bool parsed = false;
    if (e == ESP_OK) {
        me_reply_t r;
        cJSON *root = me_reply_parse(job.resp, &r);
        parsed = root && me_parse_ac(r.data, &ac);
        cJSON_Delete(root);
    }
    wipe_free(job.resp);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "No status from the " ME_BRAND " cloud: %s", job.err);
        return e == ESP_ERR_INVALID_STATE ? e : ESP_FAIL;
    }
    if (!parsed) {
        kb_unit_set_error(u->unit, "Unreadable status from the " ME_BRAND " cloud");
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (ac.dir >= 0 && ac.dir < ME_DIR_SWING) {
        u->last_dir = ac.dir;
    }
    overlay(u, &ac);
    u->ac = ac;
    u->have = true;
    if (ac.model[0] && strcmp(ac.model, u->model)) {
        snprintf(u->model, sizeof(u->model), "%s", ac.model);
        kb_unit_set_info(u->unit, NULL, NULL, NULL, NULL, u->model);
    }
    kb_unit_set_via_cloud(u->unit, true);
    if (ac.status == 0) {
        kb_unit_set_error(u->unit, "The unit is offline in the " ME_BRAND " cloud");
        return ESP_FAIL;
    }
    me_ac_to_kb(&ac, state, caps);
    return ESP_OK;
}

esp_err_t me_unit_apply(me_unit_t *u, const kb_change_t *chg)
{
    if (!u->have) {
        // Commands are checked against the unit's lists, so none goes out
        // before a status has been read.
        kb_unit_request_poll(u->unit);
        kb_unit_set_error(u->unit, "No status from the " ME_BRAND " cloud yet");
        return ESP_ERR_INVALID_STATE;
    }
    char *body = NULL;
    me_ac_t after;
    if (!me_command_body(u->id, &u->ac, chg, u->last_dir, &body, &after)) {
        return ESP_ERR_NO_MEM;
    }
    if (!body) {
        return ESP_OK; // nothing this unit has
    }
    job_t job;
    memset(&job, 0, sizeof(job));
    job.type = JOB_CALL;
    job.method = HTTP_METHOD_PUT;
    job.path = ME_PATH_AC_SET;
    job.body = body;
    esp_err_t e = submit(&job, CMD_GATE_MS);
    free(body);
    wipe_free(job.resp);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "The " ME_BRAND " cloud did not take the command: %s", job.err);
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e == ESP_ERR_NOT_ALLOWED ? ESP_FAIL : e;
    }
    u->ac = after;
    u->sent = after;
    u->sent_mask = chg->mask;
    u->sent_ms = now_ms();
    ESP_LOGI(TAG_POLL, "%s: command taken by the cloud", kb_unit_id(u->unit));
    return ESP_OK;
}
