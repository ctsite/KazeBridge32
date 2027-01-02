// SPDX-License-Identifier: GPL-3.0-or-later
//
// kb_crypto.h's hashes and AES on ESP-IDF's mbedTLS (firmware only): the
// hashes through its message digest interface, HMAC and AES through PSA
// Crypto, since mbedTLS 4 keeps no public interface of its own for them.

#include "kb_crypto.h"

#include <stdlib.h>
#include <string.h>

#include "mbedtls/md.h"
#include "psa/crypto.h"

struct kb_hmac {
    psa_key_id_t key;
};

#define HMAC_ALG PSA_ALG_HMAC(PSA_ALG_SHA_256)

static bool digest(mbedtls_md_type_t type, const void *data, size_t len, uint8_t *out)
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(type);
    return info && mbedtls_md(info, (const unsigned char *)data, len, out) == 0;
}

bool kb_md5(const void *data, size_t len, uint8_t out[KB_MD5_LEN])
{
    return digest(MBEDTLS_MD_MD5, data, len, out);
}

bool kb_sha1(const void *data, size_t len, uint8_t out[KB_SHA1_LEN])
{
    return digest(MBEDTLS_MD_SHA1, data, len, out);
}

bool kb_sha256(const void *data, size_t len, uint8_t out[KB_SHA256_LEN])
{
    return digest(MBEDTLS_MD_SHA256, data, len, out);
}

kb_hmac_t *kb_hmac_sha256_new(const uint8_t *key, size_t key_len)
{
    kb_hmac_t *h = malloc(sizeof(*h));
    if (!h) {
        return NULL;
    }
    // A key longer than the block is hashed first, as HMAC asks; PSA takes
    // an empty key only as a key of zero bytes it refuses, so it gets one
    // zero byte, which HMAC pads to the same block.
    uint8_t zero = 0, hashed[KB_SHA256_LEN];
    if (key_len > 64) {
        if (!kb_sha256(key, key_len, hashed)) {
            free(h);
            return NULL;
        }
        key = hashed;
        key_len = sizeof(hashed);
    } else if (!key_len) {
        key = &zero;
        key_len = 1;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attr, HMAC_ALG);
    h->key = PSA_KEY_ID_NULL;
    if (psa_import_key(&attr, key, key_len, &h->key) != PSA_SUCCESS) {
        free(h);
        h = NULL;
    }
    memset(hashed, 0, sizeof(hashed));
    return h;
}

bool kb_hmac_sha256_run(kb_hmac_t *h, const void *msg, size_t len, uint8_t out[KB_SHA256_LEN])
{
    size_t n = 0;
    return h && psa_mac_compute(h->key, HMAC_ALG, msg, len, out, KB_SHA256_LEN, &n) == PSA_SUCCESS &&
           n == KB_SHA256_LEN;
}

void kb_hmac_sha256_free(kb_hmac_t *h)
{
    if (h) {
        psa_destroy_key(h->key);
        free(h);
    }
}

bool kb_aes_cbc(bool encrypt, const uint8_t *key, size_t key_len, const uint8_t iv[16], const uint8_t *in,
                size_t len, uint8_t *out)
{
    if (len % 16 || (key_len != 16 && key_len != 24 && key_len != 32)) {
        return false;
    }
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, key_len * 8);
    psa_set_key_usage_flags(&attr, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_CBC_NO_PADDING);
    psa_key_id_t id = PSA_KEY_ID_NULL;
    if (psa_import_key(&attr, key, key_len, &id) != PSA_SUCCESS) {
        return false;
    }
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    size_t n = 0, last = 0;
    psa_status_t s = encrypt ? psa_cipher_encrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING)
                             : psa_cipher_decrypt_setup(&op, id, PSA_ALG_CBC_NO_PADDING);
    if (s == PSA_SUCCESS) {
        s = psa_cipher_set_iv(&op, iv, 16);
    }
    if (s == PSA_SUCCESS) {
        s = psa_cipher_update(&op, in, len, out, len, &n);
    }
    if (s == PSA_SUCCESS) {
        s = psa_cipher_finish(&op, out + n, len - n, &last);
    }
    if (s != PSA_SUCCESS) {
        psa_cipher_abort(&op);
    }
    psa_destroy_key(id);
    return s == PSA_SUCCESS && n + last == len;
}
