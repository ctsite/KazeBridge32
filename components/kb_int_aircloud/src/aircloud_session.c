// SPDX-License-Identifier: GPL-3.0-or-later
//
// The clouds of Hitachi's airCloud Go app and its Japanese counterpart.
// Every request runs in one task of this integration (created on demand,
// gone when nothing asked for two and a half minutes), so TLS needs a large
// stack only there and never in the unit tasks, and requests are
// serialized, at least 500 ms apart.
//
//  - The account runs on tokens alone. The password is used for the
//    person's own sign-in and kept nowhere. The tokens are renewed at half
//    their life; when the cloud itself refuses a renewal, the session is
//    over and the page asks for a new sign-in. Nothing is retried then.
//  - A family's unit list is read once for all its units, every two
//    minutes, more slowly after HTTP 429 (ag_pace_interval).
//  - A command is one job: refused values are repaired on the same
//    connection. A unit still busy with the command before is asked again
//    after a pause in which the other units have their turn.
//
// There is a push channel, which the bridge doesn't use, so no connection
// is kept: each job takes a TLS slot and gives it back.

#include "aircloud_session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "aircloud_proto.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "sdkconfig.h"

#define SEC_US 1000000LL
#define GAP_US (500LL * 1000)
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_AIRCLOUD_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 150000           // longer than the time between two lists, or it would come and go
#define POLL_GATE_MS 8000
#define FIRST_GATE_MS 20000             // a unit without a state yet waits for the first list
#define CMD_GATE_MS 30000
#define LIST_GATE_MS 20000
#define RESP_START 8192
#define RESP_CAP 32768                  // about 0.7 KB per unit in a list
// kb_core gives sign-in 45 s in all: the wait for a turn, then two clouds.
#define SIGN_IN_GATE_MS 12000
#define SIGN_IN_TIMEOUT_MS 10000
#define SIGN_IN_SECOND_US (18LL * SEC_US) // the other cloud is asked only when this little time went by
#define FAMILIES_EVERY_US (3600LL * SEC_US)
#define FULL_EVERY_US (600LL * SEC_US)  // every family is read again for a unit that is missing
#define HOLD_US (50LL * SEC_US)         // after a failed list, before the next try
#define HOLD_403_US (600LL * SEC_US)    // after HTTP 403, which no request changes
#define FORCED_EVERY_US (600LL * SEC_US) // renewals because a request was refused
#define SHOW_FAILS 3                    // renewals failed in a row before the account shows it
#define MODEL_RETRY_US (6LL * 3600 * SEC_US)
#define MODEL_SOON_US (600LL * SEC_US)
#define COMMAND_US (20LL * SEC_US)
#define COMMAND_LIST_US (30LL * SEC_US) // a command is built on a list no older than this
// The list shows a command after 15 to 30 s.
#define FIRST_LOOK_US (12LL * SEC_US)
#define LOOK_AGE_US (10LL * SEC_US)
#define OVERLAY_US (45LL * SEC_US)
#define LOOK_POLL_MS 15000
#define POLL_MS 60000
#define MAX_FAMILIES 8
#define MAX_MODELS 8
#define MAX_DEVICES CONFIG_KB_INT_AIRCLOUD_MAX_DEVICES

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

#define ENDED "the session has ended, sign in again"

typedef enum { JOB_LOGIN, JOB_LIST, JOB_COMMAND } job_type_t;

// A command on its way, on the stack of the unit's task, which waits.
typedef struct {
    ag_handle_t *u;
    const kb_change_t *chg;
    ag_build_t built;
    ag_cmd_t c;
    ag_try_t t;
    bool short_path;                    // the path of the last request
    bool running;                       // the unit is busy with the command before
    int64_t deadline_us;                // no more tries after this, 0 before the first
} command_t;

typedef struct {
    job_type_t type;
    ag_user_t user_kind;                // JOB_LOGIN
    const char *user, *password;
    ag_cloud_t cloud;                   // the one to ask first, then the one that took the login
    int64_t family;                     // JOB_LIST: the family to read, 0 for every one, which a poll
                                        // does only every FULL_EVERY_US
    int64_t max_age_us;                 // a list younger than this will do
    const char *model_of;               // look up what this unit can do as well
    command_t *cmd;                     // JOB_COMMAND
    esp_err_t result;
    char err[64];
} job_t;

typedef struct {
    int64_t id;
    int64_t read_us;                    // when the request for its list went out, 0 before
} family_t;

typedef struct {
    char id[AG_CLOUD_ID_LEN];
    ag_caps_t caps;
    bool known;
    int64_t retry_us;                   // when to ask again for an unknown one
} model_t;

// What the account holds, shared by its units. Allocated with the first
// list, freed at the sign-out; used under the lock only.
typedef struct {
    family_t fams[MAX_FAMILIES];
    int n_fams;
    int64_t fams_us;
    ag_unit_t units[MAX_DEVICES];
    int n_units;
    int64_t next_full_us;
    model_t models[MAX_MODELS];
    int n_models;
    struct {
        int type;
        char id[AG_CLOUD_ID_LEN];
    } types[MAX_MODELS];                // cloud ids of models whose units don't name theirs
    int n_types;
    int64_t types_retry_us;
} account_t;

static struct {
    SemaphoreHandle_t gate;             // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock;             // the fields below, but for the worker's own
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;

    // The session.
    char *access, *refresh;
    int cloud;                          // ag_cloud_t, -1 when not known
    int64_t renew_at;                   // Unix time, 0 when not known
    int64_t renew_after_us;             // the same on the bridge's own clock, 0 when not known
    int renew_fails;
    int64_t renew_retry_us;
    bool loaded, over;
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;

    // The lists.
    account_t *a;
    ag_pace_t pace;
    int64_t paused_until_us;            // no list request before this (HTTP 429)
    int64_t hold_until_us;              // nor before this, after another failure
    char hold_err[64];

    // The cloud task's own.
    int64_t last_us;
    int64_t next_forced_us;
    bool short_path;                    // the command path that works
    unsigned stack_left;                // the least logged
    bool fields_logged, full_logged;
} g;

struct ag_handle {
    kb_unit_t *unit;
    char local[AG_LOCAL_ID_MAX + 1];
    ag_unit_t raw;                      // the last status, with recent commands laid over it
    bool have;
    ag_caps_t model, caps;              // from the cloud or the defaults, and with what was learned
    ag_mem_t mem;
    ag_overlay_t overlay;
    int64_t sent_us;                    // when the last command was taken
    bool look;                          // a list read since then is still wanted
    bool fault;
    char shown_model[KB_MODEL_LEN];
};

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

void ag_session_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        g.cloud = -1;
    }
}

// Kept out of its caller's frame: a TLS handshake runs below these, on a
// stack with little to spare.
#define OWN_FRAME __attribute__((noinline))

// ---- Session -----------------------------------------------------------------------

static void free_tokens(void) // with the lock held
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    g.access = g.refresh = NULL;
}

static int64_t unix_now(void)
{
    return kb_core_clock_synced() ? (int64_t)time(NULL) : 0;
}

// A token document and its strings.
static void doc_wipe(cJSON *doc)
{
    for (cJSON *c = doc ? doc->child : NULL; c; c = c->next) {
        if (cJSON_IsString(c) && c->valuestring) {
            memset(c->valuestring, 0, strlen(c->valuestring));
        }
    }
    cJSON_Delete(doc);
}

static bool save_doc(const char *access, const char *refresh, int64_t renew_at)
{
    cJSON *t = cJSON_CreateObject();
    if (!t) {
        return false;
    }
    if (access) {
        cJSON_AddStringToObject(t, "access", access);
    }
    if (refresh) {
        cJSON_AddStringToObject(t, "refresh", refresh);
    }
    if (renew_at) {
        cJSON_AddNumberToObject(t, "renew_at", (double)renew_at);
    }
    bool ok = kb_core_account_tokens_save(AG_INTEGRATION_ID, t) == ESP_OK;
    doc_wipe(t);
    if (!ok) {
        ESP_LOGW(TAG, AG_BRAND ": could not store the session");
    }
    return ok;
}

// Take a new pair: stored first, then used, because the old refresh token
// may have stopped working. `own`: from the person's sign-in. A pair the
// cloud task obtained by itself is dropped when the account was signed out
// meanwhile; the lock is held while it is stored, so a sign-out erases it
// afterwards and never before.
static bool take_tokens(ag_tokens_t *t, bool own, ag_cloud_t cloud)
{
    int64_t now = unix_now();
    int64_t renew_at = ag_renew_at(t, now), after = ag_renew_after(t);
    int days = ag_refresh_days(t, now);
    lock();
    if (!own && g.stopped) {
        unlock();
        ag_tokens_free(t);
        return false;
    }
    save_doc(t->access, t->refresh, renew_at);
    free_tokens();
    g.access = t->access;
    g.refresh = t->refresh;
    g.cloud = cloud;
    g.renew_at = renew_at;
    g.renew_after_us = after ? now_us() + after * SEC_US : 0;
    g.renew_fails = 0;
    g.renew_retry_us = 0;
    g.over = false;
    g.loaded = true;
    unlock();
    // Whether a renewal really gives the refresh token another full life
    // shows here.
    char left[40];
    snprintf(left, sizeof(left), days >= 0 ? "%d days left" : "no end stated", days);
    ESP_LOGI(TAG, AG_BRAND ": %s; access token of %u bytes, renewed after %.1f days; refresh token: %s",
             own ? "signed in" : "session renewed", (unsigned)strlen(t->access), (double)after / 86400, left);
    memset(t, 0, sizeof(*t)); // the strings are the session's now
    return true;
}

// The cloud of the account document and the stored tokens, once.
static void load_session(void)
{
    lock();
    bool loaded = g.loaded || g.stopped;
    unlock();
    if (loaded) {
        return;
    }
    cJSON *doc = kb_core_account_doc(AG_INTEGRATION_ID);
    cJSON *t = kb_core_account_tokens_load(AG_INTEGRATION_ID);
    const char *a = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "access"));
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh"));
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(t, "renew_at");
    lock();
    if (!g.loaded && !g.stopped) {
        g.cloud = ag_cloud_from_name(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "cloud")));
        free_tokens();
        g.access = a && a[0] ? strdup(a) : NULL;
        g.refresh = r && r[0] ? strdup(r) : NULL;
        g.renew_at = cJSON_IsNumber(at) ? (int64_t)at->valuedouble : 0;
        g.renew_after_us = 0;
        // Without a refresh token (the cloud refused the last one, or a
        // backup without tokens was restored) only the person helps.
        g.over = !(r && r[0]);
        g.loaded = true;
    }
    unlock();
    cJSON_Delete(doc);
    doc_wipe(t);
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
        kb_core_account_set_state(AG_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS ---------------------------------------------------------------------------

// One connection for the requests of one job: one TLS handshake, about 2 s
// on the chip, instead of one per request. It holds a TLS slot until the
// job ends.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;
    bool open;                          // connected, and the last answer allows another request
} conn_t;

typedef struct {
    esp_http_client_method_t method;
    const char *path;
    const char *body;                   // JSON, or NULL
    bool renewal;                       // the token is the refresh token
    int timeout_ms;                     // 0: HTTP_TIMEOUT_MS
} req_t;

typedef struct {
    int status;
    char *resp;                         // NUL-terminated; wipe_free it
    int retry_after;                    // seconds, -1 when not stated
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

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data && evt->header_key && evt->header_value &&
        !strcasecmp(evt->header_key, "Retry-After")) {
        *(int *)evt->user_data = ag_retry_after(evt->header_value);
    }
    return ESP_OK;
}

// Read the answer's body into a buffer that grows up to RESP_CAP. A longer
// one is an error: half a list would drop units.
static esp_err_t read_body(esp_http_client_handle_t c, char **out)
{
    size_t cap = RESP_START, len = 0;
    char *buf = malloc(cap);
    while (buf) {
        if (len == cap - 1) {
            if (esp_http_client_is_complete_data_received(c)) {
                break;
            }
            if (cap >= RESP_CAP) {
                free(buf);
                return ESP_ERR_INVALID_SIZE;
            }
            char *more = realloc(buf, cap * 2);
            if (!more) {
                free(buf);
                buf = NULL;
                break;
            }
            buf = more;
            cap *= 2;
        }
        int n = esp_http_client_read(c, buf + len, (int)(cap - 1 - len));
        if (n < 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                free(buf);
                return ESP_FAIL;
            }
            n = 0;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
    }
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    buf[len] = '\0';
    *out = buf;
    return ESP_OK;
}

// One request on `k` to `cloud`. On ESP_OK, `a` holds the answer.
static esp_err_t https(conn_t *k, ag_cloud_t cloud, const req_t *q, const char *token, ans_t *a, char *err,
                       size_t err_len)
{
    memset(a, 0, sizeof(*a));
    a->retry_after = -1;
    int64_t wait = g.last_us + GAP_US - now_us();
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    char *auth = token ? malloc(strlen(token) + 8) : NULL;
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
    char url[192];
    snprintf(url, sizeof(url), "%s%s", ag_cloud_base(cloud), q->path);
    if (!k->c) {
        esp_http_client_config_t cfg = {
            .url = url,
            .method = q->method,
            .timeout_ms = q->timeout_ms ? q->timeout_ms : HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = AG_USER_AGENT,
            .buffer_size = 1024,
            // A header that doesn't fit is left out without an error, and
            // the token goes in one: ag_tokens_parse refuses longer ones.
            // Over 4096 bytes, up to which malloc takes internal RAM.
            .buffer_size_tx = AG_TOKEN_MAX + 1024,
            .disable_auto_redirect = true,
            .event_handler = on_event,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else {
        // Same host: the connection stays.
        esp_http_client_set_url(k->c, url);
        esp_http_client_set_method(k->c, q->method);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
        free(auth);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_user_data(c, &a->retry_after);
    // The app sends these with every request, and the cloud looks at them.
    esp_http_client_set_header(c, "Accept", "application/json");
    esp_http_client_set_header(c, "Content-Type", "application/json; charset=UTF-8");
    if (auth) {
        sprintf(auth, "Bearer %s", token);
        esp_http_client_set_header(c, "Authorization", auth);
    } else {
        esp_http_client_delete_header(c, "Authorization");
    }
    if (q->renewal) {
        esp_http_client_set_header(c, "isRefreshToken", "true");
    } else {
        esp_http_client_delete_header(c, "isRefreshToken");
    }
    int blen = q->body ? (int)strlen(q->body) : 0;
    bool reused = k->open;
    esp_err_t e;
    for (;;) {
        g.last_us = now_us();
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, q->body, blen) != blen) {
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
        ESP_LOGI(TAG_HTTP, AG_BRAND ": the cloud closed the kept connection; connecting again");
        esp_http_client_close(c);
        reused = false;
    }
    if (e == ESP_OK) {
        a->status = esp_http_client_get_status_code(c);
        e = read_body(c, &a->resp);
    }
    // Kept only after a whole answer that allows another request.
    k->open = e == ESP_OK && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_set_user_data(c, NULL);
    g.last_us = now_us();
    wipe_free(auth);
    if (e != ESP_OK) {
        // The paths carry the cloud's numbers for families and units only.
        ESP_LOGW(TAG_HTTP, AG_BRAND " %s: %s", q->path,
                 e == ESP_ERR_INVALID_SIZE ? "reply too long" : esp_err_to_name(e));
        snprintf(err, err_len, e == ESP_ERR_INVALID_SIZE ? "reply too long"
                               : e == ESP_ERR_NO_MEM     ? "out of memory"
                                                         : "cloud unreachable");
        return e == ESP_ERR_NO_MEM ? e : ESP_FAIL;
    }
    return ESP_OK;
}

// ---- Sign-in and renewal -----------------------------------------------------------

// The person's sign-in at one cloud. `err` says why when it isn't taken.
static ag_login_t login_at(ag_cloud_t cloud, const char *body, ag_tokens_t *t, char *err, size_t err_len)
{
    memset(t, 0, sizeof(*t));
    conn_t k = {0};
    const req_t q = {.method = HTTP_METHOD_POST, .path = AG_PATH_LOGIN, .body = body, .timeout_ms = SIGN_IN_TIMEOUT_MS};
    ans_t a;
    esp_err_t e = https(&k, cloud, &q, NULL, &a, err, err_len);
    conn_close(&k);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, AG_BRAND ": sign-in at the %s cloud: %s", ag_cloud_name(cloud), err);
        return AG_LOGIN_UNREACHABLE;
    }
    ag_tokens_res_t r = ag_tokens_parse(a.resp, t);
    ag_login_t v = ag_login_class(a.status, a.resp, r == AG_TOKENS_OK);
    ag_error_t why;
    ag_error_parse(a.resp, &why);
    ESP_LOGI(TAG, AG_BRAND ": sign-in at the %s cloud: HTTP %d %s", ag_cloud_name(cloud), a.status,
             v == AG_LOGIN_OK ? "taken" : ag_error_text(&why));
    if (v != AG_LOGIN_OK) {
        ag_tokens_free(t);
        snprintf(err, err_len, "%s cloud: %s (HTTP %d)", ag_cloud_name(cloud),
                 a.status != 200             ? "no usable answer"
                 : r == AG_TOKENS_TOO_LONG   ? "token too long"
                 : r == AG_TOKENS_NO_MEMORY  ? "out of memory"
                                             : "no tokens in the answer",
                 a.status);
    }
    wipe_free(a.resp);
    return v;
}

static esp_err_t login_job(job_t *job)
{
    char *body = ag_login_body(job->user_kind, job->user, job->password);
    if (!body) {
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    // An account exists at one of the clouds, and the other one answers as
    // to a wrong password. So both are asked rather than the person.
    int64_t start = now_us();
    ag_tokens_t t;
    char err2[sizeof(job->err)];
    ag_login_t v = login_at(job->cloud, body, &t, job->err, sizeof(job->err));
    if (v != AG_LOGIN_OK) {
        ag_login_t v2 = AG_LOGIN_UNREACHABLE;
        ag_cloud_t other = job->cloud == AG_CLOUD_GLOBAL ? AG_CLOUD_JAPAN : AG_CLOUD_GLOBAL;
        snprintf(err2, sizeof(err2), "no time left for the %s cloud", ag_cloud_name(other));
        if (now_us() - start < SIGN_IN_SECOND_US) {
            v2 = login_at(other, body, &t, err2, sizeof(err2));
        }
        if (v2 == AG_LOGIN_OK) {
            job->cloud = other;
        }
        if (v != AG_LOGIN_UNREACHABLE) {
            memcpy(job->err, err2, sizeof(job->err));
        }
        v = ag_login_choose(v, v2);
    }
    wipe_free(body);
    switch (v) {
    case AG_LOGIN_OK:
        take_tokens(&t, true, job->cloud);
        job->err[0] = '\0';
        return ESP_OK;
    case AG_LOGIN_UNKNOWN:
        snprintf(job->err, sizeof(job->err), "neither cloud knows this account and password");
        return ESP_ERR_INVALID_ARG;
    case AG_LOGIN_UNVERIFIED:
        snprintf(job->err, sizeof(job->err), "the account isn't confirmed in the app yet");
        return ESP_ERR_INVALID_ARG;
    case AG_LOGIN_LOCKED:
        snprintf(job->err, sizeof(job->err), "the cloud has locked the account for a while");
        return KB_ACCOUNT_LOCKED;
    case AG_LOGIN_LIMITED:
        snprintf(job->err, sizeof(job->err), "too many sign-ins for now (HTTP 429)");
        return KB_ACCOUNT_LOCKED;
    case AG_LOGIN_BLOCKED:
        snprintf(job->err, sizeof(job->err), "the cloud refuses the bridge (HTTP 403)");
        return ESP_FAIL;
    default:
        return ESP_FAIL; // job->err says which
    }
}

// Renew the pair. ESP_ERR_INVALID_STATE: the session is over.
static OWN_FRAME esp_err_t renew(conn_t *k, char *err, size_t err_len)
{
    lock();
    char *rt = g.refresh ? strdup(g.refresh) : NULL;
    int cloud = g.cloud;
    unlock();
    if (!rt || cloud < 0) {
        wipe_free(rt);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    const req_t q = {.method = HTTP_METHOD_POST, .path = AG_PATH_REFRESH, .renewal = true};
    ans_t a;
    if (k->open) {
        // On a connection of its own: a kept one that turns out to be
        // closed means sending again, and a refresh token may be good for
        // one use only.
        esp_http_client_close(k->c);
        k->open = false;
    }
    esp_err_t e = https(k, (ag_cloud_t)cloud, &q, rt, &a, err, err_len);
    wipe_free(rt);
    ag_renew_t v = AG_RENEW_LATER;
    ag_tokens_t t = {0};
    if (e == ESP_OK) {
        ag_tokens_res_t r = ag_tokens_parse(a.resp, &t);
        v = ag_renew_class(a.status, a.resp, r == AG_TOKENS_OK);
        if (v != AG_RENEW_OK) {
            ag_error_t why;
            ag_error_parse(a.resp, &why);
            ESP_LOGW(TAG, AG_BRAND ": session renewal: HTTP %d %s", a.status, ag_error_text(&why));
            snprintf(err, err_len, "session not renewed (HTTP %d)", a.status);
        }
        wipe_free(a.resp);
    }
    if (v == AG_RENEW_OK) {
        if (take_tokens(&t, false, (ag_cloud_t)cloud)) {
            return ESP_OK;
        }
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    ag_tokens_free(&t);
    lock();
    if (g.stopped) {
        unlock();
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    int wait = 0;
    if (v == AG_RENEW_LATER) {
        wait = ag_renew_wait_s(++g.renew_fails);
        g.renew_retry_us = now_us() + wait * SEC_US;
    } else {
        // Refused by the cloud itself. The access token, where there is one
        // left, serves until it is refused too.
        g.over = true;
        wipe_free(g.refresh);
        g.refresh = NULL;
        save_doc(g.access, NULL, 0);
    }
    unlock();
    if (v == AG_RENEW_LATER) {
        ESP_LOGW(TAG, AG_BRAND ": session not renewed (%s); the tokens stay, next try in %d s", err, wait);
        return ESP_FAIL;
    }
    ESP_LOGW(TAG, AG_BRAND ": the cloud ended the session; sign in again in the settings");
    snprintf(err, err_len, ENDED);
    report(KB_ACCOUNT_ERROR, ENDED);
    return ESP_ERR_INVALID_STATE;
}

// A usable access token, renewed when half its life has passed. `force`:
// the cloud just refused the one there is.
static esp_err_t ensure_session(conn_t *k, bool force, char *err, size_t err_len)
{
    load_session();
    int64_t now = now_us(), clock = unix_now();
    lock();
    bool stopped = g.stopped || g.cloud < 0;
    bool have = g.access && !force;
    bool due = (g.renew_after_us && now >= g.renew_after_us) || (g.renew_at && clock && clock >= g.renew_at);
    bool over = g.over || !g.refresh;
    bool later = now < g.renew_retry_us;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (have && (!due || over || later)) {
        return ESP_OK;
    }
    if (over) {
        snprintf(err, err_len, ENDED);
        report(KB_ACCOUNT_ERROR, ENDED);
        return ESP_ERR_INVALID_STATE;
    }
    if (later) {
        snprintf(err, err_len, "session not renewed yet");
        return ESP_FAIL;
    }
    esp_err_t e = renew(k, err, err_len);
    if (e == ESP_OK || have) {
        return ESP_OK;
    }
    lock();
    int fails = g.renew_fails;
    unlock();
    if (fails >= SHOW_FAILS) {
        // The tokens stay and the tries go on, but nothing works meanwhile,
        // and a new sign-in may help.
        report(KB_ACCOUNT_ERROR, err);
    }
    return e;
}

// A request with the access token. When the cloud refuses the token, it is
// renewed and the request repeated, once, and not again for a while: a
// token refused right after its renewal isn't the reason. ESP_OK means that
// there is an answer; the caller reads its status.
static esp_err_t call(conn_t *k, const req_t *q, ans_t *a, char *err, size_t err_len)
{
    bool force = false;
    for (int attempt = 0;; attempt++) {
        memset(a, 0, sizeof(*a));
        esp_err_t e = ensure_session(k, force, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        lock();
        char *token = g.access ? strdup(g.access) : NULL;
        int cloud = g.cloud;
        unlock();
        if (!token || cloud < 0) {
            wipe_free(token);
            snprintf(err, err_len, "no session");
            return ESP_ERR_INVALID_STATE;
        }
        e = https(k, (ag_cloud_t)cloud, q, token, a, err, err_len);
        if (e != ESP_OK) {
            wipe_free(token);
            return e;
        }
        bool taken = a->status >= 200 && a->status < 300;
        bool refused = a->status == 401 || (a->status == 403 && !ag_is_gate(a->status, a->resp));
        if (taken || !refused || attempt || now_us() < g.next_forced_us) {
            wipe_free(token);
            lock();
            bool over = g.over;
            unlock();
            if (taken && !over) {
                report(KB_ACCOUNT_CONNECTED, NULL);
            }
            return ESP_OK;
        }
        g.next_forced_us = now_us() + FORCED_EVERY_US;
        ESP_LOGI(TAG, AG_BRAND ": the cloud refused the access token (HTTP %d); renewing it", a->status);
        lock();
        if (a->status == 401 && g.access && !strcmp(g.access, token)) {
            wipe_free(g.access);
            g.access = NULL;
        }
        unlock();
        wipe_free(token);
        wipe_free(a->resp);
        a->resp = NULL;
        force = true;
    }
}

// ---- The account's lists (in the cloud task) ----------------------------------------

// The shared lists, with the lock held; NULL after a sign-out or without
// memory.
static account_t *account(void)
{
    if (!g.a && !g.stopped) {
        g.a = calloc(1, sizeof(*g.a));
    }
    return g.stopped ? NULL : g.a;
}

static family_t *family_find(account_t *a, int64_t id)
{
    for (int i = 0; a && i < a->n_fams; i++) {
        if (a->fams[i].id == id) {
            return &a->fams[i];
        }
    }
    return NULL;
}

// An answer without the data asked for. ESP_ERR_NOT_FINISHED: the request
// limit, so no list for a while. ESP_ERR_NOT_ALLOWED: HTTP 403.
static OWN_FRAME esp_err_t refused(const ans_t *a, const char *what, char *err, size_t err_len)
{
    if (a->status == 429) {
        lock();
        int64_t now = now_us();
        int wait = ag_pace_limited(&g.pace, a->retry_after, now / SEC_US);
        g.paused_until_us = now + wait * SEC_US;
        int every = ag_pace_interval(&g.pace, now / SEC_US);
        unlock();
        ESP_LOGW(TAG, AG_BRAND ": request limit reached; no list for %d s, then every %d s", wait, every);
        snprintf(err, err_len, "HTTP 429, paused for %d s", wait);
        return ESP_ERR_NOT_FINISHED;
    }
    ag_error_t e;
    ag_error_parse(a->resp, &e);
    ESP_LOGW(TAG, AG_BRAND ": %s: HTTP %d %s", what, a->status, ag_error_text(&e));
    snprintf(err, err_len, a->status == 403 ? "HTTP %d, the cloud refuses the bridge" : "HTTP %d", a->status);
    return a->status == 403 ? ESP_ERR_NOT_ALLOWED : ESP_ERR_INVALID_RESPONSE;
}

static bool ok(const ans_t *a)
{
    return a->status >= 200 && a->status < 300;
}

static OWN_FRAME esp_err_t read_families(conn_t *k, char *err, size_t err_len)
{
    const req_t q = {.method = HTTP_METHOD_GET, .path = AG_PATH_FAMILIES};
    ans_t a;
    esp_err_t e = call(k, &q, &a, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    int64_t ids[MAX_FAMILIES];
    int n = -1;
    if (!ok(&a)) {
        e = refused(&a, "families", err, err_len);
    } else if ((n = ag_families_parse(a.resp, ids, MAX_FAMILIES)) < 0) {
        snprintf(err, err_len, "unreadable family list");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    wipe_free(a.resp);
    if (e != ESP_OK) {
        return e;
    }
    lock();
    account_t *ac = account();
    if (ac) {
        family_t next[MAX_FAMILIES];
        for (int i = 0; i < n; i++) {
            const family_t *had = family_find(ac, ids[i]);
            next[i] = had ? *had : (family_t){.id = ids[i]};
        }
        memcpy(ac->fams, next, sizeof(next[0]) * (size_t)n);
        ac->n_fams = n;
        ac->fams_us = now_us();
        // The units of a family that is gone go with it.
        int kept = 0;
        for (int i = 0; i < ac->n_units; i++) {
            if (family_find(ac, ac->units[i].family)) {
                ac->units[kept++] = ac->units[i];
            }
        }
        ac->n_units = kept;
    }
    unlock();
    if (!ac) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

// Which optional fields a cloud's list has isn't known for all.
static OWN_FRAME void log_fields(const char *body)
{
    char names[360];
    ag_unit_fields(body, names, sizeof(names));
    ESP_LOGI(TAG, AG_BRAND ": fields of a unit: %s", names);
}

static OWN_FRAME esp_err_t read_units(conn_t *k, int64_t family, char *err, size_t err_len)
{
    char path[96];
    snprintf(path, sizeof(path), AG_PATH_UNITS, (long long)family);
    const req_t q = {.method = HTTP_METHOD_GET, .path = path};
    ans_t a;
    int64_t asked = now_us();
    esp_err_t e = call(k, &q, &a, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    ag_unit_t *units = NULL;
    int n = -1, total = 0;
    if (!ok(&a)) {
        e = refused(&a, "unit list", err, err_len);
    } else if (!(units = calloc(MAX_DEVICES, sizeof(*units)))) {
        snprintf(err, err_len, "out of memory");
        e = ESP_ERR_NO_MEM;
    } else if ((n = ag_units_parse(a.resp, family, units, MAX_DEVICES, &total)) < 0) {
        snprintf(err, err_len, "unreadable unit list");
        e = ESP_ERR_INVALID_RESPONSE;
    } else if (n && !g.fields_logged) {
        g.fields_logged = true;
        log_fields(a.resp);
    }
    wipe_free(a.resp);
    if (e != ESP_OK) {
        free(units);
        return e;
    }
    lock();
    account_t *ac = account();
    if (ac) {
        // The new list replaces the family's units, and those it names that
        // another family's older list still holds.
        int kept = 0;
        for (int i = 0; i < ac->n_units; i++) {
            bool gone = ac->units[i].family == family;
            for (int j = 0; j < n && !gone; j++) {
                gone = !strcmp(units[j].local, ac->units[i].local);
            }
            if (!gone) {
                ac->units[kept++] = ac->units[i];
            }
        }
        int room = MAX_DEVICES - kept;
        total += kept;
        n = n > room ? room : n;
        memcpy(&ac->units[kept], units, sizeof(*units) * (size_t)n);
        ac->n_units = kept + n;
        family_t *f = family_find(ac, family);
        if (f) {
            f->read_us = asked;
        }
    }
    unlock();
    free(units);
    if (!ac) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (total > MAX_DEVICES && !g.full_logged) {
        g.full_logged = true;
        ESP_LOGW(TAG, AG_BRAND ": %d units on the account, only %d are read", total, MAX_DEVICES);
    }
    return ESP_OK;
}

static const ag_unit_t *unit_find(const account_t *a, const char *local)
{
    for (int i = 0; a && i < a->n_units; i++) {
        if (!strcmp(a->units[i].local, local)) {
            return &a->units[i];
        }
    }
    return NULL;
}

// The key to a unit's capabilities, "" when not known.
static const char *cloud_id_of(const account_t *a, const ag_unit_t *u)
{
    if (u->cloud_id[0]) {
        return u->cloud_id;
    }
    for (int i = 0; i < a->n_types; i++) {
        if (a->types[i].type == u->type) {
            return a->types[i].id;
        }
    }
    return "";
}

static model_t *model_find(account_t *a, const char *cloud_id)
{
    for (int i = 0; i < a->n_models; i++) {
        if (!strcmp(a->models[i].id, cloud_id)) {
            return &a->models[i];
        }
    }
    return NULL;
}

// Whether asking the cloud about a unit's model now may tell more.
static bool model_due(account_t *a, const ag_unit_t *u, int64_t now)
{
    if (u->kind != AG_KIND_RAC) {
        return false;
    }
    const char *id = cloud_id_of(a, u);
    if (!id[0]) {
        return u->type >= 0 && a->n_types < MAX_MODELS && now >= a->types_retry_us;
    }
    const model_t *m = model_find(a, id);
    return m ? !m->known && now >= m->retry_us : a->n_models < MAX_MODELS;
}

// The cloud id of a unit whose list entry has none.
static OWN_FRAME void read_cloud_id(conn_t *k, int64_t family, int type)
{
    char path[96], err[64], id[AG_CLOUD_ID_LEN] = "";
    snprintf(path, sizeof(path), AG_PATH_CLOUD_IDS, (long long)family);
    const req_t q = {.method = HTTP_METHOD_GET, .path = path};
    ans_t a;
    esp_err_t e = call(k, &q, &a, err, sizeof(err));
    int found = 0;
    if (e == ESP_OK) {
        if (ok(&a)) {
            found = ag_cloud_id_find(a.resp, type, id);
        } else {
            refused(&a, "model ids", err, sizeof(err));
        }
        wipe_free(a.resp);
    }
    if (found == 1) {
        ESP_LOGI(TAG, AG_BRAND ": model %d is %s", type, id);
    } else if (e == ESP_OK) {
        ESP_LOGI(TAG, AG_BRAND ": model %d: %s; using what most units take", type,
                 found == 2 ? "several ids" : "no id");
    }
    lock();
    account_t *ac = account();
    if (ac && found == 1 && ac->n_types < MAX_MODELS) {
        ac->types[ac->n_types].type = type;
        snprintf(ac->types[ac->n_types].id, AG_CLOUD_ID_LEN, "%s", id);
        ac->n_types++;
    } else if (ac) {
        ac->types_retry_us = now_us() + (e == ESP_OK ? MODEL_RETRY_US : MODEL_SOON_US);
    }
    unlock();
}

static OWN_FRAME void read_model(conn_t *k, const char *cloud_id)
{
    char *body = ag_caps_body(cloud_id);
    ag_caps_t caps;
    ag_caps_default(&caps);
    char err[64] = "";
    ans_t a = {0};
    const req_t q = {.method = HTTP_METHOD_POST, .path = AG_PATH_CAPS, .body = body};
    esp_err_t e = body ? call(k, &q, &a, err, sizeof(err)) : ESP_ERR_NO_MEM;
    free(body);
    bool known = false;
    if (e == ESP_OK) {
        if (!ok(&a)) {
            refused(&a, "capabilities", err, sizeof(err));
        } else {
            known = ag_caps_parse(a.resp, cloud_id, &caps);
        }
        wipe_free(a.resp);
    }
    if (known) {
        // Fan steps as bits: AUTO, LV1 to LV6, LVA, NOWIND.
        ESP_LOGI(TAG, AG_BRAND ": %s: louver %s%s, fan steps cool %x dry %x fan %x auto %x", cloud_id,
                 caps.swing_v ? "V" : "", caps.swing_h ? "H" : "", caps.m[AG_MODE_COOL].fans, caps.m[AG_MODE_DRY].fans,
                 caps.m[AG_MODE_FAN].fans, caps.m[AG_MODE_AUTO].fans);
    } else {
        ESP_LOGI(TAG, AG_BRAND ": %s: capabilities not known; using what most units take", cloud_id);
    }
    lock();
    account_t *ac = account();
    model_t *m = ac ? model_find(ac, cloud_id) : NULL;
    if (ac && !m && ac->n_models < MAX_MODELS) {
        m = &ac->models[ac->n_models++];
        snprintf(m->id, sizeof(m->id), "%s", cloud_id);
    }
    if (m) {
        m->known = known;
        m->caps = caps;
        m->retry_us = now_us() + (e == ESP_OK ? MODEL_RETRY_US : MODEL_SOON_US);
    }
    unlock();
}

// What a unit can do, as far as the cloud says. Without it the unit works
// with the defaults, so nothing here fails the job.
static void look_up_model(conn_t *k, const char *local)
{
    char id[AG_CLOUD_ID_LEN] = "";
    for (int step = 0; step < 2; step++) {
        lock();
        account_t *a = account();
        const ag_unit_t *u = unit_find(a, local);
        bool due = u && now_us() >= g.paused_until_us && model_due(a, u, now_us());
        int64_t family = u ? u->family : 0;
        int type = u ? u->type : -1;
        if (u) {
            snprintf(id, sizeof(id), "%s", cloud_id_of(a, u));
        }
        unlock();
        if (!due) {
            return;
        }
        if (id[0]) {
            read_model(k, id);
            return;
        }
        read_cloud_id(k, family, type);
    }
}

static esp_err_t list_job(conn_t *k, job_t *job)
{
    int64_t now = now_us();
    lock();
    account_t *a = account();
    bool stopped = g.stopped;
    bool all = job->family == 0;
    int64_t paused = g.paused_until_us - now;
    // Another unit may have read the list while this one waited its turn.
    const family_t *f = family_find(a, job->family);
    bool want = all ? !job->model_of || !a || now >= a->next_full_us
                    : !f || !f->read_us || now - f->read_us > job->max_age_us;
    bool fams = a && (all || !f || now - a->fams_us > FAMILIES_EVERY_US);
    unlock();
    if (!a) {
        snprintf(job->err, sizeof(job->err), stopped ? "not signed in" : "out of memory");
        return stopped ? ESP_ERR_INVALID_STATE : ESP_ERR_NO_MEM;
    }
    if (want && paused > 0) {
        snprintf(job->err, sizeof(job->err), "request limit, paused for %d s", (int)(paused / SEC_US) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    esp_err_t e = ESP_OK;
    if (want && fams) {
        e = read_families(k, job->err, sizeof(job->err));
    }
    if (want && e == ESP_OK) {
        int64_t ids[MAX_FAMILIES];
        int n = 0;
        lock();
        for (int i = 0; g.a && i < g.a->n_fams; i++) {
            if (all || g.a->fams[i].id == job->family) {
                ids[n++] = g.a->fams[i].id;
            }
        }
        unlock();
        for (int i = 0; i < n && e == ESP_OK; i++) {
            e = read_units(k, ids[i], job->err, sizeof(job->err));
        }
    }
    if (want) {
        lock();
        g.hold_until_us = e == ESP_OK || e == ESP_ERR_NOT_FINISHED ? 0
                          : now_us() + (e == ESP_ERR_NOT_ALLOWED ? HOLD_403_US : HOLD_US);
        snprintf(g.hold_err, sizeof(g.hold_err), "%s", job->err);
        if (all && e == ESP_OK && g.a) {
            g.a->next_full_us = now_us() + FULL_EVERY_US;
        }
        unlock();
    }
    if (e == ESP_OK && job->model_of) {
        look_up_model(k, job->model_of);
    }
    return e;
}

// ---- A unit's view of the lists ------------------------------------------------------

typedef struct {
    bool found;
    bool model_due;
    int64_t read_us;                    // when its family's list was asked for
    int64_t next_full_us;
    int64_t hold_us, paused_us;         // still to wait, 0 or less for none
    int64_t every_us;                   // how old a list may get
} view_t;

// Bring a unit up to date from the shared list, with recent commands laid
// over it. Called in the unit's task, or in the cloud task while the unit's
// waits.
static view_t view(ag_handle_t *u)
{
    view_t v = {0};
    int64_t now = now_us();
    lock();
    v.hold_us = g.hold_until_us - now;
    v.paused_us = g.paused_until_us - now;
    v.every_us = ag_pace_interval(&g.pace, now / SEC_US) * SEC_US;
    account_t *a = g.a;
    const ag_unit_t *s = unit_find(a, u->local);
    const family_t *f = s ? family_find(a, s->family) : NULL;
    if (a) {
        v.next_full_us = a->next_full_us;
    }
    if (f && f->read_us) {
        v.found = true;
        v.read_us = f->read_us;
        v.model_due = model_due(a, s, now);
        u->raw = *s;
        const char *id = cloud_id_of(a, s);
        const model_t *m = model_find(a, id);
        if (m && m->known) {
            u->model = m->caps;
        }
        snprintf(u->raw.cloud_id, sizeof(u->raw.cloud_id), "%s", id);
    }
    unlock();
    if (!v.found) {
        return v;
    }
    bool newer = u->sent_us && v.read_us > u->sent_us;
    if (newer && now - u->sent_us > OVERLAY_US) {
        u->overlay.mask = 0; // the list has the last word
    }
    ag_overlay_lay(&u->overlay, &u->raw, newer);
    if (newer && !u->overlay.mask) {
        u->look = false;
    }
    ag_mem_see(&u->mem, &u->model, &u->raw);
    ag_caps_effective(&u->model, &u->mem, &u->caps);
    u->have = true;
    return v;
}

// ---- Commands (in the cloud task) ----------------------------------------------------

// Build a command on what the unit does now. A command carries the whole
// state, so one built on an old list would undo what somebody changed with
// the remote since.
static esp_err_t command_start(conn_t *k, job_t *job, command_t *m)
{
    view_t v = view(m->u);
    if (v.found && now_us() - v.read_us > COMMAND_LIST_US && v.paused_us <= 0 && v.hold_us <= 0) {
        esp_err_t e = read_units(k, m->u->raw.family, job->err, sizeof(job->err));
        // Refused by the cloud: the list there is has to do. Without a
        // connection or a session the command would fail as well.
        if (e != ESP_OK && e != ESP_ERR_NOT_FINISHED && e != ESP_ERR_NOT_ALLOWED && e != ESP_ERR_INVALID_RESPONSE) {
            return e;
        }
        job->err[0] = '\0';
        v = view(m->u);
    }
    if (!v.found) {
        snprintf(job->err, sizeof(job->err), "no longer on this account");
        return ESP_ERR_NOT_FOUND;
    }
    m->built = ag_cmd_build(&m->u->raw, &m->u->caps, &m->u->mem, m->chg, &m->c);
    m->deadline_us = now_us() + COMMAND_US;
    return ESP_OK;
}

static esp_err_t command_job(conn_t *k, job_t *job)
{
    command_t *m = job->cmd;
    m->running = false;
    if (!m->deadline_us) {
        esp_err_t e = command_start(k, job, m);
        if (e != ESP_OK || m->built != AG_BUILD_OK) {
            return e;
        }
    }
    for (;;) {
        m->short_path = g.short_path != m->t.other_path;
        char path[160];
        snprintf(path, sizeof(path), AG_PATH_COMMAND, m->short_path ? AG_COMMAND_SHORT : AG_COMMAND_STATUS,
                 (long long)m->u->raw.rac_id, (long long)m->u->raw.family);
        char *body = ag_cmd_body(&m->c, m->short_path);
        if (!body) {
            snprintf(job->err, sizeof(job->err), "out of memory");
            return ESP_ERR_NO_MEM;
        }
        const req_t q = {.method = HTTP_METHOD_PUT, .path = path, .body = body};
        ans_t a;
        m->t.sent++;
        esp_err_t e = call(k, &q, &a, job->err, sizeof(job->err));
        free(body);
        if (e != ESP_OK) {
            return e;
        }
        ag_field_t field;
        char why[AG_WHY_LEN];
        ag_answer_t r = ag_cmd_answer(a.status, a.resp, &field, why);
        wipe_free(a.resp);
        snprintf(job->err, sizeof(job->err), "HTTP %d%s%s", a.status, why[0] ? ", " : "", why);
        bool more = m->t.sent < AG_SENDS_MAX && now_us() < m->deadline_us;
        switch (r) {
        case AG_ANSWER_DONE:
            if (m->t.other_path) {
                g.short_path = m->short_path;
                m->t.other_path = false;
                ESP_LOGI(TAG, AG_BRAND ": this account's commands go to %s",
                         m->short_path ? AG_COMMAND_SHORT : AG_COMMAND_STATUS);
            }
            return ESP_OK;
        case AG_ANSWER_RUNNING:
            m->running = true;
            return ESP_ERR_NOT_FINISHED;
        case AG_ANSWER_REFUSED:
            if (more && ag_cmd_repair(&m->c, &m->u->caps, &m->t, field, m->short_path)) {
                // What testers should report: a model that takes other
                // values than the cloud or the defaults say.
                ESP_LOGI(TAG, AG_BRAND ": %s in %s refused; trying target %.1f, fan %s, louver %s, humidity %d", why,
                         m->c.mode_word, (double)(m->short_path ? m->c.short_idu : m->c.idu), m->c.fan, m->c.swing,
                         m->c.hum);
                continue;
            }
            return ESP_ERR_INVALID_ARG;
        case AG_ANSWER_NO_REASON:
            if (more && !m->t.other_path) {
                m->t.other_path = true;
                ESP_LOGI(TAG, AG_BRAND ": command refused without a reason (HTTP %d); trying the other path", a.status);
                continue;
            }
            if (more && ag_cmd_repair(&m->c, &m->u->caps, &m->t, AG_FIELD_MODE, m->short_path)) {
                m->t.other_path = false;
                ESP_LOGI(TAG, AG_BRAND ": trying %s instead", m->c.mode_word);
                continue;
            }
            return ESP_ERR_INVALID_ARG;
        default:
            return ESP_FAIL;
        }
    }
}

// ---- The cloud task ------------------------------------------------------------------

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WORKER_IDLE_MS)) > 0;
        job_t *job = g.job;
        if (job) {
            g.job = NULL;
            job->err[0] = '\0';
            conn_t k = {0};
            job->result = job->type == JOB_LOGIN     ? login_job(job)
                          : job->type == JOB_COMMAND ? command_job(&k, job)
                                                     : list_job(&k, job);
            conn_close(&k);
            unsigned left = (unsigned)uxTaskGetStackHighWaterMark(NULL);
            if (!g.stack_left || left + 100 < g.stack_left) {
                g.stack_left = left;
                ESP_LOGI(TAG, AG_BRAND ": cloud task has %u bytes of stack left", left);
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
// to live with the caller, which waits as long as the job takes, so nothing
// of a unit is used after the unit's task went on.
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
    if (!g.worker && xTaskCreate(worker, "ag_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        xSemaphoreGive(g.gate);
        ESP_LOGE(TAG, AG_BRAND ": no memory for the cloud task");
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
    if (stopped) {
        return false;
    }
    if (started) {
        return true;
    }
    if (!checked) {
        // Units may poll before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(AG_INTEGRATION_ID);
        has = doc != NULL;
        cJSON_Delete(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

esp_err_t ag_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len)
{
    char name[96];
    ag_user_t kind = ag_user_read(user, name, sizeof(name));
    if (kind == AG_USER_NO_COUNTRY || kind == AG_USER_BAD || !password || !password[0]) {
        snprintf(err, err_len, kind == AG_USER_NO_COUNTRY ? "the phone number needs its country code, like +81"
                                                          : "an email address or phone number and a password needed");
        return ESP_ERR_INVALID_ARG;
    }
    ag_session_init();
    // The cloud that took the account before is asked first.
    cJSON *had = kb_core_account_doc(AG_INTEGRATION_ID);
    int cloud = ag_cloud_from_name(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(had, "cloud")));
    cJSON_Delete(had);
    job_t job = {.type = JOB_LOGIN, .user_kind = kind, .user = name, .password = password,
                 .cloud = cloud < 0 ? AG_CLOUD_GLOBAL : (ag_cloud_t)cloud};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (e == ESP_OK && !cJSON_AddStringToObject(doc, "cloud", ag_cloud_name(job.cloud))) {
        e = ESP_ERR_NO_MEM;
    }
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e == ESP_ERR_NOT_FINISHED ? ESP_FAIL : e;
}

esp_err_t ag_session_start(const cJSON *doc)
{
    (void)doc; // read again with the tokens
    ag_session_init();
    lock();
    g.stopped = false;
    g.started = true;
    g.has_doc = true;
    g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    g.paused_until_us = 0;
    g.hold_until_us = 0;
    unlock();
    load_session();
    lock();
    bool over = g.over || g.cloud < 0;
    unlock();
    // Tokens are checked, and renewed when it is time, with the first
    // request. An account without units makes none.
    report(over ? KB_ACCOUNT_ERROR : KB_ACCOUNT_CONNECTED, over ? ENDED : NULL);
    return ESP_OK;
}

void ag_session_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.stopped = true;
    g.started = false;
    g.has_doc = false;
    g.doc_checked = true;
    free_tokens();
    g.cloud = -1;
    g.renew_at = g.renew_after_us = g.renew_retry_us = 0;
    g.renew_fails = 0;
    g.loaded = g.over = false;
    g.reported = KB_ACCOUNT_NONE;
    // The cloud task uses the lists under the lock only.
    free(g.a);
    g.a = NULL;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

esp_err_t ag_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    (void)timeout_ms;
    if (!signed_in()) {
        return ESP_OK;
    }
    job_t job = {.type = JOB_LIST};
    esp_err_t e = submit(&job, LIST_GATE_MS);
    lock();
    int n = g.a ? g.a->n_units : 0;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, AG_BRAND ": units not read: %s", job.err);
        if (e != ESP_ERR_NOT_FINISHED || !n) {
            unlock();
            return ESP_FAIL;
        }
        // Held back by the request limit: what the polls know will do.
    }
    ag_unit_t *units = n ? malloc((size_t)n * sizeof(*units)) : NULL;
    for (int i = 0; units && i < n; i++) {
        units[i] = g.a->units[i];
        snprintf(units[i].cloud_id, sizeof(units[i].cloud_id), "%s", cloud_id_of(g.a, &g.a->units[i]));
    }
    unlock();
    if (n && !units) {
        return ESP_ERR_NO_MEM;
    }
    int usable = 0;
    for (int i = 0; i < n; i++) {
        const ag_unit_t *u = &units[i];
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.id, sizeof(c.id), AG_INTEGRATION_ID ":%s", u->local);
        snprintf(c.name, sizeof(c.name), "%s", u->name[0] ? u->name : u->local);
        snprintf(c.protocol, sizeof(c.protocol), "%s", AG_PROTOCOL_NAME);
        snprintf(c.model, sizeof(c.model), "%.*s", KB_MODEL_LEN - 1, ag_model(u->cloud_id));
        c.kind = KB_KIND_CLIMATE;
        c.cloud = true;
        c.status = KB_CAND_READY;
        if (u->kind != AG_KIND_RAC || !u->thing[0] || !u->rac_id) {
            // Every unit of the account is listed; only room air
            // conditioners can be added.
            c.status = KB_CAND_UNSUPPORTED;
            snprintf(c.reason, sizeof(c.reason), "unsupported_type");
        }
        usable += c.status == KB_CAND_READY;
        found(&c, ctx);
    }
    free(units);
    ESP_LOGI(TAG, AG_BRAND ": %d room air conditioners, %d other units on the account", usable, n - usable);
    return ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t ag_unit_open(kb_unit_t *unit, ag_handle_t **out)
{
    ag_session_init();
    ag_handle_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    // The hardware's id. The cloud's own numbers for the unit and its
    // family may change, so they are looked up in the list each time.
    snprintf(u->local, sizeof(u->local), "%s", kb_unit_local_id(unit));
    ag_mem_init(&u->mem);
    ag_caps_default(&u->model);
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, AG_PROTOCOL_NAME, NULL, NULL);
    *out = u;
    return ESP_OK;
}

void ag_unit_close(ag_handle_t *u)
{
    free(u);
}

esp_err_t ag_unit_poll(ag_handle_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "airCloud Go account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!u->have && caps->swing_h) {
        // Seen before the bridge restarted: without the model's
        // capabilities only the unit's own reports tell of this louver.
        u->mem.seen_h = true;
    }
    view_t v = view(u);
    int64_t now = now_us();
    // The list shows a command after a while: look for it then.
    bool looking = u->look && now - u->sent_us >= FIRST_LOOK_US;
    int64_t age = now - v.read_us, usual = v.every_us - 5 * SEC_US;
    bool usable = v.found && age <= usual;
    bool stale = !v.found || age > (looking ? LOOK_AGE_US : usual);
    if (stale && !usable) {
        if (v.paused_us > 0) {
            return KB_POLL_SKIPPED; // the request limit says nothing about the unit
        }
        if (v.hold_us > 0) {
            lock();
            char why[sizeof(g.hold_err)];
            memcpy(why, g.hold_err, sizeof(why));
            unlock();
            kb_unit_set_error(u->unit, "No status from airCloud: %s", why);
            return ESP_FAIL;
        }
    }
    bool ask = (stale || v.model_due) && v.paused_us <= 0 && (v.hold_us <= 0 || !stale);
    if (!v.found && now < v.next_full_us) {
        ask = false; // every family was read a moment ago
    }
    if (ask) {
        job_t job = {.type = JOB_LIST, .family = v.found ? u->raw.family : 0,
                     .max_age_us = looking ? LOOK_AGE_US : usual, .model_of = u->local};
        esp_err_t e = submit(&job, u->have ? POLL_GATE_MS : FIRST_GATE_MS);
        if (e != ESP_OK && !usable) {
            if (e == ESP_ERR_NOT_FINISHED) {
                return KB_POLL_SKIPPED; // busy with another unit, or paused
            }
            kb_unit_set_error(u->unit, "No status from airCloud: %s", job.err);
            return e == ESP_ERR_INVALID_STATE ? e : ESP_FAIL;
        }
        v = view(u);
    }
    if (!v.found) {
        kb_unit_set_error(u->unit, "No longer on this airCloud Go account");
        return ESP_ERR_NOT_FOUND;
    }

    kb_unit_set_poll_interval(u->unit, u->look ? LOOK_POLL_MS : POLL_MS);
    const char *model = ag_model(u->raw.cloud_id);
    if (model[0] && strncmp(model, u->shown_model, sizeof(u->shown_model) - 1)) {
        snprintf(u->shown_model, sizeof(u->shown_model), "%.*s", KB_MODEL_LEN - 1, model);
        kb_unit_set_info(u->unit, NULL, NULL, NULL, NULL, u->shown_model);
    }
    kb_unit_set_via_cloud(u->unit, true);
    if (u->raw.fault != u->fault) {
        u->fault = u->raw.fault;
        ESP_LOGW(TAG_POLL, "%s: %s", kb_unit_id(u->unit),
                 u->fault ? "reports a fault; the app says which" : "the fault is gone");
    }
    if (!u->raw.online) {
        kb_unit_set_error(u->unit, "The unit is offline in the airCloud Go app");
        return ESP_FAIL;
    }
    ag_unit_to_kb(&u->raw, &u->caps, &u->mem, state, caps);
    return ESP_OK;
}

esp_err_t ag_unit_apply(ag_handle_t *u, const kb_change_t *chg)
{
    // Again for a unit still busy with the command before: it takes a few
    // seconds, and the other units have their turn meanwhile.
    static const uint16_t AGAIN_MS[] = {1000, 1500, 2500, 3000};
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "airCloud Go account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!u->have) {
        // A command carries the unit's whole state, so none goes out before
        // it is known.
        kb_unit_request_poll(u->unit);
        kb_unit_set_error(u->unit, "No status from airCloud yet");
        return ESP_ERR_INVALID_STATE;
    }
    command_t m = {.u = u, .chg = chg};
    job_t job = {.type = JOB_COMMAND, .cmd = &m};
    esp_err_t e;
    for (size_t i = 0;; i++) {
        e = submit(&job, CMD_GATE_MS);
        if (!m.running || i >= sizeof(AGAIN_MS) / sizeof(AGAIN_MS[0]) || m.t.sent >= AG_SENDS_MAX ||
            now_us() >= m.deadline_us) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(AGAIN_MS[i]));
    }
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "Command not taken: %s", m.running ? "the unit is still busy" : job.err);
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
    }
    if (m.built == AG_BUILD_NO_MODE) {
        kb_unit_set_error(u->unit, "The unit doesn't have this mode");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (m.built == AG_BUILD_NOTHING) {
        return ESP_OK;
    }
    ag_cmd_learn(&u->mem, &m.c, &m.t, m.short_path);
    ag_overlay_add(&u->overlay, &u->raw, &m.c, chg->mask);
    ag_cmd_to_unit(&m.c, &u->raw);
    u->sent_us = now_us();
    u->look = true;
    ESP_LOGI(TAG_POLL, "%s: command taken by the cloud", kb_unit_id(u->unit));
    return ESP_OK;
}
