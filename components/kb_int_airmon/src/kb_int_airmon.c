// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_airmon: the kb_integration_t that wires the AIRMON cloud session
// into kb_core.

#include "kb_int_airmon.h"

#include <string.h>

#include "airmon_proto.h"
#include "airmon_session.h"

static esp_err_t airmon_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *mac = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "mac"));
    if (!mac || !mac[0] || strlen(mac) >= AM_MAC_LEN) {
        kb_unit_set_error(unit, "No AIRMON MAC address in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    // The device id goes into every command; a unit added without it takes
    // it from the cloud.
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(cfg, "id");
    int64_t device_id = cJSON_IsNumber(id) && id->valuedouble > 0 && id->valuedouble < 9e15 ? (int64_t)id->valuedouble : 0;
    return am_unit_open(unit, mac, device_id, (am_unit_t **)drv);
}

static esp_err_t airmon_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return am_unit_poll(drv, state, caps);
}

static esp_err_t airmon_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return am_unit_apply(drv, current, change);
}

static void airmon_close(kb_unit_t *unit, void *drv)
{
    am_unit_close(drv);
}

static esp_err_t airmon_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                size_t err_len)
{
    // kb_core keeps the user and password in the account document; the
    // refresh token goes to the token document.
    return am_sign_in(user, password, err, err_len);
}

static esp_err_t airmon_start(cJSON *doc)
{
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    const char *pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    if (!pass) {
        pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "password"));
    }
    if (!user || !pass) {
        return ESP_ERR_INVALID_ARG;
    }
    return am_session_start(user, pass);
}

static void airmon_stop(void)
{
    am_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 64,
    // Requests take a TLS slot each and give it back; MQTT is plain TCP.
    .keeps_tls = false,
    .cloud_only = true,
};

static const kb_integration_t s_airmon = {
    .id = AM_INTEGRATION_ID,
    .brand = "AIRMON",
    .maker = "Mitsubishi Heavy Industries",
    // poll and apply only leave requests for the session task and wait;
    // the TLS work runs there.
    .unit_stack = 4096,
    .min_gap_ms = 500,
    .poll_ms = 60000,
    .account = &s_account,
    .discover = am_discover,
    .open = airmon_open,
    .poll = airmon_poll,
    .apply = airmon_apply,
    .close = airmon_close,
    .account_sign_in = airmon_sign_in,
    .account_start = airmon_start,
    .account_stop = airmon_stop,
};

const kb_integration_t *kb_int_airmon(void)
{
    return &s_airmon;
}
