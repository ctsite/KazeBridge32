// SPDX-License-Identifier: GPL-3.0-or-later
//
// The AIRMON cloud session. See airmon_session.h and
// docs/airmon-protocols.md.
//
// Tasks and locks:
// - The session task signs in, reads the device list and units' state over
//   HTTPS (each request takes a TLS slot and gives it back), and alone
//   creates and destroys the MQTT client. The broker is plain TCP, so the
//   connection keeps no TLS slot.
// - esp-mqtt's own task calls mqtt_event(), which files pushed state into
//   the device table under s_lock and wakes the session task. It runs with
//   the client's API lock held, so nobody may call an esp_mqtt_* function
//   while holding s_lock.
// - Unit tasks (poll, apply) leave requests in the device table and wait,
//   and publish commands through publish(), which holds s_mqtt_lock (never
//   together with s_lock) so the client can't be destroyed under them.
// - s_auth serialises sign-in and token renewal between the session task
//   and the settings' sign-in.

#include "airmon_session.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "airmon_proto.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kb_retry.h"
#include "mqtt_client.h"
#include "sdkconfig.h"

static const char *TAG = "cloud";
static const char *TAG_POLL = "poll";

#define MAX_DEVICES CONFIG_KB_INT_AIRMON_MAX_DEVICES

#define HTTP_TIMEOUT_MS 15000
#define MQTT_CONNECT_TIMEOUT_MS 20000
#define STATUS_WAIT_MS 20000      // a poll waits this long for a REST read
#define STATUS_FRESH_MS 120000    // a pushed status this recent answers a poll without asking
#define REST_REFRESH_MS 600000    // read over REST at least this often (the room temperature comes that way)
#define REST_BACK_MS 60000        // a unit REST calls offline but that still speaks: ask again this often
#define STATUS_STALE_MS 300000    // a failed read is forgiven while the last status is this recent
#define PUSH_WAIT_MS 5000         // after a command, wait this long for the unit's new state
#define MESSAGE_GAP_MS 300        // between the messages of one change
#define FIRST_CONNECT_WAIT_MS 20000 // a poll waits this long for a session still signing in
#define LIST_FRESH_MS 30000       // discovery reuses a list this recent
#define IDLE_CLOSE_MS 60000       // no unit and no list wanted for this long: close
#define STABLE_MS 60000           // a connection that lasted this long dropped for an ordinary reason
#define BACKOFF_FIRST_S 30
#define BACKOFF_MAX_S 600
#define TOKEN_MARGIN_S 600        // renew the access token this long before it expires
#define PROFILE_RETRY_MS 300000   // a profile that could not be read is tried again after this
#define TOKEN_KEEP_MS 300000      // a token this young is not dropped for one refusal
#define RX_MAX 8192               // largest MQTT message accepted
#define LIST_MAX_REPLY 32768
#define REPLY_MAX 8192

#define EV_WAKE BIT0
#define EV_STOP BIT1
#define EV_MQTT_UP BIT2
#define EV_MQTT_DOWN BIT3
#define EV_PUSH BIT4

typedef struct {
    char mac[AM_MAC_LEN];     // as the cloud writes it
    char local[AM_LOCAL_ID_MAX + 1];
    int64_t id;               // the device id, 0 until known
    char name[64];
    char model[32];
    char firmware[24];
    int online;               // 1, 0, -1 unknown
    bool listed;              // in the last device list
    cJSON *status;            // every status key seen, latest values; NULL until a status came
    float room;               // NAN when unknown
    int64_t st_ms;            // uptime of the last status (push or REST)
    int64_t rest_ms;          // uptime of the last REST read
    uint32_t st_seq;
    kb_unit_t *unit;          // the open unit, or NULL
    bool subscribed;          // on the current MQTT connection
    bool acl_refreshed;       // the token was renewed once because it didn't list this unit
    bool acl_warned;
    bool get_wanted;          // a REST read asked for
    uint32_t get_seq;         // bumped when a REST read ends, read or not
    bool get_ok;
    char get_err[40];
    bool poll_waiting;        // a poll waits for a status and reports it itself
    bool push_pending;        // pushed state the session task asks kb_core to poll for
    bool info_pending;        // model and firmware to hand to kb_core
    bool keys_logged;
    char energy[16];          // energySaving as last logged
    char powerful[16];        // powerfulMode as last logged
    char mode3d[8];           // mode3DAuto as last logged
    int64_t ctl_ms;           // uptime of the last command sent
} am_dev_t;

typedef struct {
    TaskHandle_t task;
    EventGroupHandle_t ev;
    SemaphoreHandle_t done;
    volatile bool stop;       // set under s_lock
    bool running;             // the session task exists (s_lock)
    bool failed;              // the last attempt failed; cleared once signed in (s_lock)
    bool authed;              // a token and the profile are in hand (s_lock)
    bool mqtt_up;             // MQTT connected (s_lock)
    bool stack_logged;
    bool mqtt_stack_logged;   // (MQTT task)
    esp_mqtt_client_handle_t mqtt; // this session's client (s_mqtt_lock)
    int64_t mqtt_up_ms;
    int64_t mqtt_token_iat;   // claims of the token the connection logged in with
    int64_t mqtt_token_exp;
    int refused;              // CONNACK refusal code (MQTT task)
    // Reassembly of messages longer than the client's buffer (MQTT task).
    char *rx;
    int rx_total;
    int rx_len;
    bool rx_drop;
    int rx_topic_len;
    char rx_topic[AM_TOPIC_LEN];
} am_session_t;

struct am_unit {
    kb_unit_t *unit;
    char mac[AM_MAC_LEN];
};

static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_lock;      // devices, s_sess, session fields shared with the MQTT task
static SemaphoreHandle_t s_auth;      // the login and tokens
static SemaphoreHandle_t s_mqtt_lock; // s_mqtt

// s_lock
static am_dev_t *s_devs;
static int s_n_devs;
static am_session_t *s_sess;
static int s_units_open;
static bool s_list_wanted;    // discovery waits for a fresh list
static uint32_t s_list_seq;   // bumped when a list read ends
static int64_t s_list_ms;
static bool s_rejected;       // the password was refused: no task until the next sign-in
static int64_t s_user_id;     // the profile id, for commands
static char s_state_err[KB_ERR_LEN];

// s_auth
static char *s_user;
static char *s_pass;
static char *s_access;
static char *s_refresh;
static int64_t s_iat;         // the access token's issue time, Unix seconds; 0 unknown
static int64_t s_exp;         // its expiry; 0 unknown
static int64_t s_uid;         // the profile id, 0 until read
static int64_t s_profile_ms;  // uptime of the last profile read
static int64_t s_token_ms;    // uptime the access token came
static int64_t s_auth_retry_ms; // no renewal or sign-in before this uptime
static uint32_t s_auth_backoff_s;
static char s_email[96];
static bool s_login_rejected;

// s_mqtt_lock
static esp_mqtt_client_handle_t s_mqtt;

// ---- Helpers ----------------------------------------------------------------

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void lock(void)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_lock);
}

static char *str_dup(const char *s)
{
    return s ? strdup(s) : NULL;
}

// Free a string that held a secret.
static void wipe_free(char *s)
{
    if (s) {
        memset(s, 0, strlen(s));
        free(s);
    }
}

static uint32_t next_backoff(uint32_t s)
{
    return s ? (s * 2 > BACKOFF_MAX_S ? BACKOFF_MAX_S : s * 2) : BACKOFF_FIRST_S;
}

static bool ensure_locks(void)
{
    if (s_lock && s_auth && s_mqtt_lock) {
        return true;
    }
    SemaphoreHandle_t a = xSemaphoreCreateMutex();
    SemaphoreHandle_t b = xSemaphoreCreateMutex();
    SemaphoreHandle_t c = xSemaphoreCreateMutex();
    bool used = false;
    if (a && b && c) {
        taskENTER_CRITICAL(&s_init_mux);
        if (!s_lock) {
            s_lock = a;
            s_auth = b;
            s_mqtt_lock = c;
            used = true;
        }
        taskEXIT_CRITICAL(&s_init_mux);
    }
    if (!used) {
        if (a) {
            vSemaphoreDelete(a);
        }
        if (b) {
            vSemaphoreDelete(b);
        }
        if (c) {
            vSemaphoreDelete(c);
        }
    }
    return s_lock != NULL;
}

static void set_state(kb_account_state_t state, const char *err)
{
    lock();
    snprintf(s_state_err, sizeof(s_state_err), "%s", err ? err : "");
    unlock();
    kb_core_account_set_state(AM_INTEGRATION_ID, state, err);
}

static void session_task(void *arg);

// From the session task: a session being stopped no longer speaks for the
// account, which may already be signed out or signed in again.
static void task_state(am_session_t *S, kb_account_state_t state, const char *err)
{
    if (!S->stop) {
        set_state(state, err);
    }
}

// Whether the session has work: units to serve or a device list to read.
// s_lock held.
static bool needed_locked(void)
{
    return s_units_open > 0 || s_list_wanted;
}

// The session task runs only while there is work, so an account without
// units holds no task, no stack and no connection; it starts here, once the
// first unit opens (after the network is up) or discovery wants the list.
// s_lock held.
static void wake_locked(void)
{
    am_session_t *S = s_sess;
    if (!S) {
        return;
    }
    if (!S->running && !S->stop && !s_rejected && needed_locked()) {
        if (xTaskCreate(session_task, "kb_airmon", CONFIG_KB_INT_AIRMON_SESSION_STACK, S, 4, &S->task) == pdPASS) {
            S->running = true;
        } else {
            ESP_LOGE(TAG, "AIRMON: no memory for the session task");
        }
    }
    xEventGroupSetBits(S->ev, EV_WAKE);
}

static void wake(void)
{
    // The event group outlives every s_sess reader.
    if (s_sess) {
        xEventGroupSetBits(s_sess->ev, EV_WAKE);
    }
}

// ---- Device table (s_lock) ----------------------------------------------------

static am_dev_t *dev_find(const char *mac)
{
    for (int i = 0; i < s_n_devs; i++) {
        if (!strcmp(s_devs[i].mac, mac)) {
            return &s_devs[i];
        }
    }
    return NULL;
}

// Pointers into the table are valid only while s_lock is held.
static am_dev_t *dev_add(const char *mac)
{
    am_dev_t *d = dev_find(mac);
    if (d || s_n_devs >= MAX_DEVICES || !mac[0] || strlen(mac) >= AM_MAC_LEN) {
        return d;
    }
    am_dev_t *n = realloc(s_devs, (size_t)(s_n_devs + 1) * sizeof(*n));
    if (!n) {
        return NULL;
    }
    s_devs = n;
    d = &s_devs[s_n_devs++];
    memset(d, 0, sizeof(*d));
    strcpy(d->mac, mac);
    am_local_id(mac, d->local);
    d->online = -1;
    d->room = NAN;
    return d;
}

// Drop devices that neither the list nor a unit needs.
static void devs_prune(void)
{
    int w = 0;
    for (int r = 0; r < s_n_devs; r++) {
        if (s_devs[r].listed || s_devs[r].unit) {
            if (w != r) {
                s_devs[w] = s_devs[r];
            }
            w++;
        } else {
            cJSON_Delete(s_devs[r].status);
        }
    }
    s_n_devs = w;
    if (!w) {
        free(s_devs);
        s_devs = NULL;
    }
}

static const char *dev_label(const am_dev_t *d)
{
    return d->unit ? kb_unit_id(d->unit) : d->local;
}

// A device's details from the list or a REST read (s_lock held).
static void dev_details(am_dev_t *d, const am_device_t *x)
{
    if (x->id && x->id != d->id) {
        d->id = x->id;
    }
    if (x->name[0]) {
        snprintf(d->name, sizeof(d->name), "%s", x->name);
    }
    if ((x->model[0] && strcmp(x->model, d->model)) || (x->firmware[0] && strcmp(x->firmware, d->firmware))) {
        if (x->model[0]) {
            snprintf(d->model, sizeof(d->model), "%s", x->model);
        }
        if (x->firmware[0]) {
            snprintf(d->firmware, sizeof(d->firmware), "%s", x->firmware);
        }
        d->info_pending = true;
    }
    if (x->online >= 0 && x->online != d->online) {
        if (d->online >= 0) {
            ESP_LOGI(TAG, "AIRMON: %s is %s", dev_label(d), x->online ? "online" : "offline");
        }
        d->online = x->online;
    }
}

// Take a status (push or REST) into the table: `st` is consumed. Logs what
// testers need to report: the keys of the first status, and the special
// modes' raw values whenever they change. s_lock held.
static void dev_status(am_dev_t *d, cJSON *st, float room)
{
    if (!d->status) {
        d->status = st;
    } else {
        am_status_merge(d->status, st);
        cJSON_Delete(st);
    }
    if (!isnan(room)) {
        d->room = room;
    }
    d->st_ms = now_ms();
    d->st_seq++;
    if (!d->keys_logged) {
        d->keys_logged = true;
        char keys[200];
        am_status_keys(d->status, keys, sizeof(keys));
        ESP_LOGI(TAG, "AIRMON: %s status keys: %s", dev_label(d), keys);
    }
    const char *es = am_status_str(d->status, "energySaving");
    const char *pm = am_status_str(d->status, "powerfulMode");
    const char *m3 = am_status_str(d->status, "mode3DAuto");
    if ((es && strcmp(es, d->energy)) || (pm && strcmp(pm, d->powerful)) || (m3 && strcmp(m3, d->mode3d))) {
        snprintf(d->energy, sizeof(d->energy), "%s", es ? es : "");
        snprintf(d->powerful, sizeof(d->powerful), "%s", pm ? pm : "");
        snprintf(d->mode3d, sizeof(d->mode3d), "%s", m3 ? m3 : "");
        ESP_LOGI(TAG, "AIRMON: %s energySaving \"%s\", powerfulMode \"%s\", mode3DAuto \"%s\"", dev_label(d),
                 d->energy, d->powerful, d->mode3d);
    }
}

// ---- HTTPS ----------------------------------------------------------------------

// One request to the REST host, holding a TLS slot for its duration.
// `bearer` is the access token or NULL. *resp is malloc'd text (also on
// HTTP errors); ESP_OK means an answer came, whatever its status.
static esp_err_t https_call(esp_http_client_method_t method, const char *path, const char *body, const char *bearer,
                            size_t max_resp, int *status, char **resp)
{
    *status = 0;
    *resp = NULL;
    char url[160];
    if (snprintf(url, sizeof(url), "https://" AM_API_HOST "%s", path) >= (int)sizeof(url)) {
        return ESP_ERR_INVALID_ARG;
    }
    char *auth = NULL;
    if (bearer) {
        size_t n = strlen(bearer) + 8;
        auth = malloc(n);
        if (!auth) {
            return ESP_ERR_NO_MEM;
        }
        snprintf(auth, n, "Bearer %s", bearer);
    }
    if (!kb_core_tls_acquire(30000)) {
        wipe_free(auth);
        return ESP_ERR_TIMEOUT;
    }
    // One header line must fit the transmit buffer whole, and the token
    // carries a claim per unit.
    int tx = auth ? (int)strlen(auth) + 512 : 1024;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = method,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 1024,
        .buffer_size_tx = tx > 1024 ? tx : 1024,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t err = c ? ESP_OK : ESP_ERR_NO_MEM;
    if (c) {
        esp_http_client_set_header(c, "Accept", "application/json");
        if (body) {
            esp_http_client_set_header(c, "Content-Type", "application/json; charset=utf-8");
        }
        if (auth) {
            esp_http_client_set_header(c, "Authorization", auth);
        }
        int len = body ? (int)strlen(body) : 0;
        err = esp_http_client_open(c, len);
        int sent = 0;
        while (err == ESP_OK && sent < len) {
            int n = esp_http_client_write(c, body + sent, len - sent);
            if (n <= 0) {
                err = ESP_FAIL;
            } else {
                sent += n;
            }
        }
    }
    int64_t clen = err == ESP_OK ? esp_http_client_fetch_headers(c) : -1;
    if (err == ESP_OK && clen < 0) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && clen > (int64_t)max_resp) {
        err = ESP_ERR_INVALID_SIZE;
    }
    char *buf = NULL;
    size_t got = 0, cap = clen > 0 ? (size_t)clen + 1 : 1024;
    if (err == ESP_OK) {
        buf = malloc(cap);
        err = buf ? ESP_OK : ESP_ERR_NO_MEM;
    }
    while (err == ESP_OK) {
        if (clen > 0 && got >= (size_t)clen) {
            break;
        }
        if (got + 1 >= cap) {
            // Chunked replies come without a length: grow up to the limit.
            if (cap > max_resp) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            size_t ncap = cap * 2 > max_resp + 1 ? max_resp + 1 : cap * 2;
            char *nb = realloc(buf, ncap);
            if (!nb) {
                err = ESP_ERR_NO_MEM;
                break;
            }
            buf = nb;
            cap = ncap;
        }
        int n = esp_http_client_read(c, buf + got, (int)(cap - 1 - got));
        if (n < 0) {
            err = ESP_FAIL;
        } else if (n == 0) {
            break;
        } else {
            got += (size_t)n;
        }
    }
    if (err == ESP_OK) {
        *status = esp_http_client_get_status_code(c);
        buf[got] = '\0';
        *resp = buf;
    } else {
        free(buf);
    }
    if (c) {
        esp_http_client_cleanup(c);
    }
    kb_core_tls_release();
    wipe_free(auth);
    const char *verb = method == HTTP_METHOD_POST ? "POST" : "GET";
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "AIRMON: %s %s: HTTP %d", verb, path, *status);
    } else {
        ESP_LOGW(TAG, "AIRMON: %s %s: %s", verb, path, esp_err_to_name(err));
    }
    return err;
}

// A refusal of the login itself, as opposed to the service being unwell.
static bool login_refused(int status)
{
    return status >= 400 && status < 500 && status != 408 && status != 429;
}

// ---- Tokens (s_auth) -------------------------------------------------------------

// Keep only what a later start needs: the refresh token, with the user it
// belongs to. Access tokens are fetched again.
static void save_tokens(const char *user, const char *refresh)
{
    cJSON *doc = cJSON_CreateObject();
    if (!doc) {
        return;
    }
    cJSON_AddStringToObject(doc, "user", user ? user : "");
    if (refresh) {
        cJSON_AddStringToObject(doc, "refresh_token", refresh);
    }
    if (kb_core_account_tokens_save(AM_INTEGRATION_ID, doc) != ESP_OK) {
        ESP_LOGW(TAG, "AIRMON: could not store the sign-in token");
    }
    cJSON_Delete(doc);
}

static void auth_clear_locked(void)
{
    wipe_free(s_user);
    wipe_free(s_pass);
    wipe_free(s_access);
    wipe_free(s_refresh);
    s_user = s_pass = s_access = s_refresh = NULL;
    s_iat = s_exp = 0;
    s_uid = 0;
    s_profile_ms = 0;
    s_token_ms = 0;
    s_auth_retry_ms = 0;
    s_auth_backoff_s = 0;
    memset(s_email, 0, sizeof(s_email));
    s_login_rejected = false;
}

// How long before its expiry a token is renewed: ten minutes, or a fifth
// of its lifetime when that is shorter.
static int64_t token_margin(int64_t iat, int64_t exp)
{
    int64_t m = TOKEN_MARGIN_S;
    if (iat > 0 && exp > iat && (exp - iat) / 5 < m) {
        m = (exp - iat) / 5;
    }
    return m;
}

// Whether a token with these claims is due for renewal. A token without
// an expiry is used until the service refuses it.
static bool token_expiring(int64_t iat, int64_t exp)
{
    if (!exp || !kb_core_clock_synced()) {
        return false;
    }
    return (int64_t)time(NULL) >= exp - token_margin(iat, exp);
}

static bool token_fresh_locked(void)
{
    return s_access && !token_expiring(s_iat, s_exp);
}

// Take a reply to POST /v1/users/auth. ESP_OK with new tokens stored.
static esp_err_t take_tokens(const char *resp, char *err, size_t len)
{
    char *access, *refresh;
    if (!am_parse_tokens(resp, &access, &refresh)) {
        snprintf(err, len, "no token in the sign-in reply");
        return ESP_FAIL;
    }
    wipe_free(s_access);
    s_access = access;
    s_token_ms = now_ms();
    am_jwt_times(access, &s_iat, &s_exp);
    if (s_exp && s_iat && s_exp > s_iat) {
        ESP_LOGI(TAG, "AIRMON: access token valid for %" PRId64 " s", s_exp - s_iat);
    }
    if (refresh && (!s_refresh || strcmp(refresh, s_refresh))) {
        wipe_free(s_refresh);
        s_refresh = refresh;
        save_tokens(s_user, s_refresh);
    } else {
        wipe_free(refresh);
    }
    return ESP_OK;
}

// POST /v1/users/auth with a body; *resp as https_call gives it.
static esp_err_t post_auth(char *b, int *status, char **resp, char *err, size_t len)
{
    *resp = NULL;
    esp_err_t e = b ? https_call(HTTP_METHOD_POST, AM_PATH_AUTH, b, NULL, REPLY_MAX, status, resp) : ESP_ERR_NO_MEM;
    wipe_free(b);
    if (e != ESP_OK) {
        snprintf(err, len, "sign-in service not reachable (%s)", esp_err_to_name(e));
    }
    return e;
}

// Get a new access token. Renews with the refresh token, and signs in
// with the password only when that is refused, so reconnects don't hammer
// the service with password logins. ESP_ERR_INVALID_ARG: the login is
// rejected.
static esp_err_t auth_renew_locked(char *err, size_t len)
{
    int status;
    char *resp;
    if (s_refresh) {
        esp_err_t e = post_auth(am_refresh_body(s_refresh), &status, &resp, err, len);
        if (e != ESP_OK) {
            return e;
        }
        if (status == 200) {
            e = take_tokens(resp, err, len);
            wipe_free(resp);
            return e;
        }
        wipe_free(resp);
        if (!login_refused(status)) {
            snprintf(err, len, "token renewal failed (HTTP %d)", status);
            return ESP_FAIL;
        }
        ESP_LOGI(TAG, "AIRMON: the stored sign-in expired (HTTP %d); signing in with the password", status);
        wipe_free(s_refresh);
        s_refresh = NULL;
    }
    if (!s_user || !s_user[0] || !s_pass) {
        snprintf(err, len, "not signed in");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_login_rejected) {
        // Never sent again before the next sign-in: that only locks the account.
        snprintf(err, len, "email or password rejected");
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = post_auth(am_auth_body(s_user, s_pass), &status, &resp, err, len);
    if (e != ESP_OK) {
        return e;
    }
    if (login_refused(status)) {
        s_login_rejected = true;
        snprintf(err, len, "email or password rejected (HTTP %d)", status);
        e = ESP_ERR_INVALID_ARG;
    } else if (status != 200) {
        snprintf(err, len, "sign-in failed (HTTP %d)", status);
        e = ESP_FAIL;
    } else {
        e = take_tokens(resp, err, len);
    }
    wipe_free(resp);
    return e;
}

// Make sure there's an access token good for a while; `force` renews even
// a fresh one. Pauses after every failure (30 s, doubling up to 10
// minutes): polls of every unit come here, and must not turn a failing
// sign-in into one a minute per unit.
static esp_err_t auth_token_locked(bool force, char *err, size_t len)
{
    if (!force && token_fresh_locked()) {
        return ESP_OK;
    }
    int64_t now = now_ms();
    if (s_auth_retry_ms && now < s_auth_retry_ms) {
        if (token_fresh_locked()) {
            return ESP_OK; // a forced renewal waits; the token still serves
        }
        if (s_login_rejected) {
            snprintf(err, len, "email or password rejected");
            return ESP_ERR_INVALID_ARG;
        }
        snprintf(err, len, "sign-in paused for %d s after a failure", (int)((s_auth_retry_ms - now + 999) / 1000));
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t e = auth_renew_locked(err, len);
    if (e == ESP_OK) {
        s_auth_retry_ms = 0;
        s_auth_backoff_s = 0;
    } else {
        s_auth_backoff_s = next_backoff(s_auth_backoff_s);
        s_auth_retry_ms = now_ms() + (int64_t)s_auth_backoff_s * 1000;
    }
    return e;
}

// The profile's id (commands carry it) and email (the broker's user name),
// read once per session. A profile that can't be read leaves commands
// waiting, not the session: it is tried again every few minutes.
static esp_err_t auth_profile_locked(char *err, size_t len)
{
    if (s_uid || (s_profile_ms && now_ms() - s_profile_ms < PROFILE_RETRY_MS)) {
        return ESP_OK;
    }
    s_profile_ms = now_ms();
    int status;
    char *resp;
    esp_err_t e = https_call(HTTP_METHOD_GET, AM_PATH_PROFILE, NULL, s_access, REPLY_MAX, &status, &resp);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "AIRMON: profile not read (%s)", esp_err_to_name(e));
        return ESP_OK;
    }
    int64_t id = 0;
    char email[sizeof(s_email)];
    bool ok = status == 200 && am_parse_profile(resp, &id, email, sizeof(email));
    wipe_free(resp);
    if (status == 401 && now_ms() - s_token_ms >= TOKEN_KEEP_MS) {
        // The token was refused: renew it next time.
        wipe_free(s_access);
        s_access = NULL;
        s_profile_ms = 0;
        snprintf(err, len, "token refused (HTTP 401)");
        return ESP_FAIL;
    }
    if (!ok) {
        ESP_LOGW(TAG, "AIRMON: profile not read (%s %d); commands wait for it",
                 status == 200 ? "no id in the reply, HTTP" : "HTTP", status);
        return ESP_OK;
    }
    s_uid = id;
    snprintf(s_email, sizeof(s_email), "%s", email);
    return ESP_OK;
}

// Copies of the token (wipe_free it), the broker's user name and the
// token's claims, renewing as needed. Session task only.
static esp_err_t auth_tokens(bool force, char **token, char *email, size_t email_len, int64_t *iat, int64_t *exp,
                             char *err, size_t len)
{
    *token = NULL;
    if (xSemaphoreTake(s_auth, pdMS_TO_TICKS(4 * HTTP_TIMEOUT_MS)) != pdTRUE) {
        snprintf(err, len, "sign-in busy");
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t e = auth_token_locked(force, err, len);
    if (e == ESP_OK) {
        e = auth_profile_locked(err, len);
    }
    int64_t uid = s_uid;
    if (e == ESP_OK) {
        *token = str_dup(s_access);
        if (email) {
            // The profile's email; the sign-in one stands in until it is read.
            snprintf(email, email_len, "%s", s_email[0] ? s_email : (s_user ? s_user : ""));
        }
        if (iat) {
            *iat = s_iat;
        }
        if (exp) {
            *exp = s_exp;
        }
        if (!*token) {
            snprintf(err, len, "out of memory");
            e = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(s_auth);
    if (uid) {
        lock();
        s_user_id = uid;
        unlock();
    }
    return e;
}

// The service refused the token: fetch a new one next time, unless it is
// only minutes old (a refusal that a new token wouldn't cure must not
// renew it at every poll). Returns whether it was dropped.
static bool auth_invalidate(void)
{
    xSemaphoreTake(s_auth, portMAX_DELAY);
    bool drop = s_access && now_ms() - s_token_ms >= TOKEN_KEEP_MS;
    if (drop) {
        wipe_free(s_access);
        s_access = NULL;
    }
    xSemaphoreGive(s_auth);
    return drop;
}

// Whether the current token lets the broker serve this MAC: its ACL lists
// it, or it carries no ACL to tell.
static bool token_covers(const char *mac)
{
    xSemaphoreTake(s_auth, portMAX_DELAY);
    bool ok = s_access && (!am_jwt_has_acl(s_access) || am_jwt_acl_covers(s_access, mac));
    xSemaphoreGive(s_auth);
    return ok;
}

// GET with the access token, renewing it once when refused.
static esp_err_t rest_get(const char *path, size_t max, int *status, char **resp, char *err, size_t len)
{
    *status = 0;
    *resp = NULL;
    for (int attempt = 0; attempt < 2; attempt++) {
        char *token;
        esp_err_t e = auth_tokens(false, &token, NULL, 0, NULL, NULL, err, len);
        if (e != ESP_OK) {
            return e;
        }
        e = https_call(HTTP_METHOD_GET, path, NULL, token, max, status, resp);
        wipe_free(token);
        if (e != ESP_OK) {
            snprintf(err, len, "%s", esp_err_to_name(e));
            return e;
        }
        if (*status != 401 || attempt || !auth_invalidate()) {
            return ESP_OK;
        }
        free(*resp);
        *resp = NULL;
    }
    return ESP_OK;
}

// ---- REST reads (session task) -------------------------------------------------

// GET /v1/devices into the table. ESP_ERR_INVALID_ARG when the login is
// rejected; other failures end the list read without a list.
static esp_err_t fetch_list(char *err, size_t len)
{
    int status;
    char *resp;
    esp_err_t e = rest_get(AM_PATH_DEVICES, LIST_MAX_REPLY, &status, &resp, err, len);
    am_device_t *l = NULL;
    int n = -1;
    if (e == ESP_OK && status == 200) {
        l = calloc(MAX_DEVICES, sizeof(*l));
        n = l ? am_parse_devices(resp, l, MAX_DEVICES) : -1;
    } else if (e == ESP_OK && am_devices_none(status, resp)) {
        ESP_LOGI(TAG, "AIRMON: HTTP 504 with no body, which the service answers for an account without devices");
        n = 0;
    }
    free(resp);
    lock();
    if (n >= 0) {
        for (int i = 0; i < s_n_devs; i++) {
            s_devs[i].listed = false;
        }
        for (int j = 0; j < n; j++) {
            am_dev_t *d = dev_add(l[j].mac);
            if (d) {
                d->listed = true;
                dev_details(d, &l[j]);
            }
        }
        devs_prune();
        s_list_ms = now_ms();
    }
    s_list_wanted = false;
    s_list_seq++;
    unlock();
    free(l);
    if (n >= 0) {
        ESP_LOGI(TAG, "AIRMON: %d device(s) on the account", n);
    } else if (e == ESP_OK) {
        ESP_LOGW(TAG, "AIRMON: device list not readable (HTTP %d)", status);
    } else {
        ESP_LOGW(TAG, "AIRMON: device list not read: %s", err);
    }
    return e == ESP_ERR_INVALID_ARG ? e : ESP_OK;
}

// GET /v1/devices/mac/<mac> for one device.
static esp_err_t fetch_status(const char *mac, char *err, size_t len)
{
    char path[sizeof(AM_PATH_DEVICE_MAC) + AM_MAC_LEN];
    snprintf(path, sizeof(path), AM_PATH_DEVICE_MAC "%s", mac);
    int status;
    char *resp;
    esp_err_t e = rest_get(path, REPLY_MAX, &status, &resp, err, len);
    am_device_t x;
    cJSON *st = NULL;
    float room = NAN;
    bool ok = e == ESP_OK && status == 200 && am_parse_full(resp, &x, &st, &room);
    free(resp);
    lock();
    am_dev_t *d = dev_find(mac);
    if (d) {
        if (ok) {
            dev_details(d, &x);
            dev_status(d, st, room);
            st = NULL;
            d->rest_ms = d->st_ms;
            if (d->unit && !d->poll_waiting) {
                d->push_pending = true;
            }
        } else if (e == ESP_OK && status == 404) {
            snprintf(d->get_err, sizeof(d->get_err), "Not on the AIRMON account");
        } else if (e == ESP_OK) {
            snprintf(d->get_err, sizeof(d->get_err), status == 200 ? "Unreadable status" : "HTTP %d", status);
        } else {
            snprintf(d->get_err, sizeof(d->get_err), "%.39s", err);
        }
        d->get_ok = ok;
        d->get_seq++;
    }
    unlock();
    cJSON_Delete(st);
    return e == ESP_ERR_INVALID_ARG ? e : ESP_OK;
}

// ---- MQTT ------------------------------------------------------------------------

static bool publish(const char *topic, const char *payload)
{
    int id = -1;
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt) {
        // Queued and sent by the client's task. QoS 0 as far as known.
        id = esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 0, 0, true);
    }
    xSemaphoreGive(s_mqtt_lock);
    return id >= 0;
}

// A complete message from the broker (MQTT task).
static void handle_message(am_session_t *S, const char *topic, int topic_len, const char *data, int len)
{
    char mac[AM_MAC_LEN];
    if (!am_topic_status_mac(topic, (size_t)topic_len, mac, sizeof(mac))) {
        return;
    }
    float room;
    int online;
    cJSON *st = am_parse_push(data, (size_t)len, &room, &online);
    if (!st) {
        ESP_LOGW(TAG, "AIRMON: unreadable status message (%d bytes)", len);
        return;
    }
    bool push = false;
    lock();
    am_dev_t *d = dev_find(mac);
    if (d) {
        if (online >= 0) {
            am_device_t x = {.online = online};
            dev_details(d, &x);
        } else if (d->online == 0 && now_ms() - d->rest_ms >= REST_BACK_MS) {
            // The unit speaks, but only REST says whether it is back online.
            d->get_wanted = true;
        }
        dev_status(d, st, room);
        st = NULL;
        if (d->unit && !d->poll_waiting) {
            d->push_pending = true;
            push = true;
        }
    }
    unlock();
    cJSON_Delete(st);
    if (push) {
        xEventGroupSetBits(S->ev, EV_PUSH);
    }
    if (!S->mqtt_stack_logged) {
        // A status is the deepest this task goes; report the margin once,
        // to size CONFIG_KB_INT_AIRMON_MQTT_STACK.
        S->mqtt_stack_logged = true;
        ESP_LOGI(TAG, "AIRMON: MQTT task stack %u bytes unused", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
}

static void on_data(am_session_t *S, esp_mqtt_event_handle_t e)
{
    if (e->current_data_offset == 0) {
        // First (or only) part: it carries the topic.
        free(S->rx);
        S->rx = NULL;
        S->rx_drop = e->topic_len <= 0 || e->topic_len >= (int)sizeof(S->rx_topic) || e->total_data_len < 0 ||
                     e->total_data_len > RX_MAX;
        if (S->rx_drop) {
            return;
        }
        memcpy(S->rx_topic, e->topic, (size_t)e->topic_len);
        S->rx_topic_len = e->topic_len;
        if (e->data_len >= e->total_data_len) {
            handle_message(S, S->rx_topic, S->rx_topic_len, e->data, e->total_data_len);
            return;
        }
        S->rx = malloc((size_t)e->total_data_len);
        S->rx_total = e->total_data_len;
        S->rx_len = 0;
        if (!S->rx) {
            S->rx_drop = true;
            return;
        }
    }
    if (S->rx_drop || !S->rx || e->current_data_offset != S->rx_len ||
        e->current_data_offset + e->data_len > S->rx_total) {
        return;
    }
    memcpy(S->rx + S->rx_len, e->data, (size_t)e->data_len);
    S->rx_len += e->data_len;
    if (S->rx_len == S->rx_total) {
        handle_message(S, S->rx_topic, S->rx_topic_len, S->rx, S->rx_len);
        free(S->rx);
        S->rx = NULL;
    }
}

static void mqtt_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    am_session_t *S = arg;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        lock();
        S->mqtt_up = true;
        unlock();
        xEventGroupSetBits(S->ev, EV_MQTT_UP);
        break;
    case MQTT_EVENT_DISCONNECTED:
        lock();
        S->mqtt_up = false;
        unlock();
        xEventGroupSetBits(S->ev, EV_MQTT_DOWN);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        // A SUBACK return code of 0x80 or more is a refusal.
        if (e->data_len > 0 && (uint8_t)e->data[0] >= 0x80) {
            ESP_LOGW(TAG, "AIRMON: the broker refused a subscription (message %d)", e->msg_id);
        }
        break;
    case MQTT_EVENT_ERROR:
        if (e->error_handle && e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            S->refused = (int)e->error_handle->connect_return_code;
        }
        break;
    case MQTT_EVENT_DATA:
        on_data(S, e);
        break;
    default:
        break;
    }
}

static void mqtt_teardown(am_session_t *S)
{
    lock();
    S->mqtt_up = false;
    for (int i = 0; i < s_n_devs; i++) {
        s_devs[i].subscribed = false;
    }
    unlock();
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    // Its own client only: a session that outlived its stop must not take
    // down the client of the session that replaced it.
    esp_mqtt_client_handle_t c = S->mqtt;
    S->mqtt = NULL;
    if (s_mqtt == c) {
        s_mqtt = NULL;
    }
    xSemaphoreGive(s_mqtt_lock);
    if (c) {
        // Stops the client's task; no event arrives after this.
        esp_mqtt_client_destroy(c);
        lock();
        S->mqtt_up = false; // in case it connected while going
        unlock();
    }
    free(S->rx);
    S->rx = NULL;
}

// Renew the token when it doesn't list every open unit, once per unit:
// the broker's ACL comes from it.
static esp_err_t check_acl(char *err, size_t len)
{
    bool renew = false;
    for (int guard = 0; guard < MAX_DEVICES; guard++) {
        char mac[AM_MAC_LEN] = "";
        lock();
        for (int i = 0; i < s_n_devs; i++) {
            am_dev_t *d = &s_devs[i];
            if (d->unit && !d->acl_refreshed) {
                d->acl_refreshed = true;
                strcpy(mac, d->mac);
                break;
            }
        }
        unlock();
        if (!mac[0]) {
            break;
        }
        if (!token_covers(mac)) {
            renew = true;
        }
    }
    if (!renew) {
        return ESP_OK;
    }
    ESP_LOGI(TAG, "AIRMON: the token doesn't list every unit; renewing it");
    char *token;
    esp_err_t e = auth_tokens(true, &token, NULL, 0, NULL, NULL, err, len);
    wipe_free(token);
    if (e != ESP_OK) {
        // Not renewed: check them all again at the next try.
        lock();
        for (int i = 0; i < s_n_devs; i++) {
            s_devs[i].acl_refreshed = false;
        }
        unlock();
    }
    return e;
}

static esp_err_t mqtt_connect(am_session_t *S, char *err, size_t len)
{
    esp_err_t e = check_acl(err, len);
    if (e != ESP_OK) {
        return e;
    }
    char *token;
    char email[sizeof(s_email)];
    int64_t iat, exp;
    e = auth_tokens(false, &token, email, sizeof(email), &iat, &exp, err, len);
    if (e != ESP_OK) {
        return e;
    }
    // The app's form: "User_" and the time in milliseconds.
    char client_id[40];
    int64_t ms;
    if (kb_core_clock_synced()) {
        struct timeval tv;
        gettimeofday(&tv, NULL);
        ms = (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
    } else {
        ms = now_ms();
    }
    snprintf(client_id, sizeof(client_id), "User_%" PRId64, ms);

    esp_mqtt_client_config_t mc = {
        .broker.address.uri = AM_MQTT_URI,
        .credentials.client_id = client_id,
        .credentials.username = email,
        .credentials.authentication.password = token,
        .session.protocol_ver = MQTT_PROTOCOL_V_3_1_1,
        .session.keepalive = 60,
        // A retry would log in with a token that may have expired; the
        // session task connects again itself.
        .network.disable_auto_reconnect = true,
        .network.timeout_ms = 15000,
        .task.stack_size = CONFIG_KB_INT_AIRMON_MQTT_STACK,
        .task.priority = 5,
        .buffer.size = 2048,
        // CONNECT carries the token as its password, whole.
        .buffer.out_size = (int)strlen(token) + 512 > 2048 ? (int)strlen(token) + 512 : 2048,
        .outbox.limit = 16384,
    };
    esp_mqtt_client_handle_t c = esp_mqtt_client_init(&mc);
    wipe_free(token); // the client keeps its own copy
    if (!c) {
        snprintf(err, len, "out of memory for the MQTT client");
        return ESP_ERR_NO_MEM;
    }
    esp_mqtt_client_register_event(c, MQTT_EVENT_ANY, mqtt_event, S);
    xEventGroupClearBits(S->ev, EV_MQTT_UP | EV_MQTT_DOWN);
    S->refused = 0;
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    S->mqtt = c;
    bool stopping = S->stop;
    if (!stopping) {
        // Published to only while this session is the account's.
        s_mqtt = c;
    }
    xSemaphoreGive(s_mqtt_lock);
    if (stopping) {
        snprintf(err, len, "stopping");
        mqtt_teardown(S);
        return ESP_FAIL;
    }
    if (esp_mqtt_client_start(c) != ESP_OK) {
        snprintf(err, len, "MQTT client did not start");
        mqtt_teardown(S);
        return ESP_FAIL;
    }
    EventBits_t b = xEventGroupWaitBits(S->ev, EV_MQTT_UP | EV_MQTT_DOWN | EV_STOP, pdFALSE, pdFALSE,
                                        pdMS_TO_TICKS(MQTT_CONNECT_TIMEOUT_MS));
    if (!(b & EV_MQTT_UP) || (b & (EV_MQTT_DOWN | EV_STOP))) {
        if (b & EV_STOP) {
            snprintf(err, len, "stopping");
        } else if (S->refused) {
            snprintf(err, len, "MQTT connection refused (code %d)", S->refused);
            ESP_LOGW(TAG, "AIRMON: broker refused the connection (CONNACK %d)", S->refused);
            if (S->refused == 4 || S->refused == 5) {
                // Bad user name or password, or not authorised: the token
                // may have expired early.
                auth_invalidate();
            }
        } else if (!(b & (EV_MQTT_UP | EV_MQTT_DOWN))) {
            snprintf(err, len, "MQTT connection timed out");
        } else {
            snprintf(err, len, "MQTT connection failed");
        }
        mqtt_teardown(S);
        return ESP_FAIL;
    }
    xEventGroupClearBits(S->ev, EV_MQTT_UP);
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        s_devs[i].subscribed = false;
    }
    unlock();
    S->mqtt_up_ms = now_ms();
    S->mqtt_token_iat = iat;
    S->mqtt_token_exp = exp;
    ESP_LOGI(TAG, "AIRMON: connected to the broker");
    return ESP_OK;
}

// Subscribe to the status of units that opened, unsubscribe from those
// that closed. Session task, without s_lock while calling the client.
static esp_err_t sync_subscriptions(am_session_t *S, char *err, size_t len)
{
    for (int guard = 0; guard < 2 * MAX_DEVICES; guard++) {
        char mac[AM_MAC_LEN] = "";
        bool sub = false;
        lock();
        for (int i = 0; i < s_n_devs; i++) {
            am_dev_t *d = &s_devs[i];
            if (d->unit && !d->subscribed) {
                strcpy(mac, d->mac);
                sub = true;
                break;
            }
            if (!d->unit && d->subscribed) {
                strcpy(mac, d->mac);
                break;
            }
        }
        unlock();
        if (!mac[0]) {
            return ESP_OK;
        }
        if (sub && !token_covers(mac)) {
            lock();
            am_dev_t *d = dev_find(mac);
            bool renewed = d && d->acl_refreshed;
            bool warn = d && !d->acl_warned && renewed;
            if (warn) {
                d->acl_warned = true;
            }
            unlock();
            if (!renewed) {
                // A unit added after the connection: a new token may list
                // it, and the broker takes its ACL from the login.
                snprintf(err, len, "renewing the token for a new unit");
                return ESP_ERR_INVALID_STATE;
            }
            if (warn) {
                ESP_LOGW(TAG, "AIRMON: the token doesn't list %s; the broker may refuse it", mac);
            }
        }
        char topic[AM_TOPIC_LEN];
        int r = -1;
        if (am_topic(topic, sizeof(topic), mac, "status/json")) {
            r = sub ? esp_mqtt_client_subscribe_single(S->mqtt, topic, 0) : esp_mqtt_client_unsubscribe(S->mqtt, topic);
        }
        lock();
        am_dev_t *d = dev_find(mac);
        if (d) {
            d->subscribed = sub;
        }
        unlock();
        if (r < 0 && sub) {
            snprintf(err, len, "MQTT subscribe failed");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

// ---- Session task ------------------------------------------------------------

// Ask kb_core to poll units whose state came in, and make the REST reads
// asked for. Returns ESP_ERR_INVALID_ARG when the login was rejected on
// the way.
static esp_err_t service(am_session_t *S, char *err, size_t len)
{
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        am_dev_t *d = &s_devs[i];
        // kb_core frees a unit only after close(), which takes s_lock, so
        // d->unit is valid while the lock is held; request_poll takes no lock.
        if (d->unit && d->push_pending) {
            kb_unit_request_poll(d->unit);
        }
        d->push_pending = false;
    }
    bool list = s_list_wanted;
    unlock();
    if (list && fetch_list(err, len) == ESP_ERR_INVALID_ARG) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int guard = 0; guard < MAX_DEVICES && !S->stop; guard++) {
        char mac[AM_MAC_LEN] = "";
        lock();
        for (int i = 0; i < s_n_devs; i++) {
            if (s_devs[i].get_wanted) {
                s_devs[i].get_wanted = false;
                strcpy(mac, s_devs[i].mac);
                break;
            }
        }
        unlock();
        if (!mac[0]) {
            break;
        }
        if (fetch_status(mac, err, len) == ESP_ERR_INVALID_ARG) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}

// Signed in. Returns why the session ended; ESP_OK when it ended for an
// ordinary reason (stop, idle). REST reads go on while the broker can't be
// reached: only commands need it.
static esp_err_t run_session(am_session_t *S, char *err, size_t len)
{
    int64_t idle_since = 0;
    int64_t mqtt_retry_ms = 0;
    uint32_t mqtt_backoff_s = 0;
    for (;;) {
        if (S->stop) {
            return ESP_OK;
        }
        // Cleared before the work, so a wake during it is not lost; a lost
        // EV_MQTT_DOWN is caught by mqtt_up.
        xEventGroupClearBits(S->ev, EV_WAKE | EV_PUSH | EV_MQTT_DOWN);
        if (S->mqtt) {
            lock();
            bool down = !S->mqtt_up;
            unlock();
            if (down) {
                bool stable = now_ms() - S->mqtt_up_ms >= STABLE_MS;
                mqtt_teardown(S);
                if (stable) {
                    mqtt_backoff_s = 0;
                    ESP_LOGI(TAG, "AIRMON: broker connection closed; reconnecting");
                } else {
                    mqtt_backoff_s = next_backoff(mqtt_backoff_s);
                    mqtt_retry_ms = now_ms() + (int64_t)mqtt_backoff_s * 1000;
                    ESP_LOGW(TAG, "AIRMON: broker connection dropped at once; retrying in %" PRIu32 " s",
                             mqtt_backoff_s);
                }
            }
        }
        esp_err_t e = service(S, err, len);
        if (e != ESP_OK) {
            return e;
        }
        lock();
        int units = s_units_open;
        bool needed = needed_locked();
        unlock();
        if (units > 0 && !S->mqtt && !S->stop && now_ms() >= mqtt_retry_ms) {
            e = mqtt_connect(S, err, len);
            if (e == ESP_ERR_INVALID_ARG) {
                return e;
            }
            if (e != ESP_OK && !S->stop) {
                mqtt_backoff_s = next_backoff(mqtt_backoff_s);
                mqtt_retry_ms = now_ms() + (int64_t)mqtt_backoff_s * 1000;
                ESP_LOGW(TAG, "AIRMON: %s; broker retry in %" PRIu32 " s", err, mqtt_backoff_s);
            }
        }
        if (S->mqtt) {
            // Log in again before the token runs out (at most once a minute,
            // whatever the service's clock says).
            bool expiring = token_expiring(S->mqtt_token_iat, S->mqtt_token_exp) &&
                            now_ms() - S->mqtt_up_ms >= STABLE_MS;
            e = expiring ? ESP_ERR_INVALID_STATE : sync_subscriptions(S, err, len);
            if (e == ESP_ERR_INVALID_STATE) {
                // mqtt_connect renews the token on the way.
                ESP_LOGI(TAG, "AIRMON: reconnecting to the broker (%s)", expiring ? "token renewal" : err);
                mqtt_teardown(S);
                mqtt_retry_ms = 0;
                continue;
            }
            if (e != ESP_OK) {
                mqtt_teardown(S);
                mqtt_backoff_s = next_backoff(mqtt_backoff_s);
                mqtt_retry_ms = now_ms() + (int64_t)mqtt_backoff_s * 1000;
                ESP_LOGW(TAG, "AIRMON: %s; broker retry in %" PRIu32 " s", err, mqtt_backoff_s);
            } else if (now_ms() - S->mqtt_up_ms >= STABLE_MS) {
                mqtt_backoff_s = 0;
            }
        }
        // EV_STOP stays set: every wait of a stopping session must see it.
        xEventGroupWaitBits(S->ev, EV_WAKE | EV_PUSH | EV_MQTT_DOWN | EV_STOP, pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(1000));
        int64_t now = now_ms();
        if (needed) {
            idle_since = 0;
        } else if (!idle_since) {
            idle_since = now;
        } else if (now - idle_since > IDLE_CLOSE_MS) {
            return ESP_OK;
        }
    }
}

static void list_given_up(void)
{
    // Discovery waiting for a list shouldn't wait out a backoff.
    lock();
    if (s_list_wanted) {
        s_list_wanted = false;
        s_list_seq++;
    }
    unlock();
}

static void session_task(void *arg)
{
    am_session_t *S = arg;
    char err[KB_ERR_LEN] = "";
    uint32_t backoff_s = 0;
    bool clock_said = false;

    // Connected only while units or discovery need it: an account without
    // units keeps no connection. Its login was checked when it signed in.
    while (!S->stop) {
        lock();
        bool needed = needed_locked();
        bool rejected = s_rejected;
        unlock();
        if (rejected || !needed) {
            if (!rejected) {
                task_state(S, KB_ACCOUNT_CONNECTED, NULL);
            }
            // Nothing to do: the task ends, and wake_locked() starts another
            // when there is. Decided under the lock that a stop and a wake
            // take, so neither is missed.
            lock();
            if (!S->stop && (s_rejected || !needed_locked())) {
                S->running = false;
                unlock();
                vTaskDelete(NULL); // S stays the account's; nothing here touches it again
            }
            unlock();
            continue;
        }
        if (!kb_core_clock_synced()) {
            // Token expiry and certificate dates need the wall clock, and
            // SNTP answering also means the network is up.
            if (!clock_said) {
                clock_said = true;
                task_state(S, KB_ACCOUNT_CONNECTING, "Waiting for the clock");
            }
            xEventGroupWaitBits(S->ev, EV_STOP, pdFALSE, pdFALSE, pdMS_TO_TICKS(2000));
            continue;
        }
        task_state(S, KB_ACCOUNT_CONNECTING, NULL);
        char *token = NULL;
        esp_err_t r = auth_tokens(false, &token, NULL, 0, NULL, NULL, err, sizeof(err));
        wipe_free(token);
        if (r == ESP_OK) {
            if (!S->stack_logged) {
                // The handshakes are the deepest this task goes; report the
                // margin once, to size CONFIG_KB_INT_AIRMON_SESSION_STACK.
                S->stack_logged = true;
                ESP_LOGI(TAG, "AIRMON: session task stack %u bytes unused", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            lock();
            S->authed = true;
            S->failed = false;
            unlock();
            task_state(S, KB_ACCOUNT_CONNECTED, NULL);
            r = run_session(S, err, sizeof(err));
            mqtt_teardown(S);
            lock();
            S->authed = false;
            unlock();
        }
        if (S->stop) {
            break;
        }
        if (r == ESP_OK) {
            backoff_s = 0;
            continue;
        }
        list_given_up();
        lock();
        S->failed = true;
        unlock();
        if (r == ESP_ERR_INVALID_ARG) {
            // Don't retry a rejected password: that only locks the account.
            lock();
            if (!S->stop) {
                s_rejected = true; // not for a session already replaced
            }
            unlock();
            task_state(S, KB_ACCOUNT_ERROR, err);
            ESP_LOGW(TAG, "AIRMON: sign-in rejected (%s); sign in again in the settings", err);
            continue;
        }
        backoff_s = next_backoff(backoff_s);
        task_state(S, KB_ACCOUNT_ERROR, err);
        ESP_LOGW(TAG, "AIRMON: %s; retrying in %" PRIu32 " s", err, backoff_s);
        if (kb_retry_wait(S->ev, EV_STOP, backoff_s)) {
            backoff_s = 0;
        }
    }
    xSemaphoreGive(S->done);
    vTaskDelete(NULL);
}

// ---- Account ------------------------------------------------------------------

esp_err_t am_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "email and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    char *b = am_auth_body(user, password);
    if (!b) {
        return ESP_ERR_NO_MEM;
    }
    int status;
    char *resp;
    esp_err_t e = https_call(HTTP_METHOD_POST, AM_PATH_AUTH, b, NULL, REPLY_MAX, &status, &resp);
    wipe_free(b);
    if (e != ESP_OK) {
        snprintf(err, err_len, "sign-in service not reachable (%s)", esp_err_to_name(e));
        return e;
    }
    char *access = NULL, *refresh = NULL;
    if (login_refused(status)) {
        snprintf(err, err_len, "email or password rejected (HTTP %d)", status);
        e = ESP_ERR_INVALID_ARG;
    } else if (status != 200) {
        snprintf(err, err_len, "sign-in failed (HTTP %d)", status);
        e = ESP_FAIL;
    } else if (!am_parse_tokens(resp, &access, &refresh)) {
        snprintf(err, err_len, "no token in the sign-in reply");
        e = ESP_FAIL;
    }
    wipe_free(resp);
    if (e == ESP_OK) {
        save_tokens(user, refresh);
        lock();
        s_rejected = false;
        unlock();
    }
    wipe_free(access);
    wipe_free(refresh);
    return e;
}

esp_err_t am_session_start(const char *user, const char *password)
{
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    am_session_stop(); // a second start replaces the first
    if (!user || !user[0] || !password) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_auth, portMAX_DELAY);
    auth_clear_locked();
    s_user = str_dup(user);
    s_pass = str_dup(password);
    cJSON *tok = kb_core_account_tokens_load(AM_INTEGRATION_ID);
    const cJSON *tu = cJSON_GetObjectItemCaseSensitive(tok, "user");
    const cJSON *rt = cJSON_GetObjectItemCaseSensitive(tok, "refresh_token");
    if (cJSON_IsString(tu) && cJSON_IsString(rt) && rt->valuestring[0] && !strcmp(tu->valuestring, user)) {
        s_refresh = str_dup(rt->valuestring);
    }
    cJSON_Delete(tok);
    bool ok = s_user && s_pass;
    xSemaphoreGive(s_auth);
    if (!ok) {
        return ESP_ERR_NO_MEM;
    }

    am_session_t *S = calloc(1, sizeof(*S));
    if (S) {
        S->ev = xEventGroupCreate();
        S->done = xSemaphoreCreateBinary();
    }
    if (!S || !S->ev || !S->done) {
        if (S && S->ev) {
            vEventGroupDelete(S->ev);
        }
        if (S && S->done) {
            vSemaphoreDelete(S->done);
        }
        free(S);
        return ESP_ERR_NO_MEM;
    }
    lock();
    s_sess = S;
    s_rejected = false;
    wake_locked(); // units opened before the sign-in was read
    bool running = S->running;
    unlock();
    if (!running) {
        set_state(KB_ACCOUNT_CONNECTED, NULL); // signed in, nothing to connect for
    }
    return ESP_OK;
}

void am_session_stop(void)
{
    if (!s_lock) {
        return;
    }
    lock();
    am_session_t *S = s_sess;
    s_sess = NULL;
    bool running = S && S->running;
    if (S) {
        S->stop = true;
    }
    unlock();
    bool gone = S && !running;
    if (S && running) {
        xEventGroupSetBits(S->ev, EV_STOP);
        // The task may be in the middle of an HTTPS call.
        gone = xSemaphoreTake(S->done, pdMS_TO_TICKS(60000)) == pdTRUE;
        if (!gone) {
            // Left to the task, which only ends: it speaks for the account
            // no more and takes down only its own MQTT client.
            ESP_LOGE(TAG, "AIRMON: the session task did not stop");
        }
    }
    if (gone) {
        vEventGroupDelete(S->ev);
        vSemaphoreDelete(S->done);
        free(S->rx);
        free(S);
    }
    xSemaphoreTake(s_auth, portMAX_DELAY);
    auth_clear_locked();
    xSemaphoreGive(s_auth);
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        s_devs[i].listed = false;
    }
    devs_prune();
    s_list_ms = 0;
    s_list_wanted = false;
    s_list_seq++;
    s_user_id = 0;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

typedef struct {
    char mac[AM_MAC_LEN];
    char local[AM_LOCAL_ID_MAX + 1];
    int64_t id;
    char name[64];
    char model[32];
    char firmware[24];
} am_snapshot_t;

esp_err_t am_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    if (!s_lock) {
        return ESP_OK; // never signed in
    }
    lock();
    bool signed_in = s_sess != NULL && !s_rejected;
    int64_t list_ms = s_list_ms;
    uint32_t seq = s_list_seq;
    unlock();
    if (!signed_in) {
        return ESP_OK;
    }

    // Read the list again unless the session just did.
    int64_t start = now_ms();
    int64_t budget = timeout_ms > 2000 ? timeout_ms - 1000 : timeout_ms;
    bool unread = false;
    if (!list_ms || start - list_ms > LIST_FRESH_MS) {
        lock();
        s_list_wanted = true;
        wake_locked();
        unlock();
        bool done = false;
        while (!done && now_ms() - start < budget) {
            vTaskDelay(pdMS_TO_TICKS(100));
            lock();
            done = s_list_seq != seq;
            unlock();
        }
        lock();
        unread = s_list_ms < start;
        if (unread) {
            ESP_LOGW(TAG, "AIRMON: device list not refreshed: %s", s_state_err[0] ? s_state_err : "no answer");
        }
        unlock();
    }

    am_snapshot_t *snap = NULL;
    int n = 0;
    lock();
    if (s_n_devs) {
        snap = calloc((size_t)s_n_devs, sizeof(*snap));
    }
    for (int i = 0; snap && i < s_n_devs; i++) {
        const am_dev_t *d = &s_devs[i];
        if (!d->listed) {
            continue;
        }
        am_snapshot_t *s = &snap[n++];
        strcpy(s->mac, d->mac);
        strcpy(s->local, d->local);
        s->id = d->id;
        strcpy(s->name, d->name);
        strcpy(s->model, d->model);
        strcpy(s->firmware, d->firmware);
    }
    unlock();

    for (int i = 0; i < n; i++) {
        const am_snapshot_t *s = &snap[i];
        if (!s->local[0]) {
            continue;
        }
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        snprintf(c.id, sizeof(c.id), AM_INTEGRATION_ID ":%s", s->local);
        snprintf(c.name, sizeof(c.name), "%s", s->name[0] ? s->name : s->model[0] ? s->model : s->mac);
        snprintf(c.protocol, sizeof(c.protocol), "%s", AM_PROTOCOL_NAME);
        snprintf(c.model, sizeof(c.model), "%s", s->model);
        snprintf(c.firmware, sizeof(c.firmware), "%s", s->firmware);
        am_mac_display(s->mac, c.mac);
        c.kind = KB_KIND_CLIMATE;
        c.status = KB_CAND_READY;
        c.cloud = true;
        c.cfg = cJSON_CreateObject();
        if (c.cfg) {
            cJSON_AddStringToObject(c.cfg, "mac", s->mac);
            if (s->id) {
                cJSON_AddNumberToObject(c.cfg, "id", (double)s->id);
            }
        }
        found(&c, ctx);
    }
    free(snap);
    // An empty list that couldn't be read is not an account without devices.
    return unread && !n ? ESP_FAIL : ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t am_unit_open(kb_unit_t *unit, const char *mac, int64_t device_id, am_unit_t **out)
{
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    am_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    snprintf(u->mac, sizeof(u->mac), "%s", mac);
    char model[32] = "", firmware[24] = "";
    lock();
    am_dev_t *d = dev_add(mac);
    if (d) {
        d->unit = unit;
        d->subscribed = false;
        d->acl_refreshed = false;
        d->acl_warned = false;
        if (device_id && !d->id) {
            d->id = device_id;
        }
        snprintf(model, sizeof(model), "%s", d->model);
        snprintf(firmware, sizeof(firmware), "%s", d->firmware);
        if (!d->status) {
            d->get_wanted = true;
        }
        s_units_open++;
        wake_locked();
    }
    unlock();
    if (!d) {
        kb_unit_set_error(unit, "Too many AIRMON devices (at most %d)", MAX_DEVICES);
        free(u);
        return ESP_ERR_NO_MEM;
    }
    char shown[18];
    am_mac_display(mac, shown);
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, shown[0] ? shown : NULL, AM_PROTOCOL_NAME, firmware[0] ? firmware : NULL,
                     model[0] ? model : NULL);
    *out = u;
    return ESP_OK;
}

void am_unit_close(am_unit_t *u)
{
    if (!u) {
        return;
    }
    lock();
    am_dev_t *d = dev_find(u->mac);
    if (d && d->unit == u->unit) {
        d->unit = NULL;
        d->poll_waiting = false;
        d->push_pending = false;
        d->get_wanted = false;
    }
    if (s_units_open > 0) {
        s_units_open--;
    }
    wake();
    if (!s_sess) {
        // A sign-out ends the session before it removes the units, and no
        // device list will come to drop this entry.
        devs_prune();
    }
    unlock();
    free(u);
}

// The session signs in only once its first unit opens, so that unit's
// first poll comes while it does. A poll waits for a sign-in whose attempt
// hasn't failed yet, rather than count as a failure. s_lock held; returns
// with it held.
static void wait_for_connect_locked(void)
{
    if (s_sess && !s_sess->running) {
        wake_locked(); // it had no memory to start, perhaps
    }
    for (int i = 0; i < FIRST_CONNECT_WAIT_MS / 100; i++) {
        am_session_t *S = s_sess;
        if (!S || !S->running || S->authed || S->failed || S->stop) {
            return;
        }
        unlock();
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
    }
}

// With s_lock held.
static bool session_up(char *why, size_t len)
{
    if (!s_sess) {
        snprintf(why, len, "AIRMON account not signed in");
        return false;
    }
    if (!s_sess->authed) {
        snprintf(why, len, "AIRMON cloud not connected%s%.34s", s_state_err[0] ? ": " : "", s_state_err);
        return false;
    }
    return true;
}

typedef struct {
    bool take;
    char model[32];
    char firmware[24];
} am_info_t;

// Model and firmware not yet handed to kb_core (s_lock held).
static void take_info_locked(am_dev_t *d, am_info_t *info)
{
    info->take = d->info_pending;
    d->info_pending = false;
    snprintf(info->model, sizeof(info->model), "%s", d->model);
    snprintf(info->firmware, sizeof(info->firmware), "%s", d->firmware);
}

static esp_err_t poll_done(am_unit_t *u, const am_info_t *info, int online)
{
    if (info->take) {
        kb_unit_set_info(u->unit, NULL, NULL, NULL, info->firmware[0] ? info->firmware : NULL,
                         info->model[0] ? info->model : NULL);
    }
    kb_unit_set_via_cloud(u->unit, true);
    if (online == 0) {
        kb_unit_set_error(u->unit, "The unit is offline in the AIRMON cloud");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t am_unit_poll(am_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    char why[KB_ERR_LEN];
    am_info_t info = {0};
    lock();
    wait_for_connect_locked();
    if (!session_up(why, sizeof(why))) {
        unlock();
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    am_dev_t *d = dev_find(u->mac);
    if (!d) {
        unlock();
        kb_unit_set_error(u->unit, "Not on the AIRMON account");
        return ESP_ERR_NOT_FOUND;
    }
    int64_t now = now_ms();
    if (d->status && d->st_ms > d->ctl_ms && now - d->st_ms < STATUS_FRESH_MS && d->rest_ms &&
        now - d->rest_ms < REST_REFRESH_MS) {
        // Pushed or read a moment ago, after the last command: no need to ask.
        am_to_kb(d->status, d->room, state, caps);
        take_info_locked(d, &info);
        int online = d->online;
        unlock();
        return poll_done(u, &info, online);
    }
    uint32_t seq = d->st_seq, gseq = d->get_seq;
    d->poll_waiting = true;
    d->get_wanted = true;
    wake();
    unlock();

    bool got = false, ended = false, up = true;
    int64_t until = now_ms() + STATUS_WAIT_MS;
    while (!got && !ended && up && now_ms() < until) {
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
        d = dev_find(u->mac);
        got = d && d->st_seq != seq;
        ended = d && d->get_seq != gseq;
        up = s_sess && s_sess->authed;
        unlock();
    }
    int64_t age = -1;
    int online = -1;
    char err[40] = "";
    lock();
    d = dev_find(u->mac);
    if (d) {
        d->poll_waiting = false;
        got = got || (d->st_seq != seq);
        if (d->status) {
            age = now_ms() - d->st_ms;
        }
        if (!got && age >= 0 && age < STATUS_STALE_MS) {
            got = true; // one read lost: the last status is recent enough to stand
        }
        if (got && d->status) {
            am_to_kb(d->status, d->room, state, caps);
            take_info_locked(d, &info);
            online = d->online;
        } else {
            got = false;
            snprintf(err, sizeof(err), "%s", d->get_err);
        }
    }
    unlock();
    if (got) {
        return poll_done(u, &info, online);
    }
    if (!up) {
        kb_unit_set_error(u->unit, "AIRMON cloud connection lost");
    } else if (err[0]) {
        kb_unit_set_error(u->unit, "No status from the AIRMON cloud: %s", err);
    } else if (age >= 0) {
        kb_unit_set_error(u->unit, "No status from the AIRMON cloud for %d s", (int)(age / 1000));
    } else {
        kb_unit_set_error(u->unit, "No status from the AIRMON cloud");
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t am_unit_apply(am_unit_t *u, const kb_state_t *current, const kb_change_t *chg)
{
    char why[KB_ERR_LEN];
    char *msgs[AM_MAX_MESSAGES];
    const char *keys[AM_MAX_MESSAGES];
    lock();
    if (!session_up(why, sizeof(why))) {
        unlock();
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    am_dev_t *d = dev_find(u->mac);
    if (!d || !d->status) {
        // Commands copy the unit's whole status, so none goes out before one
        // has been read.
        if (d) {
            d->get_wanted = true;
            wake();
        }
        unlock();
        kb_unit_set_error(u->unit, "No status from the AIRMON cloud yet");
        return ESP_ERR_INVALID_STATE;
    }
    if (!d->id || !s_user_id) {
        d->get_wanted = true;
        wake();
        unlock();
        kb_unit_set_error(u->unit, "AIRMON device or account id not known yet");
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_sess->mqtt_up) {
        unlock();
        kb_unit_set_error(u->unit, "AIRMON broker not connected");
        return ESP_ERR_INVALID_STATE;
    }
    int n = am_change_messages(d->status, current, chg, s_user_id, d->id, msgs, keys);
    uint32_t seq = d->st_seq;
    if (n > 0) {
        d->ctl_ms = now_ms();
    }
    unlock();
    if (n < 0) {
        return ESP_ERR_NO_MEM;
    }
    if (n == 0) {
        return ESP_OK; // nothing this unit has
    }

    char topic[AM_TOPIC_LEN];
    bool topic_ok = am_topic(topic, sizeof(topic), u->mac, "control/json");
    int sent = 0;
    for (int i = 0; i < n && topic_ok; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(MESSAGE_GAP_MS));
        }
        if (!publish(topic, msgs[i])) {
            break;
        }
        sent++;
    }
    char list[96] = "";
    for (int i = 0; i < sent; i++) {
        size_t l = strlen(list);
        snprintf(list + l, sizeof(list) - l, "%s%s", i ? ", " : "", keys[i]);
    }
    if (sent) {
        // Later commands build on what was sent, before the unit's own
        // report arrives.
        cJSON *last = cJSON_Parse(msgs[sent - 1]);
        lock();
        d = dev_find(u->mac);
        if (last && d && d->status) {
            am_status_merge(d->status, last);
        }
        unlock();
        cJSON_Delete(last);
    }
    for (int i = 0; i < n; i++) {
        free(msgs[i]);
    }
    if (sent < n) {
        kb_unit_set_error(u->unit, "Could not send %s to the AIRMON broker", keys[sent]);
        return ESP_FAIL;
    }
    // The unit reports its new state on its status topic; wait a moment for
    // it, so the poll that follows finds it.
    bool pushed = false;
    int64_t until = now_ms() + PUSH_WAIT_MS;
    while (!pushed && now_ms() < until) {
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
        d = dev_find(u->mac);
        pushed = d && d->st_seq != seq;
        unlock();
    }
    ESP_LOGI(TAG_POLL, "%s: sent %s%s", kb_unit_id(u->unit), list, pushed ? "" : " (no status reported yet)");
    return ESP_OK;
}
