// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_aes_cbc for the host tests, on the AES that ESP-IDF's mbedTLS builds
// in (TF-PSA-Crypto's own implementation, behind its private header); the
// firmware reaches the same code, or the chip's AES, through PSA Crypto.

#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include "mbedtls/private/aes.h"

#include <string.h>

#include "kb_crypto.h"

bool kb_aes_cbc(bool encrypt, const uint8_t *key, size_t key_len, const uint8_t iv[16], const uint8_t *in,
                size_t len, uint8_t *out)
{
    if (len % 16 || (key_len != 16 && key_len != 24 && key_len != 32)) {
        return false;
    }
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    uint8_t chain[16];
    memcpy(chain, iv, 16);
    int rc = encrypt ? mbedtls_aes_setkey_enc(&aes, key, (unsigned)key_len * 8)
                     : mbedtls_aes_setkey_dec(&aes, key, (unsigned)key_len * 8);
    if (!rc) {
        rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, len, chain, in, out);
    }
    mbedtls_aes_free(&aes);
    return rc == 0;
}
