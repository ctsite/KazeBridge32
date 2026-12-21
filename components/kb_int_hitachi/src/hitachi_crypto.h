// SPDX-License-Identifier: GPL-3.0-or-later
//
// The two hash functions the Hitachi integration signs with, on
// kb_crypto.h (hitachi_crypto.c), so the signing code runs in the host
// tests too.

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HI_SHA256_LEN 32

void hi_sha256(const void *data, size_t len, uint8_t out[HI_SHA256_LEN]);
void hi_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len,
                    uint8_t out[HI_SHA256_LEN]);

#ifdef __cplusplus
}
#endif
