// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_hitachi: the kb_integration_t that wires the Hitachi cloud
// session into kb_core.

#include "kb_int_hitachi.h"

#include "hitachi_session.h"
#include "sdkconfig.h"

static esp_err_t hitachi_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    // The ThingName as the cloud spells it: topics are case-sensitive, the
    // unit ID is not.
    const cJSON *thing = cJSON_GetObjectItemCaseSensitive(cfg, "thing");
    if (!cJSON_IsString(thing) || !thing->valuestring[0]) {
        kb_unit_set_error(unit, "No Hitachi device name in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    return hi_unit_open(unit, thing->valuestring, (hi_unit_t **)drv);
}

static esp_err_t hitachi_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return hi_unit_poll(drv, state, caps);
}

static esp_err_t hitachi_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return hi_unit_apply(drv, current, change);
}

static void hitachi_close(kb_unit_t *unit, void *drv)
{
    hi_unit_close(drv);
}

static esp_err_t hitachi_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                 size_t err_len)
{
    // kb_core keeps the user and password in the account document itself;
    // the refresh token goes to the token document.
    return hi_sign_in(user, password, err, err_len);
}

static esp_err_t hitachi_start(cJSON *doc)
{
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(doc, "user");
    const cJSON *pass = cJSON_GetObjectItemCaseSensitive(doc, "pass");
    if (!cJSON_IsString(pass)) {
        pass = cJSON_GetObjectItemCaseSensitive(doc, "password");
    }
    if (!cJSON_IsString(user) || !cJSON_IsString(pass)) {
        return ESP_ERR_INVALID_ARG;
    }
    return hi_session_start(user->valuestring, pass->valuestring);
}

static void hitachi_stop(void)
{
    hi_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 64,
    .keeps_tls = true, // the MQTT connection
    .cloud_only = true,
};

static const kb_integration_t s_hitachi = {
    .id = HI_INTEGRATION_ID,
    .brand = "Hitachi",
    // poll and apply only queue MQTT messages and wait; the TLS work runs
    // in the session and MQTT tasks.
    .unit_stack = 4096,
    .min_gap_ms = 500,
    .poll_ms = 60000,
    .account = &s_account,
    .discover = hi_discover,
    .open = hitachi_open,
    .poll = hitachi_poll,
    .apply = hitachi_apply,
    .close = hitachi_close,
    .account_sign_in = hitachi_sign_in,
    .account_start = hitachi_start,
    .account_stop = hitachi_stop,
};

const kb_integration_t *kb_int_hitachi(void)
{
    return &s_hitachi;
}
