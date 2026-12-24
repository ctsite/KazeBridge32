// SPDX-License-Identifier: GPL-3.0-or-later
//
// The MELCloud Home session: sign-in (OAuth with PKCE through the
// service's own pages, walked by hand with a cookie jar per host), tokens,
// the account context shared by every unit, commands and energy. Every
// request runs in one task of this session, one at a time; units hand it
// jobs and wait. See melec_home.h.

#include "melec_home.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "melec_home_proto.h"
#include "melec_proto.h"
#include "sdkconfig.h"

// The service's hosts. A bench build may point them elsewhere.
#ifndef MH_AUTH_BASE
#define MH_AUTH_BASE "https://auth.melcloudhome.com"
#endif
#ifndef MH_API_BASE
#define MH_API_BASE "https://mobile.bff.melcloudhome.com"
#endif

#define MH_CLIENT_ID "homemobile"
#define MH_REDIRECT "melcloudhome://"
#define MH_SCOPE "openid profile email offline_access IdentityServerApi"

#define GAP_US (500LL * 1000)              // between two requests, as other clients space them
#define PAUSE_US (60LL * 1000 * 1000)      // after HTTP 429
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_MELEC_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000
#define POLL_GATE_MS 6000
#define CMD_GATE_MS 30000
#define SIGN_IN_GATE_MS 15000              // kb_core gives sign-in 45 s in all
#define LIST_GATE_MS 20000
#define MAX_HOPS 12                        // redirects in one sign-in walk
#define PAGE_CAP 32768                     // the sign-in page is about 13 KB
#define RESP_CAP 65536                     // the context is about 1.5 KB per unit, more with schedules
#define URL_CAP 2048                       // sign-in URLs reach about 1.2 KB
#define REFRESH_EARLY_US (120LL * 1000 * 1000)
#define AUTO_LOGIN_GAP_US (15LL * 60 * 1000 * 1000) // a stored password never becomes a sign-in loop
#define AUTO_RETRY_US (60LL * 1000 * 1000)
#define CONTEXT_MAX_AGE_US (55LL * 1000 * 1000)
#define ENERGY_EVERY_US (15LL * 60 * 1000 * 1000)
#define ENERGY_QUERY_MAX 200
#define API_PATH_MAX (sizeof("/telemetry/telemetry/energy/?") + MH_ID_LEN + ENERGY_QUERY_MAX) // the longest path
#define TOKEN_KEEP_US (5LL * 60 * 1000 * 1000)   // a token this young is not renewed for one refusal
#define CONTEXT_RETRY_US (5LL * 60 * 1000 * 1000) // for a unit polled on the network: it only wants the meter
#define OVERLAY_US (15LL * 1000 * 1000)    // the context can show the old values this long after a command
#define MAX_UNITS CONFIG_KB_INT_MELEC_MAX_UNITS

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";
static const char *TAG_POLL = "poll";

#define BRAND "MELCloud Home"

typedef enum { JOB_LOGIN, JOB_CALL } job_type_t;

typedef struct {
    job_type_t type;
    const char *user, *password; // JOB_LOGIN
    esp_http_client_method_t method;
    const char *path;            // JOB_CALL: on the API host
    const char *body;            // JSON, or NULL
    int status;
    char *resp;                  // the answer, NUL-terminated; the submitter frees it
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
    int64_t access_until_us;
    bool tokens_loaded;
    bool login_rejected;
    int64_t next_auto_login_us;
    bool started, stopped, doc_checked, has_doc;
    kb_account_state_t reported;
    bool stack_logged;

    mh_ata_t *units; // the last context
    int n_units;
    int64_t context_us;
    int64_t token_us; // when this start got its tokens, or 0
} g;

struct mh_unit {
    kb_unit_t *unit;
    char id[MH_ID_LEN];
    bool meter;           // energy from the cloud
    mh_ata_t sent;        // what the last command asked for
    uint32_t sent_mask;   // KB_CHG_* bits it changed
    int64_t sent_us;
    int64_t energy_us;    // when the day's energy was last read
    int64_t context_try_us; // when mh_unit_energy last asked for the context
    double energy_today;  // Wh, NAN until read
    bool energy_ok;
    int last_vane;        // the vertical vane's last fixed position
    int last_hvane;
    mh_mode_t pending;    // a mode asked for while off, sent with the next power-on
};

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

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

void mh_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
    }
}

// ---- Tokens ----------------------------------------------------------------------

static void free_tokens(void) // with the lock held
{
    wipe_free(g.access);
    wipe_free(g.refresh);
    g.access = g.refresh = NULL;
    g.access_until_us = 0;
}

// The refresh token alone is stored: it changes at every renewal (the old
// one stops working), and an access token lasts an hour, so a restart
// renews once rather than keep a token in flash that is soon worthless.
static void save_tokens(void)
{
    cJSON *t = cJSON_CreateObject();
    if (!t) {
        return;
    }
    lock();
    bool ok = g.refresh != NULL;
    if (ok) {
        cJSON_AddStringToObject(t, "refresh", g.refresh);
    }
    unlock();
    if (ok && kb_core_account_tokens_save(MELEC_INTEGRATION_ID, t) != ESP_OK) {
        ESP_LOGW(TAG, BRAND ": could not store the session");
    }
    cJSON_Delete(t);
}

// `own`: from an explicit sign-in. Tokens the session task obtained on its
// own are dropped when the account was signed out meanwhile.
static bool set_tokens(kb_wa_tokens_t *t, bool own)
{
    lock();
    if (!own && g.stopped) {
        unlock();
        kb_wa_tokens_free(t);
        return false;
    }
    char *refresh = t->refresh ? t->refresh : (g.refresh ? strdup(g.refresh) : NULL);
    t->refresh = NULL;
    free_tokens();
    g.access = t->access;
    t->access = NULL;
    g.refresh = refresh;
    g.token_us = now_us();
    g.access_until_us = g.token_us + (int64_t)(t->expires_in > 0 ? t->expires_in : 3600) * 1000000;
    g.tokens_loaded = true;
    unlock();
    save_tokens();
    return true;
}

static void load_tokens(void)
{
    cJSON *t = kb_core_account_tokens_load(MELEC_INTEGRATION_ID);
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh"));
    lock();
    if (r && r[0] && !g.refresh) {
        g.refresh = strdup(r);
    }
    g.tokens_loaded = true;
    unlock();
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
        kb_core_account_set_state(MELEC_INTEGRATION_ID, state, err);
    }
}

// ---- HTTPS -----------------------------------------------------------------------

// One connection for the requests of one job: the sign-in's walk over two
// hosts (esp_http_client connects again when the host changes), or a
// request, the renewal it asks for and the request again. It holds a TLS
// slot until the job ends.
typedef struct {
    esp_http_client_handle_t c;
    bool slot;
    bool open;
    int tx;              // the request buffer; 0 for TX_API
    char host[96];       // where the connection goes, with the port
} conn_t;

// esp_http_client writes the request line and headers through one buffer,
// and a header that doesn't fit is left out without an error. The sign-in's
// cookies are the largest: the OAuth front's are encrypted tickets, which
// ASP.NET cuts into pieces of about 4 KB. Both are over 4096 bytes, up to
// which malloc takes internal RAM, scarce while a handshake runs.
#define TX_API 4608
#define TX_SIGN_IN 8192

// What one answer's headers said.
typedef struct {
    kb_wa_jar_t *jar;            // cookies to keep, or NULL
    char host[96];
    char *location;
} heads_t;

static void conn_close(conn_t *k)
{
    if (k->c) {
        esp_http_client_close(k->c);
        esp_http_client_cleanup(k->c);
        k->c = NULL;
    }
    k->host[0] = '\0';
    if (k->slot) {
        kb_core_tls_release();
        k->slot = false;
    }
    k->open = false;
}

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    heads_t *h = evt->user_data;
    if (!h || evt->event_id != HTTP_EVENT_ON_HEADER || !evt->header_key || !evt->header_value) {
        return ESP_OK;
    }
    if (!strcasecmp(evt->header_key, "Location")) {
        free(h->location);
        h->location = strdup(evt->header_value);
    } else if (!strcasecmp(evt->header_key, "Set-Cookie") && h->jar) {
        if (!kb_wa_jar_take(h->jar, h->host, evt->header_value)) {
            ESP_LOGW(TAG_HTTP, BRAND ": a cookie from %s was not kept (%u bytes, %d kept)", h->host,
                     (unsigned)strlen(evt->header_value), h->jar->n);
        }
    }
    return ESP_OK;
}

static const char *version(void)
{
    return esp_app_get_description()->version;
}

typedef struct {
    esp_http_client_method_t method;
    const char *url;
    const char *body;         // NULL for none
    const char *type;         // its Content-Type
    const char *token;        // a bearer token, or NULL
    kb_wa_jar_t *jar;            // cookies to send and keep, or NULL
    const char *referer;      // or NULL
    size_t cap;               // the longest answer read
} req_t;

// One request on `k`. On ESP_OK, *status holds the answer's status,
// *location its Location (malloc'd, or NULL) and *resp its body (malloc'd,
// NUL-terminated); an answer longer than cap is an error.
static esp_err_t https(conn_t *k, const req_t *q, int *status, char **location, char **resp, char *err,
                       size_t err_len)
{
    *resp = NULL;
    *location = NULL;
    int64_t now = now_us();
    if (now < g.paused_until_us) {
        snprintf(err, err_len, "rate limit, paused for %d s", (int)((g.paused_until_us - now) / 1000000) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    int64_t wait = g.last_us + GAP_US - now;
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    heads_t h = {.jar = q->jar};
    if (!kb_wa_url_host(q->url, h.host, sizeof(h.host))) {
        snprintf(err, err_len, "bad address");
        return ESP_ERR_INVALID_ARG;
    }
    char *buf = malloc(q->cap);
    char *auth = q->token ? malloc(strlen(q->token) + 8) : NULL;
    char *cookies = q->jar ? kb_wa_jar_header(q->jar, h.host) : NULL;
    // Each header, and the request line, must fit the request buffer.
    int tx = k->tx ? k->tx : TX_API;
    size_t longest = strlen(q->url) + 16;
    size_t lens[] = {cookies ? strlen(cookies) : 0, q->token ? strlen(q->token) + 8 : 0,
                     q->referer ? strlen(q->referer) : 0};
    for (size_t i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
        longest = lens[i] + 16 > longest ? lens[i] + 16 : longest;
    }
    if (longest + strlen(q->url) + 16 > (size_t)tx) {
        ESP_LOGW(TAG_HTTP, BRAND " %s: request too long (address %u, cookies %u, token %u, referer %u bytes)", h.host,
                 (unsigned)strlen(q->url), (unsigned)lens[0], (unsigned)lens[1], (unsigned)lens[2]);
        free(buf);
        free(auth);
        wipe_free(cookies);
        snprintf(err, err_len, "request too long");
        return ESP_ERR_INVALID_SIZE;
    }
    if (!buf || (q->token && !auth)) {
        free(buf);
        free(auth);
        wipe_free(cookies);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (!k->slot && !kb_core_tls_acquire(TLS_WAIT_MS)) {
        free(buf);
        free(auth);
        wipe_free(cookies);
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    k->slot = true;
    if (!k->c) {
        char agent[48];
        snprintf(agent, sizeof(agent), "KazeBridge32/%s", version());
        esp_http_client_config_t cfg = {
            .url = q->url,
            .method = q->method,
            .timeout_ms = HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = agent,
            .buffer_size = 2048,
            .buffer_size_tx = tx,
            .disable_auto_redirect = true,
            .event_handler = on_event,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else {
        // The same host keeps the connection; another closes it.
        // esp_http_client compares only the name, not the port.
        if (strcmp(k->host, h.host)) {
            esp_http_client_close(k->c);
            k->open = false;
        }
        esp_http_client_set_url(k->c, q->url);
        esp_http_client_set_method(k->c, q->method);
    }
    snprintf(k->host, sizeof(k->host), "%s", h.host);
    esp_http_client_handle_t c = k->c;
    if (!c) {
        conn_close(k);
        free(buf);
        free(auth);
        wipe_free(cookies);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_user_data(c, &h);
    esp_http_client_set_header(c, "Accept", q->token ? "application/json" : "*/*");
    if (q->body) {
        esp_http_client_set_header(c, "Content-Type", q->type);
    } else {
        esp_http_client_delete_header(c, "Content-Type");
    }
    if (auth) {
        sprintf(auth, "Bearer %s", q->token);
        esp_http_client_set_header(c, "Authorization", auth);
    } else {
        esp_http_client_delete_header(c, "Authorization");
    }
    if (cookies) {
        esp_http_client_set_header(c, "Cookie", cookies);
    } else {
        esp_http_client_delete_header(c, "Cookie");
    }
    if (q->referer) {
        esp_http_client_set_header(c, "Referer", q->referer);
    } else {
        esp_http_client_delete_header(c, "Referer");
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
        // The service closed the connection kept from the last answer.
        esp_http_client_close(c);
        free(h.location);
        h.location = NULL;
        reused = false;
    }
    size_t len = 0;
    bool too_long = false;
    if (e == ESP_OK) {
        *status = esp_http_client_get_status_code(c);
        for (;;) {
            int n = esp_http_client_read(c, buf + len, (int)(q->cap - 1 - len));
            if (n < 0) {
                e = esp_http_client_is_complete_data_received(c) ? ESP_OK : ESP_FAIL;
                break;
            }
            if (n == 0) {
                too_long = len == q->cap - 1 && !esp_http_client_is_complete_data_received(c);
                break;
            }
            len += (size_t)n;
        }
        buf[len] = '\0';
    }
    k->open = e == ESP_OK && !too_long && esp_http_client_is_complete_data_received(c) &&
              esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_set_user_data(c, NULL);
    g.last_us = now_us();
    if (auth) {
        memset(auth, 0, strlen(auth));
        free(auth);
    }
    wipe_free(cookies);
    if (e != ESP_OK || too_long) {
        free(buf);
        free(h.location);
        ESP_LOGW(TAG_HTTP, BRAND " %s: %s (HTTP %d, %u bytes read)", h.host,
                 too_long ? "answer too long" : esp_err_to_name(e), e == ESP_OK ? *status : 0, (unsigned)len);
        snprintf(err, err_len, too_long ? "answer too long" : "service unreachable");
        return ESP_FAIL;
    }
    if (*status == 429) {
        g.paused_until_us = now_us() + PAUSE_US;
        ESP_LOGW(TAG, BRAND ": rate limit reached, pausing requests for 60 s");
    }
    *location = h.location;
    *resp = buf;
    return ESP_OK;
}

// ---- Sign-in ---------------------------------------------------------------------

// The sign-in, in the steps of docs/mitsubishi-electric-protocols.md:
// a pushed authorization request, the walk to the login page, the form,
// the walk back to the authorization callback, and the token request.
typedef struct {
    conn_t k;
    kb_wa_jar_t jar;
    char verifier[KB_WA_PKCE_LEN];
    char state[KB_WA_PKCE_LEN];
    char *url;     // the current page
    char *page;    // its body
    int status;
    char *location;
    // Kept here rather than on the session task's stack, which TLS needs.
    char request_uri[160];
    char enc[200];
    char code[160];
    char login_host[96];
    char next_host[96];
} walk_t;

static void walk_free(walk_t *w)
{
    conn_close(&w->k);
    kb_wa_jar_clear(&w->jar);
    free(w->url);
    wipe_free(w->page);
    free(w->location);
    memset(w, 0, sizeof(*w));
}

// Follow redirects from w->url (GET), carrying cookies, until a page that
// isn't one, or a Location in the app's own scheme (left in w->location).
static esp_err_t follow(walk_t *w, const char *referer, char *err, size_t err_len)
{
    for (int hop = 0; hop < MAX_HOPS; hop++) {
        free(w->location);
        wipe_free(w->page);
        w->location = NULL;
        w->page = NULL;
        req_t q = {.method = HTTP_METHOD_GET, .url = w->url, .jar = &w->jar, .referer = referer, .cap = PAGE_CAP};
        esp_err_t e = https(&w->k, &q, &w->status, &w->location, &w->page, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        referer = NULL;
        bool redirect = w->status >= 300 && w->status < 400 && w->location && w->location[0];
        if (!redirect) {
            return ESP_OK;
        }
        if (!strncmp(w->location, MH_REDIRECT, strlen(MH_REDIRECT))) {
            return ESP_OK;
        }
        char *next = kb_wa_url_resolve(w->url, w->location);
        if (!next) {
            snprintf(err, err_len, "bad redirect");
            return ESP_ERR_INVALID_RESPONSE;
        }
        free(w->url);
        w->url = next;
    }
    snprintf(err, err_len, "too many redirects");
    return ESP_ERR_INVALID_RESPONSE;
}

static bool service_trouble(int status)
{
    return status == 429 || status >= 500;
}

// *posted: whether the credentials went out, so a stored sign-in that
// fails after that waits the long gap before it tries again.
static esp_err_t do_login(const char *user, const char *password, bool own, bool *posted, char *err,
                          size_t err_len)
{
    *posted = false;
    walk_t *w = calloc(1, sizeof(*w));
    char *form = malloc(URL_CAP);
    char *csrf = malloc(256);
    if (!w || !form || !csrf) {
        free(w);
        free(form);
        free(csrf);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    uint8_t r[32];
    char challenge[KB_WA_PKCE_LEN];
    esp_fill_random(r, sizeof(r));
    kb_wa_pkce(r, w->verifier, challenge);
    esp_fill_random(r, sizeof(r));
    kb_wa_random_token(r, w->state);
    memset(r, 0, sizeof(r));
    w->k.tx = TX_SIGN_IN;
    esp_err_t e = ESP_OK;
    const char *step = "authorization request";

    // 1. The pushed authorization request.
    form[0] = '\0';
    bool fits = kb_wa_form_add(form, URL_CAP, "client_id", MH_CLIENT_ID) &&
                kb_wa_form_add(form, URL_CAP, "code_challenge", challenge) &&
                kb_wa_form_add(form, URL_CAP, "code_challenge_method", "S256") &&
                kb_wa_form_add(form, URL_CAP, "redirect_uri", MH_REDIRECT) &&
                kb_wa_form_add(form, URL_CAP, "response_type", "code") && kb_wa_form_add(form, URL_CAP, "scope", MH_SCOPE) &&
                kb_wa_form_add(form, URL_CAP, "state", w->state);
    char *resp = NULL, *loc = NULL;
    int status = 0;
    if (fits) {
        req_t q = {.method = HTTP_METHOD_POST, .url = MH_AUTH_BASE "/connect/par", .body = form,
                   .type = "application/x-www-form-urlencoded", .cap = 2048};
        e = https(&w->k, &q, &status, &loc, &resp, err, err_len);
    } else {
        e = ESP_ERR_NO_MEM;
        snprintf(err, err_len, "out of memory");
    }
    char *request_uri = w->request_uri;
    if (e == ESP_OK) {
        cJSON *root = cJSON_Parse(resp);
        const char *ru = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "request_uri"));
        if (status / 100 == 2 && ru && strlen(ru) < sizeof(w->request_uri)) {
            strcpy(request_uri, ru);
        } else {
            snprintf(err, err_len, "authorization request refused (HTTP %d)", status);
            e = service_trouble(status) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
        }
        cJSON_Delete(root);
    }
    free(resp);
    free(loc);
    resp = loc = NULL;

    // 2. To the login page, over the service's redirects.
    if (e == ESP_OK) {
        step = "login page";
        char *enc = w->enc;
        w->url = malloc(URL_CAP);
        if (!w->url || !kb_wa_url_encode(request_uri, enc, sizeof(w->enc))) {
            e = ESP_ERR_NO_MEM;
            snprintf(err, err_len, "out of memory");
        } else {
            snprintf(w->url, URL_CAP, MH_AUTH_BASE "/connect/authorize?client_id=" MH_CLIENT_ID "&request_uri=%s", enc);
            e = follow(w, NULL, err, err_len);
        }
    }
    if (e == ESP_OK && (w->status != 200 || !w->page || !kb_wa_html_input(w->page, "_csrf", csrf, 256))) {
        snprintf(err, err_len, "no login form (HTTP %d)", w->status);
        e = service_trouble(w->status) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
    }

    // 3. The form, to the page's own address.
    char *login_host = w->login_host;
    if (e == ESP_OK) {
        step = "login";
        kb_wa_url_host(w->url, login_host, sizeof(w->login_host));
        form[0] = '\0';
        if (!kb_wa_form_add(form, URL_CAP, "_csrf", csrf) || !kb_wa_form_add(form, URL_CAP, "username", user) ||
            !kb_wa_form_add(form, URL_CAP, "password", password) || !kb_wa_form_add(form, URL_CAP, "cognitoAsfData", "")) {
            e = ESP_ERR_NO_MEM;
            snprintf(err, err_len, "out of memory");
        } else {
            req_t q = {.method = HTTP_METHOD_POST, .url = w->url, .body = form,
                       .type = "application/x-www-form-urlencoded", .jar = &w->jar, .referer = w->url,
                       .cap = PAGE_CAP};
            free(w->location);
            wipe_free(w->page);
            w->location = NULL;
            w->page = NULL;
            *posted = true;
            e = https(&w->k, &q, &w->status, &w->location, &w->page, err, err_len);
        }
        memset(form, 0, URL_CAP);
    }
    if (e == ESP_OK) {
        char *next = w->status >= 300 && w->status < 400 && w->location ? kb_wa_url_resolve(w->url, w->location) : NULL;
        char *next_host = w->next_host;
        if (next) {
            kb_wa_url_host(next, next_host, sizeof(w->next_host));
        }
        if (service_trouble(w->status)) {
            snprintf(err, err_len, "login failed (HTTP %d)", w->status);
            e = ESP_FAIL;
        } else if (!next || !strcmp(next_host, login_host)) {
            // The login page again, or a redirect back to it: refused. Any
            // other page (a second factor, a locked account) can't be
            // answered here either, so it ends the sign-in the same way,
            // and the stored password isn't tried again.
            bool form_again = next || (w->page && kb_wa_html_input(w->page, "_csrf", csrf, 256));
            snprintf(err, err_len, form_again ? "email or password rejected (HTTP %d)"
                                              : "a page the bridge can't answer after the login (HTTP %d)",
                     w->status);
            e = ESP_ERR_INVALID_ARG;
        } else {
            free(w->url);
            w->url = next;
            next = NULL;
        }
        free(next);
    }

    // 4. Back to the authorization callback; the last page before it is
    // an HTML page that names it in its own address.
    if (e == ESP_OK) {
        step = "callback";
        e = follow(w, NULL, err, err_len);
        if (e == ESP_OK && !w->location && w->status == 200) {
            char *ru = malloc(URL_CAP);
            if (ru && kb_wa_url_param(w->url, "RedirectUri", ru, URL_CAP) && ru[0] == '/') {
                char *next = kb_wa_url_resolve(MH_AUTH_BASE "/", ru);
                if (next) {
                    free(w->url);
                    w->url = next;
                    e = follow(w, NULL, err, err_len);
                }
            }
            free(ru);
        }
    }
    char *code = w->code;
    if (e == ESP_OK) {
        char st[KB_WA_PKCE_LEN + 8] = "";
        if (!w->location || strncmp(w->location, MH_REDIRECT, strlen(MH_REDIRECT)) ||
            !kb_wa_url_param(w->location, "code", code, sizeof(w->code)) || !code[0]) {
            snprintf(err, err_len, "no authorization code (HTTP %d)", w->status);
            e = service_trouble(w->status) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
        } else if (kb_wa_url_param(w->location, "state", st, sizeof(st)) && strcmp(st, w->state)) {
            snprintf(err, err_len, "authorization answer for another request");
            e = ESP_ERR_INVALID_RESPONSE;
        }
    }

    // 5. The tokens.
    if (e == ESP_OK) {
        step = "token request";
        form[0] = '\0';
        if (!kb_wa_form_add(form, URL_CAP, "grant_type", "authorization_code") || !kb_wa_form_add(form, URL_CAP, "code", code) ||
            !kb_wa_form_add(form, URL_CAP, "redirect_uri", MH_REDIRECT) ||
            !kb_wa_form_add(form, URL_CAP, "client_id", MH_CLIENT_ID) ||
            !kb_wa_form_add(form, URL_CAP, "code_verifier", w->verifier)) {
            e = ESP_ERR_NO_MEM;
            snprintf(err, err_len, "out of memory");
        } else {
            req_t q = {.method = HTTP_METHOD_POST, .url = MH_AUTH_BASE "/connect/token", .body = form,
                       .type = "application/x-www-form-urlencoded", .cap = 8192};
            e = https(&w->k, &q, &status, &loc, &resp, err, err_len);
        }
        memset(form, 0, URL_CAP);
    }
    if (e == ESP_OK) {
        kb_wa_tokens_t t;
        if (status == 200 && kb_wa_tokens_parse(resp, &t)) {
            if (set_tokens(&t, own)) {
                ESP_LOGI(TAG, BRAND ": signed in");
            } else {
                snprintf(err, err_len, "signed out");
                e = ESP_ERR_INVALID_STATE;
            }
            kb_wa_tokens_free(&t);
        } else {
            snprintf(err, err_len, "token request refused (HTTP %d)", status);
            e = service_trouble(status) ? ESP_FAIL : ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        // What went wrong where, for a flow never seen on this chip.
        // Never the account, the password, cookies or tokens.
        char host[96] = "";
        if (w->url) {
            kb_wa_url_host(w->url, host, sizeof(host));
        }
        ESP_LOGW(TAG, BRAND ": sign-in stopped at the %s: %s (host %s, %u cookies)", step, err, host[0] ? host : "-",
                 (unsigned)w->jar.n);
    }
    wipe_free(resp);
    free(loc);
    memset(csrf, 0, 256);
    free(csrf);
    free(form);
    walk_free(w);
    free(w);
    return e;
}

// Sign in again with the stored account, at most every AUTO_LOGIN_GAP_US,
// and never again once the service refused the password.
static esp_err_t login_stored(char *err, size_t err_len)
{
    int64_t now = now_us();
    lock();
    bool rejected = g.login_rejected;
    bool too_soon = now < g.next_auto_login_us;
    if (!rejected && !too_soon) {
        g.next_auto_login_us = now + AUTO_LOGIN_GAP_US;
    }
    unlock();
    if (rejected) {
        snprintf(err, err_len, "the service refused the stored password");
        return ESP_ERR_INVALID_STATE;
    }
    if (too_soon) {
        snprintf(err, err_len, "no session, signing in again later");
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *doc = kb_core_account_doc(MELEC_INTEGRATION_ID);
    const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    if (!u || !u[0] || !p || !p[0]) {
        cJSON_Delete(doc);
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    ESP_LOGI(TAG, BRAND ": signing in again with the stored account");
    bool posted;
    esp_err_t e = do_login(u, p, false, &posted, err, err_len);
    cJSON_Delete(doc);
    if (e == ESP_OK) {
        report(KB_ACCOUNT_CONNECTED, NULL);
        return e;
    }
    lock();
    if (e == ESP_ERR_INVALID_ARG) {
        g.login_rejected = true;
    } else if (!posted) {
        // Stopped before the password went out: soon again.
        g.next_auto_login_us = now_us() + AUTO_RETRY_US;
    }
    unlock();
    if (e == ESP_ERR_INVALID_ARG) {
        ESP_LOGW(TAG, BRAND ": the service refused the stored password; sign in again in the settings");
    }
    report(KB_ACCOUNT_ERROR, err);
    return e;
}

// Renew the access token. ESP_ERR_INVALID_ARG: the refresh token is no
// longer accepted (the service ends sign-ins every few weeks), so only the
// password starts a new one.
static esp_err_t do_refresh(conn_t *k, char *err, size_t err_len)
{
    lock();
    char *rt = g.refresh ? strdup(g.refresh) : NULL;
    unlock();
    if (!rt) {
        snprintf(err, err_len, "no refresh token");
        return ESP_ERR_INVALID_ARG;
    }
    char *form = malloc(URL_CAP);
    if (!form) {
        wipe_free(rt);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    form[0] = '\0';
    bool fits = kb_wa_form_add(form, URL_CAP, "grant_type", "refresh_token") &&
                kb_wa_form_add(form, URL_CAP, "refresh_token", rt) && kb_wa_form_add(form, URL_CAP, "client_id", MH_CLIENT_ID);
    wipe_free(rt);
    esp_err_t e = ESP_ERR_NO_MEM;
    int status = 0;
    char *resp = NULL, *loc = NULL;
    if (fits) {
        req_t q = {.method = HTTP_METHOD_POST, .url = MH_AUTH_BASE "/connect/token", .body = form,
                   .type = "application/x-www-form-urlencoded", .cap = 8192};
        e = https(k, &q, &status, &loc, &resp, err, err_len);
    } else {
        snprintf(err, err_len, "out of memory");
    }
    memset(form, 0, URL_CAP);
    free(form);
    free(loc);
    if (e != ESP_OK) {
        return e;
    }
    kb_wa_tokens_t t;
    if (status == 200 && kb_wa_tokens_parse(resp, &t)) {
        if (set_tokens(&t, false)) {
            ESP_LOGI(TAG, BRAND ": session renewed");
        } else {
            e = ESP_ERR_INVALID_STATE;
            snprintf(err, err_len, "signed out");
        }
        kb_wa_tokens_free(&t);
    } else {
        kb_wa_tokens_parse(resp, &t);
        snprintf(err, err_len, "renewal refused (HTTP %d%s%.24s)", status, t.error[0] ? ", " : "", t.error);
        // invalid_grant: the refresh token is spent or revoked. Anything
        // else is the service's trouble, and the token is kept.
        e = !strcmp(t.error, "invalid_grant") ? ESP_ERR_INVALID_ARG : ESP_FAIL;
        kb_wa_tokens_free(&t);
        if (e == ESP_ERR_INVALID_ARG) {
            lock();
            free_tokens();
            unlock();
            kb_core_account_tokens_save(MELEC_INTEGRATION_ID, NULL);
            ESP_LOGI(TAG, BRAND ": the service ended the session; signing in again");
        }
    }
    wipe_free(resp);
    return e;
}

// A usable access token: renewed when it is about to run out, or a new
// sign-in when the renewal is refused.
static esp_err_t ensure_session(conn_t *k, char *err, size_t err_len)
{
    lock();
    bool stopped = g.stopped, loaded = g.tokens_loaded;
    unlock();
    if (stopped) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (!loaded) {
        load_tokens();
    }
    lock();
    bool fresh = g.access && now_us() < g.access_until_us - REFRESH_EARLY_US;
    bool have_refresh = g.refresh != NULL;
    unlock();
    if (fresh) {
        return ESP_OK;
    }
    if (have_refresh) {
        esp_err_t e = do_refresh(k, err, err_len);
        if (e != ESP_ERR_INVALID_ARG) {
            return e;
        }
    }
    conn_close(k); // the sign-in walks other hosts on a connection of its own
    return login_stored(err, err_len);
}

// A request to the API with the access token. A 401 renews the token and
// repeats the request once; another 401 right after is the service's, not
// the session's (it answers so in bursts now and then), so the tokens stay.
static esp_err_t call_on(conn_t *k, job_t *job)
{
    char url[sizeof(MH_API_BASE) + API_PATH_MAX];
    if (snprintf(url, sizeof(url), MH_API_BASE "%s", job->path) >= (int)sizeof(url)) {
        snprintf(job->err, sizeof(job->err), "address too long");
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t e = ESP_FAIL;
    for (int attempt = 0; attempt < 2; attempt++) {
        e = ensure_session(k, job->err, sizeof(job->err));
        if (e != ESP_OK) {
            return e;
        }
        lock();
        char *token = g.access ? strdup(g.access) : NULL;
        unlock();
        if (!token) {
            snprintf(job->err, sizeof(job->err), "out of memory");
            return ESP_ERR_NO_MEM;
        }
        wipe_free(job->resp);
        job->resp = NULL;
        char *loc = NULL;
        req_t q = {.method = job->method, .url = url, .body = job->body, .type = "application/json; charset=utf-8",
                   .token = token, .cap = RESP_CAP};
        e = https(k, &q, &job->status, &loc, &job->resp, job->err, sizeof(job->err));
        free(loc);
        wipe_free(token);
        if (e != ESP_OK) {
            return e;
        }
        if (job->status >= 200 && job->status < 300) {
            report(KB_ACCOUNT_CONNECTED, NULL);
            return ESP_OK;
        }
        if (job->status == 401 && attempt == 0) {
            // One just renewed is refused for another reason: renewing at
            // every poll would only wear the flash and risk the session.
            lock();
            bool renew = !g.token_us || now_us() - g.token_us > TOKEN_KEEP_US;
            if (renew) {
                g.access_until_us = 0; // renew before the next try
            }
            unlock();
            if (renew) {
                continue;
            }
        }
        if (job->status == 429) {
            snprintf(job->err, sizeof(job->err), "HTTP 429, paused for 60 s");
            return ESP_ERR_NOT_FINISHED;
        }
        snprintf(job->err, sizeof(job->err), "HTTP %d", job->status);
        return job->status == 404 ? ESP_ERR_NOT_FOUND : ESP_FAIL;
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

// ---- The session task ----------------------------------------------------------------

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(g.bg_login ? 500 : WORKER_IDLE_MS)) > 0;
        job_t *job = g.job;
        if (job) {
            g.job = NULL;
            job->err[0] = '\0';
            bool posted;
            job->result = job->type == JOB_LOGIN
                              ? do_login(job->user, job->password, true, &posted, job->err, sizeof(job->err))
                              : call(job);
            if (!g.stack_logged) {
                g.stack_logged = true;
                ESP_LOGI(TAG, BRAND ": session task has %u bytes of stack left",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            xSemaphoreGive(g.done);
            continue;
        }
        if (g.bg_login) {
            // mh_start found no usable session: renew it now, between jobs.
            if (xSemaphoreTake(g.gate, 0) == pdTRUE) {
                g.bg_login = false;
                char err[64];
                conn_t k = {0};
                ensure_session(&k, err, sizeof(err));
                conn_close(&k);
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
    if (!g.worker && xTaskCreate(worker, "mh_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        ESP_LOGE(TAG, BRAND ": no memory for the session task");
        return false;
    }
    return true;
}

static esp_err_t submit(job_t *job, uint32_t gate_ms)
{
    if (!g.gate) {
        snprintf(job->err, sizeof(job->err), "not initialised");
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) != pdTRUE) {
        snprintf(job->err, sizeof(job->err), "service busy");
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

static esp_err_t api(esp_http_client_method_t method, const char *path, const char *body, uint32_t gate_ms,
                     job_t *job)
{
    memset(job, 0, sizeof(*job));
    job->type = JOB_CALL;
    job->method = method;
    job->path = path;
    job->body = body;
    return submit(job, gate_ms);
}

// ---- Account ---------------------------------------------------------------------------

bool mh_signed_in(void)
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
        cJSON *doc = kb_core_account_doc(MELEC_INTEGRATION_ID);
        has = doc != NULL;
        cJSON_Delete(doc);
        lock();
        g.has_doc = has;
        g.doc_checked = true;
        unlock();
    }
    return has;
}

esp_err_t mh_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len)
{
    (void)doc;
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "email and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    mh_init();
    lock();
    g.stopped = false; // tokens from this sign-in are kept
    unlock();
    job_t job = {.type = JOB_LOGIN, .user = user, .password = password};
    esp_err_t e = submit(&job, SIGN_IN_GATE_MS);
    if (e == ESP_OK) {
        lock();
        g.login_rejected = false;
        g.next_auto_login_us = 0;
        g.context_us = 0;
        unlock();
    }
    if (err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

esp_err_t mh_start(const cJSON *doc)
{
    (void)doc;
    mh_init();
    lock();
    g.stopped = false;
    g.started = true;
    g.has_doc = true;
    g.doc_checked = true;
    g.reported = KB_ACCOUNT_CONNECTING;
    g.login_rejected = false;
    g.next_auto_login_us = 0;
    bool loaded = g.tokens_loaded;
    unlock();
    if (!loaded) {
        load_tokens();
    }
    lock();
    // With a token to renew from, the account counts as signed in: the
    // first request renews it, and says so if the service refuses. An
    // account whose units are all reached by address may make none.
    bool have = (g.access && now_us() < g.access_until_us - REFRESH_EARLY_US) || g.refresh;
    unlock();
    if (have) {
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
    // Otherwise a job is running, and the session task renews after it.
    return ESP_OK;
}

void mh_stop(void)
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
    g.reported = KB_ACCOUNT_NONE;
    free(g.units);
    g.units = NULL;
    g.n_units = 0;
    g.context_us = 0;
    unlock();
}

// ---- The context ----------------------------------------------------------------

// Read /context when the last one is older than max_age_us (0: always).
static esp_err_t context_fetch(int64_t max_age_us, uint32_t gate_ms, char *err, size_t err_len)
{
    lock();
    bool fresh = g.units && max_age_us && now_us() - g.context_us < max_age_us;
    unlock();
    if (fresh) {
        return ESP_OK;
    }
    job_t job;
    esp_err_t e = api(HTTP_METHOD_GET, "/context", NULL, gate_ms, &job);
    if (e == ESP_OK) {
        // Kept while the account is signed in, so not in internal RAM.
        mh_ata_t *units = heap_caps_calloc_prefer(MAX_UNITS, sizeof(*units), 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                                  MALLOC_CAP_DEFAULT);
        int n = units ? mh_context_parse(job.resp, units, MAX_UNITS) : -2;
        if (n >= 0) {
            lock();
            bool stopped = g.stopped;
            if (!stopped) {
                free(g.units);
                g.units = units;
                g.n_units = n;
                g.context_us = now_us();
            }
            unlock();
            if (stopped) {
                // Signed out while the answer was on its way: mh_stop has
                // been here, and nothing would free the list.
                free(units);
                snprintf(job.err, sizeof(job.err), "signed out");
                e = ESP_ERR_INVALID_STATE;
            }
        } else {
            free(units);
            snprintf(job.err, sizeof(job.err), n == -2 ? "out of memory" : "unreadable account context");
            e = n == -2 ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_RESPONSE;
        }
    }
    wipe_free(job.resp);
    if (e != ESP_OK && err_len) {
        strlcpy(err, job.err, err_len);
    }
    return e;
}

// A copy of the context's unit with this id, or false.
static bool context_unit(const char *id, mh_ata_t *out)
{
    bool found = false;
    lock();
    for (int i = 0; i < g.n_units && !found; i++) {
        if (!strcmp(g.units[i].id, id)) {
            *out = g.units[i];
            found = true;
        }
    }
    unlock();
    return found;
}

esp_err_t mh_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    (void)timeout_ms;
    if (!mh_signed_in()) {
        return ESP_OK;
    }
    char err[64] = "";
    esp_err_t e = context_fetch(0, LIST_GATE_MS, err, sizeof(err));
    if (e != ESP_OK) {
        ESP_LOGW(TAG, BRAND ": units not read: %s", err);
        return ESP_FAIL;
    }
    lock();
    int n = g.n_units;
    mh_ata_t *copy = n ? malloc((size_t)n * sizeof(*copy)) : NULL;
    if (copy) {
        memcpy(copy, g.units, (size_t)n * sizeof(*copy));
    }
    unlock();
    if (n && !copy) {
        return ESP_ERR_NO_MEM;
    }
    int ata = 0;
    for (int i = 0; i < n; i++) {
        const mh_ata_t *u = &copy[i];
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        // Keyed on the interface's MAC when the cloud names it, so the
        // unit is one with the interface found on the network.
        snprintf(c.id, sizeof(c.id), MELEC_INTEGRATION_ID ":%s", u->mac[0] ? u->mac : u->id);
        snprintf(c.name, sizeof(c.name), "%s", u->name[0] ? u->name : "Mitsubishi");
        snprintf(c.protocol, sizeof(c.protocol), "%s", MH_PROTOCOL);
        if (u->mac[0]) {
            snprintf(c.mac, sizeof(c.mac), "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", u->mac, u->mac + 2, u->mac + 4,
                     u->mac + 6, u->mac + 8, u->mac + 10);
        }
        c.cloud = true;
        if (u->atw) {
            c.kind = KB_KIND_CLIMATE;
            c.status = KB_CAND_UNSUPPORTED;
            snprintf(c.reason, sizeof(c.reason), "unsupported_type");
        } else {
            c.kind = KB_KIND_CLIMATE;
            c.status = kb_core_edition() == KB_EDITION_REDUCED ? KB_CAND_UNSUPPORTED : KB_CAND_READY;
            if (c.status == KB_CAND_UNSUPPORTED) {
                snprintf(c.reason, sizeof(c.reason), "needs_full");
            }
            ata++;
        }
        c.cfg = cJSON_CreateObject();
        if (!c.cfg) {
            break;
        }
        cJSON_AddStringToObject(c.cfg, "cloud_id", u->id);
        found(&c, ctx);
    }
    free(copy);
    ESP_LOGI(TAG, BRAND ": %d air conditioners, %d heat pumps on the account", ata, n - ata);
    return ESP_OK;
}

bool mh_find(const char *mac, char id[MH_ID_LEN])
{
    if (!mh_signed_in() || !mac || strlen(mac) != 12) {
        return false;
    }
    char err[64];
    if (context_fetch(CONTEXT_MAX_AGE_US, POLL_GATE_MS, err, sizeof(err)) != ESP_OK) {
        return false;
    }
    bool found = false;
    lock();
    for (int i = 0; i < g.n_units && !found; i++) {
        if (!g.units[i].atw && !strcmp(g.units[i].mac, mac)) {
            snprintf(id, MH_ID_LEN, "%s", g.units[i].id);
            found = true;
        }
    }
    unlock();
    return found;
}

// ---- Units ---------------------------------------------------------------------

static bool id_ok(const char *id)
{
    if (!id || !id[0] || strlen(id) >= MH_ID_LEN) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '-')) {
            return false;
        }
    }
    return true;
}

esp_err_t mh_unit_open(kb_unit_t *unit, const char *id, bool meter, mh_unit_t **out)
{
    mh_init();
    if (!id_ok(id)) {
        // The id goes into a URL path: a UUID only.
        kb_unit_set_error(unit, "No usable " BRAND " id in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    mh_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    snprintf(u->id, sizeof(u->id), "%s", id);
    u->meter = meter;
    u->energy_today = NAN;
    u->last_vane = -1;
    u->last_hvane = -1;
    *out = u;
    return ESP_OK;
}

void mh_unit_close(mh_unit_t *u)
{
    free(u);
}

// Local midnight in Unix seconds, from the clock and the bridge's zone.
static long long local_midnight(time_t now)
{
    struct tm tm;
    localtime_r(&now, &tm);
    return (long long)now - (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec);
}

static void energy_read(mh_unit_t *u, const mh_ata_t *a)
{
    if (!a->energy_meter || a->multi_split || !kb_core_clock_synced()) {
        return;
    }
    int64_t now = now_us();
    if (u->energy_us && now - u->energy_us < ENERGY_EVERY_US) {
        return;
    }
    time_t t = time(NULL);
    char q[ENERGY_QUERY_MAX], path[API_PATH_MAX];
    if (!mh_energy_query(local_midnight(t), (long long)t, q, sizeof(q))) {
        return;
    }
    snprintf(path, sizeof(path), "/telemetry/telemetry/energy/%s?%s", u->id, q);
    job_t job;
    esp_err_t e = api(HTTP_METHOD_GET, path, NULL, POLL_GATE_MS, &job);
    double wh = NAN;
    if (e == ESP_OK && (job.status == 204 || !job.resp[0])) {
        wh = 0; // no data yet today
    } else if (e == ESP_OK && !mh_energy_sum(job.resp, &wh)) {
        wh = NAN;
    }
    wipe_free(job.resp);
    if (e == ESP_ERR_NOT_FINISHED) {
        return; // busy: next time
    }
    u->energy_us = now;
    if (isnan(wh)) {
        ESP_LOGW(TAG_POLL, "%s: energy not read: %s", kb_unit_id(u->unit), e == ESP_OK ? "unreadable" : job.err);
        return;
    }
    u->energy_today = wh;
    u->energy_ok = true;
}

static void energy_report(mh_unit_t *u, const mh_ata_t *a, kb_state_t *state, kb_caps_t *caps)
{
    caps->energy = u->meter && a->energy_meter && !a->multi_split;
    if (caps->energy && u->energy_ok) {
        // Today's sum drops back at midnight; kb_core counts that as a new
        // start, so the total only grows.
        kb_unit_set_energy(u->unit, u->energy_today);
        state->energy_today_wh = (float)u->energy_today;
    }
}

void mh_unit_energy(mh_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!u || !u->meter || !mh_signed_in()) {
        return;
    }
    mh_ata_t a;
    if (!context_unit(u->id, &a)) {
        // The unit itself answers on the network: with the cloud out of
        // reach, its polls mustn't wait for that every time.
        if (u->context_try_us && now_us() - u->context_try_us < CONTEXT_RETRY_US) {
            return;
        }
        u->context_try_us = now_us();
        char err[64];
        if (context_fetch(CONTEXT_MAX_AGE_US * 15, POLL_GATE_MS, err, sizeof(err)) != ESP_OK ||
            !context_unit(u->id, &a)) {
            return;
        }
    }
    energy_read(u, &a);
    energy_report(u, &a, state, caps);
}

esp_err_t mh_unit_poll(mh_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (!mh_signed_in()) {
        kb_unit_set_error(u->unit, BRAND " account not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    if (now_us() < g.paused_until_us) {
        return KB_POLL_SKIPPED;
    }
    char err[64] = "";
    esp_err_t e = context_fetch(CONTEXT_MAX_AGE_US, POLL_GATE_MS, err, sizeof(err));
    if (e == ESP_ERR_NOT_FINISHED) {
        return KB_POLL_SKIPPED; // busy with another unit, or paused
    }
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "No status from " BRAND ": %s", err);
        return e == ESP_ERR_INVALID_STATE ? e : ESP_FAIL;
    }
    mh_ata_t a;
    if (!context_unit(u->id, &a)) {
        kb_unit_set_error(u->unit, "Not in the " BRAND " account any more");
        return ESP_ERR_NOT_FOUND;
    }
    if (!a.connected) {
        kb_unit_set_error(u->unit, "The unit is offline in " BRAND);
        return ESP_FAIL;
    }
    if (a.vane_v >= 0 && a.vane_v <= 5) {
        u->last_vane = a.vane_v;
    }
    if (a.vane_h >= 0 && a.vane_h <= 5) {
        u->last_hvane = a.vane_h;
    }
    if (a.power) {
        u->pending = MH_MODE_NONE; // switched on elsewhere: in its own mode
    }
    if (u->sent_mask && now_us() - u->sent_us < OVERLAY_US) {
        mh_overlay(&a, &u->sent, u->sent_mask);
    } else {
        u->sent_mask = 0;
    }
    if (!a.power && u->pending != MH_MODE_NONE) {
        a.mode = u->pending; // shown as asked until the unit is switched on
    }
    bool wide = a.vane_h > 0;
    mh_to_kb(&a, wide, state, caps);
    energy_read(u, &a);
    energy_report(u, &a, state, caps);
    kb_unit_set_via_cloud(u->unit, true);
    return ESP_OK;
}

esp_err_t mh_unit_apply(mh_unit_t *u, const kb_change_t *chg)
{
    mh_ata_t a;
    if (!context_unit(u->id, &a) || !a.have) {
        // Commands are built on the unit's settings, so none goes out
        // before they have been read.
        kb_unit_request_poll(u->unit);
        kb_unit_set_error(u->unit, "No status from " BRAND " yet");
        return ESP_ERR_INVALID_STATE;
    }
    if (u->sent_mask && now_us() - u->sent_us < OVERLAY_US) {
        mh_overlay(&a, &u->sent, u->sent_mask);
    }
    char *body[2];
    mh_ata_t after;
    uint32_t done = mh_command(&a, chg, &u->pending, u->last_vane, u->last_hvane, body, &after);
    if (!done) {
        return ESP_OK; // nothing this unit takes
    }
    char path[sizeof("/monitor/ataunit/") + MH_ID_LEN];
    snprintf(path, sizeof(path), "/monitor/ataunit/%s", u->id);
    esp_err_t e = ESP_OK;
    char err[64] = "";
    for (int i = 0; i < 2 && e == ESP_OK; i++) {
        if (!body[i]) {
            continue;
        }
        job_t job;
        e = api(HTTP_METHOD_PUT, path, body[i], CMD_GATE_MS, &job);
        if (e != ESP_OK) {
            strlcpy(err, job.err, sizeof(err));
        }
        wipe_free(job.resp);
    }
    free(body[0]);
    free(body[1]);
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, BRAND " did not take the command: %s", err);
        return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
    }
    u->sent = after;
    u->sent_mask |= done;
    u->sent_us = now_us();
    ESP_LOGI(TAG_POLL, "%s: command taken by " BRAND, kb_unit_id(u->unit));
    return ESP_OK;
}
