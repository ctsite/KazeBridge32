// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Comfort Cloud session. Every request runs in one task of this
// integration (created on demand, gone after two idle minutes), one at a
// time, on a connection that lives as long as its job and holds one of
// kb_core's TLS slots:
//
//  - every request to the app's service comes out of the account's budget
//    (cc_sched.h), at least a second after the last one; a person's
//    commands are always sent;
//  - after HTTP 429 nothing is sent for 15 minutes, up to 4 hours when it
//    goes on, commands included: asking on makes the block longer, and it
//    signs the person's phone out as well;
//  - nothing is sent before the clock is set, which the request key and
//    the tokens' end depend on.
//
// The account keeps no password. The access token lasts a day and is
// renewed an hour before its end with the refresh token, which changes each
// time: the new one is stored before the new access token is used, only
// this task renews, and always on a new connection, so that no request is
// repeated by the client underneath. Only the service's plain "no longer
// valid" ends the session; the person then signs in again.

#include "cc_session.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cc_auth.h"
#include "cc_proto.h"
#include "cc_sched.h"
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
#include "kb_crypto.h"
#include "kb_webauth.h"
#include "sdkconfig.h"

#define GAP_US (1 * CC_US)
#define TIMEOUT_MS 15000
#define SIGN_IN_TIMEOUT_MS 10000
#define SIGN_IN_US (40 * CC_US)    // kb_core gives a sign-in 45 s in all
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_COMFORTCLOUD_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000
#define POLL_GATE_MS 6000
#define CMD_GATE_MS 30000
#define SIGN_IN_GATE_MS 15000
#define LIST_GATE_MS 20000

#define PAGE_CAP 65536             // a page of the sign-in, or the device list
#define STATUS_CAP 8192            // a status is about 1 KB
#define TOKEN_CAP 16384
#define DISCARD_CAP (512 * 1024)   // read past at most this much of a page nobody reads
// esp_http_client writes the request line and the headers through one
// buffer, and a header that doesn't fit is left out without an error. Both
// sizes are over 4096 bytes, up to which malloc takes internal RAM, scarce
// while a handshake runs.
#define TX_API 4608
#define TX_LARGE 8192              // the sign-in's cookies, or a long access token

#define DAY_S 86400                // an access token's life
#define RENEW_EARLY_S 3600
#define RENEW_AGAIN_US (600 * CC_US)   // after the sign-in service refused for now,
#define RENEW_SOON_US (120 * CC_US)    // or didn't answer
#define RENEW_FORCED_US (3600 * CC_US) // a refused token is exchanged at most this often
#define RENEW_RETRY_US (10 * CC_US)    // a lost answer is asked for again within this
#define TOKENS_MAX 3500            // the token document, bytes; without the access token when it is longer
#define HOLD_US (3600 * CC_US)     // new terms, or a session the service refuses: look again
#define LOOKUP_US (6 * 3600 * CC_US)
#define LOCKED_US (900 * CC_US)    // no sign-in after the service refused one for too many tries
#define PENDING_US (600 * CC_US)   // a sign-in waiting for its code
#define LIST_AGE_US (120 * CC_US)
#define OVERLAY_US (60 * CC_US)    // a cached status may be older than a command this long
#define STATUS_OLD_S 1800
#define CLOCK_WAIT_MS 10000
#define SESSION_OVER "The session ended; sign in again"
#define MAX_DEVICES CONFIG_KB_INT_COMFORTCLOUD_MAX_DEVICES

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

typedef enum { JOB_SIGN_IN, JOB_CALL } job_type_t;

typedef struct {
    job_type_t type;
    cc_flow_t *flow;       // JOB_SIGN_IN
    int64_t deadline_us;
    const char *path;      // JOB_CALL
    const char *body;      // a POST when set
    const char *what;      // for the log
    size_t cap;            // the longest answer read
    int status;
    int code;              // the service's own number
    cc_answer_t answer;    // valid once `answered`
    bool answered;
    bool silent;           // the last request got no HTTP answer at all
    char *resp;            // the answer, NUL-terminated; the submitter frees it
    uint32_t epoch;        // the sign-in this job belongs to
    esp_err_t result;
    char err[KB_ERR_LEN];
} job_t;

static struct {
    SemaphoreHandle_t gate; // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock; // the fields below it
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;
    int64_t last_us;        // the session task's: when the service was last asked
    bool stack_logged;

    uint32_t epoch;         // goes up at every sign-out
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;

    char *access, *refresh;
    int64_t access_until;   // Unix time, seconds
    char scope[CC_SCOPE_LEN];
    char client[128];       // the service's clientId for this sign-in
    char version[CC_VERSION_LEN];
    bool loaded;            // the stored tokens were read
    bool ended;             // the service ended the session
    int64_t renew_us;       // no renewal before
    int64_t renewed_us;     // the last one that worked, 0 for none

    cc_budget_t budget;
    cc_pause_t limit;       // HTTP 429
    int64_t locked_us;      // no sign-in before, after too many tries at one
    int64_t hold_us;        // nothing is sent until then,
    char hold[KB_ERR_LEN];  // for this reason
    int64_t lookup_us;      // no version lookup before
    int64_t start_us;       // the last first read planned after a start
    cc_unit_t *units;       // the open ones
    int n_units;

    cc_flow_t *pending;     // a sign-in waiting for the person's code
    char pending_user[96];
    uint8_t pending_pass[KB_SHA256_LEN];
    int64_t pending_us;
    esp_timer_handle_t pending_timer;

    cc_device_t *list;      // the last device list
    int n_list;
    int64_t list_us;
    bool listing;           // it is being read
} g;

struct cc_unit {
    kb_unit_t *unit;
    cc_unit_t *next;        // in g.units
    // With the lock held:
    bool failing;           // its last poll failed
    bool again;             // the account works again since then
    char guid[CC_GUID_LEN];
    int type;
    bool slash_encoded;     // how the service takes this GUID in a path
    cc_ac_t ac;             // the last status, with recent commands laid over it
    cc_mem_t mem;
    bool have;
    cc_ac_t sent;           // the status as the last command left it
    uint32_t sent_fields;   // CC_P_* it changed
    int64_t sent_us;
    cc_sched_t sched;
    bool told;              // what the unit has was logged
    bool told_old;          // so was that its status is an old one
    bool silent;            // its last request got no answer at all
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

void cc_session_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        strlcpy(g.version, CC_APP_VERSION, sizeof(g.version));
    }
}

static void report(uint32_t epoch, kb_account_state_t state, const char *err)
{
    lock();
    bool tell = g.started && g.epoch == epoch && (g.reported != state || state == KB_ACCOUNT_ERROR);
    if (tell) {
        g.reported = state;
    }
    unlock();
    if (tell) {
        kb_core_account_set_state(CC_INTEGRATION_ID, state, err);
    }
}

// ---- Tokens ----------------------------------------------------------------------

static void free_tokens(void) // with the lock held
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    g.access = g.refresh = NULL;
    g.access_until = 0;
}

// Store the session. The access token is kept too, so that a restart
// doesn't cost a renewal, unless the document grows too long with it.
// With the lock held: a sign-out waits, and then erases what was stored.
static bool save_tokens(void)
{
    if (!g.refresh) {
        return false;
    }
    bool ok = false;
    for (int with_access = 1; with_access >= 0 && !ok; with_access--) {
        cJSON *t = cJSON_CreateObject();
        bool built = t && cJSON_AddStringToObject(t, "refresh", g.refresh) &&
                     cJSON_AddStringToObject(t, "scope", g.scope) && cJSON_AddStringToObject(t, "client", g.client) &&
                     cJSON_AddStringToObject(t, "version", g.version);
        if (built && with_access && g.access) {
            built = cJSON_AddStringToObject(t, "access", g.access) &&
                    cJSON_AddNumberToObject(t, "until", (double)g.access_until);
        }
        size_t len = strlen(g.refresh) + strlen(g.scope) + strlen(g.client) + (g.access ? strlen(g.access) : 0) + 128;
        if (built && (!with_access || len <= TOKENS_MAX)) {
            ok = kb_core_account_tokens_save(CC_INTEGRATION_ID, t) == ESP_OK;
        }
        cJSON_Delete(t);
    }
    if (!ok) {
        ESP_LOGE(TAG, CC_BRAND ": could not store the session; a restart now would end it");
    }
    return ok;
}

// Keep the tokens of a sign-in or a renewal: stored first, then used.
// False after a sign-out meanwhile; *stored says whether a restart would
// find them.
static bool set_tokens(uint32_t epoch, kb_wa_tokens_t *t, const char *scope, bool *stored)
{
    *stored = false;
    lock();
    if (g.epoch != epoch) {
        unlock();
        return false; // signed out meanwhile
    }
    wipe_free(g.access);
    g.access = t->access;
    t->access = NULL;
    if (t->refresh) {
        wipe_free(g.refresh);
        g.refresh = t->refresh;
        t->refresh = NULL;
    }
    if (scope && scope[0]) {
        strlcpy(g.scope, scope, sizeof(g.scope));
    }
    g.access_until = (int64_t)time(NULL) + (t->expires_in > 0 ? t->expires_in : DAY_S);
    g.loaded = true;
    g.ended = false;
    *stored = save_tokens();
    unlock();
    return true;
}

static void load_tokens(void)
{
    cJSON *t = kb_core_account_tokens_load(CC_INTEGRATION_ID);
    const char *refresh = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh"));
    const char *access = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "access"));
    const char *scope = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "scope"));
    const char *client = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "client"));
    const char *version = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "version"));
    const cJSON *until = cJSON_GetObjectItemCaseSensitive(t, "until");
    lock();
    if (!g.loaded && !g.stopped) {
        free_tokens();
        g.refresh = refresh && refresh[0] ? strdup(refresh) : NULL;
        if (access && access[0] && cJSON_IsNumber(until)) {
            g.access = strdup(access);
            g.access_until = (int64_t)until->valuedouble;
        }
        strlcpy(g.scope, scope ? scope : "", sizeof(g.scope));
        strlcpy(g.client, client ? client : "", sizeof(g.client));
        if (cc_version_cmp(version, g.version) > 0) {
            strlcpy(g.version, version, sizeof(g.version));
        }
        g.loaded = true;
        g.ended = !g.refresh;
    }
    unlock();
    cJSON_Delete(t);
}

// ---- What holds requests back ---------------------------------------------------------

// Why nothing may be sent now; false when it may.
static bool held(char *why, size_t len)
{
    int64_t now = now_us();
    lock();
    bool limit = cc_pause_on(&g.limit, now), hold = now < g.hold_us;
    if (g.ended) {
        snprintf(why, len, "%s", SESSION_OVER);
    } else if (limit) {
        snprintf(why, len, "Too many requests; paused for %d min", (int)((g.limit.until_us - now) / CC_US / 60) + 1);
    } else if (hold) {
        snprintf(why, len, "%s", g.hold);
    }
    bool any = g.ended || limit || hold;
    unlock();
    return any;
}

static void hold(uint32_t epoch, int64_t us, const char *why)
{
    lock();
    if (g.epoch == epoch) {
        g.hold_us = now_us() + us;
        strlcpy(g.hold, why, sizeof(g.hold));
    }
    unlock();
    ESP_LOGW(TAG, CC_BRAND ": %s; nothing is sent for %d min", why, (int)(us / CC_US / 60));
    report(epoch, KB_ACCOUNT_ERROR, why);
}

static void limit_reached(uint32_t epoch)
{
    lock();
    uint32_t s = cc_pause_begin(&g.limit, now_us());
    unlock();
    ESP_LOGW(TAG, CC_BRAND ": the service refuses more requests (HTTP 429); pausing for %u min", (unsigned)(s / 60));
    report(epoch, KB_ACCOUNT_ERROR, "Panasonic refuses more requests for now");
}

// ---- HTTPS -----------------------------------------------------------------------

// One connection for the requests of one job, kept while they go to one
// host. It holds a TLS slot until it is closed.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;
    bool open;      // connected, and the last answer allows another request
    int tx;
    char origin[96];
} conn_t;

typedef struct {
    const char *name, *value; // a NULL value leaves the header out
} header_t;

#define MAX_HEADERS 12

typedef struct {
    bool post;
    const char *url;
    const char *body;
    const char *what;      // for the log
    header_t h[MAX_HEADERS];
    int n_h;
    kb_wa_jar_t *jar;      // cookies to send and keep, or NULL
    size_t cap;            // the longest answer; 0 reads past it
    int timeout_ms;
    bool elsewhere;        // Apple's lookup: carries nothing of the account
} req_t;

typedef struct {
    int status;
    char *location;        // malloc'd, or NULL
    char *body;            // malloc'd and NUL-terminated, NULL when read past
} answer_t;

typedef struct {
    kb_wa_jar_t *jar;
    char host[96];
    char *location;
} heads_t;

static void add(req_t *q, const char *name, const char *value)
{
    if (q->n_h < MAX_HEADERS) {
        q->h[q->n_h++] = (header_t){name, value};
    }
}

static void answer_free(answer_t *a)
{
    wipe_free(a->location);
    wipe_free(a->body);
    memset(a, 0, sizeof(*a));
}

static void client_free(conn_t *k)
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
    client_free(k);
    if (k->slot) {
        kb_core_tls_release();
        k->slot = false;
    }
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    heads_t *h = evt->user_data;
    if (!h || evt->event_id != HTTP_EVENT_ON_HEADER || !evt->header_key || !evt->header_value) {
        return ESP_OK;
    }
    if (!strcasecmp(evt->header_key, "Location")) {
        wipe_free(h->location);
        h->location = strdup(evt->header_value);
    } else if (!strcasecmp(evt->header_key, "Set-Cookie") && h->jar) {
        if (!kb_wa_jar_take(h->jar, h->host, evt->header_value)) {
            ESP_LOGW(TAG_HTTP, CC_BRAND ": a cookie of %u bytes was not kept (%d are)",
                     (unsigned)strlen(evt->header_value), h->jar->n);
        }
    }
    return ESP_OK;
}

// Read the answer's body into *out, or past it when cap is 0.
static esp_err_t read_body(esp_http_client_handle_t c, size_t cap, char **out, bool *too_long)
{
    size_t room = cap ? cap : 1024, len = 0, seen = 0;
    char *buf = malloc(room);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    for (;;) {
        int n = esp_http_client_read(c, buf + len, (int)(room - 1 - len));
        if (n < 0) {
            if (!esp_http_client_is_complete_data_received(c)) {
                free(buf);
                return ESP_FAIL;
            }
            break;
        }
        if (n == 0) {
            *too_long = cap && len == room - 1 && !esp_http_client_is_complete_data_received(c);
            break;
        }
        seen += (size_t)n;
        if (cap) {
            len += (size_t)n;
        } else if (seen > DISCARD_CAP) {
            break; // the connection closes instead
        }
    }
    buf[len] = '\0';
    if (cap && !*too_long) {
        *out = buf;
    } else {
        wipe_free(buf);
    }
    return ESP_OK;
}

// One request on `k`. ESP_OK once an answer came, whatever its status.
static esp_err_t https(conn_t *k, const req_t *q, answer_t *a, char *err, size_t err_len)
{
    memset(a, 0, sizeof(*a));
    // Whatever carries something of the account goes to Panasonic's hosts
    // (or its sign-in provider's) and over HTTPS, or not at all.
    char origin[96];
    heads_t heads = {.jar = q->jar};
    if ((!q->elsewhere && !cc_url_trusted(q->url) && strncmp(q->url, CC_API_BASE "/", sizeof(CC_API_BASE))) ||
        !kb_wa_url_origin(q->url, origin, sizeof(origin)) ||
        !kb_wa_url_host(q->url, heads.host, sizeof(heads.host))) {
        snprintf(err, err_len, "the address isn't the service's");
        return ESP_ERR_INVALID_ARG;
    }
    char *cookies = q->jar ? kb_wa_jar_header(q->jar, heads.host) : NULL;
    size_t line = strlen(q->url) + 16, longest = cookies ? strlen(cookies) + 12 : 0;
    for (int i = 0; i < q->n_h; i++) {
        size_t n = q->h[i].value ? strlen(q->h[i].name) + strlen(q->h[i].value) + 8 : 0;
        longest = n > longest ? n : longest;
    }
    int tx = q->jar || line + longest > TX_API ? TX_LARGE : TX_API;
    if (line + longest > (size_t)tx) {
        ESP_LOGW(TAG_HTTP, CC_BRAND ": the %s is too long to send (address %u, longest header %u bytes)", q->what,
                 (unsigned)strlen(q->url), (unsigned)longest);
        wipe_free(cookies);
        snprintf(err, err_len, "the request is too long");
        return ESP_ERR_INVALID_SIZE;
    }
    if (k->c && (strcmp(k->origin, origin) || k->tx < tx)) {
        client_free(k); // another host, and none of this one's headers there
    }
    if (!k->slot) {
        k->slot = kb_core_tls_acquire(TLS_WAIT_MS);
        if (!k->slot) {
            wipe_free(cookies);
            snprintf(err, err_len, "no TLS slot free");
            return ESP_ERR_TIMEOUT;
        }
    }
    if (!k->c) {
        esp_http_client_config_t cfg = {
            .url = q->url,
            .timeout_ms = q->timeout_ms,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .buffer_size = 2048,
            .buffer_size_tx = tx,
            .disable_auto_redirect = true,
            .event_handler = on_event,
        };
        k->c = esp_http_client_init(&cfg);
        k->tx = tx;
        k->open = false;
        strlcpy(k->origin, origin, sizeof(k->origin));
    } else {
        esp_http_client_set_url(k->c, q->url);
        esp_http_client_set_timeout_ms(k->c, q->timeout_ms);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
        wipe_free(cookies);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_method(c, q->post ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_user_data(c, &heads);
    esp_err_t e = ESP_OK;
    for (int i = 0; i < q->n_h; i++) {
        if (q->h[i].value) {
            e = e == ESP_OK ? esp_http_client_set_header(c, q->h[i].name, q->h[i].value) : e;
        } else {
            esp_http_client_delete_header(c, q->h[i].name);
        }
    }
    if (cookies) {
        e = e == ESP_OK ? esp_http_client_set_header(c, "Cookie", cookies) : e;
    } else {
        esp_http_client_delete_header(c, "Cookie");
    }
    wipe_free(cookies);
    // A request that changes something is never sent twice, and a kept
    // connection closed at the other end shows only after sending: such a
    // request gets a new one. A sign-in's follow within a second or two,
    // where a handshake each would cost more than it saves.
    if (q->post && k->open && !q->jar) {
        esp_http_client_close(c);
        k->open = false;
    }
    bool reused = k->open && !q->post;
    int len = q->body ? (int)strlen(q->body) : 0;
    while (e == ESP_OK) {
        e = esp_http_client_open(c, len);
        if (e == ESP_OK && len && esp_http_client_write(c, q->body, len) != len) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK && esp_http_client_fetch_headers(c) < 0) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK || !reused) {
            break;
        }
        esp_http_client_close(c);
        wipe_free(heads.location);
        heads.location = NULL;
        reused = false;
        e = ESP_OK;
    }
    bool too_long = false;
    if (e == ESP_OK) {
        a->status = esp_http_client_get_status_code(c);
        e = read_body(c, q->cap, &a->body, &too_long);
    }
    k->open = e == ESP_OK && !too_long && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_set_user_data(c, NULL);
    a->location = heads.location;
    if (e != ESP_OK || too_long) {
        ESP_LOGW(TAG_HTTP, CC_BRAND ": no answer to the %s (%s)", q->what,
                 too_long ? "too long" : esp_err_to_name(e));
        snprintf(err, err_len, "%s", too_long ? "the answer is too long" : e == ESP_ERR_NO_MEM ? "out of memory"
                                                                                               : "service unreachable");
        answer_free(a);
        return e == ESP_ERR_NO_MEM ? e : ESP_FAIL;
    }
    return ESP_OK;
}

// ---- The app's service -----------------------------------------------------------------

// How long a job's next request may wait for the other side; 0 when a
// sign-in has no time left for one. Connecting and waiting for the answer
// each take that long at most, so together they stay within the rest.
static int timeout_for(const job_t *job)
{
    if (job->type != JOB_SIGN_IN) {
        return TIMEOUT_MS;
    }
    int64_t half = (job->deadline_us - now_us()) / 2000;
    return half < 1500 ? 0 : half > SIGN_IN_TIMEOUT_MS ? SIGN_IN_TIMEOUT_MS : (int)half;
}

// One request to the service with the session's headers; `token` and
// `client` are the caller's copies.
static esp_err_t ask(conn_t *k, job_t *job, const char *token, const char *client, const char *path,
                     const char *body, const char *what, size_t cap, answer_t *a, char *err, size_t err_len)
{
    int64_t wait = g.last_us ? g.last_us + GAP_US - now_us() : 0;
    if (wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    int timeout_ms = timeout_for(job);
    if (!timeout_ms) {
        snprintf(err, err_len, "the sign-in took too long");
        return ESP_FAIL;
    }
    char *url = malloc(sizeof(CC_API_BASE) + strlen(path));
    size_t n = strlen(token) + 8;
    char *bearer = malloc(n);
    char stamp[CC_TIMESTAMP_LEN], key[CC_KEY_LEN], version[CC_VERSION_LEN];
    int64_t t = (int64_t)time(NULL);
    cc_timestamp(t, stamp);
    if (!url || !bearer || !cc_api_key(t, token, key)) {
        free(url);
        free(bearer);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    sprintf(url, CC_API_BASE "%s", path);
    snprintf(bearer, n, "Bearer %s", token);
    lock();
    strlcpy(version, g.version, sizeof(version));
    unlock();
    req_t q = {.post = body != NULL, .url = url, .body = body, .what = what, .cap = cap, .timeout_ms = timeout_ms};
    add(&q, "Accept", "application/json; charset=utf-8");
    add(&q, "Content-Type", "application/json");
    add(&q, "User-Agent", "G-RAC");
    add(&q, "X-App-Name", "Comfort Cloud");
    add(&q, "X-App-Type", "1");
    add(&q, "X-App-Timestamp", stamp);
    add(&q, "X-App-Version", version);
    add(&q, "X-Cfc-Api-Key", key);
    add(&q, "X-User-Authorization-V2", bearer);
    add(&q, "X-Client-Id", client && client[0] ? client : NULL);
    g.last_us = now_us();
    lock();
    cc_budget_take(&g.budget, g.last_us, true);
    unlock();
    esp_err_t e = https(k, &q, a, err, err_len);
    g.last_us = now_us();
    job->silent = e != ESP_OK;
    wipe_free(bearer);
    free(url);
    return e;
}

// The app's current version from the App Store, after the service refused
// the one the bridge states. True when it is a higher one.
static bool look_up_version(conn_t *k, const job_t *job)
{
    int64_t now = now_us();
    int timeout_ms = timeout_for(job);
    lock();
    bool wait = now < g.lookup_us || !timeout_ms;
    g.lookup_us = wait ? g.lookup_us : now + LOOKUP_US;
    unlock();
    if (wait) {
        return false;
    }
    char agent[48], err[KB_ERR_LEN], found[CC_VERSION_LEN];
    snprintf(agent, sizeof(agent), "KazeBridge32/%s", esp_app_get_description()->version);
    req_t q = {.url = CC_VERSION_LOOKUP, .what = "version lookup", .cap = 32768, .timeout_ms = timeout_ms,
               .elsewhere = true};
    add(&q, "Accept", "application/json");
    add(&q, "User-Agent", agent);
    answer_t a;
    if (https(k, &q, &a, err, sizeof(err)) != ESP_OK) {
        return false;
    }
    bool higher = false;
    if (a.status == 200 && cc_version_parse(a.body, found)) {
        lock();
        higher = cc_version_cmp(found, g.version) > 0;
        if (higher) {
            strlcpy(g.version, found, sizeof(g.version));
            save_tokens(); // with it, when signed in
        }
        unlock();
        ESP_LOGI(TAG, CC_BRAND ": the app is at version %s%s", found,
                 higher ? "; the bridge states it from now on" : "");
    } else {
        ESP_LOGW(TAG, CC_BRAND ": the app's version was not found (HTTP %d)", a.status);
    }
    answer_free(&a);
    return higher;
}

// The service's clientId for this sign-in, which every request carries.
// Fills job->answer when the service refuses.
static esp_err_t client_login(conn_t *k, job_t *job, const char *token, char *client, size_t cap)
{
    for (int attempt = 0;; attempt++) {
        answer_t a;
        esp_err_t e = ask(k, job, token, NULL, CC_PATH_LOGIN, CC_LOGIN_BODY, "service sign-in", STATUS_CAP, &a,
                          job->err, sizeof(job->err));
        if (e != ESP_OK) {
            return e;
        }
        job->status = a.status;
        job->answer = cc_answer(a.status, a.body, &job->code);
        job->answered = true;
        bool ok = job->answer == CC_ANS_OK && cc_client_id_parse(a.body, client, cap);
        answer_free(&a);
        if (ok) {
            return ESP_OK;
        }
        if (job->answer == CC_ANS_VERSION && attempt == 0 && look_up_version(k, job)) {
            continue;
        }
        snprintf(job->err, sizeof(job->err), "service sign-in refused (HTTP %d, code %d)", job->status, job->code);
        if (job->answer == CC_ANS_OK) {
            job->answer = CC_ANS_TROUBLE; // no clientId in it
        }
        return ESP_FAIL;
    }
}

// Exchange the refresh token for new ones. ESP_ERR_INVALID_STATE: the
// service no longer takes it, so the session is over.
static esp_err_t renew(conn_t *k, uint32_t epoch, char *err, size_t err_len)
{
    lock();
    char *body = g.refresh ? cc_renew_body(g.refresh, g.scope) : NULL;
    bool have = g.refresh != NULL;
    // Until this one's outcome says otherwise.
    g.renew_us = now_us() + RENEW_SOON_US;
    unlock();
    if (!body) {
        snprintf(err, err_len, have ? "out of memory" : "not signed in");
        return have ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_STATE;
    }
    req_t q = {.post = true, .url = CC_AUTH_TOKEN_URL, .body = body, .what = "token renewal", .cap = TOKEN_CAP,
               .timeout_ms = SIGN_IN_TIMEOUT_MS};
    add(&q, "Accept", "*/*");
    add(&q, "Content-Type", "application/json");
    add(&q, "User-Agent", CC_AGENT_APP);
    add(&q, "Auth0-Client", CC_AUTH0_CLIENT);
    answer_t a;
    kb_wa_tokens_t t;
    esp_err_t e;
    int64_t start = now_us();
    bool parsed;
    for (int tries = 1;; tries++) {
        client_free(k);
        e = https(k, &q, &a, err, err_len);
        parsed = e == ESP_OK && kb_wa_tokens_parse(a.body, &t);
        // An answer that is lost, or can't be read, may have changed the
        // token at the service. Asked again at once, it is most likely to
        // take the old one once more.
        bool lost = e == ESP_FAIL || (e == ESP_OK && a.status == 200 && !parsed);
        if (!lost || tries > 1 || now_us() - start >= RENEW_RETRY_US) {
            break;
        }
        if (e == ESP_OK) {
            kb_wa_tokens_free(&t);
            answer_free(&a);
        }
    }
    client_free(k);
    wipe_free(body);
    if (e != ESP_OK) {
        return e;
    }
    lock();
    g.renew_us = now_us() + RENEW_AGAIN_US;
    unlock();
    if (a.status == 200 && parsed) {
        char scope[CC_SCOPE_LEN];
        cc_scope_parse(a.body, scope);
        bool stored; // used all the same when not: the old ones are gone
        if (set_tokens(epoch, &t, scope, &stored)) {
            lock();
            g.renewed_us = now_us();
            g.renew_us = 0;
            unlock();
            ESP_LOGI(TAG, CC_BRAND ": session renewed");
        } else {
            snprintf(err, err_len, "signed out");
            e = ESP_FAIL;
        }
    } else {
        bool over = !strcmp(t.error, "invalid_grant");
        snprintf(err, err_len, "session not renewed (HTTP %d%s)", a.status, over ? ", invalid_grant" : "");
        e = over ? ESP_ERR_INVALID_STATE : ESP_FAIL;
        if (over) {
            lock();
            bool mine = g.epoch == epoch;
            if (mine) {
                free_tokens();
                g.ended = true;
                kb_core_account_tokens_save(CC_INTEGRATION_ID, NULL);
            }
            unlock();
            if (mine) {
                ESP_LOGE(TAG, CC_BRAND ": the service ended the session; sign in again in the settings");
                report(epoch, KB_ACCOUNT_ERROR, SESSION_OVER);
            }
        } else {
            ESP_LOGW(TAG, CC_BRAND ": %s", err);
        }
    }
    kb_wa_tokens_free(&t);
    answer_free(&a);
    return e;
}

// A token to send, renewed in time, and the clientId that goes with it.
// `*token` is a copy the caller wipes and frees.
static esp_err_t ensure_session(conn_t *k, job_t *job, char **token, char *client, size_t cap)
{
    lock();
    bool over = g.epoch != job->epoch || g.stopped, loaded = g.loaded;
    unlock();
    if (over) {
        snprintf(job->err, sizeof(job->err), "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!loaded) {
        load_tokens();
    }
    lock();
    int64_t left = g.access ? g.access_until - (int64_t)time(NULL) : 0;
    bool have = g.refresh != NULL, due = left < RENEW_EARLY_S && now_us() >= g.renew_us;
    unlock();
    if (!have) {
        snprintf(job->err, sizeof(job->err), "%s", SESSION_OVER);
        report(job->epoch, KB_ACCOUNT_ERROR, SESSION_OVER);
        return ESP_ERR_INVALID_STATE;
    }
    if (due) {
        esp_err_t e = renew(k, job->epoch, job->err, sizeof(job->err));
        if (e != ESP_OK && (left < 60 || e == ESP_ERR_INVALID_STATE)) {
            return e;
        }
    } else if (left < 60) {
        snprintf(job->err, sizeof(job->err), "the session could not be renewed; trying again soon");
        return ESP_FAIL;
    }
    lock();
    *token = g.access && g.epoch == job->epoch ? strdup(g.access) : NULL;
    strlcpy(client, g.client, cap);
    unlock();
    if (!*token) {
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!client[0]) {
        esp_err_t e = client_login(k, job, *token, client, cap);
        if (e != ESP_OK) {
            wipe_free(*token);
            *token = NULL;
            return e;
        }
        lock();
        if (g.epoch == job->epoch) {
            strlcpy(g.client, client, sizeof(g.client));
            save_tokens();
        }
        unlock();
    }
    return ESP_OK;
}

// What a refusal means for the whole account.
static void refused(job_t *job)
{
    switch (job->answer) {
    case CC_ANS_LIMIT:
        limit_reached(job->epoch);
        break;
    case CC_ANS_TERMS:
        hold(job->epoch, HOLD_US, "Accept the new terms in the Comfort Cloud app");
        break;
    case CC_ANS_VERSION:
        hold(job->epoch, LOOKUP_US, "Panasonic wants a newer app; update the bridge");
        break;
    case CC_ANS_TOKEN:
        hold(job->epoch, HOLD_US, "Panasonic refuses the session for now");
        break;
    default:
        break;
    }
}

// A request of a unit or of discovery. A refused token is exchanged once,
// a refused app version looked up once, and the request repeated.
static esp_err_t call(job_t *job)
{
    conn_t k = {0};
    esp_err_t e;
    char client[sizeof(g.client)];
    bool renewed = false, looked = false;
    for (;;) {
        char *token = NULL;
        job->answered = false;
        e = ensure_session(&k, job, &token, client, sizeof(client));
        if (e == ESP_OK) {
            answer_t a;
            e = ask(&k, job, token, client, job->path, job->body, job->what, job->cap, &a, job->err,
                    sizeof(job->err));
            if (e == ESP_OK) {
                job->status = a.status;
                job->answer = cc_answer(a.status, a.body, &job->code);
                job->answered = true;
                wipe_free(job->resp);
                job->resp = a.body;
                a.body = NULL;
                answer_free(&a);
            }
        }
        wipe_free(token);
        if (!job->answered) {
            break;
        }
        if (job->answer == CC_ANS_OK && e == ESP_OK) {
            break;
        }
        if (e == ESP_OK) {
            snprintf(job->err, sizeof(job->err), "HTTP %d, code %d", job->status, job->code);
            e = ESP_FAIL;
        }
        if (job->answer == CC_ANS_VERSION && !looked) {
            looked = true;
            if (look_up_version(&k, job)) {
                continue;
            }
        }
        if (job->answer == CC_ANS_TOKEN && !renewed) {
            renewed = true;
            lock();
            // Not at every poll: each exchange can go wrong.
            bool may = g.epoch == job->epoch && (!g.renewed_us || now_us() - g.renewed_us > RENEW_FORCED_US);
            if (may) {
                g.access_until = 0;
                g.renew_us = 0;
            }
            unlock();
            if (may) {
                ESP_LOGI(TAG, CC_BRAND ": the access token was refused (code %d); renewing it", job->code);
                continue;
            }
        }
        refused(job);
        break;
    }
    conn_close(&k);
    if (e == ESP_OK) {
        report(job->epoch, KB_ACCOUNT_CONNECTED, NULL);
    }
    return e;
}

// ---- Sign-in ---------------------------------------------------------------------

static esp_err_t fail_code(cc_fail_t f)
{
    switch (f) {
    case CC_FAIL_MEMORY:
        return ESP_ERR_NO_MEM;
    case CC_FAIL_PASSWORD:
    case CC_FAIL_CODE:
        return ESP_ERR_INVALID_ARG;
    case CC_FAIL_EXPIRED:
        return KB_ACCOUNT_CODE_EXPIRED;
    case CC_FAIL_LOCKED:
        return KB_ACCOUNT_LOCKED;
    case CC_FAIL_SMS:
        return KB_ACCOUNT_TOO_MANY;
    case CC_FAIL_FACTOR:
        return KB_ACCOUNT_TERMS; // the vendor's app is where that is finished
    default:
        return ESP_FAIL;
    }
}

// Carry the sign-in's requests until it needs the person, or is through.
static void walk(conn_t *k, job_t *job)
{
    cc_flow_t *f = job->flow;
    while (f->state == CC_FLOW_SEND) {
        const cc_request_t *r = &f->req;
        if (r->wait_ms) {
            vTaskDelay(pdMS_TO_TICKS(r->wait_ms));
        }
        int timeout = timeout_for(job);
        if (!timeout) {
            ESP_LOGW(TAG, CC_BRAND ": the sign-in took too long");
            cc_flow_lost(f);
            break;
        }
        char *bearer = NULL;
        if (r->bearer) {
            size_t n = strlen(r->bearer) + 8;
            bearer = malloc(n);
            if (!bearer) {
                cc_flow_lost(f);
                break;
            }
            snprintf(bearer, n, "Bearer %s", r->bearer);
        }
        req_t q = {.post = r->post, .url = r->url, .body = r->body, .what = r->what, .jar = &f->jar,
                   .cap = r->discard ? 0 : PAGE_CAP, .timeout_ms = timeout};
        add(&q, "Accept", r->bearer ? "application/json" : "*/*");
        add(&q, "Content-Type", !r->body ? NULL : r->form ? "application/x-www-form-urlencoded" : "application/json");
        add(&q, "User-Agent", r->browser ? CC_AGENT_BROWSER : CC_AGENT_APP);
        add(&q, "Auth0-Client", r->browser ? NULL : CC_AUTH0_CLIENT);
        add(&q, "Authorization", bearer);
        answer_t a;
        esp_err_t e = https(k, &q, &a, job->err, sizeof(job->err));
        wipe_free(bearer);
        if (e != ESP_OK) {
            cc_flow_lost(f);
            break;
        }
        ESP_LOGI(TAG_HTTP, CC_BRAND ": %s: HTTP %d, %u bytes%s", r->what, a.status,
                 (unsigned)(a.body ? strlen(a.body) : 0), a.location ? ", redirected" : "");
        cc_flow_answer(f, a.status, a.location, a.body);
        answer_free(&a);
    }
}

// The service took the login: get its clientId, and look at the device
// list, which is where it first says that new terms wait.
static esp_err_t finish(conn_t *k, job_t *job)
{
    cc_flow_t *f = job->flow;
    char client[sizeof(g.client)];
    esp_err_t e = client_login(k, job, f->tokens.access, client, sizeof(client));
    if (e == ESP_OK) {
        answer_t a;
        // Without an answer the login still stands; discovery asks again.
        if (ask(k, job, f->tokens.access, client, CC_PATH_GROUP, NULL, "device list", PAGE_CAP, &a, job->err,
                sizeof(job->err)) == ESP_OK) {
            job->status = a.status;
            job->answer = cc_answer(a.status, a.body, &job->code);
            job->answered = true;
            answer_free(&a);
            if (job->answer == CC_ANS_TERMS || job->answer == CC_ANS_LIMIT) {
                e = ESP_FAIL;
            } else if (job->answer != CC_ANS_OK) {
                ESP_LOGW(TAG, CC_BRAND ": signed in, but the device list answered HTTP %d, code %d", job->status,
                         job->code);
            }
        }
    }
    if (e != ESP_OK) {
        if (job->answered && job->answer == CC_ANS_TERMS) {
            snprintf(job->err, sizeof(job->err), "new terms to accept in the app (code %d)", job->code);
            return KB_ACCOUNT_TERMS;
        }
        if (job->answered && job->answer == CC_ANS_LIMIT) {
            limit_reached(job->epoch);
            snprintf(job->err, sizeof(job->err), "too many requests (HTTP 429)");
            return KB_ACCOUNT_LOCKED;
        }
        if (job->answered && job->answer == CC_ANS_VERSION) {
            snprintf(job->err, sizeof(job->err), "the service wants a newer app; update the bridge");
        }
        return e;
    }
    if (now_us() > job->deadline_us) {
        // Soon nobody waits for the answer: no session they don't know of.
        snprintf(job->err, sizeof(job->err), "the sign-in took too long");
        return ESP_FAIL;
    }
    lock();
    bool mine = g.epoch == job->epoch;
    if (mine) {
        strlcpy(g.client, client, sizeof(g.client));
    }
    unlock();
    bool stored = false;
    if (!mine || !set_tokens(job->epoch, &f->tokens, f->scope, &stored)) {
        snprintf(job->err, sizeof(job->err), "signed out");
        return ESP_ERR_INVALID_STATE;
    }
    if (!stored) {
        // kb_core starts the session anew from what is stored.
        snprintf(job->err, sizeof(job->err), "the session could not be stored");
        return ESP_ERR_NO_MEM;
    }
    lock();
    g.hold_us = 0;
    g.renew_us = g.renewed_us = 0;
    g.locked_us = 0;
    unlock();
    job->err[0] = '\0';
    return ESP_OK;
}

static esp_err_t sign_in(job_t *job)
{
    conn_t k = {0};
    cc_flow_t *f = job->flow;
    esp_err_t e;
    f->detail[0] = '\0';
    walk(&k, job);
    if (f->state == CC_FLOW_DONE) {
        e = finish(&k, job);
    } else {
        if (f->detail[0]) {
            ESP_LOGI(TAG, CC_BRAND ": %s", f->detail);
        }
        if (f->fail != CC_FAIL_NONE) {
            strlcpy(job->err, f->detail, sizeof(job->err));
            e = fail_code(f->fail);
        } else {
            ESP_LOGI(TAG, CC_BRAND ": second factor of the account: %s", f->methods[0] ? f->methods : "not named");
            e = f->sms ? KB_ACCOUNT_CODE_SMS : KB_ACCOUNT_CODE_APP;
        }
    }
    conn_close(&k);
    return e;
}

// ---- The session task ----------------------------------------------------------------

static void free_list(void) // with the lock held
{
    free(g.list);
    g.list = NULL;
    g.n_list = 0;
}

static void worker(void *arg)
{
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WORKER_IDLE_MS)) > 0;
        job_t *job = g.job;
        if (job) {
            g.job = NULL;
            job->err[0] = '\0';
            job->result = job->type == JOB_SIGN_IN ? sign_in(job) : call(job);
            if (!g.stack_logged) {
                g.stack_logged = true;
                ESP_LOGI(TAG, CC_BRAND ": cloud task has %u bytes of stack left",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            xSemaphoreGive(g.done);
            continue;
        }
        if (!woke && xSemaphoreTake(g.gate, 0) == pdTRUE) {
            // Idle: no job can be pending while the gate is free.
            lock();
            free_list();
            unlock();
            g.worker = NULL;
            xSemaphoreGive(g.gate);
            vTaskDelete(NULL);
        }
    }
}

// Run a job in the session task and wait for it. ESP_ERR_NOT_FINISHED:
// another one runs, and nothing was sent.
static esp_err_t submit(job_t *job, uint32_t gate_ms)
{
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) != pdTRUE) {
        snprintf(job->err, sizeof(job->err), "cloud busy");
        return ESP_ERR_NOT_FINISHED;
    }
    if (!g.worker && xTaskCreate(worker, "cc_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        xSemaphoreGive(g.gate);
        ESP_LOGE(TAG, CC_BRAND ": no memory for the cloud task");
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    g.job = job;
    xTaskNotifyGive(g.worker);
    xSemaphoreTake(g.done, portMAX_DELAY);
    xSemaphoreGive(g.gate);
    return job->result;
}

// A request to the service out of the budget. ESP_ERR_NOT_FINISHED with
// nothing sent when the budget is spent (never for `must`), another
// request runs or the service is on hold.
static esp_err_t request(job_t *job, const char *path, const char *body, const char *what, size_t cap, bool must,
                         uint32_t gate_ms)
{
    memset(job, 0, sizeof(*job));
    job->type = JOB_CALL;
    job->path = path;
    job->body = body;
    job->what = what;
    job->cap = cap;
    if (held(job->err, sizeof(job->err))) {
        return ESP_ERR_NOT_FINISHED;
    }
    lock();
    job->epoch = g.epoch;
    // Taken from the budget when it is sent.
    bool may = must || !cc_budget_wait_ms(&g.budget, now_us());
    unlock();
    if (!may) {
        snprintf(job->err, sizeof(job->err), "waiting, to stay below the service's limit");
        return ESP_ERR_NOT_FINISHED;
    }
    return submit(job, gate_ms);
}

// ---- Account ---------------------------------------------------------------------------

static bool signed_in(void)
{
    if (!g.lock) {
        return false;
    }
    lock();
    bool stopped = g.stopped, known = g.started, checked = g.doc_checked, has = g.has_doc;
    unlock();
    if (stopped) {
        return false;
    }
    if (known) {
        return true;
    }
    if (!checked) {
        // Units may poll before kb_core starts the accounts.
        cJSON *doc = kb_core_account_doc(CC_INTEGRATION_ID);
        has = doc != NULL;
        cJSON_Delete(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

static void clear_pending(void) // with the lock held; the caller frees what was there
{
    g.pending = NULL;
    memset(g.pending_user, 0, sizeof(g.pending_user));
    memset(g.pending_pass, 0, sizeof(g.pending_pass));
}

static void pending_expired(void *arg)
{
    lock();
    cc_flow_t *f = NULL;
    if (g.pending && now_us() - g.pending_us >= PENDING_US - CC_US) {
        f = g.pending;
        clear_pending();
    }
    unlock();
    if (f) {
        cc_flow_free(f);
        ESP_LOGI(TAG, CC_BRAND ": the sign-in waited too long for its code");
    }
}

// Take the waiting sign-in out, for as long as it is worked on. `*since`
// is when it began.
static cc_flow_t *take_pending(const char *user, const uint8_t *pass, bool code, int64_t *since)
{
    lock();
    cc_flow_t *f = g.pending;
    *since = g.pending_us;
    bool same = f && !strcasecmp(g.pending_user, user) && now_us() - g.pending_us < PENDING_US;
    // A first call again: only a text message can be asked for anew.
    bool fits = same && (code || (f->sms && !memcmp(pass, g.pending_pass, KB_SHA256_LEN)));
    if (f && (fits || !code)) {
        clear_pending();
    }
    unlock();
    if (f && !fits && !code) {
        cc_flow_free(f); // a new sign-in replaces it
    }
    return fits ? f : NULL;
}

static void put_pending(cc_flow_t *f, uint32_t epoch, const char *user, const uint8_t *pass, int64_t since)
{
    lock();
    cc_flow_t *old = g.pending;
    if (!g.pending_timer) {
        const esp_timer_create_args_t args = {.callback = pending_expired, .name = "cc_code"};
        if (esp_timer_create(&args, &g.pending_timer) != ESP_OK) {
            g.pending_timer = NULL;
        }
    }
    bool keep = g.epoch == epoch && g.pending_timer;
    if (keep) {
        g.pending = f;
        strlcpy(g.pending_user, user, sizeof(g.pending_user));
        memcpy(g.pending_pass, pass, sizeof(g.pending_pass));
        g.pending_us = since;
        esp_timer_stop(g.pending_timer);
        int64_t left = since + PENDING_US - now_us();
        esp_timer_start_once(g.pending_timer, left > CC_US ? (uint64_t)left : CC_US);
    }
    unlock();
    cc_flow_free(keep ? old : f);
}

esp_err_t cc_sign_in(const char *user, const char *password, const char *code, char *err, size_t err_len)
{
    cc_session_init();
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "email and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    if (!kb_core_clock_synced()) {
        snprintf(err, err_len, "the bridge's clock isn't set yet");
        return ESP_FAIL;
    }
    int64_t start = now_us(), since;
    lock();
    bool limited = cc_pause_on(&g.limit, start) || start < g.locked_us;
    uint32_t epoch = g.epoch;
    unlock();
    if (limited) {
        // Another try would make the block longer.
        snprintf(err, err_len, "the service refused more requests a while ago; not asked");
        return KB_ACCOUNT_LOCKED;
    }
    uint8_t pass[KB_SHA256_LEN];
    if (!kb_sha256(password, strlen(password), pass)) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    bool with_code = code && code[0];
    cc_flow_t *f = take_pending(user, pass, with_code, &since);
    if (f && with_code) {
        cc_flow_code(f, code);
    } else if (f) {
        cc_flow_text_again(f);
    } else if (with_code) {
        snprintf(err, err_len, "no sign-in waits for this code");
        return KB_ACCOUNT_CODE_EXPIRED;
    } else {
        uint8_t r[64];
        esp_fill_random(r, sizeof(r));
        f = cc_flow_new(user, password, r);
        memset(r, 0, sizeof(r));
        since = start;
        if (!f) {
            snprintf(err, err_len, "out of memory");
            return ESP_ERR_NO_MEM;
        }
    }
    job_t job = {.type = JOB_SIGN_IN, .flow = f, .deadline_us = start + SIGN_IN_US, .epoch = epoch};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (e == ESP_ERR_NOT_FINISHED || (e == ESP_ERR_NO_MEM && f->state == CC_FLOW_SEND)) {
        cc_flow_lost(f); // it never ran
    }
    if (f->fail == CC_FAIL_LOCKED) {
        lock();
        g.locked_us = now_us() + LOCKED_US;
        unlock();
    }
    if (f->state == CC_FLOW_CODE) {
        put_pending(f, epoch, user, pass, since);
    } else {
        cc_flow_free(f);
    }
    memset(pass, 0, sizeof(pass));
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e == ESP_ERR_NOT_FINISHED ? ESP_FAIL : e;
}

esp_err_t cc_session_start(void)
{
    cc_session_init();
    lock();
    g.stopped = false;
    g.started = true;
    g.has_doc = true;
    g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    bool loaded = g.loaded;
    unlock();
    if (!loaded) {
        load_tokens();
    }
    lock();
    uint32_t epoch = g.epoch;
    unlock();
    // Nothing is sent here: the tokens are checked, and renewed when due,
    // by the first request. A restored backup brings the account but not
    // its tokens.
    char why[KB_ERR_LEN];
    bool wait = held(why, sizeof(why));
    report(epoch, wait ? KB_ACCOUNT_ERROR : KB_ACCOUNT_CONNECTED, wait ? why : NULL);
    if (epoch && !wait) {
        // Signed in again: units that failed without it could wait half an
        // hour for their next poll.
        lock();
        for (cc_unit_t *u = g.units; u; u = u->next) {
            if (u->failing) {
                u->again = true;
                kb_unit_request_poll(u->unit);
            }
        }
        unlock();
    }
    return ESP_OK;
}

void cc_session_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.epoch++;
    g.stopped = true;
    g.started = false;
    g.has_doc = false;
    g.doc_checked = true;
    free_tokens();
    g.scope[0] = g.client[0] = '\0';
    g.loaded = g.ended = false;
    g.renew_us = g.renewed_us = g.hold_us = 0;
    g.reported = KB_ACCOUNT_NONE;
    // The pause after a 429 stays: another sign-in doesn't end it.
    cc_flow_t *f = g.pending;
    clear_pending();
    free_list();
    unlock();
    cc_flow_free(f);
}

// ---- The device list ---------------------------------------------------------------

// Read the list when the last one is older than `age_us`.
static esp_err_t fetch_list(int64_t age_us, bool must, uint32_t gate_ms, char *err, size_t err_len)
{
    lock();
    bool fresh = g.list && now_us() - g.list_us < age_us, busy = g.listing && !must;
    g.listing = g.listing || !fresh;
    unlock();
    if (fresh) {
        return ESP_OK;
    }
    if (busy) {
        snprintf(err, err_len, "the device list is being read");
        return ESP_ERR_NOT_FINISHED; // for every unit
    }
    job_t job;
    esp_err_t e = request(&job, CC_PATH_GROUP, NULL, "device list", PAGE_CAP, must, gate_ms);
    if (e == ESP_OK) {
        cc_device_t *d = calloc(MAX_DEVICES, sizeof(*d));
        int total = 0, n = d ? cc_devices_parse(job.resp, d, MAX_DEVICES, &total) : -2;
        if (n < 0) {
            free(d);
            snprintf(job.err, sizeof(job.err), n == -2 ? "out of memory" : "unreadable device list");
            e = n == -2 ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_RESPONSE;
        } else {
            lock();
            if (g.epoch == job.epoch) {
                free_list();
                g.list = d;
                g.n_list = n;
                g.list_us = now_us();
                d = NULL;
            }
            unlock();
            free(d);
            if (total > n) {
                ESP_LOGW(TAG, CC_BRAND ": the account has %d devices; only %d are listed", total, n);
            }
        }
    }
    wipe_free(job.resp);
    lock();
    g.listing = false;
    unlock();
    if (e != ESP_OK) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

static bool list_entry(const char *guid, cc_device_t *out)
{
    bool found = false;
    lock();
    for (int i = 0; i < g.n_list && !found; i++) {
        if (!strcmp(g.list[i].guid, guid)) {
            *out = g.list[i];
            found = true;
        }
    }
    unlock();
    return found;
}

esp_err_t cc_discover(kb_found_cb found, void *ctx)
{
    if (!signed_in()) {
        return ESP_OK;
    }
    char err[KB_ERR_LEN] = "";
    esp_err_t e = kb_core_clock_synced() ? fetch_list(30 * CC_US, true, LIST_GATE_MS, err, sizeof(err))
                                         : ESP_ERR_INVALID_STATE;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, CC_BRAND ": device list not read: %s", err[0] ? err : "the clock isn't set yet");
        return ESP_FAIL;
    }
    int n = 0, others = 0;
    cc_device_t *d = malloc(sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    for (int i = 0;; i++) {
        lock();
        bool more = i < g.n_list;
        if (more) {
            *d = g.list[i];
        }
        unlock();
        char local[33];
        if (!more) {
            break;
        }
        if (!cc_local_id(d->guid, local)) {
            continue;
        }
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.id, sizeof(c.id), CC_INTEGRATION_ID ":%s", local);
        strlcpy(c.name, d->name[0] ? d->name : d->model[0] ? d->model : "Panasonic", sizeof(c.name));
        strlcpy(c.protocol, CC_PROTOCOL_NAME, sizeof(c.protocol));
        strlcpy(c.model, d->model, sizeof(c.model));
        // Every device on the account is listed; only air conditioners can
        // be added.
        c.kind = d->ac ? KB_KIND_CLIMATE : KB_KIND_UNKNOWN;
        c.status = d->ac ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
        c.cloud = true;
        c.cfg = cJSON_CreateObject();
        if (c.cfg) {
            cJSON_AddStringToObject(c.cfg, "guid", d->guid);
            cJSON_AddNumberToObject(c.cfg, "type", d->st.type);
        }
        n += d->ac;
        others += !d->ac;
        if (!d->ac) {
            ESP_LOGI(TAG, CC_BRAND ": a device of type %d isn't supported", d->st.type);
        }
        found(&c, ctx);
    }
    free(d);
    ESP_LOGI(TAG, CC_BRAND ": %d air conditioners, %d other devices on the account", n, others);
    return ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t cc_unit_open(kb_unit_t *unit, const cJSON *cfg, cc_unit_t **out)
{
    cc_session_init();
    const char *guid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "guid"));
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(cfg, "type");
    if (!cc_guid_ok(guid)) {
        kb_unit_set_error(unit, "No usable device id in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    cc_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    strlcpy(u->guid, guid, sizeof(u->guid));
    u->type = cJSON_IsNumber(type) ? type->valueint : -1;
    cc_ac_init(&u->ac);
    cc_mem_init(&u->mem);
    cc_sched_init(&u->sched);
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, CC_PROTOCOL_NAME, NULL, NULL);
    kb_unit_set_identity(unit, NULL, NULL, cc_guid_serial(guid));
    lock();
    u->next = g.units;
    g.units = u;
    g.n_units++;
    unlock();
    *out = u;
    return ESP_OK;
}

void cc_unit_close(cc_unit_t *u)
{
    if (u) {
        lock();
        for (cc_unit_t **p = &g.units; *p; p = &(*p)->next) {
            if (*p == u) {
                *p = u->next;
                g.n_units--;
                break;
            }
        }
        unlock();
        memset(u, 0, sizeof(*u));
        free(u);
    }
}

// What a refusal of one unit's request says about that unit.
static void unit_refusal(const job_t *job, const char *what, char *err, size_t len)
{
    if (!job->answered) {
        snprintf(err, len, "%s", job->err);
    } else if (job->answer == CC_ANS_NO_ANSWER) {
        snprintf(err, len, "The cloud can't reach this unit");
    } else if (job->answer == CC_ANS_DENIED) {
        snprintf(err, len, "The account may not %s this unit (code %d)", what, job->code);
    } else {
        snprintf(err, len, "The cloud refused (HTTP %d, code %d)", job->status, job->code);
    }
}

// One status. ESP_ERR_NOT_FINISHED: nothing was sent, or not for a reason
// of this unit's.
static esp_err_t read_status(cc_unit_t *u, bool live, cc_ac_t *ac, cc_got_t *got, char *err, size_t err_len)
{
    *got = CC_GOT_TROUBLE;
    for (int attempt = 0;; attempt++) {
        char path[sizeof(CC_PATH_STATUS_NOW) + CC_GUID_PATH_LEN];
        int n = snprintf(path, sizeof(path), "%s", live ? CC_PATH_STATUS_LIVE : CC_PATH_STATUS_NOW);
        if (!cc_guid_path(u->guid, u->slash_encoded, path + n, sizeof(path) - (size_t)n)) {
            snprintf(err, err_len, "No usable device id in the unit's settings");
            return ESP_FAIL;
        }
        job_t job;
        esp_err_t e = request(&job, path, NULL, live ? "status from the unit" : "status", STATUS_CAP, false,
                              POLL_GATE_MS);
        if (e == ESP_OK && !cc_status_parse(job.resp, u->type, ac)) {
            snprintf(err, err_len, "Unreadable status from the cloud");
            e = ESP_ERR_INVALID_RESPONSE;
        } else if (e == ESP_OK) {
            *got = CC_GOT_STATE;
        } else if (e == ESP_ERR_NOT_FINISHED) {
            strlcpy(err, job.err, err_len);
        } else {
            unit_refusal(&job, "read", err, err_len);
        }
        wipe_free(job.resp);
        u->silent = e != ESP_OK && job.silent;
        if (e == ESP_FAIL && job.answered && job.answer == CC_ANS_NO_ANSWER) {
            *got = CC_GOT_NO_ANSWER;
        }
        if (e == ESP_FAIL && job.answered && job.answer == CC_ANS_PATH && attempt == 0 && strchr(u->guid, '/')) {
            // The sources disagree about how a '/' in it is written.
            u->slash_encoded = !u->slash_encoded;
            ESP_LOGI(TAG, "%s: trying the other way to write its id", kb_unit_id(u->unit));
            continue;
        }
        return e;
    }
}

// What testers' logs should show of a unit, once. Nothing here names it.
static void tell(cc_unit_t *u, const cc_ac_t *ac)
{
    if (u->told) {
        return;
    }
    u->told = true;
    ESP_LOGI(TAG_POLL, "%s: type %d, auto %d cool %d heat %d dry %d fan %d, quiet %d powerful %d nanoe %d",
             kb_unit_id(u->unit), ac->type, ac->has_auto, ac->has_cool, ac->has_heat, ac->has_dry, ac->has_fan,
             ac->has_quiet, ac->has_powerful, ac->has_nanoe);
    ESP_LOGI(TAG_POLL, "%s: louvres %d/%d by %d, direction %d, eco %d/%d, fan steps %d, unit %d", kb_unit_id(u->unit),
             ac->has_lr, ac->lr, ac->fan_auto, ac->air_dir, ac->has_eco_func, ac->has_econavi, ac->fan_steps,
             ac->temp_unit);
}

static void took(cc_unit_t *u, cc_ac_t *ac, cc_read_t what)
{
    if (what == CC_READ_LIVE || now_us() - u->sent_us > OVERLAY_US) {
        u->sent_fields = 0;
    }
    cc_overlay(ac, &u->sent, u->sent_fields);
    if (what != CC_READ_LIST) {
        int64_t age = ac->stamp_ms ? (int64_t)time(NULL) - ac->stamp_ms / 1000 : -1;
        ESP_LOGD(TAG_POLL, "%s: %s status, %lld s old", kb_unit_id(u->unit), what == CC_READ_LIVE ? "live" : "cached",
                 (long long)age);
        bool old = age > STATUS_OLD_S;
        if (old && !u->told_old) {
            ESP_LOGI(TAG_POLL, "%s: the cloud's status is %lld min old", kb_unit_id(u->unit), (long long)(age / 60));
        }
        u->told_old = old;
        tell(u, ac);
    }
    u->ac = *ac;
    u->have = true;
    cc_mem_seen(&u->mem, ac);
}

static esp_err_t poll_unit(cc_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, CC_BRAND " account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!kb_core_clock_synced()) {
        kb_unit_set_poll_interval(u->unit, CLOCK_WAIT_MS);
        return KB_POLL_SKIPPED;
    }
    lock();
    int units = g.n_units;
    unlock();
    uint32_t interval = cc_interval_s(units, u->have && u->ac.operate == 1);
    char err[KB_ERR_LEN] = "";
    if (held(err, sizeof(err))) {
        // The whole account waits, for minutes or hours: the state shown
        // grows old, so the unit counts as not answering.
        kb_unit_set_poll_interval(u->unit, interval * 1000);
        kb_unit_set_error(u->unit, "%s", err);
        return ESP_FAIL;
    }
    lock();
    bool again = u->again;
    u->again = false;
    unlock();
    if (again) {
        cc_sched_again(&u->sched, now_us());
    }
    uint32_t wait_ms;
    cc_read_t what = cc_sched_plan(&u->sched, now_us(), caps->modes != 0, &wait_ms);
    if (what == CC_READ_WAIT) {
        kb_unit_set_poll_interval(u->unit, wait_ms);
        return KB_POLL_SKIPPED;
    }
    cc_ac_t ac;
    cc_got_t got = CC_GOT_TROUBLE;
    esp_err_t e;
    if (what == CC_READ_LIST) {
        e = fetch_list(LIST_AGE_US, false, POLL_GATE_MS, err, sizeof(err));
        cc_device_t *d = e == ESP_OK ? malloc(sizeof(*d)) : NULL;
        if (e == ESP_OK && !d) {
            e = ESP_ERR_NO_MEM;
        } else if (e == ESP_OK && !list_entry(u->guid, d)) {
            snprintf(err, sizeof(err), "The account no longer lists this unit");
            e = ESP_FAIL;
        } else if (e == ESP_OK) {
            ac = d->st;
            ac.type = u->type >= 0 ? u->type : ac.type;
            got = ac.operate >= 0 ? CC_GOT_STATE : CC_GOT_TROUBLE;
            e = got == CC_GOT_STATE ? ESP_OK : ESP_FAIL;
        }
        free(d);
    } else {
        e = read_status(u, what == CC_READ_LIVE, &ac, &got, err, sizeof(err));
    }
    if (e == ESP_ERR_NOT_FINISHED) {
        // Nothing was sent: the budget is spent, another unit's request
        // runs, or the service just asked for a pause.
        lock();
        wait_ms = cc_budget_wait_ms(&g.budget, now_us());
        unlock();
        kb_unit_set_poll_interval(u->unit, wait_ms > 5000 ? wait_ms : 5000);
        return KB_POLL_SKIPPED;
    }
    if (got == CC_GOT_STATE) {
        // The next read goes by what the unit does now: one just found
        // running isn't left alone for as long as one that is off.
        took(u, &ac, what);
        interval = cc_interval_s(units, u->ac.operate == 1);
    }
    if (got == CC_GOT_TROUBLE && u->silent && what != CC_READ_LIST) {
        // Nothing was reached, so nothing was asked of the account: don't
        // wait longer each time, or an outage outlasts itself by half an hour.
        u->sched.troubles = 0;
    }
    lock();
    int64_t start = g.start_us;
    uint32_t next = cc_sched_done(&u->sched, now_us(), what, got, interval, &start);
    g.start_us = start;
    unlock();
    if (what == CC_READ_LIVE && got == CC_GOT_NO_ANSWER && !cc_sched_gone(&u->sched)) {
        // The service can't reach the unit just now: what it last heard.
        what = CC_READ_CACHED;
        e = read_status(u, false, &ac, &got, err, sizeof(err));
        if (got == CC_GOT_STATE) {
            took(u, &ac, what);
            interval = cc_interval_s(units, u->ac.operate == 1);
            next = cc_sched_done(&u->sched, now_us(), what, got, interval, &start);
        }
    }
    kb_unit_set_poll_interval(u->unit, next);
    kb_unit_set_via_cloud(u->unit, true);
    if (got != CC_GOT_STATE) {
        if (e == ESP_ERR_NOT_FINISHED) {
            return KB_POLL_SKIPPED;
        }
        kb_unit_set_error(u->unit, "%s", err[0] ? err : "No status from the cloud");
        return e == ESP_ERR_INVALID_STATE ? e : ESP_FAIL;
    }
    if (what != CC_READ_LIST) {
        cc_to_caps(&u->ac, caps);
    }
    cc_to_state(&u->ac, &u->mem, state);
    return ESP_OK;
}

esp_err_t cc_unit_poll(cc_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    esp_err_t e = poll_unit(u, state, caps);
    if (e != KB_POLL_SKIPPED) {
        lock();
        u->failing = e != ESP_OK;
        unlock();
    }
    return e;
}

esp_err_t cc_unit_apply(cc_unit_t *u, const kb_change_t *chg)
{
    if (!u->have) {
        // Commands build on the unit's status, so none goes out before one
        // has been read.
        kb_unit_set_error(u->unit, "No status from the cloud yet");
        return ESP_ERR_INVALID_STATE;
    }
    char err[KB_ERR_LEN];
    if (held(err, sizeof(err))) {
        kb_unit_set_error(u->unit, "%s", err);
        cc_sched_command(&u->sched, now_us(), false);
        return ESP_FAIL;
    }
    cc_command_t c;
    if (!cc_command(u->guid, &u->ac, &u->mem, chg, &c)) {
        return ESP_ERR_NO_MEM;
    }
    if (!c.body) {
        if (c.mem.pending == u->mem.pending) {
            kb_unit_set_error(u->unit, "This unit doesn't have that");
            return ESP_ERR_NOT_SUPPORTED;
        }
        u->mem = c.mem; // a mode chosen while off waits for the unit to turn on
        cc_sched_command(&u->sched, now_us(), false);
        return ESP_OK;
    }
    job_t job;
    esp_err_t e = request(&job, CC_PATH_CONTROL, c.body, "command", STATUS_CAP, true, CMD_GATE_MS);
    free(c.body);
    wipe_free(job.resp);
    cc_sched_command(&u->sched, now_us(), e == ESP_OK);
    if (e != ESP_OK) {
        unit_refusal(&job, "control", err, sizeof(err));
        kb_unit_set_error(u->unit, "%s", err);
        if (job.answered && job.answer == CC_ANS_DENIED) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
    }
    // Commands in a row all stay laid over what the cloud still shows.
    uint32_t before = now_us() - u->sent_us < OVERLAY_US ? u->sent_fields : 0;
    u->ac = c.after;
    u->mem = c.mem;
    u->sent = c.after;
    u->sent_fields = before | c.sent;
    u->sent_us = now_us();
    ESP_LOGI(TAG_POLL, "%s: command taken by the cloud", kb_unit_id(u->unit));
    return ESP_OK;
}
