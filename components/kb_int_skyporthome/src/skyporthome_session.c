// SPDX-License-Identifier: GPL-3.0-or-later
//
// The cloud of the SkyportHome app. Every request runs in one task of this
// session (created on demand, gone after an idle minute), one at a time, so
// only that task needs a stack for TLS; the units hand it jobs and wait.
//
//  - The service has no push channel and gives a unit's reading only one at
//    a time. A connection costs the bridge far more than a request on it, so
//    a job that reads one unit reads the others that are due as well.
//  - The access token is good for an hour and is renewed with the refresh
//    token, which stays the same: only that one is stored.
//  - When the service no longer takes the refresh token, the stored password
//    signs in again. A password it refused is not sent a second time, not
//    even after a restart.

#include "skyporthome_session.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "sdkconfig.h"
#include "skyporthome_proto.h"

// A bench build may point it elsewhere.
#ifndef SK_API_BASE
#define SK_API_BASE "https://api.daikinskyport.com"
#endif

#define SEC_US (1000LL * 1000)
#define GAP_US (300LL * 1000)            // between two requests
#define TLS_WAIT_MS 10000
#define HTTP_TIMEOUT_MS 15000
#define TX_CAP 8192                      // the request line and each header; over 4096 malloc takes PSRAM
#define ANSWER_CAP 65536                 // a unit's reading has 6 to 7 KB
#define WORKER_STACK CONFIG_KB_INT_SKYPORTHOME_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 60000
#define SIGN_IN_GATE_MS 10000            // kb_core gives a sign-in 45 s
#define LIST_GATE_MS 20000
#define POLL_GATE_MS 8000
#define CMD_GATE_MS 40000
#define MAX_DEVICES CONFIG_KB_INT_SKYPORTHOME_MAX_DEVICES

#define POLL_MS 60000
#define FRESH_US (45LL * SEC_US)         // a reading this young needn't be asked for again
#define DUE_US (30LL * SEC_US)           // one older than this is read along with another unit's
#define LOOK_POLL_MS 5000                // while a command isn't in the readings yet
#define LOOK_US (3LL * SEC_US)
#define SENT_US (25LL * SEC_US)          // how long a command counts for more than the readings
#define PAUSE_US (120LL * SEC_US)        // after "too many requests"
#define HOLD_US (45LL * SEC_US)          // after a failure of the cloud, before the next poll asks
#define RENEW_EARLY_S 120
#define TOKEN_KEEP_US (300LL * SEC_US)   // one this young isn't renewed for a refusal
#define SEARCH_US (3600LL * SEC_US)      // looks for a unit the cloud no longer knows by its id
#define LOGIN_EVERY_US (600LL * SEC_US)  // sign-ins with the stored password
#define LOGIN_SOON_US (60LL * SEC_US)    // the service wasn't reached
#define LOGIN_LONG_US (3600LL * SEC_US)  // it asks for something else first, or goes on failing
#define LOGIN_TRIES 3                    // at these intervals, before a longer one, or none after unclear refusals
#define RENEW_FAILS 5                    // unclear refusals in a row before the refresh token is given up

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

#define REJECTED "the cloud refused the stored password, sign in again"

typedef enum { READ_NONE = 0, READ_OK, READ_OFFLINE, READ_GONE, READ_FAILED } read_t;

typedef struct {
    sk_device_t dev;
    sk_unit_t unit;
    read_t read;
} found_t;

typedef enum { JOB_LOGIN, JOB_LIST, JOB_READ, JOB_WRITE } job_type_t;

typedef struct {
    job_type_t type;
    const char *user, *password;         // JOB_LOGIN
    found_t *list;                       // JOB_LIST: malloc'd for the submitter
    int n, total;
    sk_handle_t *unit;                   // JOB_READ, JOB_WRITE
    int64_t since_us;                    // JOB_READ: a reading asked for after this will do
    const char *body;                    // JOB_WRITE
    esp_err_t result;
    char err[64];
} job_t;

struct sk_handle {
    kb_unit_t *unit;
    cJSON *cfg;                          // the unit task's own
    sk_handle_t *next;                   // under the lock
    char local[SK_LOCAL_ID_LEN];
    // Written by the cloud task, under the lock.
    char id[SK_CLOUD_ID_LEN];
    bool moved;                          // `id` is a new one, not stored yet
    sk_unit_t in;
    read_t read;
    int64_t read_us;                     // when `in` was asked for, 0 before the first
    char read_err[48];
    int64_t searched_us;
    // The unit task's own. The cloud task uses them only while that waits.
    sk_unit_t raw;                       // the last reading, with recent commands laid over it
    bool have;
    sk_memory_t mem;
    sk_settings_t sent;                  // accepted by the cloud, not seen in a reading yet
    int64_t sent_us;
    char fw[SK_TEXT_LEN], fault[8];      // as last shown
};

static struct {
    SemaphoreHandle_t gate;              // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock;              // the fields below, but for the worker's own
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;
    sk_handle_t *units;

    char *access, *refresh, *user;
    int64_t token_us;                    // when the access token came
    int64_t renew_us, end_us;            // when to renew it, and when it ends
    bool loaded;                         // the stored token was read
    bool rejected;                       // the service refused the stored password
    int64_t next_login_us;
    int login_fails, login_unclear;      // in a row, with the stored password
    int urgent;                          // commands and sign-ins that wait for the gate
    int64_t paused_us;                   // no request before
    int64_t hold_us;                     // no poll before, for `hold_err`
    char hold_err[48];
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;
    // the cloud task's own
    int64_t last_us;
    int unclear;
    unsigned stack_left;
} g;

static int64_t now_us(void)
{
    return esp_timer_get_time();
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

static void doc_wipe(cJSON *doc)
{
    cJSON *e;
    cJSON_ArrayForEach(e, doc)
    {
        if (cJSON_IsString(e)) {
            memset(e->valuestring, 0, strlen(e->valuestring));
        }
    }
    cJSON_Delete(doc);
}

void sk_session_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
    }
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
        kb_core_account_set_state(SK_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS ---------------------------------------------------------------------------

// One connection for the requests of one job. It holds a TLS slot until
// the job ends.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;
    bool open;                           // connected, and the last answer allows another request
} conn_t;

typedef struct {
    int status;
    char *body;                          // malloc'd, or NULL
    sk_answer_t means;
    char why[SK_WHY_LEN];
} ans_t;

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

// Read the body into a buffer that grows, up to ANSWER_CAP.
static esp_err_t read_body(esp_http_client_handle_t c, char **out)
{
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    while (buf) {
        if (len == cap - 1) {
            char *more = cap < ANSWER_CAP ? malloc(cap * 2) : NULL; // not realloc: what it leaves behind isn't wiped
            if (more) {
                memcpy(more, buf, len);
            }
            memset(buf, 0, len);
            free(buf);
            if (!more) {
                return cap < ANSWER_CAP ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_SIZE;
            }
            buf = more;
            cap *= 2;
            continue;
        }
        int n = esp_http_client_read(c, buf + len, (int)(cap - 1 - len));
        if (n < 0 && !esp_http_client_is_complete_data_received(c)) {
            memset(buf, 0, len);
            free(buf);
            return ESP_FAIL;
        }
        if (n <= 0) {
            buf[len] = '\0';
            *out = buf;
            return ESP_OK;
        }
        len += (size_t)n;
    }
    return ESP_ERR_NO_MEM;
}

// One request on `k`. On ESP_OK `a` holds the answer, whatever it says; its
// body has to be freed. `what` names the request in the log: addresses
// carry the units' ids.
static esp_err_t https(conn_t *k, esp_http_client_method_t method, const char *path, const char *what,
                       const char *body, const char *token, ans_t *a, char *err, size_t err_len)
{
    memset(a, 0, sizeof(*a));
    int64_t now = now_us(), wait = g.last_us + GAP_US - now;
    lock();
    int64_t paused = g.paused_us - now;
    unlock();
    if (paused > 0) {
        snprintf(err, err_len, "too many requests, paused for %d s", (int)(paused / SEC_US) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    char url[sizeof(SK_API_BASE) + sizeof(SK_PATH_DATA) + SK_CLOUD_ID_LEN];
    size_t need = token ? strlen(token) + 32 : 0;
    // esp_http_client leaves out a header that doesn't fit, without an error.
    if ((size_t)snprintf(url, sizeof(url), SK_API_BASE "%s", path) >= sizeof(url) || need + sizeof(url) > TX_CAP) {
        snprintf(err, err_len, "request too long");
        return ESP_ERR_INVALID_SIZE;
    }
    char *auth = token ? malloc(need) : NULL;
    if (token && !auth) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!k->slot && !kb_core_tls_acquire(TLS_WAIT_MS)) {
        free(auth);
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    k->slot = true;
    if (!k->c) {
        char agent[48];
        snprintf(agent, sizeof(agent), "KazeBridge32/%s", esp_app_get_description()->version);
        esp_http_client_config_t cfg = {
            .url = url,
            .method = method,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = agent,
            .buffer_size = 1536,
            .buffer_size_tx = TX_CAP,
            .disable_auto_redirect = true,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else {
        esp_http_client_set_url(k->c, url);
        esp_http_client_set_method(k->c, method);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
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
        snprintf(auth, need, "Bearer %s", token);
        esp_http_client_set_header(c, "Authorization", auth);
        wipe_free(auth);
    } else {
        esp_http_client_delete_header(c, "Authorization");
    }
    int blen = body ? (int)strlen(body) : 0;
    bool reused = k->open;
    esp_err_t e;
    for (;;) {
        g.last_us = now_us();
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
        // The cloud closed the connection kept from the last answer. All
        // these requests may go out twice: a write names the values wanted.
        esp_http_client_close(c);
        reused = false;
    }
    if (e == ESP_OK) {
        a->status = esp_http_client_get_status_code(c);
        e = read_body(c, &a->body);
    }
    k->open = e == ESP_OK && esp_http_client_is_complete_data_received(c) && esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_delete_header(c, "Authorization");
    g.last_us = now_us();
    if (e != ESP_OK) {
        const char *why = e == ESP_ERR_INVALID_SIZE ? "answer too long"
                          : e == ESP_ERR_NO_MEM     ? "out of memory"
                                                    : "cloud unreachable";
        ESP_LOGW(TAG_HTTP, SK_BRAND " %s: %s (%s)", what, why, esp_err_to_name(e));
        snprintf(err, err_len, "%s", why);
        return ESP_FAIL;
    }
    a->means = sk_answer(a->status, a->body, a->why);
    if (a->means != SK_ANSWER_OK) {
        snprintf(err, err_len, "HTTP %d%s%s", a->status, a->why[0] ? ", " : "", a->why);
        ESP_LOGW(TAG_HTTP, SK_BRAND " %s: %s", what, err);
    }
    if (a->means == SK_ANSWER_LIMITED) {
        lock();
        g.paused_us = now_us() + PAUSE_US;
        unlock();
    }
    return ESP_OK;
}

// ---- Tokens ----------------------------------------------------------------------------

static void free_tokens(void) // with the lock held
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    wipe_free(g.user);
    g.access = g.refresh = g.user = NULL;
}

// Read the refresh token and the email address it goes with.
static void load_session(void)
{
    cJSON *t = kb_core_account_tokens_load(SK_INTEGRATION_ID);
    cJSON *d = kb_core_account_doc(SK_INTEGRATION_ID);
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh"));
    bool refused = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(t, "refused"));
    const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "user"));
    lock();
    if (!g.loaded && !g.stopped) {
        if (!g.refresh && r && r[0]) {
            g.refresh = strdup(r);
        }
        if (!g.user && u && u[0]) {
            g.user = strdup(u);
        }
        g.rejected |= refused;
        g.loaded = true;
    }
    unlock();
    doc_wipe(t);
    doc_wipe(d);
}

// Store the refresh token, or that the service refused the password. Called
// with the lock held, so that a sign-out erases it afterwards and never
// before.
static void store_session(bool refused)
{
    cJSON *t = cJSON_CreateObject();
    bool ok = refused ? cJSON_AddTrueToObject(t, "refused") != NULL
                      : g.refresh && cJSON_AddStringToObject(t, "refresh", g.refresh);
    if (!ok || kb_core_account_tokens_save(SK_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, SK_BRAND ": could not store the session");
    }
    doc_wipe(t);
}

// Take over tokens. `user` comes with a sign-in; without it they are a
// renewal's. One obtained while the account was signed out is dropped.
static bool set_tokens(sk_tokens_t *t, const char *user, bool person)
{
    lock();
    bool ok = person || !g.stopped;
    if (ok) {
        if (user) {
            free_tokens();
            g.user = strdup(user);
            g.rejected = false;
            g.login_fails = g.login_unclear = 0;
            g.loaded = true;
        }
        wipe_free(g.access);
        g.access = t->access;
        t->access = NULL;
        bool fresh = t->refresh != NULL;
        if (fresh) {
            wipe_free(g.refresh);
            g.refresh = t->refresh;
            t->refresh = NULL;
        }
        g.token_us = now_us();
        int early = t->seconds > 4 * RENEW_EARLY_S ? RENEW_EARLY_S : t->seconds / 4;
        g.end_us = g.token_us + t->seconds * SEC_US;
        g.renew_us = g.end_us - early * SEC_US;
        if (fresh || user) {
            store_session(false);
        }
    }
    unlock();
    wipe_free(t->access);
    wipe_free(t->refresh);
    return ok;
}

// ---- Sign-in -----------------------------------------------------------------------------

static esp_err_t login(conn_t *k, const char *user, const char *password, bool person, char *err, size_t err_len)
{
    char *body = sk_login_body(user, password);
    if (!body) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    ans_t a;
    esp_err_t e = https(k, HTTP_METHOD_POST, SK_PATH_LOGIN, "sign-in", body, NULL, &a, err, err_len);
    wipe_free(body);
    if (e != ESP_OK) {
        // Within the wait after "too many requests" nothing is sent.
        return person && e == ESP_ERR_NOT_FINISHED ? KB_ACCOUNT_LOCKED : e;
    }
    sk_tokens_t t;
    switch (a.means) {
    case SK_ANSWER_OK:
        if (!sk_parse_tokens(a.body, &t)) {
            snprintf(err, err_len, "no token in the answer");
            e = ESP_ERR_INVALID_RESPONSE;
        } else if (!set_tokens(&t, user, person)) {
            snprintf(err, err_len, "signed out");
            e = ESP_ERR_INVALID_STATE;
        } else {
            ESP_LOGI(TAG, SK_BRAND ": signed in, for %d s at a time", t.seconds);
        }
        break;
    case SK_ANSWER_REFUSED:
        e = ESP_ERR_INVALID_ARG;
        break;
    case SK_ANSWER_LIMITED:
        e = KB_ACCOUNT_LOCKED;
        break;
    case SK_ANSWER_APP:
        e = KB_ACCOUNT_TERMS;
        break;
    case SK_ANSWER_UNCLEAR:
    case SK_ANSWER_OFFLINE:
        // Nobody has written down every answer to a wrong password. A person
        // looks at what they typed; the bridge doesn't take it for one.
        e = person ? ESP_ERR_INVALID_ARG : ESP_ERR_NOT_ALLOWED;
        break;
    default:
        e = ESP_ERR_INVALID_RESPONSE;
        break;
    }
    wipe_free(a.body);
    return e;
}

// Sign in again with the stored password.
static esp_err_t login_stored(conn_t *k, char *err, size_t err_len)
{
    int64_t now = now_us();
    lock();
    bool rejected = g.rejected, soon = now < g.next_login_us, known = g.reported == KB_ACCOUNT_ERROR;
    if (!rejected && !soon) {
        g.next_login_us = now + LOGIN_EVERY_US;
    }
    unlock();
    if (rejected || soon) {
        snprintf(err, err_len, "%s", rejected ? REJECTED : "no session, signing in again later");
        if (rejected && !known) { // refused before the last restart
            report(KB_ACCOUNT_ERROR, err);
        }
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_core_account_doc(SK_INTEGRATION_ID);
    if (!doc) {
        // Not readable at the moment: a signed-out account stops all this.
        lock();
        g.next_login_us = now + LOGIN_SOON_US;
        unlock();
        snprintf(err, err_len, "the account couldn't be read");
        return ESP_ERR_NO_MEM;
    }
    const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    esp_err_t e = ESP_ERR_INVALID_STATE;
    if (!u || !u[0] || !p || !p[0]) {
        snprintf(err, err_len, "not signed in");
        lock();
        g.rejected = true; // nothing to sign in with until a person does
        unlock();
    } else {
        ESP_LOGI(TAG, SK_BRAND ": signing in again with the stored password");
        e = login(k, u, p, false, err, err_len);
    }
    doc_wipe(doc);
    if (e == ESP_OK) {
        return e;
    }
    // The password goes out again only a few times, then seldom or never: a
    // service that counts failures could lock the account, the app's too.
    lock();
    if (e == ESP_ERR_INVALID_ARG || (e == ESP_ERR_NOT_ALLOWED && ++g.login_unclear >= LOGIN_TRIES)) {
        g.rejected = true;
        if (e == ESP_ERR_INVALID_ARG) {
            snprintf(err, err_len, REJECTED);
        }
        if (!g.stopped) {
            store_session(true);
        }
    } else {
        bool few = ++g.login_fails <= LOGIN_TRIES;
        bool unsent = e == ESP_FAIL || e == ESP_ERR_TIMEOUT || e == ESP_ERR_NO_MEM || e == ESP_ERR_NOT_FINISHED;
        bool own = e == ESP_ERR_INVALID_RESPONSE || e == ESP_ERR_NOT_ALLOWED; // the service's own trouble, or unclear
        g.next_login_us = now_us() + (unsent ? (few ? LOGIN_SOON_US : LOGIN_EVERY_US)
                                      : own && few ? LOGIN_EVERY_US
                                                   : LOGIN_LONG_US);
    }
    unlock();
    ESP_LOGW(TAG, SK_BRAND ": sign-in failed: %s", err);
    report(KB_ACCOUNT_ERROR, err);
    return ESP_ERR_INVALID_STATE;
}

// ESP_ERR_INVALID_ARG: the refresh token is of no use any more.
static esp_err_t renew(conn_t *k, char *err, size_t err_len)
{
    lock();
    char *body = g.refresh && g.user ? sk_renew_body(g.user, g.refresh) : NULL;
    unlock();
    if (!body) {
        return ESP_ERR_INVALID_ARG;
    }
    ans_t a;
    esp_err_t e = https(k, HTTP_METHOD_POST, SK_PATH_RENEW, "renewal", body, NULL, &a, err, err_len);
    wipe_free(body);
    if (e != ESP_OK) {
        return e;
    }
    sk_tokens_t t;
    if (a.means == SK_ANSWER_OK && sk_parse_tokens(a.body, &t)) {
        g.unclear = 0;
        if (!set_tokens(&t, NULL, false)) {
            snprintf(err, err_len, "signed out");
            e = ESP_ERR_INVALID_STATE;
        }
    } else if (a.means == SK_ANSWER_REFUSED || (a.means == SK_ANSWER_UNCLEAR && ++g.unclear >= RENEW_FAILS)) {
        g.unclear = 0;
        ESP_LOGI(TAG, SK_BRAND ": the session has ended (HTTP %d%s%s)", a.status, a.why[0] ? ", " : "", a.why);
        e = ESP_ERR_INVALID_ARG;
    } else {
        if (a.means == SK_ANSWER_OK) {
            snprintf(err, err_len, "no token in the answer");
        }
        e = ESP_FAIL;
    }
    wipe_free(a.body);
    return e;
}

static esp_err_t ensure_session(conn_t *k, char *err, size_t err_len)
{
    lock();
    bool stopped = g.stopped, loaded = g.loaded;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!loaded) {
        load_session();
    }
    lock();
    bool good = g.access && now_us() < g.renew_us;
    unlock();
    if (good) {
        return ESP_OK;
    }
    esp_err_t e = renew(k, err, err_len);
    if (e != ESP_ERR_INVALID_ARG) {
        lock();
        int64_t now = now_us();
        bool still = e != ESP_OK && e != ESP_ERR_NOT_FINISHED && !g.stopped && g.access && now < g.end_us;
        if (still) {
            g.renew_us = now + 30 * SEC_US < g.end_us ? now + 30 * SEC_US : g.end_us;
        }
        unlock();
        return still ? ESP_OK : e;
    }
    lock();
    wipe_free(g.refresh);
    g.refresh = NULL;
    unlock();
    return login_stored(k, err, err_len);
}

// A request with the access token. When the service refuses the token, it is
// renewed and the request repeated, once.
static esp_err_t call(conn_t *k, esp_http_client_method_t method, const char *path, const char *what, const char *body,
                      ans_t *a, char *err, size_t err_len)
{
    for (int attempt = 0;; attempt++) {
        a->body = NULL;
        esp_err_t e = ensure_session(k, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        lock();
        char *token = g.access ? strdup(g.access) : NULL;
        int64_t age = now_us() - g.token_us;
        unlock();
        if (!token) {
            snprintf(err, err_len, "no session");
            return ESP_ERR_INVALID_STATE;
        }
        e = https(k, method, path, what, body, token, a, err, err_len);
        wipe_free(token);
        if (e != ESP_OK) {
            return e;
        }
        if (a->means != SK_ANSWER_REFUSED) {
            report(KB_ACCOUNT_CONNECTED, NULL);
            return ESP_OK;
        }
        if (attempt || age < TOKEN_KEEP_US) {
            return ESP_OK; // the answer tells the caller
        }
        wipe_free(a->body);
        lock();
        wipe_free(g.access);
        g.access = NULL;
        unlock();
    }
}

// ---- Readings ------------------------------------------------------------------------------

// Read a unit by the cloud's id.
static read_t read_unit(conn_t *k, const char *id, sk_unit_t *out, char *err, size_t err_len)
{
    char path[sizeof(SK_PATH_DATA) + SK_CLOUD_ID_LEN];
    snprintf(path, sizeof(path), SK_PATH_DATA "%s", id);
    ans_t a;
    if (call(k, HTTP_METHOD_GET, path, "reading", NULL, &a, err, err_len) != ESP_OK) {
        return READ_NONE;
    }
    read_t r = READ_FAILED;
    if (a.means == SK_ANSWER_OK) {
        r = sk_parse_unit(a.body, out) ? READ_OK : READ_FAILED;
        if (r != READ_OK) {
            snprintf(err, err_len, "unreadable reading of %u bytes", (unsigned)strlen(a.body));
            ESP_LOGW(TAG, SK_BRAND ": %s", err);
        }
    } else if (a.means == SK_ANSWER_OFFLINE) {
        r = READ_OFFLINE;
    } else if (a.means == SK_ANSWER_UNCLEAR) {
        r = READ_GONE;
    } else {
        r = READ_NONE; // the service's trouble, or the session's
    }
    wipe_free(a.body);
    return r;
}

static int read_devices(conn_t *k, sk_device_t *d, int max, int *total, char *err, size_t err_len)
{
    ans_t a;
    if (call(k, HTTP_METHOD_GET, SK_PATH_DEVICES, "list", NULL, &a, err, err_len) != ESP_OK) {
        return -1;
    }
    int n = a.means == SK_ANSWER_OK ? sk_parse_devices(a.body, d, max, total) : -1;
    if (n < 0 && a.means == SK_ANSWER_OK) {
        snprintf(err, err_len, "unreadable list");
    }
    wipe_free(a.body);
    return n;
}

static esp_err_t list_job(conn_t *k, job_t *job)
{
    sk_device_t *d = calloc(MAX_DEVICES, sizeof(*d));
    job->list = calloc(MAX_DEVICES, sizeof(*job->list));
    if (!d || !job->list) {
        free(d);
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int n = read_devices(k, d, MAX_DEVICES, &job->total, job->err, sizeof(job->err));
    for (int i = 0; i < n; i++) {
        found_t *f = &job->list[job->n++];
        f->dev = d[i];
        f->read = d[i].mini ? read_unit(k, d[i].id, &f->unit, job->err, sizeof(job->err)) : READ_NONE;
        if (d[i].mini && f->read == READ_NONE) {
            n = -1; // no use asking for the rest
        }
    }
    free(d);
    return n < 0 ? ESP_FAIL : ESP_OK;
}

// A unit the cloud doesn't know by the stored id: one registered again in
// the app has a new one, and the same adapter.
static read_t search(conn_t *k, const char *local, char id[SK_CLOUD_ID_LEN], char *err, size_t err_len)
{
    job_t job = {0};
    bool found = false;
    ESP_LOGI(TAG, SK_BRAND ": looking for %s in the account's list", local);
    esp_err_t e = list_job(k, &job);
    for (int i = 0; i < job.n && !found; i++) {
        found = job.list[i].read == READ_OK && !strcmp(job.list[i].unit.local, local);
        if (found) {
            strcpy(id, job.list[i].dev.id);
        }
    }
    free(job.list);
    snprintf(err, err_len, "%.60s", found ? "" : e == ESP_OK ? "no longer on this account" : job.err);
    return found ? READ_OK : e == ESP_OK ? READ_GONE : READ_NONE;
}

// Put a reading into a unit, unless it was closed meanwhile.
static void put_reading(const sk_handle_t *u, const char *id, read_t r, const sk_unit_t *in, int64_t asked, const char *err)
{
    lock();
    for (sk_handle_t *h = g.units; h; h = h->next) {
        if (h == u && !strcmp(h->id, id)) {
            h->read = r;
            h->read_us = asked;
            snprintf(h->read_err, sizeof(h->read_err), "%.47s", err);
            if (r == READ_OK) {
                h->in = *in;
            }
        }
    }
    unlock();
}

static esp_err_t read_job(conn_t *k, job_t *job)
{
    sk_handle_t *u = job->unit;
    char id[SK_CLOUD_ID_LEN];
    sk_unit_t *in = malloc(sizeof(*in));
    if (!in) {
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    // Another unit's turn may have read this one while its task waited. It
    // doesn't look for a unit that is gone: that is this one's own turn.
    lock();
    bool read = u->read_us && u->read_us > job->since_us && u->read != READ_GONE;
    unlock();
    if (read) {
        free(in);
        return ESP_OK;
    }
    strcpy(id, u->id); // its task waits, and only this one changes it
    int64_t asked = now_us();
    read_t r = id[0] ? read_unit(k, id, in, job->err, sizeof(job->err)) : READ_GONE;
    if (r == READ_GONE && (!u->searched_us || asked - u->searched_us > SEARCH_US)) {
        char fresh[SK_CLOUD_ID_LEN];
        r = search(k, u->local, fresh, job->err, sizeof(job->err));
        if (r != READ_NONE) {
            u->searched_us = asked;
        }
        if (r == READ_OK) {
            lock();
            strcpy(u->id, fresh);
            u->moved = true;
            unlock();
            strcpy(id, fresh);
            r = read_unit(k, id, in, job->err, sizeof(job->err));
        }
    }
    esp_err_t e = r == READ_NONE ? ESP_FAIL : ESP_OK;
    if (e == ESP_OK) {
        put_reading(u, id, r, in, asked, job->err);
    }
    // The others whose turn is near, while the connection is there. A unit
    // is known by its place in memory and its id, for it may be gone by the
    // time its answer comes.
    int64_t start = now_us(); // fixed, or a slow service would never let it end
    while (r != READ_NONE) {
        const sk_handle_t *due = NULL;
        lock();
        asked = now_us();
        for (const sk_handle_t *h = g.urgent ? NULL : g.units; h && !due; h = h->next) {
            if (h != u && h->id[0] && (!h->read_us || start - h->read_us > DUE_US)) {
                due = h;
                strcpy(id, h->id);
            }
        }
        unlock();
        if (!due) {
            break;
        }
        char err[64] = "";
        r = read_unit(k, id, in, err, sizeof(err));
        if (r != READ_NONE) {
            put_reading(due, id, r, in, asked, err);
        }
    }
    free(in);
    return e;
}

static esp_err_t write_job(conn_t *k, job_t *job)
{
    char path[sizeof(SK_PATH_DATA) + SK_CLOUD_ID_LEN];
    snprintf(path, sizeof(path), SK_PATH_DATA "%s", job->unit->id);
    ans_t a;
    esp_err_t e = call(k, HTTP_METHOD_PUT, path, "command", job->body, &a, job->err, sizeof(job->err));
    if (e == ESP_OK && a.means == SK_ANSWER_DOWN) {
        // The service's own trouble is often over in a second, and the same
        // settings twice are the same settings.
        wipe_free(a.body);
        vTaskDelay(pdMS_TO_TICKS(1000));
        e = call(k, HTTP_METHOD_PUT, path, "command", job->body, &a, job->err, sizeof(job->err));
    }
    if (e != ESP_OK) {
        return e;
    }
    wipe_free(a.body);
    if (a.means == SK_ANSWER_OK) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, SK_BRAND ": %s refused: %s", job->body, job->err);
    return a.means == SK_ANSWER_UNCLEAR ? ESP_ERR_INVALID_ARG : ESP_FAIL; // the setting, or the unit's connection
}

// ---- The cloud task ------------------------------------------------------------------

static void run(job_t *job)
{
    conn_t k = {0};
    job->err[0] = '\0';
    switch (job->type) {
    case JOB_LOGIN:
        job->result = login(&k, job->user, job->password, true, job->err, sizeof(job->err));
        break;
    case JOB_LIST:
        job->result = list_job(&k, job);
        break;
    case JOB_READ:
        job->result = read_job(&k, job);
        lock();
        g.hold_us = job->result == ESP_OK ? 0 : now_us() + HOLD_US;
        snprintf(g.hold_err, sizeof(g.hold_err), "%.47s", job->err);
        unlock();
        break;
    case JOB_WRITE:
        job->result = write_job(&k, job);
        break;
    }
    conn_close(&k);
}

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WORKER_IDLE_MS)) > 0;
        job_t *job = g.job;
        if (job) {
            g.job = NULL;
            run(job);
            unsigned left = (unsigned)uxTaskGetStackHighWaterMark(NULL);
            if (!g.stack_left || left + 100 < g.stack_left) {
                g.stack_left = left;
                ESP_LOGI(TAG, SK_BRAND ": cloud task has %u bytes of stack left", left);
            }
            xSemaphoreGive(g.done);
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

// Run a job in the cloud task and wait for it. The job and what it points
// to live with the caller, which waits as long as the job takes.
static esp_err_t submit(job_t *job, uint32_t gate_ms)
{
    if (!g.gate) {
        snprintf(job->err, sizeof(job->err), "not initialised");
        return ESP_ERR_INVALID_STATE;
    }
    bool urgent = job->type == JOB_WRITE || job->type == JOB_LOGIN;
    if (urgent) { // readings beyond the one asked for make way
        lock();
        g.urgent++;
        unlock();
    }
    bool mine = xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) == pdTRUE;
    if (urgent) {
        lock();
        g.urgent--;
        unlock();
    }
    if (!mine) {
        snprintf(job->err, sizeof(job->err), "cloud busy");
        return ESP_ERR_NOT_FINISHED;
    }
    if (!g.worker && xTaskCreate(worker, "sk_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        xSemaphoreGive(g.gate);
        ESP_LOGE(TAG, SK_BRAND ": no memory for the cloud task");
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    g.job = job;
    xTaskNotifyGive(g.worker);
    xSemaphoreTake(g.done, portMAX_DELAY);
    xSemaphoreGive(g.gate);
    return job->result;
}

// ---- Account ---------------------------------------------------------------------------

static bool signed_in(void)
{
    if (!g.lock) {
        return false;
    }
    lock();
    bool stopped = g.stopped, started = g.started, checked = g.doc_checked, has = g.has_doc;
    unlock();
    if (stopped || started) {
        return started;
    }
    if (!checked) {
        // Units may poll before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(SK_INTEGRATION_ID);
        has = doc != NULL;
        doc_wipe(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

esp_err_t sk_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    if (!user || !strchr(user, '@') || !password || !password[0]) {
        snprintf(err, err_len, "an email address and a password needed");
        return ESP_ERR_INVALID_ARG;
    }
    sk_session_init();
    job_t job = {.type = JOB_LOGIN, .user = user, .password = password};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e == ESP_ERR_NOT_FINISHED || e == ESP_ERR_INVALID_RESPONSE ? ESP_FAIL : e;
}

esp_err_t sk_session_start(void)
{
    sk_session_init();
    lock();
    g.stopped = false;
    g.started = g.has_doc = g.doc_checked = true;
    g.next_login_us = g.hold_us = 0;
    g.login_fails = g.login_unclear = 0;
    g.reported = KB_ACCOUNT_CONNECTING;
    unlock();
    // The session is checked with the first request; an account without
    // units makes none.
    report(KB_ACCOUNT_CONNECTED, NULL);
    return ESP_OK;
}

void sk_session_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.stopped = true;
    g.started = g.has_doc = false;
    g.doc_checked = true;
    free_tokens();
    g.loaded = g.rejected = false;
    g.reported = KB_ACCOUNT_NONE;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------------

static void found_one(const found_t *f, kb_found_cb found, void *ctx)
{
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    bool ready = f->read == READ_OK && f->unit.local[0];
    char other[SK_LOCAL_ID_LEN];
    sk_local_of_cloud(f->dev.id, other);
    const char *local = ready ? f->unit.local : other;
    const char *name = ready && f->unit.name[0] ? f->unit.name : f->dev.name[0] ? f->dev.name : local;
    snprintf(c.id, sizeof(c.id), SK_INTEGRATION_ID ":%s", local);
    snprintf(c.name, sizeof(c.name), "%s", name);
    snprintf(c.protocol, sizeof(c.protocol), SK_PROTOCOL_NAME);
    snprintf(c.firmware, sizeof(c.firmware), "%s", ready ? f->unit.firmware : f->dev.firmware);
    c.cloud = true;
    c.kind = f->dev.mini ? KB_KIND_CLIMATE : KB_KIND_UNKNOWN;
    if (ready) {
        // By it kb_core sees that an adapter on the home network is the
        // same device.
        snprintf(c.mac, sizeof(c.mac), "%s", f->unit.mac);
        c.status = KB_CAND_READY;
        c.cfg = cJSON_CreateObject();
        cJSON_AddStringToObject(c.cfg, "id", f->dev.id);
    } else {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "%s", f->read == READ_OFFLINE ? "offline" : "unsupported_type");
        snprintf(c.model, sizeof(c.model), "%s", f->dev.mini ? "" : f->dev.model);
    }
    found(&c, ctx);
}

esp_err_t sk_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    (void)timeout_ms;
    if (!signed_in()) {
        return ESP_OK;
    }
    job_t job = {.type = JOB_LIST};
    esp_err_t e = submit(&job, LIST_GATE_MS);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, SK_BRAND ": devices not read: %s", job.err);
        free(job.list);
        return ESP_FAIL;
    }
    int usable = 0, offline = 0;
    for (int i = 0; i < job.n; i++) {
        usable += job.list[i].read == READ_OK;
        offline += job.list[i].read == READ_OFFLINE;
        found_one(&job.list[i], found, ctx);
    }
    ESP_LOGI(TAG, SK_BRAND ": %d units, %d offline, %d other devices on the account", usable, offline,
             job.n - usable - offline);
    if (job.total > job.n) {
        ESP_LOGW(TAG, SK_BRAND ": %d devices on the account, only %d are listed", job.total, job.n);
    }
    free(job.list);
    return ESP_OK;
}

// ---- Units ---------------------------------------------------------------------------------

esp_err_t sk_unit_open(kb_unit_t *unit, cJSON *cfg, sk_handle_t **out)
{
    sk_session_init();
    sk_handle_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    snprintf(u->local, sizeof(u->local), "%s", kb_unit_local_id(unit));
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "id"));
    if (sk_id_ok(id)) {
        strcpy(u->id, id); // without one it is looked for in the account's list
    }
    sk_memory_init(&u->mem);
    const char *mode = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "mode"));
    u->mem.mode = (int8_t)(mode ? kb_mode_from_name(mode) : -1);
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, SK_PROTOCOL_NAME, NULL, NULL);
    lock();
    u->next = g.units;
    g.units = u;
    unlock();
    *out = u;
    return ESP_OK;
}

void sk_unit_close(sk_handle_t *u)
{
    if (!u) {
        return;
    }
    lock();
    for (sk_handle_t **p = &g.units; *p; p = &(*p)->next) {
        if (*p == u) {
            *p = u->next;
            break;
        }
    }
    unlock();
    free(u);
}

static void store(sk_handle_t *u, const char *key, const char *value)
{
    const char *had = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(u->cfg, key));
    if (had && !strcmp(had, value)) {
        return;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(u->cfg, key);
    if (cJSON_AddStringToObject(u->cfg, key, value)) {
        kb_unit_save_cfg(u->unit);
    }
}

// The mode the unit comes back in, for after a restart of the bridge.
static void store_mode(sk_handle_t *u)
{
    if (u->mem.mode >= 0) {
        store(u, "mode", kb_mode_name((kb_mode_t)u->mem.mode));
    }
}

// Take in the last reading, with recent commands laid over it.
static void take_reading(sk_handle_t *u, int64_t read_us)
{
    int64_t now = now_us();
    bool newer = read_us > u->sent_us;
    if (u->sent.has && newer && sk_shown(&u->sent, &u->raw.set)) {
        u->sent.has = 0;
    } else if (u->sent.has && newer && now - u->sent_us > SENT_US) {
        ESP_LOGW(TAG_POLL, "%s: the last command isn't in the unit's reading; showing what it says", kb_unit_id(u->unit));
        u->sent.has = 0;
    }
    if (u->sent.has) {
        sk_lay(&u->sent, &u->raw.set);
    } else if (sk_remember(&u->mem, &u->raw)) {
        store_mode(u);
    }
    u->have = true;
    if (strcmp(u->fw, u->raw.firmware)) {
        strcpy(u->fw, u->raw.firmware);
        kb_unit_set_info(u->unit, NULL, u->raw.mac[0] ? u->raw.mac : NULL, NULL, u->fw, NULL);
    }
    if (strcmp(u->fault, u->raw.fault)) {
        strcpy(u->fault, u->raw.fault);
        ESP_LOGW(TAG_POLL, "%s: error code %s", kb_unit_id(u->unit), u->fault[0] ? u->fault : "cleared");
    }
}

esp_err_t sk_unit_poll(sk_handle_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "SkyportHome account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    int64_t now = now_us();
    char why[48];
    lock();
    bool gone = u->read == READ_GONE;
    int64_t age = u->read_us && !gone ? now - u->read_us : INT64_MAX, paused = g.paused_us - now, hold = g.hold_us - now;
    memcpy(why, g.hold_err, sizeof(why));
    unlock();
    bool usable = age < FRESH_US;
    // Look often for a command's effect, but only for a while: longer than
    // it counts, so that the last look shows what the unit really has.
    bool looking = u->sent.has && now - u->sent_us < SENT_US + 2000LL * LOOK_POLL_MS;
    if (!usable || (looking && age > LOOK_US)) {
        esp_err_t e = ESP_ERR_NOT_FINISHED; // the request limit says nothing about the unit
        if (paused <= 0 && hold > 0) {
            e = ESP_FAIL;
        } else if (paused <= 0) {
            job_t job = {.type = JOB_READ, .unit = u, .since_us = now - (looking ? LOOK_US : FRESH_US)};
            e = submit(&job, POLL_GATE_MS);
            snprintf(why, sizeof(why), "%.47s", job.err);
        }
        if (e != ESP_OK && !usable) {
            kb_unit_set_poll_interval(u->unit, POLL_MS); // no faster while it fails
            if (e == ESP_ERR_NOT_FINISHED) {
                return KB_POLL_SKIPPED;
            }
            kb_unit_set_error(u->unit, "No status from SkyportHome: %.32s", why);
            return ESP_FAIL;
        }
    }
    lock();
    read_t r = u->read;
    int64_t read_us = u->read_us;
    bool moved = u->moved;
    u->moved = false;
    memcpy(why, u->read_err, sizeof(why));
    if (r == READ_OK) {
        u->raw = u->in;
    }
    unlock();
    if (moved) {
        ESP_LOGI(TAG_POLL, "%s: registered again in the app, found by its adapter", kb_unit_id(u->unit));
        store(u, "id", u->id);
    }
    kb_unit_set_via_cloud(u->unit, true);
    if (r != READ_OK) {
        kb_unit_set_poll_interval(u->unit, POLL_MS);
        if (r == READ_OFFLINE) {
            kb_unit_set_error(u->unit, "The unit is offline in the SkyportHome app");
        } else {
            kb_unit_set_error(u->unit, "No status from SkyportHome: %.32s", why);
        }
        return r == READ_GONE ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    take_reading(u, read_us);
    kb_unit_set_poll_interval(u->unit, u->sent.has && looking ? LOOK_POLL_MS : POLL_MS);
    // A sensor once reported stays, whether or not this reading has it: the
    // home apps would take the device for another one.
    bool room = caps->room_temp, humidity = caps->humidity, outdoor = caps->outdoor_temp;
    sk_unit_to_kb(&u->raw, &u->mem, kb_unit_cool_only(u->unit), state, caps);
    caps->room_temp |= room;
    caps->humidity |= humidity;
    caps->outdoor_temp |= outdoor;
    return ESP_OK;
}

esp_err_t sk_unit_apply(sk_handle_t *u, const kb_change_t *chg)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "SkyportHome account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!u->have) {
        // The reading says which settings the unit has.
        kb_unit_request_poll(u->unit);
        kb_unit_set_error(u->unit, "No status from SkyportHome yet");
        return ESP_ERR_INVALID_STATE;
    }
    sk_settings_t w;
    char body[448];
    sk_plan_t plan = sk_plan(&u->raw, &u->mem, chg, &w);
    if (plan == SK_PLAN_NO_MODE) {
        kb_unit_set_error(u->unit, "The unit doesn't have this mode");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (plan == SK_PLAN_NOTHING) {
        // What the unit has depends on its mode; the poll shows it again.
        ESP_LOGI(TAG_POLL, "%s: nothing sent, the unit doesn't have this setting in its mode", kb_unit_id(u->unit));
        kb_unit_request_poll(u->unit);
        return ESP_OK;
    }
    if (!sk_write_body(&w, body, sizeof(body))) {
        kb_unit_set_error(u->unit, "Command too long");
        return ESP_ERR_INVALID_SIZE;
    }
    job_t job = {.type = JOB_WRITE, .unit = u, .body = body};
    esp_err_t e = submit(&job, CMD_GATE_MS);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "Command not taken: %.42s", job.err);
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
    }
    ESP_LOGI(TAG_POLL, "%s: %s taken by the cloud", kb_unit_id(u->unit), body);
    sk_sent(&u->raw, &u->mem, &w, &u->sent);
    u->sent_us = now_us();
    store_mode(u);
    return ESP_OK;
}
