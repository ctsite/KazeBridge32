// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery, and each unit's reads and writes, over the shared socket of
// el_net. Spec: docs/echonet-protocols.md.

#include "kb_int_echonet.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "el_net.h"
#include "el_proto.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "kb_core.h"

#define UNIT_STACK 5120 // 3340 used on an ESP32-S3
#define GAP_MS 300
#define POLL_MS 30000
#define ANSWER_MS 6000           // a node's answer to a read; few need more than a second
#define FIRST_MS 30000           // to the first ones: the specification allows 20 s, some take longer
#define WRITE_MS 10000
#define FULL_EVERY_MS 25000      // a notification between two reads needs none of its own
#define SETTLE_MS 4000           // units take a write before they do it, and read back the old value meanwhile
#define BATCH_MAX 14             // properties in one read
#define RELOCATE_AFTER_FAILS 3
#define RELOCATE_EVERY_MS (10 * 60 * 1000)
#define SEARCH_MS 3000
#define RELOCATE_MS 10000
#define NODE_MS 2000             // what a search left out, asked of the node itself
#define MAX_NODES 48             // lights, meters and water heaters answer a search too

static const char *TAG = "poll";

typedef struct el_unit {
    struct el_unit *next;
    kb_unit_t *unit;
    cJSON *cfg;
    char ip[EL_IP_LEN];
    uint32_t obj;
    uint32_t maker;
    el_map_t get;
    el_map_t set;
    bool have_maps;
    uint8_t batch;               // properties it answers in one read
    uint8_t vpos;                // where the louvre last stood still
    int fails;
    int64_t read_ms;             // the last whole read
    int64_t sent_ms;             // the last write
    int64_t searched_ms;
    el_ac_t ac;                  // with s_lock
    bool heard;                  // with s_lock: a notification changed ac
    el_reply_t reply;
} el_unit_t;

static SemaphoreHandle_t s_lock; // s_units and what is marked above
static el_unit_t *s_units;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static const char *cfg_str(const cJSON *cfg, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, key));
    return s ? s : "";
}

static void set_str(cJSON *cfg, const char *key, const char *value)
{
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
    cJSON_AddStringToObject(cfg, key, value);
}

static void mac_text(const uint8_t m[6], char out[KB_MAC_LEN])
{
    snprintf(out, KB_MAC_LEN, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
}

// ---- Notifications ----------------------------------------------------------------

static void keep_vpos(el_unit_t *u)
{
    if (u->ac.dir == 0x42 && u->ac.vpos) {
        u->vpos = u->ac.vpos;
    }
}

static void heard(const char *ip, const el_frame_t *f)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (el_unit_t *u = s_units; u; u = u->next) {
        if (u->obj == f->from && u->have_maps && !strcmp(u->ip, ip)) {
            el_ac_take(&u->ac, f);
            keep_vpos(u);
            u->heard = true;
            kb_unit_request_poll(u->unit); // takes no lock
        }
    }
    xSemaphoreGive(s_lock);
}

// ---- Reading ----------------------------------------------------------------------

static esp_err_t get(el_unit_t *u, const uint8_t *epcs, int n, uint32_t timeout_ms)
{
    el_prop_t p[BATCH_MAX];
    for (int i = 0; i < n; i++) {
        p[i] = (el_prop_t){.epc = epcs[i]};
    }
    return el_net_ask(u->ip, u->obj, EL_GET, p, n, &u->reply, timeout_ms);
}

typedef void (*take_fn)(el_unit_t *u, const el_frame_t *f);

// Read properties, as many at a time as the unit answers. Some answer
// nothing at all when asked for more than they can: one that still answers
// a single property, but not the same read again, is asked for half as many
// from then on.
static esp_err_t read_props(el_unit_t *u, const uint8_t *epcs, int n, uint32_t timeout_ms, take_fn take)
{
    int done = 0;
    bool again = false;
    while (done < n) {
        int k = n - done < u->batch ? n - done : u->batch;
        esp_err_t e = get(u, epcs + done, k, timeout_ms);
        if (e == ESP_ERR_TIMEOUT && k > 1) {
            static const uint8_t POWER = 0x80;
            e = get(u, &POWER, 1, timeout_ms);
            if (e != ESP_OK) {
                return e;
            }
            timeout_ms = ANSWER_MS; // it is there, and awake now
            if (!again) {
                again = true;
                continue;
            }
            again = false;
            u->batch = (uint8_t)((k + 1) / 2);
            ESP_LOGI(TAG, "%s: reading %d properties at a time", kb_unit_id(u->unit), u->batch);
            continue;
        }
        if (e != ESP_OK) {
            return e;
        }
        take(u, &u->reply.f);
        // Fewer answered than asked, without a refusal, are all it can.
        if (u->reply.f.count > 0 && u->reply.f.count < k) {
            k = u->reply.f.count;
            u->batch = (uint8_t)k;
        }
        done += k;
    }
    return ESP_OK;
}

static void take_about(el_unit_t *u, const el_frame_t *f)
{
    el_prop_t p;
    if (el_find(f, EL_EPC_GET_MAP, &p) && p.len) {
        u->have_maps = el_map_read(p.data, p.len, &u->get);
    }
    if (el_find(f, EL_EPC_SET_MAP, &p) && p.len) {
        el_map_read(p.data, p.len, &u->set);
    }
    if (el_find(f, EL_EPC_MAKER, &p) && p.len) {
        u->maker = el_maker_code(&p);
        kb_unit_set_identity(u->unit, el_maker(u->maker), NULL, NULL);
    }
    char s[KB_SERIAL_LEN];
    if (el_find(f, EL_EPC_PRODUCT, &p) && p.len) {
        el_text(&p, s, KB_MODEL_LEN);
        if (s[0]) {
            kb_unit_set_info(u->unit, NULL, NULL, NULL, NULL, s);
        }
    }
    if (el_find(f, EL_EPC_SERIAL, &p) && p.len) {
        el_text(&p, s, sizeof(s));
        if (s[0]) {
            kb_unit_set_identity(u->unit, NULL, NULL, s);
        }
    }
}

static void take_state(el_unit_t *u, const el_frame_t *f)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    el_ac_take(&u->ac, f);
    keep_vpos(u);
    xSemaphoreGive(s_lock);
}

static esp_err_t read_all(el_unit_t *u)
{
    static const uint8_t ABOUT[] = {EL_EPC_SET_MAP, EL_EPC_GET_MAP, EL_EPC_MAKER, EL_EPC_PRODUCT, EL_EPC_SERIAL};
    esp_err_t e = ESP_OK;
    if (!u->have_maps) {
        e = read_props(u, ABOUT, sizeof(ABOUT), FIRST_MS, take_about);
        if (e != ESP_OK) {
            return e;
        }
        if (!u->have_maps) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        uint8_t mac[6];
        char text[KB_MAC_LEN];
        if (el_net_mac(u->ip, mac)) {
            mac_text(mac, text);
            kb_unit_set_info(u->unit, NULL, text, NULL, NULL, NULL);
        }
    }
    uint8_t list[EL_AC_POLL_MAX];
    e = read_props(u, list, el_ac_poll_list(&u->get, list), ANSWER_MS, take_state);
    if (e == ESP_OK && !u->ac.have_power) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return e;
}

// ---- Nodes ------------------------------------------------------------------------

static esp_err_t ask_node(const char *ip, uint8_t epc, el_reply_t *reply, int64_t end, el_prop_t *out)
{
    int64_t left = end - now_ms();
    const el_prop_t p = {.epc = epc};
    if (left < 200) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t e = el_net_ask(ip, EL_OBJ_NODE, EL_GET, &p, 1, reply, left < NODE_MS ? (uint32_t)left : NODE_MS);
    if (e == ESP_OK && !el_find(&reply->f, epc, out)) {
        *out = (el_prop_t){.epc = epc}; // refused
    }
    return e;
}

// Ask a node itself for what its answer to a search left out. Which number
// a unit is known by is for good, so it must not hang on a lost or a short
// answer: false when the node doesn't say. A node without a number of its
// own is asked too, which also puts its MAC address in the network stack's
// table: a search alone doesn't.
static bool complete(el_seen_t *s, el_reply_t *reply, int64_t end)
{
    el_prop_t p;
    if (!s->have_objs) {
        if (ask_node(s->ip, EL_EPC_INSTANCES, reply, end, &p) != ESP_OK) {
            return false;
        }
        s->n_objs = (uint8_t)el_air_objects(&p, s->objs, EL_NODE_OBJS);
        s->have_objs = true;
    }
    if (s->n_objs && !el_node_id_ok(s->id, s->id_len)) {
        if (ask_node(s->ip, EL_EPC_ID, reply, end, &p) != ESP_OK) {
            return false;
        }
        s->id_len = p.len == EL_NODE_ID_LEN ? p.len : 0;
        if (s->id_len) {
            memcpy(s->id, p.data, p.len);
        }
    }
    return true;
}

static bool has_obj(const el_seen_t *s, uint32_t obj)
{
    for (int i = 0; i < s->n_objs; i++) {
        if (s->objs[i] == obj) {
            return true;
        }
    }
    return false;
}

// A unit that stopped answering may have a new address: look for its
// number on the network.
static bool relocate(el_unit_t *u)
{
    int64_t now = now_ms();
    if (u->fails < RELOCATE_AFTER_FAILS || (u->searched_ms && now - u->searched_ms < RELOCATE_EVERY_MS)) {
        return false;
    }
    u->searched_ms = now;
    int64_t end = now + RELOCATE_MS;
    el_seen_t *seen = calloc(MAX_NODES, sizeof(*seen));
    if (!seen) {
        return false;
    }
    bool moved = false;
    int n = el_net_search(NULL, SEARCH_MS, seen, MAX_NODES);
    for (int i = 0; i < n && !moved; i++) {
        uint8_t mac[6];
        char id[EL_LOCAL_ID_LEN];
        if (!complete(&seen[i], &u->reply, end) || !has_obj(&seen[i], u->obj)) {
            continue;
        }
        bool have_mac = el_net_mac(seen[i].ip, mac);
        if (!el_local_id(seen[i].id, seen[i].id_len, have_mac ? mac : NULL, u->obj, id) ||
            strcmp(id, kb_unit_local_id(u->unit)) || !strcmp(seen[i].ip, u->ip)) {
            continue;
        }
        ESP_LOGI(TAG, "%s: found at %s (was %s)", kb_unit_id(u->unit), seen[i].ip, u->ip);
        xSemaphoreTake(s_lock, portMAX_DELAY);
        strlcpy(u->ip, seen[i].ip, sizeof(u->ip));
        xSemaphoreGive(s_lock);
        set_str(u->cfg, "ip", u->ip);
        kb_unit_save_cfg(u->unit);
        kb_unit_set_info(u->unit, u->ip, NULL, NULL, NULL, NULL);
        moved = true;
    }
    free(seen);
    return moved;
}

static void why(el_unit_t *u, esp_err_t e, const char *what)
{
    if (e == ESP_ERR_TIMEOUT) {
        kb_unit_set_error(u->unit, "No answer to %s", what);
    } else if (e == ESP_ERR_INVALID_RESPONSE) {
        kb_unit_set_error(u->unit, "The answer to %s says nothing", what);
    } else {
        kb_unit_set_error(u->unit, "%s couldn't be sent", what);
    }
}

// ---- The unit ---------------------------------------------------------------------

static esp_err_t echonet_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *ip = cfg_str(cfg, "ip");
    uint32_t obj = (uint32_t)strtoul(cfg_str(cfg, "obj"), NULL, 16);
    if (!ip[0] || EL_CLASS(obj) != EL_CLASS_AC) {
        kb_unit_set_error(unit, "No address stored");
        return ESP_ERR_INVALID_ARG;
    }
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    el_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = el_net_use();
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "Port %d can't be used", EL_PORT);
        free(u);
        return e;
    }
    u->unit = unit;
    u->cfg = cfg;
    u->obj = obj;
    u->batch = BATCH_MAX;
    strlcpy(u->ip, ip, sizeof(u->ip));
    el_ac_init(&u->ac);
    kb_unit_set_info(unit, u->ip, NULL, EL_PROTOCOL, NULL, NULL);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    u->next = s_units;
    s_units = u;
    xSemaphoreGive(s_lock);
    *drv = u;
    return ESP_OK;
}

static void echonet_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    el_unit_t *u = drv;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (el_unit_t **p = &s_units; *p; p = &(*p)->next) {
        if (*p == u) {
            *p = u->next;
            break;
        }
    }
    xSemaphoreGive(s_lock);
    el_net_done();
    free(u);
}

static esp_err_t echonet_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    el_unit_t *u = drv;
    int64_t now = now_ms(), settled = u->sent_ms ? u->sent_ms + SETTLE_MS : 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool told = u->heard;
    u->heard = false;
    xSemaphoreGive(s_lock);
    // What a notification said, and what the unit just accepted, are in
    // u->ac already.
    bool skip = u->have_maps && ((told && now - u->read_ms < FULL_EVERY_MS) || now < settled);
    kb_unit_set_poll_interval(unit, now < settled ? (uint32_t)(settled - now) + 100 : POLL_MS);
    if (!skip) {
        esp_err_t e = read_all(u);
        if (e != ESP_OK) {
            u->fails++;
            if (relocate(u)) {
                e = read_all(u);
            }
        }
        if (e != ESP_OK) {
            why(u, e, "a read");
            return e;
        }
        u->fails = 0;
        u->read_ms = now_ms();
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    el_ac_t ac = u->ac;
    xSemaphoreGive(s_lock);
    el_ac_to_kb(&ac, &u->get, &u->set, u->maker, state, caps);
    if (caps->energy && !isnan(ac.energy_wh)) {
        kb_unit_set_energy(unit, ac.energy_wh);
    }
    kb_unit_set_via_cloud(unit, false);
    return ESP_OK;
}

// Write, and take over what the unit accepted. `left` gets those it
// refused: they come back with the value they were sent with.
static esp_err_t write_props(el_unit_t *u, const el_set_t *sets, int n, el_set_t *left, int *n_left)
{
    el_prop_t p[EL_AC_SET_MAX];
    for (int i = 0; i < n; i++) {
        p[i] = (el_prop_t){.epc = sets[i].epc, .len = 1, .data = &sets[i].value};
    }
    *n_left = 0;
    esp_err_t e = el_net_ask(u->ip, u->obj, EL_SETC, p, n, &u->reply, WRITE_MS);
    if (e != ESP_OK) {
        return e;
    }
    bool all = u->reply.f.esv == EL_SET_RES;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < n; i++) {
        el_prop_t r;
        if (all || (el_find(&u->reply.f, sets[i].epc, &r) && r.len == 0)) {
            el_ac_apply(&u->ac, &sets[i]);
        } else {
            left[(*n_left)++] = sets[i];
        }
    }
    xSemaphoreGive(s_lock);
    return ESP_OK;
}

static esp_err_t echonet_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    (void)current;
    el_unit_t *u = drv;
    esp_err_t e = u->have_maps ? ESP_OK : read_all(u);
    if (e != ESP_OK) {
        why(u, e, "a read");
        return e;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    el_ac_t ac = u->ac;
    xSemaphoreGive(s_lock);
    el_set_t sets[EL_AC_SET_MAX], left[EL_AC_SET_MAX];
    int n = el_ac_sets(&ac, &u->set, u->maker, u->vpos, change, sets), refused = 0;
    if (!n) {
        return ESP_OK;
    }
    e = write_props(u, sets, n, left, &refused);
    // Some units refuse a property only beside others: once more, alone.
    for (int i = 0; e == ESP_OK && n > 1 && i < refused; i++) {
        el_set_t again;
        int no = 0;
        e = write_props(u, &left[i], 1, &again, &no);
        if (e == ESP_OK && no) {
            kb_unit_set_error(unit, "Refused property 0x%02X", left[i].epc);
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    if (e != ESP_OK) {
        why(u, e, "a command");
        return e;
    }
    if (n == 1 && refused) {
        kb_unit_set_error(unit, "Refused property 0x%02X", left[0].epc);
        return ESP_ERR_NOT_SUPPORTED;
    }
    u->sent_ms = now_ms();
    return ESP_OK;
}

static bool echonet_runs_reduced(const cJSON *cfg)
{
    (void)cfg;
    return false;
}

// ---- Discovery --------------------------------------------------------------------

static void report(const el_seen_t *s, uint32_t obj, el_reply_t *reply, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    uint32_t maker = 0;
    static const el_prop_t ABOUT[] = {{.epc = EL_EPC_MAKER}, {.epc = EL_EPC_PRODUCT}};
    if (timeout_ms > 500 && el_net_ask(s->ip, obj, EL_GET, ABOUT, 2, reply, timeout_ms) == ESP_OK) {
        el_prop_t p;
        if (el_find(&reply->f, EL_EPC_MAKER, &p)) {
            maker = el_maker_code(&p);
        }
        if (el_find(&reply->f, EL_EPC_PRODUCT, &p)) {
            el_text(&p, c.model, sizeof(c.model));
        }
    }
    uint8_t mac[6];
    bool have_mac = el_net_mac(s->ip, mac);
    char local[EL_LOCAL_ID_LEN];
    if (!el_local_id(s->id, s->id_len, have_mac ? mac : NULL, obj, local)) {
        return;
    }
    snprintf(c.id, sizeof(c.id), EL_INTEGRATION_ID ":%s", local);
    if (have_mac) {
        mac_text(mac, c.mac);
    }
    const char *by = el_maker(maker);
    snprintf(c.maker, sizeof(c.maker), "%s", by);
    if (c.model[0]) {
        snprintf(c.name, sizeof(c.name), "%s%s%s", by, by[0] ? " " : "", c.model);
    } else if (have_mac) {
        snprintf(c.name, sizeof(c.name), "%s %02X%02X", by[0] ? by : EL_BRAND, mac[4], mac[5]);
    } else {
        snprintf(c.name, sizeof(c.name), "%s %s", by[0] ? by : EL_BRAND, s->ip);
    }
    if ((obj & 0xFF) > 1) {
        // Another unit of the same node.
        size_t n = strlen(c.name);
        snprintf(c.name + n, sizeof(c.name) - n, " %u", (unsigned)(obj & 0xFF));
    }
    snprintf(c.protocol, sizeof(c.protocol), "%s", EL_PROTOCOL);
    snprintf(c.ip, sizeof(c.ip), "%s", s->ip);
    switch (EL_CLASS(obj)) {
    case EL_CLASS_AC:
        c.kind = KB_KIND_CLIMATE;
        break;
    case EL_CLASS_PURIFIER:
        c.kind = KB_KIND_AIR_PURIFIER;
        break;
    default:
        c.kind = KB_KIND_VENTILATOR;
        break;
    }
    c.status = EL_CLASS(obj) == EL_CLASS_AC ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "needs_full");
    }
    c.cfg = cJSON_CreateObject();
    if (!c.cfg) {
        return;
    }
    char text[8];
    snprintf(text, sizeof(text), "%06x", (unsigned)obj);
    cJSON_AddStringToObject(c.cfg, "ip", s->ip);
    cJSON_AddStringToObject(c.cfg, "obj", text);
    found(&c, ctx);
}

static esp_err_t look(const char *ip, uint32_t timeout_ms, kb_found_cb found, void *ctx, int *n_found)
{
    int64_t end = now_ms() + timeout_ms - 300;
    esp_err_t e = el_net_use();
    if (e != ESP_OK) {
        return e;
    }
    el_seen_t *seen = calloc(MAX_NODES, sizeof(*seen));
    el_reply_t *reply = malloc(sizeof(*reply));
    e = seen && reply ? ESP_OK : ESP_ERR_NO_MEM;
    int n = e == ESP_OK ? el_net_search(ip, SEARCH_MS, seen, ip ? 1 : MAX_NODES) : 0;
    *n_found = 0;
    for (int i = 0; i < n; i++) {
        if (!complete(&seen[i], reply, end)) {
            ESP_LOGW(TAG, "ECHONET Lite: %s didn't say what it is", seen[i].ip);
            continue;
        }
        for (int k = 0; k < seen[i].n_objs; k++) {
            int64_t left = end - now_ms();
            report(&seen[i], seen[i].objs[k], reply, left < 0 ? 0 : left < 2000 ? (uint32_t)left : 2000, found, ctx);
            (*n_found)++;
        }
    }
    free(seen);
    free(reply);
    el_net_done();
    return e;
}

static esp_err_t echonet_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    int n;
    esp_err_t e = look(NULL, timeout_ms, found, ctx, &n);
    if (e == ESP_OK && n) {
        ESP_LOGI(TAG, "ECHONET Lite: %d device(s) for the air found", n);
    }
    return e;
}

static esp_err_t echonet_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    int n;
    esp_err_t e = look(address, timeout_ms, found, ctx, &n);
    return e == ESP_OK && !n ? ESP_ERR_NOT_FOUND : e;
}

static const kb_integration_t ECHONET = {
    .id = EL_INTEGRATION_ID,
    .brand = EL_BRAND,
    .unit_stack = UNIT_STACK,
    .runs_reduced = echonet_runs_reduced,
    .yields = true,
    .min_gap_ms = GAP_MS,
    .poll_ms = POLL_MS,
    .account = NULL,
    .discover = echonet_discover,
    .probe = echonet_probe,
    .open = echonet_open,
    .poll = echonet_poll,
    .apply = echonet_apply,
    .close = echonet_close,
};

const kb_integration_t *kb_int_echonet(void)
{
    static StaticSemaphore_t lock;
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&lock);
        el_net_init(heard);
    }
    return &ECHONET;
}
