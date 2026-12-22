// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_webauth.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "kb_crypto.h"

// Base64url without padding; the padded form may not fit `cap`, so it is
// built aside first.
static bool base64url(const uint8_t *in, size_t len, char *out, size_t cap)
{
    char tmp[64];
    if (len > 45 || !kb_base64_encode(tmp, sizeof(tmp), in, len)) {
        return false;
    }
    size_t n = 0;
    for (const char *r = tmp; *r && *r != '='; r++) {
        if (n + 1 >= cap) {
            return false;
        }
        out[n++] = *r == '+' ? '-' : *r == '/' ? '_' : *r;
    }
    out[n] = '\0';
    return true;
}

bool kb_wa_random_token(const uint8_t random[32], char out[KB_WA_PKCE_LEN])
{
    return base64url(random, 32, out, KB_WA_PKCE_LEN);
}

bool kb_wa_pkce(const uint8_t random[32], char verifier[KB_WA_PKCE_LEN], char challenge[KB_WA_PKCE_LEN])
{
    uint8_t h[KB_SHA256_LEN];
    return base64url(random, 32, verifier, KB_WA_PKCE_LEN) && kb_sha256(verifier, strlen(verifier), h) &&
           base64url(h, sizeof(h), challenge, KB_WA_PKCE_LEN);
}

bool kb_wa_url_encode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        bool plain = isalnum(*p) || *p == '-' || *p == '.' || *p == '_' || *p == '~';
        size_t need = plain ? 1 : 3;
        if (n + need >= cap) {
            if (cap) {
                out[0] = '\0';
            }
            return false;
        }
        if (plain) {
            out[n++] = (char)*p;
        } else {
            out[n++] = '%';
            out[n++] = hex[*p >> 4];
            out[n++] = hex[*p & 15];
        }
    }
    out[n] = '\0';
    return true;
}

bool kb_wa_form_add(char *body, size_t cap, const char *name, const char *value)
{
    size_t start = strlen(body), n = start;
    if (n && n + 1 < cap) {
        body[n++] = '&';
    }
    if (n >= cap || !kb_wa_url_encode(name, body + n, cap - n)) {
        body[start] = '\0';
        return false;
    }
    n += strlen(body + n);
    if (n + 1 >= cap) {
        body[start] = '\0';
        return false;
    }
    body[n++] = '=';
    if (!kb_wa_url_encode(value ? value : "", body + n, cap - n)) {
        body[start] = '\0';
        return false;
    }
    return true;
}

// The end of "scheme://host[:port]" in url, or NULL.
static const char *origin_end(const char *url)
{
    const char *p = NULL;
    if (!strncasecmp(url, "https://", 8)) {
        p = url + 8;
    } else if (!strncasecmp(url, "http://", 7)) {
        p = url + 7;
    }
    if (!p || !*p || *p == '/') {
        return NULL;
    }
    return p + strcspn(p, "/?#");
}

bool kb_wa_url_origin(const char *url, char *origin, size_t cap)
{
    const char *e = url ? origin_end(url) : NULL;
    if (!e || (size_t)(e - url) >= cap) {
        return false;
    }
    memcpy(origin, url, (size_t)(e - url));
    origin[e - url] = '\0';
    return true;
}

bool kb_wa_url_host(const char *url, char *host, size_t cap)
{
    const char *e = url ? origin_end(url) : NULL;
    if (!e) {
        return false;
    }
    const char *h = strstr(url, "://") + 3;
    if ((size_t)(e - h) >= cap) {
        return false;
    }
    memcpy(host, h, (size_t)(e - h));
    host[e - h] = '\0';
    for (char *p = host; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
    return true;
}

char *kb_wa_url_resolve(const char *base, const char *ref)
{
    if (!ref || !*ref) {
        return NULL;
    }
    if (origin_end(ref)) {
        return strdup(ref);
    }
    // Another scheme (the app's own) is kept as it is. A path may carry an
    // address in its query, written out, and is still a path.
    size_t head = strcspn(ref, "/?#");
    if (head > 1 && !strncmp(ref + head - 1, "://", 3)) {
        return strdup(ref);
    }
    const char *oe = base ? origin_end(base) : NULL;
    if (!oe) {
        return NULL;
    }
    size_t olen = (size_t)(oe - base);
    size_t dir = olen; // "/path/" of the base, for a relative reference
    if (ref[0] != '/') {
        const char *q = oe + strcspn(oe, "?#");
        const char *slash = NULL;
        for (const char *p = oe; p < q; p++) {
            if (*p == '/') {
                slash = p;
            }
        }
        dir = slash ? (size_t)(slash + 1 - base) : olen;
    }
    size_t n = dir + (ref[0] != '/' && dir == olen ? 1 : 0) + strlen(ref) + 1;
    char *out = malloc(n);
    if (!out) {
        return NULL;
    }
    memcpy(out, base, dir);
    out[dir] = '\0';
    if (ref[0] != '/' && dir == olen) {
        strcat(out, "/");
    }
    strcat(out, ref);
    return out;
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool kb_wa_url_param(const char *url, const char *name, char *out, size_t cap)
{
    const char *q = url ? strchr(url, '?') : NULL;
    size_t nl = strlen(name);
    while (q) {
        q++;
        if (!strncmp(q, name, nl) && q[nl] == '=') {
            const char *v = q + nl + 1;
            size_t n = 0;
            while (*v && *v != '&' && *v != '#') {
                char c = *v++;
                if (c == '%' && hexval(v[0]) >= 0 && hexval(v[1]) >= 0) {
                    c = (char)(hexval(v[0]) * 16 + hexval(v[1]));
                    v += 2;
                } else if (c == '+') {
                    c = ' ';
                }
                if (n + 1 >= cap) {
                    return false;
                }
                out[n++] = c;
            }
            out[n] = '\0';
            return true;
        }
        q = strchr(q, '&');
    }
    return false;
}

void kb_wa_html_unescape(char *s)
{
    static const struct {
        const char *name;
        char c;
    } named[] = {{"amp;", '&'}, {"quot;", '"'}, {"apos;", '\''}, {"lt;", '<'}, {"gt;", '>'}};
    char *w = s;
    for (const char *r = s; *r;) {
        if (*r != '&') {
            *w++ = *r++;
            continue;
        }
        bool done = false;
        for (size_t i = 0; i < sizeof(named) / sizeof(named[0]) && !done; i++) {
            size_t l = strlen(named[i].name);
            if (!strncmp(r + 1, named[i].name, l)) {
                *w++ = named[i].c;
                r += 1 + l;
                done = true;
            }
        }
        if (!done && r[1] == '#') {
            const char *p = r + 2;
            bool hexa = *p == 'x' || *p == 'X';
            long v = strtol(hexa ? p + 1 : p, (char **)&p, hexa ? 16 : 10);
            if (*p == ';' && v > 0 && v < 128) {
                *w++ = (char)v;
                r = p + 1;
                done = true;
            }
        }
        if (!done) {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

// The value of attribute `attr` in the tag that spans [tag, end), unescaped.
static bool tag_attr(const char *tag, const char *end, const char *attr, char *out, size_t cap)
{
    size_t al = strlen(attr);
    for (const char *p = tag; p + al < end; p++) {
        if (strncasecmp(p, attr, al) || !isspace((unsigned char)p[-1])) {
            continue;
        }
        const char *v = p + al;
        while (v < end && isspace((unsigned char)*v)) {
            v++;
        }
        if (v >= end || *v != '=') {
            continue;
        }
        v++;
        while (v < end && isspace((unsigned char)*v)) {
            v++;
        }
        char quote = (*v == '"' || *v == '\'') ? *v++ : 0;
        const char *e = v;
        while (e < end && (quote ? *e != quote : !isspace((unsigned char)*e) && *e != '>')) {
            e++;
        }
        if ((size_t)(e - v) >= cap) {
            return false;
        }
        memcpy(out, v, (size_t)(e - v));
        out[e - v] = '\0';
        kb_wa_html_unescape(out);
        return true;
    }
    return false;
}

// strcasestr, which not every C library declares.
static const char *find_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        if (!strncasecmp(hay, needle, n)) {
            return hay;
        }
    }
    return NULL;
}

bool kb_wa_html_input(const char *html, const char *name, char *out, size_t cap)
{
    char want[64];
    for (const char *p = html; (p = find_ci(p, "<input")) != NULL; p += 6) {
        const char *end = strchr(p, '>');
        if (!end) {
            return false;
        }
        if (tag_attr(p, end, "name", want, sizeof(want)) && !strcmp(want, name)) {
            return tag_attr(p, end, "value", out, cap);
        }
    }
    return false;
}

bool kb_wa_html_form_action(const char *html, char *out, size_t cap)
{
    const char *p = find_ci(html, "<form");
    const char *end = p ? strchr(p, '>') : NULL;
    return end && tag_attr(p, end, "action", out, cap);
}

// ---- Cookies ----------------------------------------------------------------------

static void cookie_free(kb_wa_cookie_t *c)
{
    free(c->host);
    free(c->name);
    if (c->value) {
        memset(c->value, 0, strlen(c->value));
    }
    free(c->value);
    memset(c, 0, sizeof(*c));
}

static void jar_remove(kb_wa_jar_t *jar, int i)
{
    cookie_free(&jar->c[i]);
    jar->c[i] = jar->c[jar->n - 1];
    memset(&jar->c[jar->n - 1], 0, sizeof(jar->c[0]));
    jar->n--;
}

bool kb_wa_jar_take(kb_wa_jar_t *jar, const char *host, const char *set_cookie)
{
    const char *eq = strchr(set_cookie, '=');
    const char *semi = strchr(set_cookie, ';');
    if (!eq || (semi && semi < eq) || eq == set_cookie) {
        return false;
    }
    const char *ns = set_cookie;
    while (isspace((unsigned char)*ns)) {
        ns++;
    }
    size_t nl = (size_t)(eq - ns);
    const char *v = eq + 1;
    size_t vl = semi ? (size_t)(semi - v) : strlen(v);
    bool gone = vl == 0;
    for (const char *a = semi; a && !gone; a = strchr(a + 1, ';')) {
        const char *k = a + 1;
        while (isspace((unsigned char)*k)) {
            k++;
        }
        if (!strncasecmp(k, "max-age=", 8) && atol(k + 8) <= 0) {
            gone = true;
        }
        if (!strncasecmp(k, "expires=", 8) && strstr(k, "1970")) {
            gone = true;
        }
    }
    int found = -1;
    for (int i = 0; i < jar->n && found < 0; i++) {
        if (!strcmp(jar->c[i].host, host) && strlen(jar->c[i].name) == nl && !strncmp(jar->c[i].name, ns, nl)) {
            found = i;
        }
    }
    if (gone) {
        if (found >= 0) {
            jar_remove(jar, found);
        }
        return true;
    }
    char *value = malloc(vl + 1);
    if (!value) {
        return false;
    }
    memcpy(value, v, vl);
    value[vl] = '\0';
    if (found >= 0) {
        memset(jar->c[found].value, 0, strlen(jar->c[found].value));
        free(jar->c[found].value);
        jar->c[found].value = value;
        return true;
    }
    if (jar->n == KB_WA_MAX_COOKIES) {
        free(value);
        return false;
    }
    kb_wa_cookie_t *c = &jar->c[jar->n];
    c->host = strdup(host);
    c->name = malloc(nl + 1);
    c->value = value;
    if (!c->host || !c->name) {
        cookie_free(c);
        return false;
    }
    memcpy(c->name, ns, nl);
    c->name[nl] = '\0';
    jar->n++;
    return true;
}

char *kb_wa_jar_header(const kb_wa_jar_t *jar, const char *host)
{
    size_t n = 0;
    for (int i = 0; i < jar->n; i++) {
        if (!strcmp(jar->c[i].host, host)) {
            n += strlen(jar->c[i].name) + strlen(jar->c[i].value) + 3;
        }
    }
    if (!n) {
        return NULL;
    }
    char *out = malloc(n + 1);
    if (!out) {
        return NULL;
    }
    out[0] = '\0';
    for (int i = 0; i < jar->n; i++) {
        if (!strcmp(jar->c[i].host, host)) {
            if (out[0]) {
                strcat(out, "; ");
            }
            strcat(out, jar->c[i].name);
            strcat(out, "=");
            strcat(out, jar->c[i].value);
        }
    }
    return out;
}

void kb_wa_jar_clear(kb_wa_jar_t *jar)
{
    for (int i = 0; i < jar->n; i++) {
        cookie_free(&jar->c[i]);
    }
    jar->n = 0;
}

// ---- Tokens -----------------------------------------------------------------------

static char *dup_json_str(const cJSON *o, const char *key)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
    return s && s[0] ? strdup(s) : NULL;
}

bool kb_wa_tokens_parse(const char *json, kb_wa_tokens_t *t)
{
    memset(t, 0, sizeof(*t));
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "error"));
    if (e) {
        snprintf(t->error, sizeof(t->error), "%s", e);
    }
    t->access = dup_json_str(root, "access_token");
    t->refresh = dup_json_str(root, "refresh_token");
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(root, "expires_in");
    t->expires_in = cJSON_IsNumber(x) ? (int)x->valuedouble : 0;
    cJSON_Delete(root);
    return t->access != NULL;
}

void kb_wa_tokens_free(kb_wa_tokens_t *t)
{
    if (t->access) {
        memset(t->access, 0, strlen(t->access));
    }
    if (t->refresh) {
        memset(t->refresh, 0, strlen(t->refresh));
    }
    free(t->access);
    free(t->refresh);
    t->access = t->refresh = NULL;
}
