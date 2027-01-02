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
// A module that goes silent again soon after it began to answer, this many
// times in a row, is asked more gently (drv_t.gentle).
#define SOON_US (30LL * 60 * 1000 * 1000)
#define MAX_RELAPSES 2
#define GENTLE_POLL_MS 60000
#define GENTLE_GAP_MS 2000
#define LOCATE_SOON_US (60LL * 1000 * 1000)       // a module that answered before, the first times
#define LOCATE_AGAIN_US (5LL * 60 * 1000 * 1000)  // and from the MAX_MISSES-th time on
#define LOCATE_NEVER_US (15LL * 60 * 1000 * 1000) // never seen on the network
#define CHECK_US (5LL * 60 * 1000 * 1000) // whether the address still is the module's
#define MAX_MISSES 3
#define RETRY_MS 20000
#define SURE_US (60LL * 1000 * 1000)       // how long polls fail before that is an error
#define SLOWER_US (3LL * 60 * 1000 * 1000) // and before the unit is asked less often again
#define XML_MS 1500
#define SCAN_BUDGET_MS 3500
#define MAX_WRITES 12
#define MAX_DROPPED 3
#define REFUSED_LOG_US (60LL * 60 * 1000 * 1000)

static const char *TAG = "poll";

typedef struct {
    pn_unit_cfg_t cfg;
    cJSON *doc;          // the unit's integration object; kb_core owns it
    bool ip_ok;          // the module was found at cfg.ip since the start, and answers there
    bool strange;        // the last answer from there was no module's
    int64_t next_check_us;
    int64_t next_locate_us;
    int misses;          // times in a row the module didn't answer or wasn't found
    int64_t answering_us; // since when it answers; 0: it doesn't
    int answers;         // how often since then
    uint32_t net_ups;    // kb_core_network_ups() then
    bool short_run;      // the last time, it went silent again soon
    int relapses;        // and how many times in a row that happened
    bool gentle;         // asked less often, and never twice at once
    bool have_state;
    int64_t failing_us; // since when every poll fails; 0: the last one didn't
    int dropped; // polls skipped in a row because the cloud was busy
    char refused[64]; // why the module's answer was no use, as last logged
    int64_t refused_us;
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

typedef enum {
    AT_OURS,   // the unit's own module
    AT_OTHER,  // another module
    AT_SILENT, // nothing, or nothing that gives a MAC
} at_t;

// Whose module has this address. Modules look alike to the requests that
// read and control them, so only this tells two of them apart.
static at_t who_is_at(const drv_t *d, const char *ip, pn_module_info_t *info)
{
    bool gave = pn_lan_device_xml(ip, XML_MS, info);
    // Mostly the next request to it follows.
    vTaskDelay(pdMS_TO_TICKS(d->gentle ? GENTLE_GAP_MS : WRITE_GAP_MS));
    return !gave ? AT_SILENT : strcmp(info->mac, d->cfg.mac) == 0 ? AT_OURS : AT_OTHER;
}

static int64_t locate_wait(const drv_t *d)
{
    return !d->cfg.ip[0] ? LOCATE_NEVER_US : d->misses < MAX_MISSES ? LOCATE_SOON_US : LOCATE_AGAIN_US;
}

// Look for the unit's module: at its last address first, then in what SSDP
// finds. Rate-limited per unit; the SSDP scan itself at most once a minute.
static bool locate(kb_unit_t *unit, drv_t *d)
{
    int64_t now = esp_timer_get_time();
    if (!d->cfg.mac[0] || now < d->next_locate_us) {
        return false;
    }

    pn_module_info_t info;
    char ip[PN_IP_LEN] = "";
    if (d->cfg.ip[0] && who_is_at(d, d->cfg.ip, &info) == AT_OURS) {
        strlcpy(ip, d->cfg.ip, sizeof(ip));
    } else {
        pn_lan_scan(SCAN_BUDGET_MS, false);
        // What the scan left may be older than the module's last move.
        if (!pn_lan_lookup(d->cfg.mac, ip, sizeof(ip), &info) || who_is_at(d, ip, &info) != AT_OURS) {
            d->ip_ok = false;
            d->misses++;
            d->next_locate_us = now + locate_wait(d);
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
    d->ip_ok = true;
    d->strange = false;
    d->next_check_us = esp_timer_get_time() + CHECK_US;
    show_info(unit, d);
    return true;
}

// Whether the unit's address can be used. Now and then this asks whose it
// is: after DHCP gave it to another Panasonic module, that one would answer
// just as well, and this unit would show and control another appliance.
static bool address_ready(kb_unit_t *unit, drv_t *d)
{
    if (!d->ip_ok) {
        return locate(unit, d);
    }
    int64_t now = esp_timer_get_time();
    if (now < d->next_check_us) {
        return true;
    }
    pn_module_info_t info;
    at_t at = who_is_at(d, d->cfg.ip, &info);
    if (at == AT_OURS) {
        d->next_check_us = now + CHECK_US;
        return true;
    }
    if (at == AT_SILENT && !d->strange) {
        // The status request that follows tells whether the module is gone;
        // the next poll asks this again.
        return true;
    }
    ESP_LOGW(TAG, "%s: %s has the address of its Panasonic module, %s", kb_unit_id(unit),
             at == AT_OTHER ? "another module" : "something else", d->cfg.ip);
    d->next_locate_us = 0;
    return locate(unit, d);
}

static uint32_t local_poll_ms(const drv_t *d)
{
    return d->gentle ? GENTLE_POLL_MS : LOCAL_POLL_MS;
}

// Some modules answer after a rest and go silent after a few more requests.
// Such a one is asked gently from then on, until the bridge restarts: going
// back to the usual pace would only make it silent again.
static void note_answer(kb_unit_t *unit, drv_t *d)
{
    d->answers++;
    if (d->answering_us) {
        return;
    }
    // A silence during which the bridge itself lost its network says
    // nothing about the module.
    uint32_t ups = kb_core_network_ups();
    if (ups == d->net_ups) {
        d->relapses = d->short_run ? d->relapses + 1 : 0;
    }
    if (!d->gentle && d->relapses >= MAX_RELAPSES) {
        d->gentle = true;
        ESP_LOGW(TAG, "%s: Panasonic module goes silent soon after each rest, asked every %d s from now on",
                 kb_unit_id(unit), GENTLE_POLL_MS / 1000);
    }
    d->answering_us = esp_timer_get_time();
    d->answers = 1;
    d->net_ups = ups;
}

static void note_silence(kb_unit_t *unit, drv_t *d)
{
    if (!d->answering_us) {
        return;
    }
    int64_t lasted = esp_timer_get_time() - d->answering_us;
    ESP_LOGW(TAG, "%s: Panasonic module silent after %d answers in %d s", kb_unit_id(unit), d->answers,
             (int)(lasted / 1000000));
    d->short_run = lasted < SOON_US;
    d->answering_us = 0;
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
static esp_err_t ask_module(kb_unit_t *unit, drv_t *d, pn_status_t *st, char *why, size_t why_len)
{
    if (!d->cfg.mac[0]) {
        snprintf(why, why_len, "no local module");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!address_ready(unit, d)) {
        snprintf(why, why_len, d->cfg.ip[0] ? "module not answering" : "module not found on the network");
        return ESP_ERR_NOT_FOUND;
    }
    pn_local_t r = pn_lan_read(d->cfg.ip, st, why, why_len);
    if (r == PN_LOCAL_TRANSPORT) {
        ESP_LOGW(TAG, "%s: Panasonic module at %s not answering: %s", kb_unit_id(unit), d->cfg.ip, why);
    }
    if (r == PN_LOCAL_TRANSPORT && !d->gentle) {
        // No answer: the module is off, it moved (DHCP), or it was busy.
        // Find it, and ask it once more.
        d->next_locate_us = 0;
        if (!locate(unit, d)) {
            return ESP_ERR_TIMEOUT;
        }
        r = pn_lan_read(d->cfg.ip, st, why, why_len);
    }
    if (r == PN_LOCAL_TRANSPORT) {
        // A module that is there is asked again with the next poll. After a
        // few misses it rests, as each of them holds the poll up for seconds;
        // one that needs it gently rests after each.
        if (++d->misses >= MAX_MISSES || d->gentle) {
            d->ip_ok = false;
            d->next_locate_us = esp_timer_get_time() + locate_wait(d);
        }
        return ESP_ERR_TIMEOUT;
    }
    d->misses = 0;
    d->strange = r == PN_LOCAL_STRANGE;
    if (d->strange) {
        d->next_check_us = 0; // is that still the module?
    }
    if (r != PN_LOCAL_OK) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (!pn_status_useful(&d->cfg.prof, st)) {
        snprintf(why, why_len, "module reported none of the values");
        return ESP_ERR_INVALID_RESPONSE;
    }
    note_answer(unit, d);
    return ESP_OK;
}

static esp_err_t read_local(kb_unit_t *unit, drv_t *d, pn_status_t *st, char *why, size_t why_len)
{
    esp_err_t err = ask_module(unit, d, st, why, why_len);
    if (!d->ip_ok) {
        note_silence(unit, d);
    }
    return err;
}

// Neither the module nor the cloud gave a reading. Each of them loses a
// request now and then, so that alone is no error yet: the last state stays,
// with its age, and the unit is asked again soon. What still fails after a
// minute is one. `cloud`: the cloud's reason, NULL without an account.
static esp_err_t poll_failed(kb_unit_t *unit, drv_t *d, esp_err_t err, const char *cloud, const char *local)
{
    char why[160];
    if (!cloud) {
        snprintf(why, sizeof(why), "%s, and no Panasonic account", local);
    } else if (d->cfg.mac[0]) {
        // The cloud's reason first: the unit's last error has room for
        // little more than one.
        snprintf(why, sizeof(why), "Cloud: %s; local: %s", cloud, local);
    } else {
        snprintf(why, sizeof(why), "Cloud: %s", cloud);
    }
    int64_t now = esp_timer_get_time();
    if (!d->failing_us) {
        d->failing_us = now;
    }
    // Dropped by a busy or paused cloud: too often by now to go on showing
    // the old state, and no reason to ask it sooner.
    bool dropped = err == ESP_ERR_NOT_FINISHED;
    bool soon = !dropped && now - d->failing_us < SLOWER_US && !(d->gentle && d->ip_ok);
    kb_unit_set_poll_interval(unit, soon ? RETRY_MS : pn_cloud_available() ? CLOUD_POLL_MS : local_poll_ms(d));
    if (d->have_state && !dropped && now - d->failing_us < SURE_US) {
        ESP_LOGW(TAG, "%s: no answer, no error yet: %s", kb_unit_id(unit), why);
        return KB_POLL_SKIPPED;
    }
    kb_unit_set_error(unit, "%s", why);
    return dropped ? ESP_ERR_TIMEOUT : err;
}

static esp_err_t pn_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    drv_t *d = drv;
    pn_status_t st;
    char why[64] = "", cerr[64] = "";
    bool via_cloud = false;

    esp_err_t err = read_local(unit, d, &st, why, sizeof(why));
    int64_t now = esp_timer_get_time();
    if (err == ESP_ERR_INVALID_RESPONSE && (strcmp(d->refused, why) != 0 || now - d->refused_us > REFUSED_LOG_US)) {
        // Nothing else tells while the cloud answers in its place. Once an
        // hour: it can come with every poll, and the log is short.
        strlcpy(d->refused, why, sizeof(d->refused));
        d->refused_us = now;
        ESP_LOGW(TAG, "%s: Panasonic module at %s answers, but: %s", kb_unit_id(unit), d->cfg.ip, why);
    }
    if (err != ESP_OK) {
        if (!pn_cloud_available()) {
            return poll_failed(unit, d, err, NULL, why);
        }
        uint8_t codes[16];
        int n = pn_status_codes(&d->cfg.prof, codes, 16);
        err = pn_cloud_read(d->cfg.gwid, d->cfg.auth, codes, n, &st, true, cerr, sizeof(cerr));
        if (err == ESP_OK && !pn_status_useful(&d->cfg.prof, &st)) {
            // Taken for an answer, it would pass the last state off as new.
            snprintf(cerr, sizeof(cerr), "the cloud reports none of the values");
            err = ESP_ERR_INVALID_RESPONSE;
        }
        if (err == ESP_ERR_NOT_FINISHED && d->have_state && ++d->dropped <= MAX_DROPPED) {
            // Dropped for a bridge-wide reason (cloud busy or rate limited),
            // not this unit's fault: keep the last known state, a few times.
            ESP_LOGD(TAG, "%s: %s", kb_unit_id(unit), cerr);
            return KB_POLL_SKIPPED;
        }
        if (err != ESP_OK) {
            return poll_failed(unit, d, err, cerr, why);
        }
        via_cloud = true;
    }
    pn_caps(&d->cfg.prof, &st, caps);
    pn_state(&d->cfg.prof, &st, state);
    kb_unit_set_via_cloud(unit, via_cloud);
    kb_unit_set_poll_interval(unit, via_cloud ? CLOUD_POLL_MS : local_poll_ms(d));
    d->have_state = true;
    d->failing_us = 0;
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
    // Never to an address where the module wasn't found. With the cloud there
    // is no need to look for it now; the next poll does.
    bool local = d->ip_ok || (!pn_cloud_available() && locate(unit, d));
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
                d->ip_ok = false;
                d->next_locate_us = 0;
            } else {
                if (r == PN_LOCAL_STRANGE) {
                    d->strange = true;
                    d->next_check_us = 0;
                }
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
