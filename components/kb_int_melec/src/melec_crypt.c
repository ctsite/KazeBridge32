// SPDX-License-Identifier: GPL-3.0-or-later

#include "melec_crypt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb_crypto.h"

const uint8_t MELEC_DEFAULT_KEY[MELEC_KEY_LEN] = {'u', 'n', 'r', 'e', 'g', 'i', 's', 't', 'e', 'r', 'e', 'd', 0, 0, 0, 0};

#define XML_HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?><ESV>"
#define XML_TAIL "</ESV>"

char *melec_wrap(const char *plain, const uint8_t key[MELEC_KEY_LEN], const uint8_t iv[16])
{
    size_t n = strlen(plain);
    size_t padded = (n / 16 + 1) * 16; // ISO/IEC 7816-4: 0x80, then zeros, always
    uint8_t *data = calloc(1, padded);
    uint8_t *buf = malloc(16 + padded); // IV, then the ciphertext
    if (!data || !buf) {
        free(data);
        free(buf);
        return NULL;
    }
    memcpy(buf, iv, 16);
    memcpy(data, plain, n);
    data[n] = 0x80;
    bool ok = kb_aes_cbc(true, key, MELEC_KEY_LEN, iv, data, padded, buf + 16);
    free(data);
    size_t raw = 16 + padded, b64_cap = kb_base64_len(raw) + 1;
    char *out = ok ? malloc(sizeof(XML_HEAD) - 1 + b64_cap + sizeof(XML_TAIL)) : NULL;
    if (out) {
        memcpy(out, XML_HEAD, sizeof(XML_HEAD) - 1);
        char *b = out + sizeof(XML_HEAD) - 1;
        if (!kb_base64_encode(b, b64_cap, buf, raw)) {
            free(out);
            out = NULL;
        } else {
            memcpy(b + b64_cap - 1, XML_TAIL, sizeof(XML_TAIL));
        }
    }
    free(buf);
    return out;
}

char *melec_unwrap(const char *body, const uint8_t key[MELEC_KEY_LEN])
{
    const char *a = body ? strstr(body, "<ESV>") : NULL;
    const char *b = a ? strstr(a, XML_TAIL) : NULL;
    if (!a || !b) {
        return NULL;
    }
    a += 5;
    size_t b64_len = (size_t)(b - a), cap = b64_len / 4 * 3 + 3, raw = 0;
    uint8_t *buf = malloc(cap + 1);
    if (!buf) {
        return NULL;
    }
    if (!kb_base64_decode(buf, cap, &raw, a, b64_len) || raw < 32 || (raw - 16) % 16) {
        free(buf);
        return NULL;
    }
    size_t n = raw - 16;
    uint8_t iv[16];
    memcpy(iv, buf, 16);
    uint8_t *plain = malloc(n + 1);
    bool ok = plain && kb_aes_cbc(false, key, MELEC_KEY_LEN, iv, buf + 16, n, plain);
    free(buf);
    buf = plain;
    if (!ok) {
        free(buf);
        return NULL;
    }
    // A status ends at </LSV>, whatever follows it (one client allows for
    // stray bytes there). Otherwise drop the padding: ISO/IEC 7816-4, or zeros alone.
    size_t end = 0;
    for (size_t i = 0; i + 6 <= n && !end; i++) {
        if (!memcmp(buf + i, "</LSV>", 6)) {
            end = i + 6;
        }
    }
    if (end) {
        n = end;
    } else {
        while (n && buf[n - 1] == 0) {
            n--;
        }
        if (n && buf[n - 1] == 0x80) {
            n--;
        }
    }
    buf[n] = '\0';
    // Text, or a wrong key: a reply starts with a tag.
    if (n == 0 || buf[0] != '<' || strlen((char *)buf) != n) {
        free(buf);
        return NULL;
    }
    return (char *)buf;
}
