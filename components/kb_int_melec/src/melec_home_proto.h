// SPDX-License-Identifier: GPL-3.0-or-later
//
// MELCloud Home, Mitsubishi Electric's cloud for the MELCloud Home app:
// the pieces of its sign-in (PKCE, URLs, forms, cookies, the pages it
// walks through), its account context and commands, and the mapping to
// kb_core's climate kind. No ESP-IDF headers, so it builds in the host
// tests. Spec: docs/mitsubishi-electric-protocols.md, Part 2.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "kb_kinds.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MH_PROTOCOL "MELCloud Home"

// ---- Sign-in pieces -------------------------------------------------------------

#define MH_PKCE_LEN 44 // 43 base64url characters and a NUL

// The PKCE verifier made from 32 random bytes, and its S256 challenge.
bool mh_pkce(const uint8_t random[32], char verifier[MH_PKCE_LEN], char challenge[MH_PKCE_LEN]);

// 32 random bytes as base64url, for state and nonce.
bool mh_random_token(const uint8_t random[32], char out[MH_PKCE_LEN]);

// Append name=value to an application/x-www-form-urlencoded body (with a
// '&' unless it is the first), percent-encoding both. False when it
// doesn't fit; the body is then cut back to what it was.
bool mh_form_add(char *body, size_t cap, const char *name, const char *value);

// Percent-encode into out; false when it doesn't fit.
bool mh_url_encode(const char *in, char *out, size_t cap);

// "https://host[:port]" of an absolute URL, and the host alone (with the
// port) for cookies. False for a URL that isn't absolute http(s).
bool mh_url_origin(const char *url, char *origin, size_t cap);
bool mh_url_host(const char *url, char *host, size_t cap);

// A Location (absolute, "/path" or relative) against the URL it came
// from: a malloc'd absolute URL, or NULL.
char *mh_url_resolve(const char *base, const char *ref);

// The value of query parameter `name` in a URL (percent-decoded).
bool mh_url_param(const char *url, const char *name, char *out, size_t cap);

// Decode the HTML entities a page writes in attributes (&amp; &quot;
// &#39; &#x2F; …) in place.
void mh_html_unescape(char *s);

// The value attribute of the <input> named `name`, unescaped.
bool mh_html_input(const char *html, const char *name, char *out, size_t cap);

// The action attribute of the first <form> on the page, unescaped.
bool mh_html_form_action(const char *html, char *out, size_t cap);

// Cookies, kept per host (with port), as a browser would for the sign-in's
// redirects. Path and Domain attributes are ignored: every cookie of a
// host goes back to it.
#define MH_MAX_COOKIES 24
typedef struct {
    char *host;
    char *name;
    char *value;
} mh_cookie_t;
typedef struct {
    mh_cookie_t c[MH_MAX_COOKIES];
    int n;
} mh_jar_t;

// Take one Set-Cookie header value from `host`. A cookie that expires
// (Max-Age 0 or less, or an empty value) is removed.
bool mh_jar_take(mh_jar_t *jar, const char *host, const char *set_cookie);
// The Cookie header for `host`: malloc'd "a=1; b=2", or NULL when none.
char *mh_jar_header(const mh_jar_t *jar, const char *host);
void mh_jar_clear(mh_jar_t *jar);

// A token endpoint's answer. Strings are malloc'd (the caller frees them).
typedef struct {
    char *access;
    char *refresh;
    int expires_in; // seconds, 0 when not stated
    char error[48]; // "invalid_grant" and the like, when refused
} mh_tokens_t;

bool mh_tokens_parse(const char *json, mh_tokens_t *t);
void mh_tokens_free(mh_tokens_t *t);

// ---- The account context -----------------------------------------------------

#define MH_UNIT_ID_LEN 40
#define MH_MAC_LEN 13

// The cloud's modes, in the order of its digits (1 Heat … 5 Automatic).
typedef enum { MH_MODE_NONE = 0, MH_MODE_HEAT, MH_MODE_DRY, MH_MODE_COOL, MH_MODE_FAN, MH_MODE_AUTO } mh_mode_t;

#define MH_VANE_SWING 7 // vertical and horizontal; a vertical 6 reads as swing too

// One unit of the account: an air conditioner (air to air), or a heat pump
// (air to water), which is listed but not supported.
typedef struct {
    char id[MH_UNIT_ID_LEN];      // a UUID
    char mac[MH_MAC_LEN];         // the interface's MAC, 12 lowercase hex digits, or "" when the
                                  // identifier isn't one
    char name[64];
    bool atw;
    bool connected;

    bool have;                    // settings read
    bool power;
    mh_mode_t mode;
    float set_temp;               // NAN when absent
    float room_temp;
    int fan;                      // 0 auto, 1..5, -1 unknown
    int vane_v;                   // 0 auto, 1..5, 7 swing, -1 unknown
    int vane_h;                   // 0 auto, 1 left … 5 right, 7 swing, -1 unknown
    bool standby;
    bool in_error;
    char error_code[12];

    bool caps_known;
    bool heat, cool, dry, automatic, fan_auto, swing, air_dir, wide, half, energy_meter, multi_split;
    int fan_speeds;               // 1..5
    float cool_min, cool_max, heat_min, heat_max, auto_min, auto_max;
} mh_ata_t;

// Read /context: the air conditioners and heat pumps of the account's own
// and shared buildings, each once, at most `max`. Returns how many, or -1
// when it isn't a context.
int mh_context_parse(const char *json, mh_ata_t *units, int max);

// Fill kb_core's state and capabilities. `wide`: the unit has shown a
// horizontal vane position, so its left/right swing is offered. The fan
// speeds map as on the local interface: five are quiet and four levels.
void mh_to_kb(const mh_ata_t *u, bool wide, kb_state_t *state, kb_caps_t *caps);

// Commands. A change becomes up to two request bodies (one vane axis per
// request: both at once are ignored); `body[i]` are malloc'd JSON, NULL
// when unused. `pending_mode`: a mode asked for while the unit is off,
// which goes out with the next power-on (an off unit refuses a mode alone);
// updated in place. `last_vane` and `last_hvane`: where a stopped swing
// goes back to. `after` gets the unit as the command leaves it. Returns
// the KB_CHG_* bits it encodes, 0 when nothing is sent.
uint32_t mh_command(const mh_ata_t *cur, const kb_change_t *chg, mh_mode_t *pending_mode, int last_vane,
                    int last_hvane, char *body[2], mh_ata_t *after);

// Lay what a command asked for (`mask` of KB_CHG_* bits, values in `sent`)
// over a context that may not show it yet.
void mh_overlay(mh_ata_t *u, const mh_ata_t *sent, uint32_t mask);

// ---- Energy -----------------------------------------------------------------------

// The query of the hourly energy since `from` (Unix seconds, floored to the
// hour here) until `to`, both in UTC, as "from=…&to=…&interval=Hour&measure=…".
bool mh_energy_query(long long from, long long to, char *out, size_t cap);

// The sum of the hourly buckets in an energy answer, Wh; buckets of 100 kWh
// or more are skipped (a counter wrap the service sometimes reports).
// False when it isn't an energy answer.
bool mh_energy_sum(const char *json, double *wh);

#ifdef __cplusplus
}
#endif
