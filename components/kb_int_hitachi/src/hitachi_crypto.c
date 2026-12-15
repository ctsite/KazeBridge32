// SPDX-License-Identifier: GPL-3.0-or-later
//
// hitachi_crypto.h backed by mbedTLS (firmware only).

#include "hitachi_crypto.h"

#include <string.h>

#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

void hi_sha256(const void *data, size_t len, uint8_t out[HI_SHA256_LEN])
{
    if (mbedtls_sha256((const unsigned char *)data, len, out, 0) != 0) {
        memset(out, 0, HI_SHA256_LEN);
    }
}

void hi_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t msg_len,
                    uint8_t out[HI_SHA256_LEN])
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md || mbedtls_md_hmac(md, key, key_len, (const unsigned char *)msg, msg_len, out) != 0) {
        memset(out, 0, HI_SHA256_LEN);
    }
}
