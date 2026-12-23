// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_kumo: the kb_integration_t for Mitsubishi Electric's kumo adapters
// in the United States and Canada. The account lists the units and reaches
// all of them. One whose local password the account gives is polled on the
// network as well, as soon as its address is known ("Enter IP Address":
// nothing announces an adapter), and through the cloud when it stops
// answering there. Which way a unit is reached changes neither its ID nor
// its capabilities. Spec: docs/mitsubishi-comfort-protocols.md.

#include "kb_int_kumo.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kumo_cloud.h"
#include "kumo_local.h"
#include "kumo_model.h"
#include "kumo_proto.h"

static const char *TAG = "poll";

#define UNIT_STACK 6144
#define GAP_MS 500                // between two requests to one adapter
#define LOCAL_POLL_MS 30000
#define LOCAL_MS 12000            // a poll's request to the adapter, its repeat included
#define COMMAND_MS 15000          // the same for a command and the reading before it
#define CLOUD_POLL_MS 60000
#define CLOUD_POLL_MIN_MS 15000
#define PENDING_POLL_MS 2000      // a reading was asked for: look for it this often
#define PENDING_SLOW_MS 5000      // and this often after SLOW_AFTER_MS
#define SLOW_AFTER_MS 10000
#define GIVE_UP_MS 180000         // longer than a round of the most units takes
#define SETTLE_MS 4500            // the cloud shows a command after 2 to 6 s
#define CONFIRM_POLL_MS 5000      // while a command isn't confirmed
#define SKIP_POLL_MS 30000
#define READING_MS 65000          // an older reading is no news

#define PROFILE_MS (60LL * 60 * 1000)
#define PROFILE_RETRY_MS (10LL * 60 * 1000)
#define HUMIDITY_MS (5LL * 60 * 1000)
#define PROBE_TRY_MS 1000         // no try of another pair with less time than this

typedef enum { HUM_NONE = 0, HUM_SENSOR, HUM_MHK2 } humidity_t;

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;
    char serial[KM_SERIAL_LEN];
    char mac[KM_MAC_LEN];
    char ip[KB_IP_LEN];
    char pass[KM_PASS_LEN];
    char crypto[KM_CRYPTO_LEN];
    km_key_t key;
    bool has_key;
    bool ok;                     // the unit has answered to this pair
    km_path_t path;
    km_model_t model;
    bool caps_known;             // the model's are the unit's own, not the defaults
    km_caps_t caps_stored;
    int8_t mode_stored;
    bool via_cloud;              // the way it was last reached, and commands go
    const char *protocol;
    uint32_t gen;                // of the account's records, when last looked at

    // Through the cloud
    uint32_t seen, caps_seen;
    int64_t asked_ms;            // a reading was asked for, 0 when none is awaited

    // On the network
    int64_t profile_ms;          // when to read the profile again
    int64_t humidity_ms;
    humidity_t humidity_from;
    float humidity;
} unit_t;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static uint32_t ms_until(int64_t end)
{
    int64_t left = end - now_ms();
    return left > 0 ? (uint32_t)left : 0;
}

static int64_t unix_now(void)
{
    return kb_core_clock_synced() ? (int64_t)time(NULL) : 0;
}

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
    return s ? s : "";
}

static void cfg_set(cJSON *cfg, const char *key, cJSON *v)
{
    if (!v) {
        return;
    }
    if (cJSON_GetObjectItemCaseSensitive(cfg, key)) {
        cJSON_ReplaceItemInObjectCaseSensitive(cfg, key, v);
    } else {
        cJSON_AddItemToObject(cfg, key, v);
    }
}

static void mac_colons(const char *mac12, char out[KB_MAC_LEN])
{
    out[0] = '\0';
    if (strlen(mac12) == 12) {
        snprintf(out, KB_MAC_LEN, "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", mac12, mac12 + 2, mac12 + 4, mac12 + 6, mac12 + 8,
                 mac12 + 10);
    }
}

static const char *cloud_protocol(void)
{
    return kc_via() == KM_VIA_CA ? KM_PROTOCOL_CA : KM_PROTOCOL_US;
}

// ---- Addresses -------------------------------------------------------------------------
//
// Where "Enter IP Address" found adapters. An added unit moves to its
// address at its next poll, and a unit listed later, after a sign-in,
// arrives with it. In memory only: a unit stores its own.

#define MAX_NOTES 8
typedef struct {
    char serial[KM_SERIAL_LEN];  // "" when only the MAC address is known
    char mac[KM_MAC_LEN];
    char ip[KB_IP_LEN];
} note_t;
static note_t s_notes[MAX_NOTES];
static int s_next_note;
static portMUX_TYPE s_notes_lock = portMUX_INITIALIZER_UNLOCKED;

static bool note_is(const note_t *n, const char *serial, const char *mac)
{
    return n->ip[0] && (n->serial[0] ? !strcasecmp(n->serial, serial) : n->mac[0] && !strcmp(n->mac, mac));
}

static void note_put(const char *serial, const char *mac, const char *ip)
{
    note_t n = {0};
    snprintf(n.serial, sizeof(n.serial), "%s", serial);
    snprintf(n.mac, sizeof(n.mac), "%s", mac);
    snprintf(n.ip, sizeof(n.ip), "%s", ip);
    taskENTER_CRITICAL(&s_notes_lock);
    int slot = -1;
    for (int i = 0; i < MAX_NOTES; i++) {
        // What was known of this address, unit or adapter is out of date.
        if (!strcmp(s_notes[i].ip, ip) || (serial[0] && !strcasecmp(s_notes[i].serial, serial)) ||
            (mac[0] && !strcmp(s_notes[i].mac, mac))) {
            memset(&s_notes[i], 0, sizeof(s_notes[i]));
        }
        slot = slot < 0 && !s_notes[i].ip[0] ? i : slot;
    }
    if (slot < 0) {
        slot = s_next_note;
        s_next_note = (s_next_note + 1) % MAX_NOTES;
    }
    s_notes[slot] = n;
    taskEXIT_CRITICAL(&s_notes_lock);
}

static bool note_find(const char *serial, const char *mac, char ip[KB_IP_LEN])
{
    bool found = false;
    taskENTER_CRITICAL(&s_notes_lock);
    for (int i = 0; i < MAX_NOTES && !found; i++) {
        if (note_is(&s_notes[i], serial, mac)) {
            memcpy(ip, s_notes[i].ip, KB_IP_LEN);
            found = true;
        }
    }
    taskEXIT_CRITICAL(&s_notes_lock);
    return found;
}

// ---- A unit --------------------------------------------------------------------------------

static bool set_pair(unit_t *u, const char *pass, const char *crypto)
{
    snprintf(u->pass, sizeof(u->pass), "%s", pass);
    snprintf(u->crypto, sizeof(u->crypto), "%s", crypto);
    u->has_key = u->pass[0] && km_key_parse(u->pass, u->crypto, &u->key);
    memset(&u->path, 0, sizeof(u->path));
    return u->has_key;
}

static bool has_local(const unit_t *u)
{
    return u->ip[0] && u->has_key;
}

// What the account's records and the probe have learned since last time.
static void take_news(unit_t *u)
{
    bool save = false;
    char ip[KB_IP_LEN];
    if (note_find(u->serial, u->mac, ip) && strcmp(ip, u->ip) != 0) {
        ESP_LOGI(TAG, KM_BRAND " %s: %s %s", km_tail(u->serial), u->ip[0] ? "moved to" : "found at", ip);
        snprintf(u->ip, sizeof(u->ip), "%s", ip);
        cfg_set(u->cfg, "ip", cJSON_CreateString(ip));
        kb_unit_set_info(u->unit, u->ip, NULL, NULL, NULL, NULL);
        memset(&u->path, 0, sizeof(u->path));
        save = true;
    }
    uint32_t gen = kc_gen();
    km_rec_t r;
    if (gen != u->gen && kc_signed_in()) {
        u->gen = kc_gen();
        if (kc_rec(u->serial, &r)) {
            bool other = strcmp(r.pass, u->pass) != 0 || strcmp(r.crypto, u->crypto) != 0;
            // A pair that works stays; the account's may be an old copy.
            if (r.pass[0] && other && (!u->has_key || !u->ok || u->path.stale) && set_pair(u, r.pass, r.crypto)) {
                u->ok = false;
                cfg_set(u->cfg, "p", cJSON_CreateString(u->pass));
                cfg_set(u->cfg, "c", cJSON_CreateString(u->crypto));
                cfg_set(u->cfg, "ok", cJSON_CreateBool(false));
                kc_proved(u->serial, NULL, NULL, NULL);
                save = true;
            }
            if (r.mac[0] && !u->mac[0]) {
                memcpy(u->mac, r.mac, sizeof(u->mac));
                cfg_set(u->cfg, "mac", cJSON_CreateString(u->mac));
                char mac[KB_MAC_LEN];
                mac_colons(u->mac, mac);
                kb_unit_set_info(u->unit, NULL, mac, NULL, r.fw[0] ? r.fw : NULL, NULL);
                save = true;
            }
            // In Canada this is the only word on what the unit can do.
            if (r.has_caps && (!u->caps_known || kc_via() == KM_VIA_CA)) {
                km_model_caps(&u->model, &r.caps, false);
                u->caps_known = true;
            }
        }
        memset(&r, 0, sizeof(r));
    }
    if (save) {
        kb_unit_save_cfg(u->unit);
    }
}

// Store what a restart must not forget: what the unit can do, so that its
// accessory doesn't change, and the mode to switch it on in.
static void keep(unit_t *u)
{
    bool save = false;
    if (u->caps_known && !km_caps_same(&u->model.caps, &u->caps_stored)) {
        cfg_set(u->cfg, "caps", km_caps_to_json(&u->model.caps));
        u->caps_stored = u->model.caps;
        save = true;
    }
    if (u->model.have && !u->model.st.power && u->model.mode_on != u->mode_stored && u->model.mode_on >= 0) {
        cfg_set(u->cfg, "mode", cJSON_CreateString(kb_mode_name(u->model.mode_on)));
        u->mode_stored = u->model.mode_on;
        save = true;
    }
    if (save) {
        kb_unit_save_cfg(u->unit);
    }
}

static void show(unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    km_state_t st;
    km_model_shown(&u->model, &st);
    km_to_kb(&st, &u->model.caps, state, caps);
}

static void set_path(unit_t *u, bool via_cloud)
{
    if (via_cloud != u->via_cloud && has_local(u)) {
        ESP_LOGI(TAG, KM_BRAND " %s: %s", km_tail(u->serial),
                 via_cloud ? "reached through the cloud" : "answering on the network");
    }
    u->via_cloud = via_cloud;
    const char *p = via_cloud ? cloud_protocol() : KM_PROTOCOL_LOCAL;
    if (p != u->protocol) {
        u->protocol = p;
        kb_unit_set_info(u->unit, NULL, NULL, p, NULL, NULL);
    }
    kb_unit_set_via_cloud(u->unit, via_cloud);
}

// ---- On the network --------------------------------------------------------------------------

static km_local_t ask_local(unit_t *u, const char *body, uint32_t budget_ms, const char *a, const char *b,
                            cJSON **root, const cJSON **node, char *why, size_t why_len)
{
    return kl_request(u->ip, &u->key, body, budget_ms, false, a, b, root, node, why, why_len);
}

static void note_result(unit_t *u, km_local_t r)
{
    bool stale = u->path.stale, resting = u->path.rest_ms > now_ms();
    km_path_result(&u->path, r, now_ms());
    if (u->path.stale && !stale) {
        ESP_LOGW(TAG, KM_BRAND " %s: the adapter no longer takes its local password", km_tail(u->serial));
        kc_proved(u->serial, NULL, NULL, NULL);
    } else if (r == KM_LOCAL_MEMORY && !resting) {
        ESP_LOGW(TAG, KM_BRAND " %s: the adapter is short of memory; leaving it alone for 5 minutes",
                 km_tail(u->serial));
    } else if (r == KM_LOCAL_OK && (!u->ok || stale)) {
        kc_proved(u->serial, u->mac, u->pass, u->crypto);
        if (!u->ok) {
            u->ok = true;
            cfg_set(u->cfg, "ok", cJSON_CreateBool(true));
            kb_unit_save_cfg(u->unit);
            ESP_LOGI(TAG, KM_BRAND " %s: the adapter takes its local password", km_tail(u->serial));
        }
    }
}

// What the unit can do, and what its owner allows. Hourly: the limits can
// be changed in the app. False when the adapter had better be left alone.
static bool read_profile(unit_t *u)
{
    char why[KB_ERR_LEN];
    cJSON *root;
    const cJSON *node;
    km_profile_t p;
    km_limits_t lim;
    u->profile_ms = now_ms() + PROFILE_RETRY_MS;
    vTaskDelay(pdMS_TO_TICKS(GAP_MS));
    km_local_t r = ask_local(u, KM_LOCAL_PROFILE, LOCAL_MS, "indoorUnit", "profile", &root, &node, why, sizeof(why));
    bool ok = r == KM_LOCAL_OK && km_profile(node, &p);
    cJSON_Delete(root);
    if (ok) {
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        r = ask_local(u, KM_LOCAL_ADAPTER, LOCAL_MS, "adapter", "status", &root, &node, why, sizeof(why));
        ok = r == KM_LOCAL_OK;
        if (ok) {
            km_local_limits(node, &lim);
            cJSON_Delete(root);
        }
    }
    if (r == KM_LOCAL_MEMORY) {
        note_result(u, r);
    }
    if (!ok) {
        ESP_LOGW(TAG, KM_BRAND " %s: profile not read: %s", km_tail(u->serial), r == KM_LOCAL_OK ? "unreadable" : why);
        return r != KM_LOCAL_MEMORY && r != KM_LOCAL_SILENT;
    }
    km_caps_t caps;
    km_caps_make(&p, &lim, &caps);
    km_model_caps(&u->model, &caps, true);
    u->caps_known = true;
    u->profile_ms = now_ms() + PROFILE_MS;
    if (u->humidity_from == HUM_NONE) {
        u->humidity_ms = 0; // a sensor may have been paired since
    }
    return true;
}

// From a wireless sensor or a wall thermostat, when the unit has one.
static void read_humidity(unit_t *u)
{
    static const struct {
        const char *body, *a, *b;
    } FROM[] = {[HUM_SENSOR] = {KM_LOCAL_SENSOR, "sensors", "0"}, [HUM_MHK2] = {KM_LOCAL_MHK2, "mhk2", "status"}};
    float h = NAN;
    humidity_t from = u->humidity_from ? u->humidity_from : HUM_SENSOR;
    humidity_t last = u->humidity_from ? u->humidity_from : HUM_MHK2;
    km_local_t r = KM_LOCAL_OK;
    for (; from <= last && isnan(h) && r != KM_LOCAL_MEMORY && r != KM_LOCAL_SILENT; from++) {
        char why[KB_ERR_LEN];
        cJSON *root;
        const cJSON *node;
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        r = ask_local(u, FROM[from].body, LOCAL_MS, FROM[from].a, FROM[from].b, &root, &node, why, sizeof(why));
        h = r == KM_LOCAL_OK ? km_local_humidity(node) : NAN;
        cJSON_Delete(root);
        if (!isnan(h)) {
            u->humidity_from = from;
        }
    }
    if (r == KM_LOCAL_MEMORY) {
        note_result(u, r);
    }
    u->humidity = h;
    // Without a source, looked for again after the next profile.
    u->humidity_ms = u->humidity_from ? now_ms() + HUMIDITY_MS : INT64_MAX;
}

// A status read on the network, taken into the model.
static km_local_t read_local(unit_t *u, bool extras, uint32_t budget_ms, char *why, size_t why_len)
{
    cJSON *root;
    const cJSON *node;
    km_state_t st;
    km_local_t r = ask_local(u, KM_LOCAL_STATUS, budget_ms, "indoorUnit", "status", &root, &node, why, why_len);
    int64_t at = now_ms();
    if (r == KM_LOCAL_OK && !km_local_state(node, &st)) {
        snprintf(why, why_len, "No mode in the status");
        r = KM_LOCAL_ODD;
    }
    cJSON_Delete(root);
    note_result(u, r);
    if (r != KM_LOCAL_OK) {
        return r;
    }
    if (st.odd[0]) {
        ESP_LOGW(TAG, KM_BRAND " %s reports a word not known here: %s", km_tail(u->serial), st.odd);
    }
    // The adapter's memory is small: once it runs short, nothing more.
    bool more = extras;
    if (more && at >= u->profile_ms) {
        more = read_profile(u);
    }
    if (more && at >= u->humidity_ms) {
        read_humidity(u);
    }
    st.humidity = u->humidity;
    char none[KB_ERR_LEN];
    km_model_take(&u->model, &st, KM_VIA_LOCAL, at, unix_now(), none, sizeof(none));
    return KM_LOCAL_OK;
}

// ---- Through the cloud --------------------------------------------------------------------------

static void ask_cloud(unit_t *u, int64_t now, bool alone)
{
    u->asked_ms = now;
    kc_ask(u->serial, alone);
    kb_unit_set_poll_interval(u->unit, PENDING_POLL_MS);
}

static esp_err_t poll_cloud(unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    int64_t now = now_ms();
    bool waiting = km_model_waiting(&u->model, now);
    if (waiting && u->model.sent_via != KM_VIA_LOCAL && now - u->model.sent_ms < SETTLE_MS && !u->asked_ms) {
        // The cloud doesn't show it yet.
        kb_unit_set_poll_interval(u->unit, (uint32_t)(SETTLE_MS - (now - u->model.sent_ms)) + 100);
        show(u, state, caps);
        return ESP_OK;
    }
    kc_reading_t r;
    if (!kc_get(u->serial, &r)) {
        kb_unit_set_error(u->unit, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    if (r.seq == u->seen || (!u->asked_ms && now - r.at_ms > READING_MS)) {
        // Nothing new. Ask, unless that was done; the session then reads
        // every unit that is due about now over one connection.
        u->seen = r.seq;
        if (!u->asked_ms || !r.pending) {
            ask_cloud(u, now, waiting);
        } else if (now - u->asked_ms > GIVE_UP_MS) {
            u->asked_ms = 0;
            kb_unit_set_poll_interval(u->unit, CLOUD_POLL_MS);
            kb_unit_set_error(u->unit, "No answer from the cloud session");
            return ESP_ERR_TIMEOUT;
        } else {
            kb_unit_set_poll_interval(u->unit, now - u->asked_ms < SLOW_AFTER_MS ? PENDING_POLL_MS : PENDING_SLOW_MS);
        }
        return KB_POLL_SKIPPED;
    }
    u->seen = r.seq;
    u->asked_ms = 0;
    kb_unit_set_poll_interval(u->unit, CLOUD_POLL_MS);
    if (!r.ok) {
        kb_unit_set_error(u->unit, "%s", r.err);
        return ESP_FAIL;
    }
    if (r.caps_seq != u->caps_seen) {
        u->caps_seen = r.caps_seq;
        km_model_caps(&u->model, &r.caps, false);
        u->caps_known = true;
        if (r.mac[0] && strcmp(r.mac, u->mac) != 0) {
            memcpy(u->mac, r.mac, sizeof(u->mac));
            cfg_set(u->cfg, "mac", cJSON_CreateString(u->mac));
            kb_unit_save_cfg(u->unit);
        }
        char mac[KB_MAC_LEN];
        mac_colons(u->mac, mac);
        kb_unit_set_info(u->unit, NULL, mac[0] ? mac : NULL, NULL, r.fw[0] ? r.fw : NULL, NULL);
    }
    if (r.model[0]) {
        kb_unit_set_info(u->unit, NULL, NULL, NULL, NULL, r.model);
    }
    char why[KB_ERR_LEN];
    int64_t age = now - r.at_ms, unix_s = unix_now();
    km_take_t t = km_model_take(&u->model, &r.st, kc_via(), r.at_ms, unix_s ? unix_s - age / 1000 : 0, why, sizeof(why));
    if (t == KM_TAKE_GONE) {
        kb_unit_set_error(u->unit, "%s", why);
        return ESP_ERR_NOT_FOUND;
    }
    if (t == KM_TAKE_SKIP) {
        kb_unit_set_poll_interval(u->unit, SKIP_POLL_MS);
        return KB_POLL_SKIPPED;
    }
    keep(u);
    set_path(u, true);
    show(u, state, caps);
    // The next look falls just after the round this reading came with.
    int64_t next = CLOUD_POLL_MS + 3000 - age;
    kb_unit_set_poll_interval(u->unit, km_model_waiting(&u->model, now) ? CONFIRM_POLL_MS
                                       : next < CLOUD_POLL_MIN_MS       ? CLOUD_POLL_MIN_MS
                                       : next > CLOUD_POLL_MS           ? CLOUD_POLL_MS
                                                                        : (uint32_t)next);
    return ESP_OK;
}

// A change on its way through the session.
typedef struct {
    unit_t *u;
    const kb_change_t *chg;
    bool gone;
} order_t;

static km_plan_t plan_cloud(void *ctx, const km_state_t *fresh, km_want_t *out, char *err, size_t err_len)
{
    order_t *o = ctx;
    if (fresh) {
        km_take_t t = km_model_take(&o->u->model, fresh, kc_via(), now_ms(), unix_now(), err, err_len);
        // A stand-in record doesn't say whether the unit is on.
        if (t == KM_TAKE_GONE || (t == KM_TAKE_SKIP && (fresh->placeholder || !o->u->model.have))) {
            if (t == KM_TAKE_SKIP) {
                snprintf(err, err_len, "The cloud has no reading of the unit");
            }
            o->gone = true;
            return KM_PLAN_REFUSED;
        }
    }
    km_plan_t p = km_model_plan(&o->u->model, o->chg, out);
    if (p == KM_PLAN_REFUSED) {
        snprintf(err, err_len, "The unit doesn't have that");
    }
    return p;
}

// tried: it failed on the network, which took its time.
static esp_err_t apply_cloud(unit_t *u, const kb_change_t *chg, bool tried)
{
    char err[KB_ERR_LEN] = "";
    order_t o = {.u = u, .chg = chg};
    km_want_t w;
    kc_done_t done;
    bool read_first = km_model_unsure(&u->model, chg, now_ms()) || (tried && !(chg->mask & KB_CHG_POWER));
    esp_err_t e = kc_command(u->serial, read_first, plan_cloud, &o, &w, &done, err, sizeof(err));
    if (e == ESP_ERR_NOT_SUPPORTED && o.gone) {
        e = ESP_ERR_NOT_FOUND;
    }
    if (e != ESP_OK) {
        kb_unit_set_error(u->unit, "%s", err[0] ? err : "Command failed");
        return e;
    }
    if (done == KC_SENT) {
        km_model_sent(&u->model, &w, kc_via(), now_ms(), unix_now());
        u->asked_ms = 0; // a reading on its way may be older than this
    } else if (done == KC_IS_OFF) {
        ESP_LOGI(TAG, KM_BRAND " %s is off: kept for when it is switched on", km_tail(u->serial));
        km_model_is_off(&u->model, &w);
    }
    return ESP_OK;
}

// ---- kb_integration_t: units -----------------------------------------------------------------------

static esp_err_t kumo_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    const char *serial = cfg_str(cfg, "serial");
    if (!km_url_safe(serial) || strlen(serial) >= KM_SERIAL_LEN) {
        kb_unit_set_error(unit, "No serial number stored");
        return ESP_ERR_INVALID_ARG;
    }
    unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    u->humidity = NAN;
    u->gen = kc_gen() - 1; // look at the records at the first poll
    snprintf(u->serial, sizeof(u->serial), "%s", serial);
    km_mac(cfg_str(cfg, "mac"), u->mac);
    snprintf(u->ip, sizeof(u->ip), "%s", cfg_str(cfg, "ip"));
    set_pair(u, cfg_str(cfg, "p"), cfg_str(cfg, "c"));
    u->ok = u->has_key && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "ok"));
    km_caps_t caps;
    u->caps_known = km_caps_from_json(cJSON_GetObjectItemCaseSensitive(cfg, "caps"), &caps);
    u->caps_stored = caps;
    u->mode_stored = -1;
    for (int i = 0; i < KB_MODE_COUNT; i++) {
        if (!strcmp(cfg_str(cfg, "mode"), kb_mode_name((uint8_t)i))) {
            u->mode_stored = (int8_t)i;
        }
    }
    km_model_init(&u->model, &caps, u->mode_stored);
    esp_err_t e = kc_open(u->serial, !u->caps_known);
    if (e != ESP_OK) {
        memset(u, 0, sizeof(*u));
        free(u);
        kb_unit_set_error(unit, "Out of memory");
        return e;
    }
    if (u->ok) {
        kc_proved(u->serial, u->mac, u->pass, u->crypto);
    }
    char mac[KB_MAC_LEN];
    mac_colons(u->mac, mac);
    kb_unit_set_info(unit, u->ip[0] ? u->ip : NULL, mac[0] ? mac : NULL, NULL, NULL, NULL);
    kb_unit_set_identity(unit, NULL, NULL, u->serial);
    u->via_cloud = !has_local(u);
    set_path(u, u->via_cloud);
    *drv = u;
    return ESP_OK;
}

static void kumo_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    unit_t *u = drv;
    if (u) {
        kc_close(u->serial);
        memset(u, 0, sizeof(*u)); // the local password
        free(u);
    }
}

static esp_err_t kumo_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    unit_t *u = drv;
    bool cloud = kc_signed_in();
    take_news(u);
    if (has_local(u) && km_path_local(&u->path, now_ms(), cloud)) {
        char why[KB_ERR_LEN];
        km_local_t r = read_local(u, true, LOCAL_MS, why, sizeof(why));
        if (r == KM_LOCAL_OK) {
            u->asked_ms = 0;
            keep(u);
            set_path(u, false);
            show(u, state, caps);
            kb_unit_set_poll_interval(unit, km_model_waiting(&u->model, now_ms()) ? CONFIRM_POLL_MS : LOCAL_POLL_MS);
            return ESP_OK;
        }
        if (!cloud || km_path_local(&u->path, now_ms(), true)) {
            kb_unit_set_poll_interval(unit, LOCAL_POLL_MS);
            kb_unit_set_error(unit, "%s", why);
            return ESP_FAIL;
        }
    }
    if (!cloud) {
        // Local only for now, and the adapter is left alone for a while.
        kb_unit_set_poll_interval(unit, LOCAL_POLL_MS);
        kb_unit_set_error(unit, !has_local(u)     ? "Account not signed in"
                                : u->path.stale   ? "The adapter refused its password"
                                                  : "The adapter is short of memory");
        return ESP_ERR_INVALID_STATE;
    }
    return poll_cloud(u, state, caps);
}

static esp_err_t kumo_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *chg)
{
    (void)current;
    unit_t *u = drv;
    bool cloud = kc_signed_in();
    if (!has_local(u) || (u->via_cloud && cloud) || !km_path_local(&u->path, now_ms(), false)) {
        if (!cloud) {
            kb_unit_set_error(unit, has_local(u) ? "The adapter is left alone for now" : "Account not signed in");
            return ESP_ERR_INVALID_STATE;
        }
        return apply_cloud(u, chg, false);
    }
    char why[KB_ERR_LEN] = "";
    km_local_t r = KM_LOCAL_OK;
    km_want_t w;
    int64_t end = now_ms() + COMMAND_MS;
    if (km_model_unsure(&u->model, chg, now_ms())) {
        r = read_local(u, false, COMMAND_MS / 2, why, sizeof(why));
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));
    }
    if (r == KM_LOCAL_OK) {
        km_plan_t p = km_model_plan(&u->model, chg, &w);
        if (p == KM_PLAN_KEPT) {
            return ESP_OK; // shown, and sent with the next power-on
        }
        char *body = p == KM_PLAN_SEND ? km_local_command(&w, u->model.caps.fans) : NULL;
        if (!body) {
            kb_unit_set_error(unit, "The unit doesn't have that");
            return ESP_ERR_NOT_SUPPORTED;
        }
        cJSON *root;
        const cJSON *node;
        r = ask_local(u, body, ms_until(end), "indoorUnit", "status", &root, &node, why, sizeof(why));
        cJSON_Delete(root); // it can echo the old values: the next poll tells
        note_result(u, r);
        if (r == KM_LOCAL_VALUE) {
            ESP_LOGW(TAG, KM_BRAND " %s refused a value: %s", km_tail(u->serial), body);
        }
        free(body);
    }
    if (r == KM_LOCAL_OK) {
        km_model_sent(&u->model, &w, KM_VIA_LOCAL, now_ms(), unix_now());
        return ESP_OK;
    }
    if (r == KM_LOCAL_VALUE) {
        kb_unit_set_error(unit, "%s", why);
        return ESP_ERR_INVALID_ARG;
    }
    if (cloud) {
        // All values are absolute, so one that arrived after all does no
        // harm. Planned anew: the unit may have been switched off meanwhile.
        ESP_LOGI(TAG, KM_BRAND " %s: not taken on the network (%s); sending it through the cloud", km_tail(u->serial),
                 why);
        return apply_cloud(u, chg, true);
    }
    kb_unit_set_error(unit, "%s", why);
    return ESP_FAIL;
}

static bool kumo_runs_reduced(const cJSON *cfg)
{
    (void)cfg;
    return false;
}

// A unit that has answered on the network works without the account, and
// its local password can't be fetched again: it stays after a sign-out.
static bool kumo_needs_account(const cJSON *cfg)
{
    return !(cfg_str(cfg, "ip")[0] && cfg_str(cfg, "p")[0] && cfg_str(cfg, "c")[0] &&
             cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "ok")));
}

// ---- Discovery ----------------------------------------------------------------------------------------

// Report a unit of the account, or one found by address. `ip` may be "";
// proved: it has answered to its pair there.
static void report_unit(const km_rec_t *r, const char *ip, bool proved, kb_found_cb found, void *ctx)
{
    char local[KM_LOCAL_ID_MAX + 1];
    km_local_id(r->serial, local);
    if (!local[0] || !km_url_safe(r->serial)) {
        ESP_LOGW(TAG, KM_BRAND ": a unit with a serial number that can't be used is left out");
        return;
    }
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    bool on_network = ip[0] && r->pass[0];
    snprintf(c.id, sizeof(c.id), KM_INTEGRATION_ID ":%s", local);
    if (r->name[0]) {
        snprintf(c.name, sizeof(c.name), "%s", r->name);
    } else {
        snprintf(c.name, sizeof(c.name), "Mitsubishi %s", km_tail(r->serial));
    }
    snprintf(c.protocol, sizeof(c.protocol), "%s", on_network ? KM_PROTOCOL_LOCAL : cloud_protocol());
    snprintf(c.ip, sizeof(c.ip), "%s", on_network ? ip : "");
    mac_colons(r->mac, c.mac);
    snprintf(c.firmware, sizeof(c.firmware), "%s", r->fw);
    c.cloud = !on_network;
    c.kind = r->headless ? KB_KIND_UNKNOWN : KB_KIND_CLIMATE;
    c.status = r->headless ? KB_CAND_UNSUPPORTED : KB_CAND_READY;
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "needs_full");
    }
    c.cfg = cJSON_CreateObject();
    if (!c.cfg) {
        return;
    }
    cJSON_AddStringToObject(c.cfg, "serial", r->serial);
    if (r->mac[0]) {
        cJSON_AddStringToObject(c.cfg, "mac", r->mac);
    }
    if (r->pass[0]) {
        cJSON_AddStringToObject(c.cfg, "p", r->pass);
        cJSON_AddStringToObject(c.cfg, "c", r->crypto);
    }
    if (on_network) {
        cJSON_AddStringToObject(c.cfg, "ip", ip);
        cJSON_AddBoolToObject(c.cfg, "ok", proved);
    }
    if (r->has_caps) {
        cJSON_AddItemToObject(c.cfg, "caps", km_caps_to_json(&r->caps));
    }
    found(&c, ctx);
}

static esp_err_t kumo_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    if (!kc_signed_in()) {
        return ESP_OK;
    }
    km_rec_t *recs;
    int n;
    bool stored;
    esp_err_t e = kc_list(timeout_ms > 1000 ? timeout_ms - 500 : timeout_ms, &recs, &n, &stored);
    int listed = 0;
    for (int i = 0; i < n; i++) {
        if (recs[i].gone) {
            continue;
        }
        char ip[KB_IP_LEN] = "";
        note_find(recs[i].serial, recs[i].mac, ip);
        report_unit(&recs[i], ip, false, found, ctx);
        listed++;
    }
    kc_recs_free(recs, n);
    ESP_LOGI(TAG, KM_BRAND ": %d unit(s)%s", listed, stored ? " from the last sign-in" : "");
    return listed ? ESP_OK : e;
}

// ---- Adding by address -----------------------------------------------------------------------------------

// Whether the adapter at an address answers to a unit's pair: the proof of
// which unit it is. KM_LOCAL_REFUSED without a pair.
static km_local_t answers_to(const char *address, const km_rec_t *r, uint32_t budget_ms, bool once)
{
    km_key_t key;
    char why[KB_ERR_LEN];
    cJSON *root;
    const cJSON *node;
    if (!r->pass[0] || !km_key_parse(r->pass, r->crypto, &key)) {
        return KM_LOCAL_REFUSED;
    }
    km_local_t res = kl_request(address, &key, KM_LOCAL_STATUS, budget_ms, once, "indoorUnit", "status", &root, &node, why,
                                sizeof(why));
    cJSON_Delete(root);
    memset(&key, 0, sizeof(key));
    return res;
}

// An adapter the bridge can't tell the unit of.
static void report_stranger(const char *address, const char *mac, bool signed_in, kb_found_cb found, void *ctx)
{
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    // A stand-in: the unit's own ID is its serial number, which only the
    // account knows. After a sign-in the list is made anew.
    snprintf(c.id, sizeof(c.id), KM_INTEGRATION_ID ":%s", mac[0] ? mac : address);
    for (char *p = c.id + sizeof(KM_INTEGRATION_ID); *p; p++) {
        *p = isalnum((unsigned char)*p) ? (char)tolower((unsigned char)*p) : '-';
    }
    snprintf(c.name, sizeof(c.name), "Mitsubishi %s", mac[0] ? mac + 8 : address);
    snprintf(c.protocol, sizeof(c.protocol), "%s", KM_PROTOCOL_LOCAL);
    snprintf(c.ip, sizeof(c.ip), "%s", address);
    mac_colons(mac, c.mac);
    c.kind = KB_KIND_CLIMATE;
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "needs_full");
    } else if (signed_in) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "not_on_account");
    } else {
        c.status = KB_CAND_NEEDS_CREDENTIAL;
        c.credential.type = KB_CRED_ACCOUNT;
    }
    found(&c, ctx);
}

static esp_err_t kumo_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    // An IPv4 address or a host name; the adapters answer on port 80 only.
    size_t len = strlen(address);
    if (len == 0 || len >= KB_IP_LEN || strchr(address, ':') || strchr(address, '/')) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t end = now_ms() + timeout_ms - 500;
    char mac[KM_MAC_LEN], why[KB_ERR_LEN] = "";
    if (!kl_identify(address, timeout_ms / 2, mac, why, sizeof(why))) {
        ESP_LOGI(TAG, KM_BRAND " at %s: %s", address, why);
        return ESP_ERR_NOT_FOUND;
    }
    bool signed_in = kc_signed_in();
    int n;
    km_rec_t *recs = kc_recs(&n);
    const km_rec_t *unit = NULL, *by_mac = NULL;
    for (int i = 0; i < n && mac[0] && !by_mac; i++) {
        by_mac = !strcmp(recs[i].mac, mac) ? &recs[i] : NULL;
    }
    int tried = 0;
    bool proved = false;
    if (by_mac) {
        vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        km_local_t r = answers_to(address, by_mac, ms_until(end), false);
        proved = r == KM_LOCAL_OK;
        // The MAC address tells the unit; only a refusal says that its pair
        // is wrong. Any other failure is left to the unit's own polls.
        unit = r == KM_LOCAL_REFUSED ? NULL : by_mac;
    } else {
        // Without a MAC address to go by, whichever pair it takes.
        for (int i = 0; i < n && !unit && now_ms() + GAP_MS + PROBE_TRY_MS < end; i++) {
            if (!recs[i].pass[0] || (mac[0] && recs[i].mac[0])) {
                continue; // no pair, or another adapter's
            }
            vTaskDelay(pdMS_TO_TICKS(GAP_MS));
            tried++;
            km_local_t r = answers_to(address, &recs[i], ms_until(end), true);
            proved = r == KM_LOCAL_OK;
            unit = proved ? &recs[i] : NULL;
            if (r != KM_LOCAL_OK && r != KM_LOCAL_REFUSED) {
                break; // it stopped answering
            }
        }
    }
    if (unit) {
        ESP_LOGI(TAG, KM_BRAND " %s found at %s", km_tail(unit->serial), address);
        note_put(unit->serial, mac[0] ? mac : unit->mac, address);
        report_unit(unit, address, proved, found, ctx);
    } else if (by_mac && !by_mac->gone && signed_in) {
        ESP_LOGI(TAG, KM_BRAND " %s is at %s, but %s; it is reached through the cloud", km_tail(by_mac->serial), address,
                 by_mac->pass[0] ? "refuses its local password" : "the account has no local password for it");
        report_unit(by_mac, "", false, found, ctx);
    } else {
        ESP_LOGI(TAG, KM_BRAND " adapter at %s: %s (%d local passwords tried)", address,
                 signed_in ? "not a unit of this account" : "sign in to find out which unit it is", tried);
        note_put("", mac, address);
        report_stranger(address, mac, signed_in, found, ctx);
    }
    kc_recs_free(recs, n);
    return ESP_OK;
}

// ---- Account ---------------------------------------------------------------------------------------------

static esp_err_t kumo_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                              size_t err_len)
{
    (void)code;
    return kc_sign_in(user, password, doc, err, err_len);
}

static esp_err_t kumo_account_start(cJSON *doc)
{
    return kc_start(doc);
}

static void kumo_account_stop(void)
{
    kc_stop();
}

// The password is kept: Canada has nothing that would renew a session, and
// in the United States only the password starts a new one.
static const kb_account_decl_t ACCOUNT = {
    .user_label = "email",
    .password_max = 64,
    .regions = "US,CA",
};

static const kb_integration_t KUMO = {
    .id = KM_INTEGRATION_ID,
    .brand = KM_BRAND,
    .maker = "Mitsubishi Electric",
    .unit_stack = UNIT_STACK,
    .runs_reduced = kumo_runs_reduced,
    .needs_account = kumo_needs_account,
    .min_gap_ms = GAP_MS,
    .poll_ms = LOCAL_POLL_MS,
    .account = &ACCOUNT,
    .discover = kumo_discover,
    .probe = kumo_probe,
    .open = kumo_open,
    .poll = kumo_poll,
    .apply = kumo_apply,
    .close = kumo_close,
    .account_sign_in = kumo_sign_in,
    .account_start = kumo_account_start,
    .account_stop = kumo_account_stop,
};

const kb_integration_t *kb_int_kumo(void)
{
    kc_init();
    return &KUMO;
}
