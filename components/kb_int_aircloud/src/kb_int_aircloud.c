// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_aircloud: the kb_integration_t that wires the airCloud Go session
// into kb_core.

#include "kb_int_aircloud.h"

#include "aircloud_proto.h"
#include "aircloud_session.h"

static esp_err_t aircloud_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    // The unit's id is all the bridge keeps of it.
    return ag_unit_open(unit, (ag_handle_t **)drv);
}

static esp_err_t aircloud_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return ag_unit_poll(drv, state, caps);
}

static esp_err_t aircloud_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return ag_unit_apply(drv, change);
}

static void aircloud_close(kb_unit_t *unit, void *drv)
{
    ag_unit_close(drv);
}

static esp_err_t aircloud_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                  size_t err_len)
{
    // The account document keeps the user and the cloud, never the
    // password; the tokens go to the token document.
    return ag_sign_in(user, password, doc, err, err_len);
}

static esp_err_t aircloud_start(cJSON *doc)
{
    return ag_session_start(doc);
}

static void aircloud_stop(void)
{
    ag_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email_phone",
    .password_max = 64,
    .sign_in_stack = 5120, // the requests run in the cloud task
    // Requests take a TLS slot each and give it back; the push channel
    // isn't used.
    .keeps_tls = false,
    // The session goes on by exchanging its tokens for new ones.
    .token_only = true,
    .cloud_only = true,
};

static const kb_integration_t s_aircloud = {
    .id = AG_INTEGRATION_ID,
    .brand = AG_BRAND,
    .maker = "Hitachi",
    // poll and apply only hand requests to the cloud task and wait; the
    // TLS work runs there.
    .unit_stack = 4096,
    .min_gap_ms = 500,
    // Most polls find the family's list young enough (AG_LIST_EVERY_S).
    .poll_ms = 60000,
    .account = &s_account,
    .discover = ag_discover,
    .open = aircloud_open,
    .poll = aircloud_poll,
    .apply = aircloud_apply,
    .close = aircloud_close,
    .account_sign_in = aircloud_sign_in,
    .account_start = aircloud_start,
    .account_stop = aircloud_stop,
};

const kb_integration_t *kb_int_aircloud(void)
{
    ag_session_init();
    return &s_aircloud;
}
