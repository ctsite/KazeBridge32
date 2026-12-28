// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_melectw: the kb_integration_t that wires the Mitsubishi Electric
// Taiwan cloud session into kb_core.

#include "kb_int_melectw.h"

#include "melectw_proto.h"
#include "melectw_session.h"

static esp_err_t melectw_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "id"));
    return me_unit_open(unit, id, (me_unit_t **)drv);
}

static esp_err_t melectw_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return me_unit_poll(drv, state, caps);
}

static esp_err_t melectw_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return me_unit_apply(drv, change);
}

static void melectw_close(kb_unit_t *unit, void *drv)
{
    me_unit_close(drv);
}

static esp_err_t melectw_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                 size_t err_len)
{
    // kb_core keeps the user and password in the account document; the
    // tokens go to the token document.
    return me_sign_in(user, password, doc, err, err_len);
}

static esp_err_t melectw_start(cJSON *doc)
{
    return me_session_start(doc);
}

static void melectw_stop(void)
{
    me_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email_phone",
    .password_max = 64,
    // Requests take a TLS slot each and give it back; there is no push.
    .keeps_tls = false,
    .cloud_only = true,
};

static const kb_integration_t s_melectw = {
    .id = ME_INTEGRATION_ID,
    .brand = ME_BRAND,
    .maker = "Mitsubishi Electric",
    .model_unsure = true, // DeviceCode is only probably the model
    // poll and apply only hand requests to the cloud task and wait; the
    // TLS work runs there.
    .unit_stack = 4096,
    .min_gap_ms = 500,
    .poll_ms = 60000,
    .account = &s_account,
    .discover = me_discover,
    .open = melectw_open,
    .poll = melectw_poll,
    .apply = melectw_apply,
    .close = melectw_close,
    .account_sign_in = melectw_sign_in,
    .account_start = melectw_start,
    .account_stop = melectw_stop,
};

const kb_integration_t *kb_int_melectw(void)
{
    me_session_init();
    return &s_melectw;
}
