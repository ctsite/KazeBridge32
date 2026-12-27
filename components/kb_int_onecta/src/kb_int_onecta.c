// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_onecta: the kb_integration_t that wires the Onecta session into
// kb_core.

#include "kb_int_onecta.h"

#include "onecta_proto.h"
#include "onecta_session.h"

static esp_err_t onecta_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    // The unit's id is all the bridge keeps of it.
    return oc_unit_open(unit, (oc_handle_t **)drv);
}

static esp_err_t onecta_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return oc_unit_poll(drv, state, caps);
}

static esp_err_t onecta_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return oc_unit_apply(drv, change);
}

static void onecta_close(kb_unit_t *unit, void *drv)
{
    oc_unit_close(drv);
}

static esp_err_t onecta_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                size_t err_len)
{
    // kb_core keeps the email address and the password in the account
    // document; the tokens go to the token document.
    return oc_sign_in(user, password, err, err_len);
}

static esp_err_t onecta_start(cJSON *doc)
{
    return oc_session_start();
}

static void onecta_stop(void)
{
    oc_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 128,
    .sign_in_stack = 5120, // the requests run in the cloud task
    // Requests take a TLS slot each and give it back; the push channel
    // isn't used.
    .keeps_tls = false,
    // The session goes on by exchanging its tokens for new ones, and the
    // password is kept for the day the service doesn't take them.
    .token_only = false,
    .cloud_only = true,
};

static const kb_integration_t s_onecta = {
    .id = OC_INTEGRATION_ID,
    .brand = OC_BRAND,
    .maker = "Daikin",
    // poll and apply only hand requests to the cloud task and wait; the
    // TLS work runs there.
    .unit_stack = 4096,
    // A unit the daikin integration reaches on the home network is listed
    // there alone.
    .yields = true,
    .min_gap_ms = 500,
    // Most polls find the account's list young enough (oc_list_every).
    .poll_ms = 60000,
    .account = &s_account,
    .discover = oc_discover,
    .open = onecta_open,
    .poll = onecta_poll,
    .apply = onecta_apply,
    .close = onecta_close,
    .account_sign_in = onecta_sign_in,
    .account_start = onecta_start,
    .account_stop = onecta_stop,
};

const kb_integration_t *kb_int_onecta(void)
{
    if (!oc_session_possible()) {
        return NULL;
    }
    oc_session_init();
    return &s_onecta;
}
