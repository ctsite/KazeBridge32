// SPDX-License-Identifier: GPL-3.0-or-later
//
// Walking through a service's web sign-in without a browser: PKCE, URLs,
// forms, cookies, what a page's HTML hands on, and the token endpoint's
// answer. For the integrations whose vendor signs people in on an OAuth 2
// page (MELCloud Home, Panasonic Comfort Cloud). No ESP-IDF headers, so it
// builds in the host tests.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KB_WA_PKCE_LEN 44 // 43 base64url characters and a NUL

// The PKCE verifier made from 32 random bytes, and its S256 challenge.
bool kb_wa_pkce(const uint8_t random[32], char verifier[KB_WA_PKCE_LEN], char challenge[KB_WA_PKCE_LEN]);

// 32 random bytes as base64url, for state and nonce.
bool kb_wa_random_token(const uint8_t random[32], char out[KB_WA_PKCE_LEN]);

// Append name=value to an application/x-www-form-urlencoded body (with a
// '&' unless it is the first), percent-encoding both. False when it
// doesn't fit; the body is then cut back to what it was.
bool kb_wa_form_add(char *body, size_t cap, const char *name, const char *value);

// Percent-encode into out; false when it doesn't fit.
bool kb_wa_url_encode(const char *in, char *out, size_t cap);

// "https://host[:port]" of an absolute URL, and the host alone (with the
// port) for cookies. False for a URL that isn't absolute http(s).
bool kb_wa_url_origin(const char *url, char *origin, size_t cap);
bool kb_wa_url_host(const char *url, char *host, size_t cap);

// A Location (absolute, "/path" or relative) against the URL it came
// from: a malloc'd absolute URL, or NULL.
char *kb_wa_url_resolve(const char *base, const char *ref);

// The value of query parameter `name` in a URL (percent-decoded).
bool kb_wa_url_param(const char *url, const char *name, char *out, size_t cap);

// Decode the HTML entities a page writes in attributes (&amp; &quot;
// &#39; &#x2F; …) in place.
void kb_wa_html_unescape(char *s);

// The value attribute of the <input> named `name`, unescaped.
bool kb_wa_html_input(const char *html, const char *name, char *out, size_t cap);

// The action attribute of the first <form> on the page, unescaped.
bool kb_wa_html_form_action(const char *html, char *out, size_t cap);

// Cookies, kept per host (with port), as a browser would for the sign-in's
// redirects. Path and Domain attributes are ignored: every cookie of a
// host goes back to it.
#define KB_WA_MAX_COOKIES 24
typedef struct {
    char *host;
    char *name;
    char *value;
} kb_wa_cookie_t;
typedef struct {
    kb_wa_cookie_t c[KB_WA_MAX_COOKIES];
    int n;
} kb_wa_jar_t;

// Take one Set-Cookie header value from `host`. A cookie that expires
// (Max-Age 0 or less, or an empty value) is removed.
bool kb_wa_jar_take(kb_wa_jar_t *jar, const char *host, const char *set_cookie);
// The Cookie header for `host`: malloc'd "a=1; b=2", or NULL when none.
char *kb_wa_jar_header(const kb_wa_jar_t *jar, const char *host);
void kb_wa_jar_clear(kb_wa_jar_t *jar);

// A token endpoint's answer. Strings are malloc'd (the caller frees them).
typedef struct {
    char *access;
    char *refresh;
    int expires_in; // seconds, 0 when not stated
    char error[48]; // "invalid_grant" and the like, when refused
} kb_wa_tokens_t;

bool kb_wa_tokens_parse(const char *json, kb_wa_tokens_t *t);
void kb_wa_tokens_free(kb_wa_tokens_t *t);

#ifdef __cplusplus
}
#endif
