// SPDX-License-Identifier: GPL-3.0-or-later
//
// In-place JSON scanner. It skips values by counting brackets outside
// strings, without recursion, so a deep reply costs no stack.

#include "daikin_json.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
        p++;
    }
    return p;
}

// p at the opening quote; returns the position after the closing one.
static const char *skip_str(const char *p, const char *e)
{
    p++;
    while (p < e) {
        if (*p == '\\') {
            p += 2;
            continue;
        }
        if (*p == '"') {
            return p + 1;
        }
        p++;
    }
    return NULL;
}

static const char *skip_val(const char *p, const char *e)
{
    if (p >= e) {
        return NULL;
    }
    if (*p == '"') {
        return skip_str(p, e);
    }
    if (*p == '{' || *p == '[') {
        int depth = 0;
        while (p < e) {
            char c = *p;
            if (c == '"') {
                p = skip_str(p, e);
                if (!p) {
                    return NULL;
                }
                continue;
            }
            if (c == '{' || c == '[') {
                depth++;
            } else if (c == '}' || c == ']') {
                if (--depth == 0) {
                    return p + 1;
                }
            }
            p++;
        }
        return NULL;
    }
    const char *s = p;
    while (p < e && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        p++;
    }
    return p > s ? p : NULL;
}

bool dj_root(const char *s, size_t n, dj_t *out)
{
    if (!s) {
        return false;
    }
    const char *e = s + n;
    const char *p = skip_ws(s, e);
    const char *end = skip_val(p, e);
    if (!end) {
        return false;
    }
    out->p = p;
    out->n = (size_t)(end - p);
    return true;
}

bool dj_is_obj(dj_t v)
{
    return v.p && v.n >= 2 && v.p[0] == '{';
}

bool dj_is_arr(dj_t v)
{
    return v.p && v.n >= 2 && v.p[0] == '[';
}

bool dj_is_str(dj_t v)
{
    return v.p && v.n >= 2 && v.p[0] == '"';
}

bool dj_get(dj_t obj, const char *key, dj_t *out)
{
    if (!dj_is_obj(obj) || !key) {
        return false;
    }
    size_t klen = strlen(key);
    const char *e = obj.p + obj.n;
    const char *p = obj.p + 1;
    for (;;) {
        p = skip_ws(p, e);
        if (p >= e || *p != '"') {
            return false;
        }
        const char *ks = p + 1;
        const char *ke = skip_str(p, e);
        if (!ke) {
            return false;
        }
        p = skip_ws(ke, e);
        if (p >= e || *p != ':') {
            return false;
        }
        p = skip_ws(p + 1, e);
        const char *ve = skip_val(p, e);
        if (!ve) {
            return false;
        }
        if ((size_t)(ke - 1 - ks) == klen && memcmp(ks, key, klen) == 0) {
            out->p = p;
            out->n = (size_t)(ve - p);
            return true;
        }
        p = skip_ws(ve, e);
        if (p >= e || *p != ',') {
            return false;
        }
        p++;
    }
}

bool dj_next(dj_t arr, dj_t *it)
{
    if (!dj_is_arr(arr)) {
        return false;
    }
    const char *e = arr.p + arr.n;
    const char *p;
    if (!it->p) {
        p = skip_ws(arr.p + 1, e);
    } else {
        p = skip_ws(it->p + it->n, e);
        if (p >= e || *p != ',') {
            return false;
        }
        p = skip_ws(p + 1, e);
    }
    if (p >= e || *p == ']') {
        return false;
    }
    const char *ve = skip_val(p, e);
    if (!ve) {
        return false;
    }
    it->p = p;
    it->n = (size_t)(ve - p);
    return true;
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

static bool hex4(const char *p, const char *e, uint32_t *out)
{
    if (e - p < 4) {
        return false;
    }
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(p[i]);
        if (h < 0) {
            return false;
        }
        v = (v << 4) | (uint32_t)h;
    }
    *out = v;
    return true;
}

size_t dj_str(dj_t v, char *out, size_t cap)
{
    if (!dj_is_str(v)) {
        if (cap) {
            out[0] = '\0';
        }
        return (size_t)-1;
    }
    const char *p = v.p + 1;
    const char *e = v.p + v.n - 1; // the closing quote
    size_t n = 0;       // decoded length so far
    size_t written = 0; // what fits in out, ending at a character boundary
    bool cut = cap == 0;
    while (p < e) {
        char buf[4];
        size_t len = 1;
        char c = *p++;
        if (c != '\\') {
            buf[0] = c;
        } else if (p < e) {
            char x = *p++;
            uint32_t cp;
            switch (x) {
            case 'b': cp = '\b'; break;
            case 'f': cp = '\f'; break;
            case 'n': cp = '\n'; break;
            case 'r': cp = '\r'; break;
            case 't': cp = '\t'; break;
            case 'u':
                if (!hex4(p, e, &cp)) {
                    cp = '?';
                    break;
                }
                p += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo;
                    if (hex4(p + 2, e, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    }
                }
                if (cp >= 0xD800 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                break;
            default: cp = (unsigned char)x; break;
            }
            if (cp < 0x80) {
                buf[0] = (char)cp;
            } else if (cp < 0x800) {
                buf[0] = (char)(0xC0 | (cp >> 6));
                buf[1] = (char)(0x80 | (cp & 0x3F));
                len = 2;
            } else if (cp < 0x10000) {
                buf[0] = (char)(0xE0 | (cp >> 12));
                buf[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
                buf[2] = (char)(0x80 | (cp & 0x3F));
                len = 3;
            } else {
                buf[0] = (char)(0xF0 | (cp >> 18));
                buf[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
                buf[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
                buf[3] = (char)(0x80 | (cp & 0x3F));
                len = 4;
            }
        } else {
            break;
        }
        if (!cut && n + len < cap) {
            memcpy(out + n, buf, len);
        } else {
            cut = true;
        }
        n += len;
        // Raw multi-byte characters arrive one byte at a time: the text
        // only ends at a boundary when the next byte starts a character.
        if (!cut && !(p < e && ((unsigned char)*p & 0xC0) == 0x80)) {
            written = n;
        }
    }
    if (cap) {
        out[written] = '\0';
    }
    return n;
}

bool dj_str_eq(dj_t v, const char *s)
{
    if (!dj_is_str(v) || !s) {
        return false;
    }
    size_t slen = strlen(s);
    if (!memchr(v.p, '\\', v.n)) {
        return v.n - 2 == slen && memcmp(v.p + 1, s, slen) == 0;
    }
    char buf[96];
    size_t n = dj_str(v, buf, sizeof(buf));
    return n == slen && n < sizeof(buf) && memcmp(buf, s, n) == 0;
}

bool dj_long(dj_t v, long *out)
{
    if (!v.p || v.n == 0 || v.n > 20) {
        return false;
    }
    char buf[24];
    memcpy(buf, v.p, v.n);
    buf[v.n] = '\0';
    char *end;
    long x = strtol(buf, &end, 10);
    if (end == buf || *end != '\0') {
        return false;
    }
    *out = x;
    return true;
}
