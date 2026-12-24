// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Exosite cloud session. See exosite_session.h and
// docs/exosite-protocols.md.
//
// Tasks and locks:
// - The session task owns the WebSocket: it alone connects, reads and
//   writes, so the TLS context is never used from two tasks. It signs in
//   over HTTPS when the token is missing or about to expire.
// - Unit tasks (poll, apply) and discovery leave requests in the device
//   table under s_lock (a get wanted, a command to send) and wait for the
//   session task to file the reply there.
// - The login (user, password, token) belongs to the session task once it
//   runs; sign-in from the settings uses its own copies.

#include "exosite_session.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"
#include "exosite_proto.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kb_retry.h"
#include "sdkconfig.h"

static const char *TAG = "cloud";
static const char *TAG_POLL = "poll";

#define MAX_DEVICES CONFIG_KB_INT_EXOSITE_MAX_DEVICES

#define HTTP_TIMEOUT_MS 10000
#define CONNECT_TIMEOUT_MS 15000
#define REPLY_WAIT_MS 10000     // login and device list replies
#define STATUS_WAIT_MS 10000    // a poll waits this long for its get reply
#define ACK_WAIT_MS 10000       // a command waits this long for the cloud's reply
#define STATUS_FRESH_MS 120000  // a status this recent answers a poll without asking
#define FIRST_CONNECT_WAIT_MS 20000 // a poll waits this long for a session still connecting
#define LIST_FRESH_MS 30000     // discovery reuses a list this recent
#define IDLE_CLOSE_MS 60000     // no unit and no list wanted for this long: close
#define STABLE_MS 60000         // a connection that lasted this long dropped for an ordinary reason
#define BACKOFF_FIRST_S 30
#define BACKOFF_MAX_S 600
#define RX_MAX 8192             // largest message accepted
#define SESSION_MAX_REPLY 2048
#define TOKEN_MARGIN_S 86400    // sign in again a day before the token expires
#define READ_SLICE_MS 200       // the session task looks at the table this often
#define MISSED_GETS_MAX 2       // gets without a reply in a row: the connection is dead

#define EV_WAKE BIT0
#define EV_STOP BIT1

typedef struct {
    char device[EX_DEVICE_LEN];
    char name[64];
    bool owner;
    bool listed;              // in the last device list
    ex_info_t info;
    bool info_valid;
    ex_status_t st;
    bool st_valid;
    int64_t st_ms;            // uptime of the last status (reply or push)
    uint32_t st_seq;
    kb_unit_t *unit;          // the open unit, or NULL
    bool get_wanted;
    int get_id;               // the get in flight, 0 when none
    int64_t get_ms;
    bool poll_waiting;        // a poll waits for the get and reports it itself
    bool push_pending;        // a change the session task asks kb_core to poll for
    bool info_pending;        // model and firmware to hand to kb_core
    cJSON *set_data;          // a command waiting to be sent
    int set_id;               // the command in flight, 0 when none
    int64_t set_ms;
    uint32_t set_seq;         // bumped when the command's reply arrives
    bool set_ok;
    int set_code;
    int64_t ctl_ms;           // uptime of the last command sent
    bool listing;             // its get belongs to a device list being read
    int32_t faults;           // the fault bits last logged
} ex_dev_t;

typedef struct {
    TaskHandle_t task;
    EventGroupHandle_t ev;
    SemaphoreHandle_t done;
    volatile bool stop;       // set under s_lock
    bool running;             // the session task exists (s_lock)
    bool failed;              // the last attempt failed; cleared once connected (s_lock)
    bool connected;           // logged in on the WebSocket (s_lock)
    bool idle_close;          // the connection closed because nothing needs it
    bool stack_logged;
    // The login, owned by the session task once it runs.
    char *user;
    char *pass;
    char *token;
    int64_t token_exp;        // Unix seconds, 0 when unknown
    char app[16];
    char host[48];
    // Session task only.
    esp_transport_handle_t ssl;
    esp_transport_handle_t ws;
    char *rx;                 // while the WebSocket is open
    int next_id;
    int list_id;              // the lst_device in flight, 0 when none
    int64_t list_sent_ms;
    bool list_pending;        // the list is in; its gets are still out
    int64_t list_deadline;
    int missed_gets;
    bool token_bad;           // the cloud refused the token: sign in again
} ex_session_t;

struct ex_unit {
    kb_unit_t *unit;
    char device[EX_DEVICE_LEN];
};

static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_lock;

// s_lock
static ex_dev_t *s_devs;
static int s_n_devs;
static ex_session_t *s_sess;
static int s_units_open;
static bool s_list_wanted;    // discovery waits for a fresh list
static uint32_t s_list_seq;   // bumped when a list and its gets are in
static int64_t s_list_ms;
static bool s_rejected;       // the password was refused: don't send it again until the next sign-in
static char s_state_err[KB_ERR_LEN];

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

static void wipe_free(char *s)
{
    if (s) {
        memset(s, 0, strlen(s));
        free(s);
    }
}

static bool ensure_lock(void)
{
    if (s_lock) {
        return true;
    }
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    if (!m) {
        return false;
    }
    taskENTER_CRITICAL(&s_init_mux);
    bool used = !s_lock;
    if (used) {
        s_lock = m;
    }
    taskEXIT_CRITICAL(&s_init_mux);
    if (!used) {
        vSemaphoreDelete(m);
    }
    return true;
}

static void set_state(kb_account_state_t state, const char *err)
{
    lock();
    snprintf(s_state_err, sizeof(s_state_err), "%s", err ? err : "");
    unlock();
    kb_core_account_set_state(EX_INTEGRATION_ID, state, err);
}

static void session_task(void *arg);

// From the session task: a session being stopped no longer speaks for the
// account, which may already be signed out or signed in again.
static void task_state(ex_session_t *S, kb_account_state_t state, const char *err)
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
    ex_session_t *S = s_sess;
    if (!S) {
        return;
    }
    if (!S->running && !S->stop && !s_rejected && needed_locked()) {
        if (xTaskCreate(session_task, "kb_exosite", CONFIG_KB_INT_EXOSITE_SESSION_STACK, S, 4, &S->task) == pdPASS) {
            S->running = true;
        } else {
            ESP_LOGE(TAG, "Exosite: no memory for the session task");
        }
    }
    xEventGroupSetBits(S->ev, EV_WAKE);
}

static void wake(void)
{
    // s_lock held or not: the event group outlives every s_sess reader.
    if (s_sess) {
        xEventGroupSetBits(s_sess->ev, EV_WAKE);
    }
}

// ---- Device table (s_lock) -----------------------------------------------------

static ex_dev_t *dev_find(const char *device)
{
    for (int i = 0; i < s_n_devs; i++) {
        if (!strcmp(s_devs[i].device, device)) {
            return &s_devs[i];
        }
    }
    return NULL;
}

// Pointers into the table are valid only while s_lock is held.
static ex_dev_t *dev_add(const char *device)
{
    ex_dev_t *d = dev_find(device);
    if (d || s_n_devs >= MAX_DEVICES || strlen(device) >= EX_DEVICE_LEN) {
        return d;
    }
    ex_dev_t *n = realloc(s_devs, (size_t)(s_n_devs + 1) * sizeof(*n));
    if (!n) {
        return NULL;
    }
    s_devs = n;
    d = &s_devs[s_n_devs++];
    memset(d, 0, sizeof(*d));
    strcpy(d->device, device);
    d->info.cls = -1;
    d->info.connected = -1;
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
            cJSON_Delete(s_devs[r].set_data);
        }
    }
    s_n_devs = w;
    if (!w) {
        free(s_devs);
        s_devs = NULL;
    }
}

// Forget what was in flight on a connection that closed.
static void devs_disconnected(void)
{
    for (int i = 0; i < s_n_devs; i++) {
        ex_dev_t *d = &s_devs[i];
        d->get_id = 0;
        if (d->set_id) {
            // The command's fate is unknown: report it failed.
            d->set_id = 0;
            d->set_ok = false;
            d->set_code = -1;
            d->set_seq++;
        }
    }
}

// ---- HTTPS sign-in -------------------------------------------------------------------

static esp_err_t https_post(const char *host, const char *path, const char *body, int *status, char **resp)
{
    *status = 0;
    *resp = NULL;
    char url[96];
    if (snprintf(url, sizeof(url), "https://%s%s", host, path) >= (int)sizeof(url)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 1024,
        .buffer_size_tx = 1024,
        .disable_auto_redirect = true,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(c, "Content-Type", "application/json; charset=utf-8");
    int len = (int)strlen(body);
    esp_err_t err = esp_http_client_open(c, len);
    if (err == ESP_OK && esp_http_client_write(c, body, len) != len) {
        err = ESP_FAIL;
    }
    int64_t clen = err == ESP_OK ? esp_http_client_fetch_headers(c) : -1;
    if (err == ESP_OK && clen < 0) {
        err = ESP_FAIL;
    }
    char *buf = NULL;
    if (err == ESP_OK) {
        buf = malloc(SESSION_MAX_REPLY + 1);
        err = buf ? ESP_OK : ESP_ERR_NO_MEM;
    }
    size_t got = 0;
    while (err == ESP_OK && got < SESSION_MAX_REPLY) {
        int n = esp_http_client_read(c, buf + got, (int)(SESSION_MAX_REPLY - got));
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
        ESP_LOGW(TAG, "Exosite: %s: %s", host, esp_err_to_name(err));
    }
    esp_http_client_cleanup(c);
    return err;
}

// POST /api:1/session. ESP_ERR_INVALID_ARG when the login was refused;
// on ESP_OK *token is a malloc'd copy. The caller holds a TLS slot.
static esp_err_t session_login(const char *host, const char *user, const char *pass, char **token, char *err,
                               size_t len)
{
    *token = NULL;
    char *body = ex_session_body(user, pass);
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    int status;
    char *resp;
    esp_err_t e = https_post(host, EX_SESSION_PATH, body, &status, &resp);
    wipe_free(body);
    if (e != ESP_OK) {
        snprintf(err, len, "could not reach %.40s", host);
        return e;
    }
    char *t = malloc(EX_TOKEN_MAX);
    if (status == 200 && t && ex_session_token(resp, t, EX_TOKEN_MAX)) {
        *token = t;
        e = ESP_OK;
    } else if (status >= 400 && status < 500 && status != 408 && status != 429) {
        // "Auth fail." with 400 for a wrong password or an unknown email.
        // A timeout or a rate limit says nothing about them.
        snprintf(err, len, "email or password rejected (HTTP %d)", status);
        e = ESP_ERR_INVALID_ARG;
        free(t);
    } else {
        snprintf(err, len, status == 200 ? "no token in the reply" : "HTTP %d", status);
        e = t ? ESP_FAIL : ESP_ERR_NO_MEM;
        free(t);
    }
    wipe_free(resp);
    return e;
}

static void save_token(const char *user, const char *app, const char *token)
{
    cJSON *t = cJSON_CreateObject();
    if (!t) {
        return;
    }
    cJSON_AddStringToObject(t, "user", user);
    cJSON_AddStringToObject(t, "app", app);
    cJSON_AddStringToObject(t, "token", token ? token : "");
    kb_core_account_tokens_save(EX_INTEGRATION_ID, t);
    cJSON_Delete(t);
}

// ---- WebSocket (session task) ------------------------------------------------------

static void ws_close(ex_session_t *S)
{
    if (S->ws) {
        esp_transport_close(S->ws);
        esp_transport_destroy(S->ws);
    }
    if (S->ssl) {
        esp_transport_destroy(S->ssl);
    }
    S->ws = NULL;
    S->ssl = NULL;
    free(S->rx);
    S->rx = NULL;
}

static esp_err_t ws_open(ex_session_t *S, char *err, size_t len)
{
    S->rx = malloc(RX_MAX + 1);
    if (!S->rx) {
        snprintf(err, len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    S->ssl = esp_transport_ssl_init();
    S->ws = S->ssl ? esp_transport_ws_init(S->ssl) : NULL;
    if (!S->ws) {
        ws_close(S);
        return ESP_ERR_NO_MEM;
    }
    esp_transport_ssl_crt_bundle_attach(S->ssl, esp_crt_bundle_attach);
    // A connection that died without a FIN shows up within two minutes.
    esp_transport_keep_alive_t ka = {
        .keep_alive_enable = true,
        .keep_alive_idle = 60,
        .keep_alive_interval = 10,
        .keep_alive_count = 3,
    };
    esp_transport_ssl_set_keep_alive(S->ssl, &ka);
    esp_transport_ws_set_path(S->ws, EX_PHONE_PATH);
    if (esp_transport_connect(S->ws, S->host, 443, CONNECT_TIMEOUT_MS) < 0) {
        int up = esp_transport_ws_get_upgrade_request_status(S->ws);
        if (up > 0) {
            snprintf(err, len, "WebSocket refused (HTTP %d)", up);
        } else {
            snprintf(err, len, "could not connect to %.40s", S->host);
        }
        ws_close(S);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static bool ws_send(ex_session_t *S, char *text)
{
    if (!text) {
        return false;
    }
    int len = (int)strlen(text);
    int n = esp_transport_ws_send_raw(S->ws, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN, text, len,
                                      CONNECT_TIMEOUT_MS);
    free(text);
    return n == len;
}

// One whole text message into S->rx. Returns its length, 0 when nothing
// came within `timeout_ms` (or only a control frame, which the transport
// answers itself), -1 when the connection is gone.
static int ws_read(ex_session_t *S, int timeout_ms)
{
    int len = 0, frame_got = 0;
    bool started = false, drop = false;
    int64_t until = 0;
    for (;;) {
        char *dst = drop ? S->rx : S->rx + len;
        int room = drop ? RX_MAX : RX_MAX - len;
        int n = esp_transport_read(S->ws, dst, room, started ? 1000 : timeout_ms);
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            if (!started) {
                return 0;
            }
            if (now_ms() > until) {
                return -1; // the rest of a started message never came
            }
            continue;
        }
        if (!started) {
            started = true;
            until = now_ms() + CONNECT_TIMEOUT_MS;
        }
        frame_got += n;
        if (!drop) {
            len += n;
            drop = len >= RX_MAX; // too long: keep reading to stay in step, then drop it
        }
        if (frame_got >= esp_transport_ws_get_read_payload_len(S->ws)) {
            frame_got = 0;
            if (esp_transport_ws_get_fin_flag(S->ws)) {
                break;
            }
        }
    }
    if (drop) {
        ESP_LOGW(TAG, "Exosite: dropped a message over %d bytes", RX_MAX);
        return 0;
    }
    S->rx[len] = '\0';
    return len;
}

static int next_id(ex_session_t *S)
{
    S->next_id = S->next_id >= 1000000 ? 10 : S->next_id + 1;
    return S->next_id;
}

// ---- Messages (session task) -----------------------------------------------------

static const char *dev_label(const ex_dev_t *d)
{
    return d->unit ? kb_unit_id(d->unit) : d->device;
}

// Log the fault bits when they change (s_lock held).
static void log_faults(ex_dev_t *d)
{
    if (!(d->st.has & EX_FIELD_BIT(EX_F_ERROR)) || d->st.v[EX_F_ERROR] == d->faults) {
        return;
    }
    int32_t bits = d->st.v[EX_F_ERROR];
    if (bits) {
        char text[160];
        ESP_LOGW(TAG_POLL, "%s: the device reports: %s", dev_label(d), ex_fault_text((uint32_t)bits, text, sizeof(text)));
    } else {
        ESP_LOGI(TAG_POLL, "%s: the device's fault cleared", dev_label(d));
    }
    d->faults = bits;
}

static void handle_list(ex_session_t *S, const ex_msg_t *m)
{
    S->list_id = 0;
    if (!m->ok) {
        ESP_LOGW(TAG, "Exosite: device list refused (code %d)", m->code);
        lock();
        s_list_wanted = false;
        s_list_seq++;
        unlock();
        return;
    }
    ex_listed_t *l = calloc(MAX_DEVICES, sizeof(*l));
    if (!l) {
        // Ends the search as a refusal does; asking again at once would
        // only repeat the request while memory is short.
        ESP_LOGW(TAG, "Exosite: no memory to read the device list");
        lock();
        s_list_wanted = false;
        s_list_seq++;
        unlock();
        return;
    }
    int n = ex_parse_devices(m->data, l, MAX_DEVICES);
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        s_devs[i].listed = false;
    }
    for (int j = 0; j < n; j++) {
        ex_dev_t *d = dev_add(l[j].device);
        if (!d) {
            continue;
        }
        d->listed = true;
        d->owner = l[j].owner;
        if (l[j].name[0]) {
            snprintf(d->name, sizeof(d->name), "%s", l[j].name);
        }
        // Read each one: the list has no model, and a get subscribes the
        // connection to the device's changes.
        d->get_wanted = true;
        d->listing = true;
    }
    devs_prune();
    S->list_pending = true;
    S->list_deadline = now_ms() + REPLY_WAIT_MS;
    unlock();
    free(l);
    ESP_LOGI(TAG, "Exosite: %d device(s) on the account", n);
}

static void handle_reply(ex_session_t *S, const ex_msg_t *m)
{
    if (m->id <= 0) {
        return;
    }
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        ex_dev_t *d = &s_devs[i];
        if (d->get_id == m->id) {
            d->get_id = 0;
            d->listing = false;
            S->missed_gets = 0;
            if (m->ok) {
                ex_info_t info;
                ex_status_t st;
                ex_parse_get(m->data, &info, &st);
                if (!d->info_valid || strcmp(info.model, d->info.model) || strcmp(info.firmware, d->info.firmware) ||
                    strcmp(info.brand, d->info.brand)) {
                    d->info_pending = true;
                }
                d->info = info;
                d->info_valid = true;
                d->st = st;
                d->st_valid = true;
                d->st_ms = now_ms();
                d->st_seq++;
                if (!d->poll_waiting) {
                    d->push_pending = true;
                }
                log_faults(d);
            } else {
                ESP_LOGW(TAG, "Exosite: reading %s refused (code %d)", dev_label(d), m->code);
            }
            break;
        }
        if (d->set_id == m->id) {
            // The cloud answers a command first; a second answer with the
            // same id (the device's) finds set_id cleared and is ignored.
            d->set_id = 0;
            d->set_ok = m->ok;
            d->set_code = m->code;
            d->set_seq++;
            break;
        }
    }
    unlock();
}

static void handle_change(const ex_msg_t *m)
{
    const cJSON *changes = cJSON_GetObjectItemCaseSensitive(m->data, "changes");
    lock();
    ex_dev_t *d = m->device[0] ? dev_find(m->device) : NULL;
    if (d) {
        const cJSON *props = cJSON_GetObjectItemCaseSensitive(changes, "properties");
        const cJSON *dn = cJSON_GetObjectItemCaseSensitive(props, "displayName");
        if (cJSON_IsString(dn) && dn->valuestring[0]) {
            snprintf(d->name, sizeof(d->name), "%s", dn->valuestring);
        }
        // A change only completes a status read in full before.
        if (d->st_valid) {
            int was_connected = d->info.connected;
            if (ex_parse_change(changes, &d->st, &d->info.connected)) {
                d->st_seq++;
                d->push_pending = true;
                if (d->info.connected != was_connected) {
                    ESP_LOGI(TAG, "Exosite: %s is %s", dev_label(d), d->info.connected ? "online" : "offline");
                }
                log_faults(d);
            }
            d->st_ms = now_ms();
        }
    }
    unlock();
}

// Returns a reason to close the connection, or NULL.
static const char *handle_msg(ex_session_t *S, const char *text, int len)
{
    cJSON *root;
    ex_msg_t m;
    if (!ex_parse_msg(text, (size_t)len, &root, &m)) {
        ESP_LOGW(TAG, "Exosite: unreadable message (%d bytes)", len);
        return NULL;
    }
    const char *why = NULL;
    if (m.kind == EX_MSG_REPLY) {
        if (!m.ok && m.code == EX_CODE_INVALID_TOKEN) {
            S->token_bad = true;
            why = "token refused";
        } else if (S->list_id && m.id == S->list_id) {
            handle_list(S, &m);
        } else {
            handle_reply(S, &m);
        }
    } else if (m.kind == EX_MSG_EVENT) {
        if (!strcmp(m.name, "device_change")) {
            handle_change(&m);
        } else if (!strcmp(m.name, "add_device") || !strcmp(m.name, "del_device") ||
                   !strcmp(m.name, "user_removed")) {
            lock();
            s_list_wanted = true;
            unlock();
        } else if (!strcmp(m.name, "token_expired")) {
            S->token_bad = true;
            why = "token expired";
        }
    }
    cJSON_Delete(root);
    return why;
}

// ---- Session task ------------------------------------------------------------

typedef struct {
    char *text;
} ex_out_t;

// Send what units and discovery asked for, ask kb_core to poll units whose
// state changed, and time out replies that didn't come. Returns a reason to
// close the connection, or NULL.
static const char *service(ex_session_t *S)
{
    ex_out_t out[2 * MAX_DEVICES + 1];
    int k = 0;
    int64_t now = now_ms();
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        ex_dev_t *d = &s_devs[i];
        // kb_core frees a unit only after close(), which takes s_lock, so
        // d->unit is valid while the lock is held; request_poll takes no lock.
        if (d->unit && (d->push_pending || d->info_pending)) {
            kb_unit_request_poll(d->unit);
        }
        d->push_pending = false;
        if (d->get_id && now - d->get_ms > STATUS_WAIT_MS) {
            d->get_id = 0;
            d->listing = false;
            S->missed_gets++;
        }
        if (d->set_id && now - d->set_ms > ACK_WAIT_MS) {
            d->set_id = 0;
            d->set_ok = false;
            d->set_code = -2;
            d->set_seq++;
        }
        if (d->get_wanted && !d->get_id) {
            d->get_wanted = false;
            d->get_id = next_id(S);
            d->get_ms = now;
            out[k++].text = ex_req_get(d->get_id, d->device);
        }
        if (d->set_data && !d->set_id) {
            d->set_id = next_id(S);
            d->set_ms = now;
            d->ctl_ms = now;
            out[k++].text = ex_req_set(d->set_id, d->device, d->set_data);
            cJSON_Delete(d->set_data);
            d->set_data = NULL;
        }
    }
    if (s_list_wanted && !S->list_id && !S->list_pending) {
        S->list_id = next_id(S);
        S->list_sent_ms = now;
        out[k++].text = ex_req_list(S->list_id);
    }
    if (S->list_id && now - S->list_sent_ms > REPLY_WAIT_MS) {
        ESP_LOGW(TAG, "Exosite: no device list from the cloud");
        S->list_id = 0;
        s_list_wanted = false;
        s_list_seq++;
    }
    if (S->list_pending) {
        bool reading = false;
        for (int i = 0; i < s_n_devs && !reading; i++) {
            reading = s_devs[i].listing;
        }
        if (!reading || now > S->list_deadline) {
            S->list_pending = false;
            s_list_wanted = false;
            s_list_ms = now;
            s_list_seq++;
        }
    }
    unlock();

    const char *why = NULL;
    for (int i = 0; i < k; i++) {
        if (out[i].text && !why && !ws_send(S, out[i].text)) {
            why = "could not send a request";
        } else if (why) {
            free(out[i].text);
        }
    }
    if (!why && S->missed_gets >= MISSED_GETS_MAX) {
        why = "no reply from the cloud";
    }
    return why;
}

// While connected. Returns why the connection ended.
static const char *run_connected(ex_session_t *S)
{
    int64_t idle_since = 0;
    S->missed_gets = 0;
    for (;;) {
        if (S->stop) {
            return "stopping";
        }
        const char *why = service(S);
        if (why) {
            return why;
        }
        int n = ws_read(S, READ_SLICE_MS);
        if (n < 0) {
            return "connection closed";
        }
        if (n > 0) {
            why = handle_msg(S, S->rx, n);
            if (why) {
                return why;
            }
        }
        xEventGroupClearBits(S->ev, EV_WAKE);
        int64_t now = now_ms();
        lock();
        bool needed = s_units_open > 0 || s_list_wanted || S->list_pending;
        unlock();
        if (needed) {
            idle_since = 0;
        } else if (!idle_since) {
            idle_since = now;
        } else if (now - idle_since > IDLE_CLOSE_MS) {
            S->idle_close = true;
            return "no Exosite unit left";
        }
    }
}

static bool token_expiring(const ex_session_t *S)
{
    return S->token_exp && kb_core_clock_synced() && (int64_t)time(NULL) > S->token_exp - TOKEN_MARGIN_S;
}

static void drop_token(ex_session_t *S)
{
    wipe_free(S->token);
    S->token = NULL;
    S->token_exp = 0;
    save_token(S->user, S->app, NULL);
}

// With a TLS slot held: sign in when there's no usable token, open the
// WebSocket and log in on it. ESP_ERR_INVALID_ARG only when the password
// was refused.
static esp_err_t session_connect(ex_session_t *S, char *err, size_t len)
{
    for (int attempt = 0; attempt < 2 && !S->stop; attempt++) {
        bool fresh = false;
        if (!S->token || token_expiring(S)) {
            char *t;
            esp_err_t e = session_login(S->host, S->user, S->pass, &t, err, len);
            if (e != ESP_OK) {
                return e;
            }
            wipe_free(S->token);
            S->token = t;
            S->token_exp = ex_token_expiry(t);
            fresh = true;
            save_token(S->user, S->app, t);
        }
        esp_err_t e = ws_open(S, err, len);
        if (e != ESP_OK) {
            return e == ESP_ERR_INVALID_ARG ? ESP_FAIL : e;
        }
        int id = next_id(S);
        if (!ws_send(S, ex_req_login(id, S->token))) {
            ws_close(S);
            snprintf(err, len, "could not send the login");
            return ESP_FAIL;
        }
        bool got = false, ok = false;
        int code = 0;
        int64_t until = now_ms() + REPLY_WAIT_MS;
        while (!got && now_ms() < until && !S->stop) {
            int n = ws_read(S, 500);
            if (n < 0) {
                break;
            }
            cJSON *root;
            ex_msg_t m;
            if (n > 0 && ex_parse_msg(S->rx, (size_t)n, &root, &m)) {
                if (m.kind == EX_MSG_REPLY && m.id == id) {
                    got = true;
                    ok = m.ok;
                    code = m.code;
                }
                cJSON_Delete(root);
            }
        }
        if (got && ok) {
            return ESP_OK;
        }
        ws_close(S);
        if (!got) {
            snprintf(err, len, "no reply to the login");
            return ESP_FAIL;
        }
        // A refused token: a stored one gets a second try with a new sign-in.
        drop_token(S);
        if (fresh) {
            snprintf(err, len, "login refused (code %d)", code);
            return ESP_FAIL;
        }
    }
    return ESP_FAIL;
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
    ex_session_t *S = arg;
    char err[KB_ERR_LEN] = "";
    uint32_t backoff_s = 0;

    // Connected only while units or discovery need it: an account without
    // units keeps no connection (user's decision, 2026-12-19). Its login
    // was checked when it signed in, and discovery connects to list devices.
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
        task_state(S, KB_ACCOUNT_CONNECTING, NULL);
        esp_err_t r;
        int64_t up_at = 0;
        const char *why = "";
        if (!kb_core_tls_acquire(30000)) {
            snprintf(err, sizeof(err), "no TLS slot free");
            r = ESP_ERR_TIMEOUT;
        } else {
            // The slot covers the sign-in, then the permanent connection
            // until it closes.
            r = session_connect(S, err, sizeof(err));
            if (r == ESP_OK) {
                if (!S->stack_logged) {
                    // The handshakes are the deepest this task goes; report
                    // the margin once, to size CONFIG_KB_INT_EXOSITE_SESSION_STACK.
                    S->stack_logged = true;
                    ESP_LOGI(TAG, "Exosite: session task stack %u bytes unused",
                             (unsigned)uxTaskGetStackHighWaterMark(NULL));
                }
                lock();
                S->connected = true;
                S->failed = false;
                s_list_wanted = true; // also subscribes to every device's changes
                unlock();
                task_state(S, KB_ACCOUNT_CONNECTED, NULL);
                ESP_LOGI(TAG, "Exosite: connected to %s", S->host);
                up_at = now_ms();
                why = run_connected(S);
                ESP_LOGI(TAG, "Exosite: cloud connection closed: %s", why);
                lock();
                S->connected = false;
                S->list_id = 0;
                S->list_pending = false;
                devs_disconnected();
                unlock();
                ws_close(S);
                if (S->token_bad) {
                    S->token_bad = false;
                    drop_token(S);
                }
            }
            kb_core_tls_release();
        }
        if (S->stop) {
            break;
        }
        if (r == ESP_OK) {
            if (S->idle_close) {
                S->idle_close = false;
                backoff_s = 0;
                continue;
            }
            if (now_ms() - up_at >= STABLE_MS) {
                // An ordinary drop: reconnect at once.
                backoff_s = 0;
                task_state(S, KB_ACCOUNT_CONNECTING, NULL);
                xEventGroupWaitBits(S->ev, EV_STOP, pdFALSE, pdFALSE, pdMS_TO_TICKS(2000));
                continue;
            }
            snprintf(err, sizeof(err), "connection dropped at once (%.32s)", why);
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
            ESP_LOGW(TAG, "Exosite: sign-in rejected (%s); sign in again in the settings", err);
            continue;
        }
        backoff_s = backoff_s ? (backoff_s * 2 > BACKOFF_MAX_S ? BACKOFF_MAX_S : backoff_s * 2) : BACKOFF_FIRST_S;
        task_state(S, KB_ACCOUNT_ERROR, err);
        ESP_LOGW(TAG, "Exosite: %s; retrying in %" PRIu32 " s", err, backoff_s);
        if (kb_retry_wait(S->ev, EV_STOP, backoff_s)) {
            backoff_s = 0;
        }
    }
    xSemaphoreGive(S->done);
    vTaskDelete(NULL);
}

// ---- Account ------------------------------------------------------------------

esp_err_t ex_sign_in(const char *user, const char *password, cJSON *doc, char *err, size_t err_len)
{
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "email and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    if (!ensure_lock()) {
        return ESP_ERR_NO_MEM;
    }
    if (!kb_core_tls_acquire(20000)) {
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    // The first app whose solution takes the login is the account's.
    esp_err_t r = ESP_ERR_INVALID_ARG;
    bool all_rejected = true;
    for (int i = 0; i < EX_N_APPS; i++) {
        char *token = NULL;
        esp_err_t e = session_login(EX_APPS[i].host, user, password, &token, err, err_len);
        if (e == ESP_OK) {
            cJSON_DeleteItemFromObjectCaseSensitive(doc, "app");
            cJSON_AddStringToObject(doc, "app", EX_APPS[i].app);
            save_token(user, EX_APPS[i].app, token);
            wipe_free(token);
            r = ESP_OK;
            break;
        }
        if (e != ESP_ERR_INVALID_ARG) {
            all_rejected = false;
            r = e;
        }
    }
    kb_core_tls_release();
    if (r != ESP_OK && all_rejected) {
        snprintf(err, err_len, "email or password rejected");
        r = ESP_ERR_INVALID_ARG;
    }
    if (r == ESP_OK) {
        lock();
        s_rejected = false;
        unlock();
    }
    return r;
}

static void session_free(ex_session_t *S)
{
    vEventGroupDelete(S->ev);
    vSemaphoreDelete(S->done);
    wipe_free(S->user);
    wipe_free(S->pass);
    wipe_free(S->token);
    free(S->rx);
    free(S);
}

esp_err_t ex_session_start(const char *user, const char *password, const char *app)
{
    if (!ensure_lock()) {
        return ESP_ERR_NO_MEM;
    }
    ex_session_stop(); // a second start replaces the first
    if (!user || !user[0] || !password) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *host = ex_app_host(app);
    if (!host) {
        ESP_LOGW(TAG, "Exosite: the account's app \"%s\" is not known to this version", app ? app : "");
        set_state(KB_ACCOUNT_ERROR, "Unknown app; sign in again");
        return ESP_ERR_NOT_SUPPORTED;
    }

    ex_session_t *S = calloc(1, sizeof(*S));
    if (!S) {
        return ESP_ERR_NO_MEM;
    }
    S->ev = xEventGroupCreate();
    S->done = xSemaphoreCreateBinary();
    S->user = strdup(user);
    S->pass = strdup(password);
    snprintf(S->app, sizeof(S->app), "%s", app);
    snprintf(S->host, sizeof(S->host), "%s", host);
    S->next_id = 10;
    if (!S->ev || !S->done || !S->user || !S->pass) {
        if (S->ev) {
            vEventGroupDelete(S->ev);
        }
        if (S->done) {
            vSemaphoreDelete(S->done);
        }
        wipe_free(S->user);
        wipe_free(S->pass);
        free(S);
        return ESP_ERR_NO_MEM;
    }
    // The token stored by the last sign-in, if it is this login's.
    cJSON *tok = kb_core_account_tokens_load(EX_INTEGRATION_ID);
    const char *tu = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok, "user"));
    const char *ta = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok, "app"));
    const char *tt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tok, "token"));
    if (tu && ta && tt && tt[0] && !strcmp(tu, user) && !strcmp(ta, app)) {
        S->token = strdup(tt);
        S->token_exp = S->token ? ex_token_expiry(S->token) : 0;
    }
    cJSON_Delete(tok);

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

void ex_session_stop(void)
{
    if (!s_lock) {
        return;
    }
    lock();
    ex_session_t *S = s_sess;
    s_sess = NULL;
    bool running = S && S->running;
    if (S) {
        S->stop = true;
    }
    unlock();
    if (S && !running) {
        session_free(S);
    } else if (S) {
        xEventGroupSetBits(S->ev, EV_STOP);
        // The task may be in the middle of a sign-in or a connect.
        if (xSemaphoreTake(S->done, pdMS_TO_TICKS(60000)) == pdTRUE) {
            session_free(S);
        } else {
            // Left to the task, which only ends: freeing it now could pull
            // the session from under a call still running.
            ESP_LOGE(TAG, "Exosite: the session task did not stop");
        }
    }
    lock();
    for (int i = 0; i < s_n_devs; i++) {
        s_devs[i].listed = false;
    }
    devs_prune();
    s_list_ms = 0;
    s_list_wanted = false;
    s_list_seq++;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

typedef struct {
    char device[EX_DEVICE_LEN];
    char name[64];
    ex_info_t info;
    bool info_valid;
} ex_snapshot_t;

esp_err_t ex_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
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
        unlock();
        if (unread) {
            lock();
            const char *why = s_state_err[0] ? s_state_err : "no answer";
            ESP_LOGW(TAG, "Exosite: device list not refreshed: %s", why);
            unlock();
        }
    }

    ex_snapshot_t *snap = NULL;
    int n = 0;
    lock();
    if (s_n_devs) {
        snap = calloc((size_t)s_n_devs, sizeof(*snap));
    }
    for (int i = 0; snap && i < s_n_devs; i++) {
        const ex_dev_t *d = &s_devs[i];
        if (!d->listed) {
            continue;
        }
        ex_snapshot_t *s = &snap[n++];
        strcpy(s->device, d->device);
        strcpy(s->name, d->name);
        s->info = d->info;
        s->info_valid = d->info_valid;
    }
    unlock();

    for (int i = 0; i < n; i++) {
        const ex_snapshot_t *s = &snap[i];
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        char local[EX_LOCAL_ID_MAX + 1];
        ex_local_id(s->device, local);
        snprintf(c.id, sizeof(c.id), EX_INTEGRATION_ID ":%s", local);
        snprintf(c.name, sizeof(c.name), "%s", s->name[0] ? s->name : s->info.model[0] ? s->info.model : s->device);
        snprintf(c.protocol, sizeof(c.protocol), "%s", EX_PROTOCOL_NAME);
        snprintf(c.model, sizeof(c.model), "%s", s->info.model);
        snprintf(c.firmware, sizeof(c.firmware), "%s", s->info.firmware);
        snprintf(c.mac, sizeof(c.mac), "%s", s->info.mac);
        c.kind = s->info_valid ? ex_kind(&s->info) : KB_KIND_UNKNOWN;
        // Every device on the account is listed; only dehumidifiers whose
        // fields are known can be added.
        c.status = s->info_valid && ex_supported(&s->info) ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
        c.cloud = true;
        c.cfg = cJSON_CreateObject();
        if (c.cfg) {
            cJSON_AddStringToObject(c.cfg, "device", s->device);
        }
        found(&c, ctx);
    }
    free(snap);
    // An empty list that couldn't be read is not an account without devices.
    return unread && !n ? ESP_FAIL : ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t ex_unit_open(kb_unit_t *unit, const char *device, ex_unit_t **out)
{
    if (!ensure_lock()) {
        return ESP_ERR_NO_MEM;
    }
    ex_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    snprintf(u->device, sizeof(u->device), "%s", device);
    ex_info_t info = {0};
    bool info_valid = false;
    lock();
    ex_dev_t *d = dev_add(device);
    if (d) {
        d->unit = unit;
        info_valid = d->info_valid;
        info = d->info;
        if (!d->st_valid) {
            d->get_wanted = true;
        }
        s_units_open++;
        wake_locked();
    }
    unlock();
    if (!d) {
        kb_unit_set_error(unit, "Too many Exosite devices (at most %d)", MAX_DEVICES);
        free(u);
        return ESP_ERR_NO_MEM;
    }
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, info_valid && info.mac[0] ? info.mac : NULL, EX_PROTOCOL_NAME,
                     info_valid && info.firmware[0] ? info.firmware : NULL,
                     info_valid && info.model[0] ? info.model : NULL);
    kb_unit_set_identity(unit, info_valid && info.brand[0] ? info.brand : NULL, NULL, NULL);
    *out = u;
    return ESP_OK;
}

void ex_unit_close(ex_unit_t *u)
{
    if (!u) {
        return;
    }
    lock();
    ex_dev_t *d = dev_find(u->device);
    if (d && d->unit == u->unit) {
        d->unit = NULL;
        d->poll_waiting = false;
        d->push_pending = false;
        cJSON_Delete(d->set_data);
        d->set_data = NULL;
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

// The session connects only once its first unit opens, so that unit's
// first poll comes while it does. A poll waits for a connection whose
// attempt hasn't failed yet, rather than count as a failure. s_lock held;
// returns with it held.
static void wait_for_connect_locked(void)
{
    if (s_sess && !s_sess->running) {
        wake_locked(); // it had no memory to start, perhaps
    }
    for (int i = 0; i < FIRST_CONNECT_WAIT_MS / 100; i++) {
        ex_session_t *S = s_sess;
        if (!S || !S->running || S->connected || S->failed || S->stop) {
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
        snprintf(why, len, "Exosite account not signed in");
        return false;
    }
    if (!s_sess->connected) {
        snprintf(why, len, "Exosite cloud not connected%s%.34s", s_state_err[0] ? ": " : "", s_state_err);
        return false;
    }
    return true;
}

// Model, firmware and MAC not yet handed to kb_core (s_lock held).
static bool take_info_locked(ex_dev_t *d, ex_info_t *info)
{
    if (!d->info_pending || !d->info_valid) {
        return false;
    }
    d->info_pending = false;
    *info = d->info;
    return true;
}

static esp_err_t poll_done(ex_unit_t *u, bool info, const ex_info_t *i, bool online)
{
    if (info) {
        kb_unit_set_info(u->unit, NULL, i->mac[0] ? i->mac : NULL, NULL, i->firmware[0] ? i->firmware : NULL,
                         i->model[0] ? i->model : NULL);
        kb_unit_set_identity(u->unit, i->brand[0] ? i->brand : NULL, NULL, NULL);
    }
    kb_unit_set_via_cloud(u->unit, true);
    if (!online) {
        kb_unit_set_error(u->unit, "The device is offline in the Exosite cloud");
        return ESP_FAIL;
    }
    return ESP_OK;
}

#define STATUS_STALE_MS 180000 // a missed reply is forgiven while the last status is this recent

esp_err_t ex_unit_poll(ex_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    char why[KB_ERR_LEN];
    ex_info_t info;
    bool take = false, online = true;
    lock();
    wait_for_connect_locked();
    if (!session_up(why, sizeof(why))) {
        unlock();
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    ex_dev_t *d = dev_find(u->device);
    if (!d) {
        unlock();
        kb_unit_set_error(u->unit, "Not on the Exosite account");
        return ESP_ERR_NOT_FOUND;
    }
    if (d->st_valid && d->info_valid && now_ms() - d->st_ms < STATUS_FRESH_MS && d->st_ms > d->ctl_ms) {
        // The cloud pushes every change: a recent status stands.
        ex_to_kb(&d->info, &d->st, state, caps);
        take = take_info_locked(d, &info);
        online = d->info.connected != 0;
        unlock();
        return poll_done(u, take, &info, online);
    }
    uint32_t seq = d->st_seq;
    d->poll_waiting = true;
    d->get_wanted = true;
    wake();
    unlock();

    bool got = false, up = true;
    int64_t until = now_ms() + STATUS_WAIT_MS + 1000;
    while (!got && up && now_ms() < until) {
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
        d = dev_find(u->device);
        got = d && d->st_seq != seq;
        up = s_sess && s_sess->connected;
        unlock();
    }
    int64_t age = -1;
    lock();
    d = dev_find(u->device);
    if (d) {
        d->poll_waiting = false;
        if (d->st_valid) {
            age = now_ms() - d->st_ms;
        }
        if (!got && age >= 0 && age < STATUS_STALE_MS) {
            got = true; // one reply lost: the last status is recent enough to stand
        }
        if (got && d->st_valid && d->info_valid) {
            ex_to_kb(&d->info, &d->st, state, caps);
            take = take_info_locked(d, &info);
            online = d->info.connected != 0;
        } else {
            got = false;
        }
    }
    unlock();
    if (got) {
        return poll_done(u, take, &info, online);
    }
    if (!up) {
        kb_unit_set_error(u->unit, "Exosite cloud connection lost");
    } else if (age >= 0) {
        kb_unit_set_error(u->unit, "No status from the Exosite cloud for %d s", (int)(age / 1000));
    } else {
        kb_unit_set_error(u->unit, "No status from the Exosite cloud");
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t ex_unit_apply(ex_unit_t *u, const kb_state_t *current, const kb_change_t *chg)
{
    char why[KB_ERR_LEN];
    cJSON *data = cJSON_CreateObject();
    if (!data) {
        return ESP_ERR_NO_MEM;
    }
    lock();
    if (!session_up(why, sizeof(why))) {
        unlock();
        cJSON_Delete(data);
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    ex_dev_t *d = dev_find(u->device);
    if (!d || !d->info_valid) {
        unlock();
        cJSON_Delete(data);
        kb_unit_set_error(u->unit, "Device not read from the Exosite cloud yet");
        return ESP_ERR_INVALID_STATE;
    }
    int n = ex_change_to_set(&d->info, chg, data);
    if (!n) {
        unlock();
        cJSON_Delete(data);
        return ESP_OK; // nothing this device has
    }
    char *txt = cJSON_PrintUnformatted(data);
    cJSON_Delete(d->set_data);
    d->set_data = data; // the session task sends and frees it
    uint32_t seq = d->set_seq;
    wake();
    unlock();

    bool done = false, up = true, ok = false;
    int code = 0;
    int64_t until = now_ms() + ACK_WAIT_MS + 2000;
    while (!done && up && now_ms() < until) {
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
        d = dev_find(u->device);
        done = d && d->set_seq != seq;
        if (done) {
            ok = d->set_ok;
            code = d->set_code;
        }
        up = s_sess && s_sess->connected;
        unlock();
    }
    if (!done) {
        lock();
        d = dev_find(u->device);
        if (d && d->set_data == data) {
            d->set_data = NULL; // never sent
            cJSON_Delete(data);
        }
        unlock();
    }
    esp_err_t r;
    if (done && ok) {
        ESP_LOGI(TAG_POLL, "%s: set %s", kb_unit_id(u->unit), txt ? txt : "");
        r = ESP_OK;
    } else if (!up) {
        kb_unit_set_error(u->unit, "Exosite cloud connection lost while sending a command");
        r = ESP_ERR_INVALID_STATE;
    } else if (!done || code == -2) {
        kb_unit_set_error(u->unit, "No answer from the Exosite cloud to a command");
        r = ESP_ERR_TIMEOUT;
    } else {
        kb_unit_set_error(u->unit, "The Exosite cloud refused the command (code %d)", code);
        r = ESP_FAIL;
    }
    free(txt);
    return r;
}
