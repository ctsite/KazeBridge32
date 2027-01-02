// SPDX-License-Identifier: GPL-3.0-or-later
//
// See xm_proto.h and docs/mihome-protocols.md.

#include "xm_proto.h"

#include <ctype.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kb_crypto.h"

static const char *str_of(const cJSON *o, const char *name)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, name));
    return s && s[0] ? s : NULL;
}

static char *dup_of(const cJSON *o, const char *name)
{
    const char *s = str_of(o, name);
    return s ? strdup(s) : NULL;
}

static void wipe(char **s)
{
    if (*s) {
        memset(*s, 0, strlen(*s));
        free(*s);
        *s = NULL;
    }
}

// ---- On the local network --------------------------------------------------------

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

void xm_lan_hello(uint8_t out[XM_LAN_HEAD])
{
    memset(out, 0xff, XM_LAN_HEAD);
    out[0] = 0x21;
    out[1] = 0x31;
    out[2] = 0;
    out[3] = XM_LAN_HEAD;
}

bool xm_lan_head(const uint8_t *pkt, size_t len, xm_lan_head_t *out)
{
    if (len < XM_LAN_HEAD || pkt[0] != 0x21 || pkt[1] != 0x31 || (size_t)(pkt[2] << 8 | pkt[3]) != len) {
        return false;
    }
    out->did_high = get32(pkt + 4);
    out->did = get32(pkt + 8);
    out->stamp = get32(pkt + 12);
    return true;
}

// The key and the first block both come from the token.
static bool keys(const uint8_t token[XM_TOKEN_LEN], uint8_t key[16], uint8_t iv[16])
{
    uint8_t both[32];
    if (!kb_md5(token, XM_TOKEN_LEN, key)) {
        return false;
    }
    memcpy(both, key, 16);
    memcpy(both + 16, token, XM_TOKEN_LEN);
    return kb_md5(both, sizeof(both), iv);
}

// The checksum covers the head's first half, the token and the body.
static bool checksum(const uint8_t token[XM_TOKEN_LEN], const uint8_t *pkt, size_t len, uint8_t out[16])
{
    uint8_t *m = malloc(len);
    if (!m) {
        return false;
    }
    memcpy(m, pkt, 16);
    memcpy(m + 16, token, XM_TOKEN_LEN);
    memcpy(m + 32, pkt + XM_LAN_HEAD, len - XM_LAN_HEAD);
    bool ok = kb_md5(m, len, out);
    free(m);
    return ok;
}

size_t xm_lan_seal(const uint8_t token[XM_TOKEN_LEN], const xm_lan_head_t *head, const char *json, uint8_t *out,
                   size_t cap)
{
    size_t n = strlen(json) + 1;         // the devices expect the NUL
    size_t pad = 16 - n % 16, body = n + pad, len = XM_LAN_HEAD + body;
    if (len > cap || len > 0xffff) {
        return 0;
    }
    uint8_t key[16], iv[16];
    uint8_t *plain = malloc(body);
    bool ok = plain && keys(token, key, iv);
    if (ok) {
        memcpy(plain, json, n);
        memset(plain + n, (int)pad, pad);
        ok = kb_aes_cbc(true, key, sizeof(key), iv, plain, body, out + XM_LAN_HEAD);
    }
    free(plain);
    if (!ok) {
        return 0;
    }
    out[0] = 0x21;
    out[1] = 0x31;
    out[2] = (uint8_t)(len >> 8);
    out[3] = (uint8_t)len;
    put32(out + 4, head->did_high);
    put32(out + 8, head->did);
    put32(out + 12, head->stamp);
    return checksum(token, out, len, out + 16) ? len : 0;
}

char *xm_lan_open(const uint8_t token[XM_TOKEN_LEN], const uint8_t *pkt, size_t len)
{
    xm_lan_head_t head;
    size_t body = len - XM_LAN_HEAD;
    uint8_t sum[16], key[16], iv[16];
    if (!xm_lan_head(pkt, len, &head) || !body || body % 16 || !checksum(token, pkt, len, sum) ||
        memcmp(sum, pkt + 16, sizeof(sum)) || !keys(token, key, iv)) {
        return NULL;
    }
    char *out = malloc(body + 1);
    if (!out || !kb_aes_cbc(false, key, sizeof(key), iv, pkt + XM_LAN_HEAD, body, (uint8_t *)out)) {
        free(out);
        return NULL;
    }
    uint8_t pad = (uint8_t)out[body - 1];
    if (!pad || pad > 16) {
        free(out);
        return NULL;
    }
    out[body - pad] = '\0';              // some devices end with a NUL of their own before it
    return out;
}

static int nibble(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool xm_token_parse(const char *hex, uint8_t out[XM_TOKEN_LEN])
{
    if (!hex || strlen(hex) != 2 * XM_TOKEN_LEN) {
        return false;
    }
    for (int i = 0; i < XM_TOKEN_LEN; i++) {
        int h = nibble(hex[2 * i]), l = nibble(hex[2 * i + 1]);
        if (h < 0 || l < 0) {
            return false;
        }
        out[i] = (uint8_t)(h << 4 | l);
    }
    return true;
}

// ---- The account -------------------------------------------------------------------

cJSON *xm_account_json(const char *text)
{
    static const char MARK[] = "&&&START&&&";
    if (!text) {
        return NULL;
    }
    const char *at = strstr(text, MARK);
    cJSON *o = cJSON_Parse(at ? at + sizeof(MARK) - 1 : text);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return NULL;
    }
    return o;
}

static bool https(const char *s)
{
    return s && strncmp(s, "https://", 8) == 0;
}

bool xm_link_parse(const char *text, xm_link_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *o = xm_account_json(text);
    const cJSON *left = cJSON_GetObjectItemCaseSensitive(o, "timeout");
    if (https(str_of(o, "loginUrl")) && https(str_of(o, "lp"))) {
        out->page = dup_of(o, "loginUrl");
        out->poll = dup_of(o, "lp");
        out->valid_s = cJSON_IsNumber(left) && left->valueint >= 30 && left->valueint <= 3600 ? left->valueint : 300;
    }
    cJSON_Delete(o);
    if (!out->page || !out->poll) {
        xm_link_free(out);
        return false;
    }
    return true;
}

void xm_link_free(xm_link_t *l)
{
    wipe(&l->page);
    wipe(&l->poll);
}

bool xm_login_parse(const char *text, xm_login_t *out, int *code)
{
    memset(out, 0, sizeof(*out));
    cJSON *o = xm_account_json(text);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(o, "code"), *u = cJSON_GetObjectItemCaseSensitive(o, "userId");
    *code = cJSON_IsNumber(c) ? c->valueint : o ? 0 : -1;
    char n[24];
    xm_number_text(u, n, sizeof(n));
    out->user = n[0] ? strdup(n) : NULL;
    out->c_user = dup_of(o, "cUserId");
    out->pass_token = dup_of(o, "passToken");
    out->security = dup_of(o, "ssecurity");
    out->location = https(str_of(o, "location")) ? dup_of(o, "location") : NULL;
    // An answer that only leads back to the sign-in page also has a
    // location, with a code.
    bool ok = *code == 0 && out->location;
    for (cJSON *i = o ? o->child : NULL; i; i = i->next) {
        if (cJSON_IsString(i) && i->valuestring) {
            memset(i->valuestring, 0, strlen(i->valuestring));
        }
    }
    cJSON_Delete(o);
    if (!ok) {
        xm_login_free(out);
    }
    return ok;
}

void xm_login_free(xm_login_t *l)
{
    wipe(&l->user);
    wipe(&l->c_user);
    wipe(&l->pass_token);
    wipe(&l->security);
    wipe(&l->location);
}

char *xm_pragma_security(const char *value)
{
    cJSON *o = cJSON_Parse(value);
    char *s = dup_of(o, "ssecurity");
    cJSON_Delete(o);
    return s;
}

char *xm_url_join(const char *base, const char *location)
{
    if (https(location)) {
        return strdup(location);
    }
    if (!https(base) || location[0] != '/' || location[1] == '/') {
        return NULL;
    }
    size_t host = 8 + strcspn(base + 8, "/?#"), n = strlen(location);
    char *out = malloc(host + n + 1);
    if (out) {
        memcpy(out, base, host);
        memcpy(out + host, location, n + 1);
    }
    return out;
}

char *xm_url_skip(const char *url)
{
    static const char NAME[] = "skipUrl=";
    const char *q = strchr(url, '?');
    while (q && strncmp(q + 1, NAME, sizeof(NAME) - 1)) {
        q = strchr(q + 1, '&');
    }
    if (!q) {
        return NULL;
    }
    q += sizeof(NAME);
    char *s = strndup(q, strcspn(q, "&#"));
    size_t n = 0;
    for (const char *p = s; p && *p; p++) {
        int h = p[0] == '%' ? nibble(p[1]) : -1, l = h >= 0 ? nibble(p[2]) : -1;
        s[n++] = l >= 0 ? (char)(h << 4 | l) : *p;
        p += l >= 0 ? 2 : 0;
    }
    char *out = NULL;
    if (s) {
        s[n] = '\0';
        out = xm_url_join(url, s);
    }
    free(s);
    return out;
}

char *xm_cookie(const char *set_cookie, const char *name)
{
    size_t n = strlen(name);
    while (*set_cookie == ' ') {
        set_cookie++;
    }
    if (strncmp(set_cookie, name, n) || set_cookie[n] != '=') {
        return NULL;
    }
    const char *v = set_cookie + n + 1;
    size_t len = strcspn(v, ";");
    if (len >= 2 && v[0] == '"' && v[len - 1] == '"') {
        v++;
        len -= 2;
    }
    // "EXPIRED" is how the service takes one back.
    return len && !(len == 7 && !strncmp(v, "EXPIRED", 7)) ? strndup(v, len) : NULL;
}

// ---- Regions -----------------------------------------------------------------------

static const struct {
    char region[3];
    const char *server;
} SERVERS[] = {{"TW", "tw"}, {"CN", ""},   {"SG", "sg"}, {"EU", "de"},
               {"US", "us"}, {"IN", "i2"}, {"RU", "ru"}};

const char *xm_region_server(const char *region)
{
    for (size_t i = 0; region && i < sizeof(SERVERS) / sizeof(SERVERS[0]); i++) {
        if (!strcmp(region, SERVERS[i].region)) {
            return SERVERS[i].server;
        }
    }
    return NULL;
}

bool xm_region_base(const char *region, char *out, size_t cap)
{
    const char *s = xm_region_server(region);
    return s && snprintf(out, cap, "https://%s%sapi.io.mi.com/app", s, s[0] ? "." : "") < (int)cap;
}

// ---- Requests to the cloud ----------------------------------------------------------

void xm_rc4_init(xm_rc4_t *c, const uint8_t *key, size_t len)
{
    for (int i = 0; i < 256; i++) {
        c->s[i] = (uint8_t)i;
    }
    uint8_t j = 0;
    for (int i = 0; i < 256; i++) {
        j = (uint8_t)(j + c->s[i] + key[(size_t)i % len]);
        uint8_t t = c->s[i];
        c->s[i] = c->s[j];
        c->s[j] = t;
    }
    c->i = c->j = 0;
    uint8_t x = 0, y;
    for (int i = 0; i < 1024; i++) {
        xm_rc4_run(c, &x, &y, 1);
    }
}

void xm_rc4_run(xm_rc4_t *c, const uint8_t *in, uint8_t *out, size_t len)
{
    for (size_t k = 0; k < len; k++) {
        c->i++;
        c->j = (uint8_t)(c->j + c->s[c->i]);
        uint8_t t = c->s[c->i];
        c->s[c->i] = c->s[c->j];
        c->s[c->j] = t;
        out[k] = in[k] ^ c->s[(uint8_t)(c->s[c->i] + c->s[c->j])];
    }
}

static char *b64(const void *data, size_t len)
{
    size_t cap = kb_base64_len(len) + 1;
    char *s = malloc(cap);
    if (s && !kb_base64_encode(s, cap, data, len)) {
        free(s);
        s = NULL;
    }
    return s;
}

// base64(SHA-1("POST&path&name=value&...&key")), the fields as given.
static char *signature(const char *path, const char *const *names, char *const *values, int n, const char *key)
{
    size_t len = strlen(path) + strlen(key) + 8;
    for (int i = 0; i < n; i++) {
        len += strlen(names[i]) + strlen(values[i]) + 2;
    }
    char *m = malloc(len);
    if (!m) {
        return NULL;
    }
    int at = sprintf(m, "POST&%s", path);
    for (int i = 0; i < n; i++) {
        at += sprintf(m + at, "&%s=%s", names[i], values[i]);
    }
    at += sprintf(m + at, "&%s", key);
    uint8_t h[KB_SHA1_LEN];
    bool ok = kb_sha1(m, (size_t)at, h);
    free(m);
    return ok ? b64(h, sizeof(h)) : NULL;
}

static char *encrypted(const uint8_t key[XM_KEY_LEN], const char *text)
{
    size_t n = strlen(text);
    uint8_t *m = malloc(n ? n : 1);
    xm_rc4_t c;
    if (!m) {
        return NULL;
    }
    xm_rc4_init(&c, key, XM_KEY_LEN);
    xm_rc4_run(&c, (const uint8_t *)text, m, n);
    char *s = b64(m, n);
    free(m);
    return s;
}

// The form's escaping, for base64: letters and digits stay.
static size_t add_field(char *out, const char *name, const char *value, bool first)
{
    size_t at = (size_t)sprintf(out, "%s%s=", first ? "" : "&", name);
    for (const char *p = value; *p; p++) {
        if (isalnum((unsigned char)*p)) {
            out[at++] = *p;
        } else {
            at += (size_t)sprintf(out + at, "%%%02X", (unsigned char)*p);
        }
    }
    out[at] = '\0';
    return at;
}

char *xm_cloud_body(const char *path, const char *data, const char *security, const uint8_t random[8],
                    uint32_t minutes, uint8_t key[XM_KEY_LEN])
{
    uint8_t m[64 + 12], nonce[12];
    size_t sec = 0;
    if (!kb_base64_decode(m, 64, &sec, security, strlen(security)) || !sec) {
        return NULL;
    }
    memcpy(nonce, random, 8);
    put32(nonce + 8, minutes);
    memcpy(m + sec, nonce, sizeof(nonce));
    bool ok = kb_sha256(m, sec + sizeof(nonce), key);
    memset(m, 0, sizeof(m));
    if (!ok) {
        return NULL;
    }
    // The data is signed, then both are encrypted, and what goes out is
    // signed again.
    static const char *const NAMES[] = {"data", "rc4_hash__"};
    char *k = b64(key, XM_KEY_LEN), *plain[] = {(char *)(uintptr_t)data};
    char *hash = k ? signature(path, NAMES, plain, 1, k) : NULL;
    char *enc[] = {encrypted(key, data), hash ? encrypted(key, hash) : NULL};
    char *sig = k && enc[0] && enc[1] ? signature(path, NAMES, enc, 2, k) : NULL;
    char *n64 = b64(nonce, sizeof(nonce)), *out = NULL;
    if (sig && n64) {
        out = malloc(3 * (strlen(enc[0]) + strlen(enc[1]) + strlen(sig) + strlen(security) + strlen(n64)) + 64);
    }
    if (out) {
        size_t at = add_field(out, NAMES[0], enc[0], true);
        at += add_field(out + at, NAMES[1], enc[1], false);
        at += add_field(out + at, "signature", sig, false);
        at += add_field(out + at, "ssecurity", security, false);
        add_field(out + at, "_nonce", n64, false);
    }
    wipe(&k);
    free(hash);
    free(enc[0]);
    free(enc[1]);
    free(sig);
    free(n64);
    return out;
}

// ---- Answers ------------------------------------------------------------------------

#define ITEM_MAX 8192                    // one device; 1 to 2 KB is usual

struct xm_rx {
    xm_rc4_t rc4;
    int plain;                           // -1 until the first character: an error comes unencrypted
    uint32_t bits;
    int n_bits;
    // Where the JSON stands.
    const char *list;
    bool in_str, esc, in_list;
    uint8_t listed;                      // one bit for each of `list`, which comes once
    int depth, list_depth;
    char word[24];                       // the last string, for the key before an array
    size_t word_len;
    bool after_key;
    // The element being read, and everything that is none.
    char *item;
    size_t item_len;
    bool item_on, item_long;
    int item_depth;
    char *rest;
    size_t rest_len, rest_cap, rest_max;
    bool bad;
    int skipped;
    xm_item_cb cb;
    void *ctx;
};

xm_rx_t *xm_rx_new(const uint8_t key[XM_KEY_LEN], const char *list, size_t rest_max, xm_item_cb cb, void *ctx)
{
    xm_rx_t *rx = calloc(1, sizeof(*rx));
    if (!rx) {
        return NULL;
    }
    xm_rc4_init(&rx->rc4, key, XM_KEY_LEN);
    rx->plain = -1;
    rx->list = list;
    rx->rest_max = rest_max;
    rx->cb = cb;
    rx->ctx = ctx;
    if (list && !(rx->item = malloc(ITEM_MAX + 1))) {
        free(rx);
        return NULL;
    }
    return rx;
}

static void keep(xm_rx_t *rx, char c)
{
    if (rx->rest_len + 1 >= rx->rest_cap) {
        size_t cap = rx->rest_cap ? rx->rest_cap * 2 : 512;
        if (cap > rx->rest_max + 1) {
            cap = rx->rest_max + 1;
        }
        char *r = rx->rest_len + 1 < cap ? realloc(rx->rest, cap) : NULL;
        if (!r) {
            rx->bad = true;
            return;
        }
        rx->rest = r;
        rx->rest_cap = cap;
    }
    rx->rest[rx->rest_len++] = c;
}

static void item_end(xm_rx_t *rx)
{
    rx->item_on = false;
    rx->item[rx->item_len] = '\0';
    cJSON *o = rx->item_long ? NULL : cJSON_Parse(rx->item);
    if (o) {
        rx->cb(o, rx->ctx);
    } else {
        rx->skipped++;
    }
    cJSON_Delete(o);
    memset(rx->item, 0, rx->item_len);   // it held a device's token
}

// Whether the array that begins is one of those to cut out.
static bool is_list(xm_rx_t *rx)
{
    const char *l = rx->after_key ? rx->list : NULL;
    for (int i = 0; l && i < 8; i++) {
        size_t n = strcspn(l, ",");
        if (n == rx->word_len && !memcmp(rx->word, l, n) && !(rx->listed & 1 << i)) {
            rx->listed |= (uint8_t)(1 << i);
            return true;
        }
        l = l[n] ? l + n + 1 : NULL;
    }
    return false;
}

static void json_char(xm_rx_t *rx, char c)
{
    if (rx->bad) {
        return;
    }
    bool was_item = rx->item_on, close = false;
    if (rx->in_str) {
        if (rx->esc) {
            rx->esc = false;
        } else if (c == '\\') {
            rx->esc = true;
        } else if (c == '"') {
            rx->in_str = false;
        } else if (rx->word_len < sizeof(rx->word) - 1) {
            rx->word[rx->word_len++] = c;
        }
    } else if (c == '"') {
        rx->in_str = true;
        rx->word_len = 0;
        rx->after_key = false;
    } else if (c == '{' || c == '[') {
        if (c == '[' && !rx->in_list && is_list(rx)) {
            keep(rx, c);
            rx->in_list = true;
            rx->list_depth = ++rx->depth;
            return;
        }
        if (c == '{' && rx->in_list && !rx->item_on) {
            rx->item_on = true;
            rx->item_long = false;
            rx->item_len = 0;
            rx->item_depth = rx->depth;
        }
        rx->depth++;
        rx->after_key = false;
    } else if (c == '}' || c == ']') {
        close = true;
        rx->depth--;
        rx->after_key = false;
        if (rx->in_list && !rx->item_on && rx->depth < rx->list_depth) {
            rx->in_list = false;
        }
    } else if (c == ':') {
        rx->after_key = true;
    } else if (!isspace((unsigned char)c)) {
        rx->after_key = false;
    }
    if (was_item || rx->item_on) {
        if (rx->item_len < ITEM_MAX) {
            rx->item[rx->item_len++] = c;
        } else {
            rx->item_long = true;
        }
        if (close && rx->depth == rx->item_depth) {
            item_end(rx);
        }
    } else if (!rx->in_list) {
        keep(rx, c);
    }
}

static int sextet(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
           : c == '+'           ? 62
           : c == '/'           ? 63
                                : -1;
}

void xm_rx_feed(xm_rx_t *rx, const char *text, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (rx->plain < 0) {
            if (isspace((unsigned char)c)) {
                continue;
            }
            rx->plain = c == '{';
        }
        if (rx->plain) {
            json_char(rx, c);
            continue;
        }
        int v = sextet(c);
        if (v < 0) {
            continue;                    // padding, or a line break
        }
        rx->bits = rx->bits << 6 | (uint32_t)v;
        rx->n_bits += 6;
        if (rx->n_bits >= 8) {
            rx->n_bits -= 8;
            uint8_t in = (uint8_t)(rx->bits >> rx->n_bits), out;
            xm_rc4_run(&rx->rc4, &in, &out, 1);
            json_char(rx, (char)out);
        }
    }
}

cJSON *xm_rx_end(xm_rx_t *rx, int *skipped)
{
    if (skipped) {
        *skipped = rx->skipped;
    }
    cJSON *o = NULL;
    if (!rx->bad && rx->rest) {
        rx->rest[rx->rest_len] = '\0';
        o = cJSON_Parse(rx->rest);
        memset(rx->rest, 0, rx->rest_len);
        if (o && !cJSON_IsObject(o)) {
            cJSON_Delete(o);
            o = NULL;
        }
    }
    free(rx->rest);
    free(rx->item);
    memset(rx, 0, sizeof(*rx));
    free(rx);
    return o;
}

xm_verdict_t xm_verdict(const cJSON *answer, char *why, size_t why_len)
{
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(answer, "code");
    const char *m = str_of(answer, "message");
    int code = cJSON_IsNumber(c) ? c->valueint : 0;
    if (!answer) {
        snprintf(why, why_len, "unreadable answer");
        return XM_REFUSED;
    }
    // "auth error" comes with code 0.
    if (code == 2 || code == 3 || code == -10030 || (m && (strstr(m, "auth err") || strstr(m, "SERVICETOKEN_EXPIRED") ||
                                        strstr(m, "invalid signature")))) {
        snprintf(why, why_len, "session over (%s)", m ? m : "no reason");
        return XM_SESSION_OVER;
    }
    if (code) {
        snprintf(why, why_len, "code %d, %s", code, m ? m : "no reason");
        return XM_REFUSED;
    }
    return XM_OK;
}

// ---- The device list --------------------------------------------------------------

static void copy(char *out, size_t cap, const char *s)
{
    if (!s) {
        s = "";
    }
    size_t n = strlen(s);
    if (n >= cap) {
        // Cut before a character, never inside one.
        n = cap - 1;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) {
            n--;
        }
    }
    memcpy(out, s, n);
    out[n] = '\0';
}

void xm_number_text(const cJSON *v, char *out, size_t cap)
{
    out[0] = '\0';
    if (cJSON_IsNumber(v)) {
        double d = v->valuedouble;
        // Above 2^53 the last digits are lost, and it would be another's.
        if (d >= 0 && d <= 9007199254740991.0 && d == floor(d)) {
            snprintf(out, cap, "%.0f", d);
        }
    } else if (cJSON_IsString(v) && strlen(v->valuestring) < cap) {
        strcpy(out, v->valuestring);
    }
}

void xm_device_merge(xm_device_t *d, const xm_device_t *more)
{
    static const struct {
        size_t at, cap;
    } FIELDS[] = {{offsetof(xm_device_t, name), sizeof(d->name)},   {offsetof(xm_device_t, model), sizeof(d->model)},
                  {offsetof(xm_device_t, urn), sizeof(d->urn)},     {offsetof(xm_device_t, ip), sizeof(d->ip)},
                  {offsetof(xm_device_t, mac), sizeof(d->mac)},     {offsetof(xm_device_t, token), sizeof(d->token)},
                  {offsetof(xm_device_t, firmware), sizeof(d->firmware)}};
    for (size_t i = 0; i < sizeof(FIELDS) / sizeof(FIELDS[0]); i++) {
        char *into = (char *)d + FIELDS[i].at;
        if (!into[0]) {
            memcpy(into, (const char *)more + FIELDS[i].at, FIELDS[i].cap);
        }
    }
}

bool xm_device_parse(const cJSON *item, xm_device_t *out)
{
    memset(out, 0, sizeof(*out));
    const cJSON *extra = cJSON_GetObjectItemCaseSensitive(item, "extra");
    xm_number_text(cJSON_GetObjectItemCaseSensitive(item, "did"), out->did, sizeof(out->did));
    if (!out->did[0]) {
        return false;
    }
    copy(out->name, sizeof(out->name), str_of(item, "name"));
    copy(out->model, sizeof(out->model), str_of(item, "model"));
    const char *urn = str_of(item, "spec_type");
    urn = urn ? urn : str_of(item, "urn");
    if (urn && strlen(urn) < sizeof(out->urn)) {
        strcpy(out->urn, urn);
    }
    const char *ip = str_of(item, "localip"), *token = str_of(item, "token");
    copy(out->ip, sizeof(out->ip), ip && strlen(ip) < sizeof(out->ip) ? ip : NULL);
    uint8_t t[XM_TOKEN_LEN];
    if (!xm_token_parse(token, t)) {
        token = str_of(extra, "token");
    }
    copy(out->token, sizeof(out->token), xm_token_parse(token, t) ? token : NULL);
    memset(t, 0, sizeof(t));
    const char *mac = str_of(item, "mac");
    if (mac && strlen(mac) == 17) {
        for (int i = 0; i < 17; i++) {
            out->mac[i] = (char)tolower((unsigned char)mac[i]);
        }
    }
    copy(out->firmware, sizeof(out->firmware), str_of(extra, "fw_version"));
    out->online = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(item, "isOnline"));
    return true;
}
