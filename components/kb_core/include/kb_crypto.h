// SPDX-License-Identifier: GPL-3.0-or-later
//
// The few cryptographic functions the integrations and the web UI share.
// The firmware runs the hashes and AES on ESP-IDF's mbedTLS (kb_crypto.c);
// base64 and PBKDF2 are plain C (kb_crypto_util.c), so the host tests run
// them as the firmware does, over a reference SHA-256 of their own.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KB_MD5_LEN 16
#define KB_SHA1_LEN 20
#define KB_SHA256_LEN 32

bool kb_md5(const void *data, size_t len, uint8_t out[KB_MD5_LEN]);
// For services that sign their requests with it; never for a secret.
bool kb_sha1(const void *data, size_t len, uint8_t out[KB_SHA1_LEN]);
bool kb_sha256(const void *data, size_t len, uint8_t out[KB_SHA256_LEN]);

// HMAC-SHA256 with a key set once, for many messages (PBKDF2).
typedef struct kb_hmac kb_hmac_t;
kb_hmac_t *kb_hmac_sha256_new(const uint8_t *key, size_t key_len);
bool kb_hmac_sha256_run(kb_hmac_t *h, const void *msg, size_t len, uint8_t out[KB_SHA256_LEN]);
void kb_hmac_sha256_free(kb_hmac_t *h);

// One message.
bool kb_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t len, uint8_t out[KB_SHA256_LEN]);

// PBKDF2-HMAC-SHA256 (RFC 8018), the salt at most 64 bytes.
bool kb_pbkdf2_sha256(const void *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                      uint32_t iterations, uint8_t *out, size_t out_len);

// AES-CBC without padding: `len` a multiple of 16, a key of 16, 24 or 32
// bytes. `out` holds `len` bytes and must not overlap `in`.
bool kb_aes_cbc(bool encrypt, const uint8_t *key, size_t key_len, const uint8_t iv[16], const uint8_t *in,
                size_t len, uint8_t *out);

// Base64 (RFC 4648, padded). The text's length for `len` bytes, not
// counting the NUL encode writes after it.
size_t kb_base64_len(size_t len);
bool kb_base64_encode(char *out, size_t cap, const void *in, size_t len);
// Spaces and line breaks are skipped; false for any other character not of
// the alphabet, or when `cap` is too small.
bool kb_base64_decode(uint8_t *out, size_t cap, size_t *out_len, const char *in, size_t len);

#ifdef __cplusplus
}
#endif
