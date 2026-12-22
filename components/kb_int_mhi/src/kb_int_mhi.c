// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_mhi: the kb_integration_t for WF-RAC modules. Discovery by mDNS,
// one request at a time per unit at least a second apart, reads through
// getAirconStat only (a setAirconStat takes the module's write lock), and
// writes that register this bridge with the unit first where the unit's
// account management needs it. Spec: docs/mhi-wfrac-protocols.md.

#include "kb_int_mhi.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_netif_ip_addr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "mdns.h"
#include "mhi_http.h"
#include "mhi_proto.h"

static const char *TAG = "poll";

#define REQUEST_TIMEOUT_MS 20000   // a module behind a stalled connection answers after about 18 s
#define DETECT_TIMEOUT_MS 5000     // per request while discovering or probing
#define MDNS_QUERY_MS 2500
#define MDNS_MAX_RESULTS 16
#define GAP_MS 1000                // at least this long between two requests to one module
#define LOCK_WAIT_MAX_S 15         // a write lock ending within this long is waited for
#define UNIT_STACK 6144
#define UNIT_STACK_TLS 8192
#define TIMEZONE "UTC"
#define RELOCATE_AFTER_FAILS 3
#define RELOCATE_EVERY_US (10LL * 60 * 1000000)

enum { SCHEME_UNKNOWN = 0, SCHEME_HTTP, SCHEME_HTTPS };
enum { ACCT_AUTO = 0, ACCT_V1, ACCT_V2 };

typedef struct {
    kb_unit_t *unit;
    cJSON *cfg;
    char ip[KB_IP_LEN];
    uint16_t port;
    int scheme;
    char aircon_id[MHI_ID_LEN];
    char mac[MHI_ID_LEN];
    bool lr_capable;            // the unit has reported its left/right vanes
    int acct;                   // a format the unit proved to take, or ACCT_AUTO
    bool registered;            // registered in the current format since open
    bool have_stat;
    mhi_stat_t stat;
    char firm_type[MHI_FW_LEN];
    char wireless[MHI_FW_LEN];
    char mcu[MHI_FW_LEN];
    bool fw_known;
    bool info_tried;            // getDeviceInfo asked once for the MAC
    int fails;                  // polls failed in a row
    int64_t relocated_us;       // last mDNS search for a new address
    uint8_t ud_fixed;           // vane positions to go back to when a swing ends
    uint8_t lr_fixed;
    int last_error;             // -1: none reported yet
    int64_t last_req_us;
} mhi_unit_t;

// Set once by kb_int_mhi(), which main/ calls after kb_core_init() and
// before any unit or discovery task exists.
static char s_operator[MHI_UUID_LEN];
static char s_device[MHI_UUID_LEN];

static int64_t now_us(void)
{
    return esp_timer_get_time();
}

static uint32_t left_ms(int64_t deadline_us)
{
    int64_t l = (deadline_us - now_us()) / 1000;
    return l > 0 ? (uint32_t)l : 0;
}

static const char *scheme_name(int scheme)
{
    return scheme == SCHEME_HTTPS ? "https" : scheme == SCHEME_HTTP ? "http" : "";
}

static int scheme_from(const char *s)
{
    if (s && strcmp(s, "https") == 0) {
        return SCHEME_HTTPS;
    }
    if (s && strcmp(s, "http") == 0) {
        return SCHEME_HTTP;
    }
    return SCHEME_UNKNOWN;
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

// "0a1b2c3d4e5f" as "0a:1b:2c:3d:4e:5f"; empty when it isn't 12 hex digits.
static void mac_colons(const char *id, char out[KB_MAC_LEN])
{
    out[0] = '\0';
    if (!id || strlen(id) != 12) {
        return;
    }
    for (int i = 0; i < 12; i++) {
        if (!isxdigit((unsigned char)id[i])) {
            return;
        }
    }
    snprintf(out, KB_MAC_LEN, "%c%c:%c%c:%c%c:%c%c:%c%c:%c%c", id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7],
             id[8], id[9], id[10], id[11]);
    for (char *p = out; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
}

// ---- Requests ---------------------------------------------------------------

typedef struct {
    const char *host;
    uint16_t port;
    int *scheme;                // in: the known scheme; out: the one that answered
    bool quiet;
    uint32_t timeout_ms;
} target_t;

// Send `body` as `command`: over the known scheme, or HTTP then HTTPS when
// none is known yet (and, for reads, the other one when the known one no
// longer connects). ESP_OK with `r` parsed when a JSON answer came back,
// whatever its result.
static esp_err_t send_to(const target_t *t, const char *command, const char *body, bool may_switch, mhi_reply_t *r,
                         char *err, size_t len)
{
    int order[2];
    int n = 0;
    if (*t->scheme == SCHEME_UNKNOWN) {
        order[n++] = SCHEME_HTTP;
        order[n++] = SCHEME_HTTPS;
    } else {
        order[n++] = *t->scheme;
        if (may_switch) {
            order[n++] = *t->scheme == SCHEME_HTTP ? SCHEME_HTTPS : SCHEME_HTTP;
        }
    }
    esp_err_t first = ESP_FAIL;
    char first_err[KB_ERR_LEN] = "";
    for (int i = 0; i < n; i++) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(GAP_MS));
        }
        mhi_http_reply_t h;
        char e[KB_ERR_LEN];
        esp_err_t x = mhi_http_post(t->host, t->port, order[i] == SCHEME_HTTPS, command, body, t->timeout_ms,
                                    t->quiet || i + 1 < n, &h, e, sizeof(e));
        if (x == ESP_OK) {
            bool ok = mhi_reply_parse(h.body, r);
            int status = h.status;
            mhi_http_reply_free(&h);
            if (ok) {
                *t->scheme = order[i];
                return ESP_OK;
            }
            snprintf(e, sizeof(e), "HTTP %d without a JSON answer", status);
            x = ESP_ERR_INVALID_RESPONSE;
            // A known scheme that answered, if wrongly: the other can't do better.
            if (i == 0 && *t->scheme != SCHEME_UNKNOWN) {
                snprintf(err, len, "%s", e);
                return x;
            }
        }
        // A module that speaks TLS says more than the scheme it doesn't.
        if (i == 0 || x == KB_ERR_TLS) {
            first = x;
            snprintf(first_err, sizeof(first_err), "%s", e);
        }
        // A timeout over a known scheme says nothing about the scheme.
        if (i == 0 && x == ESP_ERR_TIMEOUT && *t->scheme != SCHEME_UNKNOWN) {
            break;
        }
    }
    snprintf(err, len, "%s", first_err);
    return first;
}

// Wait out the gap since this unit's last request.
static void unit_gap(mhi_unit_t *u)
{
    if (u->last_req_us) {
        int64_t wait = (u->last_req_us + (int64_t)GAP_MS * 1000 - now_us()) / 1000;
        if (wait > 0) {
            vTaskDelay(pdMS_TO_TICKS((uint32_t)wait) + 1);
        }
    }
}

// One command to a unit. `v2` sends it in account management V2's form.
static esp_err_t unit_call(mhi_unit_t *u, const char *command, bool v2, cJSON *contents, mhi_reply_t *r, char *err,
                           size_t len)
{
    memset(r, 0, sizeof(*r));
    r->result = -1;
    if (!kb_core_clock_synced()) {
        // Every request sets the module's clock from its timestamp.
        cJSON_Delete(contents);
        snprintf(err, len, "Waiting for the clock");
        return ESP_ERR_INVALID_STATE;
    }
    bool set = strcmp(command, "setAirconStat") == 0;
    bool write = set || strcmp(command, "updateAccountInfo") == 0;
    bool as_v2 = v2 && write;
    char *body = mhi_request(command, as_v2 ? "2.0" : "1.0", s_device, as_v2 ? u->mac : s_operator,
                             (int64_t)time(NULL), contents, as_v2 && set);
    if (!body) {
        snprintf(err, len, "Out of memory");
        return ESP_ERR_NO_MEM;
    }
    unit_gap(u);
    int before = u->scheme;
    target_t t = {.host = u->ip, .port = u->port, .scheme = &u->scheme, .timeout_ms = REQUEST_TIMEOUT_MS};
    esp_err_t e = send_to(&t, command, body, !write, r, err, len);
    u->last_req_us = now_us();
    free(body);
    if (e == ESP_OK && u->scheme != before) {
        ESP_LOGI(TAG, "%s: the module answers over %s", kb_unit_id(u->unit), u->scheme == SCHEME_HTTPS ? "HTTPS" : "HTTP");
        cfg_set_str(u->cfg, "scheme", scheme_name(u->scheme));
        kb_unit_save_cfg(u->unit);
    }
    return e;
}

// ---- Device info and state ----------------------------------------------------

static esp_err_t fetch_info(mhi_unit_t *u, char *err, size_t len)
{
    mhi_reply_t r;
    esp_err_t e = unit_call(u, "getDeviceInfo", false, NULL, &r, err, len);
    if (e != ESP_OK) {
        return e;
    }
    mhi_devinfo_t di;
    bool ok = mhi_devinfo_read(r.contents, &di);
    mhi_reply_free(&r);
    if (!ok) {
        snprintf(err, len, "No airconId in getDeviceInfo");
        return ESP_ERR_INVALID_RESPONSE;
    }
    bool changed = false;
    if (strcmp(u->aircon_id, di.aircon_id) != 0) {
        snprintf(u->aircon_id, sizeof(u->aircon_id), "%s", di.aircon_id);
        cfg_set_str(u->cfg, "aircon_id", u->aircon_id);
        changed = true;
    }
    if (di.mac[0] && strcmp(u->mac, di.mac) != 0) {
        snprintf(u->mac, sizeof(u->mac), "%s", di.mac);
        cfg_set_str(u->cfg, "mac", u->mac);
        changed = true;
    }
    if (changed) {
        kb_unit_save_cfg(u->unit);
    }
    return ESP_OK;
}

static bool account_v2(const mhi_unit_t *u)
{
    if (u->acct != ACCT_AUTO) {
        return u->acct == ACCT_V2 && u->mac[0];
    }
    return u->mac[0] && u->fw_known && mhi_account_v2(u->stat.model, u->wireless, u->mcu);
}

// Take a decoded state as the unit's current one.
static void take_stat(mhi_unit_t *u, const mhi_stat_t *st)
{
    u->stat = *st;
    u->have_stat = true;
    if (st->lr_reported && !u->lr_capable) {
        u->lr_capable = true;
        cfg_set_bool(u->cfg, "lr", true);
        kb_unit_save_cfg(u->unit);
    }
    if (!st->swing_v) {
        u->ud_fixed = st->ud_pos;
    }
    if (u->lr_capable && st->lr_reported && !st->swing_h && st->lr_pos <= 6) {
        u->lr_fixed = st->lr_pos;
    }
    if (u->last_error != st->error) {
        char label[8];
        mhi_error_label(st->error, label);
        if (st->error || u->last_error > 0) {
            ESP_LOGI(TAG, "%s: error code %s", kb_unit_id(u->unit), label);
        }
        u->last_error = st->error;
    }
}

static void take_firmware(mhi_unit_t *u, const mhi_statinfo_t *si)
{
    if (u->fw_known && !strcmp(u->firm_type, si->firm_type) && !strcmp(u->wireless, si->wireless) &&
        !strcmp(u->mcu, si->mcu)) {
        return;
    }
    snprintf(u->firm_type, sizeof(u->firm_type), "%s", si->firm_type);
    snprintf(u->wireless, sizeof(u->wireless), "%s", si->wireless);
    snprintf(u->mcu, sizeof(u->mcu), "%s", si->mcu);
    u->fw_known = true;
    u->registered = false; // a new firmware may take another account format
    bool v2 = account_v2(u);
    ESP_LOGI(TAG, "%s: %s, wireless %s, MCU %s, model %u, account management V%d, %d account(s)", kb_unit_id(u->unit),
             si->firm_type[0] ? si->firm_type : "module", si->wireless[0] ? si->wireless : "?",
             si->mcu[0] ? si->mcu : "?", (unsigned)u->stat.model, v2 ? 2 : 1, si->accounts);
    char fw[KB_FW_LEN];
    snprintf(fw, sizeof(fw), "%.11s/%.11s", si->wireless[0] ? si->wireless : "?", si->mcu[0] ? si->mcu : "?");
    kb_unit_set_info(u->unit, NULL, NULL, MHI_PROTOCOL, fw, si->firm_type[0] ? si->firm_type : NULL);
}

static esp_err_t read_stat(mhi_unit_t *u, char *err, size_t len)
{
    if (!u->aircon_id[0]) {
        esp_err_t e = fetch_info(u, err, len);
        if (e != ESP_OK) {
            return e;
        }
    }
    mhi_reply_t r;
    esp_err_t e = unit_call(u, "getAirconStat", false, mhi_contents_aircon(u->aircon_id), &r, err, len);
    if (e != ESP_OK) {
        return e;
    }
    mhi_statinfo_t si;
    bool has = mhi_statinfo_read(r.contents, &si);
    if (r.result != 0 && !has) {
        snprintf(err, len, "getAirconStat: result %d, %s", r.result, mhi_result_text("getAirconStat", r.result));
        mhi_reply_free(&r);
        return ESP_ERR_INVALID_RESPONSE;
    }
    mhi_stat_t st;
    if (!has || !mhi_stat_decode(si.stat, &st)) {
        snprintf(err, len, "getAirconStat: no readable airconStat");
        mhi_reply_free(&r);
        return ESP_ERR_INVALID_RESPONSE;
    }
    take_stat(u, &st);
    take_firmware(u, &si);
    mhi_reply_free(&r);
    if (!u->mac[0] && !u->info_tried) {
        // Needed for account management V2; getDeviceInfo has it.
        u->info_tried = true;
        char e2[KB_ERR_LEN];
        if (fetch_info(u, e2, sizeof(e2)) != ESP_OK) {
            ESP_LOGI(TAG, "%s: getDeviceInfo: %s", kb_unit_id(u->unit), e2);
        }
    }
    return ESP_OK;
}

// ---- Accounts -----------------------------------------------------------------

// Register this bridge with the unit, in the format `v2` says; with
// `allow_other`, a refusal that may be about the format is tried once in
// the other, which is then kept. ESP_OK once the unit took it.
static esp_err_t register_with(mhi_unit_t *u, bool v2, bool allow_other, char *err, size_t len)
{
    snprintf(err, len, "Registration not possible");
    for (int attempt = 0; attempt < (allow_other ? 2 : 1); attempt++) {
        bool as_v2 = attempt == 0 ? v2 : !v2;
        if (as_v2 && !u->mac[0]) {
            break;
        }
        mhi_reply_t r;
        cJSON *c = mhi_contents_account(as_v2 ? u->mac : s_operator, u->aircon_id, TIMEZONE);
        esp_err_t e = unit_call(u, "updateAccountInfo", as_v2, c, &r, err, len);
        if (e != ESP_OK) {
            return e;
        }
        int code = r.result;
        mhi_reply_free(&r);
        if (code == 0) {
            ESP_LOGI(TAG, "%s: registered with the unit (account management V%d)", kb_unit_id(u->unit), as_v2 ? 2 : 1);
            u->registered = true;
            if (attempt == 1) {
                u->acct = as_v2 ? ACCT_V2 : ACCT_V1;
                cfg_set_str(u->cfg, "acct", as_v2 ? "v2" : "v1");
                kb_unit_save_cfg(u->unit);
            }
            return ESP_OK;
        }
        ESP_LOGI(TAG, "%s: updateAccountInfo (V%d): result %d, %s", kb_unit_id(u->unit), as_v2 ? 2 : 1, code,
                 mhi_result_text("updateAccountInfo", code));
        if (code == 2) {
            snprintf(err, len, "The unit's four account slots are full");
            return ESP_ERR_NOT_SUPPORTED;
        }
        if (code != 10 && code != 20 && code != -1) {
            snprintf(err, len, "Registration refused (result %d)", code);
            return ESP_FAIL;
        }
        snprintf(err, len, "Registration refused (result %d)", code);
    }
    return ESP_FAIL;
}

// ---- Writes ---------------------------------------------------------------------

typedef enum { SET_OK, SET_REFUSED, SET_NOT_REGISTERED, SET_FORMAT, SET_FAILED } set_result_t;

static set_result_t set_stat(mhi_unit_t *u, const char *blob, bool v2, int64_t *expires, char *err, size_t len)
{
    *expires = 0;
    mhi_reply_t r;
    esp_err_t e = unit_call(u, "setAirconStat", v2, mhi_contents_set(u->aircon_id, blob), &r, err, len);
    if (e != ESP_OK) {
        return SET_FAILED;
    }
    int code = r.result;
    mhi_statinfo_t si;
    bool has = mhi_statinfo_read(r.contents, &si);
    *expires = si.expires;
    set_result_t res;
    if (code == 0 || code == -1) {
        mhi_stat_t st;
        if (has && mhi_stat_decode(si.stat, &st)) {
            take_stat(u, &st);
        }
        res = SET_OK;
    } else {
        ESP_LOGI(TAG, "%s: setAirconStat (V%d): result %d, %s", kb_unit_id(u->unit), v2 ? 2 : 1, code,
                 mhi_result_text("setAirconStat", code));
        if (mhi_result_write_refused(code)) {
            res = SET_REFUSED;
        } else if (code == 2) {
            res = SET_NOT_REGISTERED;
        } else if (code == 20 || code == 10) {
            res = SET_FORMAT;
        } else {
            res = SET_FAILED;
        }
        snprintf(err, len, "Command refused (result %d)", code);
    }
    mhi_reply_free(&r);
    return res;
}

static esp_err_t write_change(mhi_unit_t *u, const kb_change_t *chg, char *err, size_t len)
{
    char blob[MHI_BLOB_B64_LEN];
    int n = mhi_command_build(&u->stat, chg, u->ud_fixed, u->lr_fixed, u->lr_capable, blob, sizeof(blob), NULL);
    if (n == 0) {
        return ESP_OK; // nothing this unit takes
    }
    if (n < 0) {
        snprintf(err, len, "Could not encode the command");
        return ESP_FAIL;
    }
    bool v2 = account_v2(u);
    // Under V1 each client has a slot of its own; under V2 everyone shares
    // the unit's own account, which the app has created already.
    if (!v2 && !u->registered) {
        esp_err_t e = register_with(u, false, true, err, len);
        if (e != ESP_OK) {
            return e;
        }
        v2 = account_v2(u);
    }
    bool retried_reg = false, retried_lock = false, retried_format = false;
    for (;;) {
        int64_t expires;
        set_result_t res = set_stat(u, blob, v2, &expires, err, len);
        switch (res) {
        case SET_OK:
            return ESP_OK;
        case SET_FAILED:
            return ESP_FAIL;
        case SET_NOT_REGISTERED:
            if (retried_reg) {
                snprintf(err, len, "Not registered with the unit");
                return ESP_FAIL;
            }
            retried_reg = true;
            if (register_with(u, v2, true, err, len) != ESP_OK) {
                return ESP_FAIL;
            }
            v2 = account_v2(u);
            break;
        case SET_FORMAT:
            if (retried_format || (!v2 && !u->mac[0])) {
                snprintf(err, len, "The unit refused the command's format");
                return ESP_FAIL;
            }
            retried_format = true;
            if (register_with(u, !v2, false, err, len) != ESP_OK) {
                return ESP_FAIL;
            }
            u->acct = v2 ? ACCT_V1 : ACCT_V2;
            cfg_set_str(u->cfg, "acct", v2 ? "v1" : "v2");
            kb_unit_save_cfg(u->unit);
            v2 = !v2;
            break;
        case SET_REFUSED: {
            // Another client's write lock, or the indoor unit declined. A
            // lock ending soon is waited for, then the command is built
            // again on what that client set.
            // The module's clock is ours: every request sets it.
            int64_t remaining = expires ? expires - (int64_t)time(NULL) + 1 : LOCK_WAIT_MAX_S + 1;
            if (retried_lock || remaining > LOCK_WAIT_MAX_S) {
                snprintf(err, len, "Another app is controlling the unit; try again in a minute");
                return ESP_ERR_INVALID_STATE;
            }
            retried_lock = true;
            if (remaining > 0) {
                vTaskDelay(pdMS_TO_TICKS((uint32_t)remaining * 1000));
            }
            esp_err_t e = read_stat(u, err, len);
            if (e != ESP_OK) {
                return e;
            }
            n = mhi_command_build(&u->stat, chg, u->ud_fixed, u->lr_fixed, u->lr_capable, blob, sizeof(blob), NULL);
            if (n == 0) {
                return ESP_OK;
            }
            if (n < 0) {
                snprintf(err, len, "Could not encode the command");
                return ESP_FAIL;
            }
            break;
        }
        }
    }
}

// ---- kb_integration_t ---------------------------------------------------------

static esp_err_t mhi_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *ip = cfg_str(cfg, "ip");
    if (!ip[0]) {
        kb_unit_set_error(unit, "No module address stored");
        return ESP_ERR_INVALID_ARG;
    }
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        kb_unit_set_unsupported(unit, "needs_full");
        return ESP_ERR_NOT_SUPPORTED;
    }
    mhi_unit_t *u = calloc(1, sizeof(*u));
    if (!u) {
        return ESP_ERR_NO_MEM;
    }
    u->unit = unit;
    u->cfg = cfg;
    snprintf(u->ip, sizeof(u->ip), "%s", ip);
    double port = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(cfg, "port"));
    u->port = port > 0 && port < 65536 ? (uint16_t)port : MHI_PORT;
    u->scheme = scheme_from(cfg_str(cfg, "scheme"));
    snprintf(u->aircon_id, sizeof(u->aircon_id), "%s", cfg_str(cfg, "aircon_id"));
    snprintf(u->mac, sizeof(u->mac), "%s", cfg_str(cfg, "mac"));
    u->lr_capable = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cfg, "lr"));
    const char *acct = cfg_str(cfg, "acct");
    u->acct = !strcmp(acct, "v2") ? ACCT_V2 : !strcmp(acct, "v1") ? ACCT_V1 : ACCT_AUTO;
    u->ud_fixed = 1;
    u->lr_fixed = 3;
    u->last_error = -1;
    kb_unit_set_gap(unit, GAP_MS);
    char mac[KB_MAC_LEN];
    mac_colons(kb_unit_local_id(unit), mac);
    kb_unit_set_info(unit, u->ip, mac[0] ? mac : NULL, MHI_PROTOCOL, NULL, NULL);
    *drv = u;
    return ESP_OK;
}

static void mhi_close(kb_unit_t *unit, void *drv)
{
    (void)unit;
    free(drv);
}

// A module that stopped answering may have a new address: look for its
// mDNS name, at most every 10 minutes. True when it was found elsewhere.
static bool relocate(mhi_unit_t *u, esp_err_t e)
{
    if (u->fails < RELOCATE_AFTER_FAILS || (e != ESP_ERR_TIMEOUT && e != ESP_FAIL)) {
        return false;
    }
    int64_t now = now_us();
    if (u->relocated_us && now - u->relocated_us < RELOCATE_EVERY_US) {
        return false;
    }
    u->relocated_us = now;
    mdns_result_t *results = NULL;
    if (mdns_query_ptr("_beaver", "_tcp", MDNS_QUERY_MS, MDNS_MAX_RESULTS, &results) != ESP_OK) {
        return false;
    }
    const char *want = kb_unit_local_id(u->unit);
    bool moved = false;
    for (mdns_result_t *r = results; r && !moved; r = r->next) {
        char local[MHI_ID_LEN];
        if (!r->instance_name || !mhi_local_id(r->instance_name, local, sizeof(local)) || strcmp(local, want)) {
            continue;
        }
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type != ESP_IPADDR_TYPE_V4) {
                continue;
            }
            char ip[KB_IP_LEN];
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a->addr.u_addr.ip4));
            if (strcmp(ip, u->ip) != 0) {
                ESP_LOGI(TAG, "%s: module found at %s (was %s)", kb_unit_id(u->unit), ip, u->ip);
                snprintf(u->ip, sizeof(u->ip), "%s", ip);
                cfg_set_str(u->cfg, "ip", ip);
                kb_unit_save_cfg(u->unit);
                kb_unit_set_info(u->unit, u->ip, NULL, NULL, NULL, NULL);
                moved = true;
            }
            break;
        }
    }
    mdns_query_results_free(results);
    return moved;
}

static esp_err_t mhi_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    mhi_unit_t *u = drv;
    char err[KB_ERR_LEN];
    esp_err_t e = read_stat(u, err, sizeof(err));
    if (e != ESP_OK) {
        u->fails++;
        if (relocate(u, e)) {
            e = read_stat(u, err, sizeof(err));
        }
    }
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "%s", err);
        return e;
    }
    u->fails = 0;
    mhi_stat_to_kb(&u->stat, u->lr_capable, state, caps);
    kb_unit_set_via_cloud(unit, false);
    return ESP_OK;
}

static esp_err_t mhi_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    (void)current;
    mhi_unit_t *u = drv;
    char err[KB_ERR_LEN] = "";
    esp_err_t e = ESP_OK;
    // Every command is built on the unit's own last state.
    if (!u->have_stat) {
        e = read_stat(u, err, sizeof(err));
    }
    if (e == ESP_OK) {
        e = write_change(u, change, err, sizeof(err));
    }
    if (e != ESP_OK) {
        kb_unit_set_error(unit, "%s", err[0] ? err : "Command failed");
    }
    return e;
}

static uint32_t mhi_stack_for(const cJSON *cfg)
{
    // An HTTP module needs no TLS handshake; an unknown one may.
    return scheme_from(cfg_str(cfg, "scheme")) == SCHEME_HTTP ? UNIT_STACK : UNIT_STACK_TLS;
}

static bool mhi_runs_reduced(const cJSON *cfg)
{
    (void)cfg;
    return false;
}

// ---- Discovery ----------------------------------------------------------------

// Ask the module at host:port for its identity and report it. `hint` is
// the mDNS instance name, used when the module doesn't answer in time.
// ESP_ERR_NOT_FOUND when nothing was reported, KB_ERR_TLS when that is
// because no secure connection to the module could be made.
static esp_err_t report_module(const char *host, uint16_t port, const char *hint, int64_t deadline_us, kb_found_cb found,
                          void *ctx)
{
    mhi_devinfo_t di = {0};
    int scheme = SCHEME_UNKNOWN;
    esp_err_t e = ESP_ERR_NOT_FOUND;
    uint32_t t = left_ms(deadline_us);
    if (t > 1500 && kb_core_clock_synced()) {
        char *body = mhi_request("getDeviceInfo", "1.0", s_device, s_operator, (int64_t)time(NULL), NULL, false);
        if (body) {
            mhi_reply_t r;
            char err[KB_ERR_LEN];
            target_t tg = {.host = host,
                           .port = port,
                           .scheme = &scheme,
                           .quiet = true,
                           .timeout_ms = t / 2 < DETECT_TIMEOUT_MS ? t / 2 : DETECT_TIMEOUT_MS};
            e = send_to(&tg, "getDeviceInfo", body, false, &r, err, sizeof(err));
            if (e == ESP_OK) {
                mhi_devinfo_read(r.contents, &di);
                mhi_reply_free(&r);
            } else {
                scheme = SCHEME_UNKNOWN;
                if (e == KB_ERR_TLS) {
                    ESP_LOGW(TAG, "WF-RAC at %s: %s", host, err);
                } else {
                    ESP_LOGD(TAG, "WF-RAC at %s: %s", host, err);
                }
            }
            free(body);
        }
    }
    char local[MHI_ID_LEN];
    if (!(di.aircon_id[0] && mhi_local_id(di.aircon_id, local, sizeof(local))) &&
        !(hint && mhi_local_id(hint, local, sizeof(local)))) {
        return e == KB_ERR_TLS ? e : ESP_ERR_NOT_FOUND;
    }
    kb_candidate_t c;
    memset(&c, 0, sizeof(c));
    snprintf(c.id, sizeof(c.id), MHI_INTEGRATION_ID ":%s", local);
    size_t n = strlen(local);
    snprintf(c.name, sizeof(c.name), "MHI %.4s", n >= 4 ? local + n - 4 : local);
    for (char *p = c.name + 4; *p; p++) {
        *p = (char)toupper((unsigned char)*p);
    }
    snprintf(c.protocol, sizeof(c.protocol), "%s", MHI_PROTOCOL);
    snprintf(c.ip, sizeof(c.ip), "%s", host);
    mac_colons(di.mac[0] ? di.mac : local, c.mac);
    c.kind = KB_KIND_CLIMATE;
    c.status = KB_CAND_READY;
    if (kb_core_edition() == KB_EDITION_REDUCED) {
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "needs_full");
    } else if (e == KB_ERR_TLS) {
        // It would be added and never answer.
        c.status = KB_CAND_UNSUPPORTED;
        snprintf(c.reason, sizeof(c.reason), "tls");
    }
    c.cfg = cJSON_CreateObject();
    if (!c.cfg) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddStringToObject(c.cfg, "ip", host);
    cJSON_AddNumberToObject(c.cfg, "port", port);
    if (scheme != SCHEME_UNKNOWN) {
        cJSON_AddStringToObject(c.cfg, "scheme", scheme_name(scheme));
    }
    if (di.aircon_id[0]) {
        cJSON_AddStringToObject(c.cfg, "aircon_id", di.aircon_id);
    }
    if (di.mac[0]) {
        cJSON_AddStringToObject(c.cfg, "mac", di.mac);
    }
    found(&c, ctx);
    return ESP_OK;
}

static esp_err_t mhi_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    int64_t deadline = now_us() + ((int64_t)timeout_ms - 300) * 1000;
    mdns_result_t *results = NULL;
    uint32_t q = timeout_ms / 3 < MDNS_QUERY_MS ? timeout_ms / 3 : MDNS_QUERY_MS;
    esp_err_t e = mdns_query_ptr("_beaver", "_tcp", q, MDNS_MAX_RESULTS, &results);
    if (e != ESP_OK) {
        ESP_LOGD(TAG, "WF-RAC mDNS query: %s", esp_err_to_name(e));
        return ESP_OK;
    }
    int n = 0;
    for (mdns_result_t *r = results; r; r = r->next) {
        char ip[KB_IP_LEN] = "";
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                snprintf(ip, sizeof(ip), IPSTR, IP2STR(&a->addr.u_addr.ip4));
                break;
            }
        }
        if (!ip[0]) {
            continue;
        }
        if (report_module(ip, r->port ? r->port : MHI_PORT, r->instance_name, deadline, found, ctx) == ESP_OK) {
            n++;
        }
    }
    mdns_query_results_free(results);
    if (n) {
        ESP_LOGI(TAG, "WF-RAC: %d module(s) found by mDNS", n);
    }
    return ESP_OK;
}

static esp_err_t mhi_probe(const char *address, uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    char host[KB_IP_LEN];
    uint16_t port = MHI_PORT;
    const char *a = address;
    size_t n;
    const char *port_at = NULL;
    if (a[0] == '[') {
        const char *end = strchr(a, ']');
        if (!end) {
            return ESP_ERR_INVALID_ARG;
        }
        a++;
        n = (size_t)(end - a);
        if (end[1] == ':') {
            port_at = end + 2;
        }
    } else {
        const char *colon = strchr(a, ':');
        bool one_colon = colon && !strchr(colon + 1, ':');
        n = one_colon ? (size_t)(colon - a) : strlen(a);
        if (one_colon) {
            port_at = colon + 1;
        }
    }
    if (n == 0 || n >= sizeof(host)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(host, a, n);
    host[n] = '\0';
    if (port_at) {
        char *end;
        long p = strtol(port_at, &end, 10);
        if (*end || p <= 0 || p > 65535) {
            return ESP_ERR_INVALID_ARG;
        }
        port = (uint16_t)p;
    }
    if (!kb_core_clock_synced()) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t deadline = now_us() + ((int64_t)timeout_ms - 300) * 1000;
    return report_module(host, port, NULL, deadline, found, ctx);
}

static const kb_integration_t MHI = {
    .id = MHI_INTEGRATION_ID,
    .brand = MHI_BRAND,
    .unit_stack = UNIT_STACK_TLS,
    .unit_stack_for = mhi_stack_for,
    .runs_reduced = mhi_runs_reduced,
    .min_gap_ms = GAP_MS,
    .poll_ms = 20000,
    .account = NULL,
    .discover = mhi_discover,
    .probe = mhi_probe,
    .open = mhi_open,
    .poll = mhi_poll,
    .apply = mhi_apply,
    .close = mhi_close,
};

const kb_integration_t *kb_int_mhi(void)
{
    if (!s_operator[0]) {
        const char *mac = kb_core_bridge_mac_hex();
        mhi_operator_id(mac, s_operator);
        mhi_device_id(mac, s_device);
    }
    return &MHI;
}
