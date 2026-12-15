// SPDX-License-Identifier: GPL-3.0-or-later
//
// A read-only JSON scanner that works in place on a reply buffer and
// allocates nothing. dsiot replies are several KB of small nested objects;
// a cJSON tree of one takes several times its size in heap, which a
// classic ESP32 does not have to spare. Plain C, host-tested.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// The text of one JSON value: p points at its first character.
typedef struct {
    const char *p;
    size_t n;
} dj_t;

// The first value in s[0..n). False when there is none or it is cut off.
bool dj_root(const char *s, size_t n, dj_t *out);

// The member `key` of an object.
bool dj_get(dj_t obj, const char *key, dj_t *out);

// Iterate an array: start with it->p == NULL; each call moves to the next
// element and returns false after the last.
bool dj_next(dj_t arr, dj_t *it);

bool dj_is_obj(dj_t v);
bool dj_is_arr(dj_t v);
bool dj_is_str(dj_t v);

// Decode a string value into out (cut at a UTF-8 boundary to fit) and
// return its full decoded length, or (size_t)-1 when v is not a string.
size_t dj_str(dj_t v, char *out, size_t cap);

// Whether a string value equals s.
bool dj_str_eq(dj_t v, const char *s);

// An integer number value.
bool dj_long(dj_t v, long *out);

#ifdef __cplusplus
}
#endif
