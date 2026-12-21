// SPDX-License-Identifier: GPL-3.0-or-later
//
// The plain C half of kb_crypto.h: base64, and PBKDF2 over the keyed HMAC,
// built for the firmware and for the host tests alike.

#include "kb_crypto.h"

#include <string.h>

bool kb_hmac_sha256(const uint8_t *key, size_t key_len, const void *msg, size_t len, uint8_t out[KB_SHA256_LEN])
{
    kb_hmac_t *h = kb_hmac_sha256_new(key, key_len);
    bool ok = kb_hmac_sha256_run(h, msg, len, out);
    kb_hmac_sha256_free(h);
    return ok;
}

bool kb_pbkdf2_sha256(const void *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                      uint32_t iterations, uint8_t *out, size_t out_len)
{
    uint8_t block[64 + 4], u[KB_SHA256_LEN], t[KB_SHA256_LEN];
    if (!iterations || salt_len > 64) {
        return false;
    }
    kb_hmac_t *h = kb_hmac_sha256_new((const uint8_t *)password, password_len);
    bool ok = h != NULL;
    memcpy(block, salt, salt_len);
    for (uint32_t i = 1; ok && out_len; i++) {
        // T_i = U_1 ^ ... ^ U_c, U_1 = PRF(P, S || INT(i)), U_j = PRF(P, U_j-1)
        block[salt_len] = (uint8_t)(i >> 24);
        block[salt_len + 1] = (uint8_t)(i >> 16);
        block[salt_len + 2] = (uint8_t)(i >> 8);
        block[salt_len + 3] = (uint8_t)i;
        ok = kb_hmac_sha256_run(h, block, salt_len + 4, u);
        memcpy(t, u, sizeof(t));
        for (uint32_t j = 1; ok && j < iterations; j++) {
            uint8_t prev[KB_SHA256_LEN];
            memcpy(prev, u, sizeof(prev));
            ok = kb_hmac_sha256_run(h, prev, sizeof(prev), u);
            for (size_t k = 0; k < sizeof(t); k++) {
                t[k] ^= u[k];
            }
        }
        size_t take = out_len < sizeof(t) ? out_len : sizeof(t);
        memcpy(out, t, take);
        out += take;
        out_len -= take;
    }
    kb_hmac_sha256_free(h);
    memset(u, 0, sizeof(u));
    memset(t, 0, sizeof(t));
    return ok;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t kb_base64_len(size_t len)
{
    return (len + 2) / 3 * 4;
}

bool kb_base64_encode(char *out, size_t cap, const void *in, size_t len)
{
    if (cap < kb_base64_len(len) + 1) {
        return false;
    }
    const uint8_t *p = in;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < len) {
            v |= (uint32_t)p[i + 1] << 8;
        }
        if (i + 2 < len) {
            v |= p[i + 2];
        }
        *out++ = B64[v >> 18 & 63];
        *out++ = B64[v >> 12 & 63];
        *out++ = i + 1 < len ? B64[v >> 6 & 63] : '=';
        *out++ = i + 2 < len ? B64[v & 63] : '=';
    }
    *out = '\0';
    return true;
}

static int b64_value(char c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a' + 26;
    }
    if (c >= '0' && c <= '9') {
        return c - '0' + 52;
    }
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

bool kb_base64_decode(uint8_t *out, size_t cap, size_t *out_len, const char *in, size_t len)
{
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0, chars = 0, pad = 0;
    for (size_t i = 0; i < len; i++) {
        char c = in[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            continue;
        }
        chars++;
        if (c == '=') {
            pad++;
            continue;
        }
        int v = b64_value(c);
        if (v < 0 || pad) {
            return false;
        }
        acc = (acc << 6 | (uint32_t)v) & 0xffffff;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) {
                return false;
            }
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    if (chars % 4 || pad > 2) {
        return false;
    }
    *out_len = n;
    return true;
}
