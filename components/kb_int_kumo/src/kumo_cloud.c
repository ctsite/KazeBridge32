// SPDX-License-Identifier: GPL-3.0-or-later
//
// See kumo_cloud.h. How the requests are kept within bounds:
//
//  - one at a time, at least 500 ms apart, and at most 30 in a minute, of
//    the 50 the US service allows (km_budget_t); reads stop at 25, so a
//    command always has room;
//  - a command or a sign-in goes between any two readings of a round;
//  - every job has a deadline, and every request ends by it;
//  - a stored password that was refused is tried again ever more seldom,
//    also after a restart (km_ladder_t): the US service answers a sign-in
//    that comes too fast as it answers a wrong password.
//
// What the US service hands out: an access token for 20 minutes and a
// refresh token for a month, replaced each time and so stored each time.
// Canada has one token and no renewal; the password brings a new one. The
// bridge has no way to keep either account without the password.

#include "kumo_cloud.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kb_crypto.h"
#include "kumo_tree.h"

// Compared by address, to know whether a connection can serve a request.
static const char HOST_US[] = "app-prod.kumocloud.com";
static const char HOST_CA[] = "mesca-prod.kumocloud.com";
// The service of the app before Comfort. It still has the local passwords
// of units registered in those days.
static const char HOST_OLD_US[] = "geo-c.kumocloud.com";

#define GAP_MS 500
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define SLOT_HOLD_MS 25000        // a longer round gives its TLS slot back in between
#define WORKER_STACK CONFIG_KB_INT_KUMO_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000

#define SIGN_IN_MS 40000          // kb_core gives a sign-in 45 s
#define SIGN_IN_GATE_MS 10000
#define COMMAND_MS 30000
#define READ_MS 20000
#define LOGIN_MS 25000            // of a sign-in with the stored password

#define RENEW_EARLY_S 300
#define LIFE_UNKNOWN_S 1200
#define CA_TOKEN_MS (20LL * 3600 * 1000)
#define LOGIN_GAP_MS (10LL * 60 * 1000)
#define NO_CONNECTION_GAP_MS (60LL * 1000)
#define FRESH_TOKENS_MS (2 * 60 * 1000)

#define FIRST_BUFFER 2048
#define RESP_CAP (32 * 1024)
#define CHUNK 1024

#define JOIN_MS 30000             // a unit read this long ago joins another's round
#define ACTIVE_MS 150000          // asked for within this time: reached through the cloud
#define CAPS_MS (6LL * 3600 * 1000)
#define CAPS_RETRY_MS (10LL * 60 * 1000)
#define LIST_FRESH_MS 30000
#define TREE_FRESH_MS (10LL * 60 * 1000)
#define MAX_SITES 8

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";

typedef enum { JOB_SIGN_IN, JOB_LIST, JOB_COMMAND } job_type_t;

typedef struct {
    job_type_t type;
    int64_t deadline_ms;
    esp_err_t result;
    char err[64];
    // JOB_SIGN_IN
    const char *user, *password;
    bool ca;
    km_sign_t verdict;
    // JOB_SIGN_IN, JOB_LIST
    km_rec_t *recs;
    int n;
    bool listed;                 // the service gave the list, empty or not
    // JOB_COMMAND
    const char *serial;
    bool read_first;
    kc_plan_fn plan;
    void *ctx;
    km_want_t want;
    kc_done_t done;
} job_t;

// An open unit.
typedef struct {
    char serial[KM_SERIAL_LEN];
    int64_t asked_ms;            // 0: never
    bool due;
    bool need_caps;
    int64_t caps_ms;             // when the profile was last read, 0 never
    kc_reading_t r;
    char pass[KM_PASS_LEN];      // a pair it answered to, or ""
    char crypto[KM_CRYPTO_LEN];
    char mac[KM_MAC_LEN];
} slot_t;

static struct {
    SemaphoreHandle_t gate;      // held by whoever has a job submitted
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock;      // everything below
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *job;
    bool bg_login;               // no tokens at the start: sign in without being asked
    bool stack_logged;
    bool caps_turn;              // a round went by: read one unit's profile
    int64_t last_ms;             // the end of the last request
    km_budget_t budget;

    // The account
    bool loaded, checked, stopped;
    uint32_t gen;                // counts starts, stops and new records
    uint32_t session;            // counts starts and stops
    bool ca;
    char who[9];                 // which account the tokens are for
    char *access, *refresh;
    int64_t access_ms;
    int32_t life_s;
    km_ladder_t ladder;
    int64_t ladder_ms;           // when it was refused, or read from the store
    int64_t next_login_ms, next_renew_ms;
    kb_account_state_t reported;
    km_tries_t tries;
    km_rec_t *recs;
    int n_recs;
    int64_t list_ms;             // when the service last gave the list, 0 not since the start

    // From a person's sign-in, until kb_core starts the account with it.
    struct {
        char *access, *refresh;
        int32_t life_s;
        int64_t at_ms;
        char who[9];
    } fresh;

    slot_t *slot[KC_MAX_UNITS];
} g;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int64_t unix_now(void)
{
    return kb_core_clock_synced() ? (int64_t)time(NULL) : 0;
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

static void recs_free(km_rec_t *recs, int n)
{
    if (recs) {
        memset(recs, 0, sizeof(*recs) * (size_t)n); // local passwords
        free(recs);
    }
}

static const char *str(const cJSON *o, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
    return s ? s : "";
}

void kc_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
    }
}

// ---- What is kept -----------------------------------------------------------------------
//
// Everything here with the lock held, saving included: a sign-out comes
// either before a save, which then doesn't happen, or after it, and erases it.

// Tokens belong to one account at one service.
static void who_is(const char *user, bool ca, char out[9])
{
    char s[128];
    int n = snprintf(s, sizeof(s), "%s:%s", ca ? "CA" : "US", user);
    n = n < (int)sizeof(s) ? n : (int)sizeof(s) - 1;
    for (int i = 0; i < n; i++) {
        s[i] = (char)tolower((unsigned char)s[i]);
    }
    uint8_t h[KB_SHA256_LEN] = {0};
    kb_sha256(s, (size_t)n, h);
    snprintf(out, 9, "%02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
}

static void tokens_forget(void)
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    g.access = g.refresh = NULL;
}

static void put_str(cJSON *t, const char *key, const char *value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(t, key);
    if (value) {
        cJSON_AddStringToObject(t, key, value);
    }
}

static void save(void)
{
    if (g.stopped || !g.loaded) {
        return;
    }
    cJSON *t = kb_core_account_tokens_load(KM_INTEGRATION_ID);
    t = cJSON_IsObject(t) ? t : (cJSON_Delete(t), cJSON_CreateObject());
    if (!t) {
        return;
    }
    put_str(t, "who", g.who);
    put_str(t, "refresh", g.ca ? NULL : g.refresh);
    put_str(t, "token", g.ca ? g.access : NULL);
    cJSON_DeleteItemFromObjectCaseSensitive(t, "refused");
    cJSON_DeleteItemFromObjectCaseSensitive(t, "next");
    if (g.ladder.count) {
        cJSON_AddNumberToObject(t, "refused", g.ladder.count);
        cJSON_AddNumberToObject(t, "next", (double)g.ladder.next_s);
    }
    if (kb_core_account_tokens_save(KM_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, KM_BRAND ": could not store the cloud session");
    }
    cJSON_Delete(t);
}

static void load(const cJSON *doc)
{
    tokens_forget();
    recs_free(g.recs, g.n_recs);
    g.recs = NULL;
    g.n_recs = 0;
    g.list_ms = 0;
    g.ca = !strcmp(str(doc, "region"), "CA");
    who_is(str(doc, "user"), g.ca, g.who);
    const cJSON *units = cJSON_GetObjectItemCaseSensitive(doc, "units");
    int max = cJSON_IsArray(units) ? cJSON_GetArraySize(units) : 0;
    max = max < KC_MAX_UNITS ? max : KC_MAX_UNITS;
    if (max > 0 && (g.recs = calloc((size_t)max, sizeof(*g.recs))) != NULL) {
        g.n_recs = km_units_read(units, g.recs, max);
    }
    memset(&g.ladder, 0, sizeof(g.ladder));
    cJSON *t = kb_core_account_tokens_load(KM_INTEGRATION_ID);
    if (!strcmp(str(t, "who"), g.who)) {
        const char *token = str(t, g.ca ? "token" : "refresh");
        if (token[0]) {
            *(g.ca ? &g.access : &g.refresh) = strdup(token);
        }
        const cJSON *n = cJSON_GetObjectItemCaseSensitive(t, "refused");
        const cJSON *next = cJSON_GetObjectItemCaseSensitive(t, "next");
        g.ladder.count = cJSON_IsNumber(n) && n->valuedouble > 0 ? n->valueint : 0;
        g.ladder.next_s = g.ladder.count && cJSON_IsNumber(next) ? (int64_t)next->valuedouble : 0;
    }
    cJSON_Delete(t);
    g.access_ms = g.ladder_ms = now_ms();
    g.next_login_ms = g.next_renew_ms = 0;
    g.loaded = g.checked = true;
    g.stopped = false;
    g.gen++;
    g.session++;
}

bool kc_signed_in(void)
{
    if (!g.lock) {
        return false;
    }
    lock();
    if (!g.checked) {
        // Units may be polled before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(KM_INTEGRATION_ID);
        if (cJSON_IsObject(doc)) {
            load(doc);
        }
        g.checked = true;
        cJSON_Delete(doc);
    }
    bool in = g.loaded && !g.stopped;
    unlock();
    return in;
}

km_via_t kc_via(void)
{
    lock();
    km_via_t v = g.ca ? KM_VIA_CA : KM_VIA_US;
    unlock();
    return v;
}

uint32_t kc_gen(void)
{
    lock();
    uint32_t n = g.gen;
    unlock();
    return n;
}

static void report(kb_account_state_t state, const char *err)
{
    lock();
    bool tell = !g.stopped && g.loaded && (g.reported != state || state == KB_ACCOUNT_ERROR);
    if (tell) {
        g.reported = state;
    }
    unlock();
    if (tell) {
        kb_core_account_set_state(KM_INTEGRATION_ID, state, err);
    }
}

// Tokens the session got by itself; false when it ended meanwhile.
static bool tokens_take(uint32_t session, char *access, char *refresh, bool reset_ladder)
{
    lock();
    bool ok = !g.stopped && g.session == session;
    if (ok) {
        tokens_forget();
        g.access = access;
        g.refresh = refresh;
        g.access_ms = now_ms();
        g.life_s = km_jwt_life(access);
        if (reset_ladder) {
            memset(&g.ladder, 0, sizeof(g.ladder));
        }
        save();
    }
    unlock();
    if (!ok) {
        wipe_free(access);
        wipe_free(refresh);
    }
    return ok;
}

// ---- HTTPS --------------------------------------------------------------------------------

typedef struct {
    const char *what;            // for the log, which never gets a path: it holds a serial
    const char *host, *path;
    const char *body;            // NULL for a GET
    const char *token;           // a bearer token (v3)
    km_tree_t *tree;             // read the reply into this instead of keeping it
    bool command;                // may use the part of the budget kept from reads
    int64_t deadline_ms;
    // The answer. A status of 0 means there was none.
    int status;
    char *resp;                  // malloc'd, NUL-terminated
    size_t len;
    int64_t remaining, reset, retry_after; // -1 when not given
} req_t;

// One connection for the requests of one round or job: one TLS handshake
// instead of one each. It holds a TLS slot as long as it is open.
typedef struct {
    esp_http_client_handle_t c;
    const char *host;
    bool slot;
    bool open;                   // connected, and the last answer allows another request
    int64_t since_ms;
    req_t *req;
} conn_t;

static void conn_drop(conn_t *k)
{
    if (k->c) {
        esp_http_client_close(k->c);
        esp_http_client_cleanup(k->c);
        k->c = NULL;
    }
    k->open = false;
}

static void conn_close(conn_t *k)
{
    conn_drop(k);
    if (k->slot) {
        kb_core_tls_release();
        k->slot = false;
    }
}

static int64_t header_number(const char *s)
{
    return s && isdigit((unsigned char)s[0]) ? strtoll(s, NULL, 10) : -1;
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    conn_t *k = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_HEADER || !k->req || !evt->header_key) {
        return ESP_OK;
    }
    if (!strcasecmp(evt->header_key, "x-ratelimit-remaining")) {
        k->req->remaining = header_number(evt->header_value);
    } else if (!strcasecmp(evt->header_key, "x-ratelimit-reset")) {
        k->req->reset = header_number(evt->header_value);
    } else if (!strcasecmp(evt->header_key, "retry-after")) {
        k->req->retry_after = header_number(evt->header_value);
    }
    return ESP_OK;
}

static int time_left(const req_t *r)
{
    int64_t left = r->deadline_ms - now_ms();
    return left < 1 ? 1 : left < HTTP_TIMEOUT_MS ? (int)left : HTTP_TIMEOUT_MS;
}

// Wait for the gap and the budget. ESP_ERR_NOT_FINISHED when that would take
// longer than the request has.
static esp_err_t wait_turn(conn_t *k, const req_t *r, char *err, size_t err_len)
{
    for (;;) {
        int64_t now = now_ms();
        lock();
        int64_t wait = km_budget_wait(&g.budget, now, r->command);
        int64_t gap = g.last_ms ? g.last_ms + GAP_MS - now : 0;
        unlock();
        wait = gap > wait ? gap : wait;
        if (wait <= 0) {
            return ESP_OK;
        }
        if (now + wait >= r->deadline_ms) {
            snprintf(err, err_len, "Too many requests, waiting %d s", (int)(wait / 1000) + 1);
            return ESP_ERR_NOT_FINISHED;
        }
        if (wait > 2 * GAP_MS) {
            conn_close(k); // others may need the slot
        }
        vTaskDelay(pdMS_TO_TICKS(wait) + 1);
    }
}

static esp_err_t read_reply(esp_http_client_handle_t c, req_t *r, bool *too_long)
{
    size_t cap = r->tree ? CHUNK : FIRST_BUFFER;
    char *buf = malloc(cap);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = ESP_OK;
    size_t len = 0;
    for (;;) {
        if (now_ms() >= r->deadline_ms) {
            e = ESP_ERR_TIMEOUT;
            break;
        }
        if (r->tree) {
            len = 0;
        } else if (len + 1 == cap) {
            if (cap >= RESP_CAP) {
                *too_long = !esp_http_client_is_complete_data_received(c);
                break;
            }
            char *b = realloc(buf, cap * 2);
            if (!b) {
                e = ESP_ERR_NO_MEM;
                break;
            }
            buf = b;
            cap *= 2;
        }
        esp_http_client_set_timeout_ms(c, time_left(r));
        int n = esp_http_client_read(c, buf + len, (int)(r->tree ? cap : cap - 1 - len));
        if (n < 0) {
            e = esp_http_client_is_complete_data_received(c) ? ESP_OK : ESP_FAIL;
            break;
        }
        if (n == 0) {
            break;
        }
        if (r->tree) {
            km_tree_feed(r->tree, buf, (size_t)n);
            if (km_tree_bytes(r->tree) >= KM_TREE_MAX_BYTES) {
                *too_long = true;
                break;
            }
        } else {
            len += (size_t)n;
        }
    }
    if (r->tree || e != ESP_OK || *too_long) {
        memset(buf, 0, cap);
        free(buf);
    } else {
        buf[len] = '\0';
        r->resp = buf;
        r->len = len;
    }
    return e;
}

// One request. ESP_OK when an answer came, whatever its status.
static esp_err_t https(conn_t *k, req_t *r, char *err, size_t err_len)
{
    r->status = 0;
    r->resp = NULL;
    r->len = 0;
    r->remaining = r->reset = r->retry_after = -1;
    esp_err_t e = wait_turn(k, r, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    char *auth = r->token ? malloc(strlen(r->token) + 8) : NULL;
    if (r->token && !auth) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!k->slot) {
        int left = time_left(r);
        if (!kb_core_tls_acquire((uint32_t)(left < TLS_WAIT_MS ? left : TLS_WAIT_MS))) {
            free(auth);
            snprintf(err, err_len, "Too many secure connections");
            return ESP_ERR_NOT_FINISHED;
        }
        k->slot = true;
        k->since_ms = now_ms();
    }
    if (k->c && k->host != r->host) {
        conn_drop(k);
    }
    char url[192];
    snprintf(url, sizeof(url), "https://%s%s", r->host, r->path);
    esp_http_client_method_t method = r->body ? HTTP_METHOD_POST : HTTP_METHOD_GET;
    if (!k->c) {
        char agent[48]; // the app description holds at most 31 characters of version
        snprintf(agent, sizeof(agent), "KazeBridge32/%s", esp_app_get_description()->version);
        esp_http_client_config_t cfg = {
            .url = url,
            .method = method,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = agent,
            .buffer_size = 1024,
            .buffer_size_tx = 2048, // the bearer token goes in a header
            .disable_auto_redirect = true,
            .event_handler = on_event,
            .user_data = k,
        };
        k->c = esp_http_client_init(&cfg);
        k->host = r->host;
        k->open = false;
    } else {
        // Same host: the connection stays.
        esp_http_client_set_url(k->c, url);
        esp_http_client_set_method(k->c, method);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        free(auth);
        conn_close(k);
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Accept", "application/json, text/plain, */*");
    if (r->host == HOST_US) {
        esp_http_client_set_header(c, "x-app-version", KM_V3_APP_VERSION);
    }
    if (r->body) {
        esp_http_client_set_header(c, "Content-Type", "application/json");
    } else {
        esp_http_client_delete_header(c, "Content-Type");
    }
    if (auth) {
        sprintf(auth, "Bearer %s", r->token);
        esp_http_client_set_header(c, "Authorization", auth);
        wipe_free(auth);
    } else {
        esp_http_client_delete_header(c, "Authorization");
    }

    int blen = r->body ? (int)strlen(r->body) : 0;
    bool reused = k->open;
    int tls_code = 0, tls_flags = 0;
    k->req = r;
    for (;;) {
        lock();
        km_budget_spent(&g.budget, now_ms());
        unlock();
        esp_http_client_set_timeout_ms(c, time_left(r));
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, r->body, blen) != blen) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK) {
            esp_http_client_set_timeout_ms(c, time_left(r));
            int64_t h = esp_http_client_fetch_headers(c);
            e = h == -ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : h < 0 ? ESP_FAIL : ESP_OK;
        }
        // The service may close a kept connection before it reads another
        // request: connect again, once. One that isn't answered in time may
        // have been read, and isn't repeated.
        if (e == ESP_OK || e == ESP_ERR_TIMEOUT || !reused) {
            break;
        }
        esp_http_client_close(c);
        reused = false;
    }
    bool too_long = false;
    if (e == ESP_OK) {
        r->status = esp_http_client_get_status_code(c);
        e = read_reply(c, r, &too_long);
    } else {
        esp_http_client_get_and_clear_last_tls_error(c, &tls_code, &tls_flags);
    }
    k->req = NULL;
    k->open = e == ESP_OK && !too_long && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    int64_t now = now_ms(), unix_s = unix_now();
    lock();
    g.last_ms = now;
    km_budget_reply(&g.budget, r->status, (int)r->remaining, r->reset, r->retry_after, now, unix_s);
    unlock();
    if (e != ESP_OK || too_long) {
        r->status = 0;
        if (tls_code || tls_flags) {
            ESP_LOGW(TAG_HTTP, KM_BRAND ": %s: no secure connection (-0x%04x, certificate flags 0x%x)", r->what,
                     (unsigned)abs(tls_code), (unsigned)tls_flags);
        } else {
            ESP_LOGW(TAG_HTTP, KM_BRAND ": %s: %s", r->what, too_long ? "reply too long" : esp_err_to_name(e));
        }
        snprintf(err, err_len, "%s",
                 too_long                ? "Reply too long"
                 : e == ESP_ERR_NO_MEM   ? "Out of memory"
                 : e == ESP_ERR_TIMEOUT  ? "The cloud didn't answer"
                                         : "Cloud unreachable");
        return too_long ? ESP_ERR_INVALID_SIZE : e;
    }
    if (r->status == 429) {
        ESP_LOGW(TAG, KM_BRAND ": the cloud's request limit is reached; pausing");
    }
    return ESP_OK;
}

// The reply as JSON; its text is wiped, since some carry tokens.
static cJSON *reply_json(req_t *r)
{
    cJSON *root = r->resp ? km_json(r->resp, r->len) : NULL;
    if (r->resp) {
        memset(r->resp, 0, r->len);
        free(r->resp);
        r->resp = NULL;
    }
    return root;
}

// ---- Sign-in --------------------------------------------------------------------------------

static void refusal_text(km_sign_t v, int status, char *err, size_t err_len)
{
    switch (v) {
    case KM_SIGN_OK:
        break;
    case KM_SIGN_REFUSED:
        snprintf(err, err_len, "Wrong email or password, or too many tries (HTTP %d)", status);
        break;
    case KM_SIGN_LOCKED:
        snprintf(err, err_len, "Too many sign-ins (HTTP %d)", status);
        break;
    case KM_SIGN_COUNTRY:
        snprintf(err, err_len, "HTTP %d: is it an account of the other country?", status);
        break;
    default:
        snprintf(err, err_len, "Sign-in failed (HTTP %d)", status);
        break;
    }
}

// Sign in to Comfort. *status is 0 when no answer came.
static km_sign_t login_us(conn_t *k, const char *user, const char *password, int64_t deadline, char **access,
                          char **refresh, int *status, char *err, size_t err_len)
{
    *access = *refresh = NULL;
    *status = 0;
    char *body = km_sign_in_body(user, password, KM_V3_APP_VERSION);
    if (!body) {
        snprintf(err, err_len, "Out of memory");
        return KM_SIGN_TROUBLE;
    }
    req_t r = {.what = "sign-in", .host = HOST_US, .path = "/v3/login", .body = body, .command = true,
               .deadline_ms = deadline};
    esp_err_t e = https(k, &r, err, err_len);
    wipe_free(body);
    *status = r.status;
    if (e != ESP_OK) {
        return KM_SIGN_TROUBLE;
    }
    cJSON *root = reply_json(&r);
    km_sign_t v = km_v3_sign_verdict(r.status, root);
    if (v == KM_SIGN_OK && !km_v3_tokens(root, access, refresh)) {
        v = KM_SIGN_TROUBLE;
    }
    char why[40];
    km_v3_error(root, why, sizeof(why));
    cJSON_Delete(root);
    if (v != KM_SIGN_OK) {
        ESP_LOGI(TAG, KM_BRAND ": sign-in answered HTTP %d%s%s", r.status, why[0] ? ", " : "", why);
        refusal_text(v, r.status, err, err_len);
    }
    return v;
}

// Sign in to kumo cloud, whose answer is everything about the account. The
// service is known to refuse a first sign-in that works when repeated, so
// one that isn't answered with the units is repeated once.
static km_sign_t login_ca(conn_t *k, const char *user, const char *password, int64_t deadline, int again_ms,
                          km_tree_t **tree, int *status, char *err, size_t err_len)
{
    *tree = NULL;
    *status = 0;
    char *body = km_sign_in_body(user, password, KM_V2_APP_VERSION);
    km_sign_t v = KM_SIGN_TROUBLE;
    snprintf(err, err_len, "Out of memory");
    for (int attempt = 0; body && attempt < 2; attempt++) {
        if (attempt) {
            if (now_ms() + again_ms + 5000 > deadline) {
                break;
            }
            ESP_LOGI(TAG, KM_BRAND ": sign-in answered HTTP %d; trying once more", *status);
            vTaskDelay(pdMS_TO_TICKS(again_ms));
        }
        km_tree_t *t = km_tree_new(KC_MAX_UNITS);
        if (!t) {
            snprintf(err, err_len, "Out of memory");
            v = KM_SIGN_TROUBLE;
            break;
        }
        req_t r = {.what = "sign-in", .host = HOST_CA, .path = "/login/v2", .body = body, .tree = t, .command = true,
                   .deadline_ms = deadline};
        esp_err_t e = https(k, &r, err, err_len);
        *status = r.status;
        v = e == ESP_OK ? km_tree_verdict(r.status, t) : KM_SIGN_TROUBLE;
        if (v == KM_SIGN_OK) {
            ESP_LOGI(TAG, KM_BRAND ": sign-in reply of %u bytes read", (unsigned)km_tree_bytes(t));
            *tree = t;
            break;
        }
        km_tree_free(t);
        if (e == ESP_OK) {
            refusal_text(v, r.status, err, err_len);
        }
        if (v == KM_SIGN_LOCKED || e == ESP_ERR_NOT_FINISHED || e == ESP_ERR_NO_MEM) {
            break;
        }
    }
    wipe_free(body);
    return v;
}

static const char *plural(int n)
{
    return n == 1 ? "" : "s";
}

// The units of a renewed sign-in's tree over what the account had.
static void adopt_tree(uint32_t session, km_tree_t *tree)
{
    int n = 0;
    int left_out = km_tree_left_out(tree);
    km_rec_t *recs = km_tree_take(tree, &n);
    km_rec_t *merged = calloc(KC_MAX_UNITS, sizeof(*merged));
    cJSON *doc = kb_core_account_doc(KM_INTEGRATION_ID);
    cJSON *units = merged ? km_units_merge(cJSON_GetObjectItemCaseSensitive(doc, "units"), recs, n, NULL, 0,
                                           KC_MAX_UNITS)
                          : NULL;
    if (units) {
        int got = km_units_read(units, merged, KC_MAX_UNITS);
        lock();
        if (!g.stopped && g.session == session) {
            recs_free(g.recs, g.n_recs);
            g.recs = merged;
            g.n_recs = got;
            g.list_ms = now_ms();
            g.gen++;
            merged = NULL;
        }
        unlock();
    }
    if (left_out) {
        ESP_LOGW(TAG, KM_BRAND ": %d unit%s more than this bridge keeps", left_out, plural(left_out));
    }
    cJSON_Delete(units);
    cJSON_Delete(doc);
    recs_free(merged, KC_MAX_UNITS);
    recs_free(recs, n);
}

// Sign in again with the stored login, unless it was refused, or tried, too
// recently.
static esp_err_t login_stored(conn_t *k, int64_t deadline, char *err, size_t err_len)
{
    int64_t now = now_ms(), unix_s = unix_now();
    int64_t end = now + LOGIN_MS;
    deadline = deadline > end ? end : deadline;
    lock();
    uint32_t session = g.session;
    bool ca = g.ca;
    int64_t wait_s = km_ladder_wait(&g.ladder, unix_s, (now - g.ladder_ms) / 1000);
    bool too_soon = now < g.next_login_ms;
    if (!wait_s && !too_soon) {
        g.next_login_ms = now + LOGIN_GAP_MS;
    }
    unlock();
    if (wait_s) {
        snprintf(err, err_len, "Sign-in refused; next try in %d min", (int)(wait_s / 60) + 1);
        return ESP_ERR_INVALID_STATE;
    }
    if (too_soon) {
        snprintf(err, err_len, "Signing in to the cloud again later");
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_core_account_doc(KM_INTEGRATION_ID);
    const char *user = str(doc, "user"), *password = str(doc, "pass");
    if (!user[0] || !password[0]) {
        cJSON_Delete(doc);
        snprintf(err, err_len, "Not signed in");
        report(KB_ACCOUNT_ERROR, err);
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, KM_BRAND ": signing in with the stored account");
    char *access = NULL, *refresh = NULL;
    km_tree_t *tree = NULL;
    int status = 0;
    km_sign_t v = ca ? login_ca(k, user, password, deadline, 5000, &tree, &status, err, err_len)
                     : login_us(k, user, password, deadline, &access, &refresh, &status, err, err_len);
    cJSON_Delete(doc);
    if (v == KM_SIGN_OK) {
        access = ca ? strdup(km_tree_token(tree)) : access;
        bool ok = access && tokens_take(session, access, refresh, true);
        if (ok && ca) {
            adopt_tree(session, tree);
        }
        km_tree_free(tree);
        if (!ok) {
            snprintf(err, err_len, access ? "Signed out" : "Out of memory");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGI(TAG, KM_BRAND ": signed in to the cloud");
        report(KB_ACCOUNT_CONNECTED, NULL);
        return ESP_OK;
    }
    bool refused = v == KM_SIGN_REFUSED || v == KM_SIGN_LOCKED;
    lock();
    if (g.session == session && !g.stopped) {
        if (refused) {
            // A token there may be is kept: it can be good still, when only
            // the list was wanted, or the refusal is the service's mistake.
            km_ladder_refused(&g.ladder, unix_now());
            g.ladder_ms = now_ms();
            save();
        } else if (!status) {
            // It never got there: that costs the account nothing.
            g.next_login_ms = now_ms() + NO_CONNECTION_GAP_MS;
        }
    }
    int count = g.ladder.count;
    int step = km_ladder_step(count);
    // One refusal may only mean that sign-ins came too fast.
    bool tell = !refused || count > 1 || g.reported != KB_ACCOUNT_CONNECTED;
    unlock();
    if (refused) {
        ESP_LOGW(TAG, KM_BRAND ": the cloud refused the stored login (%d in a row); next try in %d min", count,
                 step / 60);
    } else {
        ESP_LOGW(TAG, KM_BRAND ": cloud sign-in failed: %s", err);
    }
    if (tell) {
        report(KB_ACCOUNT_ERROR, err);
    }
    return ESP_ERR_INVALID_STATE;
}

// New tokens for the refresh token (US).
static esp_err_t renew(conn_t *k, const char *refresh, int64_t deadline, char *err, size_t err_len)
{
    lock();
    uint32_t session = g.session;
    unlock();
    char *body = km_v3_refresh_body(refresh);
    if (!body) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    req_t r = {.what = "token renewal", .host = HOST_US, .path = "/v3/refresh", .body = body, .command = true,
               .deadline_ms = deadline};
    esp_err_t e = https(k, &r, err, err_len);
    wipe_free(body);
    if (e != ESP_OK) {
        return e;
    }
    cJSON *root = reply_json(&r);
    char *access = NULL, *fresh = NULL;
    bool ok = r.status >= 200 && r.status < 300 && km_v3_tokens(root, &access, &fresh);
    cJSON_Delete(root);
    if (ok) {
        if (!tokens_take(session, access, fresh, false)) {
            snprintf(err, err_len, "Signed out");
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGD(TAG, KM_BRAND ": cloud session renewed");
        return ESP_OK;
    }
    if (r.status == 400 || r.status == 401 || r.status == 403) {
        // Its month is over, or the service ended it. The password is next.
        ESP_LOGI(TAG, KM_BRAND ": the cloud ended the session (HTTP %d)", r.status);
        lock();
        if (g.session == session) {
            tokens_forget();
            save();
        }
        unlock();
        return login_stored(k, deadline, err, err_len);
    }
    snprintf(err, err_len, "Session renewal failed (HTTP %d)", r.status);
    return ESP_FAIL;
}

// A copy of the session's token, renewed when it is about to end.
static esp_err_t session_token(conn_t *k, int64_t deadline, char **out, char *err, size_t err_len)
{
    *out = NULL;
    int64_t now = now_ms();
    lock();
    bool in = g.loaded && !g.stopped, ca = g.ca;
    int64_t age = now - g.access_ms;
    int64_t life = ca ? CA_TOKEN_MS : (g.life_s > 0 ? g.life_s : LIFE_UNKNOWN_S) * 1000LL;
    int64_t early = ca ? 0 : life / 4 < RENEW_EARLY_S * 1000LL ? life / 4 : RENEW_EARLY_S * 1000LL;
    bool good = in && g.access && age < life - early;
    // Still usable when it can't be renewed now.
    bool usable = in && g.access && (ca || age < life);
    char *refresh = in && !good && g.refresh ? strdup(g.refresh) : NULL;
    unlock();
    if (!in) {
        snprintf(err, err_len, "Not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = good ? ESP_OK
                  : refresh ? renew(k, refresh, deadline, err, err_len)
                            : login_stored(k, deadline, err, err_len);
    wipe_free(refresh);
    if (e != ESP_OK && !usable) {
        return e;
    }
    lock();
    bool have = !g.stopped && g.access;
    *out = have ? strdup(g.access) : NULL;
    unlock();
    if (!*out) {
        snprintf(err, err_len, have ? "Out of memory" : "Not signed in");
        return have ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

// The service refused a token that should have been good. False when that
// happened only just now: then it isn't the token.
static bool token_refused(void)
{
    int64_t now = now_ms();
    lock();
    bool again = now >= g.next_renew_ms;
    if (again) {
        g.next_renew_ms = now + LOGIN_GAP_MS;
        wipe_free(g.access);
        g.access = NULL;
    }
    unlock();
    return again;
}

// ---- The US service ---------------------------------------------------------------------------

// A request to v3, with `token`, or with the session's when that is NULL. On
// ESP_OK, *root is a successful answer. r->status is 0 when none came.
static esp_err_t us_call(conn_t *k, req_t *r, const char *token, cJSON **root, char *err, size_t err_len)
{
    *root = NULL;
    r->host = HOST_US;
    r->status = 0;
    for (int attempt = 0;; attempt++) {
        char *own = NULL;
        if (!token) {
            esp_err_t e = session_token(k, r->deadline_ms, &own, err, err_len);
            if (e != ESP_OK) {
                r->status = 0;
                return e;
            }
        }
        r->token = token ? token : own;
        esp_err_t e = https(k, r, err, err_len);
        r->token = NULL;
        wipe_free(own);
        if (e != ESP_OK) {
            return e;
        }
        *root = reply_json(r);
        if (r->status != 401 || token || attempt || !token_refused()) {
            break;
        }
        cJSON_Delete(*root);
        *root = NULL;
    }
    if (r->status >= 200 && r->status < 300 && *root) {
        if (!token) {
            report(KB_ACCOUNT_CONNECTED, NULL);
        }
        return ESP_OK;
    }
    char why[40];
    km_v3_error(*root, why, sizeof(why));
    cJSON_Delete(*root);
    *root = NULL;
    snprintf(err, err_len, "HTTP %d%s%s", r->status, why[0] ? ", " : "", why);
    return ESP_FAIL;
}

static esp_err_t us_get(conn_t *k, const char *what, const char *path, const char *token, int64_t deadline,
                        cJSON **root, int *status, char *err, size_t err_len)
{
    req_t r = {.what = what, .path = path, .deadline_ms = deadline, .command = token != NULL};
    esp_err_t e = us_call(k, &r, token, root, err, err_len);
    *status = r.status;
    return e;
}

// The account's units: its sites, and the zones of each.
static esp_err_t us_list(conn_t *k, const char *token, int64_t deadline, km_rec_t *recs, int *n, char *err,
                         size_t err_len)
{
    *n = 0;
    cJSON *root;
    int status;
    esp_err_t e = us_get(k, "list of sites", "/v3/sites/", token, deadline, &root, &status, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    char(*sites)[KM_SITE_LEN] = calloc(MAX_SITES, KM_SITE_LEN);
    int ns = sites ? km_v3_sites(root, sites, MAX_SITES) : 0;
    cJSON_Delete(root);
    for (int i = 0; i < ns && e == ESP_OK; i++) {
        char path[80];
        snprintf(path, sizeof(path), "/v3/sites/%s/zones", sites[i]);
        e = us_get(k, "list of units", path, token, deadline, &root, &status, err, err_len);
        if (e == ESP_OK) {
            *n = km_v3_zones(root, recs, *n, KC_MAX_UNITS);
            cJSON_Delete(root);
        }
    }
    free(sites);
    if (e == ESP_OK) {
        ESP_LOGI(TAG, KM_BRAND ": %d unit%s at %d site%s", *n, plural(*n), ns, plural(ns));
    }
    return e;
}

// Units registered before the Comfort app have local passwords that only the
// older service still hands out: a frozen copy. Asked at a person's sign-in
// and never otherwise; whatever it answers says nothing about the password.
static void us_local_passwords(conn_t *k, const char *user, const char *password, int64_t deadline, km_rec_t *recs,
                               int *n, bool listed)
{
    char *body = km_sign_in_body(user, password, KM_V2_APP_VERSION);
    km_tree_t *t = body ? km_tree_new(KC_MAX_UNITS) : NULL;
    if (!t) {
        wipe_free(body);
        return;
    }
    ESP_LOGI(TAG, KM_BRAND ": asking the older Kumo Cloud service for local passwords");
    char err[64] = "";
    req_t r = {.what = "older service", .host = HOST_OLD_US, .path = "/login", .body = body, .tree = t,
               .command = true, .deadline_ms = deadline};
    esp_err_t e = https(k, &r, err, sizeof(err));
    wipe_free(body);
    const km_rec_t *old;
    int n_old = 0, pairs = 0;
    if (e == ESP_OK && km_tree_verdict(r.status, t) == KM_SIGN_OK) {
        n_old = km_tree_units(t, &old);
        if (!listed) {
            // Comfort's own list couldn't be read: better these than none.
            for (; *n < n_old && *n < KC_MAX_UNITS; (*n)++) {
                recs[*n] = old[*n];
                pairs += recs[*n].pass[0] != '\0';
            }
            n_old = 0;
        }
        for (int i = 0; i < n_old; i++) {
            for (int j = 0; j < *n; j++) {
                if (strcasecmp(recs[j].serial, old[i].serial) != 0) {
                    continue;
                }
                pairs += old[i].pass[0] != '\0';
                memcpy(recs[j].pass, old[i].pass, sizeof(recs[j].pass));
                memcpy(recs[j].crypto, old[i].crypto, sizeof(recs[j].crypto));
                memcpy(recs[j].mac, old[i].mac, sizeof(recs[j].mac));
                recs[j].has_caps = old[i].has_caps;
                recs[j].caps = old[i].caps;
            }
        }
        ESP_LOGI(TAG, KM_BRAND ": the older service has local passwords for %d of %d unit%s", pairs, *n, plural(*n));
    } else {
        if (e == ESP_OK) {
            snprintf(err, sizeof(err), "HTTP %d", r.status);
        }
        ESP_LOGI(TAG, KM_BRAND ": the older service has nothing for this account (%s)", err);
    }
    km_tree_free(t);
}

// ---- Units --------------------------------------------------------------------------------------

static slot_t *slot_of(const char *serial) // with the lock held
{
    for (int i = 0; i < KC_MAX_UNITS; i++) {
        if (g.slot[i] && !strcmp(g.slot[i]->serial, serial)) {
            return g.slot[i];
        }
    }
    return NULL;
}

// What came of reading a unit. `all`: the service couldn't be reached at
// all, so every unit that waits gets the same answer.
static void read_done(const char *serial, esp_err_t e, const km_state_t *st, const char *model, const char *err,
                      bool all)
{
    int64_t now = now_ms();
    lock();
    for (int i = 0; i < KC_MAX_UNITS; i++) {
        slot_t *s = g.slot[i];
        if (!s || (strcmp(s->serial, serial) != 0 && !(all && s->due))) {
            continue;
        }
        s->due = false;
        s->r.seq++;
        s->r.at_ms = now;
        s->r.ok = e == ESP_OK;
        if (e == ESP_OK) {
            s->r.st = *st;
            snprintf(s->r.model, sizeof(s->r.model), "%s", model[0] ? model : s->r.model);
            s->r.err[0] = '\0';
        } else {
            snprintf(s->r.err, sizeof(s->r.err), "%s", err);
        }
    }
    unlock();
}

// Read one unit. *reached is false when no answer came, or no session.
static esp_err_t read_state(conn_t *k, const char *serial, bool command, int64_t deadline, km_state_t *st,
                            char model[KM_MODEL_LEN], bool *reached, char *err, size_t err_len)
{
    model[0] = '\0';
    *reached = false;
    km_via_t via = kc_via();
    char what[32];
    snprintf(what, sizeof(what), "status of %s", km_tail(serial));
    if (via == KM_VIA_US) {
        char path[80];
        snprintf(path, sizeof(path), "/v3/devices/%s", serial);
        req_t r = {.what = what, .path = path, .deadline_ms = deadline, .command = command};
        cJSON *root;
        esp_err_t e = us_call(k, &r, NULL, &root, err, err_len);
        *reached = r.status != 0;
        if (e == ESP_OK && !km_v3_device(root, st, model)) {
            snprintf(err, err_len, "Unreadable status");
            e = ESP_ERR_INVALID_RESPONSE;
        }
        cJSON_Delete(root);
        return e;
    }
    for (int attempt = 0;; attempt++) {
        char *token;
        esp_err_t e = session_token(k, deadline, &token, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        char *body = km_v2_query(token, serial);
        wipe_free(token);
        if (!body) {
            snprintf(err, err_len, "Out of memory");
            return ESP_ERR_NO_MEM;
        }
        req_t r = {.what = what, .host = HOST_CA, .path = "/getDeviceUpdates", .body = body, .command = command,
                   .deadline_ms = deadline};
        e = https(k, &r, err, err_len);
        wipe_free(body);
        if (e != ESP_OK) {
            return e;
        }
        cJSON *root = reply_json(&r);
        km_v2_t v = km_v2_status(r.status, root, st);
        cJSON_Delete(root);
        if (v == KM_V2_OK) {
            *reached = true;
            report(KB_ACCOUNT_CONNECTED, NULL);
            return ESP_OK;
        }
        if (v == KM_V2_TOKEN && !attempt && token_refused()) {
            ESP_LOGI(TAG, KM_BRAND ": the cloud ended the session (HTTP %d)", r.status);
            continue;
        }
        *reached = v != KM_V2_TOKEN;
        snprintf(err, err_len, v == KM_V2_TOKEN ? "Session refused (HTTP %d)" : "Unreadable status (HTTP %d)",
                 r.status);
        return ESP_ERR_INVALID_RESPONSE;
    }
}

static void log_odd(const char *serial, const km_state_t *st)
{
    if (st->odd[0]) {
        ESP_LOGW(TAG, KM_BRAND ": %s reports a word not known here: %s", km_tail(serial), st->odd);
    }
}

// What a unit in the US can do, from its profile, narrowed by its settings.
static void read_caps(conn_t *k, const char *serial)
{
    char path[80], what[32], err[64] = "";
    snprintf(what, sizeof(what), "profile of %s", km_tail(serial));
    snprintf(path, sizeof(path), "/v3/devices/%s/profile", serial);
    int64_t deadline = now_ms() + READ_MS;
    cJSON *root;
    int status;
    km_profile_t p;
    km_limits_t lim;
    char mac[KM_MAC_LEN] = "", fw[KM_FW_LEN] = "";
    km_limits_init(&lim);
    esp_err_t e = us_get(k, what, path, NULL, deadline, &root, &status, err, sizeof(err));
    bool ok = e == ESP_OK && km_profile(root, &p);
    cJSON_Delete(root);
    if (ok) {
        snprintf(what, sizeof(what), "settings of %s", km_tail(serial));
        snprintf(path, sizeof(path), "/v3/devices/%s/status", serial);
        e = us_get(k, what, path, NULL, deadline, &root, &status, err, sizeof(err));
        if (e == ESP_OK) {
            km_v3_limits(root, &lim, mac, fw);
            cJSON_Delete(root);
        }
    } else {
        ESP_LOGW(TAG, KM_BRAND ": profile of %s not read: %s", km_tail(serial), err[0] ? err : "unreadable");
    }
    lock();
    slot_t *s = slot_of(serial);
    if (s) {
        s->need_caps = false;
        s->caps_ms = now_ms();
        if (ok && e == ESP_OK) {
            km_caps_make(&p, &lim, &s->r.caps);
            memcpy(s->r.mac, mac, sizeof(s->r.mac));
            memcpy(s->r.fw, fw, sizeof(s->r.fw));
            s->r.caps_seq++;
        } else {
            s->caps_ms -= CAPS_MS - CAPS_RETRY_MS;
        }
    }
    unlock();
}

// One request of the readings that are due. Returns 0 when it did something,
// otherwise the time until there is something to do, or -1 for nothing.
static int64_t read_next(conn_t *k)
{
    int64_t now = now_ms();
    char serial[KM_SERIAL_LEN] = "";
    bool caps = false;
    lock();
    bool in = g.loaded && !g.stopped, us = !g.ca;
    slot_t *pick = NULL;
    for (int i = 0; in && i < KC_MAX_UNITS; i++) {
        slot_t *s = g.slot[i];
        if (s && s->due && (!pick || s->r.at_ms < pick->r.at_ms)) {
            pick = s;
        }
    }
    if (pick) {
        caps = us && pick->need_caps;
    } else if (g.caps_turn) {
        g.caps_turn = false;
        for (int i = 0; in && us && i < KC_MAX_UNITS; i++) {
            slot_t *s = g.slot[i];
            if (s && s->asked_ms && now - s->asked_ms < ACTIVE_MS && (!s->caps_ms || now - s->caps_ms >= CAPS_MS) &&
                (!pick || s->caps_ms < pick->caps_ms)) {
                pick = s;
                caps = true;
            }
        }
    }
    int64_t wait = pick ? km_budget_wait(&g.budget, now, false) : -1;
    if (pick) {
        memcpy(serial, pick->serial, sizeof(serial));
        g.caps_turn = g.caps_turn || (wait <= 0 && !caps) || (wait > 0 && !pick->due);
    }
    unlock();
    if (!pick || wait > 0) {
        return wait;
    }
    if (k->slot && now - k->since_ms > SLOT_HOLD_MS) {
        conn_close(k);
    }
    if (caps) {
        read_caps(k, serial);
        return 0;
    }
    km_state_t st;
    char model[KM_MODEL_LEN], err[64] = "";
    bool reached;
    esp_err_t e = read_state(k, serial, false, now + READ_MS, &st, model, &reached, err, sizeof(err));
    if (e == ESP_OK) {
        log_odd(serial, &st);
    } else if (e == ESP_ERR_NOT_FINISHED) {
        return 1000; // no turn yet: still due
    }
    read_done(serial, e, &st, model, err, !reached);
    return 0;
}

// ---- Jobs -------------------------------------------------------------------------------------------

static void do_sign_in(conn_t *k, job_t *j)
{
    char *access = NULL, *refresh = NULL;
    int status = 0;
    int64_t now = now_ms();
    j->recs = calloc(KC_MAX_UNITS, sizeof(*j->recs));
    if (!j->recs) {
        snprintf(j->err, sizeof(j->err), "Out of memory");
        j->result = ESP_ERR_NO_MEM;
        return;
    }
    if (j->ca) {
        km_tree_t *tree;
        j->verdict = login_ca(k, j->user, j->password, j->deadline_ms, 2000, &tree, &status, j->err, sizeof(j->err));
        if (j->verdict == KM_SIGN_OK) {
            access = strdup(km_tree_token(tree));
            const km_rec_t *units;
            j->n = km_tree_units(tree, &units);
            j->n = j->n < KC_MAX_UNITS ? j->n : KC_MAX_UNITS;
            j->listed = true;
            memcpy(j->recs, units, sizeof(*units) * (size_t)j->n);
            if (km_tree_left_out(tree)) {
                ESP_LOGW(TAG, KM_BRAND ": %d unit(s) more than this bridge keeps", km_tree_left_out(tree));
            }
            km_tree_free(tree);
        }
    } else {
        int64_t end = now + HTTP_TIMEOUT_MS + 5000;
        j->verdict = login_us(k, j->user, j->password, end < j->deadline_ms ? end : j->deadline_ms, &access, &refresh,
                              &status, j->err, sizeof(j->err));
        if (j->verdict == KM_SIGN_OK) {
            char err[64];
            end = now_ms() + 10000;
            j->listed = us_list(k, access, end < j->deadline_ms ? end : j->deadline_ms, j->recs, &j->n, err,
                                sizeof(err)) == ESP_OK;
            if (!j->listed) {
                ESP_LOGW(TAG, KM_BRAND ": the list of units wasn't read: %s", err);
                j->n = 0;
            }
            end = now_ms() + HTTP_TIMEOUT_MS;
            end = end < j->deadline_ms ? end : j->deadline_ms;
            if (end - now_ms() >= 5000) {
                us_local_passwords(k, j->user, j->password, end, j->recs, &j->n, j->listed);
            }
        }
    }
    if (j->verdict != KM_SIGN_OK) {
        j->result = ESP_FAIL;
        return;
    }
    if (!access) {
        wipe_free(refresh);
        snprintf(j->err, sizeof(j->err), "Out of memory");
        j->result = ESP_ERR_NO_MEM;
        return;
    }
    j->err[0] = '\0';
    // Kept aside until kb_core has stored the account and starts it.
    lock();
    wipe_free(g.fresh.access);
    wipe_free(g.fresh.refresh);
    g.fresh.access = access;
    g.fresh.refresh = refresh;
    g.fresh.life_s = km_jwt_life(access);
    g.fresh.at_ms = now_ms();
    who_is(j->user, j->ca, g.fresh.who);
    unlock();
    j->result = ESP_OK;
}

static void do_list(conn_t *k, job_t *j)
{
    if (kc_via() == KM_VIA_CA) {
        // The list comes with a sign-in only.
        j->result = login_stored(k, j->deadline_ms, j->err, sizeof(j->err));
        return;
    }
    j->recs = calloc(KC_MAX_UNITS, sizeof(*j->recs));
    if (!j->recs) {
        snprintf(j->err, sizeof(j->err), "Out of memory");
        j->result = ESP_ERR_NO_MEM;
        return;
    }
    j->result = us_list(k, NULL, j->deadline_ms, j->recs, &j->n, j->err, sizeof(j->err));
}

static esp_err_t send_us(conn_t *k, job_t *j)
{
    char *body = km_v3_command(j->serial, &j->want);
    if (!body) {
        snprintf(j->err, sizeof(j->err), "Nothing to send");
        return ESP_ERR_NOT_SUPPORTED;
    }
    req_t r = {.what = "command", .path = "/v3/devices/send-command", .body = body, .command = true,
               .deadline_ms = j->deadline_ms};
    cJSON *root;
    esp_err_t e = us_call(k, &r, NULL, &root, j->err, sizeof(j->err));
    free(body);
    cJSON_Delete(root);
    if (e == ESP_FAIL && r.status == 400) {
        if (strstr(j->err, KM_V3_NEEDS_MODE)) {
            j->done = KC_IS_OFF;
            return ESP_OK;
        }
        return ESP_ERR_INVALID_ARG;
    }
    return e;
}

static esp_err_t send_ca(conn_t *k, job_t *j)
{
    for (int attempt = 0;; attempt++) {
        char *token;
        esp_err_t e = session_token(k, j->deadline_ms, &token, j->err, sizeof(j->err));
        if (e != ESP_OK) {
            return e;
        }
        char *body = km_v2_command(token, j->serial, &j->want);
        wipe_free(token);
        if (!body) {
            snprintf(j->err, sizeof(j->err), "Nothing to send");
            return ESP_ERR_NOT_SUPPORTED;
        }
        req_t r = {.what = "command", .host = HOST_CA, .path = "/sendDeviceCommands/v2", .body = body,
                   .command = true, .deadline_ms = j->deadline_ms};
        e = https(k, &r, j->err, sizeof(j->err));
        wipe_free(body);
        if (e != ESP_OK) {
            return e;
        }
        cJSON *root = reply_json(&r);
        km_v2_t v = km_v2_taken(r.status, root);
        cJSON_Delete(root);
        if (v == KM_V2_OK) {
            report(KB_ACCOUNT_CONNECTED, NULL);
            return ESP_OK;
        }
        if (v == KM_V2_TOKEN && !attempt && token_refused()) {
            continue;
        }
        snprintf(j->err, sizeof(j->err), "Command refused (HTTP %d)", r.status);
        return ESP_FAIL;
    }
}

static void do_command(conn_t *k, job_t *j)
{
    km_state_t st;
    if (j->read_first) {
        char model[KM_MODEL_LEN];
        bool reached;
        esp_err_t e = read_state(k, j->serial, true, j->deadline_ms, &st, model, &reached, j->err, sizeof(j->err));
        if (e != ESP_OK) {
            // Whether it is off isn't known, so nothing is sent.
            j->result = e;
            return;
        }
        log_odd(j->serial, &st);
    }
    switch (j->plan(j->ctx, j->read_first ? &st : NULL, &j->want, j->err, sizeof(j->err))) {
    case KM_PLAN_KEPT:
        j->done = KC_KEPT;
        j->result = ESP_OK;
        return;
    case KM_PLAN_REFUSED:
        j->result = ESP_ERR_NOT_SUPPORTED;
        return;
    case KM_PLAN_SEND:
        break;
    }
    j->done = KC_SENT;
    j->result = kc_via() == KM_VIA_US ? send_us(k, j) : send_ca(k, j);
}

// ---- The task ------------------------------------------------------------------------------------------

static bool busy(void) // with the lock held
{
    if (g.job || g.bg_login) {
        return true;
    }
    for (int i = 0; i < KC_MAX_UNITS; i++) {
        if (g.slot[i] && g.slot[i]->due) {
            return true;
        }
    }
    return false;
}

static void worker(void *arg)
{
    (void)arg;
    conn_t k = {0};
    int64_t idle_ms = now_ms(), login_ms = 0;
    for (;;) {
        int64_t now = now_ms();
        lock();
        job_t *job = g.job;
        g.job = NULL;
        bool login = g.bg_login && now >= login_ms;
        unlock();
        if (job) {
            if (now >= job->deadline_ms) {
                snprintf(job->err, sizeof(job->err), "The cloud session is busy");
                job->result = ESP_ERR_NOT_FINISHED;
            } else if (job->type == JOB_SIGN_IN) {
                do_sign_in(&k, job);
            } else if (job->type == JOB_LIST) {
                do_list(&k, job);
            } else {
                do_command(&k, job);
            }
            xSemaphoreGive(g.done); // the job is the submitter's again
        } else if (login) {
            char err[64], *token;
            esp_err_t e = session_token(&k, now + LOGIN_MS, &token, err, sizeof(err));
            wipe_free(token);
            lock();
            // Not reached (the network may only be coming up): again soon.
            if (e == ESP_OK || g.ladder.count || g.next_login_ms - now_ms() > NO_CONNECTION_GAP_MS || g.stopped) {
                g.bg_login = false;
            }
            unlock();
            login_ms = now_ms() + NO_CONNECTION_GAP_MS + 1000;
        } else {
            int64_t wait = read_next(&k);
            if (wait != 0) {
                conn_close(&k);
                lock();
                bool work = busy();
                if (!work && now_ms() - idle_ms >= WORKER_IDLE_MS) {
                    g.worker = NULL;
                    unlock();
                    vTaskDelete(NULL);
                }
                int64_t most = work ? NO_CONNECTION_GAP_MS : WORKER_IDLE_MS;
                unlock();
                wait = wait < 0 || wait > most ? most : wait;
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait) + 1);
                continue;
            }
        }
        idle_ms = now_ms();
        if (!g.stack_logged) {
            g.stack_logged = true;
            ESP_LOGI(TAG, KM_BRAND ": cloud task has %u bytes of stack left",
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
    }
}

static bool wake(void) // with the lock held
{
    if (!g.worker && xTaskCreate(worker, "kumo_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        ESP_LOGE(TAG, KM_BRAND ": no memory for the cloud task");
        return false;
    }
    xTaskNotifyGive(g.worker);
    return true;
}

// Run a job in the task and wait for it. Its own deadline ends it, so the
// wait needs no limit: the job lives on the caller's stack.
static esp_err_t submit(job_t *j, uint32_t gate_ms)
{
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) != pdTRUE) {
        snprintf(j->err, sizeof(j->err), "The cloud session is busy");
        return ESP_ERR_NOT_FINISHED;
    }
    lock();
    g.job = j;
    bool ok = wake();
    if (!ok) {
        g.job = NULL;
    }
    unlock();
    if (ok) {
        xSemaphoreTake(g.done, portMAX_DELAY);
    } else {
        snprintf(j->err, sizeof(j->err), "Out of memory");
        j->result = ESP_ERR_NO_MEM;
    }
    xSemaphoreGive(g.gate);
    return j->result;
}

// ---- Account ----------------------------------------------------------------------------------------------

// The pairs units have answered to, malloc'd.
static km_pair_t *proved_pairs(int *n)
{
    *n = 0;
    km_pair_t *p = calloc(KC_MAX_UNITS, sizeof(*p));
    lock();
    for (int i = 0; p && i < KC_MAX_UNITS; i++) {
        const slot_t *s = g.slot[i];
        if (s && s->pass[0]) {
            memcpy(p[*n].serial, s->serial, sizeof(p->serial));
            memcpy(p[*n].pass, s->pass, sizeof(p->pass));
            memcpy(p[*n].crypto, s->crypto, sizeof(p->crypto));
            (*n)++;
        }
    }
    unlock();
    return p;
}

esp_err_t kc_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len)
{
    kc_init();
    const char *region = str(doc, "region");
    bool ca = !strcmp(region, "CA");
    if (!user || !user[0] || !password || !password[0] || (!ca && strcmp(region, "US") != 0)) {
        snprintf(err, err_len, "Email, password and country needed");
        return ESP_ERR_INVALID_ARG;
    }
    int64_t now = now_ms();
    lock();
    bool locked = km_tries_locked(&g.tries, now);
    unlock();
    if (locked) {
        snprintf(err, err_len, "Refused twice; not asked again for 15 minutes");
        return KB_ACCOUNT_LOCKED;
    }
    job_t j = {.type = JOB_SIGN_IN, .user = user, .password = password, .ca = ca, .deadline_ms = now + SIGN_IN_MS,
               .verdict = KM_SIGN_TROUBLE};
    esp_err_t e = submit(&j, SIGN_IN_GATE_MS);
    if (e == ESP_OK) {
        int n_proved;
        km_pair_t *proved = proved_pairs(&n_proved);
        cJSON *had = kb_core_account_doc(KM_INTEGRATION_ID);
        cJSON *old = cJSON_DetachItemFromObjectCaseSensitive(had, "units");
        // Without a list, what was stored stays as it is.
        cJSON *units = j.listed || j.n || !old ? km_units_merge(old, j.recs, j.n, proved, n_proved, KC_MAX_UNITS) : NULL;
        if (units) {
            cJSON_Delete(old);
        }
        units = units ? units : old;
        if (units) {
            cJSON_AddItemToObject(doc, "units", units);
        }
        cJSON_Delete(had);
        if (proved) {
            memset(proved, 0, sizeof(*proved) * KC_MAX_UNITS);
            free(proved);
        }
        lock();
        memset(&g.tries, 0, sizeof(g.tries));
        unlock();
    } else if (j.verdict == KM_SIGN_REFUSED || j.verdict == KM_SIGN_LOCKED) {
        lock();
        km_tries_refused(&g.tries, now_ms());
        if (j.verdict == KM_SIGN_LOCKED) {
            km_tries_refused(&g.tries, now_ms()); // it said so itself
        }
        locked = km_tries_locked(&g.tries, now_ms());
        unlock();
        e = locked ? KB_ACCOUNT_LOCKED : ESP_ERR_INVALID_ARG;
    } else if (j.verdict == KM_SIGN_COUNTRY) {
        e = ESP_ERR_INVALID_ARG; // most likely the wrong country: worth checking what was entered
    }
    recs_free(j.recs, KC_MAX_UNITS);
    snprintf(err, err_len, "%s", j.err);
    return e;
}

esp_err_t kc_start(const cJSON *doc)
{
    kc_init();
    int64_t now = now_ms();
    // Without units the account keeps no connection, not even at boot: it
    // signs in with the first request, as a discovery makes one.
    bool needed = kb_core_integration_units(KM_INTEGRATION_ID) > 0;
    lock();
    char who[9];
    who_is(str(doc, "user"), !strcmp(str(doc, "region"), "CA"), who);
    if (!g.loaded || g.stopped || g.fresh.access || strcmp(who, g.who) != 0) {
        load(doc);
    } // else a unit's poll was first, and may have renewed the tokens
    if (g.fresh.access && !strcmp(g.fresh.who, g.who) && now - g.fresh.at_ms < FRESH_TOKENS_MS) {
        tokens_forget();
        g.access = g.fresh.access;
        g.refresh = g.fresh.refresh;
        g.life_s = g.fresh.life_s;
        g.access_ms = g.list_ms = g.fresh.at_ms;
        g.fresh.access = g.fresh.refresh = NULL;
        memset(&g.ladder, 0, sizeof(g.ladder)); // the password is right
        save();
    }
    wipe_free(g.fresh.access);
    wipe_free(g.fresh.refresh);
    g.fresh.access = g.fresh.refresh = NULL;
    g.reported = KB_ACCOUNT_CONNECTING;
    bool have = g.access || g.refresh;
    int64_t wait_s = km_ladder_wait(&g.ladder, unix_now(), 0);
    g.bg_login = !have && !wait_s && needed;
    if (g.bg_login) {
        wake();
    }
    unlock();
    if (wait_s && !have) {
        report(KB_ACCOUNT_ERROR, "The cloud refused the stored password");
    } else if (have || !needed) {
        // Checked when it is next used, and renewed then if need be.
        report(KB_ACCOUNT_CONNECTED, NULL);
    }
    return ESP_OK;
}

void kc_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.stopped = g.checked = true;
    g.loaded = false;
    g.bg_login = false;
    g.gen++;
    g.session++;
    tokens_forget();
    recs_free(g.recs, g.n_recs);
    g.recs = NULL;
    g.n_recs = 0;
    memset(&g.ladder, 0, sizeof(g.ladder));
    g.reported = KB_ACCOUNT_NONE;
    if (g.fresh.access && now_ms() - g.fresh.at_ms >= FRESH_TOKENS_MS) {
        wipe_free(g.fresh.access);
        wipe_free(g.fresh.refresh);
        g.fresh.access = g.fresh.refresh = NULL;
    }
    for (int i = 0; i < KC_MAX_UNITS; i++) {
        if (g.slot[i]) {
            g.slot[i]->due = false;
            g.slot[i]->asked_ms = 0;
        }
    }
    unlock();
}

// ---- Records ------------------------------------------------------------------------------------------------

bool kc_rec(const char *serial, km_rec_t *out)
{
    bool found = false;
    lock();
    for (int i = 0; i < g.n_recs && !found; i++) {
        if (!strcasecmp(g.recs[i].serial, serial)) {
            *out = g.recs[i];
            found = true;
        }
    }
    unlock();
    return found;
}

km_rec_t *kc_recs(int *n)
{
    *n = 0;
    km_rec_t *r = calloc(2 * KC_MAX_UNITS, sizeof(*r)); // the account's, and at most as many open
    lock();
    if (r && g.n_recs) {
        memcpy(r, g.recs, sizeof(*r) * (size_t)g.n_recs);
        *n = g.n_recs;
    }
    for (int i = 0; r && i < KC_MAX_UNITS; i++) {
        const slot_t *s = g.slot[i];
        if (!s || !s->pass[0]) {
            continue;
        }
        int j = 0;
        while (j < *n && strcasecmp(r[j].serial, s->serial) != 0) {
            j++;
        }
        if (j == *n) {
            snprintf(r[j].serial, sizeof(r[j].serial), "%s", s->serial);
            r[j].gone = true;
            (*n)++;
        }
        memcpy(r[j].pass, s->pass, sizeof(r[j].pass));
        memcpy(r[j].crypto, s->crypto, sizeof(r[j].crypto));
        if (!r[j].mac[0]) {
            memcpy(r[j].mac, s->mac, sizeof(r[j].mac));
        }
    }
    unlock();
    return r;
}

void kc_recs_free(km_rec_t *recs, int n)
{
    recs_free(recs, n);
}

esp_err_t kc_list(uint32_t timeout_ms, km_rec_t **out, int *n, bool *stored)
{
    *out = NULL;
    *n = 0;
    *stored = false;
    int64_t now = now_ms();
    lock();
    bool fresh = g.list_ms && now - g.list_ms < (g.ca ? TREE_FRESH_MS : LIST_FRESH_MS);
    bool ca = g.ca;
    unlock();
    esp_err_t e = ESP_OK;
    if (!fresh) {
        job_t j = {.type = JOB_LIST, .deadline_ms = now + timeout_ms};
        e = submit(&j, timeout_ms / 3);
        if (e == ESP_OK && !ca) {
            // The local passwords and what the units can do are in the records.
            for (int i = 0; i < j.n; i++) {
                km_rec_t rec;
                if (kc_rec(j.recs[i].serial, &rec)) {
                    memcpy(rec.name, j.recs[i].name, sizeof(rec.name));
                    rec.headless = j.recs[i].headless;
                    rec.gone = false;
                    j.recs[i] = rec;
                }
            }
            *out = j.recs;
            *n = j.n;
            return ESP_OK;
        }
        recs_free(j.recs, KC_MAX_UNITS);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, KM_BRAND ": the list of units wasn't read: %s", j.err);
            *stored = true;
        }
    }
    *out = kc_recs(n);
    return *n ? ESP_OK : e;
}

// ---- Open units ------------------------------------------------------------------------------------------------

esp_err_t kc_open(const char *serial, bool need_caps)
{
    slot_t *s = calloc(1, sizeof(*s));
    if (!s) {
        return ESP_ERR_NO_MEM;
    }
    snprintf(s->serial, sizeof(s->serial), "%s", serial);
    s->need_caps = need_caps;
    esp_err_t e = ESP_ERR_NO_MEM;
    lock();
    for (int i = 0; i < KC_MAX_UNITS && e != ESP_OK; i++) {
        if (!g.slot[i]) {
            g.slot[i] = s;
            e = ESP_OK;
        }
    }
    unlock();
    if (e != ESP_OK) {
        free(s);
    }
    return e;
}

void kc_close(const char *serial)
{
    lock();
    for (int i = 0; i < KC_MAX_UNITS; i++) {
        if (g.slot[i] && !strcmp(g.slot[i]->serial, serial)) {
            memset(g.slot[i], 0, sizeof(*g.slot[i]));
            free(g.slot[i]);
            g.slot[i] = NULL;
            break;
        }
    }
    unlock();
}

void kc_proved(const char *serial, const char *mac, const char *pass, const char *crypto)
{
    lock();
    slot_t *s = slot_of(serial);
    if (s) {
        snprintf(s->pass, sizeof(s->pass), "%s", pass && crypto ? pass : "");
        snprintf(s->crypto, sizeof(s->crypto), "%s", pass && crypto ? crypto : "");
        snprintf(s->mac, sizeof(s->mac), "%s", mac ? mac : "");
    }
    unlock();
}

void kc_ask(const char *serial, bool alone)
{
    int64_t now = now_ms();
    lock();
    slot_t *me = slot_of(serial);
    if (me && g.loaded && !g.stopped) {
        me->due = true;
        me->asked_ms = now;
        for (int i = 0; !alone && i < KC_MAX_UNITS; i++) {
            slot_t *s = g.slot[i];
            if (s && s->asked_ms && now - s->asked_ms < ACTIVE_MS && now - s->r.at_ms >= JOIN_MS) {
                s->due = true;
            }
        }
        if (!wake()) {
            me->due = false;
            me->r.seq++;
            me->r.at_ms = now;
            me->r.ok = false;
            snprintf(me->r.err, sizeof(me->r.err), "Out of memory");
        }
    }
    unlock();
}

bool kc_get(const char *serial, kc_reading_t *out)
{
    lock();
    slot_t *s = slot_of(serial);
    if (s) {
        *out = s->r;
        out->pending = s->due;
    }
    unlock();
    return s != NULL;
}

esp_err_t kc_command(const char *serial, bool read_first, kc_plan_fn plan, void *ctx, km_want_t *want,
                     kc_done_t *done, char *err, size_t err_len)
{
    job_t j = {.type = JOB_COMMAND, .serial = serial, .read_first = read_first, .plan = plan, .ctx = ctx,
               .deadline_ms = now_ms() + COMMAND_MS};
    esp_err_t e = submit(&j, COMMAND_MS / 2);
    *want = j.want;
    *done = j.done;
    snprintf(err, err_len, "%s", j.err);
    return e;
}
