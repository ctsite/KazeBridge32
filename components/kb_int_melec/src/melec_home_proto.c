// SPDX-License-Identifier: GPL-3.0-or-later
//
// MELCloud Home: sign-in pieces, account context and commands. See
// melec_home_proto.h.

#include "melec_home_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "kb_crypto.h"

// ---- Sign-in pieces -------------------------------------------------------------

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

bool mh_random_token(const uint8_t random[32], char out[MH_PKCE_LEN])
{
    return base64url(random, 32, out, MH_PKCE_LEN);
}

bool mh_pkce(const uint8_t random[32], char verifier[MH_PKCE_LEN], char challenge[MH_PKCE_LEN])
{
    uint8_t h[KB_SHA256_LEN];
    return base64url(random, 32, verifier, MH_PKCE_LEN) && kb_sha256(verifier, strlen(verifier), h) &&
           base64url(h, sizeof(h), challenge, MH_PKCE_LEN);
}

bool mh_url_encode(const char *in, char *out, size_t cap)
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

bool mh_form_add(char *body, size_t cap, const char *name, const char *value)
{
    size_t start = strlen(body), n = start;
    if (n && n + 1 < cap) {
        body[n++] = '&';
    }
    if (n >= cap || !mh_url_encode(name, body + n, cap - n)) {
        body[start] = '\0';
        return false;
    }
    n += strlen(body + n);
    if (n + 1 >= cap) {
        body[start] = '\0';
        return false;
    }
    body[n++] = '=';
    if (!mh_url_encode(value ? value : "", body + n, cap - n)) {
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

bool mh_url_origin(const char *url, char *origin, size_t cap)
{
    const char *e = url ? origin_end(url) : NULL;
    if (!e || (size_t)(e - url) >= cap) {
        return false;
    }
    memcpy(origin, url, (size_t)(e - url));
    origin[e - url] = '\0';
    return true;
}

bool mh_url_host(const char *url, char *host, size_t cap)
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

char *mh_url_resolve(const char *base, const char *ref)
{
    if (!ref || !*ref) {
        return NULL;
    }
    if (origin_end(ref)) {
        return strdup(ref);
    }
    if (strstr(ref, "://")) {
        return strdup(ref); // another scheme (the app's own): kept as it is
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

bool mh_url_param(const char *url, const char *name, char *out, size_t cap)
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

void mh_html_unescape(char *s)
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
        mh_html_unescape(out);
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

bool mh_html_input(const char *html, const char *name, char *out, size_t cap)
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

bool mh_html_form_action(const char *html, char *out, size_t cap)
{
    const char *p = find_ci(html, "<form");
    const char *end = p ? strchr(p, '>') : NULL;
    return end && tag_attr(p, end, "action", out, cap);
}

// ---- Cookies ----------------------------------------------------------------------

static void cookie_free(mh_cookie_t *c)
{
    free(c->host);
    free(c->name);
    if (c->value) {
        memset(c->value, 0, strlen(c->value));
    }
    free(c->value);
    memset(c, 0, sizeof(*c));
}

static void jar_remove(mh_jar_t *jar, int i)
{
    cookie_free(&jar->c[i]);
    jar->c[i] = jar->c[jar->n - 1];
    memset(&jar->c[jar->n - 1], 0, sizeof(jar->c[0]));
    jar->n--;
}

bool mh_jar_take(mh_jar_t *jar, const char *host, const char *set_cookie)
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
    if (jar->n == MH_MAX_COOKIES) {
        free(value);
        return false;
    }
    mh_cookie_t *c = &jar->c[jar->n];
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

char *mh_jar_header(const mh_jar_t *jar, const char *host)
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

void mh_jar_clear(mh_jar_t *jar)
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

bool mh_tokens_parse(const char *json, mh_tokens_t *t)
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

void mh_tokens_free(mh_tokens_t *t)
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

// ---- The account context -----------------------------------------------------

// Settings come as strings, either as words or as digits.
static const char *const MODE_WORDS[] = {"", "Heat", "Dry", "Cool", "Fan", "Automatic"};
static const char *const FAN_WORDS[] = {"Auto", "One", "Two", "Three", "Four", "Five"};
static const char *const VANE_WORDS[] = {"Auto", "One", "Two", "Three", "Four", "Five"};
static const char *const HVANE_WORDS[] = {"Auto", "Left", "LeftCentre", "Centre", "RightCentre", "Right"};

static int word_index(const char *v, const char *const *words, int n)
{
    for (int i = 0; i < n; i++) {
        if (words[i][0] && !strcasecmp(v, words[i])) {
            return i;
        }
    }
    return -1;
}

static bool digits(const char *v)
{
    if (!*v) {
        return false;
    }
    for (; *v; v++) {
        if (*v < '0' || *v > '9') {
            return false;
        }
    }
    return true;
}

static mh_mode_t mode_of(const char *v)
{
    if (digits(v)) {
        int d = atoi(v);
        return d >= 1 && d <= 5 ? (mh_mode_t)d : MH_MODE_NONE;
    }
    if (!strcasecmp(v, "Auto")) {
        return MH_MODE_AUTO;
    }
    int i = word_index(v, MODE_WORDS, 6);
    return i > 0 ? (mh_mode_t)i : MH_MODE_NONE;
}

static int fan_of(const char *v)
{
    if (digits(v)) {
        int d = atoi(v);
        return d <= 5 ? d : -1;
    }
    return word_index(v, FAN_WORDS, 6);
}

static int vane_of(const char *v)
{
    if (digits(v)) {
        int d = atoi(v);
        return d <= 5 ? d : d == 6 || d == 7 ? MH_VANE_SWING : -1;
    }
    if (!strcasecmp(v, "Swing")) {
        return MH_VANE_SWING;
    }
    return word_index(v, VANE_WORDS, 6);
}

static int hvane_of(const char *v)
{
    if (digits(v)) {
        int d = atoi(v);
        return d <= 5 ? d : d == 7 ? MH_VANE_SWING : -1;
    }
    if (!strcasecmp(v, "Swing")) {
        return MH_VANE_SWING;
    }
    // American spellings, which one client has seen.
    if (!strcasecmp(v, "CenterLeft")) {
        return 2;
    }
    if (!strcasecmp(v, "Center")) {
        return 3;
    }
    if (!strcasecmp(v, "CenterRight")) {
        return 4;
    }
    return word_index(v, HVANE_WORDS, 6);
}

static bool truthy(const char *v)
{
    return !strcasecmp(v, "true") || !strcmp(v, "1");
}

static float float_of(const char *v)
{
    char *end;
    float f = strtof(v, &end);
    return end != v && !isnan(f) ? f : NAN;
}

static bool json_bool(const cJSON *o, const char *key)
{
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, key));
}

static float json_num(const cJSON *o, const char *key, float fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : fallback;
}

static void read_settings(mh_ata_t *u, const cJSON *settings)
{
    const cJSON *s;
    cJSON_ArrayForEach(s, settings)
    {
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "name"));
        const cJSON *val = cJSON_GetObjectItemCaseSensitive(s, "value");
        char num[24];
        const char *v = cJSON_GetStringValue(val);
        if (!v && cJSON_IsNumber(val)) {
            snprintf(num, sizeof(num), "%g", val->valuedouble);
            v = num;
        } else if (!v && cJSON_IsBool(val)) {
            v = cJSON_IsTrue(val) ? "True" : "False";
        }
        if (!name || !v) {
            continue;
        }
        if (!strcmp(name, "Power")) {
            u->power = truthy(v);
            u->have = true;
        } else if (!strcmp(name, "OperationMode")) {
            u->mode = mode_of(v);
        } else if (!strcmp(name, "SetTemperature")) {
            u->set_temp = float_of(v);
        } else if (!strcmp(name, "RoomTemperature")) {
            u->room_temp = float_of(v);
        } else if (!strcmp(name, "SetFanSpeed")) {
            u->fan = fan_of(v);
        } else if (!strcmp(name, "VaneVerticalDirection")) {
            u->vane_v = vane_of(v);
        } else if (!strcmp(name, "VaneHorizontalDirection")) {
            u->vane_h = hvane_of(v);
        } else if (!strcmp(name, "InStandbyMode")) {
            u->standby = truthy(v);
        } else if (!strcmp(name, "IsInError")) {
            u->in_error = truthy(v);
        } else if (!strcmp(name, "ErrorCode")) {
            snprintf(u->error_code, sizeof(u->error_code), "%.11s", v);
        }
    }
}

static void read_caps(mh_ata_t *u, const cJSON *c)
{
    if (!cJSON_IsObject(c)) {
        return;
    }
    u->caps_known = true;
    u->heat = json_bool(c, "hasHeatOperationMode");
    u->cool = json_bool(c, "hasCoolOperationMode");
    u->dry = json_bool(c, "hasDryOperationMode");
    u->automatic = json_bool(c, "hasAutoOperationMode");
    u->fan_auto = json_bool(c, "hasAutomaticFanSpeed");
    u->swing = json_bool(c, "hasSwing");
    u->air_dir = json_bool(c, "hasAirDirection");
    u->wide = json_bool(c, "supportsWideVane");
    u->half = json_bool(c, "hasHalfDegreeIncrements");
    u->energy_meter = json_bool(c, "hasEnergyConsumedMeter");
    u->multi_split = json_bool(c, "isMultiSplitSystem");
    int n = (int)json_num(c, "numberOfFanSpeeds", 5);
    u->fan_speeds = n < 1 ? 1 : n > 5 ? 5 : n;
    // Older names for two of the ranges are read too.
    u->cool_min = json_num(c, "minTempCoolDry", json_num(c, "minTempCool", 16));
    u->cool_max = json_num(c, "maxTempCoolDry", json_num(c, "maxTempCool", 31));
    u->heat_min = json_num(c, "minTempHeat", 10);
    u->heat_max = json_num(c, "maxTempHeat", 31);
    u->auto_min = json_num(c, "minTempAutomatic", 16);
    u->auto_max = json_num(c, "maxTempAutomatic", 31);
}

static void unit_init(mh_ata_t *u)
{
    memset(u, 0, sizeof(*u));
    u->set_temp = NAN;
    u->room_temp = NAN;
    u->fan = u->vane_v = u->vane_h = -1;
    u->fan_speeds = 5;
    u->cool_min = u->auto_min = 16;
    u->heat_min = 10;
    u->cool_max = u->heat_max = u->auto_max = 31;
}

// 12 hex digits, lowercased into mac; false otherwise.
static bool mac_of(const char *v, char mac[MH_MAC_LEN])
{
    if (!v || strlen(v) != 12) {
        return false;
    }
    for (int i = 0; i < 12; i++) {
        if (!isxdigit((unsigned char)v[i])) {
            return false;
        }
        mac[i] = (char)tolower((unsigned char)v[i]);
    }
    mac[12] = '\0';
    return true;
}

static int take_units(const cJSON *arr, bool atw, mh_ata_t *units, int n, int max)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr)
    {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (!id || !id[0] || strlen(id) >= MH_UNIT_ID_LEN) {
            continue;
        }
        bool seen = false;
        for (int i = 0; i < n && !seen; i++) {
            seen = !strcmp(units[i].id, id); // in both the own and the shared buildings
        }
        if (seen || n >= max) {
            continue;
        }
        mh_ata_t *u = &units[n++];
        unit_init(u);
        strcpy(u->id, id);
        u->atw = atw;
        const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "givenDisplayName"));
        snprintf(u->name, sizeof(u->name), "%s", name ? name : "");
        const cJSON *conn = cJSON_GetObjectItemCaseSensitive(it, "isConnected");
        u->connected = !cJSON_IsBool(conn) || cJSON_IsTrue(conn);
        const char *ident = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, atw ? "macAddress"
                                                                                           : "connectedInterfaceIdentifier"));
        if (!mac_of(ident, u->mac)) {
            u->mac[0] = '\0';
        }
        read_settings(u, cJSON_GetObjectItemCaseSensitive(it, "settings"));
        if (!atw) {
            read_caps(u, cJSON_GetObjectItemCaseSensitive(it, "capabilities"));
        }
        u->in_error = u->in_error || json_bool(it, "isInError");
    }
    return n;
}

int mh_context_parse(const char *json, mh_ata_t *units, int max)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    const cJSON *own = cJSON_GetObjectItemCaseSensitive(root, "buildings");
    const cJSON *shared = cJSON_GetObjectItemCaseSensitive(root, "guestBuildings");
    if (!cJSON_IsArray(own) && !cJSON_IsArray(shared)) {
        cJSON_Delete(root);
        return -1;
    }
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {
        const cJSON *b;
        cJSON_ArrayForEach(b, (pass ? shared : own))
        {
            n = take_units(cJSON_GetObjectItemCaseSensitive(b, "airToAirUnits"), false, units, n, max);
            n = take_units(cJSON_GetObjectItemCaseSensitive(b, "airToWaterUnits"), true, units, n, max);
        }
    }
    cJSON_Delete(root);
    return n;
}

// ---- To kb_core ---------------------------------------------------------------------

static kb_mode_t kb_mode(mh_mode_t m)
{
    switch (m) {
    case MH_MODE_HEAT: return KB_MODE_HEAT;
    case MH_MODE_DRY: return KB_MODE_DRY;
    case MH_MODE_FAN: return KB_MODE_FAN;
    case MH_MODE_AUTO: return KB_MODE_AUTO;
    default: return KB_MODE_COOL;
    }
}

static mh_mode_t mh_mode(uint8_t m)
{
    switch (m) {
    case KB_MODE_HEAT: return MH_MODE_HEAT;
    case KB_MODE_DRY: return MH_MODE_DRY;
    case KB_MODE_FAN: return MH_MODE_FAN;
    case KB_MODE_AUTO: return MH_MODE_AUTO;
    default: return MH_MODE_COOL;
    }
}

// Five speeds are quiet and four levels, as the local interface reads them.
static uint8_t fan_to_kb(int fan, int speeds)
{
    if (fan <= 0) {
        return KB_FAN_AUTO;
    }
    if (speeds >= 5) {
        return fan == 1 ? KB_FAN_QUIET : KB_FAN_LEVEL(fan - 1);
    }
    return KB_FAN_LEVEL(fan > speeds ? speeds : fan);
}

static int fan_from_kb(uint8_t f, int speeds)
{
    if (f == KB_FAN_AUTO) {
        return 0;
    }
    if (speeds >= 5) {
        if (f == KB_FAN_QUIET) {
            return 1;
        }
        int level = f - KB_FAN_L1 + 2;
        return level < 2 ? 2 : level > 5 ? 5 : level;
    }
    int level = f == KB_FAN_QUIET ? 1 : f - KB_FAN_L1 + 1;
    return level < 1 ? 1 : level > speeds ? speeds : level;
}

void mh_to_kb(const mh_ata_t *u, bool wide, kb_state_t *state, kb_caps_t *caps)
{
    bool known = u->caps_known;
    caps->modes = KB_MODE_BIT(KB_MODE_FAN); // no capability names it; every client assumes it
    if (!known || u->cool) {
        caps->modes |= KB_MODE_BIT(KB_MODE_COOL);
    }
    if (!known || u->heat) {
        caps->modes |= KB_MODE_BIT(KB_MODE_HEAT);
    }
    if (!known || u->dry) {
        caps->modes |= KB_MODE_BIT(KB_MODE_DRY);
    }
    if (!known || u->automatic) {
        caps->modes |= KB_MODE_BIT(KB_MODE_AUTO);
    }
    float lo = u->cool_min, hi = u->cool_max;
    if (!known || u->automatic) {
        lo = fminf(lo, u->auto_min);
        hi = fmaxf(hi, u->auto_max);
    }
    if (!known || u->heat) {
        lo = fminf(lo, u->heat_min);
        hi = fmaxf(hi, u->heat_max);
    }
    caps->setpoint_min = lo;
    caps->setpoint_max = hi;
    caps->setpoint_step = !known || u->half ? 0.5f : 1.0f;
    caps->fan_auto = !known || u->fan_auto;
    caps->fan_quiet = u->fan_speeds >= 5;
    caps->fan_levels = (uint8_t)(u->fan_speeds >= 5 ? 4 : u->fan_speeds);
    caps->fan_control = true;
    caps->swing_v = !known || u->swing || u->air_dir;
    caps->swing_h = wide || u->wide;
    caps->room_temp = !isnan(u->room_temp);
    caps->outdoor_temp = false;
    if (u->have) {
        state->power = u->power;
        if (u->mode != MH_MODE_NONE) {
            state->mode = (uint8_t)kb_mode(u->mode);
        }
        for (int m = 0; m < KB_MODE_COUNT; m++) {
            state->setpoint[m] = m == KB_MODE_FAN ? NAN : u->set_temp;
        }
        if (u->fan >= 0) {
            state->fan = fan_to_kb(u->fan, u->fan_speeds);
        }
        if (u->vane_v >= 0) {
            state->swing_v = u->vane_v == MH_VANE_SWING;
        }
        if (u->vane_h >= 0) {
            state->swing_h = u->vane_h == MH_VANE_SWING;
        }
    }
    state->room_temp = u->room_temp;
    state->outdoor_temp = NAN;
}

// ---- Commands -----------------------------------------------------------------------

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void range_of(const mh_ata_t *u, mh_mode_t m, float *lo, float *hi)
{
    switch (m) {
    case MH_MODE_HEAT: *lo = u->heat_min; *hi = u->heat_max; break;
    case MH_MODE_AUTO: *lo = u->auto_min; *hi = u->auto_max; break;
    default: *lo = u->cool_min; *hi = u->cool_max; break;
    }
}

// A body with every key, null for those left unchanged, as the app sends.
static cJSON *body_new(void)
{
    static const char *const keys[] = {"power", "operationMode", "setFanSpeed", "vaneHorizontalDirection",
                                       "vaneVerticalDirection", "setTemperature", "temperatureIncrementOverride",
                                       "inStandbyMode"};
    cJSON *b = cJSON_CreateObject();
    for (size_t i = 0; b && i < sizeof(keys) / sizeof(keys[0]); i++) {
        cJSON_AddNullToObject(b, keys[i]);
    }
    return b;
}

static void body_set(cJSON *b, const char *key, cJSON *v)
{
    if (b && v) {
        cJSON_ReplaceItemInObjectCaseSensitive(b, key, v);
    } else {
        cJSON_Delete(v);
    }
}

static char *body_done(cJSON *b)
{
    char *s = b ? cJSON_PrintUnformatted(b) : NULL;
    cJSON_Delete(b);
    return s;
}

uint32_t mh_command(const mh_ata_t *cur, const kb_change_t *chg, mh_mode_t *pending_mode, int last_vane,
                    int last_hvane, char *body[2], mh_ata_t *after)
{
    body[0] = body[1] = NULL;
    *after = *cur;
    uint32_t done = 0;
    bool on = (chg->mask & KB_CHG_POWER) ? chg->power : cur->power;
    bool powering_on = (chg->mask & KB_CHG_POWER) && chg->power && !cur->power;
    mh_mode_t mode = cur->mode; // MH_MODE_NONE: not read, and never sent
    if (chg->mask & KB_CHG_MODE) {
        mode = mh_mode(chg->mode);
        done |= KB_CHG_MODE;
        after->mode = mode;
        if (!on) {
            // An off unit refuses a mode alone: it goes out with the next power-on.
            *pending_mode = mode;
        }
    } else if (powering_on && *pending_mode != MH_MODE_NONE) {
        mode = *pending_mode;
        after->mode = mode;
        done |= KB_CHG_MODE;
    }
    cJSON *b = body_new();
    bool send = false;
    if (chg->mask & KB_CHG_POWER) {
        body_set(b, "power", cJSON_CreateBool(chg->power));
        after->power = chg->power;
        after->standby = false;
        done |= KB_CHG_POWER;
        send = true;
        if (chg->power && mode != MH_MODE_NONE) {
            // A power-on carries the mode: without it, a multi-split's
            // outdoor unit may read a conflict.
            body_set(b, "operationMode", cJSON_CreateString(MODE_WORDS[mode]));
        }
        if (chg->power) {
            *pending_mode = MH_MODE_NONE;
        }
    }
    if ((chg->mask & KB_CHG_MODE) && on) {
        body_set(b, "operationMode", cJSON_CreateString(MODE_WORDS[mode]));
        send = true;
    }
    if ((chg->mask & KB_CHG_SETPOINT) && mode != MH_MODE_FAN &&
        (chg->setpoint_mode < 0 || chg->setpoint_mode == (int8_t)kb_mode(mode))) {
        float lo, hi;
        range_of(cur, mode, &lo, &hi);
        float step = cur->caps_known && !cur->half ? 1.0f : 0.5f;
        float t = clampf(roundf(chg->setpoint / step) * step, lo, hi);
        body_set(b, "setTemperature", cJSON_CreateNumber(t));
        after->set_temp = t;
        done |= KB_CHG_SETPOINT;
        send = true;
    }
    if (chg->mask & KB_CHG_FAN) {
        int f = fan_from_kb(chg->fan, cur->fan_speeds);
        if (f == 0 && cur->caps_known && !cur->fan_auto) {
            f = cur->fan_speeds >= 5 ? 3 : (cur->fan_speeds + 1) / 2; // no auto: the middle speed
        }
        body_set(b, "setFanSpeed", cJSON_CreateString(FAN_WORDS[f]));
        after->fan = f;
        done |= KB_CHG_FAN;
        send = true;
    }
    // One vane axis per request: the vertical one rides with the rest.
    if (chg->mask & KB_CHG_SWING_V) {
        int v = chg->swing_v ? MH_VANE_SWING : (last_vane >= 0 && last_vane <= 5 ? last_vane : 0);
        body_set(b, "vaneVerticalDirection", cJSON_CreateString(v == MH_VANE_SWING ? "Swing" : VANE_WORDS[v]));
        after->vane_v = v;
        done |= KB_CHG_SWING_V;
        send = true;
    }
    if (send) {
        body[0] = body_done(b);
    } else {
        cJSON_Delete(b);
    }
    if (chg->mask & KB_CHG_SWING_H) {
        int h = chg->swing_h ? MH_VANE_SWING : (last_hvane >= 0 && last_hvane <= 5 ? last_hvane : 0);
        cJSON *hb = body_new();
        body_set(hb, "vaneHorizontalDirection", cJSON_CreateString(h == MH_VANE_SWING ? "Swing" : HVANE_WORDS[h]));
        body[body[0] ? 1 : 0] = body_done(hb);
        after->vane_h = h;
        done |= KB_CHG_SWING_H;
    }
    return done;
}

void mh_overlay(mh_ata_t *u, const mh_ata_t *sent, uint32_t mask)
{
    if (mask & KB_CHG_POWER) {
        u->power = sent->power;
        u->standby = sent->standby;
    }
    if (mask & KB_CHG_MODE) {
        u->mode = sent->mode;
    }
    if (mask & KB_CHG_SETPOINT) {
        u->set_temp = sent->set_temp;
    }
    if (mask & KB_CHG_FAN) {
        u->fan = sent->fan;
    }
    if (mask & KB_CHG_SWING_V) {
        u->vane_v = sent->vane_v;
    }
    if (mask & KB_CHG_SWING_H) {
        u->vane_h = sent->vane_h;
    }
}

// ---- Energy -----------------------------------------------------------------------

static bool utc_stamp(long long t, char *out, size_t cap)
{
    time_t tt = (time_t)t;
    struct tm tm;
    if (!gmtime_r(&tt, &tm)) {
        return false;
    }
    return strftime(out, cap, "%Y-%m-%d %H:%M", &tm) > 0;
}

bool mh_energy_query(long long from, long long to, char *out, size_t cap)
{
    // The service sums only samples from `from` on, so it is floored to the
    // hour; and it answers 24 hours from `from` at most.
    from -= from % 3600;
    if (to - from > 23 * 3600 + 3599) {
        from = to - 23 * 3600;
        from -= from % 3600;
    }
    char a[24], b[24];
    if (!utc_stamp(from, a, sizeof(a)) || !utc_stamp(to, b, sizeof(b))) {
        return false;
    }
    out[0] = '\0';
    return mh_form_add(out, cap, "from", a) && mh_form_add(out, cap, "to", b) &&
           mh_form_add(out, cap, "interval", "Hour") &&
           mh_form_add(out, cap, "measure", "cumulative_energy_consumed_since_last_upload");
}

bool mh_energy_sum(const char *json, double *wh)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const cJSON *md = cJSON_GetObjectItemCaseSensitive(root, "measureData");
    if (!cJSON_IsArray(md)) {
        cJSON_Delete(root);
        return false;
    }
    double sum = 0;
    const cJSON *m;
    cJSON_ArrayForEach(m, md)
    {
        const cJSON *v;
        cJSON_ArrayForEach(v, cJSON_GetObjectItemCaseSensitive(m, "values"))
        {
            const cJSON *val = cJSON_GetObjectItemCaseSensitive(v, "value");
            double x = cJSON_IsNumber(val) ? val->valuedouble
                       : cJSON_IsString(val) ? strtod(val->valuestring, NULL)
                                             : NAN;
            if (!isnan(x) && x >= 0 && x < 100000) {
                sum += x;
            }
        }
    }
    cJSON_Delete(root);
    *wh = sum;
    return true;
}
