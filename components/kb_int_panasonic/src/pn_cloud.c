// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Panasonic Smart App cloud. Every cloud request runs in one task of
// this integration (created on demand, gone after two idle minutes), so
// TLS needs a large stack only there and never in the unit tasks, and the
// requests of all Panasonic units are naturally serialized:
//
//  - at least 2 s between two cloud requests, bridge-wide;
//  - after HTTP 429, no cloud request for 60 s;
//  - a status poll waits a few seconds for its turn and is dropped when the
//    cloud is still busy or paused; commands wait longer.
//
// The session (CPToken and RefreshToken) is kept in RAM and in kb_core's
// token document. An expired session (HTTP 417 with a token message) signs
// in again with the stored account and repeats the request once. Signing in
// on its own is rate-limited, and stops after the cloud rejects the stored
// password, so a changed password can't get the account locked. The session
// in hand stays until a new one replaces it: the cloud words an expired
// session and a device's stale Auth the same way, and the other devices of
// the account may still need it.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "pn_net.h"

#define BASE_URL "https://ems2.panasonic.com.tw/api"
#define USER_AGENT "okhttp/4.9.1"
#define GAP_US (2000LL * 1000)
#define PAUSE_US (60LL * 1000 * 1000)
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define WORKER_STACK 8192
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000
#define POLL_GATE_MS 6000
#define CMD_GATE_MS 30000
#define SIGN_IN_GATE_MS 15000 // kb_core gives sign-in 45 s in all
#define AUTO_LOGIN_GAP_US (10LL * 60 * 1000 * 1000)
#define AUTO_RETRY_US (60LL * 1000 * 1000)
#define FUTILE_US (60LL * 60 * 1000 * 1000)
#define FUTILE_DEVICES 8
#define RESP_CAP 2048
#define TOKEN_CAP 512
#define TOKEN_MAX_AGE_S (7LL * 24 * 3600)

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";

typedef enum { JOB_LOGIN, JOB_DEVLIST, JOB_READ, JOB_WRITE } job_type_t;

typedef struct {
    job_type_t type;
    const char *user, *password;
    const char *gwid, *auth;
    const uint8_t *codes;
    int ncodes;
    uint8_t code;
    uint16_t value;
    pn_devlist_t *devlist;
    pn_status_t *status;
    esp_err_t result;
    char err[64];
} job_t;

static struct {
    SemaphoreHandle_t gate; // held by the caller of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock; // the session fields below
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;
    volatile bool bg_login;
    int64_t last_us;
    volatile int64_t paused_until_us;

    char *cp, *rt;
    int64_t saved; // Unix time the tokens were obtained; 0 = unknown
    bool tokens_loaded;
    // Signing in without being asked: not after the cloud rejected the
    // stored password, at most once per AUTO_LOGIN_GAP_US, and not for a
    // token error a fresh session didn't cure (a device's stale Auth).
    bool login_rejected;
    int64_t next_auto_login_us;
    // Devices that a new session didn't help, and until when they ask for none.
    struct {
        uint32_t device;
        int64_t until_us;
    } futile[FUTILE_DEVICES];
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;
} g;

typedef struct {
    int status;
    char *buf;
    size_t len;
} resp_t;

void pn_cloud_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        g.paused_until_us = 0;
    }
}

// ---- Session -----------------------------------------------------------------------

static void lock(void)
{
    xSemaphoreTake(g.lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(g.lock);
}

static void free_tokens(void) // with the lock held
{
    free(g.cp);
    free(g.rt);
    g.cp = g.rt = NULL;
    g.saved = 0;
}

// `own`: from an explicit sign-in. A session the cloud task obtained on its
// own is dropped when the account was signed out meanwhile.
static bool set_tokens(const char *cp, const char *rt, int64_t saved, bool own)
{
    lock();
    if (!own && g.stopped) {
        unlock();
        return false;
    }
    free_tokens();
    g.cp = strdup(cp);
    g.rt = strdup(rt);
    if (!g.cp || !g.rt) {
        free_tokens();
    }
    g.saved = saved;
    g.tokens_loaded = true;
    unlock();
    return true;
}

static char *dup_token(void)
{
    lock();
    char *t = g.cp ? strdup(g.cp) : NULL;
    unlock();
    return t;
}

static int64_t unix_now(void)
{
    return kb_core_clock_synced() ? (int64_t)time(NULL) : 0;
}

static void save_tokens(void)
{
    cJSON *t = cJSON_CreateObject();
    if (!t) {
        return;
    }
    lock();
    bool ok = g.cp && g.rt;
    if (ok) {
        cJSON_AddStringToObject(t, "cp", g.cp);
        cJSON_AddStringToObject(t, "rt", g.rt);
        cJSON_AddNumberToObject(t, "saved", (double)g.saved);
    }
    unlock();
    if (ok && kb_core_account_tokens_save(PN_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, "Panasonic: could not store the cloud session");
    }
    cJSON_Delete(t);
}

static void load_tokens(void)
{
    cJSON *t = kb_core_account_tokens_load(PN_INTEGRATION_ID);
    const cJSON *cp = cJSON_GetObjectItemCaseSensitive(t, "cp");
    const cJSON *rt = cJSON_GetObjectItemCaseSensitive(t, "rt");
    const cJSON *saved = cJSON_GetObjectItemCaseSensitive(t, "saved");
    if (cJSON_IsString(cp) && cp->valuestring[0] && cJSON_IsString(rt) && rt->valuestring[0]) {
        set_tokens(cp->valuestring, rt->valuestring, cJSON_IsNumber(saved) ? (int64_t)saved->valuedouble : 0, false);
    } else {
        lock();
        g.tokens_loaded = true;
        unlock();
    }
    cJSON_Delete(t);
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
        kb_core_account_set_state(PN_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS ---------------------------------------------------------------------------

static esp_err_t https(esp_http_client_method_t method, const char *path, const char *query, const char *body,
                       const char *cptoken, const char *gwid, const char *auth, pn_devlist_t *sink, resp_t *resp,
                       char *err, size_t err_len)
{
    int64_t now = esp_timer_get_time();
    if (now < g.paused_until_us) {
        snprintf(err, err_len, "cloud rate limit, paused for %d s", (int)((g.paused_until_us - now) / 1000000) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    int64_t wait = g.last_us + GAP_US - now;
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    if (!kb_core_tls_acquire(TLS_WAIT_MS)) {
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    char url[160];
    snprintf(url, sizeof(url), BASE_URL "%s%s%s", path, query ? "?" : "", query ? query : "");
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = USER_AGENT,
        .buffer_size = 1024,
        .buffer_size_tx = 1536, // the session token and auth go in headers
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        kb_core_tls_release();
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Accept", "application/json; charset=UTF-8");
    esp_http_client_set_header(c, "Content-Type", "application/json");
    if (cptoken) {
        esp_http_client_set_header(c, "cptoken", cptoken);
    }
    if (auth) {
        esp_http_client_set_header(c, "auth", auth);
    }
    if (gwid) {
        esp_http_client_set_header(c, "gwid", gwid);
    }
    int blen = body ? (int)strlen(body) : 0;
    g.last_us = esp_timer_get_time();
    bool late = false; // the cloud took the request and gave no answer in time
    esp_err_t e = esp_http_client_open(c, blen);
    if (e == ESP_OK && blen && esp_http_client_write(c, body, blen) != blen) {
        e = ESP_FAIL;
    }
    if (e == ESP_OK) {
        int64_t got = esp_http_client_fetch_headers(c);
        if (got < 0) {
            late = got == -ESP_ERR_HTTP_EAGAIN;
            e = ESP_FAIL;
        }
    }
    resp->len = 0;
    if (e == ESP_OK) {
        resp->status = esp_http_client_get_status_code(c);
        bool feed = sink && resp->status == 200;
        char chunk[256];
        for (;;) {
            int n = esp_http_client_read(c, chunk, sizeof(chunk));
            if (n < 0) {
                e = esp_http_client_is_complete_data_received(c) ? ESP_OK : ESP_FAIL;
                break;
            }
            if (n == 0) {
                break;
            }
            if (feed) {
                pn_devlist_feed(sink, chunk, (size_t)n);
            } else if (resp->buf) {
                size_t room = RESP_CAP - 1 - resp->len;
                size_t take = (size_t)n < room ? (size_t)n : room;
                memcpy(resp->buf + resp->len, chunk, take);
                resp->len += take;
            }
        }
        if (resp->buf) {
            resp->buf[resp->len] = '\0';
        }
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    kb_core_tls_release();
    g.last_us = esp_timer_get_time();
    if (e != ESP_OK) {
        // Told apart, since a request about a device that is away ends this way
        // while the cloud answers those about other devices.
        if (late) {
            ESP_LOGW(TAG_HTTP, "Panasonic cloud %s: no answer in %d s", path, HTTP_TIMEOUT_MS / 1000);
        } else {
            ESP_LOGW(TAG_HTTP, "Panasonic cloud %s: %s", path, esp_err_to_name(e));
        }
        snprintf(err, err_len, late ? "no answer in time" : "cloud unreachable");
        return ESP_FAIL;
    }
    if (resp->status == 429) {
        g.paused_until_us = esp_timer_get_time() + PAUSE_US;
        ESP_LOGW(TAG, "Panasonic: cloud rate limit reached, pausing cloud requests for 60 s");
    }
    return ESP_OK;
}

static esp_err_t do_login(const char *user, const char *password, bool own, char *err, size_t err_len)
{
    char *body = pn_cloud_login_body(user, password);
    resp_t r = {.buf = malloc(RESP_CAP)};
    if (!body || !r.buf) {
        free(body);
        free(r.buf);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = https(HTTP_METHOD_POST, "/userlogin1", NULL, body, NULL, NULL, NULL, NULL, &r, err, err_len);
    memset(body, 0, strlen(body));
    free(body);
    if (e == ESP_ERR_NOT_FINISHED) {
        e = ESP_FAIL; // paused: the cloud is unreachable for now
    } else if (e == ESP_OK) {
        if (r.status == 200) {
            char *cp = malloc(TOKEN_CAP), *rt = malloc(TOKEN_CAP);
            if (cp && rt && pn_cloud_tokens(r.buf, r.len, cp, TOKEN_CAP, rt, TOKEN_CAP)) {
                if (set_tokens(cp, rt, unix_now(), own)) {
                    save_tokens();
                    ESP_LOGI(TAG, "Panasonic: signed in to the cloud");
                } else {
                    snprintf(err, err_len, "signed out");
                    e = ESP_ERR_INVALID_STATE;
                }
            } else {
                snprintf(err, err_len, "no session in the sign-in reply");
                e = ESP_ERR_INVALID_RESPONSE;
            }
            free(cp);
            free(rt);
        } else if (r.status == 429 || r.status == 408 || r.status >= 500) {
            snprintf(err, err_len, "HTTP %d", r.status);
            e = ESP_FAIL;
        } else {
            // Any other 4xx: the account was not accepted.
            snprintf(err, err_len, "sign-in rejected (HTTP %d)", r.status);
            e = ESP_ERR_INVALID_ARG;
        }
    }
    free(r.buf);
    return e;
}

// Whether the bridge may sign in on its own now.
static bool may_sign_in(void)
{
    lock();
    bool ok = !g.login_rejected && esp_timer_get_time() >= g.next_auto_login_us;
    unlock();
    return ok;
}

static uint32_t device_key(const char *gwid)
{
    uint32_t h = 2166136261u; // FNV-1a
    for (const unsigned char *p = (const unsigned char *)(gwid ? gwid : ""); *p; p++) {
        h = (h ^ *p) * 16777619u;
    }
    return h;
}

static bool is_futile(uint32_t device, int64_t now)
{
    for (int i = 0; i < FUTILE_DEVICES; i++) {
        if (g.futile[i].device == device && now < g.futile[i].until_us) {
            return true;
        }
    }
    return false;
}

static void set_futile(uint32_t device, int64_t now)
{
    int slot = 0; // the one that ends first, or has ended
    for (int i = 1; i < FUTILE_DEVICES; i++) {
        if (g.futile[i].until_us < g.futile[slot].until_us) {
            slot = i;
        }
    }
    g.futile[slot].device = device;
    g.futile[slot].until_us = now + FUTILE_US;
}

// Sign in again with the stored account.
static esp_err_t login_stored(char *err, size_t err_len)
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
    cJSON *doc = kb_core_account_doc(PN_INTEGRATION_ID);
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(doc, "user");
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(doc, "pass");
    if (!cJSON_IsString(u) || !cJSON_IsString(p) || !u->valuestring[0]) {
        cJSON_Delete(doc);
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, "Panasonic: signing in to the cloud with the stored account");
    esp_err_t e = do_login(u->valuestring, p->valuestring, false, err, err_len);
    cJSON_Delete(doc);
    if (e == ESP_OK) {
        report(KB_ACCOUNT_CONNECTED, NULL);
    } else {
        lock();
        if (e == ESP_ERR_INVALID_ARG) {
            g.login_rejected = true;
        } else {
            // Unreachable: try again sooner than after a completed sign-in.
            g.next_auto_login_us = esp_timer_get_time() + AUTO_RETRY_US;
        }
        unlock();
        if (e == ESP_ERR_INVALID_ARG) {
            ESP_LOGW(TAG, "Panasonic: the cloud rejected the stored password; sign in again in the settings");
        } else {
            ESP_LOGW(TAG, "Panasonic: cloud sign-in failed: %s", err);
        }
        report(KB_ACCOUNT_ERROR, err);
    }
    return e;
}

// RefreshToken1, as the reference sends it: the cptoken header only.
static esp_err_t do_refresh(char *err, size_t err_len)
{
    char *cp = dup_token();
    resp_t r = {.buf = malloc(RESP_CAP)};
    if (!cp || !r.buf) {
        free(cp);
        free(r.buf);
        snprintf(err, err_len, "no session");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = https(HTTP_METHOD_POST, "/RefreshToken1", NULL, NULL, cp, NULL, NULL, NULL, &r, err, err_len);
    free(cp);
    if (e == ESP_OK) {
        char *ncp = malloc(TOKEN_CAP), *nrt = malloc(TOKEN_CAP);
        if (r.status == 200 && ncp && nrt && pn_cloud_tokens(r.buf, r.len, ncp, TOKEN_CAP, nrt, TOKEN_CAP)) {
            if (set_tokens(ncp, nrt, unix_now(), false)) {
                save_tokens();
                ESP_LOGI(TAG, "Panasonic: cloud session renewed");
            }
        } else {
            snprintf(err, err_len, "session renewal refused (HTTP %d)", r.status);
            e = ESP_FAIL;
        }
        free(ncp);
        free(nrt);
    }
    free(r.buf);
    return e;
}

static esp_err_t ensure_session(char *err, size_t err_len)
{
    lock();
    bool stopped = g.stopped, have = g.cp != NULL, loaded = g.tokens_loaded;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!have && !loaded) {
        load_tokens();
        lock();
        have = g.cp != NULL;
        unlock();
    }
    if (!have) {
        return login_stored(err, err_len);
    }
    if (kb_core_clock_synced()) {
        int64_t now = unix_now();
        lock();
        int64_t saved = g.saved;
        if (!saved) {
            g.saved = now; // the age counts from when the clock became known
        }
        unlock();
        if (!saved) {
            save_tokens();
        } else if (now - saved > TOKEN_MAX_AGE_S && do_refresh(err, err_len) != ESP_OK) {
            return login_stored(err, err_len);
        }
    }
    return ESP_OK;
}

static esp_err_t device_request(job_t *job)
{
    char *body = NULL;
    char query[64];
    const char *path;
    const char *q = NULL;
    esp_http_client_method_t method = HTTP_METHOD_GET;
    switch (job->type) {
    case JOB_DEVLIST:
        path = "/UserGetRegisteredGwList2";
        break;
    case JOB_READ:
        path = "/DeviceGetInfo";
        method = HTTP_METHOD_POST;
        body = malloc(512);
        if (!body || !pn_cloud_info_body(job->codes, job->ncodes, body, 512)) {
            free(body);
            snprintf(job->err, sizeof(job->err), "out of memory");
            return ESP_ERR_NO_MEM;
        }
        break;
    default:
        path = "/DeviceSetCommand";
        snprintf(query, sizeof(query), "DeviceID=1&CommandType=0x%02X&Value=%u", job->code, (unsigned)job->value);
        q = query;
        break;
    }
    esp_err_t e = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        e = ensure_session(job->err, sizeof(job->err));
        if (e != ESP_OK) {
            break;
        }
        char *cp = dup_token();
        resp_t r = {.buf = malloc(RESP_CAP)};
        if (!cp || !r.buf) {
            free(cp);
            free(r.buf);
            snprintf(job->err, sizeof(job->err), "out of memory");
            e = ESP_ERR_NO_MEM;
            break;
        }
        e = https(method, path, q, body, cp, job->type == JOB_DEVLIST ? NULL : job->gwid,
                  job->type == JOB_DEVLIST ? NULL : job->auth, job->type == JOB_DEVLIST ? job->devlist : NULL, &r,
                  job->err, sizeof(job->err));
        free(cp);
        if (e != ESP_OK) {
            free(r.buf);
            break;
        }
        if (r.status == 200) {
            if (job->type == JOB_READ && pn_cloud_info_parse(r.buf, r.len, job->status) < 0) {
                snprintf(job->err, sizeof(job->err), "unreadable status reply");
                e = ESP_ERR_INVALID_RESPONSE;
            } else if (job->type == JOB_DEVLIST && !pn_devlist_ok(job->devlist)) {
                snprintf(job->err, sizeof(job->err), "unreadable device list");
                e = ESP_ERR_INVALID_RESPONSE;
            } else {
                report(KB_ACCOUNT_CONNECTED, NULL);
            }
            free(r.buf);
            break;
        }
        pn_msg_t m = r.status == 417 ? pn_cloud_msg(r.buf, r.len) : PN_MSG_NONE;
        char state[48] = ""; // fits job->err after "HTTP 417: "
        if (r.status == 417 && m != PN_MSG_TOKEN && m != PN_MSG_OFFLINE) {
            pn_cloud_msg_text(r.buf, r.len, state, sizeof(state));
        }
        free(r.buf);
        int64_t now = esp_timer_get_time();
        uint32_t device = device_key(job->gwid);
        if (m == PN_MSG_TOKEN && attempt == 0 && !is_futile(device, now) && may_sign_in()) {
            ESP_LOGI(TAG, "Panasonic: the cloud session expired");
            e = login_stored(job->err, sizeof(job->err));
            if (e == ESP_OK) {
                continue;
            }
            if (e == ESP_ERR_INVALID_ARG) {
                // Nobody but the person can sign in now: stop asking with
                // a session the cloud refuses.
                lock();
                free_tokens();
                unlock();
            }
            break;
        }
        if (m == PN_MSG_TOKEN) {
            if (attempt == 1) {
                // A new session didn't help: the device's Auth is stale,
                // not the session. Don't sign in again for it for a while.
                set_futile(device, now);
                ESP_LOGW(TAG, "Panasonic: the cloud refused a device's credentials with a new session");
            }
            snprintf(job->err, sizeof(job->err), "the cloud refused the session or device credentials");
            e = ESP_FAIL;
        } else if (r.status == 429) {
            snprintf(job->err, sizeof(job->err), "HTTP 429, cloud paused for 60 s");
            e = ESP_ERR_NOT_FINISHED;
        } else if (m == PN_MSG_OFFLINE) {
            snprintf(job->err, sizeof(job->err), "the cloud reports the device offline");
            e = ESP_ERR_NOT_FOUND;
        } else if (state[0]) {
            // The cloud's own words, so a new kind of refusal can be told apart.
            snprintf(job->err, sizeof(job->err), "HTTP %d: %s", r.status, state);
            e = ESP_FAIL;
        } else {
            snprintf(job->err, sizeof(job->err), "HTTP %d", r.status);
            e = ESP_FAIL;
        }
        break;
    }
    free(body);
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
                job->result = do_login(job->user, job->password, true, job->err, sizeof(job->err));
            } else {
                job->result = device_request(job);
            }
            xSemaphoreGive(g.done);
            continue;
        }
        if (g.bg_login) {
            // account_start found no stored session: sign in now, between jobs.
            if (xSemaphoreTake(g.gate, 0) == pdTRUE) {
                g.bg_login = false;
                char err[64];
                ensure_session(err, sizeof(err));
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
    if (!g.worker && xTaskCreate(worker, "pn_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        ESP_LOGE(TAG, "Panasonic: no memory for the cloud task");
        return false;
    }
    return true;
}

// Run a job in the cloud task and wait for it. `meanwhile`, when given,
// runs in the caller while the cloud task works.
static esp_err_t submit_with(job_t *job, uint32_t gate_ms, void (*meanwhile)(void *), void *arg)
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
    if (meanwhile) {
        meanwhile(arg);
    }
    xSemaphoreTake(g.done, portMAX_DELAY);
    xSemaphoreGive(g.gate);
    return job->result;
}

static esp_err_t submit(job_t *job, uint32_t gate_ms)
{
    return submit_with(job, gate_ms, NULL, NULL);
}

// ---- Public -----------------------------------------------------------------------------

bool pn_cloud_available(void)
{
    if (!g.lock) {
        return false;
    }
    lock();
    bool stopped = g.stopped, known = g.started || g.cp, checked = g.doc_checked, has = g.has_doc;
    unlock();
    if (stopped) {
        return false;
    }
    if (known) {
        return true;
    }
    if (!checked) {
        // Units may poll before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(PN_INTEGRATION_ID);
        has = doc != NULL;
        cJSON_Delete(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

esp_err_t pn_cloud_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    job_t job = {.type = JOB_LOGIN, .user = user, .password = password};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (e == ESP_OK) {
        lock();
        g.login_rejected = false;
        g.next_auto_login_us = 0;
        memset(g.futile, 0, sizeof(g.futile));
        unlock();
    }
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

esp_err_t pn_cloud_devlist(pn_devlist_t *dl, uint32_t gate_ms, void (*meanwhile)(void *), void *arg, char *err,
                           size_t err_len)
{
    job_t job = {.type = JOB_DEVLIST, .devlist = dl};
    esp_err_t e = submit_with(&job, gate_ms, meanwhile, arg);
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

esp_err_t pn_cloud_read(const char *gwid, const char *auth, const uint8_t *codes, int n, pn_status_t *st, bool poll,
                        char *err, size_t err_len)
{
    if (poll && esp_timer_get_time() < g.paused_until_us) {
        strlcpy(err, "cloud rate limit, poll skipped", err_len);
        return ESP_ERR_NOT_FINISHED;
    }
    job_t job = {.type = JOB_READ, .gwid = gwid, .auth = auth, .codes = codes, .ncodes = n, .status = st};
    esp_err_t e = submit(&job, poll ? POLL_GATE_MS : CMD_GATE_MS);
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

esp_err_t pn_cloud_write(const char *gwid, const char *auth, uint8_t code, uint16_t value, char *err, size_t err_len)
{
    job_t job = {.type = JOB_WRITE, .gwid = gwid, .auth = auth, .code = code, .value = value};
    esp_err_t e = submit(&job, CMD_GATE_MS);
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

void pn_cloud_start(void)
{
    lock();
    g.stopped = false;
    g.started = true;
    g.has_doc = true;
    g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    g.login_rejected = false;
    g.next_auto_login_us = 0;
    memset(g.futile, 0, sizeof(g.futile));
    bool have = g.cp != NULL;
    unlock();
    if (!have) {
        load_tokens();
        lock();
        have = g.cp != NULL;
        unlock();
    }
    if (have) {
        // Checked when it is next used; an expired one signs in again.
        report(KB_ACCOUNT_CONNECTED, NULL);
        return;
    }
    g.bg_login = true;
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (ensure_worker()) {
            xTaskNotifyGive(g.worker);
        }
        xSemaphoreGive(g.gate);
    }
    // Otherwise a job is running, and the cloud task signs in after it.
}

void pn_cloud_stop(void)
{
    lock();
    g.stopped = true;
    g.started = false;
    g.has_doc = false;
    g.doc_checked = true;
    g.bg_login = false;
    free_tokens();
    g.tokens_loaded = false;
    g.reported = KB_ACCOUNT_NONE;
    unlock();
}
