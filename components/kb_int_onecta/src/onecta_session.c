// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Onecta session. Every request runs in one task of this session, one
// at a time; units hand it jobs and wait. See onecta_session.h and
// docs/onecta-protocols.md.

#include "onecta_session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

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
#include "kb_config_gen.h"
#include "kb_webauth.h"
#include "onecta_proto.h"
#include "sdkconfig.h"

// The service's hosts. A bench build may point them elsewhere.
#ifndef OC_SIGN_IN_BASE
#define OC_SIGN_IN_BASE "https://cdc.daikin.eu"
#endif
#ifndef OC_TOKEN_BASE
#define OC_TOKEN_BASE "https://idp.onecta.daikineurope.com/v1"
#endif
#ifndef OC_API_BASE
#define OC_API_BASE "https://api.onecta.daikineurope.com/v1"
#endif

// The identifiers of the Onecta app, which the bridge signs in with. They
// name the app, not a person, and are the same in every copy of it. Source:
// the public project homebridge-daikin-cloud, DAIKIN_MOBILE_CONFIG in
// https://github.com/mp-consulting/homebridge-daikin-cloud/blob/170a506/src/api/daikin-types.ts
// (read 2026-12-27). The site key names Daikin's own accounts and stays
// what it is here. The client ID and secret are in onecta-app.json; when
// Daikin no longer takes them, the bridge looks for newer ones at
// KB_ONECTA_APP_URL (config/user_config.h). A build with an empty OC_APP_KEY
// leaves the integration out.
#ifndef OC_APP_KEY
#define OC_APP_KEY "3_xRB3jaQ62bVjqXU1omaEsPDVYC0Twi1zfq1zHPu_5HFT0zWkDvZJS97Yw1loJnTm"
#endif
#ifndef OC_IDS_URL
#define OC_IDS_URL KB_CFG_ONECTA_APP_URL
#endif
extern const char ids_file[] asm("_binary_onecta_app_json_start");
static oc_ids_t s_ids;                   // the ones in use
static int s_ids_built_in;               // the revision this firmware came with
static const oc_app_t APP = {OC_APP_KEY, s_ids.client, s_ids.secret};

#define SEC_US (1000LL * 1000)
#define GAP_US (400LL * 1000)            // between two requests
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_ONECTA_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 60000
#define HTTP_TIMEOUT_MS 30000
#define RENEW_TIMEOUT_MS 60000           // an answer missed costs the session
#define RENEW_AGAIN_MS 20000             // the second try: other units are waiting
#define SIGN_IN_US (40LL * SEC_US)       // kb_core gives a sign-in 45 s
#define SIGN_IN_TIMEOUT_MS 15000
#define SIGN_IN_GATE_MS 3000
#define LIST_GATE_MS 20000
#define POLL_GATE_MS 6000
#define FIRST_GATE_MS 40000
#define CMD_GATE_MS 90000
#define TX_CAP 8192                      // the request line and each header; over 4096 malloc takes PSRAM
#define ANSWER_CAP 65536                 // a sign-in's answer carries the person's profile
#define OBJECT_MAX 98304                 // one unit of the list, 5 to 11 KB seen
#define HOLD_US (50LL * SEC_US)          // after a failed list, before the next try
#define HOLD_403_US (600LL * SEC_US)
#define FORCED_EVERY_US (3600LL * SEC_US) // renewals because a request was refused
#define WITHDRAWN_US (6LL * 3600 * SEC_US) // before Daikin is asked again with identifiers it refused
#define IDS_EVERY_US (3600LL * SEC_US)   // looks for newer identifiers, while there is need of them
#define IDS_GAP_US (60LL * SEC_US)       // the same while a person is waiting
#define IDS_TIMEOUT_MS 10000
#define IDS_ROOM_US (20LL * SEC_US)      // what such a look and a second try need of a sign-in's time
#define SHOW_FAILS 3                     // renewals failed in a row before the account shows it
// Signing in again with the stored password, when the refresh token isn't
// taken any more. It never becomes a loop, and a refused password isn't
// tried again: each refusal counts towards a lock.
#define LOGIN_EVERY_US (3600LL * SEC_US)
#define LOGIN_SOON_US (600LL * SEC_US)   // the password didn't go out
#define LOGIN_LONG_US (6LL * 3600 * SEC_US) // locked, or something to do in the app
#define PAUSE_WAIT_US (60LL * SEC_US)    // a command waits out a pause no longer than this
#define FRESH_US (30LL * SEC_US)         // a list this young shows what a unit does now
#define LOOK_AGE_US (15LL * SEC_US)
#define LOOK_POLL_MS 20000
#define POLL_MS 60000
#define MAX_DEVICES CONFIG_KB_INT_ONECTA_MAX_DEVICES

// How long after a command the list is read again, until it agrees.
static const int64_t LOOKS_US[] = {20 * SEC_US, 60 * SEC_US, 185 * SEC_US};
#define N_LOOKS ((int)(sizeof(LOOKS_US) / sizeof(LOOKS_US[0])))

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

#define ENDED "the session has ended, sign in again"
#define REJECTED "the cloud refused the stored password, sign in again"
#define WITHDRAWN "the cloud refuses the app's identifiers; looking for new ones"

typedef enum { JOB_LOGIN, JOB_LIST, JOB_COMMAND } job_type_t;

typedef struct {
    job_type_t type;
    const char *user, *password;         // JOB_LOGIN
    int64_t max_age_us;                  // JOB_LIST: a list younger than this will do
    oc_handle_t *unit;                   // JOB_COMMAND
    const kb_change_t *chg;
    oc_plan_t planned;
    esp_err_t result;
    char err[64];
} job_t;

static struct {
    SemaphoreHandle_t gate;              // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock;              // the fields below, but for the worker's own
    StaticSemaphore_t gate_buf, done_buf, lock_buf;
    TaskHandle_t worker;
    job_t *volatile job;

    // The session.
    char *access, *refresh;
    int64_t renew_at;                    // Unix time, 0 when not known
    int64_t renew_after_us;              // the same on the bridge's own clock, 0 when not known
    int renew_fails;
    int64_t renew_retry_us;
    bool loaded, over;                   // over: no refresh token that works, only the password helps
    bool rejected;                       // nor does the stored password
    int64_t next_login_us;               // the next sign-in with it, not before this
    char login_err[64];                  // why the last one failed
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;

    // The list. Allocated with the first one, freed at the sign-out.
    oc_unit_t *units;
    int n_units;
    int64_t read_us;                     // when it was asked for, 0 before
    oc_limits_t limits;
    int64_t paused_until_us;             // no request before this (HTTP 429)
    int64_t hold_until_us;               // no list before this, after another failure
    char hold_err[64];

    // The cloud task's own.
    int64_t last_us;
    int64_t next_forced_us;
    int64_t refused_until_us;            // the identifiers were refused: not tried again before this
    int64_t ids_asked_us;                // the last look for newer ones
    oc_burst_t burst;
    unsigned stack_left;                 // the least logged
    bool list_logged, full_logged;
} g;

struct oc_handle {
    kb_unit_t *unit;
    char local[OC_LOCAL_LEN];
    oc_unit_t raw;                       // the last status, with recent commands laid over it
    bool have;
    oc_overlay_t overlay;
    int looks;                           // LOOKS_US still to come: the next one's place, N_LOOKS for none
    bool holiday;
    char shown_model[KB_MODEL_LEN], shown_fw[KB_FW_LEN];
    bool shown;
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

bool oc_session_possible(void)
{
    if (!s_ids_built_in && oc_ids_parse(ids_file, &s_ids)) {
        s_ids_built_in = s_ids.revision;
    }
    return APP.key[0] && s_ids_built_in;
}

void oc_session_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        oc_limits_init(&g.limits);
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

static void save_doc(const char *access, const char *refresh, int64_t renew_at)
{
    cJSON *t = cJSON_CreateObject();
    if (t && access) {
        cJSON_AddStringToObject(t, "access", access);
    }
    if (t && refresh) {
        cJSON_AddStringToObject(t, "refresh", refresh);
    }
    if (t && renew_at) {
        cJSON_AddNumberToObject(t, "renew_at", (double)renew_at);
    }
    if (t && s_ids.revision > s_ids_built_in) {
        cJSON_AddItemToObject(t, "app", oc_ids_doc(&s_ids));
    }
    if (!t || kb_core_account_tokens_save(OC_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, OC_BRAND ": could not store the session");
    }
    doc_wipe(t);
}

// Take new tokens: stored first, then used, because the old refresh token
// has stopped working. Without a new one the old one stays. `own`: a person
// is signing in. Tokens the cloud task obtained by itself are dropped
// when the account was signed out meanwhile; the lock is held while they
// are stored, so a sign-out erases them afterwards and never before.
static bool take_tokens(kb_wa_tokens_t *t, bool own)
{
    int64_t now = unix_now();
    int in = oc_renew_in(t->expires_in);
    lock();
    if (!own && g.stopped) {
        unlock();
        kb_wa_tokens_free(t);
        return false;
    }
    bool rotated = t->refresh && (!g.refresh || strcmp(t->refresh, g.refresh));
    if (!t->refresh && !own && g.refresh) {
        t->refresh = strdup(g.refresh);
    }
    int64_t renew_at = now ? now + in : 0;
    save_doc(t->access, t->refresh, renew_at);
    free_tokens();
    g.access = t->access;
    g.refresh = t->refresh;
    g.renew_at = renew_at;
    g.renew_after_us = now_us() + in * SEC_US;
    g.renew_fails = 0;
    g.renew_retry_us = 0;
    g.over = !g.refresh;
    g.loaded = true;
    if (own) {
        g.rejected = false;
        g.next_login_us = 0;
    }
    g.refused_until_us = 0;
    unlock();
    ESP_LOGI(TAG, OC_BRAND ": %s; access token of %u bytes for %d s, refresh token of %u bytes%s",
             own ? "signed in" : "session renewed", (unsigned)strlen(t->access), t->expires_in,
             t->refresh ? (unsigned)strlen(t->refresh) : 0, own ? "" : rotated ? ", a new one" : ", the same");
    memset(t, 0, sizeof(*t)); // the strings are the session's now
    return true;
}

// The stored tokens, once.
static void load_session(void)
{
    lock();
    bool loaded = g.loaded || g.stopped;
    unlock();
    if (loaded) {
        return;
    }
    cJSON *t = kb_core_account_tokens_load(OC_INTEGRATION_ID);
    const char *a = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "access"));
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh"));
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(t, "renew_at");
    oc_ids_t ids;
    oc_ids_get(cJSON_GetObjectItemCaseSensitive(t, "app"), &ids);
    lock();
    if (!g.loaded && !g.stopped) {
        if (ids.revision > s_ids.revision) {
            s_ids = ids;
        }
        free_tokens();
        g.access = a && a[0] ? strdup(a) : NULL;
        g.refresh = r && r[0] ? strdup(r) : NULL;
        g.renew_at = cJSON_IsNumber(at) ? (int64_t)at->valuedouble : 0;
        g.renew_after_us = 0;
        // Without a refresh token (the cloud refused the last one, or a
        // backup was restored, which has none) the password starts a session.
        g.over = !g.refresh;
        g.loaded = true;
    }
    unlock();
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
        kb_core_account_set_state(OC_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS ---------------------------------------------------------------------------

// One connection for the requests of one job. It holds a TLS slot until
// the job ends, and connects again when the host changes.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;
    bool open;                           // connected, and the last answer allows another request
    char host[96];
} conn_t;

typedef struct {
    esp_http_client_method_t method;
    const char *url;
    const char *what;                    // names it in the log: addresses carry tokens and ids
    const char *auth;                    // "Bearer …" or "Basic …", or NULL
    const char *body, *type;             // or NULL
    kb_wa_jar_t *jar;                    // cookies to send and keep: a request of the sign-in page
    bool page, script;                   // from the sign-in page; by its script: with its origin
    bool once;                           // must not go out twice
    bool plain;                          // to the project's site, which isn't told the version
    bool headers_only;                   // the body is of no use
    oc_list_t *list;                     // the body goes here as it arrives
    int timeout_ms;
} req_t;

typedef struct {
    int status;
    char *location, *body;               // malloc'd, or NULL
    // for on_event
    kb_wa_jar_t *jar;
    const char *host;
    oc_limits_t limits;
    bool sent;                           // the request may have reached the service
} ans_t;

static void ans_free(ans_t *a)
{
    wipe_free(a->location);
    wipe_free(a->body);
    a->location = a->body = NULL;
}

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
    k->host[0] = '\0';
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    ans_t *a = evt->user_data;
    if (!a || evt->event_id != HTTP_EVENT_ON_HEADER || !evt->header_key || !evt->header_value) {
        return ESP_OK;
    }
    if (!strcasecmp(evt->header_key, "Location")) {
        wipe_free(a->location);
        a->location = strdup(evt->header_value);
    } else if (!strcasecmp(evt->header_key, "Set-Cookie")) {
        if (a->jar && !kb_wa_jar_take(a->jar, a->host, evt->header_value)) {
            ESP_LOGW(TAG_HTTP, OC_BRAND ": a cookie of %u bytes was not kept (%d kept)",
                     (unsigned)strlen(evt->header_value), a->jar->n);
        }
    } else {
        oc_limits_header(&a->limits, evt->header_key, evt->header_value);
    }
    return ESP_OK;
}

// Read the body into a buffer that grows, up to ANSWER_CAP.
static esp_err_t read_body(esp_http_client_handle_t c, char **out)
{
    size_t cap = 2048, len = 0;
    char *buf = malloc(cap);
    while (buf) {
        if (len == cap - 1) {
            if (cap >= ANSWER_CAP) {
                wipe_free(buf);
                return ESP_ERR_INVALID_SIZE;
            }
            char *more = malloc(cap * 2); // not realloc: what it leaves behind isn't wiped
            if (more) {
                memcpy(more, buf, len);
            }
            memset(buf, 0, len);
            free(buf);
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

static esp_err_t read_list(esp_http_client_handle_t c, oc_list_t *l)
{
    char *piece = malloc(1460);
    if (!piece) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = ESP_OK;
    for (;;) {
        int n = esp_http_client_read(c, piece, 1460);
        if (n <= 0) {
            e = n < 0 && !esp_http_client_is_complete_data_received(c) ? ESP_FAIL : ESP_OK;
            break;
        }
        if (!oc_list_feed(l, piece, (size_t)n)) {
            e = ESP_ERR_INVALID_RESPONSE;
            break;
        }
    }
    free(piece);
    return e;
}

static const char *trouble(esp_err_t e)
{
    return e == ESP_ERR_INVALID_SIZE       ? "answer too long"
           : e == ESP_ERR_NO_MEM           ? "out of memory"
           : e == ESP_ERR_INVALID_RESPONSE ? "unreadable answer"
                                           : "cloud unreachable";
}

// One request on `k`. On ESP_OK `a` holds the answer; ans_free it.
static esp_err_t https(conn_t *k, const req_t *q, ans_t *a, char *err, size_t err_len)
{
    memset(a, 0, sizeof(*a));
    oc_limits_init(&a->limits);
    a->jar = q->jar;
    int64_t wait = g.last_us + GAP_US - now_us();
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    char host[sizeof(k->host)];
    char *cookies = NULL;
    size_t line = strlen(q->url) + 32, longest = q->auth ? strlen(q->auth) + 32 : 0;
    if (!kb_wa_url_host(q->url, host, sizeof(host))) {
        snprintf(err, err_len, "bad address");
        return ESP_ERR_INVALID_ARG;
    }
    if (q->jar) {
        cookies = kb_wa_jar_header(q->jar, host);
        size_t n = cookies ? strlen(cookies) + 32 : 0;
        longest = n > longest ? n : longest;
    }
    // esp_http_client leaves out a header that doesn't fit, without an error.
    if (line + longest > TX_CAP) {
        ESP_LOGW(TAG_HTTP, OC_BRAND " %s: request too long (address %u, longest header %u bytes)", q->what,
                 (unsigned)line, (unsigned)longest);
        wipe_free(cookies);
        snprintf(err, err_len, "request too long");
        return ESP_ERR_INVALID_SIZE;
    }
    if (!k->slot && !kb_core_tls_acquire(TLS_WAIT_MS)) {
        wipe_free(cookies);
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    k->slot = true;
    if (!k->c) {
        char agent[48];
        snprintf(agent, sizeof(agent), "KazeBridge32/%s", esp_app_get_description()->version);
        esp_http_client_config_t cfg = {
            .url = q->url,
            .method = q->method,
            .timeout_ms = q->timeout_ms,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = q->plain ? "KazeBridge32" : agent,
            .buffer_size = 1536,
            .buffer_size_tx = TX_CAP,
            .disable_auto_redirect = true,
            .event_handler = on_event,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else {
        // Another host, and a request that must not go out twice, get a
        // connection of their own: a kept one that turns out to be closed
        // means sending again.
        if (q->once || strcmp(k->host, host)) {
            esp_http_client_close(k->c);
            k->open = false;
        }
        esp_http_client_set_url(k->c, q->url);
        esp_http_client_set_method(k->c, q->method);
        esp_http_client_set_timeout_ms(k->c, q->timeout_ms);
    }
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
        wipe_free(cookies);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    strcpy(k->host, host);
    a->host = k->host;
    esp_http_client_set_user_data(c, a);
    const struct {
        const char *name, *value;
    } headers[] = {
        {"Accept", q->jar ? "*/*" : "application/json"},
        {"Authorization", q->auth},
        {"Content-Type", q->body ? q->type : NULL},
        {"Cookie", cookies},
        {"Origin", q->script ? "https://id.daikin.eu" : NULL},
        {"Referer", q->page ? "https://id.daikin.eu/" : NULL},
    };
    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); i++) {
        if (headers[i].value) {
            esp_http_client_set_header(c, headers[i].name, headers[i].value);
        } else {
            esp_http_client_delete_header(c, headers[i].name);
        }
    }
    int blen = q->body ? (int)strlen(q->body) : 0;
    bool reused = k->open;
    esp_err_t e;
    for (;;) {
        g.last_us = now_us();
        a->sent = false;
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK) {
            a->sent = true;
            if (blen && esp_http_client_write(c, q->body, blen) != blen) {
                e = ESP_FAIL;
            }
        }
        if (e == ESP_OK && esp_http_client_fetch_headers(c) < 0) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK || !reused) {
            break;
        }
        // The cloud closed the connection kept from the last answer.
        esp_http_client_close(c);
        reused = false;
    }
    if (e != ESP_OK && a->sent) {
        // Connected, and then silence: known from one filter in front of
        // these hosts, and worth telling apart from no connection.
        ESP_LOGW(TAG_HTTP, OC_BRAND " %s: %s took the request and did not answer", q->what, k->host);
    }
    if (e == ESP_OK) {
        a->status = esp_http_client_get_status_code(c);
        if (!q->headers_only) {
            e = q->list && a->status == 200 ? read_list(c, q->list) : read_body(c, &a->body);
        }
    }
    k->open = e == ESP_OK && !q->headers_only && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_set_user_data(c, NULL);
    esp_http_client_delete_header(c, "Authorization");
    esp_http_client_delete_header(c, "Cookie");
    g.last_us = now_us();
    wipe_free(cookies);
    if (e != ESP_OK) {
        ESP_LOGW(TAG_HTTP, OC_BRAND " %s: %s (%s)", q->what, trouble(e), k->host);
        snprintf(err, err_len, "%s", trouble(e));
        ans_free(a);
    }
    return e;
}

// Daikin has just refused the identifiers, or did a while ago. Look at the
// project's site for newer ones and take them; true when there are any.
// Never on a day when everything works, and not while another connection of
// this task is open. `person`: somebody is waiting for a sign-in.
static OWN_FRAME bool newer_ids(bool person)
{
    int64_t now = now_us();
    if (!OC_IDS_URL[0] || (g.ids_asked_us && now - g.ids_asked_us < (person ? IDS_GAP_US : IDS_EVERY_US))) {
        return false;
    }
    g.ids_asked_us = now;
    const req_t q = {.method = HTTP_METHOD_GET, .url = OC_IDS_URL, .what = "identifiers", .plain = true,
                     .timeout_ms = IDS_TIMEOUT_MS};
    conn_t k = {0};
    ans_t a;
    char err[48];
    esp_err_t e = https(&k, &q, &a, err, sizeof(err));
    conn_close(&k);
    oc_ids_t ids = {0};
    if (e == ESP_OK) {
        if (a.status == 200 && !oc_ids_parse(a.body, &ids)) {
            ESP_LOGW(TAG, OC_BRAND ": the file with the app's identifiers can't be read");
        }
        ESP_LOGI(TAG, OC_BRAND ": identifiers of revision %d on the project's site (HTTP %d), %d in use", ids.revision,
                 a.status, s_ids.revision);
        ans_free(&a);
    }
    if (ids.revision <= s_ids.revision) {
        return false;
    }
    lock();
    s_ids = ids;
    unlock();
    return true;
}

// ---- Sign-in ------------------------------------------------------------------------

// What the sign-in's steps share, off the stack that TLS needs.
typedef struct {
    conn_t k;
    kb_wa_jar_t jar;
    char verifier[KB_WA_PKCE_LEN], challenge[KB_WA_PKCE_LEN], state[33];
    char url[OC_URL_CAP];
    char form[OC_URL_CAP];
    char context[2048];                  // 866 characters seen
    char token[2048];
    char code[OC_CODE_LEN];
    char auth[400];
    char cookie[2200];
    char why[OC_WHY_LEN];
    int64_t until_us;
    const char *user, *password;
    bool own;                            // a person is signing in
    bool posted;                         // the password went out
    bool refused;                        // the service doesn't know the app
} walk_t;

// One request of the sign-in, within its time. `ok`: the address or the
// form fitted.
static OWN_FRAME esp_err_t step(walk_t *w, bool ok, req_t q, ans_t *a, char *err, size_t err_len)
{
    memset(a, 0, sizeof(*a));
    int64_t left = (w->until_us - now_us()) / 1000;
    if (!ok || left < 2000) {
        snprintf(err, err_len, ok ? "no time left" : "request too long");
        return ok ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_SIZE;
    }
    q.timeout_ms = left < SIGN_IN_TIMEOUT_MS ? (int)left : SIGN_IN_TIMEOUT_MS;
    return https(&w->k, &q, a, err, err_len);
}

// The service's answer to the email address and password, as kb_core knows
// it.
static esp_err_t login_result(oc_login_t v, long code, char *err, size_t err_len)
{
    static const struct {
        esp_err_t e;
        const char *text;
    } R[] = {
        [OC_LOGIN_OK] = {ESP_OK, ""},
        [OC_LOGIN_WRONG] = {ESP_ERR_INVALID_ARG, "email or password rejected"},
        [OC_LOGIN_UNFINISHED] = {KB_ACCOUNT_TERMS, "something is left to confirm in the Onecta app"},
        [OC_LOGIN_LOCKED] = {KB_ACCOUNT_LOCKED, "sign-ins are blocked for now"},
        [OC_LOGIN_TWO_STEP] = {ESP_FAIL, "two-step verification, which the bridge can't do"},
        [OC_LOGIN_REFUSED] = {ESP_FAIL, "sign-in refused"},
        [OC_LOGIN_LATER] = {ESP_FAIL, "the service has a problem"},
        [OC_LOGIN_UNREADABLE] = {ESP_FAIL, "unexpected answer"},
    };
    snprintf(err, err_len, "%s (%ld)", R[v].text, code);
    return R[v].e;
}

static esp_err_t login_walk(walk_t *w, char *err, size_t err_len, const char **at)
{
    ans_t a;
    esp_err_t e;
    // 1. The authorization request.
    *at = "start";
    e = step(w, oc_url_authorize(w->url, sizeof(w->url), OC_SIGN_IN_BASE, &APP, w->challenge, w->state),
             (req_t){.method = HTTP_METHOD_GET, .url = w->url, .what = "authorize", .jar = &w->jar, .headers_only = true}, &a,
             err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    bool got = oc_context(a.location, w->context, sizeof(w->context), w->why);
    w->refused = !got && oc_unknown_app(a.location);
    ans_free(&a);
    if (!got) {
        snprintf(err, err_len, "HTTP %d %s", a.status, w->why);
        return ESP_FAIL;
    }
    // 2. The cookies a sign-in page gets.
    *at = "page";
    e = step(w, oc_url_bootstrap(w->url, sizeof(w->url), OC_SIGN_IN_BASE, &APP, w->context),
             (req_t){.method = HTTP_METHOD_GET, .url = w->url, .what = "page", .jar = &w->jar, .page = true,
                     .script = true, .headers_only = true}, &a, err, err_len);
    ans_free(&a);
    if (e != ESP_OK) {
        return e;
    }
    snprintf(w->cookie, sizeof(w->cookie), "gig_bootstrap_%s=cdc_ver4", APP.key);
    kb_wa_jar_take(&w->jar, w->k.host, w->cookie);
    // 3. The email address and the password, once.
    *at = "password";
    e = step(w, oc_login_form(w->form, sizeof(w->form), &APP, w->user, w->password),
             (req_t){.method = HTTP_METHOD_POST, .url = OC_SIGN_IN_BASE "/accounts.login", .what = "password",
                     .body = w->form, .type = "application/x-www-form-urlencoded", .jar = &w->jar, .page = true,
                     .script = true, .once = true},
             &a, err, err_len);
    memset(w->form, 0, sizeof(w->form));
    w->posted |= e == ESP_OK || a.sent;
    if (e != ESP_OK) {
        return e;
    }
    long code;
    oc_login_t v = oc_login_read(a.body, &code, w->token, sizeof(w->token));
    ans_free(&a);
    if (v != OC_LOGIN_OK) {
        return login_result(v, v == OC_LOGIN_UNREADABLE && code < 0 ? a.status : code, err, err_len);
    }
    // 4. The code for the tokens.
    *at = "code";
    snprintf(w->cookie, sizeof(w->cookie), "glt_%s=%s", APP.key, w->token);
    kb_wa_jar_take(&w->jar, w->k.host, w->cookie);
    e = step(w, oc_url_continue(w->url, sizeof(w->url), OC_SIGN_IN_BASE, &APP, w->context, w->token),
             (req_t){.method = HTTP_METHOD_GET, .url = w->url, .what = "code", .jar = &w->jar, .page = true,
                     .headers_only = true}, &a, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    got = oc_code(a.location, w->state, w->code, sizeof(w->code), w->why);
    ans_free(&a);
    if (!got) {
        snprintf(err, err_len, "HTTP %d %s", a.status, w->why);
        return ESP_FAIL;
    }
    // 5. The tokens.
    *at = "tokens";
    e = step(w, oc_code_form(w->form, sizeof(w->form), w->code, w->verifier) && oc_basic(w->auth, sizeof(w->auth), &APP),
             (req_t){.method = HTTP_METHOD_POST, .url = OC_TOKEN_BASE "/oidc/token", .what = "tokens", .auth = w->auth,
                     .body = w->form, .type = "application/x-www-form-urlencoded", .once = true}, &a, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    kb_wa_tokens_t t;
    kb_wa_tokens_parse(a.body, &t);
    oc_tokens_t r = oc_tokens_class(a.status, a.body, t.access != NULL, w->why);
    ans_free(&a);
    if (r != OC_TOKENS_OK || !t.refresh || strlen(t.access) > OC_TOKEN_MAX || strlen(t.refresh) > OC_TOKEN_MAX) {
        kb_wa_tokens_free(&t);
        w->refused = r == OC_TOKENS_WITHDRAWN;
        snprintf(err, err_len, "no tokens (HTTP %d %s)", a.status, w->why);
        return ESP_FAIL;
    }
    if (!take_tokens(&t, w->own)) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

// The whole sign-in. ESP_ERR_NOT_SUPPORTED: the identifiers are refused,
// and there are no newer ones.
static OWN_FRAME esp_err_t login(const char *user, const char *password, bool own, bool *posted, char *err, size_t err_len)
{
    *posted = false;
    walk_t *w = calloc(1, sizeof(*w));
    if (!w) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    w->user = user;
    w->password = password;
    w->own = own;
    w->until_us = now_us() + SIGN_IN_US;
    esp_err_t e;
    for (bool again = false;; again = true) {
        uint8_t r[32];
        esp_fill_random(r, sizeof(r));
        kb_wa_pkce(r, w->verifier, w->challenge);
        esp_fill_random(r, sizeof(r));
        for (int i = 0; i < 16; i++) {
            snprintf(w->state + 2 * i, 3, "%02x", r[i]);
        }
        w->refused = false;
        const char *at = "";
        e = login_walk(w, err, err_len, &at);
        conn_close(&w->k);
        kb_wa_jar_clear(&w->jar);
        if (e == ESP_OK) {
            break;
        }
        ESP_LOGW(TAG, OC_BRAND ": sign-in stopped at \"%s\": %s", at, err);
        if (!w->refused) {
            break;
        }
        if (again || w->until_us - now_us() < IDS_ROOM_US || !newer_ids(own)) {
            snprintf(err, err_len, WITHDRAWN);
            e = ESP_ERR_NOT_SUPPORTED;
            break;
        }
    }
    *posted = w->posted;
    memset(w, 0, sizeof(*w));
    free(w);
    return e;
}

// Sign in again with the stored password, because the refresh token isn't
// taken any more.
static OWN_FRAME esp_err_t login_stored(char *err, size_t err_len)
{
    int64_t now = now_us();
    lock();
    bool rejected = g.rejected, soon = now < g.next_login_us;
    if (rejected || soon) {
        snprintf(err, err_len, "%s", rejected ? REJECTED : g.login_err);
    } else {
        g.next_login_us = now + LOGIN_EVERY_US;
        snprintf(g.login_err, sizeof(g.login_err), "no session, signing in again later");
    }
    unlock();
    if (rejected || soon) {
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_core_account_doc(OC_INTEGRATION_ID);
    char *user = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    char *pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    if (!user || !user[0] || !pass || !pass[0]) {
        doc_wipe(doc);
        snprintf(err, err_len, ENDED);
        report(KB_ACCOUNT_ERROR, ENDED);
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, OC_BRAND ": signing in again with the stored account");
    bool posted;
    esp_err_t e = login(user, pass, false, &posted, err, err_len);
    doc_wipe(doc);
    if (e == ESP_OK) {
        report(KB_ACCOUNT_CONNECTED, NULL);
        return e;
    }
    lock();
    bool stopped = g.stopped;
    if (e == ESP_ERR_INVALID_ARG) {
        g.rejected = true;
        snprintf(err, err_len, REJECTED);
    } else if (e == ESP_ERR_NOT_SUPPORTED) {
        g.refused_until_us = now_us() + WITHDRAWN_US;
        g.next_login_us = 0; // at once with newer identifiers, not before
    } else {
        g.next_login_us = now_us() + (!posted                                                  ? LOGIN_SOON_US
                                      : e == KB_ACCOUNT_LOCKED || e == KB_ACCOUNT_TERMS ? LOGIN_LONG_US
                                                                                        : LOGIN_EVERY_US);
    }
    snprintf(g.login_err, sizeof(g.login_err), "%s", err);
    unlock();
    if (!stopped) {
        ESP_LOGW(TAG, OC_BRAND ": no new session (%s)%s", err, e == ESP_ERR_INVALID_ARG ? "" : "; trying again later");
        report(KB_ACCOUNT_ERROR, err);
    }
    return ESP_ERR_INVALID_STATE;
}

// ---- Tokens -------------------------------------------------------------------------

// Renew the tokens, on a connection of its own. ESP_ERR_INVALID_ARG: the
// refresh token isn't taken any more, so only the password starts a new
// session. ESP_ERR_NOT_SUPPORTED: the identifiers aren't; the tokens stay.
static OWN_FRAME esp_err_t renew(char *err, size_t err_len)
{
    lock();
    char *rt = g.refresh ? strdup(g.refresh) : NULL;
    unlock();
    size_t cap = rt ? strlen(rt) * 3 + 64 : 0;
    char *form = rt ? malloc(cap) : NULL;
    char *auth = malloc(400);
    bool ok = form && auth && oc_renew_form(form, cap, rt) && oc_basic(auth, 400, &APP);
    wipe_free(rt);
    if (!ok) {
        wipe_free(form);
        free(auth);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    req_t q = {.method = HTTP_METHOD_POST, .url = OC_TOKEN_BASE "/oidc/token", .what = "renewal", .auth = auth,
                     .body = form, .type = "application/x-www-form-urlencoded", .once = true,
                     .timeout_ms = RENEW_TIMEOUT_MS};
    conn_t k = {0};
    ans_t a;
    esp_err_t e = https(&k, &q, &a, err, err_len);
    if (e != ESP_OK && a.sent) {
        // The service may have renewed, and its answer is lost. Asked again
        // at once it may still take the old token; later it won't.
        ESP_LOGW(TAG, OC_BRAND ": the answer to the renewal is lost; asking once more");
        conn_close(&k);
        q.timeout_ms = RENEW_AGAIN_MS;
        e = https(&k, &q, &a, err, err_len);
    }
    conn_close(&k);
    wipe_free(form);
    wipe_free(auth);
    oc_tokens_t v = OC_TOKENS_LATER;
    if (e == ESP_OK) {
        kb_wa_tokens_t t;
        char why[OC_WHY_LEN];
        kb_wa_tokens_parse(a.body, &t);
        bool fits = t.access && strlen(t.access) <= OC_TOKEN_MAX && (!t.refresh || strlen(t.refresh) <= OC_TOKEN_MAX);
        v = oc_tokens_class(a.status, a.body, fits, why);
        ans_free(&a);
        if (v == OC_TOKENS_OK) {
            if (take_tokens(&t, false)) {
                return ESP_OK;
            }
            snprintf(err, err_len, "not signed in");
            return ESP_ERR_INVALID_STATE;
        }
        kb_wa_tokens_free(&t);
        snprintf(err, err_len, "session not renewed (HTTP %d %.24s)", a.status, why);
    }
    lock();
    if (g.stopped) {
        unlock();
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (v == OC_TOKENS_WITHDRAWN) {
        unlock();
        ESP_LOGW(TAG, OC_BRAND ": %s; the tokens stay", err);
        return ESP_ERR_NOT_SUPPORTED;
    }
    int wait = 0;
    if (v == OC_TOKENS_ENDED) {
        g.over = true;
        free_tokens();
        save_doc(NULL, NULL, 0);
    } else {
        wait = oc_renew_wait(++g.renew_fails);
        g.renew_retry_us = now_us() + wait * SEC_US;
    }
    unlock();
    if (v == OC_TOKENS_ENDED) {
        ESP_LOGI(TAG, OC_BRAND ": the cloud no longer takes the refresh token (%s)", err);
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGW(TAG, OC_BRAND ": %s; the tokens stay, next try in %d s", err, wait);
    return ESP_FAIL;
}

// A usable access token. `force`: the cloud just refused the one there is.
static esp_err_t ensure_session(conn_t *k, bool force, char *err, size_t err_len)
{
    load_session();
    int64_t now = now_us(), clock = unix_now();
    lock();
    bool stopped = g.stopped, over = g.over || !g.refresh, later = now < g.renew_retry_us;
    // Right after a restart the bridge may not know the time yet: the
    // stored token is used then, and renewed when it is refused.
    bool due = (g.renew_after_us && now >= g.renew_after_us) || (g.renew_at && clock && clock >= g.renew_at);
    bool have = g.access && !force;
    int fails = g.renew_fails;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (have && (!due || over || later)) {
        return ESP_OK; // the token serves until it is refused
    }
    if (now < g.refused_until_us) {
        conn_close(k);
        if (!newer_ids(false)) {
            snprintf(err, err_len, WITHDRAWN);
            return ESP_FAIL;
        }
        g.refused_until_us = 0;
        later = false;
    }
    if (over) {
        conn_close(k);
        return login_stored(err, err_len);
    }
    if (later) {
        snprintf(err, err_len, "session not renewed yet");
        return ESP_FAIL;
    }
    conn_close(k); // one TLS slot at a time
    esp_err_t e = renew(err, err_len);
    if (e == ESP_ERR_NOT_SUPPORTED && newer_ids(false)) {
        e = renew(err, err_len);
    }
    if (e == ESP_ERR_NOT_SUPPORTED) {
        g.refused_until_us = now_us() + WITHDRAWN_US;
        snprintf(err, err_len, WITHDRAWN);
        report(KB_ACCOUNT_ERROR, WITHDRAWN);
        return have ? ESP_OK : ESP_FAIL;
    }
    if (e == ESP_ERR_INVALID_ARG) {
        return login_stored(err, err_len);
    }
    if (e == ESP_FAIL && fails + 1 >= SHOW_FAILS) {
        report(KB_ACCOUNT_ERROR, err); // the tokens stay and the tries go on
    }
    return e == ESP_FAIL && have ? ESP_OK : e;
}

// A request to the API. When the access token is refused it is renewed and
// the request repeated, once, and at most once an hour.
static esp_err_t call(conn_t *k, req_t *q, ans_t *a, char *err, size_t err_len)
{
    memset(a, 0, sizeof(*a));
    q->timeout_ms = HTTP_TIMEOUT_MS;
    for (bool force = false;;) {
        esp_err_t e = ensure_session(k, force, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        lock();
        size_t cap = g.access ? strlen(g.access) + 8 : 0;
        char *auth = cap ? malloc(cap) : NULL;
        if (auth) {
            snprintf(auth, cap, "Bearer %s", g.access);
        }
        unlock();
        if (!auth) {
            snprintf(err, err_len, "no session");
            return ESP_ERR_INVALID_STATE;
        }
        q->auth = auth;
        e = https(k, q, a, err, err_len);
        q->auth = NULL;
        wipe_free(auth);
        if (e != ESP_OK) {
            return e;
        }
        lock();
        g.limits = a->limits;
        if (a->status == 429) {
            g.paused_until_us = now_us() + oc_pause(&a->limits) * SEC_US;
        }
        unlock();
        if (a->status != 401 || force || now_us() < g.next_forced_us) {
            if (a->status >= 200 && a->status < 300) {
                report(KB_ACCOUNT_CONNECTED, NULL);
            }
            return ESP_OK;
        }
        g.next_forced_us = now_us() + FORCED_EVERY_US;
        ESP_LOGI(TAG, OC_BRAND ": the cloud refused the access token; renewing it");
        ans_free(a);
        lock();
        wipe_free(g.access);
        g.access = NULL;
        unlock();
        force = true;
    }
}

// ---- The list ------------------------------------------------------------------------

typedef struct {
    oc_unit_t *u;
    int n, total;
} reading_t;

static void on_object(const char *object, size_t len, void *ctx)
{
    reading_t *r = ctx;
    cJSON *o = cJSON_ParseWithLength(object, len);
    if (!o) {
        ESP_LOGW(TAG, OC_BRAND ": a unit of %u bytes can't be read", (unsigned)len);
        return;
    }
    r->total++;
    if (r->n < MAX_DEVICES && oc_unit_read(o, &r->u[r->n])) {
        // One gateway twice would be two units with one id.
        for (int i = 0; i < r->n; i++) {
            if (!strcmp(r->u[i].local, r->u[r->n].local)) {
                r->n--;
                break;
            }
        }
        r->n++;
    }
    cJSON_Delete(o);
}

static OWN_FRAME void list_log(const reading_t *r, const oc_list_t *l, const oc_limits_t *lim)
{
    if (oc_list_left_out(l)) {
        ESP_LOGW(TAG, OC_BRAND ": %d units left out, the longest has %u bytes", oc_list_left_out(l),
                 (unsigned)oc_list_longest(l));
    }
    if (r->total > MAX_DEVICES && !g.full_logged) {
        g.full_logged = true;
        ESP_LOGW(TAG, OC_BRAND ": %d units on the account, only %d are read", r->total, MAX_DEVICES);
    }
    if (!g.list_logged) {
        // Nobody has written down the limits of these tokens, or the size.
        g.list_logged = true;
        ESP_LOGI(TAG, OC_BRAND ": %d units in %u bytes, the longest %u; requests left: %d of %d today, %d of %d this minute",
                 r->total, (unsigned)oc_list_bytes(l), (unsigned)oc_list_longest(l), lim->day_left, lim->day,
                 lim->minute_left, lim->minute);
    }
}

static esp_err_t read_units(conn_t *k, char *err, size_t err_len)
{
    reading_t r = {.u = calloc(MAX_DEVICES, sizeof(oc_unit_t))};
    oc_list_t *l = r.u ? oc_list_new(OBJECT_MAX, on_object, &r) : NULL;
    if (!l) {
        free(r.u);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    req_t q = {.method = HTTP_METHOD_GET, .url = OC_API_BASE "/gateway-devices", .what = "list", .list = l};
    ans_t a;
    int64_t asked = now_us();
    esp_err_t e = call(k, &q, &a, err, err_len);
    if (e == ESP_OK && a.status != 200) {
        char why[OC_WHY_LEN];
        oc_answer(a.status, a.body, why);
        ESP_LOGW(TAG, OC_BRAND ": list: HTTP %d %s", a.status, why);
        snprintf(err, err_len, a.status == 429 ? "HTTP %d, paused for %d s" : "HTTP %d", a.status, oc_pause(&a.limits));
        e = a.status == 429 ? ESP_ERR_NOT_FINISHED : a.status == 403 ? ESP_ERR_NOT_ALLOWED : ESP_ERR_INVALID_RESPONSE;
    } else if (e == ESP_OK && !oc_list_whole(l)) {
        snprintf(err, err_len, "the list was cut off");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK) {
        list_log(&r, l, &a.limits);
        lock();
        if (g.stopped) {
            e = ESP_ERR_INVALID_STATE;
            snprintf(err, err_len, "not signed in");
        } else {
            free(g.units);
            g.units = r.u;
            g.n_units = r.n;
            g.read_us = asked;
            r.u = NULL;
        }
        unlock();
    }
    ans_free(&a);
    oc_list_free(l);
    free(r.u);
    return e;
}

static esp_err_t list_job(conn_t *k, job_t *job)
{
    int64_t now = now_us();
    lock();
    bool stopped = g.stopped;
    // Another unit may have read it while this one waited its turn.
    bool want = !g.read_us || now - g.read_us > job->max_age_us;
    int64_t paused = g.paused_until_us - now;
    unlock();
    if (stopped) {
        snprintf(job->err, sizeof(job->err), "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!want) {
        return ESP_OK;
    }
    if (paused > 0) {
        snprintf(job->err, sizeof(job->err), "request limit, paused for %d s", (int)(paused / SEC_US) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    esp_err_t e = read_units(k, job->err, sizeof(job->err));
    lock();
    g.hold_until_us = e == ESP_OK || e == ESP_ERR_NOT_FINISHED ? 0
                      : now_us() + (e == ESP_ERR_NOT_ALLOWED ? HOLD_403_US : HOLD_US);
    snprintf(g.hold_err, sizeof(g.hold_err), "%s", job->err);
    unlock();
    return e;
}

// ---- A unit's view of the list -------------------------------------------------------

typedef struct {
    bool found;
    int64_t read_us;                     // when the list was asked for, 0 before the first
    int64_t hold_us, paused_us;          // still to wait, 0 or less for none
    int64_t every_us;                    // how old a list may get
} view_t;

// Bring a unit up to date from the shared list, with recent commands laid
// over it. Called in the unit's task, or in the cloud task while the
// unit's waits.
static view_t view(oc_handle_t *u)
{
    view_t v = {0};
    int64_t now = now_us();
    lock();
    v.hold_us = g.hold_until_us - now;
    v.paused_us = g.paused_until_us - now;
    v.every_us = oc_list_every(&g.limits) * SEC_US;
    v.read_us = g.read_us;
    for (int i = 0; i < g.n_units; i++) {
        if (!strcmp(g.units[i].local, u->local)) {
            u->raw = g.units[i];
            v.found = true;
            break;
        }
    }
    unlock();
    if (v.found) {
        oc_overlay_lay(&u->overlay, &u->raw, v.read_us / 1000, now / 1000);
        if (!u->overlay.n) {
            u->looks = N_LOOKS;
        }
        u->have = true;
    }
    return v;
}

// ---- Commands (in the cloud task) ----------------------------------------------------

// Send one step. ESP_FAIL and the like leave the rest unsent.
static OWN_FRAME esp_err_t send_step(conn_t *k, const oc_unit_t *u, const oc_step_t *s, char *err, size_t err_len)
{
    char url[256], body[160], why[OC_WHY_LEN];
    if (!oc_step_url(url, sizeof(url), OC_API_BASE, u, s) || !oc_step_body(body, sizeof(body), s)) {
        snprintf(err, err_len, "request too long");
        return ESP_ERR_INVALID_SIZE;
    }
    for (int attempt = 0;; attempt++) {
        lock();
        int64_t paused = g.paused_until_us - now_us();
        oc_limits_t lim = g.limits;
        unlock();
        if (paused > PAUSE_WAIT_US) {
            snprintf(err, err_len, "request limit, paused for %d s", (int)(paused / SEC_US) + 1);
            return ESP_ERR_TIMEOUT;
        }
        if (paused > 0) {
            vTaskDelay(pdMS_TO_TICKS(paused / 1000) + 1);
        }
        for (int wait; (wait = oc_burst_wait(&g.burst, &lim, now_us() / 1000)) > 0;) {
            ESP_LOGI(TAG, OC_BRAND ": near the limit of a minute, waiting %d s", wait / 1000 + 1);
            vTaskDelay(pdMS_TO_TICKS(wait) + 1);
        }
        req_t q = {.method = HTTP_METHOD_PATCH, .url = url, .what = "command", .body = body, .type = "application/json"};
        ans_t a;
        esp_err_t e = call(k, &q, &a, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        oc_answer_t r = oc_answer(a.status, a.body, why);
        ans_free(&a);
        if (r == OC_ANSWER_DONE) {
            return ESP_OK;
        }
        snprintf(err, err_len, "HTTP %d%s%s", a.status, why[0] ? ", " : "", why);
        ESP_LOGW(TAG, OC_BRAND ": %s %s: %s", strrchr(url, '/') + 1, body, err);
        if (attempt || (r != OC_ANSWER_AGAIN && r != OC_ANSWER_LIMITED)) {
            return ESP_FAIL;
        }
        if (r == OC_ANSWER_AGAIN) {
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
}

static esp_err_t command_job(conn_t *k, job_t *job)
{
    oc_handle_t *u = job->unit;
    view_t v = view(u);
    if (!v.found) {
        snprintf(job->err, sizeof(job->err), "no longer on this account");
        return ESP_ERR_NOT_FOUND;
    }
    oc_step_t *steps = calloc(OC_STEPS_MAX, sizeof(*steps));
    if (!steps) {
        snprintf(job->err, sizeof(job->err), "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int n = 0, sent = 0;
    job->planned = oc_plan(&u->raw, job->chg, now_us() - v.read_us < FRESH_US, steps, &n);
    esp_err_t e = ESP_OK;
    while (job->planned == OC_PLAN_OK && sent < n && e == ESP_OK) {
        e = send_step(k, &u->raw, &steps[sent], job->err, sizeof(job->err));
        sent += e == ESP_OK;
    }
    if (sent) {
        oc_overlay_add(&u->overlay, steps, sent, now_us() / 1000);
        for (int i = 0; i < sent; i++) {
            oc_step_apply(&u->raw, &steps[i]);
        }
        u->looks = 0;
    }
    if (e != ESP_OK) {
        // What the unit does now is worth asking for.
        lock();
        g.read_us = g.read_us ? 1 : 0;
        unlock();
    }
    free(steps);
    return e;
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
            bool posted;
            job->result = job->type == JOB_LOGIN     ? login(job->user, job->password, true, &posted, job->err, sizeof(job->err))
                          : job->type == JOB_COMMAND ? command_job(&k, job)
                                                     : list_job(&k, job);
            conn_close(&k);
            unsigned left = (unsigned)uxTaskGetStackHighWaterMark(NULL);
            if (!g.stack_left || left + 100 < g.stack_left) {
                g.stack_left = left;
                ESP_LOGI(TAG, OC_BRAND ": cloud task has %u bytes of stack left", left);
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
    if (!g.worker && xTaskCreate(worker, "oc_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        xSemaphoreGive(g.gate);
        ESP_LOGE(TAG, OC_BRAND ": no memory for the cloud task");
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
        cJSON *doc = kb_core_account_doc(OC_INTEGRATION_ID);
        has = doc != NULL;
        cJSON_Delete(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

esp_err_t oc_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    if (!user || !strchr(user, '@') || !password || !password[0]) {
        snprintf(err, err_len, "an email address and a password needed");
        return ESP_ERR_INVALID_ARG;
    }
    oc_session_init();
    job_t job = {.type = JOB_LOGIN, .user = user, .password = password};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e == ESP_ERR_NOT_FINISHED ? ESP_FAIL : e;
}

esp_err_t oc_session_start(void)
{
    oc_session_init();
    lock();
    g.stopped = false;
    g.started = g.has_doc = g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    g.paused_until_us = g.hold_until_us = 0;
    unlock();
    load_session();
    // The tokens are checked, and renewed or replaced when it is time, with
    // the first request. An account without units makes none.
    report(KB_ACCOUNT_CONNECTED, NULL);
    return ESP_OK;
}

void oc_session_stop(void)
{
    if (!g.lock) {
        return;
    }
    lock();
    g.stopped = true;
    g.started = g.has_doc = false;
    g.doc_checked = true;
    free_tokens();
    g.renew_at = g.renew_after_us = g.renew_retry_us = 0;
    g.renew_fails = 0;
    g.loaded = g.over = g.rejected = false;
    g.next_login_us = 0;
    g.reported = KB_ACCOUNT_NONE;
    // The cloud task uses the list under the lock only.
    free(g.units);
    g.units = NULL;
    g.n_units = 0;
    g.read_us = 0;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

esp_err_t oc_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    (void)timeout_ms;
    if (!signed_in()) {
        return ESP_OK;
    }
    job_t job = {.type = JOB_LIST, .max_age_us = LOOK_AGE_US};
    esp_err_t e = submit(&job, LIST_GATE_MS);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, OC_BRAND ": units not read: %s", job.err);
    }
    lock();
    int n = g.n_units;
    // Held back by the request limit: what the polls know will do.
    bool use = e == ESP_OK || (e == ESP_ERR_NOT_FINISHED && n);
    oc_unit_t *units = use && n ? malloc((size_t)n * sizeof(*units)) : NULL;
    if (units) {
        memcpy(units, g.units, (size_t)n * sizeof(*units));
    }
    unlock();
    if (!use || (n && !units)) {
        return use ? ESP_ERR_NO_MEM : ESP_FAIL;
    }
    int usable = 0, listed = 0;
    for (int i = 0; i < n; i++) {
        const oc_unit_t *u = &units[i];
        if (u->hub) {
            continue; // no device of its own
        }
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.id, sizeof(c.id), OC_INTEGRATION_ID ":%s", u->local);
        snprintf(c.name, sizeof(c.name), "%s", u->name[0] ? u->name : u->local);
        snprintf(c.protocol, sizeof(c.protocol), OC_PROTOCOL_NAME);
        // By it kb_core sees that an adapter on the home network is the
        // same device. Its address there isn't given: it may be another
        // device's by now.
        snprintf(c.mac, sizeof(c.mac), "%s", u->mac);
        snprintf(c.model, sizeof(c.model), "%s", u->model);
        snprintf(c.firmware, sizeof(c.firmware), "%s", u->firmware);
        c.kind = u->kind;
        c.cloud = true;
        c.status = u->kind ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
        if (!u->kind) {
            snprintf(c.reason, sizeof(c.reason), "unsupported_type");
        }
        usable += u->kind != KB_KIND_UNKNOWN;
        listed++;
        found(&c, ctx);
    }
    free(units);
    ESP_LOGI(TAG, OC_BRAND ": %d units, %d others on the account", usable, listed - usable);
    return ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t oc_unit_open(kb_unit_t *unit, oc_handle_t **out)
{
    oc_session_init();
    oc_handle_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    // The hardware's id. The cloud's own may change, so it is looked up in
    // the list each time.
    snprintf(u->local, sizeof(u->local), "%s", kb_unit_local_id(unit));
    u->looks = N_LOOKS;
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, OC_PROTOCOL_NAME, NULL, NULL);
    *out = u;
    return ESP_OK;
}

void oc_unit_close(oc_handle_t *u)
{
    free(u);
}

// When the list has to be read again to see whether it shows the last
// command, 0 when it needn't be.
static int64_t next_look(oc_handle_t *u, int64_t read_us)
{
    int64_t sent = u->overlay.sent_ms * 1000;
    while (u->looks < N_LOOKS && read_us >= sent + LOOKS_US[u->looks]) {
        u->looks++;
    }
    return u->looks < N_LOOKS ? sent + LOOKS_US[u->looks] : 0;
}

// What the page shows beside the status, when it changed.
static void show_info(oc_handle_t *u)
{
    if (!u->shown || strcmp(u->shown_model, u->raw.model) || strcmp(u->shown_fw, u->raw.firmware)) {
        u->shown = true;
        strcpy(u->shown_model, u->raw.model);
        strcpy(u->shown_fw, u->raw.firmware);
        kb_unit_set_info(u->unit, NULL, u->raw.mac[0] ? u->raw.mac : NULL, NULL, u->raw.firmware[0] ? u->raw.firmware : NULL,
                         u->raw.model[0] ? u->raw.model : NULL);
    }
    if (u->holiday != u->raw.holiday) {
        u->holiday = u->raw.holiday;
        ESP_LOGI(TAG_POLL, "%s: holiday mode %s", kb_unit_id(u->unit),
                 u->holiday ? "is on, and takes no commands until it ends" : "has ended");
    }
}

esp_err_t oc_unit_poll(oc_handle_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "Daikin Onecta account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    view_t v = view(u);
    int64_t now = now_us();
    // The list shows a command after a while: look for it then.
    int64_t look = next_look(u, v.read_us);
    bool looking = look && now >= look;
    int64_t age = v.read_us ? now - v.read_us : INT64_MAX, usual = v.every_us - 5 * SEC_US;
    bool usable = v.found && age <= usual;
    if (!usable || looking) {
        if (v.paused_us > 0 && !usable) {
            return KB_POLL_SKIPPED; // the request limit says nothing about the unit
        }
        if (v.hold_us > 0 && !usable) {
            lock();
            char why[sizeof(g.hold_err)];
            memcpy(why, g.hold_err, sizeof(why));
            unlock();
            kb_unit_set_error(u->unit, "No status from Onecta: %.40s", why);
            return ESP_FAIL;
        }
        if (v.paused_us <= 0 && v.hold_us <= 0) {
            job_t job = {.type = JOB_LIST, .max_age_us = usable ? LOOK_AGE_US : usual};
            esp_err_t e = submit(&job, u->have ? POLL_GATE_MS : FIRST_GATE_MS);
            if (e != ESP_OK && !usable) {
                if (e == ESP_ERR_NOT_FINISHED) {
                    return KB_POLL_SKIPPED; // busy with another unit, or paused
                }
                kb_unit_set_error(u->unit, "No status from Onecta: %.40s", job.err);
                return e == ESP_ERR_INVALID_STATE ? e : ESP_FAIL;
            }
            v = view(u);
        }
    }
    kb_unit_set_poll_interval(u->unit, next_look(u, v.read_us) ? LOOK_POLL_MS : POLL_MS);
    if (!v.found) {
        kb_unit_set_error(u->unit, "No longer on this Onecta account");
        return ESP_ERR_NOT_FOUND;
    }
    kb_unit_set_via_cloud(u->unit, true);
    show_info(u);
    if (!u->raw.online) {
        kb_unit_set_error(u->unit, "The unit is offline in the Onecta app");
        return ESP_FAIL;
    }
    oc_unit_to_kb(&u->raw, state, caps);
    return ESP_OK;
}

esp_err_t oc_unit_apply(oc_handle_t *u, const kb_change_t *chg)
{
    if (!signed_in()) {
        kb_unit_set_error(u->unit, "Daikin Onecta account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!u->have) {
        // The list says what the unit has, and where.
        kb_unit_request_poll(u->unit);
        kb_unit_set_error(u->unit, "No status from Onecta yet");
        return ESP_ERR_INVALID_STATE;
    }
    job_t job = {.type = JOB_COMMAND, .unit = u, .chg = chg};
    esp_err_t e = submit(&job, CMD_GATE_MS);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "Command not taken: %.44s", job.err);
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
    }
    if (job.planned == OC_PLAN_NO_MODE) {
        kb_unit_set_error(u->unit, "The unit doesn't have this mode");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (job.planned == OC_PLAN_NOTHING) {
        // What the unit has depends on its mode; the poll shows it again.
        ESP_LOGI(TAG_POLL, "%s: nothing sent, the unit doesn't have this setting in its mode", kb_unit_id(u->unit));
        kb_unit_request_poll(u->unit);
    } else {
        ESP_LOGI(TAG_POLL, "%s: command taken by the cloud", kb_unit_id(u->unit));
    }
    return ESP_OK;
}
