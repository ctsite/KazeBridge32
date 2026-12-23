// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_melec: the kb_integration_t for Mitsubishi Electric's Wi-Fi
// interfaces (MAC-5x7 and MAC-5x8) on the local network, and for the units
// of a MELCloud Home account. The interfaces' /smart endpoint takes
// encrypted bus frames over plain HTTP; nothing announces them, so they are
// added by address. A unit added from the account is reached through
// MELCloud Home until its interface gets an address (MAC-597 has no local
// port), and a unit with an address falls back to MELCloud Home when the
// interface stops answering. One request at a time per unit, a second
// apart on the network. Spec: docs/mitsubishi-electric-protocols.md, Parts
// 2 and 3.

#include "kb_int_melec.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "melec_crypt.h"
#include "melec_home.h"
#include "melec_home_proto.h"
#include "melec_proto.h"

static const char *TAG = "poll";

#define GAP_MS 1000                // between two requests to one interface
#define POLL_MS 30000
#define CLOUD_POLL_MS 60000        // the cloud's context is read once a minute
// After this many failed polls on the network in a row, a unit with a
// MELCloud Home account behind it is polled through the cloud, and the
// network is tried again every LOCAL_RETRY_US.
#define LOCAL_FAILS 3
#define LOCAL_RETRY_US (5LL * 60 * 1000 * 1000)
#define REQUEST_TIMEOUT_MS 6000    // the interfaces answer within a second or two
#define PROBE_TIMEOUT_MS 5000
#define UNIT_STACK 6144
#define MAX_REPLY 6144             // a status is about 1.4 KB
#define FIRST_BUFFER 2048
// A status can still show the old values for about 5 s after a command:
// what was sent is laid over the polls until the unit reports it.
#define OVERLAY_US (8LL * 1000 * 1000)

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;
    char ip[KB_IP_LEN];
    uint8_t key[MELEC_KEY_LEN];
    melec_status_t st;          // every reply merged, group by group
    bool have;                  // st has the unit's settings
    bool wide;                  // the unit has shown a horizontal vane position
    uint8_t vane_fixed;         // the positions to go back to when a swing stops
    uint8_t hvane_fixed;
    bool meter_seen;            // a power reading above 0: the unit meters
    bool energy_seen;           // an energy count above 0
    uint16_t last_error;
    melec_status_t sent;        // what the last commands asked for (KB_CHG_* in sent_mask),
    uint16_t sent_mask;         // laid over polls until the unit shows it
    int64_t sent_until_us;

    // MELCloud Home
    char cloud_id[MH_ID_LEN];   // "" until known
    mh_unit_t *cloud;
    bool cloud_meter;           // energy comes from the cloud (the unit was added from it)
    int local_fails;            // polls on the network that failed in a row
    int64_t local_retry_us;     // with the cloud serving: when to try the network again
    bool via_cloud;             // the last answer came through the cloud
} melec_unit_t;

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
    return s ? s : "";
}

static void cfg_set_str(cJSON *cfg, const char *key, const char *value)
{
    cJSON *v = cJSON_CreateString(value);
    if (!v) {
        return;
    }
    if (cJSON_GetObjectItemCaseSensitive(cfg, key)) {
        cJSON_ReplaceItemInObjectCaseSensitive(cfg, key, v);
    } else {
        cJSON_AddItemToObject(cfg, key, v);
    }
}

static void cfg_set_bool(cJSON *cfg, const char *key, bool value)
{
    cJSON *v = cJSON_CreateBool(value);
    if (!v) {
        return;
    }
    if (cJSON_GetObjectItemCaseSensitive(cfg, key)) {
        cJSON_ReplaceItemInObjectCaseSensitive(cfg, key, v);
    } else {
        cJSON_AddItemToObject(cfg, key, v);
    }
}

// A key other than the default, as 32 hex digits in the unit's "key"
// (none seen yet; kept for an interface that needs one).
static void key_from_cfg(const cJSON *cfg, uint8_t key[MELEC_KEY_LEN])
{
    memcpy(key, MELEC_DEFAULT_KEY, MELEC_KEY_LEN);
    const char *hex = cfg_str(cfg, "key");
    if (strlen(hex) != MELEC_KEY_LEN * 2) {
        return;
    }
    uint8_t k[MELEC_KEY_LEN];
    for (int i = 0; i < MELEC_KEY_LEN; i++) {
        unsigned b;
        if (!isxdigit((unsigned char)hex[2 * i]) || !isxdigit((unsigned char)hex[2 * i + 1]) ||
            sscanf(hex + 2 * i, "%2x", &b) != 1) {
            return;
        }
        k[i] = (uint8_t)b;
    }
    memcpy(key, k, MELEC_KEY_LEN);
}

static void mac_colons(const char *mac12, char out[KB_MAC_LEN])
{
    out[0] = '\0';
    if (strlen(mac12) == 12) {
        snprintf(out, KB_MAC_LEN, "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", mac12, mac12 + 2, mac12 + 4, mac12 + 6, mac12 + 8,
                 mac12 + 10);
    }
}

// ---- Requests ---------------------------------------------------------------------

typedef struct {
    char *buf;
    size_t len, cap;
    bool overflow, no_mem;
} collect_t;

static esp_err_t on_event(esp_http_client_event_t *evt)
{
    collect_t *c = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || evt->data_len <= 0 || c->overflow || c->no_mem) {
        return ESP_OK;
    }
    size_t n = (size_t)evt->data_len;
    if (c->len + n > MAX_REPLY) {
        c->overflow = true;
        return ESP_OK;
    }
    if (c->len + n + 1 > c->cap) {
        size_t cap = c->cap ? c->cap : FIRST_BUFFER;
        while (cap < c->len + n + 1) {
            cap *= 2;
        }
        char *b = realloc(c->buf, cap);
        if (!b) {
            c->no_mem = true;
            return ESP_OK;
        }
        c->buf = b;
        c->cap = cap;
    }
    memcpy(c->buf + c->len, evt->data, n);
    c->len += n;
    c->buf[c->len] = '\0';
    return ESP_OK;
}

// One request to an interface's /smart: `plain` goes out encrypted, and its
// status reply comes back in `st`. ESP_OK only for a reply that decrypts to
// a status; ESP_ERR_NOT_FOUND for an answer that isn't one (another device,
// or another key).
static esp_err_t smart(const char *ip, const uint8_t key[MELEC_KEY_LEN], const char *plain, uint32_t timeout_ms,
                       melec_status_t *st, char *err, size_t err_len)
{
    uint8_t iv[16];
    esp_fill_random(iv, sizeof(iv));
    char *body = melec_wrap(plain, key, iv);
    if (!body) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    char url[64];
    snprintf(url, sizeof(url), "http://%s/smart", ip);
    collect_t c = {0};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = (int)timeout_ms,
        .disable_auto_redirect = true,
        .event_handler = on_event,
        .user_data = &c,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .keep_alive_enable = false,
    };
    esp_err_t e;
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) {
        free(body);
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    // The interface drops a connection kept open, so every request has its own.
    esp_http_client_set_header(h, "Connection", "close");
    // Spelled as every client known to work sends it.
    esp_http_client_set_header(h, "Content-Type", "text/plain;chrset=UTF-8");
    esp_http_client_set_header(h, "Accept", "*/*");
    esp_http_client_set_post_field(h, body, (int)strlen(body));
    e = esp_http_client_perform(h);
    if ((e == ESP_ERR_HTTP_INCOMPLETE_DATA || e == ESP_ERR_HTTP_CONNECTION_CLOSED) && esp_http_client_get_status_code(h) > 0 &&
        !esp_http_client_is_chunked_response(h) && esp_http_client_get_content_length(h) < 0) {
        // A reply without a length ends when the interface closes the
        // connection: it is all there.
        e = ESP_OK;
    }
    int status = e == ESP_OK ? esp_http_client_get_status_code(h) : 0;
    esp_http_client_cleanup(h);
    free(body);
    if (e != ESP_OK) {
        snprintf(err, err_len, "%s", e == ESP_ERR_HTTP_EAGAIN || e == ESP_ERR_TIMEOUT ? "No answer" : "No connection");
        free(c.buf);
        return e == ESP_ERR_HTTP_EAGAIN ? ESP_ERR_TIMEOUT : e;
    }
    if (c.no_mem || c.overflow) {
        snprintf(err, err_len, c.no_mem ? "Out of memory" : "Answer too long");
        free(c.buf);
        return c.no_mem ? ESP_ERR_NO_MEM : ESP_ERR_INVALID_SIZE;
    }
    char *xml = status == 200 ? melec_unwrap(c.buf, key) : NULL;
    free(c.buf);
    if (!xml) {
        snprintf(err, err_len, status == 200 ? "Answer not readable" : "HTTP %d", status);
        return ESP_ERR_NOT_FOUND;
    }
    bool ok = melec_status_parse(xml, st);
    free(xml);
    if (!ok) {
        snprintf(err, err_len, "No status in the answer");
        return ESP_ERR_NOT_FOUND;
    }
    if (st->bad_frames) {
        ESP_LOGD(TAG, "%s: %d frames skipped", ip, st->bad_frames);
    }
    return ESP_OK;
}

// ---- Units --------------------------------------------------------------------

// Addresses "Enter IP Address" found for units already added: the unit
// moves there at its next poll. Interfaces get their address by DHCP, and
// nothing announces them, so this is how a unit follows a new one.
#define MAX_MOVES 4
typedef struct {
    char mac[MELEC_MAC_LEN];
    char ip[KB_IP_LEN];
} move_t;
static move_t s_moves[MAX_MOVES];
static portMUX_TYPE s_moves_lock = portMUX_INITIALIZER_UNLOCKED;

static void move_note(const char *mac, const char *ip)
{
    taskENTER_CRITICAL(&s_moves_lock);
    int slot = -1;
    for (int i = 0; i < MAX_MOVES && slot < 0; i++) {
        if (!strcmp(s_moves[i].mac, mac)) {
            slot = i;
        }
    }
    for (int i = 0; i < MAX_MOVES && slot < 0; i++) {
        if (!s_moves[i].mac[0]) {
            slot = i;
        }
    }
    if (slot < 0) {
        slot = 0; // the oldest probes are the least likely to matter
    }
    snprintf(s_moves[slot].mac, sizeof(s_moves[slot].mac), "%s", mac);
    snprintf(s_moves[slot].ip, sizeof(s_moves[slot].ip), "%s", ip);
    taskEXIT_CRITICAL(&s_moves_lock);
}

static bool move_take(const char *mac, char ip[KB_IP_LEN])
{
    bool found = false;
    taskENTER_CRITICAL(&s_moves_lock);
    for (int i = 0; i < MAX_MOVES; i++) {
        if (!strcmp(s_moves[i].mac, mac)) {
            memcpy(ip, s_moves[i].ip, KB_IP_LEN);
            memset(&s_moves[i], 0, sizeof(s_moves[i]));
            found = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&s_moves_lock);
    return found;
}

static void take_status(melec_unit_t *u, const melec_status_t *fresh)
{
    melec_status_merge(&u->st, fresh);
    u->have = u->st.have_settings;
    const melec_status_t *st = &u->st;
    if (fresh->have_settings) {
        if (st->vane_v <= 5) {
            u->vane_fixed = st->vane_v;
        }
        if (st->vane_h <= 9) {
            u->hvane_fixed = st->vane_h;
        }
        if (st->vane_h && !u->wide) {
            u->wide = true;
            cfg_set_bool(u->cfg, "wide", true);
            kb_unit_save_cfg(u->unit);
        }
    }
    // Kept in cfg, so the unit's capabilities don't change at every start
    // until the compressor runs again.
    if (fresh->have_op && ((!u->meter_seen && fresh->power_w > 0) || (!u->energy_seen && fresh->energy_100wh > 0))) {
        u->meter_seen = u->meter_seen || fresh->power_w > 0;
        u->energy_seen = u->energy_seen || fresh->energy_100wh > 0;
        cfg_set_bool(u->cfg, "meter", u->meter_seen);
        cfg_set_bool(u->cfg, "energy", u->energy_seen);
        kb_unit_save_cfg(u->unit);
    }
    if (fresh->have_error && fresh->error_code != u->last_error) {
        if (fresh->error_code != 0x8000 || u->last_error != 0) {
            ESP_LOGI(TAG, "%s: error code %04X%s", kb_unit_id(u->unit), fresh->error_code,
                     fresh->error_code == 0x8000 ? " (none)" : "");
        }
        u->last_error = fresh->error_code;
    }
}

// A connection that failed outright, rather than an interface that
// didn't answer or answered something else.
static bool connection_error(esp_err_t e)
{
    return e == ESP_FAIL || e == ESP_ERR_HTTP_CONNECT || e == ESP_ERR_HTTP_FETCH_HEADER ||
           e == ESP_ERR_HTTP_WRITE_DATA || e == ESP_ERR_HTTP_CONNECTION_CLOSED;
}

// One request to the unit; its status reply is checked to be this unit's,
// and taken. `fresh` gets the reply alone. A fresh connection fails now
// and then, so one that fails outright is tried once more: every request
// is a status read or sets absolute values, so sending it twice is safe.
static esp_err_t unit_request(melec_unit_t *u, const char *plain, melec_status_t *fresh, char *err, size_t len)
{
    esp_err_t e = smart(u->ip, u->key, plain, REQUEST_TIMEOUT_MS, fresh, err, len);
    if (connection_error(e)) {
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        e = smart(u->ip, u->key, plain, REQUEST_TIMEOUT_MS, fresh, err, len);
    }
    if (e == ESP_OK && strcmp(fresh->mac, kb_unit_local_id(u->unit)) != 0) {
        // Another interface took this address.
        snprintf(err, len, "Another interface answers here");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK) {
        take_status(u, fresh);
    } else {
        // Until a status from this unit comes back, a command reads one
        // first: the address may now belong to another interface.
        u->have = false;
    }
    return e;
}

static esp_err_t melec_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *ip = cfg_str(cfg, "ip");
    const char *cloud_id = cfg_str(cfg, "cloud_id");
    if (!ip[0] && !cloud_id[0]) {
        kb_unit_set_error(unit, "No interface address stored");
        return ESP_ERR_INVALID_ARG;
    }
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    melec_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    u->last_error = 0x8000;
    snprintf(u->ip, sizeof(u->ip), "%s", ip);
    key_from_cfg(cfg, u->key);
    u->wide = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "wide"));
    u->meter_seen = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "meter"));
    u->energy_seen = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "energy"));
    kb_unit_set_gap(unit, GAP_MS);
    // A unit added from the account keeps the cloud's energy, even once its
    // interface gets an address: two meters can't feed one total.
    const char *src = cfg_str(cfg, "meter_src");
    u->cloud_meter = !strcmp(src, "cloud") || (!src[0] && !ip[0]);
    if (u->cloud_meter && !src[0]) {
        cfg_set_str(cfg, "meter_src", "cloud");
        kb_unit_save_cfg(unit);
    }
    snprintf(u->cloud_id, sizeof(u->cloud_id), "%s", cloud_id);
    if (u->cloud_id[0] && mh_unit_open(unit, u->cloud_id, u->cloud_meter, &u->cloud) != ESP_OK) {
        u->cloud = NULL;
    }
    char mac[KB_MAC_LEN];
    mac_colons(kb_unit_local_id(unit), mac);
    kb_unit_set_info(unit, u->ip[0] ? u->ip : NULL, mac[0] ? mac : NULL, u->ip[0] ? MELEC_PROTOCOL_LOCAL : MH_PROTOCOL,
                     NULL, NULL);
    if (!u->ip[0]) {
        kb_unit_set_poll_interval(unit, CLOUD_POLL_MS);
        kb_unit_set_via_cloud(unit, true);
    }
    *drv = u;
    return ESP_OK;
}

static void melec_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    melec_unit_t *u = drv;
    if (u && u->cloud) {
        mh_unit_close(u->cloud);
    }
    free(u);
}

// The unit's cloud half, when an account is signed in: from its stored id,
// or looked up by its interface's MAC in the account (then stored).
static bool cloud_ready(melec_unit_t *u)
{
    if (!mh_signed_in()) {
        return false;
    }
    if (u->cloud) {
        return true;
    }
    if (!u->cloud_id[0]) {
        char id[MH_ID_LEN];
        if (!mh_find(kb_unit_local_id(u->unit), id)) {
            return false;
        }
        snprintf(u->cloud_id, sizeof(u->cloud_id), "%s", id);
        cfg_set_str(u->cfg, "cloud_id", id);
        kb_unit_save_cfg(u->unit);
        ESP_LOGI(TAG, "%s: found in the MELCloud Home account", kb_unit_id(u->unit));
    }
    return mh_unit_open(u->unit, u->cloud_id, u->cloud_meter, &u->cloud) == ESP_OK;
}

// Whether to try the network first: a unit with an address, unless it has
// failed there LOCAL_FAILS times in a row and the cloud serves it.
static bool local_first(melec_unit_t *u)
{
    return u->ip[0] && (u->local_fails < LOCAL_FAILS || now_us() >= u->local_retry_us || !u->cloud || !mh_signed_in());
}

static void set_path(melec_unit_t *u, bool via_cloud)
{
    if (via_cloud != u->via_cloud) {
        if (u->ip[0]) {
            ESP_LOGI(TAG, "%s: %s", kb_unit_id(u->unit),
                     via_cloud ? "no answer on the network; reached through MELCloud Home"
                               : "answering on the network again");
        }
        u->via_cloud = via_cloud;
        kb_unit_set_info(u->unit, NULL, NULL, via_cloud ? MH_PROTOCOL : MELEC_PROTOCOL_LOCAL, NULL, NULL);
        kb_unit_set_poll_interval(u->unit, via_cloud ? CLOUD_POLL_MS : POLL_MS);
    }
    kb_unit_set_via_cloud(u->unit, via_cloud);
}

// The status with the last command laid over it, until the unit reports
// what it asked for (a status can show the old values for about 5 s), or
// for OVERLAY_US at most.
static melec_status_t shown_status(melec_unit_t *u)
{
    melec_status_t st = u->st;
    if (u->sent_mask) {
        if (now_us() > u->sent_until_us || melec_status_overlay(&st, &u->sent, u->sent_mask)) {
            u->sent_mask = 0;
            st = u->st;
        }
    }
    return st;
}

// Poll through MELCloud Home; `local` is the network's failure, if any.
static esp_err_t poll_cloud(melec_unit_t *u, esp_err_t local, const char *local_err, kb_state_t *state,
                            kb_caps_t *caps)
{
    esp_err_t e = mh_unit_poll(u->cloud, state, caps);
    if (e == ESP_OK) {
        set_path(u, true);
        if (!u->cloud_meter) {
            // The interface's counter is this unit's meter: it stays offered.
            caps->energy = u->energy_seen;
        }
        return ESP_OK;
    }
    if (local != ESP_OK && e == KB_POLL_SKIPPED) {
        kb_unit_set_error(u->unit, "%s", local_err);
        return local; // the network failed, and the cloud is busy
    }
    return e;
}

static esp_err_t melec_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    melec_unit_t *u = drv;
    char ip[KB_IP_LEN];
    if (move_take(kb_unit_local_id(unit), ip) && strcmp(ip, u->ip) != 0) {
        if (u->ip[0]) {
            ESP_LOGI(TAG, "%s: interface moved to %s (was %s)", kb_unit_id(unit), ip, u->ip);
        } else {
            ESP_LOGI(TAG, "%s: interface found at %s", kb_unit_id(unit), ip);
        }
        snprintf(u->ip, sizeof(u->ip), "%s", ip);
        cfg_set_str(u->cfg, "ip", ip);
        kb_unit_save_cfg(unit);
        kb_unit_set_info(unit, u->ip, NULL, NULL, NULL, NULL);
        u->local_fails = 0;
    }
    if (!local_first(u)) {
        if (u->cloud) {
            return poll_cloud(u, ESP_OK, "", state, caps);
        }
        if (!cloud_ready(u)) {
            kb_unit_set_error(unit, "MELCloud Home account not signed in");
            return ESP_ERR_INVALID_STATE;
        }
        return poll_cloud(u, ESP_OK, "", state, caps);
    }
    char err[KB_ERR_LEN];
    melec_status_t fresh;
    esp_err_t e = unit_request(u, MELEC_STATUS_REQUEST, &fresh, err, sizeof(err));
    if (e != ESP_OK) {
        if (++u->local_fails >= LOCAL_FAILS) {
            u->local_retry_us = now_us() + LOCAL_RETRY_US;
            if (cloud_ready(u)) {
                return poll_cloud(u, e, err, state, caps);
            }
        }
        if (u->via_cloud && !mh_signed_in()) {
            // Signed out: the network is the only path left.
            u->via_cloud = false;
            kb_unit_set_info(unit, NULL, NULL, MELEC_PROTOCOL_LOCAL, NULL, NULL);
            kb_unit_set_poll_interval(unit, POLL_MS);
            kb_unit_set_via_cloud(unit, false);
        }
        kb_unit_set_error(unit, "%s", err);
        return e;
    }
    u->local_fails = 0;
    if (u->st.app_ver[0]) {
        kb_unit_set_info(unit, NULL, NULL, NULL, u->st.app_ver, NULL);
    }
    if (u->st.serial[0]) {
        kb_unit_set_identity(unit, NULL, NULL, u->st.serial);
    }
    melec_status_t st = shown_status(u);
    melec_to_kb(&st, u->wide, state, caps);
    caps->power_meter = u->meter_seen;
    if (!u->meter_seen) {
        state->power_w = NAN;
    }
    // Some units send 0 for ever: the counter is offered once it moves,
    // and read only from a reply that carries it.
    if (u->cloud_meter) {
        // Added from the account: the cloud's meter, read now and then.
        caps->energy = false;
        if (u->cloud || cloud_ready(u)) {
            mh_unit_energy(u->cloud, state, caps);
        }
    } else {
        caps->energy = u->energy_seen;
        if (fresh.have_op && fresh.energy_100wh > 0) {
            kb_unit_set_energy(unit, (double)fresh.energy_100wh * 100.0);
        }
    }
    set_path(u, false);
    return ESP_OK;
}

static esp_err_t melec_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    (void)current;
    melec_unit_t *u = drv;
    if (!u->ip[0] || (u->via_cloud && mh_signed_in())) {
        // Polled through the cloud: commands go the same way.
        if (!u->cloud && !cloud_ready(u)) {
            kb_unit_set_error(unit, "MELCloud Home account not signed in");
            return ESP_ERR_INVALID_STATE;
        }
        return mh_unit_apply(u->cloud, change);
    }
    char err[KB_ERR_LEN] = "";
    esp_err_t e = ESP_OK;
    melec_status_t fresh;
    // A command is built on the unit's own last status, with what the
    // last command asked for laid over it.
    if (!u->have) {
        e = unit_request(u, MELEC_STATUS_REQUEST, &fresh, err, sizeof(err));
        if (e == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        }
    }
    if (e == ESP_OK && !u->have) {
        snprintf(err, sizeof(err), "No settings in the status");
        e = ESP_ERR_INVALID_RESPONSE;
    }
    if (e == ESP_OK) {
        melec_status_t base = shown_status(u), after;
        char plain[96];
        uint16_t done = melec_command(&base, change, u->vane_fixed, u->hvane_fixed, plain, sizeof(plain), &after);
        if (!done) {
            return ESP_OK; // nothing this unit takes
        }
        e = unit_request(u, plain, &fresh, err, sizeof(err));
        if (e == ESP_OK) {
            u->sent = after;
            u->sent_mask |= done;
            u->sent_until_us = now_us() + OVERLAY_US;
        }
    }
    if (e != ESP_OK && cloud_ready(u)) {
        // The interface didn't answer: the account can still carry it.
        ESP_LOGI(TAG, "%s: command not taken on the network (%s); sending it through MELCloud Home",
                 kb_unit_id(unit), err[0] ? err : "no answer");
        return mh_unit_apply(u->cloud, change);
    }
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "%s", err[0] ? err : "Command failed");
    }
    return e;
}

static bool melec_runs_reduced(const cJSON *cfg)
{
    (void)cfg;
    return false;
}

// A unit added by address works without the account and stays after a
// sign-out; one with no address lives on it.
static bool melec_needs_account(const cJSON *cfg)
{
    const char *ip = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "ip"));
    return !ip || !ip[0];
}

// ---- Adding by address --------------------------------------------------------------

static esp_err_t melec_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    // An IPv4 address or a host name; the interfaces answer on port 80 only.
    size_t n = strlen(address);
    if (n == 0 || n >= KB_IP_LEN || strchr(address, ':') || strchr(address, '/')) {
        return ESP_ERR_INVALID_ARG;
    }
    melec_status_t st;
    char err[KB_ERR_LEN];
    uint32_t t = timeout_ms > 1000 ? timeout_ms - 500 : timeout_ms;
    esp_err_t e = smart(address, MELEC_DEFAULT_KEY, MELEC_STATUS_REQUEST, t < PROBE_TIMEOUT_MS ? t : PROBE_TIMEOUT_MS,
                        &st, err, sizeof(err));
    if (e != ESP_OK) {
        ESP_LOGI(TAG, MELEC_BRAND " at %s: %s", address, err);
        return ESP_ERR_NOT_FOUND;
    }
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.id, sizeof(c.id), MELEC_INTEGRATION_ID ":%s", st.mac);
    // The interface has no name for the unit: the brand and the MAC's end.
    snprintf(c.name, sizeof(c.name), "Mitsubishi %.4s", st.mac + 8);
    for (char *p = c.name; *p; p++) {
        *p = (char)(p >= c.name + 11 ? toupper((unsigned char)*p) : *p);
    }
    snprintf(c.protocol, sizeof(c.protocol), "%s", MELEC_PROTOCOL_LOCAL);
    snprintf(c.ip, sizeof(c.ip), "%s", address);
    mac_colons(st.mac, c.mac);
    c.kind = KB_KIND_CLIMATE;
    c.status = KB_CAND_READY;
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "needs_full");
    }
    c.cfg = cJSON_CreateObject();
    if (!c.cfg) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(c.cfg, "ip", address);
    ESP_LOGI(TAG, MELEC_BRAND ": interface %s found at %s (firmware %s)", c.mac, address,
             st.app_ver[0] ? st.app_ver : "unknown");
    // A unit already added moves to this address at its next poll.
    move_note(st.mac, address);
    found(&c, ctx);
    return ESP_OK;
}

// ---- MELCloud Home account ----------------------------------------------------------

static esp_err_t melec_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                               size_t err_len)
{
    (void)code;
    // kb_core keeps the user and password in the account document: the
    // service ends sign-ins every few weeks, and only the password starts
    // a new one. The tokens go to the token document.
    return mh_sign_in(user, password, doc, err, err_len);
}

static esp_err_t melec_account_start(cJSON *doc)
{
    return mh_start(doc);
}

static void melec_account_stop(void)
{
    mh_stop();
}

static const kb_account_decl_t ACCOUNT = {
    .user_label = "email",
    .password_max = 64,
    // Every request takes a TLS slot and gives it back; nothing is pushed.
    .keeps_tls = false,
};

static const kb_integration_t MELEC = {
    .id = MELEC_INTEGRATION_ID,
    .brand = MELEC_BRAND,
    .unit_stack = UNIT_STACK,
    .runs_reduced = melec_runs_reduced,
    .needs_account = melec_needs_account,
    .min_gap_ms = GAP_MS,
    .poll_ms = POLL_MS,
    .account = &ACCOUNT,
    .discover = mh_discover,
    .probe = melec_probe,
    .open = melec_open,
    .poll = melec_poll,
    .apply = melec_apply,
    .close = melec_close,
    .account_sign_in = melec_sign_in,
    .account_start = melec_account_start,
    .account_stop = melec_account_stop,
};

const kb_integration_t *kb_int_melec(void)
{
    mh_init();
    return &MELEC;
}
