// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_int_skyporthome: the kb_integration_t that wires the SkyportHome
// session into kb_core.

#include "kb_int_skyporthome.h"

#include "skyporthome_proto.h"
#include "skyporthome_session.h"

static esp_err_t skyporthome_open(kb_unit_t *unit, cJSON *cfg, void **drv)
{
    return sk_unit_open(unit, cfg, (sk_handle_t **)drv);
}

static esp_err_t skyporthome_poll(kb_unit_t *unit, void *drv, kb_state_t *state, kb_caps_t *caps)
{
    return sk_unit_poll(drv, state, caps);
}

static esp_err_t skyporthome_apply(kb_unit_t *unit, void *drv, const kb_state_t *current, const kb_change_t *change)
{
    return sk_unit_apply(drv, change);
}

static void skyporthome_close(kb_unit_t *unit, void *drv)
{
    sk_unit_close(drv);
}

static esp_err_t skyporthome_sign_in(const char *user, const char *password, const char *code, cJSON *doc, char *err,
                                     size_t err_len)
{
    // kb_core keeps the email address and the password in the account
    // document; the refresh token goes to the token document.
    return sk_sign_in(user, password, err, err_len);
}

static esp_err_t skyporthome_start(cJSON *doc)
{
    return sk_session_start();
}

static void skyporthome_stop(void)
{
    sk_session_stop();
}

static const kb_account_decl_t s_account = {
    .user_label = "email",
    .password_max = 128,
    .sign_in_stack = 5120, // the requests run in the cloud task
    // Requests take a TLS slot each and give it back; there is no push.
    .keeps_tls = false,
    // The session is renewed without the password, which is kept for the
    // day the service doesn't take the refresh token.
    .token_only = false,
    .cloud_only = true,
};

static const kb_integration_t s_skyporthome = {
    .id = SK_INTEGRATION_ID,
    .brand = SK_BRAND,
    .maker = "Daikin",
    // poll and apply only hand requests to the cloud task and wait; the
    // TLS work runs there.
    .unit_stack = 5120,
    // The readings don't say whether a unit can heat.
    .offers_cool_only = true,
    // A unit the daikin integration reaches on the home network is listed
    // there alone.
    .yields = true,
    .min_gap_ms = 500,
    .poll_ms = 60000,
    .account = &s_account,
    .discover = sk_discover,
    .open = skyporthome_open,
    .poll = skyporthome_poll,
    .apply = skyporthome_apply,
    .close = skyporthome_close,
    .account_sign_in = skyporthome_sign_in,
    .account_start = skyporthome_start,
    .account_stop = skyporthome_stop,
};

const kb_integration_t *kb_int_skyporthome(void)
{
    sk_session_init();
    return &s_skyporthome;
}
