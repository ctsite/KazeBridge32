// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Panasonic ID sign-in as a machine without a network: it says which
// request to send next, takes the answer, and ends with the tokens, with a
// code to ask the person for, or with a reason. The session only carries
// the requests, so the host tests can walk every branch. No ESP-IDF
// headers. See docs/comfort-cloud-protocols.md.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kb_webauth.h"

#ifdef __cplusplus
extern "C" {
#endif

// The sign-in service. A bench build may point it elsewhere.
#ifndef CC_AUTH_BASE
#define CC_AUTH_BASE "https://authglb.digital.panasonic.com"
#endif
#define CC_AUTH_TOKEN_URL CC_AUTH_BASE "/oauth/token"

// Built into the app.
#define CC_CLIENT_ID "Xmy6xIYIitMxngjB2rHvlm6HSDNnaMJx"
#define CC_AUTH0_CLIENT                                                                            \
    "eyJuYW1lIjoiQXV0aDAuQW5kcm9pZCIsImVudiI6eyJhbmRyb2lkIjoiMzAifSwidmVyc2lvbiI6IjIuOS4zIn0="
#define CC_REDIRECT_URI "panasonic-iot-cfc://authglb.digital.panasonic.com/android/com.panasonic.ACCsmart/callback"
#define CC_AGENT_APP "okhttp/4.10.0"
#define CC_AGENT_BROWSER                                                                           \
    "Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/113.0.0.0 "  \
    "Mobile Safari/537.36"

#define CC_CODE_TRIES 5
#define CC_SCOPE_LEN 160

// Whether `url` may be sent anything of an account: HTTPS to a host under
// panasonic.com or auth0.com (or to CC_AUTH_BASE itself). The addresses of
// the second factor come from a page, so a changed page can't name others.
bool cc_url_trusted(const char *url);

typedef struct {
    bool post;
    char *url;
    char *body;          // NULL for none
    bool form;           // the body is a form, not JSON
    char *bearer;        // for Authorization, or NULL
    bool browser;        // a page's own request: the browser's agent and no Auth0-Client
    bool discard;        // the answer's body doesn't matter
    uint32_t wait_ms;    // before sending
    const char *what;    // for the log
} cc_request_t;

typedef enum {
    CC_FLOW_SEND = 0,    // send `req`, then cc_flow_answer or cc_flow_lost
    CC_FLOW_CODE,        // the person's code is needed: cc_flow_code
    CC_FLOW_DONE,        // `tokens` and `scope` are there
    CC_FLOW_FAILED,      // `fail` says why
} cc_flow_state_t;

typedef enum {
    CC_FAIL_NONE = 0,
    CC_FAIL_SERVICE,     // no answer, or one the bridge can't make sense of
    CC_FAIL_MEMORY,
    CC_FAIL_PASSWORD,
    CC_FAIL_CODE,        // the code was wrong; the state is CC_FLOW_CODE while tries are left
    CC_FAIL_EXPIRED,     // the code belongs to a sign-in the service has forgotten
    CC_FAIL_LOCKED,      // too many tries
    CC_FAIL_SMS,         // the service sends no more texts for now
    CC_FAIL_FACTOR,      // the account's second factor isn't set up yet
} cc_fail_t;

typedef struct cc_flow {
    cc_flow_state_t state;
    cc_request_t req;
    cc_fail_t fail;
    char detail[64];     // for the log; never anything secret
    bool sms;            // the code comes as a text, not from an authenticator app
    char methods[40];    // the account's second factors as the service names them, for the log
    kb_wa_jar_t jar;     // the sign-in's cookies
    kb_wa_tokens_t tokens;
    char scope[CC_SCOPE_LEN];

    // The machine's own.
    int step;
    int hops, tries, looks;
    bool resend;
    char verifier[KB_WA_PKCE_LEN];
    char *user, *password; // gone once sent
    char *mfa_token;       // the classic second factor
    char *service, *post_url, *request_token, *transaction; // Guardian's
} cc_flow_t;

// Start a sign-in: 64 random bytes for the PKCE verifier and the state.
// NULL when out of memory. `flow` answers the first request to send.
cc_flow_t *cc_flow_new(const char *user, const char *password, const uint8_t random[64]);
void cc_flow_free(cc_flow_t *f);

// The answer to `req`: its status, Location and body (NULL for none).
void cc_flow_answer(cc_flow_t *f, int status, const char *location, const char *body);
// No answer came. A code that wasn't checked yet can be tried again.
void cc_flow_lost(cc_flow_t *f);

// In CC_FLOW_CODE: go on with the person's code, or have it texted again.
void cc_flow_code(cc_flow_t *f, const char *code);
void cc_flow_text_again(cc_flow_t *f);

// The body that renews the tokens at CC_AUTH_TOKEN_URL; the caller wipes
// and frees it. `scope` is the one the last token answer gave.
char *cc_renew_body(const char *refresh_token, const char *scope);
// "scope" in a token answer; empty when there is none.
void cc_scope_parse(const char *json, char out[CC_SCOPE_LEN]);

// Exposed for the tests.
char *cc_hidden_form(const char *html);                            // every hidden input, as a form body
char *cc_page_setting(const char *html, const char *name);         // a string member of window.__g_config

#ifdef __cplusplus
}
#endif
