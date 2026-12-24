// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Hitachi cloud session. See hitachi_session.h and
// docs/hitachi-protocols.md.
//
// Tasks and locks:
// - The session task signs in, reads the device list, gets AWS credentials
//   and runs the MQTT client; it alone creates and destroys the client.
// - esp-mqtt's own task calls mqtt_event(), which files replies into the
//   thing table under s_lock and wakes the session task. It runs with the
//   client's API lock held, so nobody may call an esp_mqtt_* function while
//   holding s_lock.
// - Unit tasks (poll, apply) publish through publish(), which holds
//   s_mqtt_lock (never together with s_lock) so the client can't be
//   destroyed under them.
// - s_auth serialises Cognito sign-in and refresh between the session task,
//   discovery and sign-in.

#include "hitachi_session.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_transport_ws.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hitachi_https.h"
#include "hitachi_proto.h"
#include "hitachi_sigv4.h"
#include "kb_core.h"
#include "kb_retry.h"
#include "mqtt_client.h"
#include "sdkconfig.h"

static const char *TAG = "cloud";
static const char *TAG_POLL = "poll";

#define MAX_THINGS CONFIG_KB_INT_HITACHI_MAX_THINGS

#define HTTP_TIMEOUT_MS 10000
#define MQTT_CONNECT_TIMEOUT_MS 30000
#define SUBSCRIBE_TIMEOUT_MS 15000
#define FIRST_CONNECT_WAIT_MS 30000 // a poll waits this long for a session still connecting
#define STATUS_WAIT_MS 10000      // a poll waits this long for the status reply
#define ACK_WAIT_MS 5000          // a command waits at most this long for its control reply
#define STATUS_FRESH_MS 20000     // a status this recent answers a poll without asking
#define STATUS_STALE_MS 180000    // a missed reply is forgiven while the last status is this recent
#define SILENCE_LIMIT_MS 600000   // no message for this long: the connection is dead (as the reference)
#define IDLE_CLOSE_MS 60000       // no unit for this long: close the connection
#define STABLE_MS 60000           // a connection that lasted this long dropped for an ordinary reason
#define BACKOFF_FIRST_S 30
#define BACKOFF_MAX_S 600
#define RX_MAX 4096               // largest message accepted
#define COGNITO_MAX_REPLY 8192
#define DEVICES_MAX_REPLY 24576

#define EV_WAKE BIT0       // units or work changed
#define EV_STOP BIT1
#define EV_MQTT_UP BIT2
#define EV_MQTT_DOWN BIT3
#define EV_SUBSCRIBED BIT4
#define EV_SUB_FAILED BIT5
#define EV_PUSH BIT6       // replies to report

typedef struct {
    char thing[HI_THING_LEN];
    char name[64];
    int type;
    bool listed;              // in the last device list
    hi_status_t status;
    bool status_valid;
    int64_t status_ms;        // uptime of the last status reply
    uint32_t status_seq;
    hi_registration_t reg;
    bool reg_valid;
    int64_t ctl_ms;           // uptime of the last control sent
    int64_t ack_task;         // TaskID of the last control reply, -1 when it had none
    uint32_t ack_seq;
    kb_unit_t *unit;          // the open unit, or NULL
    bool poll_waiting;        // a poll waits for a status reply and reports it itself
    bool push_pending;        // a status reply the session task has to report
    bool info_pending;        // model and firmware to hand to kb_core
    bool refresh_wanted;      // ask for the status (after a control reply)
    bool hello_sent;          // registration and status asked for on this connection
} hi_thing_t;

typedef struct {
    TaskHandle_t task;
    EventGroupHandle_t ev;
    SemaphoreHandle_t done;
    volatile bool stop;       // set under s_lock
    bool running;             // the session task exists (s_lock)
    bool rejected;            // the login was refused: no task until the next sign-in (s_lock)
    bool failed;              // the last attempt failed; cleared once connected (s_lock)
    esp_mqtt_client_handle_t mqtt; // this session's client (s_mqtt_lock)
    bool connected;           // MQTT up and subscribed (s_lock)
    bool idle_close;          // the connection closed because no unit needs it
    bool stack_logged;
    int64_t last_rx_ms;       // s_lock
    uint32_t task_id;         // s_lock
    int refused;              // MQTT CONNACK refusal code (MQTT task)
    // Reassembly of messages longer than the client's buffer (MQTT task).
    char *rx;
    int rx_total;
    int rx_len;
    bool rx_drop;
    int rx_topic_len;
    char rx_topic[HI_IDENTITY_LEN + HI_THING_LEN + 32];
} hi_session_t;

struct hi_unit {
    kb_unit_t *unit;
    char thing[HI_THING_LEN];
};

static portMUX_TYPE s_init_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_lock;      // things, s_sess, session fields shared with the MQTT task
static SemaphoreHandle_t s_auth;      // the login and tokens
static SemaphoreHandle_t s_mqtt_lock; // s_mqtt and s_prefix

// s_lock
static hi_thing_t *s_things;
static int s_n_things;
static hi_session_t *s_sess;
static int s_units_open;
static bool s_host_account;
static int64_t s_list_ms;
static char s_state_err[KB_ERR_LEN];

// s_auth
static char *s_user;
static char *s_pass;
static char *s_refresh;
static char *s_access;
static char *s_id_token;
static int64_t s_token_exp_ms;
static bool s_login_rejected; // the password was refused: don't send it again until the next sign-in

// s_mqtt_lock
static esp_mqtt_client_handle_t s_mqtt;
static char s_prefix[HI_IDENTITY_LEN];

// Session task only. ESP-IDF's WebSocket client sends "Host: <host>:443",
// so that is what gets signed first; a refused upgrade switches forms.
static bool s_sign_port = true;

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

static char *dup(const char *s)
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
    kb_core_account_set_state(HI_INTEGRATION_ID, state, err);
}

// ---- Thing table (s_lock) -------------------------------------------------

static hi_thing_t *thing_find(const char *thing)
{
    for (int i = 0; i < s_n_things; i++) {
        if (!strcmp(s_things[i].thing, thing)) {
            return &s_things[i];
        }
    }
    return NULL;
}

// Pointers into the table are valid only while s_lock is held.
static hi_thing_t *thing_add(const char *thing)
{
    hi_thing_t *t = thing_find(thing);
    if (t || s_n_things >= MAX_THINGS || strlen(thing) >= HI_THING_LEN) {
        return t;
    }
    hi_thing_t *n = realloc(s_things, (size_t)(s_n_things + 1) * sizeof(*n));
    if (!n) {
        return NULL;
    }
    s_things = n;
    t = &s_things[s_n_things++];
    memset(t, 0, sizeof(*t));
    strcpy(t->thing, thing);
    t->ack_task = -1;
    return t;
}

// Drop things that neither the device list nor a unit needs.
static void things_prune(void)
{
    int w = 0;
    for (int r = 0; r < s_n_things; r++) {
        if (s_things[r].listed || s_things[r].unit) {
            if (w != r) {
                s_things[w] = s_things[r];
            }
            w++;
        }
    }
    s_n_things = w;
    if (!w) {
        free(s_things);
        s_things = NULL;
    }
}

static void fill_locked(const hi_thing_t *t, kb_state_t *state, kb_caps_t *caps)
{
    hi_status_to_kb(&t->status, t->reg_valid ? &t->reg : NULL, s_host_account, state, caps);
}

// From the session task: a session being stopped no longer speaks for the
// account, which may already be signed out or signed in again.
static void task_state(hi_session_t *S, kb_account_state_t state, const char *err)
{
    if (!S->stop) {
        set_state(state, err);
    }
}

static void session_task(void *arg);

// The session task runs only while units are open, so an account without
// units holds no task, no stack and no connection; it starts here when the
// first unit opens, which kb_core does once the network is up. s_lock held.
static void wake_locked(void)
{
    hi_session_t *S = s_sess;
    if (!S) {
        return;
    }
    if (!S->running && !S->stop && !S->rejected && s_units_open > 0) {
        if (xTaskCreate(session_task, "kb_hitachi", CONFIG_KB_INT_HITACHI_SESSION_STACK, S, 4, &S->task) == pdPASS) {
            S->running = true;
        } else {
            ESP_LOGE(TAG, "Hitachi: no memory for the session task");
        }
    }
    xEventGroupSetBits(S->ev, EV_WAKE);
}

// ---- Cognito (callers hold a TLS slot) ---------------------------------------

static esp_err_t cognito_call(const char *host, const char *target, const char *body, int timeout_ms, int *status,
                              char **resp)
{
    const hi_header_t h[] = {
        {"X-Amz-Target", target},
        {"Content-Type", HI_COGNITO_CONTENT_TYPE},
        {"Accept", "application/json"},
    };
    return hi_https_post(host, "/", h, 3, body, COGNITO_MAX_REPLY, timeout_ms, status, resp);
}

// InitiateAuth with `body`, which this frees: it may hold the password.
static hi_auth_result_t initiate_auth(char *body, hi_tokens_t *t, int timeout_ms, char *err, size_t len)
{
    memset(t, 0, sizeof(*t));
    if (!body) {
        snprintf(err, len, "out of memory");
        return HI_AUTH_ERROR;
    }
    int status = 0;
    char *resp = NULL;
    esp_err_t e = cognito_call(HI_COGNITO_IDP_HOST, HI_TARGET_INITIATE_AUTH, body, timeout_ms, &status, &resp);
    wipe_free(body);
    if (e != ESP_OK) {
        snprintf(err, len, "sign-in service not reachable (%s)", esp_err_to_name(e));
        return HI_AUTH_ERROR;
    }
    hi_auth_result_t r = hi_cognito_parse_auth(status, resp, t, err, len);
    wipe_free(resp);
    return r;
}

// Keep only what a later start needs: the refresh token, with the user it
// belongs to. Access tokens last an hour and are fetched again.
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
    if (kb_core_account_tokens_save(HI_INTEGRATION_ID, doc) != ESP_OK) {
        ESP_LOGW(TAG, "Hitachi: could not store the sign-in token");
    }
    cJSON_Delete(doc);
}

static void auth_clear_locked(void)
{
    wipe_free(s_user);
    wipe_free(s_pass);
    wipe_free(s_refresh);
    wipe_free(s_access);
    wipe_free(s_id_token);
    s_user = s_pass = s_refresh = s_access = s_id_token = NULL;
    s_token_exp_ms = 0;
    s_login_rejected = false;
}

// Make sure the access and ID tokens are good for another minute: refresh
// them with the refresh token, and sign in with the password only when that
// is refused, so reconnects don't hammer Cognito with password logins.
// ESP_ERR_INVALID_ARG: the login is rejected.
static esp_err_t auth_ensure_locked(int timeout_ms, char *err, size_t len)
{
    if (s_id_token && s_access && now_ms() < s_token_exp_ms - 60000) {
        return ESP_OK;
    }
    hi_tokens_t t;
    hi_auth_result_t r = HI_AUTH_REJECTED;
    if (s_refresh) {
        r = initiate_auth(hi_cognito_refresh_body(s_refresh), &t, timeout_ms, err, len);
        if (r == HI_AUTH_REJECTED || r == HI_AUTH_CHALLENGE) {
            ESP_LOGI(TAG, "Hitachi: the stored sign-in expired (%s); signing in with the password", err);
            wipe_free(s_refresh);
            s_refresh = NULL;
        } else if (r != HI_AUTH_OK) {
            return ESP_FAIL;
        }
    }
    if (r != HI_AUTH_OK) {
        if (!s_user || !s_user[0] || !s_pass) {
            snprintf(err, len, "not signed in");
            return ESP_ERR_INVALID_ARG;
        }
        if (s_login_rejected) {
            snprintf(err, len, "sign-in rejected");
            return ESP_ERR_INVALID_ARG;
        }
        r = initiate_auth(hi_cognito_password_body(s_user, s_pass), &t, timeout_ms, err, len);
        if (r == HI_AUTH_REJECTED || r == HI_AUTH_CHALLENGE) {
            s_login_rejected = true;
            return ESP_ERR_INVALID_ARG;
        }
        if (r != HI_AUTH_OK) {
            return ESP_FAIL;
        }
    }
    wipe_free(s_access);
    wipe_free(s_id_token);
    s_access = t.access_token;
    s_id_token = t.id_token;
    s_token_exp_ms = now_ms() + (int64_t)t.expires_in * 1000;
    if (t.refresh_token) {
        wipe_free(s_refresh);
        s_refresh = t.refresh_token;
        save_tokens(s_user, s_refresh);
    }
    return ESP_OK;
}

// Copies of the current tokens (wipe_free them). `access` may be NULL.
static esp_err_t auth_tokens(uint32_t wait_ms, int timeout_ms, char **id_token, char **access, char *err, size_t len)
{
    *id_token = NULL;
    if (access) {
        *access = NULL;
    }
    if (xSemaphoreTake(s_auth, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        snprintf(err, len, "sign-in busy");
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t e = auth_ensure_locked(timeout_ms, err, len);
    if (e == ESP_OK) {
        *id_token = dup(s_id_token);
        if (access) {
            *access = dup(s_access);
        }
        if (!*id_token || (access && !*access)) {
            wipe_free(*id_token);
            *id_token = NULL;
            if (access) {
                wipe_free(*access);
                *access = NULL;
            }
            snprintf(err, len, "out of memory");
            e = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(s_auth);
    return e;
}

// The service refused a token: fetch new ones next time.
static void auth_invalidate(void)
{
    xSemaphoreTake(s_auth, portMAX_DELAY);
    s_token_exp_ms = 0;
    xSemaphoreGive(s_auth);
}

static esp_err_t cognito_failed(int status, const char *resp, char *err, size_t len)
{
    if (hi_cognito_error(status, resp, err, len) == HI_AUTH_REJECTED) {
        auth_invalidate();
    }
    return ESP_FAIL;
}

static esp_err_t fetch_identity(const char *access, hi_identity_t *out, char *err, size_t len)
{
    char *body = hi_cognito_get_user_body(access);
    if (!body) {
        snprintf(err, len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int status = 0;
    char *resp = NULL;
    esp_err_t e = cognito_call(HI_COGNITO_IDP_HOST, HI_TARGET_GET_USER, body, HTTP_TIMEOUT_MS, &status, &resp);
    wipe_free(body);
    if (e != ESP_OK) {
        snprintf(err, len, "user record not reachable (%s)", esp_err_to_name(e));
        return e;
    }
    if (status != 200) {
        e = cognito_failed(status, resp, err, len);
    } else if (!hi_parse_get_user(resp, out)) {
        snprintf(err, len, "no identity in the user record");
        e = ESP_FAIL;
    }
    free(resp);
    return e;
}

static esp_err_t fetch_credentials(const hi_identity_t *id, const char *id_token, hi_aws_creds_t *out, char *err,
                                   size_t len)
{
    char *body = hi_cognito_credentials_body(id->identity_id, id_token);
    if (!body) {
        snprintf(err, len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    int status = 0;
    char *resp = NULL;
    esp_err_t e =
        cognito_call(HI_COGNITO_IDENTITY_HOST, HI_TARGET_GET_CREDENTIALS, body, HTTP_TIMEOUT_MS, &status, &resp);
    wipe_free(body);
    if (e != ESP_OK) {
        snprintf(err, len, "credentials not reachable (%s)", esp_err_to_name(e));
        return e;
    }
    if (status != 200) {
        e = cognito_failed(status, resp, err, len);
    } else if (!hi_parse_credentials(resp, out)) {
        snprintf(err, len, "no credentials in the reply");
        e = ESP_FAIL;
    }
    wipe_free(resp);
    return e;
}

// GetAllDevice, merged into the thing table.
static esp_err_t fetch_devices(const char *id_token, int timeout_ms, char *err, size_t len)
{
    size_t n = strlen(id_token) + 8;
    char *bearer = malloc(n);
    if (!bearer) {
        snprintf(err, len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    snprintf(bearer, n, "Bearer %s", id_token);
    const hi_header_t h[] = {
        {"Authorization", bearer},
        {"Content-Type", "application/json"},
        {"Accept", "application/json"},
    };
    int status = 0;
    char *resp = NULL;
    esp_err_t e = hi_https_post(HI_IOT_API_HOST, "/GetAllDevice", h, 3, "{}", DEVICES_MAX_REPLY, timeout_ms, &status,
                                &resp);
    wipe_free(bearer);
    if (e != ESP_OK) {
        snprintf(err, len, "device list not reachable (%s)", esp_err_to_name(e));
        return e;
    }
    if (status != 200) {
        if (status == 401 || status == 403) {
            auth_invalidate();
        }
        snprintf(err, len, "device list: HTTP %d", status);
        free(resp);
        return ESP_FAIL;
    }
    hi_thing_info_t *list = calloc(MAX_THINGS, sizeof(*list));
    int skipped = 0;
    int cnt = list ? hi_parse_devices(resp, list, MAX_THINGS, &skipped) : -1;
    free(resp);
    if (skipped) {
        ESP_LOGW(TAG, "Hitachi: %d device(s) left out: their names can't be used in MQTT topics", skipped);
    }
    if (cnt < 0) {
        free(list);
        snprintf(err, len, list ? "malformed device list" : "out of memory");
        return ESP_FAIL;
    }
    lock();
    for (int i = 0; i < s_n_things; i++) {
        s_things[i].listed = false;
    }
    for (int i = 0; i < cnt; i++) {
        hi_thing_t *t = thing_add(list[i].thing);
        if (!t) {
            continue;
        }
        t->listed = true;
        t->type = list[i].type;
        strcpy(t->name, list[i].name);
    }
    things_prune();
    s_list_ms = now_ms();
    unlock();
    ESP_LOGI(TAG, "Hitachi: %d device(s) on the account", cnt);
    free(list);
    return ESP_OK;
}

// ---- MQTT ----------------------------------------------------------------------

static bool publish(const char *thing, const char *action, const char *payload)
{
    if (!payload) {
        return false;
    }
    char topic[HI_IDENTITY_LEN + HI_THING_LEN + 32];
    int id = -1;
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt && hi_topic(topic, sizeof(topic), s_prefix, thing, action, "request")) {
        // Queued and sent by the client's task, so no TLS write runs on a
        // unit task's stack. QoS 1, as the vendor's clients use.
        id = esp_mqtt_client_enqueue(s_mqtt, topic, payload, 0, 1, 0, true);
    }
    xSemaphoreGive(s_mqtt_lock);
    return id >= 0;
}

static bool publish_request(const char *thing, const char *action)
{
    char *p = hi_request_payload((int64_t)time(NULL));
    bool ok = publish(thing, action, p);
    free(p);
    return ok;
}

// A complete message from the cloud (MQTT task).
static void handle_message(hi_session_t *S, const char *topic, int topic_len, const char *data, int len)
{
    char thing[HI_THING_LEN], action[16];
    if (!hi_topic_parse(topic, (size_t)topic_len, thing, sizeof(thing), action, sizeof(action))) {
        return;
    }
    EventBits_t bits = 0;
    int64_t now = now_ms();
    lock();
    S->last_rx_ms = now;
    hi_thing_t *t = thing_find(thing);
    if (t && !strcmp(action, "status")) {
        if (hi_parse_status(data, (size_t)len, &t->status)) {
            t->status_valid = true;
            t->status_ms = now;
            t->status_seq++;
            if (t->unit && !t->poll_waiting) {
                t->push_pending = true;
                bits |= EV_PUSH;
            }
        }
    } else if (t && !strcmp(action, "registration")) {
        if (hi_parse_registration(data, (size_t)len, &t->reg)) {
            t->reg_valid = true;
            if (t->unit) {
                t->info_pending = true;
                bits |= EV_PUSH;
            }
        }
    } else if (t && !strcmp(action, "control")) {
        // The vendor's clients read the status back after every control reply.
        t->ack_task = hi_parse_task_id(data, (size_t)len);
        t->ack_seq++;
        if (t->unit) {
            t->refresh_wanted = true;
            bits |= EV_PUSH;
        }
    }
    unlock();
    if (bits) {
        xEventGroupSetBits(S->ev, bits);
    }
}

static void on_data(hi_session_t *S, esp_mqtt_event_handle_t e)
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
    hi_session_t *S = arg;
    esp_mqtt_event_handle_t e = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        xEventGroupSetBits(S->ev, EV_MQTT_UP);
        break;
    case MQTT_EVENT_DISCONNECTED:
        lock();
        S->connected = false;
        unlock();
        xEventGroupSetBits(S->ev, EV_MQTT_DOWN);
        break;
    case MQTT_EVENT_SUBSCRIBED:
        // A SUBACK return code of 0x80 or more is a refusal.
        xEventGroupSetBits(S->ev, (e->data_len > 0 && (uint8_t)e->data[0] >= 0x80) ? EV_SUB_FAILED : EV_SUBSCRIBED);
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

static void mqtt_teardown(hi_session_t *S)
{
    lock();
    S->connected = false;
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
    }
    free(S->rx);
    S->rx = NULL;
}

static esp_err_t mqtt_connect(hi_session_t *S, const hi_aws_creds_t *creds, const hi_identity_t *id, char *err,
                              size_t len)
{
    char date[HI_AMZ_DATE_LEN];
    if (!hi_sigv4_amz_date((int64_t)time(NULL), date)) {
        snprintf(err, len, "clock not set");
        return ESP_ERR_INVALID_STATE;
    }
    char host[96];
    snprintf(host, sizeof(host), "%s%s", HI_MQTT_HOST, s_sign_port ? ":443" : "");
    hi_sigv4_t p = {
        .access_key_id = creds->access_key_id,
        .secret_key = creds->secret_key,
        .session_token = creds->session_token,
        .region = HI_REGION,
        .service = HI_SIGV4_SERVICE,
        .host = host,
        .path = HI_MQTT_PATH,
        .amz_date = date,
        .token_after_signature = true,
    };
    char *path = hi_sigv4_presign(&p);
    if (!path) {
        snprintf(err, len, "out of memory");
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_WS_BUFFER_SIZE
    // The WebSocket transport builds the whole upgrade request, path
    // included, in one buffer of this size.
    size_t need = strlen(path) + strlen(HI_MQTT_HOST) + 240;
    if (need >= CONFIG_WS_BUFFER_SIZE) {
        snprintf(err, len, "CONFIG_WS_BUFFER_SIZE %d too small, need %u", CONFIG_WS_BUFFER_SIZE, (unsigned)need);
        wipe_free(path);
        return ESP_ERR_INVALID_SIZE;
    }
#endif
    // The vendor's clients use the identity ID plus 16 random hex digits.
    char client_id[HI_IDENTITY_LEN + 20];
    snprintf(client_id, sizeof(client_id), "%s_%08" PRIx32 "%08" PRIx32, id->identity_id, esp_random(),
             esp_random());

    // MQTT 3.1.1: AWS IoT accepts it, and nothing here needs MQTT 5.
    esp_mqtt_client_config_t mc = {
        .broker.address.hostname = HI_MQTT_HOST,
        .broker.address.transport = MQTT_TRANSPORT_OVER_WSS,
        .broker.address.port = 443,
        .broker.address.path = path,
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
        .credentials.client_id = client_id,
        .session.protocol_ver = MQTT_PROTOCOL_V_3_1_1,
        .session.keepalive = 120,
        // A retry would reuse a signed URL that has gone stale; the session
        // task signs a new one for every attempt instead.
        .network.disable_auto_reconnect = true,
        .network.timeout_ms = 20000,
        .task.stack_size = CONFIG_KB_INT_HITACHI_MQTT_STACK,
        .task.priority = 5,
        .buffer.size = 1536,
        .buffer.out_size = 1024,
        .outbox.limit = 8192,
    };
    esp_mqtt_client_handle_t c = esp_mqtt_client_init(&mc);
    wipe_free(path);
    if (!c) {
        snprintf(err, len, "out of memory for the MQTT client");
        return ESP_ERR_NO_MEM;
    }
    esp_mqtt_client_register_event(c, MQTT_EVENT_ANY, mqtt_event, S);
    xEventGroupClearBits(S->ev, EV_MQTT_UP | EV_MQTT_DOWN | EV_SUBSCRIBED | EV_SUB_FAILED);
    S->refused = 0;
    lock();
    S->last_rx_ms = now_ms();
    S->task_id = 0;
    for (int i = 0; i < s_n_things; i++) {
        s_things[i].hello_sent = false;
    }
    unlock();
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    S->mqtt = c;
    bool stopping = S->stop;
    if (!stopping) {
        // Published to only while this session is the account's.
        s_mqtt = c;
        snprintf(s_prefix, sizeof(s_prefix), "%s", id->host_identity_id);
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
        char scheme[] = "wss";
        esp_transport_handle_t tr = esp_mqtt_client_get_transport(c, scheme);
        int ws = tr ? esp_transport_ws_get_upgrade_request_status(tr) : -1;
        if (b & EV_STOP) {
            snprintf(err, len, "stopping");
        } else if (ws == 403) {
            // The signature or the credentials were refused. Sign the other
            // host form next time (docs/hitachi-protocols.md).
            snprintf(err, len, "WebSocket upgrade refused (HTTP 403)");
            s_sign_port = !s_sign_port;
        } else if (ws > 0 && ws != 101) {
            snprintf(err, len, "WebSocket upgrade failed (HTTP %d)", ws);
        } else if (S->refused) {
            snprintf(err, len, "MQTT connection refused (code %d)", S->refused);
        } else if (!(b & (EV_MQTT_UP | EV_MQTT_DOWN))) {
            snprintf(err, len, "MQTT connection timed out");
        } else {
            snprintf(err, len, "MQTT connection failed");
        }
        mqtt_teardown(S);
        return ESP_FAIL;
    }

    char filter[HI_IDENTITY_LEN + 16];
    if (!hi_topic_filter(filter, sizeof(filter), id->host_identity_id) ||
        esp_mqtt_client_subscribe_single(c, filter, 1) < 0) {
        snprintf(err, len, "MQTT subscribe failed");
        mqtt_teardown(S);
        return ESP_FAIL;
    }
    b = xEventGroupWaitBits(S->ev, EV_SUBSCRIBED | EV_SUB_FAILED | EV_MQTT_DOWN | EV_STOP, pdFALSE, pdFALSE,
                            pdMS_TO_TICKS(SUBSCRIBE_TIMEOUT_MS));
    xEventGroupClearBits(S->ev, EV_SUBSCRIBED | EV_SUB_FAILED);
    if (!(b & EV_SUBSCRIBED) || (b & (EV_MQTT_DOWN | EV_STOP))) {
        snprintf(err, len, (b & EV_SUB_FAILED) ? "MQTT subscription refused" : "MQTT subscription failed");
        mqtt_teardown(S);
        return ESP_FAIL;
    }
    lock();
    S->connected = true;
    S->failed = false;
    unlock();
    return ESP_OK;
}

// ---- Session task ------------------------------------------------------------

static esp_err_t session_connect(hi_session_t *S, bool with_mqtt, bool *mqtt_up, const char *id_token,
                                 const char *access, char *err, size_t len)
{
    esp_err_t e = fetch_devices(id_token, HTTP_TIMEOUT_MS, err, len);
    if (e == ESP_OK && with_mqtt && !S->stop) {
        hi_identity_t id;
        hi_aws_creds_t creds = {0};
        e = fetch_identity(access, &id, err, len);
        if (e == ESP_OK && !id.host_identity_id[0]) {
            snprintf(err, len, "the account has no host identity");
            e = ESP_FAIL;
        }
        if (e == ESP_OK) {
            e = fetch_credentials(&id, id_token, &creds, err, len);
        }
        if (e == ESP_OK && !S->stop) {
            bool host = hi_identity_is_host(&id);
            lock();
            s_host_account = host;
            unlock();
            e = mqtt_connect(S, &creds, &id, err, len);
            if (e == ESP_OK) {
                *mqtt_up = true;
                ESP_LOGI(TAG, "Hitachi: connected to the cloud (%s account)", host ? "owner" : "shared");
            }
        }
        hi_aws_creds_free(&creds);
    }
    return e;
}

// One attempt, with a TLS slot held: tokens and the device list, then with
// `with_mqtt` the identity, AWS credentials and the MQTT connection.
// ESP_ERR_INVALID_ARG only when the login itself is rejected.
static esp_err_t session_login(hi_session_t *S, bool with_mqtt, bool *mqtt_up, char *err, size_t len)
{
    *mqtt_up = false;
    char *id_token = NULL, *access = NULL;
    esp_err_t e = auth_tokens(3 * HTTP_TIMEOUT_MS, HTTP_TIMEOUT_MS, &id_token, &access, err, len);
    if (e != ESP_OK) {
        return e;
    }
    e = session_connect(S, with_mqtt, mqtt_up, id_token, access, err, len);
    wipe_free(id_token);
    wipe_free(access);
    // Whatever failed after sign-in was not the login.
    return e == ESP_ERR_INVALID_ARG ? ESP_FAIL : e;
}

// Wake units whose state was pushed, and ask for what units need. Session
// task. Everything that changes a unit in kb_core happens in the unit's own
// task (poll), so a push only asks kb_core to poll now; the poll then
// answers from the fresh status without asking the cloud.
static void service_things(hi_session_t *S)
{
    // Names to publish to, collected under the lock a few at a time and
    // sent after it: no allocation on every wake.
    enum { BATCH = 4 };
    char hello[BATCH][HI_THING_LEN];
    char refresh[BATCH][HI_THING_LEN];
    int i = 0;
    bool more;
    do {
        int n_hello = 0, n_refresh = 0;
        lock();
        bool connected = S->connected;
        // A thing adds at most one name to each list.
        for (; i < s_n_things && n_hello < BATCH && n_refresh < BATCH; i++) {
            hi_thing_t *t = &s_things[i];
            // kb_core frees a unit only after close(), which takes s_lock, so
            // t->unit is valid while the lock is held; request_poll takes no lock.
            if (t->unit && (t->push_pending || t->info_pending)) {
                kb_unit_request_poll(t->unit);
            }
            t->push_pending = false;
            if (connected && t->unit && !t->hello_sent) {
                strcpy(hello[n_hello++], t->thing);
                t->hello_sent = true;
            }
            if (connected && t->unit && t->refresh_wanted) {
                strcpy(refresh[n_refresh++], t->thing);
            }
            t->refresh_wanted = false;
        }
        more = i < s_n_things;
        unlock();
        for (int k = 0; k < n_hello; k++) {
            publish_request(hello[k], "registration");
            publish_request(hello[k], "status");
        }
        for (int k = 0; k < n_refresh; k++) {
            publish_request(refresh[k], "status");
        }
    } while (more);
}

// While connected. Returns why the connection ended.
static const char *run_connected(hi_session_t *S)
{
    int64_t idle_since = 0;
    for (;;) {
        EventBits_t b = xEventGroupWaitBits(S->ev, EV_MQTT_DOWN | EV_PUSH | EV_WAKE | EV_STOP, pdTRUE, pdFALSE,
                                            pdMS_TO_TICKS(5000));
        if (S->stop) {
            return "stopping";
        }
        if (b & EV_MQTT_DOWN) {
            return "disconnected";
        }
        if (b & (EV_PUSH | EV_WAKE)) {
            service_things(S);
        }
        int64_t now = now_ms();
        lock();
        int64_t last = S->last_rx_ms;
        int units = s_units_open;
        unlock();
        if (units > 0 && now - last > SILENCE_LIMIT_MS) {
            return "no message from the cloud for 10 minutes";
        }
        if (units > 0) {
            idle_since = 0;
        } else if (!idle_since) {
            idle_since = now;
        } else if (now - idle_since > IDLE_CLOSE_MS) {
            S->idle_close = true;
            return "no Hitachi unit left";
        }
    }
}

static void session_task(void *arg)
{
    hi_session_t *S = arg;
    char err[KB_ERR_LEN] = "";
    uint32_t backoff_s = 0;

    // Connected only while units need it: an account without units keeps
    // no connection and no task (user's decision, 2026-12-19). Its login was
    // checked when it signed in, and discovery reads the device list on its own.
    while (!S->stop) {
        lock();
        int units = s_units_open;
        bool rejected = S->rejected;
        unlock();
        if (rejected || units == 0) {
            if (!rejected) {
                task_state(S, KB_ACCOUNT_CONNECTED, NULL);
            }
            // Nothing to do: the task ends, and wake_locked() starts another
            // when there is. Decided under the lock that a stop and a wake
            // take, so neither is missed.
            lock();
            if (!S->stop && (S->rejected || s_units_open == 0)) {
                S->running = false;
                unlock();
                vTaskDelete(NULL); // S stays the account's; nothing here touches it again
            }
            unlock();
            continue;
        }
        if (!kb_core_clock_synced()) {
            // SigV4 and the payload timestamps need the wall clock, and SNTP
            // answering also means the network is up.
            task_state(S, KB_ACCOUNT_CONNECTING, "Waiting for the clock");
            xEventGroupWaitBits(S->ev, EV_STOP, pdFALSE, pdFALSE, pdMS_TO_TICKS(2000));
            continue;
        }
        task_state(S, KB_ACCOUNT_CONNECTING, NULL);
        esp_err_t r;
        bool mqtt_up = false;
        int64_t up_at = 0;
        const char *why = "";
        if (!kb_core_tls_acquire(30000)) {
            snprintf(err, sizeof(err), "no TLS slot free");
            r = ESP_ERR_TIMEOUT;
        } else {
            // The slot covers the HTTPS calls one after another, then the
            // permanent connection, until it closes.
            r = session_login(S, units > 0, &mqtt_up, err, sizeof(err));
            if (!S->stack_logged && (r == ESP_OK || mqtt_up)) {
                // The handshakes are the deepest this task goes; report
                // the margin once, to size CONFIG_KB_INT_HITACHI_SESSION_STACK.
                S->stack_logged = true;
                ESP_LOGI(TAG, "Hitachi: session task stack %u bytes unused", (unsigned)uxTaskGetStackHighWaterMark(NULL));
            }
            if (mqtt_up) {
                task_state(S, KB_ACCOUNT_CONNECTED, NULL);
                up_at = now_ms();
                service_things(S);
                why = run_connected(S);
                ESP_LOGI(TAG, "Hitachi: cloud connection closed: %s", why);
                mqtt_teardown(S);
            }
            kb_core_tls_release();
        }
        if (S->stop) {
            break;
        }
        if (r == ESP_OK) {
            if (!mqtt_up || S->idle_close) {
                // Device list only, or no unit needs the connection any more.
                S->idle_close = false;
                backoff_s = 0;
                continue;
            }
            if (now_ms() - up_at >= STABLE_MS) {
                // An ordinary drop (AWS ends SigV4 connections after at most
                // 24 hours): reconnect at once.
                backoff_s = 0;
                task_state(S, KB_ACCOUNT_CONNECTING, NULL);
                xEventGroupWaitBits(S->ev, EV_STOP, pdFALSE, pdFALSE, pdMS_TO_TICKS(2000));
                continue;
            }
            snprintf(err, sizeof(err), "connection dropped at once (%.32s)", why);
        }
        lock();
        S->failed = true;
        unlock();
        if (r == ESP_ERR_INVALID_ARG) {
            // Don't retry a rejected password: that only locks the account.
            lock();
            S->rejected = true;
            unlock();
            task_state(S, KB_ACCOUNT_ERROR, err);
            ESP_LOGW(TAG, "Hitachi: sign-in rejected (%s); sign in again in the settings", err);
            continue;
        }
        backoff_s = backoff_s ? (backoff_s * 2 > BACKOFF_MAX_S ? BACKOFF_MAX_S : backoff_s * 2) : BACKOFF_FIRST_S;
        task_state(S, KB_ACCOUNT_ERROR, err);
        ESP_LOGW(TAG, "Hitachi: %s; retrying in %" PRIu32 " s", err, backoff_s);
        if (kb_retry_wait(S->ev, EV_STOP, backoff_s)) {
            backoff_s = 0;
        }
    }
    xSemaphoreGive(S->done);
    vTaskDelete(NULL);
}

// ---- Account ------------------------------------------------------------------

esp_err_t hi_sign_in(const char *user, const char *password, char *err, size_t err_len)
{
    if (!user || !user[0] || !password || !password[0]) {
        snprintf(err, err_len, "email and password needed");
        return ESP_ERR_INVALID_ARG;
    }
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    if (!kb_core_tls_acquire(20000)) {
        snprintf(err, err_len, "no TLS slot free");
        return ESP_ERR_TIMEOUT;
    }
    hi_tokens_t t;
    hi_auth_result_t r =
        initiate_auth(hi_cognito_password_body(user, password), &t, HTTP_TIMEOUT_MS, err, err_len);
    kb_core_tls_release();
    if (r == HI_AUTH_REJECTED || r == HI_AUTH_CHALLENGE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (r != HI_AUTH_OK) {
        return ESP_FAIL;
    }
    save_tokens(user, t.refresh_token);
    hi_tokens_free(&t);
    return ESP_OK;
}

esp_err_t hi_session_start(const char *user, const char *password)
{
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    hi_session_stop(); // a second start replaces the first
    if (!user || !user[0] || !password) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_auth, portMAX_DELAY);
    auth_clear_locked();
    s_user = dup(user);
    s_pass = dup(password);
    cJSON *tok = kb_core_account_tokens_load(HI_INTEGRATION_ID);
    const cJSON *tu = cJSON_GetObjectItemCaseSensitive(tok, "user");
    const cJSON *rt = cJSON_GetObjectItemCaseSensitive(tok, "refresh_token");
    if (cJSON_IsString(tu) && cJSON_IsString(rt) && rt->valuestring[0] && !strcmp(tu->valuestring, user)) {
        s_refresh = dup(rt->valuestring);
    }
    cJSON_Delete(tok);
    bool ok = s_user && s_pass;
    xSemaphoreGive(s_auth);
    if (!ok) {
        return ESP_ERR_NO_MEM;
    }

    hi_session_t *S = calloc(1, sizeof(*S));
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
    wake_locked(); // units opened before the sign-in was read
    bool running = S->running;
    unlock();
    if (!running) {
        set_state(KB_ACCOUNT_CONNECTED, NULL); // signed in, nothing to connect for
    }
    return ESP_OK;
}

void hi_session_stop(void)
{
    if (!s_lock) {
        return;
    }
    lock();
    hi_session_t *S = s_sess;
    s_sess = NULL;
    bool running = S && S->running;
    if (S) {
        S->stop = true;
    }
    unlock();
    bool gone = S && !running;
    if (S && running) {
        xEventGroupSetBits(S->ev, EV_STOP);
        // The task may be in the middle of an HTTPS call (10 s timeouts).
        gone = xSemaphoreTake(S->done, pdMS_TO_TICKS(60000)) == pdTRUE;
        if (!gone) {
            // Left to the task, which only ends: it speaks for the account
            // no more and takes down only its own MQTT client.
            ESP_LOGE(TAG, "Hitachi: the session task did not stop");
        }
    }
    if (gone) {
        vEventGroupDelete(S->ev);
        vSemaphoreDelete(S->done);
        free(S);
    }
    xSemaphoreTake(s_auth, portMAX_DELAY);
    auth_clear_locked();
    xSemaphoreGive(s_auth);
    lock();
    for (int i = 0; i < s_n_things; i++) {
        s_things[i].listed = false;
    }
    things_prune();
    s_list_ms = 0;
    s_host_account = false;
    unlock();
}

// ---- Discovery -------------------------------------------------------------------

typedef struct {
    char thing[HI_THING_LEN];
    char name[64];
    int type;
    char model[32];
    char firmware[24];
} hi_snapshot_t;

esp_err_t hi_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    if (!s_lock) {
        return ESP_OK; // never signed in
    }
    lock();
    bool signed_in = s_sess != NULL;
    int64_t list_ms = s_list_ms;
    unlock();
    if (!signed_in) {
        return ESP_OK;
    }

    // Read the list again unless the session just did; only HTTPS, no MQTT.
    int64_t start = now_ms();
    int64_t budget = timeout_ms > 2000 ? timeout_ms - 1000 : timeout_ms;
    bool unread = false;
    if (!list_ms || start - list_ms > 30000) {
        char err[KB_ERR_LEN] = "";
        esp_err_t e = ESP_ERR_TIMEOUT;
        if (kb_core_tls_acquire((uint32_t)(budget / 2))) {
            char *id_token = NULL;
            int64_t left = budget - (now_ms() - start);
            if (left > 1000) {
                // Right after a sign-in the session task signs in too; this
                // waits for it and then takes its tokens.
                e = auth_tokens((uint32_t)left, (int)left, &id_token, NULL, err, sizeof(err));
            }
            lock();
            bool fresh = s_list_ms > start;
            unlock();
            left = budget - (now_ms() - start);
            if (fresh) {
                e = ESP_OK; // the session read it meanwhile
            } else if (e == ESP_OK) {
                e = left > 1000 ? fetch_devices(id_token, (int)left, err, sizeof(err)) : ESP_ERR_TIMEOUT;
            }
            wipe_free(id_token);
            kb_core_tls_release();
        } else {
            snprintf(err, sizeof(err), "no TLS slot free");
        }
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "Hitachi: device list not refreshed: %s", err[0] ? err : esp_err_to_name(e));
            unread = true;
        }
    }

    hi_snapshot_t *snap = NULL;
    int n = 0;
    lock();
    if (s_n_things) {
        snap = calloc((size_t)s_n_things, sizeof(*snap));
    }
    for (int i = 0; snap && i < s_n_things; i++) {
        const hi_thing_t *t = &s_things[i];
        if (!t->listed) {
            continue;
        }
        hi_snapshot_t *s = &snap[n++];
        strcpy(s->thing, t->thing);
        strcpy(s->name, t->name);
        s->type = t->type;
        if (t->reg_valid) {
            strcpy(s->model, t->reg.model);
            strcpy(s->firmware, t->reg.firmware);
        }
    }
    unlock();

    for (int i = 0; i < n; i++) {
        const hi_snapshot_t *s = &snap[i];
        kb_candidate_t c;
        memset(&c, 0, sizeof(c));
        char local[HI_LOCAL_ID_MAX + 1];
        hi_local_id(s->thing, local);
        snprintf(c.id, sizeof(c.id), HI_INTEGRATION_ID ":%s", local);
        snprintf(c.name, sizeof(c.name), "%s", s->name[0] ? s->name : s->thing);
        snprintf(c.protocol, sizeof(c.protocol), "%s", HI_PROTOCOL_NAME);
        snprintf(c.model, sizeof(c.model), "%s", s->model);
        snprintf(c.firmware, sizeof(c.firmware), "%s", s->firmware);
        c.kind = hi_kind_for_type(s->type);
        // Every device on the account is listed. Dehumidifiers and air
        // purifiers are there too, but their payloads are not known yet,
        // so they are listed as unsupported.
        c.status = hi_type_supported(s->type) ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
        c.cloud = true;
        c.cfg = cJSON_CreateObject();
        if (c.cfg) {
            cJSON_AddStringToObject(c.cfg, "thing", s->thing);
            cJSON_AddNumberToObject(c.cfg, "type", s->type);
        }
        found(&c, ctx);
    }
    free(snap);
    // An empty list that couldn't be read is not an account without devices.
    return unread && !n ? ESP_FAIL : ESP_OK;
}

// ---- Units ---------------------------------------------------------------------

esp_err_t hi_unit_open(kb_unit_t *unit, const char *thing, hi_unit_t **out)
{
    if (!ensure_locks()) {
        return ESP_ERR_NO_MEM;
    }
    hi_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    snprintf(u->thing, sizeof(u->thing), "%s", thing);
    hi_registration_t reg = {0};
    bool reg_valid = false;
    lock();
    hi_thing_t *t = thing_add(thing);
    if (t) {
        t->unit = unit;
        t->hello_sent = false;
        reg_valid = t->reg_valid;
        reg = t->reg;
        s_units_open++;
        wake_locked();
    }
    unlock();
    if (!t) {
        kb_unit_set_error(unit, "Too many Hitachi devices (at most %d)", MAX_THINGS);
        free(u);
        return ESP_ERR_NO_MEM;
    }
    kb_unit_set_via_cloud(unit, true);
    kb_unit_set_info(unit, NULL, NULL, HI_PROTOCOL_NAME, reg_valid && reg.firmware[0] ? reg.firmware : NULL,
                     reg_valid && reg.model[0] ? reg.model : NULL);
    *out = u;
    return ESP_OK;
}

void hi_unit_close(hi_unit_t *u)
{
    if (!u) {
        return;
    }
    lock();
    hi_thing_t *t = thing_find(u->thing);
    if (t && t->unit == u->unit) {
        t->unit = NULL;
        t->poll_waiting = false;
        t->push_pending = false;
    }
    if (s_units_open > 0) {
        s_units_open--;
    }
    if (s_sess) {
        xEventGroupSetBits(s_sess->ev, EV_WAKE);
    } else {
        // A sign-out ends the session before it removes the units, and no
        // device list will come to drop this entry.
        things_prune();
    }
    unlock();
    free(u);
}

// Model and firmware from a registration reply not yet handed to kb_core
// (s_lock held). Passed on by poll_done() in the unit's task.
static bool take_info_locked(hi_thing_t *t, hi_registration_t *reg)
{
    if (!t->info_pending || !t->reg_valid) {
        return false;
    }
    t->info_pending = false;
    *reg = t->reg;
    return true;
}

static esp_err_t poll_done(hi_unit_t *u, bool info, const hi_registration_t *reg)
{
    if (info) {
        kb_unit_set_info(u->unit, NULL, NULL, NULL, reg->firmware[0] ? reg->firmware : NULL,
                         reg->model[0] ? reg->model : NULL);
    }
    kb_unit_set_via_cloud(u->unit, true);
    return ESP_OK;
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
        hi_session_t *S = s_sess;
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
        snprintf(why, len, "Hitachi account not signed in");
        return false;
    }
    if (!s_sess->connected) {
        snprintf(why, len, "Hitachi cloud not connected%s%.34s", s_state_err[0] ? ": " : "", s_state_err);
        return false;
    }
    return true;
}

esp_err_t hi_unit_poll(hi_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    char why[KB_ERR_LEN];
    hi_registration_t reg;
    bool info = false;
    lock();
    wait_for_connect_locked();
    if (!session_up(why, sizeof(why))) {
        unlock();
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    hi_thing_t *t = thing_find(u->thing);
    if (!t) {
        unlock();
        kb_unit_set_error(u->unit, "Not on the Hitachi account");
        return ESP_ERR_NOT_FOUND;
    }
    if (t->status_valid && now_ms() - t->status_ms < STATUS_FRESH_MS && t->status_ms > t->ctl_ms) {
        // Pushed a moment ago, after the last command: no need to ask.
        fill_locked(t, state, caps);
        info = take_info_locked(t, &reg);
        unlock();
        return poll_done(u, info, &reg);
    }
    uint32_t seq = t->status_seq;
    t->poll_waiting = true;
    unlock();

    bool sent = publish_request(u->thing, "status");
    bool got = false;
    int64_t until = now_ms() + STATUS_WAIT_MS;
    while (sent && !got && now_ms() < until) {
        vTaskDelay(pdMS_TO_TICKS(100));
        lock();
        t = thing_find(u->thing);
        bool up = s_sess && s_sess->connected;
        if (t && t->status_seq != seq) {
            fill_locked(t, state, caps);
            got = true;
        }
        unlock();
        if (!up) {
            break;
        }
    }
    int64_t age = -1;
    lock();
    t = thing_find(u->thing);
    if (t) {
        t->poll_waiting = false;
        if (t->status_valid) {
            age = now_ms() - t->status_ms;
        }
        if (!got && age >= 0 && age < STATUS_STALE_MS) {
            // One reply lost: the last status is recent enough to stand.
            fill_locked(t, state, caps);
            got = true;
        }
        if (got) {
            info = take_info_locked(t, &reg);
        }
    }
    unlock();
    if (got) {
        return poll_done(u, info, &reg);
    }
    if (!sent) {
        kb_unit_set_error(u->unit, "Could not send the status request");
    } else if (age >= 0) {
        kb_unit_set_error(u->unit, "No status from the Hitachi cloud for %d s", (int)(age / 1000));
    } else {
        kb_unit_set_error(u->unit, "No status from the Hitachi cloud");
    }
    return ESP_ERR_TIMEOUT;
}

esp_err_t hi_unit_apply(hi_unit_t *u, const kb_state_t *current, const kb_change_t *chg)
{
    char why[KB_ERR_LEN];
    kb_state_t st;
    kb_caps_t caps;
    kb_caps_init(&caps);
    caps.setpoint_step = 1;
    lock();
    if (!session_up(why, sizeof(why))) {
        unlock();
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_INVALID_STATE;
    }
    hi_thing_t *t = thing_find(u->thing);
    if (t && t->status_valid) {
        fill_locked(t, &st, &caps);
    }
    unlock();

    hi_control_t ctl[HI_MAX_CONTROLS];
    int n = hi_change_to_controls(current, &caps, chg, ctl, HI_MAX_CONTROLS);
    for (int i = 0; i < n; i++) {
        // One field per control message, each acknowledged before the next.
        lock();
        if (!s_sess || !s_sess->connected) {
            unlock();
            kb_unit_set_error(u->unit, "Hitachi cloud not connected");
            return ESP_ERR_INVALID_STATE;
        }
        uint32_t task = s_sess->task_id++;
        t = thing_find(u->thing);
        uint32_t ack = t ? t->ack_seq : 0;
        if (t) {
            t->ctl_ms = now_ms();
        }
        unlock();

        char *payload = hi_control_payload(u->thing, task, (int64_t)time(NULL), ctl[i].field, ctl[i].value);
        bool sent = publish(u->thing, "control", payload);
        free(payload);
        if (!sent) {
            kb_unit_set_error(u->unit, "Could not send %s", ctl[i].field);
            return ESP_FAIL;
        }
        // Wait for the control reply before the next field, so the fields
        // arrive in order. Commands to one unit are serialised, so any
        // reply after the send is taken as ours: the reference neither
        // waits for it nor compares its TaskID. A missing reply is
        // tolerated (the broker took the message at QoS 1); a dropped
        // connection is not.
        bool acked = false;
        bool up = true;
        int64_t until = now_ms() + ACK_WAIT_MS;
        while (!acked && up && now_ms() < until) {
            vTaskDelay(pdMS_TO_TICKS(100));
            lock();
            t = thing_find(u->thing);
            acked = t && t->ack_seq != ack;
            up = s_sess && s_sess->connected;
            unlock();
        }
        if (!acked && !up) {
            kb_unit_set_error(u->unit, "Hitachi cloud connection lost while sending %s", ctl[i].field);
            return ESP_ERR_INVALID_STATE;
        }
        ESP_LOGI(TAG_POLL, "%s: %s set to %d%s", kb_unit_id(u->unit), ctl[i].field, ctl[i].value,
                 acked ? "" : " (no reply)");
    }
    return ESP_OK;
}
