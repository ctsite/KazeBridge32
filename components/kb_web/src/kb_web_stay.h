// SPDX-License-Identifier: GPL-3.0-or-later
//
// Devices that stay signed in: what the "admin" document keeps of them.
// No ESP-IDF headers here, so the host tests build it.
//
//   "stay": {"of": "<the password's salt>", "h": ["<SHA-256 of a cookie>", …]}
//
// The entries count only while "of" is the salt of the password in the
// same document. Every new password has a new salt, so they end with it
// even where a version that doesn't know them changed it: such a version
// keeps the key, as it keeps every key it doesn't know.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STAY_MAX 8

typedef struct {
    int n;
    uint8_t h[STAY_MAX][32];
} stay_t;

// The entries that count; none without a password.
void stay_read(const cJSON *admin, stay_t *out);

bool stay_has(const stay_t *s, const uint8_t h[32]);

// Adds an entry as the newest; the oldest makes room for a ninth. False
// without a password or without memory.
bool stay_add(cJSON *admin, const uint8_t h[32]);

// Whether the entry was there.
bool stay_drop(cJSON *admin, const uint8_t h[32]);

// Whether there was anything to remove.
bool stay_clear(cJSON *admin);

#ifdef __cplusplus
}
#endif
