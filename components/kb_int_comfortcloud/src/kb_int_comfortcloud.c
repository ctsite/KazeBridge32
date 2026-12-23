// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_comfortcloud: the kb_integration_t that wires the Comfort Cloud
// session into kb_core.

#include "kb_int_comfortcloud.h"

#include "cc_proto.h"
#include "cc_session.h"

static esp_err_t comfort_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    return cc_unit_open(unit, cfg, (cc_unit_t **)drv);
}

static esp_err_t comfort_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return cc_unit_poll(drv, state, caps);
}

static esp_err_t comfort_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return cc_unit_apply(drv, change);
}

static void comfort_close(kb_unit_t *unit, void *drv)
{
    cc_unit_close(drv);
}

static esp_err_t comfort_discover(uint32_t timeout_ms, kb_found_cb found, void *ctx)
{
    return cc_discover(found, ctx);
}

static esp_err_t comfort_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                 size_t err_len)
{
    // kb_core keeps the user name; the tokens go to the token document.
    return cc_sign_in(user, password, code, err, err_len);
}

static esp_err_t comfort_start(cJSON *doc)
{
    return cc_session_start();
}

static void comfort_stop(void)
{
    cc_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 95,
    .sign_in_stack = 5120, // the requests run in the cloud task
    // Requests take a TLS slot each and give it back; there is no push.
    .keeps_tls = false,
    // Only some accounts are asked for a code, so it isn't announced.
    .code_step = false,
    // The session runs on tokens it exchanges for new ones.
    .token_only = true,
    .cloud_only = true,
};

static const kb_integration_t s_comfortcloud = {
    .id = CC_INTEGRATION_ID,
    .brand = CC_BRAND,
    .maker = "Panasonic",
    // poll and apply only hand requests to the session task and wait; the
    // TLS work runs there.
    .unit_stack = 4096,
    .min_gap_ms = 1000,
    // The least; the session sets each unit's own, for the whole account
    // to stay within its budget.
    .poll_ms = 300000,
    .account = &s_account,
    .discover = comfort_discover,
    .open = comfort_open,
    .poll = comfort_poll,
    .apply = comfort_apply,
    .close = comfort_close,
    .account_sign_in = comfort_sign_in,
    .account_start = comfort_start,
    .account_stop = comfort_stop,
};

const kb_integration_t *kb_int_comfortcloud(void)
{
    cc_session_init();
    return &s_comfortcloud;
}
