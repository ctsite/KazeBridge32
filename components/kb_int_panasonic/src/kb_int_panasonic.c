// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Panasonic (Taiwan) integration for kb_core.
//
// The Smart App cloud lists the account's devices, their names and each
// model's command list; discovery resolves what a unit needs from that list
// into its unit document, so a unit then works on the local network without
// the cloud. Status and commands go to the CZ-T006/T007 Wi-Fi module first
// (TaiSEIA on TCP 57223), and to the cloud when the module can't be reached
// or refuses a request. Units whose GWID is the module's MAC are found on
// the network by SSDP and /device.xml; the others, models with built-in
// Wi-Fi, are reached through the cloud only.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_int_panasonic.h"
#include "pn_net.h"

#define LOCAL_POLL_MS 20000
#define CLOUD_POLL_MS 60000
#define WRITE_GAP_MS 150
#define LOCATE_AGAIN_US (5LL * 60 * 1000 * 1000)  // a module that answered before
#define LOCATE_NEVER_US (15LL * 60 * 1000 * 1000) // never seen on the network
#define SCAN_BUDGET_MS 3500
#define MAX_WRITES 12
#define MAX_DROPPED 3

static const char *TAG = "poll";

typedef struct {
    pn_unit_cfg_t cfg;
    cJSON *doc;          // the unit's integration object; kb_core owns it
    bool ip_bad;         // the module stopped answering at cfg.ip
    int64_t next_locate_us;
    bool have_state;
    int dropped; // polls skipped in a row because the cloud was busy
} drv_t;

// ---- Finding the module -----------------------------------------------------------

static bool doc_set_str(cJSON *doc, const char *key, const char *val)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(doc, key);
    if (cJSON_IsString(it) && strcmp(it->valuestring, val) == 0) {
        return false;
    }
    cJSON *n = cJSON_CreateString(val);
    if (!n) {
        return false;
    }
    bool taken = it ? cJSON_ReplaceItemInObjectCaseSensitive(doc, key, n) : cJSON_AddItemToObject(doc, key, n);
    if (!taken) {
        cJSON_Delete(n); // not taken: no memory
        return false;
    }
    return true;
}

static void show_info(kb_unit_t *unit, drv_t *d)
{
    char mac[18];
    pn_mac_colons(d->cfg.mac, mac);
    kb_unit_set_info(unit, d->cfg.ip, mac[0] ? mac : NULL, d->cfg.ip[0] ? "TaiSEIA" : "Smart App",
                     d->cfg.fw[0] ? d->cfg.fw : NULL, d->cfg.model[0] ? d->cfg.model : NULL);
}

// Look for the unit's module: at its last address first, then in what SSDP
// finds. Rate-limited per unit; the SSDP scan itself at most once a minute.
static bool locate(kb_unit_t *unit, drv_t *d)
{
    int64_t now = esp_timer_get_time();
    if (!d->cfg.mac[0] || now < d->next_locate_us) {
        return false;
    }
    d->next_locate_us = now + (d->cfg.ip[0] ? LOCATE_AGAIN_US : LOCATE_NEVER_US);

    pn_module_info_t info;
    char ip[PN_IP_LEN] = "";
    if (d->cfg.ip[0] && pn_lan_device_xml(d->cfg.ip, 1500, &info) && strcmp(info.mac, d->cfg.mac) == 0) {
        strlcpy(ip, d->cfg.ip, sizeof(ip));
    } else {
        pn_lan_scan(SCAN_BUDGET_MS, false);
        if (!pn_lan_lookup(d->cfg.mac, ip, sizeof(ip), &info)) {
            return false;
        }
    }
    bool changed = doc_set_str(d->doc, "ip", ip);
    if (info.firmware[0]) {
        changed |= doc_set_str(d->doc, "fw", info.firmware);
        strlcpy(d->cfg.fw, info.firmware, sizeof(d->cfg.fw));
    }
    if (info.model[0]) {
        changed |= doc_set_str(d->doc, "module", info.model);
        strlcpy(d->cfg.module, info.model, sizeof(d->cfg.module));
    }
    if (strcmp(d->cfg.ip, ip) != 0) {
        ESP_LOGI(TAG, "%s: Panasonic module found at %s", kb_unit_id(unit), ip);
        strlcpy(d->cfg.ip, ip, sizeof(d->cfg.ip));
    }
    if (changed) {
        kb_unit_save_cfg(unit);
    }
    d->ip_bad = false;
    show_info(unit, d);
    return true;
}

// ---- Units ---------------------------------------------------------------------------

static esp_err_t pn_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    drv_t *d = calloc(1, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    if (!pn_unit_cfg_read(cfg, &d->cfg) || pn_kind_for_type(d->cfg.type) == KB_KIND_UNKNOWN) {
        kb_unit_set_error(unit, "Unit document lacks a Panasonic device");
        free(d);
        return ESP_ERR_INVALID_ARG;
    }
    d->doc = cfg;
    show_info(unit, d);
    kb_unit_set_poll_interval(unit, d->cfg.ip[0] ? LOCAL_POLL_MS : CLOUD_POLL_MS);
    *drv = d;
    return ESP_OK;
}

// Read the unit on the local network. ESP_OK with a useful status, else
// a reason in `why` and the caller asks the cloud.
static esp_err_t read_local(kb_unit_t *unit, drv_t *d, pn_status_t *st, char *why, size_t why_len)
{
    if (!d->cfg.mac[0]) {
        snprintf(why, why_len, "no local module");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if ((!d->cfg.ip[0] || d->ip_bad) && !locate(unit, d)) {
        snprintf(why, why_len, "module not found on the network");
        return ESP_ERR_NOT_FOUND;
    }
    pn_local_t r = pn_lan_read(d->cfg.ip, st, why, why_len);
    if (r == PN_LOCAL_TRANSPORT) {
        // No answer: the module is off, or it moved (DHCP). Look once more.
        ESP_LOGW(TAG, "%s: Panasonic module at %s not answering", kb_unit_id(unit), d->cfg.ip);
        d->next_locate_us = 0;
        char old[PN_IP_LEN];
        strlcpy(old, d->cfg.ip, sizeof(old));
        if (locate(unit, d) && strcmp(old, d->cfg.ip) != 0) {
            r = pn_lan_read(d->cfg.ip, st, why, why_len);
        }
    }
    if (r == PN_LOCAL_TRANSPORT) {
        d->ip_bad = true;
        return ESP_ERR_TIMEOUT;
    }
    if (r == PN_LOCAL_REFUSED) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!pn_status_useful(&d->cfg.prof, st)) {
        snprintf(why, why_len, "module reported none of the values");
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

static esp_err_t pn_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    drv_t *d = drv;
    pn_status_t st;
    char why[64] = "", cerr[64] = "";
    bool via_cloud = false;

    esp_err_t err = read_local(unit, d, &st, why, sizeof(why));
    if (err != ESP_OK) {
        if (!pn_cloud_available()) {
            kb_unit_set_error(unit, "%s, and no Panasonic account", why);
            return err;
        }
        uint8_t codes[16];
        int n = pn_status_codes(&d->cfg.prof, codes, 16);
        err = pn_cloud_read(d->cfg.gwid, d->cfg.auth, codes, n, &st, true, cerr, sizeof(cerr));
        if (err == ESP_ERR_NOT_FINISHED && d->have_state && ++d->dropped <= MAX_DROPPED) {
            // Dropped for a bridge-wide reason (cloud busy or rate limited),
            // not this unit's fault: keep the last known state, a few times.
            ESP_LOGD(TAG, "%s: %s", kb_unit_id(unit), cerr);
            return KB_POLL_SKIPPED;
        }
        if (err != ESP_OK) {
            if (d->cfg.mac[0]) {
                kb_unit_set_error(unit, "Local: %s; cloud: %s", why, cerr);
            } else {
                kb_unit_set_error(unit, "Cloud: %s", cerr);
            }
            // Dropped too often by now to go on showing the old state.
            return err == ESP_ERR_NOT_FINISHED ? ESP_ERR_TIMEOUT : err;
        }
        via_cloud = true;
    }
    pn_caps(&d->cfg.prof, &st, caps);
    pn_state(&d->cfg.prof, &st, state);
    kb_unit_set_via_cloud(unit, via_cloud);
    kb_unit_set_poll_interval(unit, via_cloud ? CLOUD_POLL_MS : LOCAL_POLL_MS);
    d->have_state = true;
    d->dropped = 0;
    return ESP_OK;
}

static esp_err_t pn_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    drv_t *d = drv;
    pn_write_t w[MAX_WRITES];
    int n = pn_writes(&d->cfg.prof, current, change, w, MAX_WRITES);
    if (n == 0) {
        kb_unit_set_error(unit, "Nothing in the change this unit supports");
        return ESP_ERR_NOT_SUPPORTED;
    }
    bool local = d->cfg.mac[0] && d->cfg.ip[0] && !d->ip_bad;
    char why[64] = "", cerr[64] = "";
    for (int i = 0; i < n; i++) {
        if (i) {
            vTaskDelay(pdMS_TO_TICKS(WRITE_GAP_MS));
        }
        if (local) {
            pn_local_t r = pn_lan_write(d->cfg.ip, d->cfg.prof.type, w[i].code, w[i].value, why, sizeof(why));
            if (r == PN_LOCAL_OK) {
                continue;
            }
            if (r == PN_LOCAL_TRANSPORT) {
                ESP_LOGW(TAG, "%s: Panasonic module at %s not answering", kb_unit_id(unit), d->cfg.ip);
                local = false;
                d->ip_bad = true;
                d->next_locate_us = 0;
            } else {
                ESP_LOGI(TAG, "%s: 0x%02X refused locally (%s), trying the cloud", kb_unit_id(unit), w[i].code, why);
            }
        }
        if (!pn_cloud_available()) {
            kb_unit_set_error(unit, "%s, and no Panasonic account", why[0] ? why : "module not reachable");
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = pn_cloud_write(d->cfg.gwid, d->cfg.auth, w[i].code, w[i].value, cerr, sizeof(cerr));
        if (err != ESP_OK) {
            kb_unit_set_error(unit, "Cloud: %s", cerr);
            return err;
        }
    }
    // Whether the unit counts as reached through the cloud is left to the
    // next poll: kb_core stores every change of it.
    return ESP_OK;
}

static void pn_close(kb_unit_t *unit, void *drv)
{
    free(drv);
}

// ---- Discovery --------------------------------------------------------------------------

// Every device on the account is listed. One the bridge can't control is
// listed as unsupported, so the person sees why it can't be added.
static void report_unsupported(const pn_device_t *dev, const char *id, kb_kind_t kind, kb_found_cb found, void *ctx)
{
    kb_candidate_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return;
    }
    snprintf(c->id, sizeof(c->id), PN_INTEGRATION_ID ":%s", id);
    pn_copy_utf8(c->name, dev->name[0] ? dev->name : dev->model, sizeof(c->name));
    strlcpy(c->protocol, "Smart App", sizeof(c->protocol));
    pn_copy_utf8(c->model, dev->model, sizeof(c->model));
    c->kind = kind;
    c->cloud = true;
    c->status = KB_CAND_UNSUPPORTED;
    found(c, ctx);
    free(c);
}

static void report_device(const pn_devlist_t *dl, const pn_device_t *dev, kb_found_cb found, void *ctx)
{
    char id[PN_LOCAL_ID_LEN], mac[13];
    kb_kind_t kind = pn_kind_for_type(dev->type);
    pn_local_id(dev->gwid, id);
    if (kind == KB_KIND_UNKNOWN) {
        // Washers, dryers, fridges and other appliances the bridge can't
        // control.
        ESP_LOGI(TAG, "Panasonic: a device of type %d is not supported", dev->type);
        report_unsupported(dev, id, kind, found, ctx);
        return;
    }
    if (dev->cut) {
        ESP_LOGW(TAG, "Panasonic: a device of type %d has an id or Auth too long for the bridge, listed as unsupported",
                 dev->type);
        report_unsupported(dev, id, kind, found, ctx);
        return;
    }
    if (!pn_gwid_mac(dev->gwid, mac)) {
        // Models with built-in Wi-Fi: the id doesn't say which module on the
        // network is theirs, so the unit is reached through the cloud only.
        ESP_LOGI(TAG,
                 "Panasonic: a device of type %d (module %s) has an id of %d characters that is not a MAC address, "
                 "reached through the cloud",
                 dev->type, dev->module[0] ? dev->module : "not named", (int)strlen(dev->gwid));
    }
    kb_candidate_t *c = calloc(1, sizeof(*c));
    pn_unit_cfg_t *u = calloc(1, sizeof(*u));
    if (!c || !u) {
        free(c);
        free(u);
        return;
    }
    pn_module_info_t info;
    char ip[PN_IP_LEN] = "";
    bool local = mac[0] && pn_lan_lookup(mac, ip, sizeof(ip), &info);

    snprintf(c->id, sizeof(c->id), PN_INTEGRATION_ID ":%s", id);
    pn_copy_utf8(c->name, dev->name[0] ? dev->name : dev->model, sizeof(c->name));
    strlcpy(c->protocol, local ? "TaiSEIA" : "Smart App", sizeof(c->protocol));
    strlcpy(c->ip, ip, sizeof(c->ip));
    pn_mac_colons(mac, c->mac);
    pn_copy_utf8(c->model, dev->model, sizeof(c->model));
    if (local) {
        strlcpy(c->firmware, info.firmware, sizeof(c->firmware));
    }
    c->kind = kind;
    c->cloud = !local;
    c->status = KB_CAND_READY;
    strlcpy(u->gwid, dev->gwid, sizeof(u->gwid));
    strlcpy(u->auth, dev->auth, sizeof(u->auth));
    strlcpy(u->ip, ip, sizeof(u->ip));
    pn_copy_utf8(u->model, dev->model, sizeof(u->model));
    strlcpy(u->module, local && info.model[0] ? info.model : dev->module, sizeof(u->module));
    strlcpy(u->fw, c->firmware, sizeof(u->fw));
    u->type = dev->type;
    if (!pn_devlist_profile(dl, dev, &u->prof)) {
        ESP_LOGI(TAG, "Panasonic: no command list for model %s, using the default codes", dev->model_type);
    } else if (u->prof.by_codes) {
        // Its words can be added to vocab/vocab.json.
        ESP_LOGW(TAG, "Panasonic: the command names of model %s match no known word, so its codes decide",
                 dev->model_type);
    }
    c->cfg = pn_unit_cfg_json(u);
    found(c, ctx); // kb_core takes c->cfg
    free(u);
    free(c);
}

static void scan_meanwhile(void *arg)
{
    pn_lan_scan(*(uint32_t *)arg, true);
}

static esp_err_t pn_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    if (!pn_cloud_available()) {
        ESP_LOGI(TAG, "Panasonic: not signed in, nothing to look for");
        return ESP_OK;
    }
    pn_devlist_t *dl = pn_devlist_new();
    if (!dl) {
        return ESP_ERR_NO_MEM;
    }
    // The SSDP scan runs here while the cloud task fetches the device list,
    // so both fit in kb_core's discovery time.
    uint32_t budget = timeout_ms / 2 < SCAN_BUDGET_MS ? timeout_ms / 2 : SCAN_BUDGET_MS;
    char err[64];
    esp_err_t e = pn_cloud_devlist(dl, timeout_ms / 2, scan_meanwhile, &budget, err, sizeof(err));
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "Panasonic: device list failed: %s", err);
        pn_devlist_free(dl);
        return e;
    }
    int n = pn_devlist_count(dl);
    ESP_LOGI(TAG, "Panasonic: %d device(s) on the account", n);
    for (int i = 0; i < n; i++) {
        report_device(dl, pn_devlist_get(dl, i), found, ctx);
    }
    pn_devlist_free(dl);
    return ESP_OK;
}

// ---- Account ----------------------------------------------------------------------------

static esp_err_t pn_account_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                    size_t err_len)
{
    // kb_core keeps the user and password in the account document; the
    // tokens go to their own document, which backups leave out.
    return pn_cloud_sign_in(user, password, err, err_len);
}

static esp_err_t pn_account_start(cJSON *doc)
{
    pn_cloud_start();
    return ESP_OK;
}

static void pn_account_stop(void)
{
    pn_cloud_stop();
}

// ---- Registration ---------------------------------------------------------------------------

static const kb_account_decl_t ACCOUNT = {
    .user_label = "email",
    .password_max = 64,
    // The sign-in runs in the cloud task; the caller only waits for it and
    // saves the account document.
    .sign_in_stack = 5120,
};

static const kb_integration_t INTEGRATION = {
    .id = PN_INTEGRATION_ID,
    .brand = "Panasonic",
    // TLS runs in the integration's own cloud task, never in unit tasks.
    .unit_stack = 6144,
    .min_gap_ms = 300,
    .poll_ms = CLOUD_POLL_MS,
    .account = &ACCOUNT,
    .discover = pn_discover,
    .probe = NULL,
    .verify_credential = NULL,
    .open = pn_open,
    .poll = pn_poll,
    .apply = pn_apply,
    .close = pn_close,
    .account_sign_in = pn_account_sign_in,
    .account_start = pn_account_start,
    .account_stop = pn_account_stop,
};

const kb_integration_t *kb_int_panasonic(void)
{
    // main/ calls this once, before kb_core starts any task.
    pn_lan_init();
    pn_cloud_init();
    return &INTEGRATION;
}
