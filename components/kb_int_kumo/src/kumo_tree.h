// SPDX-License-Identifier: GPL-3.0-or-later
//
// The reply to a v2 sign-in, read as it arrives: about 11 KB for each unit
// of the account, more than half of it schedules. Only the session's token
// and the units are kept. No ESP-IDF headers.

#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "kumo_proto.h"

#define KM_TREE_TOKEN_LEN 1024
#define KM_TREE_MAX_BYTES (1024 * 1024)

typedef struct km_tree km_tree_t;

// `max_units` is the most kept; more are counted (km_tree_left_out).
km_tree_t *km_tree_new(int max_units);
void km_tree_feed(km_tree_t *t, const char *data, size_t len);
// Wipes what it held: it carries passwords.
void km_tree_free(km_tree_t *t);

// Whether the whole reply came and was a list, as a sign-in's is. The units
// below count only then: one cut off could lack some without a sign.
bool km_tree_whole(const km_tree_t *t);
const char *km_tree_token(const km_tree_t *t);
int km_tree_units(const km_tree_t *t, const km_rec_t **units);
int km_tree_left_out(const km_tree_t *t);
size_t km_tree_bytes(const km_tree_t *t);
// The units, malloc'd, taken out of the tree.
km_rec_t *km_tree_take(km_tree_t *t, int *n);

// What a sign-in's answer means: refusals are HTTP 401 or 403, or HTTP 200
// with `null`.
km_sign_t km_tree_verdict(int http, const km_tree_t *t);
