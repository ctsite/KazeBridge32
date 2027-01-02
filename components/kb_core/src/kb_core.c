// SPDX-License-Identifier: GPL-3.0-or-later
//
// The unit registry and the per-unit tasks. Each unit has its own task, so
// a unit waiting out a timeout never delays another. The task runs that
// unit's requests strictly one at a time with the integration's minimum
// gap, merges commands that arrive while a request runs into the next
// write, and keeps the unit's health.

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "kb_core_priv.h"
#include "kb_identity.h"
#include "kb_platform.h"
#include "kb_settings.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"

static const char *TAG = "poll";

kb_core_t g_core;

#define OFFLINE_AFTER_MS (90 * 1000)
#define ERRORS_WINDOW_MS (60 * 60 * 1000)
#define OPEN_RETRY_MS (30 * 1000)
#define REPOLL_AFTER_WRITE_MS 2000
// Units opened together (at the start, or added together) make their
// first poll this far apart, so their requests don't all need memory at
// the same moment.
#define FIRST_POLL_SPACING_MS 2000
// Internal RAM a new unit must leave free: the network's buffers, the web
// UI, a TLS session (firmware check, MQTT, cloud) and a few requests at
// their peak. Measured on a classic ESP32 without PSRAM.
#define KEEP_FREE (40 * 1024)
// A unit's task control block and its own state, besides its stack.
#define UNIT_OVERHEAD 1024
// How often a unit waiting for a poll slot looks again.
#define POLL_SLOT_RETRY_MS 250
#define OFFLINE_POLL_MS (2 * 60 * 1000) // shared tasks: how often a unit that doesn't answer is polled
// How long a sign-in waits for a running poll to finish.
#define SIGN_IN_SLOT_WAIT_MS 10000

static volatile uint32_t s_alloc_failures;

void kb_core_alloc_failed(void)
{
    s_alloc_failures++;
}

int64_t core_now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static int day_key(void)
{
    time_t now = time(NULL);
    if (now > 1700000000) {
        struct tm tm;
        localtime_r(&now, &tm);
        return tm.tm_year * 400 + tm.tm_yday;
    }
    return -(int)(core_now_ms() / (24LL * 3600 * 1000)) - 1;
}

const char *kb_health_name(kb_health_state_t h)
{
    switch (h) {
    case KB_HEALTH_ONLINE:
        return "online";
    case KB_HEALTH_ERRORS:
        return "errors";
    case KB_HEALTH_OFFLINE:
        return "offline";
    default:
        return "unknown";
    }
}

const char *kb_account_state_name(kb_account_state_t s)
{
    switch (s) {
    case KB_ACCOUNT_CONNECTING:
        return "connecting";
    case KB_ACCOUNT_CONNECTED:
        return "connected";
    case KB_ACCOUNT_ERROR:
        return "error";
    default:
        return "none";
    }
}

void core_emit(kb_event_t ev, const char *unit_id)
{
    kb_event_cb cbs[KB_MAX_SUBSCRIBERS];
    void *ctxs[KB_MAX_SUBSCRIBERS];
    int n;
    core_lock();
    n = g_core.n_subs;
    for (int i = 0; i < n; i++) {
        cbs[i] = g_core.subs[i].cb;
        ctxs[i] = g_core.subs[i].ctx;
    }
    core_unlock();
    for (int i = 0; i < n; i++) {
        cbs[i](ev, unit_id, ctxs[i]);
    }
}

esp_err_t kb_core_subscribe(kb_event_cb cb, void *ctx)
{
    core_lock();
    if (g_core.n_subs >= KB_MAX_SUBSCRIBERS) {
        core_unlock();
        return ESP_ERR_NO_MEM;
    }
    g_core.subs[g_core.n_subs].cb = cb;
    g_core.subs[g_core.n_subs].ctx = ctx;
    g_core.n_subs++;
    core_unlock();
    return ESP_OK;
}

int core_integ_index(const char *id)
{
    for (int i = 0; i < g_core.n_integ; i++) {
        if (strcmp(g_core.integ[i]->id, id) == 0) {
            return i;
        }
    }
    return -1;
}

kb_unit_t *core_find_unit(const char *id)
{
    for (int i = 0; i < g_core.n_units; i++) {
        if (strcmp(g_core.units[i]->info.id, id) == 0) {
            return g_core.units[i];
        }
    }
    return NULL;
}

bool core_unit_exists(const char *id)
{
    core_lock();
    bool found = core_find_unit(id) != NULL;
    core_unlock();
    return found;
}

// ---- Worker tasks --------------------------------------------------------

typedef struct {
    esp_err_t (*fn)(void *);
    void (*drop)(void *);
    void *arg;
    esp_err_t result;
    SemaphoreHandle_t done;
    bool abandoned;
} worker_t;

static void worker_task(void *p)
{
    worker_t *w = p;
    w->result = w->fn(w->arg);
    core_lock();
    bool abandoned = w->abandoned;
    if (!abandoned) {
        xSemaphoreGive(w->done);
    }
    core_unlock();
    if (abandoned) {
        vSemaphoreDelete(w->done);
        w->drop(w->arg);
        free(w);
    }
    vTaskDelete(NULL);
}

esp_err_t core_run_in_worker(esp_err_t (*fn)(void *arg), void (*drop)(void *arg), void *arg, uint32_t stack,
                             uint32_t timeout_ms, bool *abandoned)
{
    *abandoned = false;
    worker_t *w = calloc(1, sizeof(*w));
    if (!w) {
        return ESP_ERR_NO_MEM;
    }
    w->fn = fn;
    w->drop = drop;
    w->arg = arg;
    w->done = xSemaphoreCreateBinary();
    if (!w->done) {
        free(w);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(worker_task, "kb_worker", stack, w, 5, NULL) != pdPASS) {
        vSemaphoreDelete(w->done);
        free(w);
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(w->done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        esp_err_t r = w->result;
        vSemaphoreDelete(w->done);
        free(w);
        return r;
    }
    // The worker gives `done` under the lock, so looking again under the
    // lock tells whether it finished after the wait ended. If it did, the
    // result and the argument are still the caller's.
    core_lock();
    bool finished = xSemaphoreTake(w->done, 0) == pdTRUE;
    if (!finished) {
        w->abandoned = true; // it frees itself and its argument when done
    }
    core_unlock();
    if (finished) {
        esp_err_t r = w->result;
        vSemaphoreDelete(w->done);
        free(w);
        return r;
    }
    *abandoned = true;
    return ESP_ERR_TIMEOUT;
}

// ---- Unit documents ----------------------------------------------------

static void info_from_doc(kb_unit_info_t *info, const cJSON *doc)
{
    strlcpy(info->id, kb_json_str(doc, "id", ""), sizeof(info->id));
    strlcpy(info->integration, kb_json_str(doc, "integ", ""), sizeof(info->integration));
    kb_utf8_cut(info->name, sizeof(info->name), kb_json_str(doc, "name", ""));
    info->kind = kb_kind_from_name(kb_json_str(doc, "kind", ""));
    strlcpy(info->protocol, kb_json_str(doc, "proto", ""), sizeof(info->protocol));
    strlcpy(info->ip, kb_json_str(doc, "ip", ""), sizeof(info->ip));
    strlcpy(info->mac, kb_json_str(doc, "mac", ""), sizeof(info->mac));
    strlcpy(info->firmware, kb_json_str(doc, "fw", ""), sizeof(info->firmware));
    strlcpy(info->model, kb_json_str(doc, "model", ""), sizeof(info->model));
    strlcpy(info->maker, kb_json_str(doc, "maker", ""), sizeof(info->maker));
    strlcpy(info->product, kb_json_str(doc, "product", ""), sizeof(info->product));
    strlcpy(info->serial, kb_json_str(doc, "serial", ""), sizeof(info->serial));
    strlcpy(info->mqtt, kb_json_str(doc, "mqtt", ""), sizeof(info->mqtt));
    info->aid = (uint16_t)kb_json_num(doc, "aid", 0);
    info->endpoint = (uint16_t)kb_json_num(doc, "ep", 0);
    info->endpoint_outdoor = (uint16_t)kb_json_num(doc, "ep_out", 0);
    info->cool_only = kb_json_bool(doc, "cool_only", false);
    info->cloud = kb_json_bool(doc, "cloud", false);
    info->show_on = info->show_off = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(doc, "show"))
    {
        uint32_t bit = kb_show_from_name(it->string);
        if (cJSON_IsTrue(it)) {
            info->show_on |= bit;
        } else if (cJSON_IsFalse(it)) {
            info->show_off |= bit;
        }
    }
    if (!info->integration[0]) {
        const char *colon = strchr(info->id, ':');
        if (colon) {
            size_t n = (size_t)(colon - info->id);
            if (n >= sizeof(info->integration)) {
                n = sizeof(info->integration) - 1;
            }
            memcpy(info->integration, info->id, n);
            info->integration[n] = '\0';
        }
    }
}

// ---- Capabilities kept between runs ---------------------------------------
// A cache, not a choice: dropped and rebuilt from the device whenever it
// can't be read. Lets the platforms build a unit's accessory at boot,
// before its first answer.

static cJSON *caps_to_json(const kb_caps_t *c)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "modes", c->modes);
    cJSON *names = cJSON_AddArrayToObject(o, "names");
    for (int i = 0; i < KB_MAX_MODES && c->mode_names[i][0]; i++) {
        cJSON_AddItemToArray(names, cJSON_CreateString(c->mode_names[i]));
    }
    int flags = (c->fan_control << 0) | (c->fan_auto << 1) | (c->fan_quiet << 2) | (c->swing_v << 3) |
                (c->swing_h << 4) | (c->room_temp << 5) | (c->outdoor_temp << 6) | (c->humidity << 7) |
                (c->pm25 << 8) | (c->power_meter << 9) | (c->pm10 << 10) | (c->voc << 11) | (c->no2 << 12) |
                (c->hcho << 13) | (c->energy << 14) | (c->cool_air << 15) | (c->bath << 16) |
                (c->no_target << 17);
    cJSON_AddNumberToObject(o, "flags", flags);
    if (c->show_default_set) {
        cJSON_AddNumberToObject(o, "show_def", c->show_default);
    }
    cJSON_AddNumberToObject(o, "levels", c->fan_levels);
    cJSON_AddNumberToObject(o, "sp_min", c->setpoint_min);
    cJSON_AddNumberToObject(o, "sp_max", c->setpoint_max);
    cJSON_AddNumberToObject(o, "sp_step", c->setpoint_step);
    cJSON_AddNumberToObject(o, "th_min", c->target_humidity_min);
    cJSON_AddNumberToObject(o, "th_max", c->target_humidity_max);
    cJSON_AddNumberToObject(o, "th_step", c->target_humidity_step);
    cJSON_AddNumberToObject(o, "features", c->features);
    const char *const parts[][2] = {
        {"fan", c->name_fan}, {"room", c->name_room}, {"outdoor", c->name_outdoor}, {"pm25", c->name_pm25}};
    cJSON *part_names = NULL;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        if (parts[i][1][0]) {
            if (!part_names) {
                part_names = cJSON_AddObjectToObject(o, "part_names");
            }
            cJSON_AddStringToObject(part_names, parts[i][0], parts[i][1]);
        }
    }
    return o;
}

static void name_from_json(const cJSON *o, const char *key, char *dst)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsString(it) && it->valuestring) {
        strlcpy(dst, it->valuestring, KB_MODE_NAME_LEN);
    }
}

static bool caps_from_json(const cJSON *o, kb_caps_t *c)
{
    if (!cJSON_IsObject(o) || !cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(o, "flags"))) {
        return false;
    }
    kb_caps_init(c);
    c->modes = (uint8_t)kb_json_num(o, "modes", 0);
    int i = 0;
    const cJSON *n;
    cJSON_ArrayForEach(n, cJSON_GetObjectItemCaseSensitive(o, "names"))
    {
        if (i < KB_MAX_MODES && cJSON_IsString(n)) {
            strlcpy(c->mode_names[i++], n->valuestring, KB_MODE_NAME_LEN);
        }
    }
    int f = (int)kb_json_num(o, "flags", 0);
    c->fan_control = f & 1;
    c->fan_auto = (f >> 1) & 1;
    c->fan_quiet = (f >> 2) & 1;
    c->swing_v = (f >> 3) & 1;
    c->swing_h = (f >> 4) & 1;
    c->room_temp = (f >> 5) & 1;
    c->outdoor_temp = (f >> 6) & 1;
    c->humidity = (f >> 7) & 1;
    c->pm25 = (f >> 8) & 1;
    c->power_meter = (f >> 9) & 1;
    c->pm10 = (f >> 10) & 1;
    c->voc = (f >> 11) & 1;
    c->no2 = (f >> 12) & 1;
    c->hcho = (f >> 13) & 1;
    c->energy = (f >> 14) & 1;
    c->cool_air = (f >> 15) & 1;
    c->bath = (f >> 16) & 1;
    c->no_target = (f >> 17) & 1;
    const cJSON *sd = cJSON_GetObjectItemCaseSensitive(o, "show_def");
    if (cJSON_IsNumber(sd)) {
        c->show_default_set = true;
        c->show_default = (uint32_t)sd->valuedouble;
    }
    c->fan_levels = (uint8_t)kb_json_num(o, "levels", 0);
    c->setpoint_min = (float)kb_json_num(o, "sp_min", c->setpoint_min);
    c->setpoint_max = (float)kb_json_num(o, "sp_max", c->setpoint_max);
    c->setpoint_step = (float)kb_json_num(o, "sp_step", c->setpoint_step);
    c->target_humidity_min = (uint8_t)kb_json_num(o, "th_min", 0);
    c->target_humidity_max = (uint8_t)kb_json_num(o, "th_max", 0);
    c->target_humidity_step = (uint8_t)kb_json_num(o, "th_step", 0);
    c->features = (uint32_t)kb_json_num(o, "features", 0);
    const cJSON *part_names = cJSON_GetObjectItemCaseSensitive(o, "part_names");
    name_from_json(part_names, "fan", c->name_fan);
    name_from_json(part_names, "room", c->name_room);
    name_from_json(part_names, "outdoor", c->name_outdoor);
    name_from_json(part_names, "pm25", c->name_pm25);
    return true;
}

kb_unit_t *core_unit_from_doc(const char *key, cJSON *doc)
{
    kb_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return NULL;
    }
    strlcpy(u->key, key, sizeof(u->key));
    u->doc = doc;
    info_from_doc(&u->info, doc);
    kb_state_init(&u->info.state);
    kb_caps_init(&u->info.caps);
    u->info.caps_known = caps_from_json(cJSON_GetObjectItemCaseSensitive(doc, "caps"), &u->info.caps);
    u->day_key = day_key();
    kb_meter_init(&u->meter);
    const cJSON *meter = cJSON_GetObjectItemCaseSensitive(doc, "meter");
    if (cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(meter, "last"))) {
        u->meter.base = kb_json_num(meter, "base", 0);
        u->meter.last = kb_json_num(meter, "last", 0);
    }
    u->meter_reading = NAN;
    u->meter_saved_day = u->day_key;
    if (!cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(doc, "cfg"))) {
        kb_json_obj(doc, "cfg");
    }
    return u;
}

// ---- Calls an integration makes -----------------------------------------

const char *kb_unit_id(const kb_unit_t *unit)
{
    return unit->info.id;
}

const char *kb_unit_local_id(const kb_unit_t *unit)
{
    const char *colon = strchr(unit->info.id, ':');
    return colon ? colon + 1 : unit->info.id;
}

static bool set_field(cJSON *doc, char *dst, size_t len, const char *doc_key, const char *value)
{
    // As far as the field holds it: a longer value would otherwise read as
    // changed, and be saved, every time.
    if (!value || strncmp(dst, value, len - 1) == 0) {
        return false;
    }
    strlcpy(dst, value, len);
    kb_json_set_str(doc, doc_key, dst);
    return true;
}

void kb_unit_set_info(kb_unit_t *unit, const char *ip, const char *mac, const char *protocol, const char *firmware,
                      const char *model)
{
    core_lock();
    kb_unit_info_t *i = &unit->info;
    bool changed = false;
    changed |= set_field(unit->doc, i->ip, sizeof(i->ip), "ip", ip);
    changed |= set_field(unit->doc, i->mac, sizeof(i->mac), "mac", mac);
    changed |= set_field(unit->doc, i->protocol, sizeof(i->protocol), "proto", protocol);
    changed |= set_field(unit->doc, i->firmware, sizeof(i->firmware), "fw", firmware);
    changed |= set_field(unit->doc, i->model, sizeof(i->model), "model", model);
    if (changed && !unit->removing) {
        kb_settings_save(unit->key, unit->doc);
    }
    unit->info_changed |= changed;
    core_unlock();
}

void kb_unit_set_identity(kb_unit_t *unit, const char *maker, const char *product, const char *serial)
{
    core_lock();
    kb_unit_info_t *i = &unit->info;
    bool changed = false;
    changed |= set_field(unit->doc, i->maker, sizeof(i->maker), "maker", maker);
    changed |= set_field(unit->doc, i->product, sizeof(i->product), "product", product);
    changed |= set_field(unit->doc, i->serial, sizeof(i->serial), "serial", serial);
    if (changed && !unit->removing) {
        kb_settings_save(unit->key, unit->doc);
    }
    unit->info_changed |= changed;
    core_unlock();
}

void kb_unit_set_mode_by(kb_unit_t *unit, const char *local_id, const char *name)
{
    char id[KB_ID_LEN];
    snprintf(id, sizeof(id), "%s:%s", unit->integ->id, local_id);
    core_lock();
    const kb_unit_t *by = name && name[0] ? core_find_unit(id) : NULL;
    const char *s = by && by->info.name[0] ? by->info.name : name ? name : "";
    const char *by_id = by ? id : "";
    kb_unit_info_t *i = &unit->info;
    unit->info_changed |= i->mode_shared != (name != NULL) || strncmp(i->mode_by, s, sizeof(i->mode_by) - 1) != 0 ||
                          strcmp(i->mode_by_id, by_id) != 0;
    i->mode_shared = name != NULL;
    strlcpy(i->mode_by, s, sizeof(i->mode_by));
    strlcpy(i->mode_by_id, by_id, sizeof(i->mode_by_id));
    core_unlock();
}

void kb_unit_left_out(kb_unit_t *unit, uint32_t fields)
{
    unit->left_out = fields;
}

void core_unit_brand(kb_unit_t *u)
{
    strlcpy(u->info.brand, u->integ->brand, sizeof(u->info.brand));
    if (!u->info.maker[0]) {
        strlcpy(u->info.maker, u->integ->maker ? u->integ->maker : u->integ->brand, sizeof(u->info.maker));
    }
}

void kb_unit_identity(const kb_unit_info_t *u, kb_identity_t *out)
{
    kb_utf8_cut(out->maker, sizeof(out->maker), u->maker[0] ? u->maker : u->brand[0] ? u->brand : u->integration);
    out->model_known = kb_model_text(u->model, u->protocol, out->model, sizeof(out->model));
    kb_serial_text(u->serial, u->mac, u->id, out->serial, sizeof(out->serial));
    kb_utf8_cut(out->firmware, sizeof(out->firmware), u->firmware);
}

uint32_t kb_identity_hash(const kb_identity_t *id)
{
    const char *const parts[] = {id->maker, id->model_known ? id->model : "", id->serial, id->firmware};
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        for (const char *c = parts[i];; c++) {
            h = (h ^ (uint8_t)*c) * 16777619u;
            if (!*c) {
                break;
            }
        }
    }
    return h | 1u;
}

void kb_unit_set_error(kb_unit_t *unit, const char *fmt, ...)
{
    char buf[KB_ERR_LEN + 4]; // longer than what is kept, so that the cut below sees a whole character
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    core_lock();
    kb_utf8_cut(unit->error, sizeof(unit->error), buf);
    core_unlock();
}

void kb_unit_set_gap(kb_unit_t *unit, uint32_t min_gap_ms)
{
    unit->gap_ms = min_gap_ms;
}

void kb_unit_set_poll_interval(kb_unit_t *unit, uint32_t poll_ms)
{
    unit->poll_ms = poll_ms;
}

void kb_unit_set_via_cloud(kb_unit_t *unit, bool via_cloud)
{
    // RAM only: a module that drops in and out must not cost a flash
    // write each time. The stored "cloud" is how the unit was added.
    core_lock();
    unit->info.health.via_cloud = via_cloud;
    unit->info.cloud = via_cloud;
    core_unlock();
}

esp_err_t kb_unit_save_cfg(kb_unit_t *unit)
{
    cJSON *copy = unit->cfg ? cJSON_Duplicate(unit->cfg, true) : NULL;
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    core_lock();
    cJSON_ReplaceItemInObjectCaseSensitive(unit->doc, "cfg", copy);
    esp_err_t err = unit->removing ? ESP_OK : kb_settings_save(unit->key, unit->doc);
    core_unlock();
    return err;
}

kb_unit_t *kb_unit_find(const char *integration, const char *local_id)
{
    char id[KB_ID_LEN];
    snprintf(id, sizeof(id), "%s:%s", integration, local_id);
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    core_unlock();
    return u;
}

void kb_unit_set_unsupported(kb_unit_t *unit, const char *reason)
{
    core_lock();
    bool was = unit->info.supported;
    unit->info.supported = false;
    strlcpy(unit->info.unsupported, reason ? reason : "", sizeof(unit->info.unsupported));
    char id[KB_ID_LEN], name[KB_NAME_LEN];
    strlcpy(id, unit->info.id, sizeof(id));
    strlcpy(name, unit->info.name, sizeof(name));
    core_unlock();
    if (was) {
        ESP_LOGW(TAG, "%s: can't run on this bridge (%s); kept as is", name, reason ? reason : "unsupported");
        core_emit(KB_EV_UNITS, id);
    }
}

// Wake whatever runs the unit: its own task, or on a reduced bridge the
// shared poll task, or the command task for a command.
static void unit_wake(kb_unit_t *u, bool command)
{
    if (u->task) {
        xTaskNotifyGive(u->task);
    } else if (g_core.shared) {
        TaskHandle_t t = command ? g_core.cmd_task : g_core.poll_task;
        if (t) {
            xTaskNotifyGive(t);
        }
    }
}

static void shared_wake(void)
{
    if (g_core.poll_task) {
        xTaskNotifyGive(g_core.poll_task);
    }
    if (g_core.cmd_task) {
        xTaskNotifyGive(g_core.cmd_task);
    }
}

void kb_unit_set_energy(kb_unit_t *unit, double meter_wh)
{
    unit->meter_reading = meter_wh;
}

void kb_unit_request_poll(kb_unit_t *unit)
{
    unit->poll_now = true;
    unit_wake(unit, false);
}

bool kb_unit_cool_only(const kb_unit_t *unit)
{
    return unit->info.cool_only;
}

// A unit marked as cooling only keeps Cool, Dry and Fan: Heat and Auto go,
// as long as Cool stays (a unit that reports no Cool keeps what it has).
static void cool_only_mask(kb_kind_t kind, kb_caps_t *caps)
{
    if (kind == KB_KIND_CLIMATE && (caps->modes & KB_MODE_BIT(KB_MODE_COOL))) {
        caps->modes &= ~(KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_AUTO));
    }
}

// ---- Health ------------------------------------------------------------------

static void health_success(kb_unit_t *u, uint32_t resp_ms)
{
    kb_health_t *h = &u->info.health;
    int64_t now = core_now_ms();
    h->last_ok_ms = now;
    h->last_try_ms = now;
    h->resp_ms = resp_ms;
    if (!h->via_cloud) {
        h->answered_locally = true;
    }
    u->failures = 0;
    // The last error stays, with its time: a unit that failed now and then
    // would otherwise show a count of errors and never a reason.
    h->state = (h->last_error_ms && now - h->last_error_ms < ERRORS_WINDOW_MS) ? KB_HEALTH_ERRORS : KB_HEALTH_ONLINE;
}

// Why the request that just ended failed: the driver's words, else the code's name.
static const char *request_error(const kb_unit_t *u, esp_err_t err)
{
    return u->error[0] ? u->error : esp_err_to_name(err);
}

static void health_failure(kb_unit_t *u, esp_err_t err)
{
    kb_health_t *h = &u->info.health;
    int64_t now = core_now_ms();
    int dk = day_key();
    if (dk != u->day_key) {
        u->day_key = dk;
        h->errors_today = 0;
    }
    h->errors_today++;
    h->last_try_ms = now;
    h->last_error_ms = now;
    strlcpy(h->last_error, request_error(u, err), sizeof(h->last_error));
    u->failures++;
    uint32_t limit = u->poll_ms * 3 > OFFLINE_AFTER_MS ? u->poll_ms * 3 : OFFLINE_AFTER_MS;
    bool offline = h->last_ok_ms == 0 ? u->failures >= 2 : (now - h->last_ok_ms > (int64_t)limit || u->failures >= 3);
    h->state = offline ? KB_HEALTH_OFFLINE : KB_HEALTH_ERRORS;
}

// ---- The unit task -----------------------------------------------------------

static void wait_gap(kb_unit_t *u)
{
    int64_t ready = u->last_req_end_ms + u->gap_ms;
    int64_t now = core_now_ms();
    if (ready > now) {
        vTaskDelay(pdMS_TO_TICKS(ready - now));
    }
}

static void describe_change(const kb_change_t *c, char *out, size_t len)
{
    size_t n = 0;
    out[0] = '\0';
#define ADD(...) n += (size_t)snprintf(out + n, n < len ? len - n : 0, __VA_ARGS__)
    if (c->mask & KB_CHG_POWER) {
        ADD("power %s ", c->power ? "on" : "off");
    }
    if (c->mask & KB_CHG_MODE) {
        ADD("mode %u ", c->mode);
    }
    if (c->mask & KB_CHG_SETPOINT) {
        ADD("setpoint %.1f ", (double)c->setpoint);
    }
    if (c->mask & KB_CHG_FAN) {
        ADD("fan %s ", kb_fan_name(c->fan));
    }
    if (c->mask & KB_CHG_SWING_V) {
        ADD("vertical swing %s ", c->swing_v ? "on" : "off");
    }
    if (c->mask & KB_CHG_SWING_H) {
        ADD("horizontal swing %s ", c->swing_h ? "on" : "off");
    }
    if (c->mask & KB_CHG_FEATURES) {
        ADD("features 0x%lx=0x%lx ", (unsigned long)c->feature_mask, (unsigned long)c->feature_values);
    }
    if (c->mask & KB_CHG_TARGET_HUMIDITY) {
        ADD("target humidity %.0f%% ", (double)c->target_humidity);
    }
#undef ADD
    if (n > 0 && n <= len) {
        out[n - 1] = '\0';
    }
}

static void run_command(kb_unit_t *u)
{
    wait_gap(u); // first, so that what arrives meanwhile goes out with it
    core_lock();
    kb_change_t chg = u->pending;
    u->has_pending = false;
    int nw = u->n_waiters;
    struct {
        kb_done_cb cb;
        void *ctx;
    } waiters[KB_MAX_WAITERS];
    memcpy(waiters, u->waiters, sizeof(waiters[0]) * (size_t)nw);
    u->n_waiters = 0;
    kb_state_t cur = u->info.state;
    u->error[0] = '\0';
    core_unlock();

    u->left_out = 0;
    int64_t t0 = core_now_ms();
    esp_err_t err = u->integ->apply(u, u->drv, &cur, &chg);
    int64_t t1 = core_now_ms();
    u->last_req_end_ms = t1;
    if (err == ESP_OK) {
        chg.mask &= ~u->left_out;
    }
    char what[96];
    describe_change(&chg, what, sizeof(what));

    core_lock();
    if (err == ESP_OK) {
        kb_state_apply(&u->info.state, &chg);
        health_success(u, (uint32_t)(t1 - t0));
    } else if (err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_INVALID_ARG) {
        // The unit can't do this (or refused the value): a fact about the
        // command, not about whether the unit answers.
    } else {
        health_failure(u, err);
    }
    u->next_poll_ms = t1 + (err == ESP_OK ? REPOLL_AFTER_WRITE_MS : 1000);
    bool quiet = u->has_pending; // a newer change waits: it reports when it is done (run_poll)
    char name[KB_NAME_LEN], error[KB_ERR_LEN], id[KB_ID_LEN];
    strlcpy(name, u->info.name, sizeof(name));
    strlcpy(error, request_error(u, err), sizeof(error));
    strlcpy(id, u->info.id, sizeof(id));
    core_unlock();

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%s: %s", name, what[0] ? what : "nothing to change");
    } else {
        ESP_LOGW(TAG, "%s: command failed (%s): %s", name, what, error);
    }
    if (!quiet) {
        core_emit(KB_EV_STATE, id);
        core_emit(KB_EV_HEALTH, id);
    }
    for (int i = 0; i < nw; i++) {
        waiters[i].cb(id, err, waiters[i].ctx);
    }
}

static void meter_update(kb_unit_t *u, kb_state_t *st);

static void run_poll(kb_unit_t *u)
{
    core_lock();
    kb_state_t st = u->info.state;
    kb_caps_t caps = u->info.caps;
    bool manual = u->poll_now;
    u->poll_now = false;
    kb_health_state_t before = u->info.health.state;
    u->error[0] = '\0';
    core_unlock();

    wait_gap(u);
    int64_t t0 = core_now_ms();
    u->meter_reading = NAN;
    esp_err_t err = u->integ->poll(u, u->drv, &st, &caps);
    int64_t t1 = core_now_ms();
    u->last_req_end_ms = t1;

    if (!u->info.supported) {
        return; // the integration found it can't run here
    }
    if (err == KB_POLL_SKIPPED) {
        core_lock();
        u->next_poll_ms = t1 + u->poll_ms;
        core_unlock();
        return;
    }

    core_lock();
    bool state_changed = false;
    if (err == ESP_OK) {
        meter_update(u, &st);
        if (u->info.cool_only) {
            cool_only_mask(u->info.kind, &caps);
        }
        bool caps_changed = !u->info.caps_known || memcmp(&caps, &u->info.caps, sizeof(caps)) != 0;
        state_changed = !u->info.state_valid || caps_changed || u->info_changed ||
                        memcmp(&st, &u->info.state, sizeof(st)) != 0;
        u->info_changed = false;
        u->info.state = st;
        u->info.caps = caps;
        u->info.state_valid = true;
        u->info.caps_known = true;
        if (caps_changed && !u->removing) {
            kb_json_set_item(u->doc, "caps", caps_to_json(&caps));
            kb_settings_save(u->key, u->doc);
        }
        health_success(u, (uint32_t)(t1 - t0));
    } else {
        health_failure(u, err);
    }
    kb_health_state_t after = u->info.health.state;
    u->next_poll_ms = t1 + u->poll_ms;
    if (g_core.shared && after == KB_HEALTH_OFFLINE && u->poll_ms < OFFLINE_POLL_MS) {
        // Each poll of a unit that doesn't answer holds up the shared task
        // for a timeout: ask it less often.
        u->next_poll_ms = t1 + OFFLINE_POLL_MS;
    }
    char name[KB_NAME_LEN], error[KB_ERR_LEN], id[KB_ID_LEN];
    strlcpy(name, u->info.name, sizeof(name));
    strlcpy(error, request_error(u, err), sizeof(error));
    strlcpy(id, u->info.id, sizeof(id));
    uint32_t resp = (uint32_t)(t1 - t0);
    // A change is waiting: what the unit said is about to be out of date, and
    // passing it on would turn a home app back to the old value. The command
    // reports the state when it is done.
    bool quiet = u->has_pending;
    bool log_offline = after == KB_HEALTH_OFFLINE && !u->logged_offline;
    if (after == KB_HEALTH_OFFLINE) {
        u->logged_offline = true;
    } else if (err == ESP_OK) {
        u->logged_offline = false;
    }
    core_unlock();

    if (err != ESP_OK) {
        if (log_offline) {
            ESP_LOGE(TAG, "%s: not responding: %s", name, error);
        } else {
            ESP_LOGW(TAG, "%s: poll failed: %s", name, error);
        }
    } else if (before == KB_HEALTH_OFFLINE) {
        ESP_LOGI(TAG, "%s: answers again", name);
    } else if (manual) {
        ESP_LOGI(TAG, "%s: polled in %lu ms", name, (unsigned long)resp);
    } else if (before == KB_HEALTH_UNKNOWN) {
        ESP_LOGI(TAG, "%s: first answer in %lu ms", name, (unsigned long)resp);
    }
    if (quiet) {
        return;
    }
    if (state_changed) {
        core_emit(KB_EV_STATE, id);
    }
    core_emit(KB_EV_HEALTH, id);
}

// The energy total from the meter reading the poll left, kept in the unit
// document when the meter starts again and once a day otherwise: the total
// must not step back after a restart. The total stands while a poll reads
// no meter. Called with the core lock held.
static void meter_update(kb_unit_t *u, kb_state_t *st)
{
    if (isnan(u->meter_reading)) {
        return;
    }
    double base = u->meter.base;
    st->energy_wh = kb_meter_total(&u->meter, u->meter_reading);
    int dk = day_key();
    if (u->removing || (base == u->meter.base && dk == u->meter_saved_day)) {
        return;
    }
    cJSON *m = cJSON_CreateObject();
    if (!m) {
        return;
    }
    cJSON_AddNumberToObject(m, "base", u->meter.base);
    cJSON_AddNumberToObject(m, "last", u->meter.last);
    kb_json_set_item(u->doc, "meter", m);
    if (kb_settings_save(u->key, u->doc) == ESP_OK) {
        u->meter_saved_day = dk;
    }
}

// Open the unit in the calling task. On failure the next try is
// OPEN_RETRY_MS later, unless the integration marked the unit unsupported.
static void unit_open(kb_unit_t *u, int64_t now)
{
    // The integration works on its own copy, so it can change it without
    // the lock while other tasks read or save the document.
    core_lock();
    if (!u->cfg) {
        u->cfg = cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(u->doc, "cfg"), true);
    }
    u->error[0] = '\0';
    core_unlock();
    esp_err_t err = u->cfg ? u->integ->open(u, u->cfg, &u->drv) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        core_lock();
        u->opened = true;
        int64_t first = g_core.first_poll_ms > now ? g_core.first_poll_ms : now;
        g_core.first_poll_ms = first + FIRST_POLL_SPACING_MS;
        u->next_poll_ms = first;
        core_unlock();
        return;
    }
    if (!u->info.supported) {
        return; // the integration marked it; nothing failed
    }
    core_lock();
    if (!u->error[0]) {
        snprintf(u->error, sizeof(u->error), "Open failed: %s", esp_err_to_name(err));
    }
    health_failure(u, err);
    u->open_at = now + OPEN_RETRY_MS;
    core_unlock();
    ESP_LOGW(TAG, "%s: %s", u->info.name, u->info.health.last_error);
    core_emit(KB_EV_HEALTH, u->info.id);
}

// Fail the commands still waiting, outside the lock.
static void fail_waiters(kb_unit_t *u, esp_err_t err)
{
    core_lock();
    int nw = u->n_waiters;
    struct {
        kb_done_cb cb;
        void *ctx;
    } waiters[KB_MAX_WAITERS];
    memcpy(waiters, u->waiters, sizeof(waiters[0]) * (size_t)nw);
    u->n_waiters = 0;
    u->has_pending = false;
    char id[KB_ID_LEN];
    strlcpy(id, u->info.id, sizeof(id));
    core_unlock();
    for (int i = 0; i < nw; i++) {
        waiters[i].cb(id, err, waiters[i].ctx);
    }
}

// The integration found the unit can't run here: close it and keep it.
static void unit_shut(kb_unit_t *u)
{
    if (u->opened && u->integ->close) {
        u->integ->close(u, u->drv);
    }
    u->opened = false;
    u->drv = NULL;
    fail_waiters(u, ESP_ERR_NOT_SUPPORTED);
}

// Close and free a unit that is no longer in the registry.
static void unit_free(kb_unit_t *u)
{
    if (u->opened && u->integ && u->integ->close) {
        u->integ->close(u, u->drv);
    }
    fail_waiters(u, ESP_ERR_INVALID_STATE);
    core_lock();
    cJSON_Delete(u->doc);
    cJSON_Delete(u->cfg);
    core_unlock();
    free(u);
}

void core_unit_undo_add(kb_unit_t *u)
{
    g_core.n_units--;
    kb_settings_erase(u->key);
    unit_free(u);
}

// A full bridge: one task per unit.
static void unit_task(void *arg)
{
    kb_unit_t *u = arg;

    while (!u->removing) {
        int64_t now = core_now_ms();
        if (!u->info.supported) {
            // Its integration found it can't run here: kept, not polled.
            if (u->opened || u->has_pending) {
                unit_shut(u);
            }
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        if (!u->opened && !g_core.online) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60000));
            continue;
        }
        if (!u->opened && now >= u->open_at) {
            unit_open(u, now);
            continue;
        }
        core_lock();
        // No poll while a change waits for its last value: it would only
        // read the old one.
        bool waiting = u->opened && u->has_pending;
        bool do_cmd = waiting && now >= u->send_at_ms;
        bool do_poll = u->opened && !waiting && (u->poll_now || now >= u->next_poll_ms);
        // Only a unit whose last poll succeeded takes a slot: one that
        // stops answering holds it for one timeout at most.
        bool answering = u->failures == 0;
        int64_t wake = waiting ? u->send_at_ms : u->opened ? u->next_poll_ms : u->open_at;
        core_unlock();
        if (do_cmd) {
            run_command(u);
        } else if (do_poll && answering) {
            // A reply takes memory: polls of answering units take turns.
            // The wait is short and in steps, so a command still goes
            // first.
            if (xSemaphoreTake(g_core.poll_slots, 0) == pdTRUE) {
                run_poll(u);
                xSemaphoreGive(g_core.poll_slots);
            } else {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(POLL_SLOT_RETRY_MS));
            }
        } else if (do_poll) {
            run_poll(u);
        } else {
            int64_t wait = wake - core_now_ms();
            if (wait < 10) {
                wait = 10;
            }
            if (wait > 60000) {
                wait = 60000;
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait));
        }
    }
    // It is no longer in the registry.
    unit_free(u);
    vTaskDelete(NULL);
}

// ---- Shared tasks (a reduced bridge) ---------------------------------------
//
// Two tasks run every unit: one opens and polls them in turn, one runs
// commands, so a command never waits behind another unit's poll. A unit
// still gets one request at a time: whichever task talks to it marks it
// busy, and the other leaves it alone until it is done. A unit removed
// while busy is freed by the task that holds it.

static void shared_release(kb_unit_t *u)
{
    core_lock();
    u->busy = false;
    bool gone = u->removing;
    core_unlock();
    if (gone) {
        unit_free(u);
    }
    shared_wake();
}

static void shared_poll_task(void *arg)
{
    (void)arg;
    enum { JOB_OPEN, JOB_POLL, JOB_SHUT } job = JOB_POLL;
    for (;;) {
        if (!g_core.online) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(60000));
            continue;
        }
        int64_t now = core_now_ms();
        int64_t wake = now + 60000, pick_due = 0;
        kb_unit_t *pick = NULL;
        core_lock();
        for (int i = 0; i < g_core.n_units; i++) {
            kb_unit_t *u = g_core.units[i];
            if (!u->running || u->busy) {
                continue;
            }
            if (!u->info.supported) {
                if (u->opened || u->has_pending) {
                    pick = u;
                    job = JOB_SHUT;
                    break;
                }
                continue;
            }
            int64_t due;
            if (!u->opened) {
                due = u->open_at;
            } else if (u->has_pending) {
                continue; // the command task goes first
            } else {
                // A poll asked for by hand goes before the others.
                due = u->poll_now ? 0 : u->next_poll_ms;
                int64_t ready = u->last_req_end_ms + u->gap_ms;
                if (ready > due) {
                    due = ready;
                }
            }
            if (due <= now) {
                if (!pick || due < pick_due) {
                    pick = u;
                    pick_due = due;
                    job = u->opened ? JOB_POLL : JOB_OPEN;
                }
            } else if (due < wake) {
                wake = due;
            }
        }
        if (pick) {
            pick->busy = true;
        }
        core_unlock();
        if (!pick) {
            int64_t wait = wake - now;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait < 10 ? 10 : wait));
            continue;
        }
        if (job == JOB_OPEN) {
            unit_open(pick, now);
        } else if (job == JOB_SHUT) {
            unit_shut(pick);
        } else {
            run_poll(pick);
        }
        shared_release(pick);
    }
}

static void shared_cmd_task(void *arg)
{
    (void)arg;
    for (;;) {
        kb_unit_t *pick = NULL;
        bool held = false;
        int64_t now = core_now_ms();
        int64_t wake = INT64_MAX; // when the next waiting change is due
        core_lock();
        int n = g_core.n_units;
        for (int k = 0; k < n; k++) {
            int i = (g_core.cmd_next + k) % n;
            kb_unit_t *u = g_core.units[i];
            if (!u->running || !u->opened || !u->has_pending || !u->info.supported) {
                continue;
            }
            if (u->send_at_ms > now) {
                if (u->send_at_ms < wake) {
                    wake = u->send_at_ms;
                }
                continue;
            }
            if (u->busy) {
                held = true; // its poll ends first
                continue;
            }
            pick = u;
            g_core.cmd_next = (i + 1) % n;
            break;
        }
        if (pick) {
            pick->busy = true;
        }
        core_unlock();
        if (!pick) {
            // A finished poll wakes this task; the timeout is a safety net.
            int64_t wait = held ? POLL_SLOT_RETRY_MS : INT64_MAX;
            if (wake != INT64_MAX && wake - now < wait) {
                wait = wake - now < 10 ? 10 : wake - now;
            }
            ulTaskNotifyTake(pdTRUE, wait == INT64_MAX ? portMAX_DELAY : pdMS_TO_TICKS(wait));
            continue;
        }
        run_command(pick);
        shared_release(pick);
    }
}

// The shared tasks start with the first unit, so a bridge without units
// allocates nothing for them.
static esp_err_t shared_start(void)
{
    if (g_core.poll_task && g_core.cmd_task) {
        return ESP_OK;
    }
    // Each is created on its own, so a start that got only one of them
    // adds the other next time.
    if (!g_core.poll_task &&
        xTaskCreate(shared_poll_task, "kb_poll", g_core.shared_stack, NULL, 4, &g_core.poll_task) != pdPASS) {
        g_core.poll_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    if (!g_core.cmd_task &&
        xTaskCreate(shared_cmd_task, "kb_cmd", g_core.shared_stack, NULL, 4, &g_core.cmd_task) != pdPASS) {
        g_core.cmd_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Units share two tasks (%lu bytes of stack each)", (unsigned long)g_core.shared_stack);
    return ESP_OK;
}

static uint32_t unit_stack(const kb_integration_t *in, const cJSON *cfg)
{
    uint32_t stack = in->unit_stack_for ? in->unit_stack_for(cfg) : 0;
    if (!stack) {
        stack = in->unit_stack ? in->unit_stack : 4096;
    }
    return stack;
}

// What the platform still needs once `units` units are registered: one
// more accessory or endpoint when it runs, otherwise all of it, and
// nothing while platforms are off. Before a platform is chosen, the
// largest of those the image carries.
static uint32_t platform_room(int units)
{
    const kb_platform_t *p = kb_platform_active();
    if (p) {
        return p->mem_per_unit;
    }
    if (kb_platform_off()) {
        return 0;
    }
    p = kb_platform_find(kb_platform_chosen());
    if (p) {
        return p->mem_base + p->mem_per_unit * (uint32_t)units;
    }
    uint32_t most = 0;
    for (int i = 0; i < kb_platform_count(); i++) {
        const kb_platform_t *q = kb_platform_get(i);
        uint32_t need = q->mem_base + q->mem_per_unit * (uint32_t)units;
        if (need > most) {
            most = need;
        }
    }
    return most;
}

// Shared tasks run units whose stack fits theirs: the largest any
// registered integration declares.
static uint32_t shared_stack_size(void)
{
    uint32_t most = 4096;
    for (int i = 0; i < g_core.n_integ; i++) {
        uint32_t st = g_core.integ[i]->unit_stack ? g_core.integ[i]->unit_stack : 4096;
        if (st > most) {
            most = st;
        }
    }
    return most;
}

bool core_unit_fits(const kb_integration_t *in, const cJSON *cfg, int units_after)
{
    size_t free_now = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t tasks;
    if (g_core.shared) {
        // Only the first unit starts the two shared tasks.
        tasks = g_core.poll_task ? 0 : 2 * (size_t)shared_stack_size();
    } else {
        tasks = unit_stack(in, cfg);
    }
    size_t need = tasks + UNIT_OVERHEAD + KEEP_FREE + platform_room(units_after);
    return free_now >= need;
}

esp_err_t core_start_unit(kb_unit_t *u)
{
    if (!u->integ || u->running) {
        return ESP_OK;
    }
    core_lock();
    cJSON *cfg = cJSON_GetObjectItemCaseSensitive(u->doc, "cfg");
    uint32_t stack = unit_stack(u->integ, cfg);
    bool fits = core_unit_fits(u->integ, cfg, g_core.n_units);
    if (!fits) {
        // Starting it would leave the network and the web UI without
        // memory. The unit stays, without a task, until a restart with
        // fewer units.
        health_failure(u, ESP_ERR_NO_MEM);
        snprintf(u->info.health.last_error, sizeof(u->info.health.last_error), "Not enough memory");
        u->info.health.state = KB_HEALTH_OFFLINE;
    }
    core_unlock();
    if (!fits) {
        ESP_LOGE(TAG, "%s: not started: not enough memory for another unit (%u bytes free)", u->info.name,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return ESP_ERR_NO_MEM;
    }
    u->gap_ms = u->integ->min_gap_ms;
    u->poll_ms = u->integ->poll_ms ? u->integ->poll_ms : 30000;
    if (g_core.shared) {
        if (!g_core.shared_stack) {
            g_core.shared_stack = shared_stack_size();
        }
        if (stack > g_core.shared_stack) {
            // Not something a reduced bridge runs (TLS to the unit).
            ESP_LOGE(TAG, "%s: not started: needs %lu bytes of stack", u->info.name, (unsigned long)stack);
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (shared_start() != ESP_OK) {
            ESP_LOGE(TAG, "%s: no memory for the shared tasks", u->info.name);
            return ESP_ERR_NO_MEM;
        }
        u->running = true;
        unit_wake(u, false);
        return ESP_OK;
    }
    char name[16];
    snprintf(name, sizeof(name), "kb_%s", u->key);
    if (xTaskCreate(unit_task, name, stack, u, 4, &u->task) != pdPASS) {
        ESP_LOGE(TAG, "%s: no memory for its task (%lu bytes)", u->info.name, (unsigned long)stack);
        u->task = NULL;
        return ESP_ERR_NO_MEM;
    }
    u->running = true;
    return ESP_OK;
}

// ---- Life cycle ----------------------------------------------------------------

static void load_unit(const char *key, void *ctx)
{
    (void)ctx;
    if (!kb_settings_is_unit_key(key)) {
        return;
    }
    cJSON *doc = kb_settings_load(key);
    if (!cJSON_IsObject(doc)) {
        // Kept as it is: a later version may understand it.
        ESP_LOGW("boot", "Unit document %s can't be read by this version; kept as is", key);
        cJSON_Delete(doc);
        return;
    }
    if (g_core.n_units >= g_core.max_units) {
        ESP_LOGW("boot", "Unit limit reached; %s is not loaded", key);
        cJSON_Delete(doc);
        return;
    }
    kb_unit_t *u = core_unit_from_doc(key, doc);
    if (u) {
        g_core.units[g_core.n_units++] = u;
    } else {
        cJSON_Delete(doc);
    }
}

// Full or reduced, and the limits that follow from the memory found
// (docs/architecture.md#full-and-reduced-bridges). Nothing is stored, so
// the same settings run either way.
static void settle_edition(int *poll_slots, int *tls_slots)
{
    size_t psram = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    g_core.psram = psram > 0;
#if CONFIG_KB_REDUCED_ONLY
    g_core.edition = KB_EDITION_REDUCED;
    g_core.edition_reason = "flash";
#elif CONFIG_KB_FULL_WITHOUT_PSRAM
    g_core.edition = KB_EDITION_FULL;
#else
    g_core.edition = g_core.psram ? KB_EDITION_FULL : KB_EDITION_REDUCED;
    g_core.edition_reason = g_core.psram ? NULL : "no_psram";
#endif
    g_core.shared = g_core.edition == KB_EDITION_REDUCED;
    g_core.max_units = CONFIG_KB_MAX_UNITS;
#if CONFIG_IDF_TARGET_ESP32
    if (!g_core.psram && g_core.max_units > 8) {
        g_core.max_units = 8; // measured on a classic ESP32 without PSRAM, 2026-12-17
    }
#endif
    *poll_slots = CONFIG_KB_POLL_SLOTS;
    if (!*poll_slots) {
#if CONFIG_IDF_TARGET_ESP32
        *poll_slots = g_core.psram ? 4 : 1;
#else
        *poll_slots = g_core.psram ? 4 : 2;
#endif
    }
    *tls_slots = CONFIG_KB_TLS_SLOTS ? CONFIG_KB_TLS_SLOTS : g_core.psram ? 4 : 2;
    if (g_core.edition == KB_EDITION_FULL && *tls_slots < 3) {
        // A cloud account's session and MQTT over TLS each keep one for as
        // long as they run; requests need at least one more.
        *tls_slots = 3;
    }
    if (g_core.edition == KB_EDITION_FULL) {
        ESP_LOGI("boot", "Full bridge; PSRAM %u KB", (unsigned)(psram / 1024));
    } else {
        ESP_LOGI("boot", "Reduced bridge (%s): Daikin DSIOT adapters only", g_core.edition_reason);
    }
}

kb_edition_t kb_core_edition(void)
{
    return g_core.edition;
}

const char *kb_core_edition_reason(void)
{
    return g_core.edition_reason;
}

bool kb_core_has_psram(void)
{
    return g_core.psram;
}

int kb_core_max_units(void)
{
    return g_core.max_units;
}

void kb_core_skip_integration(const char *id)
{
    if (id && g_core.n_skipped < KB_MAX_INTEGRATIONS) {
        g_core.skipped[g_core.n_skipped++] = id;
    }
}

static bool skipped(const char *integration)
{
    for (int i = 0; i < g_core.n_skipped; i++) {
        if (strcmp(g_core.skipped[i], integration) == 0) {
            return true;
        }
    }
    return false;
}

esp_err_t kb_core_init(void)
{
    g_core.lock = xSemaphoreCreateRecursiveMutex();
    int poll_slots, tls_slots;
    settle_edition(&poll_slots, &tls_slots);
    g_core.tls = xSemaphoreCreateCounting(tls_slots, tls_slots);
    g_core.tls_slots = tls_slots;
    g_core.poll_slots = xSemaphoreCreateCounting(poll_slots, poll_slots);
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(g_core.mac_hex, sizeof(g_core.mac_hex), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3],
             mac[4], mac[5]);
    core_lock();
    kb_settings_foreach("u", load_unit, NULL);
    core_unlock();
    core_discovery_init();
    return ESP_OK;
}

esp_err_t kb_core_register(const kb_integration_t *integration)
{
    if (!integration || !integration->id) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(integration->id) > KB_INTEG_ID_MAX || strlen(integration->brand) >= KB_BRAND_LEN) {
        ESP_LOGE("boot", "%s not registered: its id or brand is too long", integration->id);
        return ESP_ERR_INVALID_SIZE;
    }
    if (g_core.n_integ >= KB_MAX_INTEGRATIONS) {
        ESP_LOGE("boot", "%s not registered: at most %d integrations", integration->id, KB_MAX_INTEGRATIONS);
        return ESP_ERR_NO_MEM;
    }
    core_lock();
    g_core.integ[g_core.n_integ++] = integration;
    core_unlock();
    return ESP_OK;
}

static void start_accounts(void)
{
    for (int i = 0; i < g_core.n_integ; i++) {
        const kb_integration_t *in = g_core.integ[i];
        if (!in->account || !in->account_start) {
            continue;
        }
        char key[16];
        snprintf(key, sizeof(key), "a_%s", in->id);
        cJSON *doc = kb_settings_load(key);
        if (cJSON_IsObject(doc)) {
            g_core.acct[i].state = KB_ACCOUNT_CONNECTING;
            ESP_LOGI("cloud", "%s account: starting session", in->brand);
            in->account_start(doc);
        }
        cJSON_Delete(doc);
    }
}

esp_err_t kb_core_start(void)
{
    core_lock();
    for (int i = 0; i < g_core.n_units; i++) {
        kb_unit_t *u = g_core.units[i];
        int idx = core_integ_index(u->info.integration);
        u->integ = idx >= 0 ? g_core.integ[idx] : NULL;
        u->info.supported = u->integ != NULL && u->info.kind != KB_KIND_UNKNOWN;
        if (!u->info.supported && skipped(u->info.integration)) {
            u->integ = NULL;
            strlcpy(u->info.unsupported, "needs_full", sizeof(u->info.unsupported));
            ESP_LOGW("boot", "%s (%s) needs a full bridge; kept as is", u->info.name, u->info.id);
        } else if (!u->info.supported) {
            u->integ = NULL;
            ESP_LOGW("boot", "%s (%s) is not supported by this version; kept as is", u->info.name, u->info.id);
        } else {
            core_unit_brand(u);
            if (g_core.edition == KB_EDITION_REDUCED && u->integ->runs_reduced &&
                !u->integ->runs_reduced(cJSON_GetObjectItemCaseSensitive(u->doc, "cfg"))) {
                u->info.supported = false;
                u->integ = NULL;
                strlcpy(u->info.unsupported, "needs_full", sizeof(u->info.unsupported));
                ESP_LOGW("boot", "%s (%s) needs a full bridge; kept as is", u->info.name, u->info.id);
            }
        }
    }
    g_core.started = true;
    core_unlock();
    start_accounts();
    core_lock();
    for (int i = 0; i < g_core.n_units; i++) {
        core_start_unit(g_core.units[i]);
    }
    core_unlock();
    ESP_LOGI("boot", "%d units, %d integrations", g_core.n_units, g_core.n_integ);
    return ESP_OK;
}

static volatile uint32_t s_net_ups;

uint32_t kb_core_network_ups(void)
{
    return s_net_ups;
}

void kb_core_network_up(void)
{
    s_net_ups = s_net_ups + 1; // only main's network listener calls this
    core_lock();
    if (!g_core.online) {
        g_core.online = true;
        for (int i = 0; i < g_core.n_units; i++) {
            if (g_core.units[i]->task) {
                xTaskNotifyGive(g_core.units[i]->task);
            }
        }
        shared_wake();
    }
    core_unlock();
}

// ---- Reading units -------------------------------------------------------------

int kb_core_unit_count(void)
{
    return g_core.n_units;
}

bool kb_core_unit_get(int index, kb_unit_info_t *out)
{
    core_lock();
    bool ok = index >= 0 && index < g_core.n_units;
    if (ok) {
        *out = g_core.units[index]->info;
    }
    core_unlock();
    return ok;
}

bool kb_core_unit_find(const char *id, kb_unit_info_t *out)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    if (u && out) {
        *out = u->info;
    }
    core_unlock();
    return u != NULL;
}

bool kb_core_unit_by_aid(uint16_t aid, kb_unit_info_t *out)
{
    bool found = false;
    core_lock();
    for (int i = 0; i < g_core.n_units && !found; i++) {
        if (g_core.units[i]->info.aid == aid) {
            *out = g_core.units[i]->info;
            found = true;
        }
    }
    core_unlock();
    return found;
}

bool kb_core_unit_by_endpoint(uint16_t endpoint, kb_unit_info_t *out)
{
    bool found = false;
    core_lock();
    for (int i = 0; i < g_core.n_units && !found; i++) {
        if (g_core.units[i]->info.endpoint == endpoint) {
            *out = g_core.units[i]->info;
            found = true;
        }
    }
    core_unlock();
    return found;
}

esp_err_t kb_core_unit_set_endpoint(const char *id, uint16_t endpoint)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (u) {
        u->info.endpoint = endpoint;
        kb_json_set_num(u->doc, "ep", endpoint);
        err = kb_settings_save(u->key, u->doc);
    }
    core_unlock();
    return err;
}

esp_err_t kb_core_unit_set_endpoint_outdoor(const char *id, uint16_t endpoint)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (u) {
        u->info.endpoint_outdoor = endpoint;
        kb_json_set_num(u->doc, "ep_out", endpoint);
        err = kb_settings_save(u->key, u->doc);
    }
    core_unlock();
    return err;
}

bool kb_core_cool_only_offered(const kb_unit_info_t *u)
{
    const kb_integration_t *in = kb_core_integration_find(u->integration);
    return in && in->offers_cool_only && u->kind == KB_KIND_CLIMATE;
}

esp_err_t kb_core_unit_set_cool_only(const char *id, bool on)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    if (!u) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    if (!u->integ || !u->integ->offers_cool_only || u->info.kind != KB_KIND_CLIMATE) {
        core_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (on) {
        kb_json_set_bool(u->doc, "cool_only", true);
    } else {
        cJSON_DeleteItemFromObjectCaseSensitive(u->doc, "cool_only");
    }
    esp_err_t err = kb_settings_save(u->key, u->doc);
    u->info.cool_only = on;
    if (on && u->info.caps_known) {
        // Gone at once; the poll below brings the limits that depend on them.
        cool_only_mask(u->info.kind, &u->info.caps);
        kb_json_set_item(u->doc, "caps", caps_to_json(&u->info.caps));
        kb_settings_save(u->key, u->doc);
    }
    if (u->running) {
        u->poll_now = true;
        unit_wake(u, false);
    }
    core_unlock();
    core_emit(KB_EV_STATE, id);
    return err;
}

int kb_core_local_units(char *ids, size_t len)
{
    int n = 0;
    size_t used = 0;
    if (len) {
        ids[0] = '\0';
    }
    core_lock();
    for (int i = 0; i < g_core.n_units; i++) {
        kb_unit_info_t *info = &g_core.units[i]->info;
        if (info->health.answered_locally && info->supported) {
            int w = snprintf(ids + used, used < len ? len - used : 0, "%s%s", n ? "," : "", info->id);
            if (w > 0 && used + (size_t)w < len) {
                used += (size_t)w;
                n++;
            }
        }
    }
    core_unlock();
    return n;
}

// ---- Changing units --------------------------------------------------------------

esp_err_t kb_core_command(const char *id, const kb_change_t *change, kb_done_cb done, void *ctx)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    if (!u) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    if (!u->info.supported || !u->running) {
        core_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (u->info.health.state == KB_HEALTH_OFFLINE) {
        core_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if ((change->mask & KB_CHG_MODE) && u->info.kind == KB_KIND_CLIMATE && u->info.caps_known && u->info.caps.modes &&
        !(u->info.caps.modes & KB_MODE_BIT(change->mode))) {
        // A mode the unit doesn't offer (Heat on one marked as cooling only),
        // whichever app or page asks.
        core_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
    // A level above the unit's fastest becomes its fastest, here once, so
    // no integration sees one it doesn't have (levels 6..10 came with
    // Dyson; units that don't say how many have five).
    kb_change_t ch = *change;
    if ((ch.mask & KB_CHG_FAN) && ch.fan >= KB_FAN_L1) {
        int levels = u->info.caps.fan_levels ? u->info.caps.fan_levels : 5;
        if (ch.fan > KB_FAN_LEVEL(levels)) {
            ch.fan = KB_FAN_LEVEL(levels);
        }
    }
    change = &ch;
    int64_t now = core_now_ms();
    if (u->has_pending) {
        kb_change_merge(&u->pending, change);
    } else {
        u->pending = *change;
        u->has_pending = true;
        u->pending_since_ms = now;
    }
    u->send_at_ms = kb_change_due(&u->pending, u->pending_since_ms, now);
    if (done) {
        if (u->n_waiters < KB_MAX_WAITERS) {
            u->waiters[u->n_waiters].cb = done;
            u->waiters[u->n_waiters].ctx = ctx;
            u->n_waiters++;
        } else {
            core_unlock();
            done(id, ESP_OK, ctx);
            core_lock();
        }
    }
    unit_wake(u, true);
    core_unlock();
    return ESP_OK;
}

esp_err_t kb_core_poll_now(const char *id)
{
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (u && u->running) {
        u->poll_now = true;
        unit_wake(u, false);
        err = ESP_OK;
    } else if (u) {
        err = ESP_ERR_NOT_SUPPORTED;
    }
    core_unlock();
    return err;
}

esp_err_t kb_core_unit_rename(const char *id, const char *name)
{
    if (!name || !name[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    if (!u) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    strlcpy(u->info.name, name, sizeof(u->info.name));
    kb_json_set_str(u->doc, "name", u->info.name);
    esp_err_t err = kb_settings_save(u->key, u->doc);
    core_unlock();
    core_emit(KB_EV_UNITS, id);
    return err;
}

esp_err_t kb_core_unit_set_show(const char *id, uint32_t on, uint32_t off)
{
    if (on & off) {
        return ESP_ERR_INVALID_ARG;
    }
    core_lock();
    kb_unit_t *u = core_find_unit(id);
    if (!u) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    // Names unknown to this firmware stay in the document as they are.
    cJSON *show = cJSON_GetObjectItemCaseSensitive(u->doc, "show");
    if (!cJSON_IsObject(show)) {
        cJSON_DeleteItemFromObjectCaseSensitive(u->doc, "show");
        show = cJSON_AddObjectToObject(u->doc, "show");
    }
    esp_err_t err = show ? ESP_OK : ESP_ERR_NO_MEM;
    for (int i = 0; err == ESP_OK && i < KB_SHOW_COUNT_; i++) {
        uint32_t bit = 1u << i;
        if ((on | off) & bit) {
            cJSON_DeleteItemFromObjectCaseSensitive(show, kb_show_name(bit));
            if (!cJSON_AddBoolToObject(show, kb_show_name(bit), (on & bit) != 0)) {
                err = ESP_ERR_NO_MEM;
            }
            u->info.show_on = (u->info.show_on & ~bit) | (on & bit);
            u->info.show_off = (u->info.show_off & ~bit) | (off & bit);
        }
    }
    if (err == ESP_OK) {
        err = kb_settings_save(u->key, u->doc);
    }
    core_unlock();
    // The platforms rebuild an accessory when what it shows changed, which
    // they look at with each state.
    core_emit(KB_EV_UNITS, id);
    core_emit(KB_EV_STATE, id);
    return err;
}

esp_err_t kb_core_unit_remove(const char *id)
{
    core_lock();
    int idx = -1;
    for (int i = 0; i < g_core.n_units; i++) {
        if (strcmp(g_core.units[i]->info.id, id) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    kb_unit_t *u = g_core.units[idx];
    memmove(&g_core.units[idx], &g_core.units[idx + 1], sizeof(g_core.units[0]) * (size_t)(g_core.n_units - idx - 1));
    g_core.n_units--;
    kb_settings_erase(u->key);
    u->removing = true;
    char name[KB_NAME_LEN];
    strlcpy(name, u->info.name, sizeof(name));
    // Its own task, or a shared task talking to it, closes and frees it.
    bool task_frees = u->task != NULL || u->busy;
    if (u->task) {
        xTaskNotifyGive(u->task);
    }
    core_unlock();
    if (!task_frees) {
        unit_free(u);
    }
    ESP_LOGI(TAG, "%s (%s) removed", name, id);
    core_emit(KB_EV_UNITS, id);
    return ESP_OK;
}

// ---- Integrations and accounts ----------------------------------------------------

int kb_core_integration_count(void)
{
    return g_core.n_integ;
}

const kb_integration_t *kb_core_integration_get(int index)
{
    return index >= 0 && index < g_core.n_integ ? g_core.integ[index] : NULL;
}

const kb_integration_t *kb_core_integration_find(const char *id)
{
    int i = core_integ_index(id);
    return i >= 0 ? g_core.integ[i] : NULL;
}

int kb_core_integration_units(const char *id)
{
    int n = 0;
    core_lock();
    for (int i = 0; i < g_core.n_units; i++) {
        if (strcmp(g_core.units[i]->info.integration, id) == 0) {
            n++;
        }
    }
    core_unlock();
    return n;
}

int kb_core_account_units(const char *id)
{
    int i = core_integ_index(id);
    if (i < 0) {
        return 0;
    }
    const kb_integration_t *in = g_core.integ[i];
    int n = 0;
    core_lock();
    for (int u = 0; u < g_core.n_units; u++) {
        kb_unit_t *un = g_core.units[u];
        if (strcmp(un->info.integration, id) == 0 &&
            (!in->needs_account || in->needs_account(cJSON_GetObjectItemCaseSensitive(un->doc, "cfg")))) {
            n++;
        }
    }
    core_unlock();
    return n;
}

typedef struct {
    const kb_integration_t *integ;
    char user[96];
    char password[132]; // the longest password_max is 128
    char code[16];
    char region[4];
    char err[64];
} sign_in_job_t;

static void sign_in_drop(void *arg)
{
    sign_in_job_t *job = arg;
    memset(job->password, 0, sizeof(job->password));
    memset(job->code, 0, sizeof(job->code));
    free(job);
}

// Stores the document of an account just signed in and starts its session.
esp_err_t core_account_keep(const kb_integration_t *in, cJSON *doc)
{
    char key[16];
    snprintf(key, sizeof(key), "a_%s", in->id);
    esp_err_t err = kb_settings_save(key, doc);
    if (err == ESP_OK && in->account_start) {
        if (in->account_stop) {
            in->account_stop();
        }
        int i = core_integ_index(in->id);
        if (i >= 0) {
            g_core.acct[i].state = KB_ACCOUNT_CONNECTING;
        }
        in->account_start(doc);
    }
    return err;
}

static esp_err_t sign_in_work(void *arg)
{
    sign_in_job_t *job = arg;
    cJSON *doc = cJSON_CreateObject();
    if (job->region[0]) {
        kb_json_set_str(doc, "region", job->region);
    }
    esp_err_t err = job->integ->account_sign_in(job->user, job->password, job->code[0] ? job->code : NULL, doc, job->err,
                                                sizeof(job->err));
    if (err == ESP_OK) {
        if (!cJSON_GetObjectItemCaseSensitive(doc, "user")) {
            kb_json_set_str(doc, "user", job->user);
        }
        // A token-only account keeps the key, empty, as older versions did.
        kb_json_set_str(doc, "pass", job->integ->account->token_only ? "" : job->password);
        err = core_account_keep(job->integ, doc);
    }
    cJSON_Delete(doc);
    return err;
}

bool kb_core_account_region_ok(const char *integration, const char *region)
{
    const kb_integration_t *in = kb_core_integration_find(integration);
    const char *list = in && in->account ? in->account->regions : NULL;
    if (!list || (in->account->link && region && !region[0])) {
        return !region || !region[0];
    }
    if (!region || strlen(region) != 2) {
        return false;
    }
    for (const char *p = list; *p;) {
        if (p[0] == region[0] && p[1] == region[1] && (p[2] == ',' || p[2] == '\0')) {
            return true;
        }
        p = strchr(p, ',');
        if (!p) {
            break;
        }
        p++;
    }
    return false;
}

bool kb_core_account_is_other(const char *integration, const char *user)
{
    cJSON *had = kb_core_account_doc(integration);
    const char *had_user = had ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(had, "user")) : NULL;
    bool other = had_user && had_user[0] && strcasecmp(had_user, user ? user : "") != 0;
    cJSON_Delete(had);
    return other;
}

static esp_err_t set_region(const char *integration, const char *region, bool only_first)
{
    region = region ? region : "";
    if (!kb_core_account_region_ok(integration, region)) {
        return ESP_ERR_INVALID_ARG;
    }
    core_lock();
    cJSON *doc = kb_core_account_doc(integration);
    if (!doc) {
        core_unlock();
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = ESP_OK;
    const char *now = kb_json_str(doc, "region", "");
    if (strcmp(now, region) != 0 && !(only_first && now[0])) {
        char key[16];
        snprintf(key, sizeof(key), "a_%s", integration);
        kb_json_set_str(doc, "region", region);
        err = kb_settings_save(key, doc);
    }
    core_unlock();
    cJSON_Delete(doc);
    if (err == ESP_OK) {
        core_emit(KB_EV_ACCOUNT, NULL);
    }
    return err;
}

esp_err_t kb_core_account_set_region(const char *integration, const char *region)
{
    return set_region(integration, region, false);
}

esp_err_t kb_core_account_found_region(const char *integration, const char *region)
{
    return set_region(integration, region, true);
}

esp_err_t kb_core_account_sign_in(const char *integration, const char *user, const char *password, const char *code,
                                  const char *region, char *err, size_t err_len)
{
    const kb_integration_t *in = kb_core_integration_find(integration);
    if (!in || !in->account || !in->account_sign_in) {
        return ESP_ERR_NOT_FOUND;
    }
    // One account per brand (user's decision, 2026-12-21): each account's
    // devices and session cost memory, so another account of the same
    // brand waits until the first is signed out. The same account may
    // sign in again (after its password changed).
    if (kb_core_account_is_other(in->id, user)) {
        ESP_LOGW("cloud", "%s account: another account is signed in; sign it out first", in->brand);
        if (err_len) {
            strlcpy(err, "another account", err_len);
        }
        return KB_ACCOUNT_OTHER;
    }
    if (in->account->keeps_tls && !kb_core_tls_keep_fits(in->id)) {
        ESP_LOGW("cloud", "%s account: not signed in, the connection limit is reached", in->brand);
        if (err_len) {
            strlcpy(err, "connection limit", err_len);
        }
        return ESP_ERR_NOT_ALLOWED;
    }
    sign_in_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        return ESP_ERR_NO_MEM;
    }
    job->integ = in;
    strlcpy(job->user, user ? user : "", sizeof(job->user));
    strlcpy(job->password, password ? password : "", sizeof(job->password));
    strlcpy(job->code, code ? code : "", sizeof(job->code));
    strlcpy(job->region, region ? region : "", sizeof(job->region));
    ESP_LOGI("cloud", "%s account: %s", in->brand, job->code[0] ? "signing in with the code" : "signing in");
    // A TLS handshake to a cloud needs about 33 KB at its peak (measured on
    // a classic ESP32), as much as a poll and the web UI together. Where
    // polls take turns because memory is short, the sign-in takes a turn
    // too, so no poll runs beside it.
    bool slot = xSemaphoreTake(g_core.poll_slots, pdMS_TO_TICKS(SIGN_IN_SLOT_WAIT_MS)) == pdTRUE;
    uint32_t fails = s_alloc_failures;
    uint32_t stack = in->account->sign_in_stack ? in->account->sign_in_stack : 10240;
    bool abandoned;
    esp_err_t res = core_run_in_worker(sign_in_work, sign_in_drop, job, stack, 45000, &abandoned);
    if (slot) {
        xSemaphoreGive(g_core.poll_slots);
    }
    if (res == ESP_ERR_NOT_ALLOWED) {
        res = ESP_FAIL; // that answer means the connection limit
    }
    if (abandoned) {
        // The worker owns the job now. A sign-in that itself answers
        // ESP_ERR_TIMEOUT has ended, and its job is freed below.
        if (err_len) {
            strlcpy(err, "Timeout", err_len);
        }
        return res;
    }
    if (res != ESP_OK && res != ESP_ERR_INVALID_ARG && !kb_account_wants_code(res) && res != KB_ACCOUNT_TOO_MANY &&
        res != KB_ACCOUNT_CODE_EXPIRED && res != KB_ACCOUNT_LOCKED && res != KB_ACCOUNT_TERMS &&
        s_alloc_failures != fails) {
        // The request failed because memory ran out, not because the
        // cloud can't be reached; the password was probably never sent.
        res = ESP_ERR_NO_MEM;
        strlcpy(job->err, "not enough memory", sizeof(job->err));
    }
    if (err_len) {
        strlcpy(err, job->err, err_len);
    }
    if (res == ESP_OK) {
        ESP_LOGI("cloud", "%s account: signed in", in->brand);
        // The account's devices, so the page lists them after the sign-in.
        kb_core_discover_integration(in->id);
    } else if (kb_account_wants_code(res)) {
        ESP_LOGI("cloud", "%s account: %s", in->brand,
                 res == KB_ACCOUNT_CODE_APP ? "a code from the authenticator app is needed" : "the service sent a code");
    } else {
        ESP_LOGW("cloud", "%s account: sign-in failed: %s", in->brand, job->err[0] ? job->err : esp_err_to_name(res));
    }
    memset(job->password, 0, sizeof(job->password));
    memset(job->code, 0, sizeof(job->code));
    free(job);
    if (!kb_account_wants_code(res)) {
        core_emit(KB_EV_ACCOUNT, NULL);
    }
    return res;
}

esp_err_t kb_core_account_sign_out(const char *integration, int *removed)
{
    if (removed) {
        *removed = 0;
    }
    int i = core_integ_index(integration);
    if (i < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    const kb_integration_t *in = g_core.integ[i];
    kb_core_account_link_stop(in->id);
    if (in->account_stop) {
        in->account_stop();
    }
    char key[16];
    snprintf(key, sizeof(key), "a_%s", in->id);
    kb_settings_erase(key);
    snprintf(key, sizeof(key), "t_%s", in->id);
    kb_settings_erase(key);
    g_core.acct[i].state = KB_ACCOUNT_NONE;
    g_core.acct[i].error[0] = '\0';
    // What its account listed goes, so none of it can be added again
    // without signing in.
    core_discovery_forget(in->id);
    // Its units go too (user's decision, 2026-12-19), the same way as when
    // each is removed on its own: HomeKit, Matter and MQTT drop them. The
    // session is stopped first, as it is when units are removed after a
    // sign-out by hand. Units the integration reaches without the account
    // (added by address) stay.
    int n = 0;
    for (;;) {
        char id[KB_ID_LEN] = "";
        core_lock();
        for (int u = 0; u < g_core.n_units; u++) {
            kb_unit_t *un = g_core.units[u];
            if (strcmp(un->info.integration, in->id) == 0 &&
                (!in->needs_account || in->needs_account(cJSON_GetObjectItemCaseSensitive(un->doc, "cfg")))) {
                strlcpy(id, un->info.id, sizeof(id));
                break;
            }
        }
        core_unlock();
        if (!id[0] || kb_core_unit_remove(id) != ESP_OK) {
            break;
        }
        n++;
    }
    if (removed) {
        *removed = n;
    }
    ESP_LOGI("cloud", "%s account: signed out; %d device(s) removed", in->brand, n);
    core_emit(KB_EV_ACCOUNT, NULL);
    return ESP_OK;
}

kb_account_state_t kb_core_account_state(const char *integration, char *user, size_t user_len)
{
    int i = core_integ_index(integration);
    if (user_len) {
        user[0] = '\0';
    }
    if (i < 0) {
        return KB_ACCOUNT_NONE;
    }
    char key[16];
    snprintf(key, sizeof(key), "a_%s", integration);
    cJSON *doc = kb_settings_load(key);
    if (!doc) {
        return KB_ACCOUNT_NONE;
    }
    if (user_len) {
        strlcpy(user, kb_json_str(doc, "user", ""), user_len);
    }
    cJSON_Delete(doc);
    return g_core.acct[i].state == KB_ACCOUNT_NONE ? KB_ACCOUNT_CONNECTING : g_core.acct[i].state;
}

void kb_core_account_set_state(const char *integration, kb_account_state_t state, const char *error)
{
    int i = core_integ_index(integration);
    if (i < 0) {
        return;
    }
    bool changed = g_core.acct[i].state != state;
    g_core.acct[i].state = state;
    strlcpy(g_core.acct[i].error, error ? error : "", sizeof(g_core.acct[i].error));
    if (changed) {
        core_emit(KB_EV_ACCOUNT, NULL);
    }
}

cJSON *kb_core_account_tokens_load(const char *integration)
{
    char key[16];
    snprintf(key, sizeof(key), "t_%s", integration);
    return kb_settings_load(key);
}

esp_err_t kb_core_account_tokens_save(const char *integration, const cJSON *tokens)
{
    char key[16];
    snprintf(key, sizeof(key), "t_%s", integration);
    return tokens ? kb_settings_save(key, tokens) : kb_settings_erase(key);
}

cJSON *kb_core_account_doc(const char *integration)
{
    char key[16];
    snprintf(key, sizeof(key), "a_%s", integration);
    return kb_settings_load(key);
}

// ---- Bridge-wide services ------------------------------------------------------------

esp_err_t kb_core_tls_error(int mbedtls_error, char *err, size_t err_len)
{
    int code = mbedtls_error < 0 ? -mbedtls_error : mbedtls_error;
    if (code == -MBEDTLS_ERR_SSL_ALLOC_FAILED) {
        snprintf(err, err_len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    snprintf(err, err_len, "Connection failed (TLS -0x%04x)", (unsigned)code);
    switch (code) {
    case 0:
    case -MBEDTLS_ERR_SSL_BAD_INPUT_DATA:     // this side's, now and then: says nothing about the other
    case -MBEDTLS_ERR_SSL_INVALID_RECORD:     // not TLS at all
    case -MBEDTLS_ERR_SSL_CONN_EOF:
    case -MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY:
    case -MBEDTLS_ERR_SSL_TIMEOUT:
    case -MBEDTLS_ERR_NET_CONN_RESET:
    case -MBEDTLS_ERR_NET_RECV_FAILED:
    case -MBEDTLS_ERR_NET_SEND_FAILED:
        return ESP_FAIL;
    default:
        return KB_ERR_TLS;
    }
}

bool kb_core_tls_acquire(uint32_t timeout_ms)
{
    return xSemaphoreTake(g_core.tls, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void kb_core_tls_release(void)
{
    xSemaphoreGive(g_core.tls);
}

void kb_core_tls_keeper(const char *who, bool keeps)
{
    if (!who || !who[0]) {
        return;
    }
    core_lock();
    int free_at = -1;
    bool found = false;
    for (int i = 0; i < (int)(sizeof(g_core.tls_keepers) / sizeof(g_core.tls_keepers[0])); i++) {
        if (strcmp(g_core.tls_keepers[i], who) == 0) {
            if (!keeps) {
                g_core.tls_keepers[i][0] = '\0';
            }
            found = true;
        } else if (!g_core.tls_keepers[i][0] && free_at < 0) {
            free_at = i;
        }
    }
    if (keeps && !found && free_at >= 0) {
        strlcpy(g_core.tls_keepers[free_at], who, sizeof(g_core.tls_keepers[0]));
    }
    core_unlock();
}

bool kb_core_tls_keep_fits(const char *who)
{
    int kept = 0;
    core_lock();
    for (int i = 0; i < (int)(sizeof(g_core.tls_keepers) / sizeof(g_core.tls_keepers[0])); i++) {
        if (g_core.tls_keepers[i][0] && (!who || strcmp(g_core.tls_keepers[i], who) != 0)) {
            kept++;
        }
    }
    for (int i = 0; i < g_core.n_integ; i++) {
        const kb_integration_t *in = g_core.integ[i];
        // An account keeps its connection only while it has units (user's
        // decision, 2026-12-19): without any it connects only to sign in
        // and list devices, on a request's slot.
        if (in->account && in->account->keeps_tls && (!who || strcmp(in->id, who) != 0) &&
            kb_core_account_state(in->id, NULL, 0) != KB_ACCOUNT_NONE && kb_core_integration_units(in->id) > 0) {
            kept++;
        }
    }
    int slots = g_core.tls_slots;
    core_unlock();
    return kept + 1 <= slots - 1;
}

const char *kb_core_bridge_mac_hex(void)
{
    return g_core.mac_hex;
}

bool kb_core_clock_synced(void)
{
    return time(NULL) > 1700000000;
}
