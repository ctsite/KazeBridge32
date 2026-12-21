// SPDX-License-Identifier: GPL-3.0-or-later
//
// hitachi_crypto.h on kb_crypto.h, which the firmware runs on mbedTLS and
// the host tests on a reference SHA-256 of their own.

#include "hitachi_crypto.h"

#include <string.h>

#include "kb_crypto.h"

void hi_sha256(const void *data, size_t len, uint8_t out[HI_SHA256_LEN])
{
    if (!kb_sha256(data, len, out)) {
        memset(out, 0, HI_SHA256_LEN);
    }
}

void hi_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len,
                    uint8_t out[HI_SHA256_LEN])
{
    if (!kb_hmac_sha256(key, key_len, msg, msg_len, out)) {
        memset(out, 0, HI_SHA256_LEN);
    }
}
