// SPDX-License-Identifier: GPL-3.0-or-later
//
// key=value replies (basic_info, control_info, SkyFi), URL encoding and
// UTF-8 helpers. Plain C, no ESP-IDF headers: host-tested.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DK_KV_MAX 96

// Pointers into the body passed to dk_kv_parse(), which must outlive it.
typedef struct {
    int n;
    const char *key[DK_KV_MAX];
    const char *val[DK_KV_MAX];
} dk_kv_t;

// Parse `body` in place (separators become NULs). Pairs are separated by
// `sep`: ',' for the BRP069 family, '&' for SkyFi. Keys are word characters;
// a segment without a key belongs to the previous value, so a value may
// contain the separator. Trailing whitespace is dropped.
void dk_kv_parse(char *body, char sep, dk_kv_t *kv);

// The value of `key` (the last one when repeated), or NULL.
const char *dk_kv_get(const dk_kv_t *kv, const char *key);

// The value as a number, like JavaScript's parseFloat: a numeric prefix is
// enough, while "-", "--", "M" and "" are not numbers.
bool dk_kv_num(const dk_kv_t *kv, const char *key, float *out);
bool dk_parse_num(const char *s, float *out);

// Whether a value equals `s`; false when the key is absent.
bool dk_kv_is(const dk_kv_t *kv, const char *key, const char *s);

// Percent-decode `in` (like decodeURIComponent: '+' stays '+'). Returns
// false when an escape is malformed or the result is not UTF-8; `out` then
// holds `in` unchanged. The result is cut at a character boundary to fit.
bool dk_url_decode(const char *in, char *out, size_t cap);

// Append `s` percent-encoded like encodeURIComponent. False when it does
// not fit (out is then left terminated at its old length).
bool dk_url_encode_append(char *out, size_t cap, const char *s);

// Append `key=<encoded value>`, with '&' before it unless out is empty.
bool dk_query_append(char *out, size_t cap, const char *key, const char *value);

// Whether s[0..n) is valid UTF-8.
bool dk_utf8_valid(const char *s, size_t n);

// Copy `src` into `dst` (capacity `cap`), cut at a UTF-8 character boundary.
void dk_utf8_copy(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
