// SPDX-License-Identifier: GPL-3.0-or-later
//
// See xm_cloud.h and docs/mihome-protocols.md. TLS needs a large stack only
// in the cloud task, which exists while requests come, and the requests of
// all units are serialized: at least 300 ms between two, none for a minute
// after HTTP 429. Each job takes a TLS slot and gives it back.

#include "xm_cloud.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kb_integration.h"

#define GAP_US (300LL * 1000)
#define PAUSE_US (60LL * 1000 * 1000)
#define HTTP_TIMEOUT_MS 15000
#define TLS_WAIT_MS 10000
#define WORKER_STACK CONFIG_KB_INT_MIHOME_SESSION_STACK
#define WORKER_PRIO 4
#define WORKER_IDLE_MS 120000
#define POLL_GATE_MS 6000
#define CMD_GATE_MS 30000
#define LIST_GATE_MS 30000
#define RENEW_GAP_US (5LL * 60 * 1000 * 1000)  // a session this young is not renewed for one refusal
#define RENEW_RETRY_US (30LL * 1000 * 1000)    // after a renewal nobody answered
#define ANSWER_MAX 16384
#define SPEC_MAX (96 * 1024)             // the longest of all published ones takes 52 KB
#define MAX_HOMES 16

// The bridge asks whether the person has signed in, this long at a time: a
// waiting request holds a TLS slot, and the others wait ten seconds for one.
#define LINK_HOLD_MS 8000

#define ACCOUNT_HOST "https://account.xiaomi.com"
#define LINK_URL                                                                                              \
    ACCOUNT_HOST "/longPolling/loginUrl?_qrsize=240&qs=%253Fsid%253Dxiaomiio%2526_json%253Dtrue"              \
                 "&callback=https%3A%2F%2Fsts.api.io.mi.com%2Fsts&_hasLogo=false&sid=xiaomiio&serviceParam="  \
                 "&_locale=en_GB&_dc="
#define RENEW_URL ACCOUNT_HOST "/pass/serviceLogin?_json=true&sid=xiaomiio"
#define SPEC_URL "https://miot-spec.org/miot-spec-v2/instance?type="
// Xiaomi's servers are written for its app and told apart by this.
#define AGENT_FORMAT "Android-7.1.1-1.0.0-ONEPLUS A3010-136-%s APP/xiaomi.smarthome APPV/62830"

static const char *TAG = "cloud";
static const char *TAG_HTTP = "http";

typedef esp_err_t (*work_t)(void *arg);

// The session. Under g.lock.
typedef struct {
    char *user, *c_user;
    char *pass_token;                    // renews the session
    char *service;                       // the session
    char *security;                      // its key
    char device[17];                     // this bridge's own name to the service
    uint32_t account;                    // which sign-in they belong to (g.account)
} tokens_t;

static struct {
    SemaphoreHandle_t gate; // held by the submitter of the current job
    SemaphoreHandle_t done;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t storing; // held while tokens are written; taken before the lock, never inside it
    StaticSemaphore_t gate_buf, done_buf, lock_buf, storing_buf;
    int waiting;            // jobs at the gate, under the lock
    TaskHandle_t worker;
    work_t volatile fn;
    void *arg;
    esp_err_t result;
    int64_t last_us;
    volatile int64_t paused_until_us;
    bool stack_logged;

    uint32_t account;       // raised when the account goes: what was asked for it before no longer counts
    tokens_t t;
    bool loaded;            // the stored tokens were read
    bool refused;           // the service no longer renews: the person must sign in
    int64_t renewed_us;     // the last renewal, or try, or 0
    bool stopped, checked, has_doc;
    kb_account_state_t reported;
} g;

static void lock(void)
{
    xSemaphoreTake(g.lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(g.lock);
}

static void wipe_free(char **s)
{
    if (*s) {
        memset(*s, 0, strlen(*s));
        free(*s);
        *s = NULL;
    }
}

void xm_cloud_init(void)
{
    if (!g.gate) {
        g.gate = xSemaphoreCreateMutexStatic(&g.gate_buf);
        g.done = xSemaphoreCreateBinaryStatic(&g.done_buf);
        g.lock = xSemaphoreCreateMutexStatic(&g.lock_buf);
        g.storing = xSemaphoreCreateMutexStatic(&g.storing_buf);
    }
}

// How `account` is doing, unless it has been signed out since.
static void report(uint32_t account, kb_account_state_t state, const char *err)
{
    lock();
    bool here = !g.stopped && account == g.account;
    bool tell = here && (g.reported != state || state == KB_ACCOUNT_ERROR);
    if (here) {
        g.reported = state;
    }
    unlock();
    if (tell) {
        kb_core_account_set_state(XM_INTEGRATION_ID, state, err);
    }
}

// ---- Tokens ------------------------------------------------------------------------

static void tokens_free(tokens_t *t)
{
    wipe_free(&t->user);
    wipe_free(&t->c_user);
    wipe_free(&t->pass_token);
    wipe_free(&t->service);
    wipe_free(&t->security);
}

static char *copy_of(const char *s)
{
    return s ? strdup(s) : NULL;
}

static bool tokens_copy(tokens_t *out)
{
    lock();
    *out = (tokens_t){.user = copy_of(g.t.user),
                      .c_user = copy_of(g.t.c_user),
                      .pass_token = copy_of(g.t.pass_token),
                      .service = copy_of(g.t.service),
                      .security = copy_of(g.t.security),
                      .account = g.account};
    strcpy(out->device, g.t.device);
    unlock();
    return out->user && out->pass_token;
}

static cJSON *tokens_json(const tokens_t *t)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "user", t->user ? t->user : "");
    cJSON_AddStringToObject(o, "c_user", t->c_user ? t->c_user : "");
    cJSON_AddStringToObject(o, "pass", t->pass_token ? t->pass_token : "");
    cJSON_AddStringToObject(o, "service", t->service ? t->service : "");
    cJSON_AddStringToObject(o, "security", t->security ? t->security : "");
    cJSON_AddStringToObject(o, "device", t->device);
    return o;
}

// Stores a renewed session, unless its account was signed out meanwhile:
// xm_cloud_stop waits for this, and what is stored is erased after it.
static void tokens_store(const tokens_t *t)
{
    cJSON *o = tokens_json(t);
    xSemaphoreTake(g.storing, portMAX_DELAY);
    lock();
    bool here = !g.stopped && t->account == g.account;
    unlock();
    if (here && (!o || kb_core_account_tokens_save(XM_INTEGRATION_ID, o) != ESP_OK)) {
        ESP_LOGW(TAG, XM_BRAND ": could not store the session");
    }
    xSemaphoreGive(g.storing);
    cJSON_Delete(o);
}

static char *dup_field(const cJSON *o, const char *name)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, name));
    return s && s[0] ? strdup(s) : NULL;
}

static void new_device_name(char out[17])
{
    static const char L[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdef";
    for (int i = 0; i < 16; i++) {
        out[i] = L[esp_random() & 31];
    }
    out[16] = '\0';
}

static void tokens_load(void)
{
    lock();
    bool loaded = g.loaded;
    uint32_t account = g.account;
    unlock();
    if (loaded) {
        return;
    }
    cJSON *o = kb_core_account_tokens_load(XM_INTEGRATION_ID);
    tokens_t t = {.account = account,
                  .user = dup_field(o, "user"),
                  .c_user = dup_field(o, "c_user"),
                  .pass_token = dup_field(o, "pass"),
                  .service = dup_field(o, "service"),
                  .security = dup_field(o, "security")};
    const char *d = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, "device"));
    if (d && strlen(d) == 16) {
        strcpy(t.device, d);
    } else {
        new_device_name(t.device);
    }
    cJSON_Delete(o);
    lock();
    if (!g.loaded && !g.stopped && account == g.account) {
        tokens_t old = g.t;
        g.t = t;
        t = old;
        g.loaded = true;
    }
    unlock();
    tokens_free(&t);
}

uint32_t xm_cloud_account(void)
{
    lock();
    uint32_t account = g.account;
    unlock();
    return account;
}

bool xm_cloud_signed_in(void)
{
    lock();
    bool stopped = g.stopped, checked = g.checked, has = g.has_doc;
    unlock();
    if (stopped || checked) {
        return !stopped && has;
    }
    // Units may poll before kb_core starts the accounts.
    cJSON *doc = kb_core_account_doc(XM_INTEGRATION_ID);
    has = doc != NULL;
    cJSON_Delete(doc);
    lock();
    if (!g.checked) {
        g.has_doc = has;
        g.checked = true;
    }
    unlock();
    return has;
}

// ---- HTTPS ---------------------------------------------------------------------------

// One connection for the requests of one job that go to the same host: one
// TLS handshake, about 2 s on the chip, instead of one per request.
typedef struct {
    esp_http_client_handle_t c;
    char host[48];
    bool slot;  // holds a TLS slot
    bool open;  // connected, and the last answer allows another request
} conn_t;

typedef struct {
    const char *url;
    const char *body;                    // a form, or NULL for GET
    const char *cookie;
    const char *device;                  // named in the agent
    int timeout_ms;
    bool api;                            // one of the signed requests
    bool quiet;                          // a timeout is no fault
    void (*data)(void *ctx, const char *p, size_t n);
    void *ctx;
    int status;
    char *location, *service, *pass_token, *c_user, *security; // what the answer's head brought
} req_t;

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

static void req_free(req_t *r)
{
    wipe_free(&r->location);
    wipe_free(&r->service);
    wipe_free(&r->pass_token);
    wipe_free(&r->c_user);
    wipe_free(&r->security);
}

static esp_err_t on_event(esp_http_client_event_t *ev)
{
    req_t *r = ev->user_data;
    if (ev->event_id != HTTP_EVENT_ON_HEADER || !r || !ev->header_key || !ev->header_value) {
        return ESP_OK;
    }
    if (!strcasecmp(ev->header_key, "Location")) {
        wipe_free(&r->location);
        r->location = strdup(ev->header_value);
    } else if (!strcasecmp(ev->header_key, "Extension-Pragma")) {
        char *v = xm_pragma_security(ev->header_value);
        if (v) {
            wipe_free(&r->security);
            r->security = v;
        }
    } else if (!strcasecmp(ev->header_key, "Set-Cookie")) {
        static const char *const NAMES[] = {"serviceToken", "passToken", "cUserId"};
        char **const into[] = {&r->service, &r->pass_token, &r->c_user};
        for (int i = 0; i < 3; i++) {
            char *v = xm_cookie(ev->header_value, NAMES[i]);
            if (v) {
                wipe_free(into[i]);
                *into[i] = v;
            }
        }
    }
    return ESP_OK;
}

static void host_of(const char *url, char *out, size_t cap)
{
    const char *h = strncmp(url, "https://", 8) == 0 ? url + 8 : url;
    size_t n = strcspn(h, "/?");
    snprintf(out, cap, "%.*s", (int)(n < cap ? n : cap - 1), h);
}

static esp_err_t https(conn_t *k, req_t *r, char *err, size_t err_len)
{
    int64_t now = esp_timer_get_time();
    if (now < g.paused_until_us) {
        snprintf(err, err_len, "cloud rate limit, paused for %d s", (int)((g.paused_until_us - now) / 1000000) + 1);
        return ESP_ERR_NOT_FINISHED;
    }
    char host[sizeof(k->host)];
    host_of(r->url, host, sizeof(host));
    if (k->c && strcmp(host, k->host) != 0) {
        conn_drop(k);
    }
    if (!k->slot && !kb_core_tls_acquire(TLS_WAIT_MS)) {
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    k->slot = true;
    char *buf = malloc(1024);
    if (buf && !k->c) {
        strcpy(k->host, host);
        char agent[128];
        snprintf(agent, sizeof(agent), AGENT_FORMAT, r->device && r->device[0] ? r->device : "A");
        esp_http_client_config_t cfg = {
            .url = r->url,
            .timeout_ms = r->timeout_ms ? r->timeout_ms : HTTP_TIMEOUT_MS,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .user_agent = agent,
            .buffer_size = 2048,
            .buffer_size_tx = 4096,      // the tokens go in a header, and a sign-in address in the first line
            .disable_auto_redirect = true,
            .event_handler = on_event,
        };
        k->c = esp_http_client_init(&cfg);
        k->open = false;
    } else if (k->c) {
        esp_http_client_set_url(k->c, r->url);
    }
    esp_http_client_handle_t c = k->c;
    if (!c || !buf) {
        free(buf);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_user_data(c, r);
    esp_http_client_set_method(c, r->body ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_header(c, "Accept-Encoding", "identity");
    if (r->cookie) {
        esp_http_client_set_header(c, "Cookie", r->cookie);
    } else {
        esp_http_client_delete_header(c, "Cookie");
    }
    if (r->body) {
        esp_http_client_set_header(c, "Content-Type", "application/x-www-form-urlencoded");
    } else {
        esp_http_client_delete_header(c, "Content-Type");
    }
    if (r->api) {
        esp_http_client_set_header(c, "x-xiaomi-protocal-flag-cli", "PROTOCAL-HTTP2");
        esp_http_client_set_header(c, "MIOT-ENCRYPT-ALGORITHM", "ENCRYPT-RC4");
    }
    int64_t wait = g.last_us + GAP_US - esp_timer_get_time();
    if (g.last_us && wait > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait / 1000) + 1);
    }
    int blen = r->body ? (int)strlen(r->body) : 0;
    bool reused = k->open;
    esp_err_t e;
    for (;;) {
        g.last_us = esp_timer_get_time();
        e = esp_http_client_open(c, blen);
        if (e == ESP_OK && blen && esp_http_client_write(c, r->body, blen) != blen) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK && esp_http_client_fetch_headers(c) < 0) {
            e = ESP_FAIL;
        }
        if (e == ESP_OK || !reused) {
            break;
        }
        // Closed since the last answer, before this request was read.
        esp_http_client_close(c);
        reused = false;
    }
    if (e == ESP_OK) {
        r->status = esp_http_client_get_status_code(c);
        for (;;) {
            int n = esp_http_client_read(c, buf, 1024);
            if (n <= 0) {
                e = esp_http_client_is_complete_data_received(c) ? ESP_OK : ESP_FAIL;
                break;
            }
            if (r->data) {
                r->data(r->ctx, buf, (size_t)n);
            }
        }
    }
    memset(buf, 0, 1024);
    free(buf);
    k->open = e == ESP_OK && esp_http_client_is_persistent_connection(c);
    if (!k->open) {
        esp_http_client_close(c);
    }
    esp_http_client_set_user_data(c, NULL);
    g.last_us = esp_timer_get_time();
    if (e != ESP_OK) {
        if (!r->quiet) {
            ESP_LOGW(TAG_HTTP, XM_BRAND " %s: %s", host, esp_err_to_name(e));
        }
        snprintf(err, err_len, "cloud unreachable");
        return ESP_FAIL;
    }
    if (r->status == 429) {
        g.paused_until_us = esp_timer_get_time() + PAUSE_US;
        ESP_LOGW(TAG, XM_BRAND ": cloud rate limit reached, pausing for 60 s");
        snprintf(err, err_len, "HTTP 429, cloud paused for 60 s");
        return ESP_ERR_NOT_FINISHED;
    }
    return ESP_OK;
}

// A whole answer as text.
typedef struct {
    char *s;
    size_t len, cap, max;
    bool bad;
} text_t;

static void text_add(void *ctx, const char *p, size_t n)
{
    text_t *t = ctx;
    if (t->bad || t->len + n > t->max) {
        t->bad = true;
        return;
    }
    if (t->len + n + 1 > t->cap) {
        size_t cap = t->cap ? t->cap : 2048;
        while (cap < t->len + n + 1) {
            cap *= 2;
        }
        char *s = realloc(t->s, cap);
        if (!s) {
            t->bad = true;
            return;
        }
        t->s = s;
        t->cap = cap;
    }
    memcpy(t->s + t->len, p, n);
    t->len += n;
    t->s[t->len] = '\0';
}

static esp_err_t get_text(conn_t *k, req_t *r, size_t max, char **out, char *err, size_t err_len)
{
    text_t t = {.max = max};
    r->data = text_add;
    r->ctx = &t;
    esp_err_t e = https(k, r, err, err_len);
    if (e == ESP_OK && t.bad) {
        snprintf(err, err_len, "reply too long");
        e = ESP_ERR_INVALID_SIZE;
    }
    if (e != ESP_OK) {
        wipe_free(&t.s);
    }
    *out = t.s;
    return e;
}

// ---- The session ---------------------------------------------------------------------

// The last step of a sign-in or a renewal: an address to fetch once, whose
// answer sets the service token, maybe after redirections or a page that
// asks the person to confirm something and names the address to go on to.
static esp_err_t fetch_service(conn_t *k, const char *location, tokens_t *t, char *err, size_t err_len)
{
    char *url = strdup(location);
    bool skipped = false;
    esp_err_t e = url ? ESP_OK : ESP_ERR_NO_MEM;
    for (int hop = 0; e == ESP_OK && hop < 5 && !t->service; hop++) {
        req_t r = {.url = url, .device = t->device};
        e = https(k, &r, err, err_len);
        if (e == ESP_OK) {
            char **const from[] = {&r.service, &r.pass_token, &r.c_user, &r.security};
            char **const into[] = {&t->service, &t->pass_token, &t->c_user, &t->security};
            for (int i = 0; i < 4; i++) {
                if (*from[i]) {
                    wipe_free(into[i]);
                    *into[i] = *from[i];
                    *from[i] = NULL;
                }
            }
            char *next = NULL;
            if (!t->service && r.status >= 300 && r.status < 400 && r.location) {
                next = xm_url_join(url, r.location);
            } else if (!t->service && r.status == 200 && !skipped) {
                next = xm_url_skip(url);
                skipped = true;
            }
            if (!t->service && !next) {
                snprintf(err, err_len, "no session in the sign-in's last answer (HTTP %d)", r.status);
                e = ESP_ERR_INVALID_RESPONSE;
            } else if (!t->service) {
                wipe_free(&url);
                url = next;
            }
        }
        req_free(&r);
    }
    wipe_free(&url);
    if (e == ESP_OK && !t->service) {
        snprintf(err, err_len, "the sign-in was redirected too often");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK && !t->security) {
        snprintf(err, err_len, "the sign-in's answers hold no key");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    return e;
}

static void session_over(uint32_t account, const char *why)
{
    lock();
    bool here = !g.stopped && account == g.account;
    g.refused = g.refused || here;
    unlock();
    if (here) {
        ESP_LOGW(TAG, XM_BRAND ": %s; sign in again in the settings", why);
        report(account, KB_ACCOUNT_ERROR, why);
    }
}

// A new session with the pass token, without the person.
static esp_err_t renew(conn_t *k, char *err, size_t err_len)
{
    lock();
    bool refused = g.refused;
    int64_t last = g.renewed_us, now = esp_timer_get_time(); // `last` may lie before the start
    unlock();
    if (refused) {
        snprintf(err, err_len, "the sign-in has expired; sign in again");
        return ESP_ERR_INVALID_STATE;
    }
    if (last && now - last < RENEW_GAP_US) {
        snprintf(err, err_len, "no session, signing in again later");
        return ESP_ERR_INVALID_STATE;
    }
    tokens_t t;
    bool have = tokens_copy(&t);
    wipe_free(&t.service);
    wipe_free(&t.security);
    if (!have) {
        session_over(t.account, "no stored sign-in");
        tokens_free(&t);
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    g.renewed_us = now;
    unlock();
    size_t n = strlen(t.pass_token) + strlen(t.user) + (t.c_user ? strlen(t.c_user) : 0) + 96;
    char *cookie = malloc(n), *text = NULL;
    esp_err_t e = ESP_ERR_NO_MEM;
    if (cookie) {
        snprintf(cookie, n, "userId=%s; passToken=%s; cUserId=%s; deviceId=%s; uLocale=en_GB", t.user, t.pass_token,
                 t.c_user ? t.c_user : "", t.device);
        req_t r = {.url = RENEW_URL, .cookie = cookie, .device = t.device};
        e = get_text(k, &r, ANSWER_MAX, &text, err, err_len);
        req_free(&r);
    } else {
        snprintf(err, err_len, "out of memory");
    }
    wipe_free(&cookie);
    if (e == ESP_OK) {
        xm_login_t in;
        int code;
        if (xm_login_parse(text, &in, &code)) {
            t.security = in.security;
            in.security = NULL;
            if (in.pass_token) {
                wipe_free(&t.pass_token);
                t.pass_token = in.pass_token;
                in.pass_token = NULL;
            }
            e = fetch_service(k, in.location, &t, err, err_len);
            xm_login_free(&in);
        } else if (code > 0) {
            snprintf(err, err_len, "the sign-in has expired (code %d)", code);
            session_over(t.account, err);
            e = ESP_ERR_INVALID_STATE;
        } else {
            snprintf(err, err_len, "unreadable answer to the renewal");
            e = ESP_ERR_INVALID_RESPONSE;
        }
    }
    wipe_free(&text);
    lock();
    bool here = !g.stopped && t.account == g.account;
    if (here && e != ESP_OK) {
        g.renewed_us = esp_timer_get_time() - RENEW_GAP_US + RENEW_RETRY_US;
    } else if (here) {
        tokens_t old = g.t;
        g.t = t;
        t = old;
    }
    unlock();
    if (!here) {
        snprintf(err, err_len, "signed out");
        e = ESP_ERR_INVALID_STATE;
    } else if (e == ESP_OK) {
        tokens_t now_t;
        tokens_copy(&now_t);
        tokens_store(&now_t);
        tokens_free(&now_t);
        ESP_LOGI(TAG, XM_BRAND ": session renewed");
    }
    tokens_free(&t);
    return e;
}

// A signed request to `region`'s server. The elements of the array `list` go
// to `cb`; *answer is the rest.
static esp_err_t call(conn_t *k, const char *region, const char *path, const char *data, const char *list, xm_item_cb cb,
                      void *ctx, cJSON **answer, char *err, size_t err_len)
{
    *answer = NULL;
    if (!kb_core_clock_synced()) {
        snprintf(err, err_len, "the clock is not set yet");
        return ESP_ERR_NOT_FINISHED;
    }
    char url[128];
    if (!xm_region_base(region, url, sizeof(url))) {
        snprintf(err, err_len, "unknown region");
        return ESP_ERR_INVALID_ARG;
    }
    strlcat(url, path, sizeof(url));
    tokens_load();
    lock();
    const uint32_t account = g.account;
    unlock();
    for (int attempt = 0;; attempt++) {
        lock();
        bool here = !g.stopped && g.account == account, have = g.t.service && g.t.security;
        unlock();
        if (!here) {
            snprintf(err, err_len, "signed out");
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t e = have ? ESP_OK : renew(k, err, err_len);
        if (e != ESP_OK) {
            return e;
        }
        tokens_t t;
        tokens_copy(&t);
        uint8_t random[8], key[XM_KEY_LEN];
        esp_fill_random(random, sizeof(random));
        char *body = t.security ? xm_cloud_body(path, data, t.security, random, (uint32_t)(time(NULL) / 60), key) : NULL;
        size_t n = t.service ? 2 * strlen(t.service) + 160 : 0;
        char *cookie = n ? malloc(n) : NULL;
        xm_rx_t *rx = xm_rx_new(key, list, ANSWER_MAX, cb, ctx);
        if (body && cookie && rx) {
            snprintf(cookie, n,
                     "userId=%s; yetAnotherServiceToken=%s; serviceToken=%s; locale=en_GB; timezone=GMT+00:00; "
                     "is_daylight=0; dst_offset=0; channel=MI_APP_STORE",
                     t.user ? t.user : "", t.service, t.service);
            req_t r = {.url = url, .body = body, .cookie = cookie, .device = t.device, .api = true,
                       .data = (void (*)(void *, const char *, size_t))xm_rx_feed, .ctx = rx};
            e = https(k, &r, err, err_len);
            int status = r.status;
            req_free(&r);
            int skipped;
            cJSON *o = xm_rx_end(rx, &skipped);
            rx = NULL;
            if (skipped) {
                ESP_LOGW(TAG, XM_BRAND ": %d entries of %s could not be read", skipped, path);
            }
            if (e == ESP_OK) {
                xm_verdict_t v = status == 401 || status == 403 ? XM_SESSION_OVER : xm_verdict(o, err, err_len);
                if (v == XM_OK && status == 200) {
                    report(account, KB_ACCOUNT_CONNECTED, NULL);
                    *answer = o;
                    o = NULL;
                } else if (v == XM_SESSION_OVER) {
                    if (status == 401 || status == 403) {
                        snprintf(err, err_len, "session over (HTTP %d)", status);
                    }
                    lock();
                    if (g.account == account) {
                        wipe_free(&g.t.service);
                    }
                    unlock();
                    e = ESP_ERR_INVALID_STATE;
                } else {
                    if (status != 200) {
                        snprintf(err, err_len, "HTTP %d", status);
                    }
                    e = ESP_FAIL;
                }
            }
            cJSON_Delete(o);
        } else {
            snprintf(err, err_len, "out of memory");
            e = ESP_ERR_NO_MEM;
        }
        if (rx) {
            cJSON_Delete(xm_rx_end(rx, NULL));
        }
        wipe_free(&cookie);
        wipe_free(&body);
        memset(key, 0, sizeof(key));
        tokens_free(&t);
        if (e != ESP_ERR_INVALID_STATE || attempt) {
            return e;
        }
        ESP_LOGI(TAG, XM_BRAND ": the session is over, renewing it");
    }
}

// ---- The cloud task ------------------------------------------------------------------

static void worker(void *arg)
{
    (void)arg;
    for (;;) {
        bool woke = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WORKER_IDLE_MS)) > 0;
        work_t fn = g.fn;
        if (fn) {
            g.fn = NULL;
            g.result = fn(g.arg);
            if (!g.stack_logged) {
                g.stack_logged = true;
                ESP_LOGI(TAG, XM_BRAND ": cloud task has %u bytes of stack left",
                         (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            xSemaphoreGive(g.done);
        } else if (!woke && xSemaphoreTake(g.gate, 0) == pdTRUE) {
            g.worker = NULL; // idle: no job can be pending while the gate is free
            xSemaphoreGive(g.gate);
            vTaskDelete(NULL);
        }
    }
}

// Whether another job waits for the cloud task.
static bool others_wait(void)
{
    lock();
    bool any = g.waiting > 0;
    unlock();
    return any;
}

// Runs `fn` in the cloud task and waits for it.
static esp_err_t submit(work_t fn, void *arg, uint32_t gate_ms, char *err, size_t err_len)
{
    lock();
    g.waiting++;
    unlock();
    bool mine = xSemaphoreTake(g.gate, pdMS_TO_TICKS(gate_ms)) == pdTRUE;
    lock();
    g.waiting--;
    unlock();
    if (!mine) {
        snprintf(err, err_len, "cloud busy");
        return ESP_ERR_NOT_FINISHED;
    }
    if (!g.worker && xTaskCreate(worker, "xm_cloud", WORKER_STACK, NULL, WORKER_PRIO, &g.worker) != pdPASS) {
        g.worker = NULL;
        xSemaphoreGive(g.gate);
        ESP_LOGE(TAG, XM_BRAND ": no memory for the cloud task");
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    g.arg = arg;
    g.fn = fn;
    xTaskNotifyGive(g.worker);
    xSemaphoreTake(g.done, portMAX_DELAY);
    esp_err_t e = g.result;
    xSemaphoreGive(g.gate);
    return e;
}

// ---- The account ---------------------------------------------------------------------

static esp_err_t link_page(conn_t *k, const char *device, xm_link_t *out, char *err, size_t err_len)
{
    char url[sizeof(LINK_URL) + 24], *text;
    snprintf(url, sizeof(url), "%s%lld", LINK_URL, (long long)time(NULL) * 1000);
    req_t r = {.url = url, .device = device};
    esp_err_t e = get_text(k, &r, ANSWER_MAX, &text, err, err_len);
    if (e == ESP_OK && !xm_link_parse(text, out)) {
        ESP_LOGW(TAG, XM_BRAND ": no sign-in page in the answer (HTTP %d)", r.status);
        snprintf(err, err_len, "no sign-in page in the answer");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    req_free(&r);
    wipe_free(&text);
    return e;
}

esp_err_t xm_cloud_link(cJSON *doc, char *err, size_t err_len)
{
    xm_cloud_init();
    conn_t k = {0};
    xm_link_t link = {0};
    tokens_t t = {0};
    lock();
    strcpy(t.device, g.t.device);
    unlock();
    if (!t.device[0]) {
        new_device_name(t.device);
    }
    esp_err_t e = link_page(&k, t.device, &link, err, err_len);
    conn_close(&k);
    if (e != ESP_OK) {
        return e;
    }
    kb_core_account_link_page(XM_INTEGRATION_ID, link.page, link.valid_s);
    int64_t until = esp_timer_get_time() + link.valid_s * 1000000LL;
    xm_login_t in = {0};
    bool signed_in = false;
    e = KB_ACCOUNT_CODE_EXPIRED;
    snprintf(err, err_len, "nobody signed in in time");
    while (!signed_in && esp_timer_get_time() < until && !kb_core_account_link_stopped(XM_INTEGRATION_ID)) {
        // The service answers once the person has signed in. Until then the
        // request just ends, and the next one asks again.
        int64_t from = esp_timer_get_time();
        char why[64], *text;
        req_t r = {.url = link.poll, .device = t.device, .timeout_ms = LINK_HOLD_MS, .quiet = true};
        esp_err_t got = get_text(&k, &r, ANSWER_MAX, &text, why, sizeof(why));
        req_free(&r);
        if (got == ESP_OK) {
            int code;
            signed_in = xm_login_parse(text, &in, &code);
            if (!signed_in && code > 0) {
                wipe_free(&text);
                ESP_LOGI(TAG, XM_BRAND ": the sign-in page is over (code %d)", code);
                break;
            }
        }
        wipe_free(&text);
        if (!signed_in) {
            conn_close(&k);
            bool quick = esp_timer_get_time() - from < 2000000;
            vTaskDelay(pdMS_TO_TICKS(quick ? 3000 : 200));
        }
    }
    xm_link_free(&link);
    if (signed_in && (!in.user || !in.pass_token)) {
        snprintf(err, err_len, "no account in the sign-in's answer");
        e = ESP_ERR_INVALID_RESPONSE;
    } else if (signed_in && kb_core_account_is_other(XM_INTEGRATION_ID, in.user)) {
        snprintf(err, err_len, "another account");
        e = KB_ACCOUNT_OTHER;
    } else if (signed_in) {
        t.user = in.user;
        t.pass_token = in.pass_token;
        t.security = in.security;
        t.c_user = in.c_user;
        in.user = in.pass_token = in.security = in.c_user = NULL;
        e = fetch_service(&k, in.location, &t, err, err_len);
    }
    conn_close(&k);
    xm_login_free(&in);
    if (kb_core_account_link_stopped(XM_INTEGRATION_ID)) {
        e = ESP_ERR_INVALID_STATE;
    } else if (e == ESP_OK) {
        cJSON_AddStringToObject(doc, "user", t.user);
        // kb_core stores them with the account; they are read again when
        // the session starts.
        cJSON_AddItemToObject(doc, "tokens", tokens_json(&t));
    }
    tokens_free(&t);
    return e;
}

esp_err_t xm_cloud_start(cJSON *doc)
{
    (void)doc;
    xm_cloud_init();
    lock();
    g.stopped = false;
    g.refused = false;
    g.has_doc = g.checked = true;
    g.renewed_us = 0;
    g.reported = KB_ACCOUNT_CONNECTING;
    unlock();
    tokens_load();
    lock();
    bool have = g.t.pass_token != NULL;
    uint32_t account = g.account;
    unlock();
    if (have) {
        // Checked when it is next used, and renewed then.
        report(account, KB_ACCOUNT_CONNECTED, NULL);
    } else {
        // Restored from a backup, which leaves the tokens out.
        session_over(account, "the sign-in is not on this bridge");
    }
    return ESP_OK;
}

void xm_cloud_stop(void)
{
    xm_cloud_init();
    lock();
    g.stopped = true;
    g.has_doc = false;
    g.checked = true;
    g.loaded = false;
    g.reported = KB_ACCOUNT_NONE;
    g.account++;
    tokens_free(&g.t);
    unlock();
    // One being written now is done before the caller erases it.
    xSemaphoreTake(g.storing, portMAX_DELAY);
    xSemaphoreGive(g.storing);
}

// ---- The device lists ------------------------------------------------------------------

// Reading them takes three requests, and one more for every 200 devices of
// each home. Units that wait meanwhile go in between: a command must not
// wait for a list.
typedef struct {
    const char *region;
    uint32_t account;                    // it is all of this one's, or nothing
    xm_device_t *out;
    int max, n, others, dropped;
    enum { LIST_OWN, LIST_HOMES, LIST_HOME, LIST_DONE } step;
    char home[MAX_HOMES][2][24];         // each home's owner and number
    int homes, more_homes;
    int at, page;                        // the home being read
    char start[64];                      // any device's id, a router's is the longest
    char *err;
    size_t err_len;
    xm_device_t d;                       // the one being read
} devices_t;

static void on_device(const cJSON *item, void *ctx)
{
    devices_t *w = ctx;
    if (!xm_device_parse(item, &w->d)) {
        w->others++;
        return;
    }
    for (int i = 0; i < w->n; i++) {
        if (!strcmp(w->out[i].did, w->d.did)) {
            xm_device_merge(&w->out[i], &w->d); // in both lists
            return;
        }
    }
    if (xm_kind_of(w->d.urn, w->d.model) == KB_KIND_UNKNOWN) {
        w->others++;
        return;
    }
    if (w->n == w->max) {
        w->dropped++;
        return;
    }
    w->out[w->n++] = w->d;
}

// Goes into a request as a number.
static bool digits(const char *s)
{
    return s[0] && !s[strspn(s, "0123456789")];
}

static void on_home(const cJSON *item, void *ctx)
{
    devices_t *w = ctx;
    char owner[24], id[24];
    xm_number_text(cJSON_GetObjectItemCaseSensitive(item, "uid"), owner, sizeof(owner));
    xm_number_text(cJSON_GetObjectItemCaseSensitive(item, "id"), id, sizeof(id));
    if (!digits(owner) || !digits(id)) {
        return;
    }
    if (w->homes == MAX_HOMES) {
        w->more_homes++;
        return;
    }
    strcpy(w->home[w->homes][0], owner);
    strcpy(w->home[w->homes++][1], id);
}

static bool is_true(const cJSON *v)
{
    return cJSON_IsTrue(v) || (cJSON_IsNumber(v) && v->valuedouble != 0);
}

// One page of one home.
static esp_err_t home_page(conn_t *k, devices_t *w, char *err, size_t err_len)
{
    char data[320];
    cJSON *o;
    snprintf(data, sizeof(data),
             "{\"home_owner\":%s,\"home_id\":%s,\"limit\":200,\"start_did\":\"%s\",\"get_split_device\":false,"
             "\"support_smart_home\":true,\"get_cariot_device\":true,\"get_third_device\":true}",
             w->home[w->at][0], w->home[w->at][1], w->start);
    esp_err_t e = call(k, w->region, "/v2/home/home_device_list", data, "device_info", on_device, w, &o, err, err_len);
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(o, "result");
    char last[sizeof(w->start)];
    xm_number_text(cJSON_GetObjectItemCaseSensitive(r, "max_did"), last, sizeof(last));
    if (e == ESP_OK && is_true(cJSON_GetObjectItemCaseSensitive(r, "has_more")) && last[0] &&
        strcmp(last, w->start) != 0 && !strpbrk(last, "\"\\") && ++w->page < 10) {
        strcpy(w->start, last);
    } else {
        w->at++;
        w->page = 0;
        w->start[0] = '\0';
    }
    cJSON_Delete(o);
    return e;
}

static esp_err_t devices_step(conn_t *k, devices_t *w)
{
    cJSON *o;
    char why[64];
    esp_err_t e;
    switch (w->step) {
    case LIST_OWN:
        e = call(k, w->region, "/home/device_list",
                 "{\"getVirtualModel\":true,\"getHuamiDevices\":1,\"get_split_device\":false,\"support_smart_home\":true}",
                 "list", on_device, w, &o, w->err, w->err_len);
        cJSON_Delete(o);
        if (e != ESP_OK) {
            w->n = w->others = 0;        // of an answer that broke off
            return e;
        }
        w->step = LIST_HOMES;
        break;
    case LIST_HOMES:
        // That list leaves out devices of homes others share with the
        // account.
        e = call(k, w->region, "/v2/homeroom/gethome_merged",
                 "{\"fg\":true,\"fetch_share\":true,\"fetch_share_dev\":true,\"fetch_cariot\":true,\"limit\":300,\"app_ver\":7,"
                 "\"plat_form\":0}",
                 "homelist,share_home_list", on_home, w, &o, why, sizeof(why));
        cJSON_Delete(o);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, XM_BRAND ": homes not read: %s", why);
        } else if (w->more_homes) {
            ESP_LOGW(TAG, XM_BRAND ": %d more homes than the bridge reads", w->more_homes);
        }
        w->step = LIST_HOME;
        break;
    default:
        if (w->at < w->homes && !w->dropped && home_page(k, w, why, sizeof(why)) != ESP_OK) {
            ESP_LOGW(TAG, XM_BRAND ": a home's devices not read: %s", why);
        }
        break;
    }
    if (w->step == LIST_HOME && (w->at == w->homes || w->dropped)) {
        w->step = LIST_DONE;
    }
    return ESP_OK;
}

static esp_err_t devices_work(void *arg)
{
    devices_t *w = arg;
    conn_t k = {0};
    esp_err_t e = ESP_OK;
    do {
        if (xm_cloud_account() == w->account) {
            e = devices_step(&k, w);
        }
        if (xm_cloud_account() != w->account) {
            snprintf(w->err, w->err_len, "signed out");
            w->n = w->others = 0;
            e = ESP_ERR_INVALID_STATE;
        }
    } while (e == ESP_OK && w->step != LIST_DONE && !others_wait());
    conn_close(&k);
    return e;
}

esp_err_t xm_cloud_devices(const char *region, xm_device_t *out, int max, int *n, int *others, char *err, size_t err_len)
{
    *n = *others = 0;
    devices_t *w = calloc(1, sizeof(*w));
    if (!w) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    w->region = region;
    w->account = xm_cloud_account();
    w->out = out;
    w->max = max;
    w->err = err;
    w->err_len = err_len;
    esp_err_t e = submit(devices_work, w, LIST_GATE_MS, err, err_len);
    while (e == ESP_OK && w->step != LIST_DONE) {
        vTaskDelay(pdMS_TO_TICKS(50));   // the one that waited is to get the gate
        e = submit(devices_work, w, LIST_GATE_MS, err, err_len);
        if (e != ESP_OK && xm_cloud_account() == w->account) {
            ESP_LOGW(TAG, XM_BRAND ": not every home read: %s", err);
            e = ESP_OK;
            break;
        }
    }
    if (w->dropped) {
        ESP_LOGW(TAG, XM_BRAND ": more air devices than the bridge lists (%d)", max);
    }
    *n = w->n;
    *others = w->others;
    memset(w, 0, sizeof(*w));
    free(w);
    return e;
}

// ---- Specifications ---------------------------------------------------------------------

typedef struct {
    const char *urn;
    xm_profile_t *out;
    char *err;
    size_t err_len;
} spec_t;

static esp_err_t spec_work(void *arg)
{
    spec_t *w = arg;
    char url[sizeof(SPEC_URL) + 96], *text;
    // Only what a type is made of goes into the address.
    for (const char *p = w->urn; *p; p++) {
        if (!isalnum((unsigned char)*p) && !strchr(":-_.", *p)) {
            snprintf(w->err, w->err_len, "not a device type");
            return ESP_ERR_INVALID_ARG;
        }
    }
    snprintf(url, sizeof(url), SPEC_URL "%s", w->urn);
    conn_t k = {0};
    req_t r = {.url = url};
    esp_err_t e = get_text(&k, &r, SPEC_MAX, &text, w->err, w->err_len);
    conn_close(&k);
    int status = r.status;
    req_free(&r);
    if (e != ESP_OK) {
        return e;
    }
    cJSON *o = cJSON_Parse(text);
    free(text);
    if (status != 200 || !cJSON_GetObjectItemCaseSensitive(o, "services")) {
        snprintf(w->err, w->err_len, "no specification (HTTP %d)", status);
        // Taken back or never published: another try won't help for now.
        e = status >= 400 && status < 500 ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    } else if (!xm_spec_parse(o, w->urn, w->out)) {
        snprintf(w->err, w->err_len, "nothing to control in the specification");
        e = ESP_ERR_NOT_SUPPORTED;
    }
    cJSON_Delete(o);
    return e;
}

esp_err_t xm_cloud_spec(const char *urn, xm_profile_t *out, char *err, size_t err_len)
{
    if (!urn || !urn[0]) {
        snprintf(err, err_len, "the cloud names no type for it");
        return ESP_ERR_NOT_SUPPORTED;
    }
    spec_t w = {urn, out, err, err_len};
    return submit(spec_work, &w, LIST_GATE_MS, err, err_len);
}

// ---- Properties -----------------------------------------------------------------------

typedef struct {
    const char *region;
    bool set;
    char *data;
    cJSON **result;
    char *err;
    size_t err_len;
} props_t;

static esp_err_t props_work(void *arg)
{
    props_t *w = arg;
    conn_t k = {0};
    cJSON *o;
    esp_err_t e = call(&k, w->region, w->set ? "/miotspec/prop/set" : "/miotspec/prop/get", w->data, NULL, NULL, NULL, &o,
                       w->err, w->err_len);
    conn_close(&k);
    if (e == ESP_OK) {
        *w->result = cJSON_DetachItemFromObjectCaseSensitive(o, "result");
        if (!cJSON_IsArray(*w->result)) {
            cJSON_Delete(*w->result);
            *w->result = NULL;
            snprintf(w->err, w->err_len, "no values in the answer");
            e = ESP_ERR_INVALID_RESPONSE;
        }
    }
    cJSON_Delete(o);
    return e;
}

esp_err_t xm_cloud_props(const char *region, bool set, cJSON *params, cJSON **result, char *err, size_t err_len)
{
    *result = NULL;
    cJSON *o = cJSON_CreateObject();
    if (!o || !params) {
        cJSON_Delete(o);
        cJSON_Delete(params);
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToObject(o, "params", params);
    props_t w = {region, set, cJSON_PrintUnformatted(o), result, err, err_len};
    cJSON_Delete(o);
    if (!w.data) {
        snprintf(err, err_len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = submit(props_work, &w, set ? CMD_GATE_MS : POLL_GATE_MS, err, err_len);
    free(w.data);
    return e;
}
