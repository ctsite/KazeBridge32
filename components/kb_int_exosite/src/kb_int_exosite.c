// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_exosite: the kb_integration_t that wires the Exosite cloud
// session into kb_core.

#include "kb_int_exosite.h"

#include "exosite_proto.h"
#include "exosite_session.h"

static esp_err_t exosite_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *device = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "device"));
    if (!device || !device[0]) {
        kb_unit_set_error(unit, "No Exosite device id in the unit's settings");
        return ESP_ERR_INVALID_ARG;
    }
    return ex_unit_open(unit, device, (ex_unit_t **)drv);
}

static esp_err_t exosite_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return ex_unit_poll(drv, state, caps);
}

static esp_err_t exosite_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return ex_unit_apply(drv, current, change);
}

static void exosite_close(kb_unit_t *unit, void *drv)
{
    ex_unit_close(drv);
}

static esp_err_t exosite_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                 size_t err_len)
{
    // kb_core keeps the user and password in the account document; the
    // app that took the login goes there too, the token to the token
    // document.
    return ex_sign_in(user, password, doc, err, err_len);
}

static esp_err_t exosite_start(cJSON *doc)
{
    const char *user = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "user"));
    const char *pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "pass"));
    if (!pass) {
        pass = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "password"));
    }
    const char *app = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "app"));
    if (!user || !pass) {
        return ESP_ERR_INVALID_ARG;
    }
    return ex_session_start(user, pass, app ? app : EX_APPS[0].app);
}

static void exosite_stop(void)
{
    ex_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 64,
    .keeps_tls = true, // the WebSocket
    .cloud_only = true,
};

static const kb_integration_t s_exosite = {
    .id = EX_INTEGRATION_ID,
    .brand = "Exosite",
    // poll and apply only leave requests for the session task and wait;
    // the TLS work runs there.
    .unit_stack = 4096,
    .min_gap_ms = 500,
    .poll_ms = 60000,
    .account = &s_account,
    .discover = ex_discover,
    .open = exosite_open,
    .poll = exosite_poll,
    .apply = exosite_apply,
    .close = exosite_close,
    .account_sign_in = exosite_sign_in,
    .account_start = exosite_start,
    .account_stop = exosite_stop,
};

const kb_integration_t *kb_int_exosite(void)
{
    return &s_exosite;
}
