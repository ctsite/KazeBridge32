// SPDX-License-Identifier: GPL-3.0-or-later
//
// key=value replies, URL encoding and UTF-8 helpers.

#include "daikin_kv.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool is_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

void dk_kv_parse(char *body, char sep, dk_kv_t *kv)
{
    kv->n = 0;
    if (!body) {
        return;
    }
    size_t len = strlen(body);
    while (len > 0 && (body[len - 1] == '\r' || body[len - 1] == '\n' || body[len - 1] == ' ' ||
                       body[len - 1] == '\t')) {
        body[--len] = '\0';
    }
    char *p = body;
    while (*p) {
        char *end = strchr(p, sep);
        if (!end) {
            end = p + strlen(p);
        }
        char *eq = memchr(p, '=', (size_t)(end - p));
        bool keyed = eq && eq > p;
        for (char *k = p; keyed && k < eq; k++) {
            keyed = is_word(*k);
        }
        bool last = *end == '\0';
        if (keyed && kv->n >= DK_KV_MAX) {
            // Full: the pairs after this are dropped, not run into the
            // last value.
            if (p > body && p[-1] == sep) {
                p[-1] = '\0';
            }
            break;
        }
        if (keyed) {
            // Ends the previous value at the separator before this pair.
            if (p > body && p[-1] == sep) {
                p[-1] = '\0';
            }
            *eq = '\0';
            kv->key[kv->n] = p;
            kv->val[kv->n] = eq + 1;
            kv->n++;
        }
        // A segment without a key stays part of the previous value,
        // separator included.
        if (last) {
            break;
        }
        p = end + 1;
    }
}

const char *dk_kv_get(const dk_kv_t *kv, const char *key)
{
    for (int i = kv->n - 1; i >= 0; i--) {
        if (strcmp(kv->key[i], key) == 0) {
            return kv->val[i];
        }
    }
    return NULL;
}

bool dk_parse_num(const char *s, float *out)
{
    if (!s) {
        return false;
    }
    while (*s == ' ') {
        s++;
    }
    const char *q = s;
    if (*q == '+' || *q == '-') {
        q++;
    }
    bool digit = false;
    while (*q >= '0' && *q <= '9') {
        q++;
        digit = true;
    }
    if (*q == '.') {
        q++;
        while (*q >= '0' && *q <= '9') {
            q++;
            digit = true;
        }
    }
    if (!digit) {
        return false;
    }
    *out = strtof(s, NULL);
    return true;
}

bool dk_kv_num(const dk_kv_t *kv, const char *key, float *out)
{
    return dk_parse_num(dk_kv_get(kv, key), out);
}

bool dk_kv_is(const dk_kv_t *kv, const char *key, const char *s)
{
    const char *v = dk_kv_get(kv, key);
    return v && strcmp(v, s) == 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool dk_utf8_valid(const char *s, size_t n)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < n) {
        unsigned char c = p[i];
        size_t extra;
        uint32_t cp;
        if (c < 0x80) {
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return false;
        }
        if (i + extra >= n) {
            return false;
        }
        for (size_t k = 1; k <= extra; k++) {
            if ((p[i + k] & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (p[i + k] & 0x3F);
        }
        // Overlong forms, surrogates and values past U+10FFFF.
        if ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

// Length of `s` cut to fit `cap - 1` bytes without splitting a character.
static size_t utf8_fit(const char *s, size_t len, size_t cap)
{
    if (cap == 0) {
        return 0;
    }
    if (len < cap) {
        return len;
    }
    size_t n = cap - 1;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) {
        n--;
    }
    return n;
}

void dk_utf8_copy(char *dst, size_t cap, const char *src)
{
    if (!cap) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = utf8_fit(src, strlen(src), cap);
    memmove(dst, src, n);
    dst[n] = '\0';
}

bool dk_url_decode(const char *in, char *out, size_t cap)
{
    if (!cap) {
        return false;
    }
    if (!in) {
        out[0] = '\0';
        return true;
    }
    // Decode into a scratch copy first, so a malformed input leaves the
    // raw text in `out`.
    size_t len = strlen(in);
    char *tmp = malloc(len + 1);
    if (!tmp) {
        dk_utf8_copy(out, cap, in);
        return false;
    }
    size_t n = 0;
    bool ok = true;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == '%') {
            if (i + 2 >= len) {
                ok = false;
                break;
            }
            int h = hexval(in[i + 1]);
            int l = hexval(in[i + 2]);
            if (h < 0 || l < 0) {
                ok = false;
                break;
            }
            tmp[n++] = (char)((h << 4) | l);
            i += 2;
        } else {
            tmp[n++] = in[i];
        }
    }
    if (ok) {
        ok = dk_utf8_valid(tmp, n);
    }
    if (ok) {
        tmp[n] = '\0';
        size_t m = utf8_fit(tmp, n, cap);
        memcpy(out, tmp, m);
        out[m] = '\0';
    } else {
        dk_utf8_copy(out, cap, in);
    }
    free(tmp);
    return ok;
}

static bool unreserved(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
           c == '.' || c == '!' || c == '~' || c == '*' || c == '\'' || c == '(' || c == ')';
}

bool dk_url_encode_append(char *out, size_t cap, const char *s)
{
    static const char HEX[] = "0123456789ABCDEF";
    size_t start = strlen(out);
    size_t n = start;
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        if (unreserved(*p)) {
            if (n + 1 >= cap) {
                out[start] = '\0';
                return false;
            }
            out[n++] = (char)*p;
        } else {
            if (n + 3 >= cap) {
                out[start] = '\0';
                return false;
            }
            out[n++] = '%';
            out[n++] = HEX[*p >> 4];
            out[n++] = HEX[*p & 0x0F];
        }
    }
    out[n] = '\0';
    return true;
}

bool dk_query_append(char *out, size_t cap, const char *key, const char *value)
{
    size_t start = strlen(out);
    size_t klen = strlen(key);
    size_t need = (start ? 1 : 0) + klen + 1;
    if (start + need >= cap) {
        return false;
    }
    size_t n = start;
    if (start) {
        out[n++] = '&';
    }
    memcpy(out + n, key, klen);
    n += klen;
    out[n++] = '=';
    out[n] = '\0';
    if (!dk_url_encode_append(out, cap, value)) {
        out[start] = '\0';
        return false;
    }
    return true;
}
