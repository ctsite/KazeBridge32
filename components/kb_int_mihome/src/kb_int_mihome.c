// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_mihome: devices of Xiaomi Home that treat a room's air. The account
// gives the list, each device's key and its type; the type's public
// specification says what it can do (xm_spec.c). Status and commands go over
// the local network where the device takes them, else through the cloud
// (docs/mihome-protocols.md).

#include "kb_int_mihome.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "kb_core.h"
#include "xm_cloud.h"
#include "xm_lan.h"
#include "xm_proto.h"
#include "xm_spec.h"

#define PROTOCOL "MIoT"
#define LAN_POLL_MS 30000
#define CLOUD_POLL_MS 60000
#define LAN_PAUSE_US (5LL * 60 * 1000 * 1000)   // after it failed twice; the cloud answers meanwhile
#define FIND_MS 1500
#define OVERLAY_US (10LL * 1000 * 1000)         // the cloud may still give the old values this long
#define SPEC_RETRY_US (10LL * 60 * 1000 * 1000)
#define CHUNK 10                                // properties in one local request
#define CLOUD_CHUNK XM_P_COUNT
#define MAX_DEVICES CONFIG_KB_INT_MIHOME_MAX_DEVICES

static const char *TAG = "poll";

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;                          // kb_core's, this unit's own copy
    char did[XM_DID_LEN];
    char region[3];
    char ip[16];
    uint64_t number;                     // the did, when it is one the local protocol can name
    uint8_t token[XM_TOKEN_LEN];
    bool has_token;
    xm_profile_t profile;
    bool have_profile;
    int64_t spec_next_us;                // not before, to read the specification again
    bool mode_known;                     // a bathroom heater was seen running, or somebody chose a mode
    // The local network.
    bool lan_never;                      // it said that it doesn't take these requests there
    bool lan_on;                         // the last answer came that way
    int lan_fails, chunk;
    int64_t lan_next_us;
    // What the last command set, while the cloud may not know it yet.
    xm_values_t sent;
    int64_t sent_us;
} xm_unit_t;

// ---- Discovery ------------------------------------------------------------------------

static bool is_number(const char *s)
{
    size_t n = strspn(s, "0123456789");
    return n && n < 20 && !s[n];
}

static void add_candidate(const xm_device_t *d, const char *region, const xm_profile_t *p, bool known, kb_found_cb found,
                          void *ctx)
{
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    bool local = d->token[0] && d->ip[0] && is_number(d->did);
    snprintf(c.id, sizeof(c.id), XM_INTEGRATION_ID ":%s", d->did);
    snprintf(c.name, sizeof(c.name), "%s", d->name[0] ? d->name : d->model);
    snprintf(c.protocol, sizeof(c.protocol), "%s", PROTOCOL);
    snprintf(c.ip, sizeof(c.ip), "%s", local ? d->ip : "");
    snprintf(c.mac, sizeof(c.mac), "%s", d->mac);
    snprintf(c.model, sizeof(c.model), "%s", d->model);
    snprintf(c.firmware, sizeof(c.firmware), "%s", d->firmware);
    // Other makers' devices are in Xiaomi Home too; only its own say so.
    snprintf(c.maker, sizeof(c.maker), "%s", strncmp(d->model, "xiaomi.", 7) == 0 ? XM_MAKER : "");
    c.kind = xm_kind_of(d->urn, d->model);
    c.status = known && d->online ? KB_CAND_READY : KB_CAND_UNSUPPORTED;
    snprintf(c.reason, sizeof(c.reason), "%s", known && !d->online ? "offline" : "");
    c.cloud = !local;
    c.cfg = cJSON_CreateObject();
    cJSON_AddStringToObject(c.cfg, "did", d->did);
    cJSON_AddStringToObject(c.cfg, "region", region);
    cJSON_AddStringToObject(c.cfg, "urn", d->urn);
    if (d->token[0]) {
        cJSON_AddStringToObject(c.cfg, "token", d->token);
    }
    if (local) {
        cJSON_AddStringToObject(c.cfg, "ip", d->ip);
    }
    if (p) {
        cJSON_AddItemToObject(c.cfg, "profile", xm_profile_save(p));
    }
    found(&c, ctx);
}

static void list_devices(const xm_device_t *d, int n, const char *region, kb_found_cb found, void *ctx)
{
    // Several of one type, a fan in every room, share a specification.
    bool *done = calloc((size_t)n, sizeof(*done));
    xm_profile_t *p = malloc(sizeof(*p));
    for (int i = 0; done && p && i < n; i++) {
        if (done[i]) {
            continue;
        }
        char err[64];
        esp_err_t e = xm_cloud_spec(d[i].urn, p, err, sizeof(err));
        bool none = e == ESP_ERR_NOT_SUPPORTED || e == ESP_ERR_NOT_FOUND || e == ESP_ERR_INVALID_ARG;
        if (e != ESP_OK) {
            ESP_LOGW("cloud", XM_BRAND ": %s: %s", d[i].model, err);
        }
        for (int j = i; j < n; j++) {
            if (!done[j] && !strcmp(d[i].urn, d[j].urn) && (d[i].urn[0] || i == j)) {
                // Without an answer it can be added all the same: the unit
                // reads its specification once it runs.
                add_candidate(&d[j], region, e == ESP_OK ? p : NULL, !none, found, ctx);
                done[j] = true;
            }
        }
    }
    free(done);
    free(p);
}

// The region the person chose or an earlier search found, or "".
static void kept_region(char out[3])
{
    cJSON *doc = kb_core_account_doc(XM_INTEGRATION_ID);
    const char *r = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "region"));
    snprintf(out, 3, "%s", xm_region_server(r) ? r : "");
    cJSON_Delete(doc);
}

static esp_err_t mihome_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    (void)timeout_ms;                    // kb_core waits for the list, however long it takes
    if (!xm_cloud_signed_in()) {
        return ESP_OK;
    }
    char region[3], err[64] = "";
    kept_region(region);
    xm_device_t *d = calloc(MAX_DEVICES, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    int n = 0, others = 0;
    esp_err_t e = ESP_OK;
    if (region[0]) {
        e = xm_cloud_devices(region, d, MAX_DEVICES, &n, &others, err, sizeof(err));
    } else {
        // Nobody chose a region: the first server with air devices is the
        // one, and the page shows which it was.
        esp_err_t missed = ESP_OK;
        char chosen[3] = "";
        const uint32_t account = xm_cloud_account();
        for (const char *p = XM_REGIONS; !n && p && !chosen[0] && xm_cloud_account() == account; p = strchr(p, ',')) {
            p += *p == ',';
            snprintf(region, sizeof(region), "%.2s", p);
            int o;
            e = xm_cloud_devices(region, d, MAX_DEVICES, &n, &o, err, sizeof(err));
            others += o;
            if (e != ESP_OK) {
                missed = e;
                if (e != ESP_FAIL) {
                    break;               // the account or a pause, the same everywhere
                }
                // One server out of reach doesn't hide the others.
            }
            // Somebody may choose one meanwhile; kb_core then searches again.
            kept_region(chosen);
        }
        if (!n) {
            e = missed;
        } else if (missed == ESP_OK && xm_cloud_account() == account) {
            // The account's own could be one that didn't answer: then the
            // next search looks again.
            kb_core_account_found_region(XM_INTEGRATION_ID, region);
        }
    }
    if (n) {
        ESP_LOGI("cloud", XM_BRAND ": %d air devices in region %s, %d others left out", n, region, others);
        list_devices(d, n, region, found, ctx);
    } else if (e == ESP_OK) {
        ESP_LOGI("cloud", XM_BRAND ": no air devices on the account, %d others", others);
    } else {
        ESP_LOGW("cloud", XM_BRAND ": device list not read: %s", err);
    }
    memset(d, 0, MAX_DEVICES * sizeof(*d));
    free(d);
    return e;
}

// ---- Units ------------------------------------------------------------------------------

static const char *cfg_str(const cJSON *cfg, const char *name)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, name));
    return s ? s : "";
}

static esp_err_t mihome_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *did = cfg_str(cfg, "did"), *region = cfg_str(cfg, "region");
    if (!did[0] || strlen(did) >= XM_DID_LEN || !xm_region_server(region)) {
        kb_unit_set_error(unit, "No usable " XM_BRAND " device in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    xm_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    snprintf(u->did, sizeof(u->did), "%s", did);
    snprintf(u->region, sizeof(u->region), "%s", region);
    snprintf(u->ip, sizeof(u->ip), "%s", cfg_str(cfg, "ip"));
    u->number = is_number(did) ? strtoull(did, NULL, 10) : 0;
    u->has_token = xm_token_parse(cfg_str(cfg, "token"), u->token);
    u->chunk = CHUNK;
    xm_values_init(&u->sent);
    int rev;
    u->have_profile = xm_profile_load(cJSON_GetObjectItemCaseSensitive(cfg, "profile"), &u->profile, &rev);
    if (u->have_profile && rev >= XM_PROFILE_REV) {
        u->spec_next_us = INT64_MAX;
    }
    kb_unit_set_info(unit, NULL, NULL, PROTOCOL, NULL, NULL);
    *drv = u;
    return ESP_OK;
}

static void mihome_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    xm_unit_t *u = drv;
    memset(u->token, 0, sizeof(u->token));
    free(u);
}

// Reads the specification when the unit has none yet, or one an older
// version read less from.
static void want_profile(xm_unit_t *u, char *err, size_t err_len)
{
    int64_t now = esp_timer_get_time();
    if (now < u->spec_next_us) {
        return;
    }
    u->spec_next_us = now + SPEC_RETRY_US;
    xm_profile_t *p = malloc(sizeof(*p));
    if (!p) {
        return;
    }
    esp_err_t e = xm_cloud_spec(cfg_str(u->cfg, "urn"), p, err, err_len);
    if (e == ESP_OK) {
        u->profile = *p;
        u->have_profile = true;
        u->spec_next_us = INT64_MAX;
        cJSON_DeleteItemFromObjectCaseSensitive(u->cfg, "profile");
        cJSON_AddItemToObject(u->cfg, "profile", xm_profile_save(p));
        kb_unit_save_cfg(u->unit);
    } else if (e == ESP_ERR_NOT_FINISHED) {
        u->spec_next_us = 0;             // the cloud task is busy: with the next poll
    }
    free(p);
}

static bool lan_possible(const xm_unit_t *u)
{
    return u->has_token && u->number && !u->lan_never;
}

static void lan_failed(xm_unit_t *u, esp_err_t e, const char *err)
{
    u->lan_on = false;
    u->lan_fails++;
    if (e == ESP_ERR_NOT_SUPPORTED) {
        u->lan_never = true;
        ESP_LOGI(TAG, "%s: answers through the cloud only", kb_unit_id(u->unit));
    } else if (u->lan_fails >= 2) {
        if (u->lan_fails == 2) {
            ESP_LOGW(TAG, "%s: nothing over the local network (%s); through the cloud for now", kb_unit_id(u->unit), err);
        }
        u->lan_next_us = esp_timer_get_time() + LAN_PAUSE_US;
    }
}

// Connects to the unit, looking for it when its address no longer answers.
static esp_err_t lan_connect(xm_unit_t *u, xm_lan_t *l, bool look, char *err, size_t err_len)
{
    esp_err_t e = u->ip[0] ? xm_lan_connect(l, u->ip, u->number, u->token) : ESP_ERR_NOT_FOUND;
    char ip[16];
    if ((e == ESP_ERR_TIMEOUT || e == ESP_ERR_NOT_FOUND) && look && xm_lan_find(u->number, FIND_MS, ip, sizeof(ip)) == ESP_OK) {
        if (strcmp(ip, u->ip) != 0) {
            ESP_LOGI(TAG, "%s: now at %s", kb_unit_id(u->unit), ip);
            snprintf(u->ip, sizeof(u->ip), "%s", ip);
            cJSON_DeleteItemFromObjectCaseSensitive(u->cfg, "ip");
            cJSON_AddStringToObject(u->cfg, "ip", ip);
            kb_unit_save_cfg(u->unit);
        }
        e = xm_lan_connect(l, u->ip, u->number, u->token);
    }
    if (e != ESP_OK) {
        snprintf(err, err_len, "%s", e == ESP_ERR_NO_MEM ? "out of memory" : e == ESP_ERR_NOT_FOUND ? "not found" : "no answer");
    }
    return e;
}

// What the device says about properties that gave no value.
static int first_code(const cJSON *result)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, result) {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(e, "code");
        if (cJSON_IsNumber(c) && c->valueint) {
            return c->valueint;
        }
    }
    return 0;
}

static esp_err_t lan_read(xm_unit_t *u, xm_values_t *v, char *err, size_t err_len)
{
    xm_lan_t l;
    esp_err_t e = lan_connect(u, &l, u->lan_fails > 0, err, err_len);
    if (e != ESP_OK) {
        return e;
    }
    int from = 0, got = 0, chunk = u->chunk;
    bool more;
    do {
        cJSON *result;
        int next;
        e = xm_lan_request(&l, "get_properties", xm_read_params(&u->profile, u->did, from, chunk, &next), &result, err,
                           err_len);
        if (e == ESP_OK) {
            got += xm_values_take(&u->profile, result, v);
            if (!got && first_code(result)) {
                snprintf(err, err_len, "error %d", first_code(result));
            }
            cJSON_Delete(result);
            from = next;
            more = next > 0;
        } else {
            // It is there, but not for so many at a time: some take only one.
            more = (e == ESP_ERR_TIMEOUT || e == ESP_FAIL) && chunk > 1;
            chunk = chunk > 5 ? 5 : 1;
        }
    } while (more);
    if (got) {
        u->chunk = chunk;
    }
    xm_lan_close(&l);
    if (e == ESP_OK && got && !xm_values_enough(&u->profile, v)) {
        snprintf(err, err_len, "doesn't say whether it is on");
        return ESP_FAIL;
    }
    return e == ESP_OK && !got ? ESP_FAIL : e;
}

static esp_err_t cloud_read(xm_unit_t *u, xm_values_t *v, char *err, size_t err_len)
{
    if (!xm_cloud_signed_in()) {
        snprintf(err, err_len, "not signed in");
        return ESP_ERR_INVALID_STATE;
    }
    int next;
    cJSON *result;
    esp_err_t e = xm_cloud_props(u->region, false, xm_read_params(&u->profile, u->did, 0, CLOUD_CHUNK, &next), &result, err,
                                 err_len);
    if (e != ESP_OK) {
        return e;
    }
    if (!xm_values_take(&u->profile, result, v)) {
        int code = first_code(result);
        snprintf(err, err_len, code == -704042011 ? "the device is offline" : "no values (code %d)", code);
        e = ESP_FAIL;
    } else if (!xm_values_enough(&u->profile, v)) {
        snprintf(err, err_len, "doesn't say whether it is on");
        e = ESP_FAIL;
    }
    cJSON_Delete(result);
    return e;
}

// Everything the unit says now: over the local network, else through the
// cloud. An error is told of both.
static esp_err_t read_unit(xm_unit_t *u, xm_values_t *v, char *err, size_t err_len)
{
    char local[64] = "", cloud[64] = "";
    xm_values_init(v);
    if (lan_possible(u) && esp_timer_get_time() >= u->lan_next_us) {
        esp_err_t e = lan_read(u, v, local, sizeof(local));
        if (e == ESP_OK) {
            if (!u->lan_on) {
                kb_unit_set_poll_interval(u->unit, LAN_POLL_MS);
                kb_unit_set_info(u->unit, u->ip, NULL, NULL, NULL, NULL);
            }
            u->lan_on = true;
            u->lan_fails = 0;
            return ESP_OK;
        }
        lan_failed(u, e, local);
        xm_values_init(v);
    }
    esp_err_t e = cloud_read(u, v, cloud, sizeof(cloud));
    if (e != ESP_OK) {
        if (local[0]) {
            snprintf(err, err_len, "Cloud: %s; local: %s", cloud, local);
        } else {
            snprintf(err, err_len, "Cloud: %s", cloud);
        }
        return e;
    }
    kb_unit_set_poll_interval(u->unit, lan_possible(u) ? LAN_POLL_MS : CLOUD_POLL_MS);
    if (esp_timer_get_time() - u->sent_us < OVERLAY_US) {
        for (int i = 0; i < XM_P_COUNT; i++) {
            v->v[i] = isnan(u->sent.v[i]) ? v->v[i] : u->sent.v[i];
        }
    }
    return ESP_OK;
}

static esp_err_t mihome_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    xm_unit_t *u = drv;
    char err[160] = "";
    want_profile(u, err, sizeof(err));
    if (!u->have_profile) {
        kb_unit_set_error(unit, "No specification for this model: %s", err[0] ? err : "trying again later");
        return ESP_ERR_INVALID_STATE;
    }
    xm_values_t v;
    esp_err_t e = read_unit(u, &v, err, sizeof(err));
    if (e == ESP_ERR_NOT_FINISHED) {
        return KB_POLL_SKIPPED;          // the cloud is busy with another unit, or paused
    }
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "%s", err);
        return e;
    }
    kb_unit_set_via_cloud(unit, !u->lan_on);
    if (u->profile.bath && !u->mode_known) {
        state->mode = (uint8_t)xm_bath_first(&u->profile);
    }
    xm_to_kb(&u->profile, &v, state, caps);
    u->mode_known = u->mode_known || state->power;
    double wh = xm_energy_wh(&u->profile, &v);
    if (!isnan(wh)) {
        kb_unit_set_energy(unit, wh);
    }
    return ESP_OK;
}

// What a bathroom heater is doing right now, for a command that starts or
// changes one of its functions. The last poll may be a minute old: somebody
// may have switched it off on the wall since, and a mode must not start it
// again.
static esp_err_t bath_now(xm_unit_t *u, const kb_change_t *change, kb_state_t *now, xm_values_t *seen, char *err,
                          size_t err_len)
{
    if (!u->mode_known) {
        now->mode = (uint8_t)xm_bath_first(&u->profile);
    }
    esp_err_t e = read_unit(u, seen, err, err_len);
    kb_caps_t *caps = e == ESP_OK ? malloc(sizeof(*caps)) : NULL;
    if (caps) {
        xm_to_kb(&u->profile, seen, now, caps);
        free(caps);
        return ESP_OK;
    }
    xm_values_init(seen);
    e = e == ESP_OK ? ESP_ERR_NO_MEM : e;
    // On, or a mode with it, means the same whatever it does now.
    return change->mask & KB_CHG_POWER ? ESP_OK : e;
}

static esp_err_t mihome_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    xm_unit_t *u = drv;
    if (!u->have_profile) {
        kb_unit_request_poll(unit);
        kb_unit_set_error(unit, "No specification for this model yet");
        return ESP_ERR_INVALID_STATE;
    }
    bool off = (change->mask & KB_CHG_POWER) && !change->power;
    kb_change_t chg = *change;
    uint32_t left_out = 0;
    if (xm_mode_missing(&u->profile, change)) {
        if (!off) {
            kb_unit_set_error(unit, "The unit has no such mode");
            return ESP_ERR_NOT_SUPPORTED;
        }
        // Off is carried out whatever came with it.
        left_out = KB_CHG_MODE;
        chg.mask &= ~KB_CHG_MODE;
    }
    char err[160] = "";
    kb_state_t now = *current;
    xm_values_t seen;
    xm_values_init(&seen);
    if (u->profile.bath && (chg.mask & (KB_CHG_POWER | KB_CHG_MODE)) && !off) {
        esp_err_t e = bath_now(u, &chg, &now, &seen, err, sizeof(err));
        if (e != ESP_OK) {
            kb_unit_set_error(unit, "The command was not sent: %s", err);
            return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
        }
    }
    cJSON *params = xm_write_params(&u->profile, u->did, &now, &chg, &seen);
    if (!params) {
        return ESP_ERR_NO_MEM;
    }
    bool later = false;
    if (cJSON_GetArraySize(params)) {
        cJSON *result = NULL;
        esp_err_t e = ESP_ERR_TIMEOUT;
        err[0] = '\0';
        if (u->lan_on) {
            xm_lan_t l;
            e = lan_connect(u, &l, false, err, sizeof(err));
            if (e == ESP_OK) {
                e = xm_lan_request(&l, "set_properties", cJSON_Duplicate(params, true), &result, err, sizeof(err));
                xm_lan_close(&l);
            }
        }
        if (e != ESP_OK && xm_cloud_signed_in()) {
            e = xm_cloud_props(u->region, true, cJSON_Duplicate(params, true), &result, err, sizeof(err));
        }
        if (e == ESP_OK && !xm_write_ok(params, result, &later, err, sizeof(err))) {
            e = ESP_FAIL;
        }
        cJSON_Delete(result);
        if (e != ESP_OK) {
            cJSON_Delete(params);
            kb_unit_set_error(unit, "The command was not taken: %s", err[0] ? err : "not signed in");
            return e == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : e;
        }
        xm_values_t sent;
        xm_values_init(&sent);
        xm_values_take(&u->profile, params, &sent);
        if (esp_timer_get_time() - u->sent_us >= OVERLAY_US) {
            xm_values_init(&u->sent);
        }
        for (int i = 0; i < XM_P_COUNT; i++) {
            // What is only promised isn't shown as done: the device's own
            // word counts.
            u->sent.v[i] = isnan(sent.v[i]) ? u->sent.v[i] : later ? NAN : sent.v[i];
        }
        u->sent_us = esp_timer_get_time();
    }
    cJSON_Delete(params);
    u->mode_known = u->mode_known || (chg.mask & KB_CHG_MODE);
    kb_unit_left_out(unit, left_out | xm_left_out(&u->profile, &now, &chg));
    return ESP_OK;
}

// ---- The integration ---------------------------------------------------------------------

static const kb_account_decl_t s_account = {
    .user_label = "account",
    .password_max = 0,
    .token_only = true,
    .regions = XM_REGIONS,
    .link = true,
};

static const kb_integration_t s_mihome = {
    .id = XM_INTEGRATION_ID,
    .brand = XM_BRAND,
    // Packets are sealed in the unit's task; TLS runs in the cloud task.
    .unit_stack = 5120,
    .min_gap_ms = 300,
    .poll_ms = LAN_POLL_MS,
    .account = &s_account,
    .discover = mihome_discover,
    .open = mihome_open,
    .poll = mihome_poll,
    .apply = mihome_apply,
    .close = mihome_close,
    .account_link = xm_cloud_link,
    .account_start = xm_cloud_start,
    .account_stop = xm_cloud_stop,
};

const kb_integration_t *kb_int_mihome(void)
{
    xm_cloud_init();
    return &s_mihome;
}
