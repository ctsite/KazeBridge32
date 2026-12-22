// SPDX-License-Identifier: GPL-3.0-or-later
//
// See kumo_proto.h, and docs/mitsubishi-comfort-protocols.md for where each
// field and word comes from.

#include "kumo_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "kb_crypto.h"

#define JSON_DEPTH 16
#define COOL_MIN 16.0f
#define HEAT_MIN 10.0f
#define RANGE_MAX 31.0f

// ---- JSON helpers ----------------------------------------------------------------------

static const cJSON *item(const cJSON *o, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(o, key);
}

static const cJSON *list(const cJSON *o)
{
    return cJSON_IsArray(o) ? o : NULL;
}

static const char *text(const cJSON *o, const char *key)
{
    const char *s = cJSON_GetStringValue(item(o, key));
    return s ? s : "";
}

// A number, also from a string or a boolean; NAN when there is none.
static double number_of(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return v->valuedouble;
    }
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v) ? 1 : 0;
    }
    const char *s = cJSON_GetStringValue(v);
    if (s && s[0]) {
        char *end;
        double d = strtod(s, &end);
        if (*end == '\0' && isfinite(d)) {
            return d;
        }
    }
    return NAN;
}

static double number(const cJSON *o, const char *key)
{
    return number_of(item(o, key));
}

// A reading in °C, or NAN for what can't be one.
static float celsius(const cJSON *o, const char *key)
{
    double d = number(o, key);
    return d >= -40 && d <= 70 ? (float)d : NAN;
}

static bool flag(const cJSON *o, const char *key)
{
    double d = number(o, key);
    return !isnan(d) && d != 0;
}

// 1, 0, or -1 when it isn't there.
static int8_t flag3(const cJSON *o, const char *key)
{
    double d = number(o, key);
    return isnan(d) ? -1 : d != 0;
}

static char *print(cJSON *o)
{
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

// ---- Text ---------------------------------------------------------------------------

void km_copy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)src[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void km_mac(const char *s, char out[KM_MAC_LEN])
{
    size_t n = 0;
    for (; s && *s; s++) {
        if (isxdigit((unsigned char)*s)) {
            if (n >= KM_MAC_LEN - 1) {
                n = 0;
                break;
            }
            out[n++] = (char)tolower((unsigned char)*s);
        } else if (*s != ':' && *s != '-' && *s != '.') {
            n = 0;
            break;
        }
    }
    out[n == KM_MAC_LEN - 1 ? n : 0] = '\0';
}

bool km_url_safe(const char *id)
{
    if (!id || !id[0]) {
        return false;
    }
    for (const char *p = id; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_')) {
            return false;
        }
    }
    return true;
}

void km_local_id(const char *serial, char out[KM_LOCAL_ID_MAX + 1])
{
    size_t n = 0;
    bool plain = true;
    for (const char *p = serial ? serial : ""; *p; p++) {
        char c = *p;
        c = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')) || n >= KM_LOCAL_ID_MAX) {
            plain = false;
            continue;
        }
        out[n++] = c;
    }
    out[n] = '\0';
    if (plain || !serial[0]) {
        return;
    }
    // Something was left out: the start, then a hash of the whole (FNV-1a),
    // so that two serials never make the same ID.
    uint32_t h = 2166136261u;
    for (const char *p = serial; *p; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    n = n > 30 ? 30 : n;
    snprintf(out + n, KM_LOCAL_ID_MAX + 1 - n, "-%08x", (unsigned)h);
}

const char *km_tail(const char *serial)
{
    size_t n = strlen(serial);
    return n > 4 ? serial + n - 4 : serial;
}

static bool digits(const char *s, int n, int *out)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    *out = v;
    return true;
}

int64_t km_iso_time(const char *s)
{
    int y, mo, d, h, mi, sec;
    if (!s || strlen(s) < 19 || !digits(s, 4, &y) || s[4] != '-' || !digits(s + 5, 2, &mo) || s[7] != '-' ||
        !digits(s + 8, 2, &d) || (s[10] != 'T' && s[10] != ' ') || !digits(s + 11, 2, &h) || s[13] != ':' ||
        !digits(s + 14, 2, &mi) || s[16] != ':' || !digits(s + 17, 2, &sec) || y < 2000 || mo < 1 || mo > 12 ||
        d < 1 || d > 31 || h > 23 || mi > 59 || sec > 60) {
        return 0;
    }
    const char *z = s + 19;
    if (*z == '.') {
        for (z++; *z >= '0' && *z <= '9'; z++) {
        }
    }
    int off = 0;
    if (*z == '+' || *z == '-') {
        int oh, om;
        if (strlen(z) < 6 || !digits(z + 1, 2, &oh) || z[3] != ':' || !digits(z + 4, 2, &om)) {
            return 0;
        }
        off = (oh * 60 + om) * (*z == '-' ? -60 : 60);
    }
    // Days since 1970-01-01, counting years from March.
    int64_t yy = mo <= 2 ? y - 1 : y;
    int64_t era = yy / 400;
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + h * 3600 + mi * 60 + sec - off;
}

// The length of the UTF-8 character at s, or 0 when there is none.
static size_t utf8_len(const unsigned char *s, size_t left)
{
    size_t n = s[0] < 0x80 ? 1 : s[0] >= 0xC2 && s[0] < 0xE0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3
             : s[0] >= 0xF0 && s[0] < 0xF5 ? 4 : 0;
    if (!n || n > left) {
        return 0;
    }
    for (size_t i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            return 0;
        }
    }
    return n;
}

cJSON *km_json(char *s, size_t len)
{
    int depth = 0;
    bool in_string = false;
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)s[i];
        size_t n = utf8_len((const unsigned char *)s + i, len - i);
        if (!n || c == 0) {
            s[i++] = ' ';
            continue;
        }
        if (in_string) {
            if (c == '\\' && i + 1 < len) {
                // The escaped character is looked at too: it may be a bad byte.
                i++;
                if ((unsigned char)s[i] >= 0x80 || !s[i]) {
                    s[i] = ' ';
                    s[i - 1] = ' ';
                }
                i++;
                continue;
            }
            in_string = c != '"';
        } else if (c == '"') {
            in_string = true;
        } else if (c == '{' || c == '[') {
            if (++depth > JSON_DEPTH) {
                return NULL;
            }
        } else if (c == '}' || c == ']') {
            depth--;
        }
        i += n;
    }
    return cJSON_ParseWithLength(s, len);
}

// ---- The local interface's token ----------------------------------------------------------

static const uint8_t W[32] = {0x44, 0xc7, 0x32, 0x83, 0xb4, 0x98, 0xd4, 0x32, 0xff, 0x25, 0xf5,
                              0xc8, 0xe0, 0x6a, 0x01, 0x6a, 0xef, 0x93, 0x1e, 0x68, 0xf0, 0xa0,
                              0x0e, 0xa7, 0x10, 0xe3, 0x6e, 0x63, 0x38, 0xfb, 0x22, 0xdb};

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool km_key_parse(const char *password, const char *crypto_serial, km_key_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!password || !password[0] || !crypto_serial ||
        !kb_base64_decode(out->p, sizeof(out->p), &out->p_len, password, strlen(password)) || !out->p_len) {
        return false;
    }
    size_t n = strlen(crypto_serial);
    if (n < 2 * sizeof(out->c) || n % 2) {
        return false;
    }
    for (size_t i = 0; i < n; i += 2) {
        int hi = hex_digit(crypto_serial[i]), lo = hex_digit(crypto_serial[i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        if (i / 2 < sizeof(out->c)) {
            out->c[i / 2] = (uint8_t)(hi << 4 | lo);
        }
    }
    return true;
}

bool km_token(const km_key_t *k, const char *body, size_t len, char out[KM_TOKEN_LEN])
{
    out[0] = '\0';
    uint8_t *m = malloc(k->p_len + len);
    if (!m) {
        return false;
    }
    memcpy(m, k->p, k->p_len);
    memcpy(m + k->p_len, body, len);
    uint8_t block[88] = {0}, digest[KB_SHA256_LEN];
    bool ok = kb_sha256(m, k->p_len + len, digest);
    memset(m, 0, k->p_len);
    free(m);
    if (!ok) {
        return false;
    }
    memcpy(block, W, sizeof(W));
    memcpy(block + 32, digest, sizeof(digest));
    block[64] = 0x08;
    block[65] = 0x40;
    block[79] = k->c[8];
    memcpy(block + 80, k->c + 4, 4);
    memcpy(block + 84, k->c, 4);
    if (!kb_sha256(block, sizeof(block), digest)) {
        return false;
    }
    for (int i = 0; i < KB_SHA256_LEN; i++) {
        snprintf(out + 2 * i, 3, "%02x", digest[i]);
    }
    return true;
}

// ---- Words ----------------------------------------------------------------------------

static const char *const MODE_WORDS[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "auto", [KB_MODE_COOL] = "cool", [KB_MODE_HEAT] = "heat",
    [KB_MODE_DRY] = "dry",   [KB_MODE_FAN] = "vent",
};

static const char *const FAN_WORDS[] = {
    [KM_FAN_AUTO] = "auto", [KM_FAN_SUPER_QUIET] = "superQuiet", [KM_FAN_QUIET] = "quiet",
    [KM_FAN_LOW] = "low",   [KM_FAN_POWERFUL] = "powerful",      [KM_FAN_SUPER_POWERFUL] = "superPowerful",
};

static const char *const VANE_WORDS[] = {
    [KM_VANE_AUTO] = "auto",         [KM_VANE_HORIZONTAL] = "horizontal",
    [KM_VANE_MIDHORIZONTAL] = "midhorizontal", [KM_VANE_MIDPOINT] = "midpoint",
    [KM_VANE_MIDVERTICAL] = "midvertical",     [KM_VANE_VERTICAL] = "vertical",
    [KM_VANE_SWING] = "swing",
};

// v2 says the same in numbers.
static const uint8_t V2_FAN[] = {
    [KM_FAN_AUTO] = 0, [KM_FAN_SUPER_QUIET] = 1, [KM_FAN_QUIET] = 2,
    [KM_FAN_LOW] = 3,  [KM_FAN_POWERFUL] = 5,    [KM_FAN_SUPER_POWERFUL] = 6,
};
static const uint8_t V2_VANE[] = {
    [KM_VANE_AUTO] = 0,        [KM_VANE_HORIZONTAL] = 1, [KM_VANE_MIDHORIZONTAL] = 2, [KM_VANE_MIDPOINT] = 3,
    [KM_VANE_MIDVERTICAL] = 4, [KM_VANE_VERTICAL] = 5,   [KM_VANE_SWING] = 7,
};
static const uint8_t V2_MODE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = 8, [KB_MODE_COOL] = 3, [KB_MODE_HEAT] = 1, [KB_MODE_DRY] = 2, [KB_MODE_FAN] = 7,
};
#define V2_OFF 16

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

// Keep a word this code doesn't know, for one line in the log.
static void odd(km_state_t *st, const char *what, const char *word)
{
    if (st->odd[0]) {
        return;
    }
    snprintf(st->odd, sizeof(st->odd), "%s %s", what, word);
    for (char *p = st->odd; *p; p++) {
        *p = *p >= 0x20 && *p < 0x7F ? *p : '?';
    }
}

// The mode a word stands for, or -1; "off" sets *off.
static int8_t mode_of(const char *word, bool *off)
{
    *off = !strcasecmp(word, "off");
    // While auto cools or heats, the units report autoCool or autoHeat.
    if (!strcasecmp(word, "autoCool") || !strcasecmp(word, "autoHeat")) {
        return KB_MODE_AUTO;
    }
    for (int i = 0; i < KB_MODE_COUNT; i++) {
        if (!strcasecmp(word, MODE_WORDS[i])) {
            return (int8_t)i;
        }
    }
    return -1;
}

static uint8_t word_index(const char *const *words, int n, const char *word)
{
    for (int i = 1; i < n; i++) {
        if (!strcasecmp(word, words[i])) {
            return (uint8_t)i;
        }
    }
    return 0;
}

static void read_words(const cJSON *o, const char *fan_key, const char *vane_key, km_state_t *st)
{
    const char *f = text(o, fan_key), *v = text(o, vane_key);
    st->fan = word_index(FAN_WORDS, COUNT(FAN_WORDS), f);
    st->vane = word_index(VANE_WORDS, COUNT(VANE_WORDS), v);
    if (f[0] && !st->fan) {
        odd(st, "fan", f);
    }
    if (v[0] && !st->vane) {
        odd(st, "vane", v);
    }
}

void km_state_init(km_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->mode = st->prev_mode = -1;
    st->cool = st->heat = st->mid = st->room = st->humidity = NAN;
    st->connected = true;
    st->silent_s = -1;
}

// ---- Sign-in ----------------------------------------------------------------------------

char *km_sign_in_body(const char *user, const char *password, const char *app_version)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "username", user);
    cJSON_AddStringToObject(o, "password", password);
    cJSON_AddStringToObject(o, "appVersion", app_version);
    return print(o);
}

char *km_v3_refresh_body(const char *refresh)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "refresh", refresh);
    return print(o);
}

bool km_v3_tokens(const cJSON *root, char **access, char **refresh)
{
    *access = *refresh = NULL;
    const cJSON *t = item(root, "token");
    t = cJSON_IsObject(t) ? t : root;
    const char *a = text(t, "access"), *r = text(t, "refresh");
    if (!a[0] || !r[0]) {
        return false;
    }
    *access = strdup(a);
    *refresh = strdup(r);
    if (!*access || !*refresh) {
        free(*access);
        free(*refresh);
        *access = *refresh = NULL;
        return false;
    }
    return true;
}

static bool says(const char *s, const char *what)
{
    size_t n = strlen(what);
    for (; *s; s++) {
        if (!strncasecmp(s, what, n)) {
            return true;
        }
    }
    return false;
}

km_sign_t km_v3_sign_verdict(int http, const cJSON *root)
{
    if (http == 200) {
        const cJSON *t = item(root, "token");
        t = cJSON_IsObject(t) ? t : root;
        return text(t, "access")[0] && text(t, "refresh")[0] ? KM_SIGN_OK : KM_SIGN_TROUBLE;
    }
    if (http == 429) {
        return KM_SIGN_LOCKED;
    }
    if (http == 400 || http == 401 || http == 403) {
        // Too many tries in a short time are answered as a wrong password,
        // as far as anyone has seen. In case the service ever says more:
        char why[64];
        km_v3_error(root, why, sizeof(why));
        return says(why, "tooMany") || says(why, "too many") || says(why, "rateLimit") || says(why, "rate limit") ||
                       says(why, "locked")
                   ? KM_SIGN_LOCKED
                   : KM_SIGN_REFUSED;
    }
    return http == 500 ? KM_SIGN_COUNTRY : KM_SIGN_TROUBLE;
}

int32_t km_jwt_life(const char *token)
{
    const char *a = token ? strchr(token, '.') : NULL;
    const char *b = a ? strchr(a + 1, '.') : NULL;
    if (!b || b - a < 2 || b - a > 4096) {
        return -1;
    }
    size_t n = (size_t)(b - a - 1);
    char *in = malloc(n + 4);
    uint8_t *out = malloc(n + 1);
    int32_t life = -1;
    if (in && out) {
        for (size_t i = 0; i < n; i++) {
            char c = a[1 + i];
            in[i] = c == '-' ? '+' : c == '_' ? '/' : c;
        }
        size_t m = n, len = 0;
        while (m % 4) {
            in[m++] = '=';
        }
        if (kb_base64_decode(out, n + 1, &len, in, m) && len) {
            cJSON *o = km_json((char *)out, len);
            double iat = number(o, "iat"), exp = number(o, "exp");
            if (exp - iat > 0 && exp - iat < 400.0 * 86400) {
                life = (int32_t)(exp - iat);
            }
            cJSON_Delete(o);
        }
    }
    free(in);
    free(out);
    return life;
}

// ---- The US cloud (v3) --------------------------------------------------------------------

int km_v3_sites(const cJSON *root, char ids[][KM_SITE_LEN], int max)
{
    int n = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, list(root))
    {
        const char *id = text(e, "id");
        if (n < max && km_url_safe(id) && strlen(id) < KM_SITE_LEN) {
            strcpy(ids[n++], id);
        }
    }
    return n;
}

int km_v3_zones(const cJSON *root, km_rec_t *out, int n, int max)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, list(root))
    {
        const cJSON *a = item(e, "adapter");
        const char *serial = text(a, "deviceSerial");
        // A simulated unit is the app's demo.
        if (n >= max || !serial[0] || strlen(serial) >= KM_SERIAL_LEN || flag(a, "isSimulator")) {
            continue;
        }
        km_rec_t *r = &out[n++];
        memset(r, 0, sizeof(*r));
        strcpy(r->serial, serial);
        km_copy(r->name, sizeof(r->name), text(e, "name"));
        r->headless = flag(a, "isHeadless");
    }
    return n;
}

bool km_v3_device(const cJSON *root, km_state_t *st, char model[KM_MODEL_LEN])
{
    km_state_init(st);
    model[0] = '\0';
    const char *mode = text(root, "operationMode");
    if (!mode[0]) {
        return false;
    }
    st->placeholder = !strcasecmp(mode, "unset");
    if (st->placeholder) {
        return true;
    }
    bool off, prev_off;
    st->mode = mode_of(mode, &off);
    st->prev_mode = mode_of(text(root, "previousOperationMode"), &prev_off);
    double power = number(root, "power");
    st->power = isnan(power) ? !off : power != 0;
    if (off && st->power) {
        odd(st, "mode", "off with power on");
        st->power = false;
    } else if (st->power && st->mode < 0) {
        odd(st, "mode", mode);
    }
    if (!st->power) {
        st->prev_mode = st->mode >= 0 ? st->mode : st->prev_mode;
        st->mode = -1;
    }
    st->cool = celsius(root, "spCool");
    st->heat = celsius(root, "spHeat");
    st->room = celsius(root, "roomTemp");
    st->humidity = (float)number(root, "humidity");
    read_words(root, "fanSpeed", "airDirection", st);
    const cJSON *real = item(root, "realValues");
    st->pending_cool = item(real, "spCool") != NULL;
    st->pending_heat = item(real, "spHeat") != NULL;
    st->connected = flag3(root, "connected") != 0;
    st->updated_s = km_iso_time(text(root, "updatedAt"));
    km_copy(model, KM_MODEL_LEN, text(root, "modelNumber"));
    return true;
}

bool km_v3_limits(const cJSON *root, km_limits_t *lim, char mac[KM_MAC_LEN], char fw[KM_FW_LEN])
{
    km_limits_init(lim);
    mac[0] = fw[0] = '\0';
    if (!cJSON_IsObject(root)) {
        return false;
    }
    lim->min_cool = celsius(root, "minSetPoint");
    lim->max_heat = celsius(root, "maxSetPoint");
    km_mac(text(root, "mac"), mac);
    km_copy(fw, KM_FW_LEN, text(root, "firmwareVersion"));
    return true;
}

// The last guard of the rule in kumo_model.h: nothing without a mode for a
// unit that isn't known to be on.
static bool sendable(const km_want_t *w)
{
    uint8_t values = KM_W_MODE | KM_W_COOL | KM_W_HEAT | KM_W_FAN | KM_W_VANE;
    return (w->mask & KM_W_OFF) || ((w->mask & values) && ((w->mask & KM_W_MODE) || w->unit_on));
}

char *km_v3_command(const char *serial, const km_want_t *w)
{
    if (!sendable(w)) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "deviceSerial", serial);
    cJSON *c = cJSON_AddObjectToObject(o, "commands");
    if (w->mask & KM_W_OFF) {
        cJSON_AddStringToObject(c, "operationMode", "off");
        return print(o);
    }
    if (w->mask & KM_W_MODE) {
        cJSON_AddStringToObject(c, "operationMode", MODE_WORDS[w->mode]);
    }
    if (w->mask & KM_W_COOL) {
        cJSON_AddNumberToObject(c, "spCool", w->cool);
    }
    if (w->mask & KM_W_HEAT) {
        cJSON_AddNumberToObject(c, "spHeat", w->heat);
    }
    if (w->mask & KM_W_FAN) {
        cJSON_AddStringToObject(c, "fanSpeed", FAN_WORDS[w->fan]);
    }
    if (w->mask & KM_W_VANE) {
        cJSON_AddStringToObject(c, "airDirection", VANE_WORDS[w->vane]);
    }
    return print(o);
}

void km_v3_error(const cJSON *root, char *out, size_t cap)
{
    // A string; an object keyed by "commands"; or an object keyed by the
    // serial with a list of names under "commands".
    const cJSON *e = item(root, "error");
    for (int depth = 0; depth < 5 && e && !cJSON_IsString(e); depth++) {
        const cJSON *c = item(e, "commands");
        e = c ? c : e->child;
    }
    const char *s = cJSON_GetStringValue(e);
    km_copy(out, cap, s ? s : "");
    for (char *p = out; *p; p++) {
        *p = *p >= 0x20 && *p < 0x7F ? *p : '?';
    }
}

// ---- The Canadian cloud (v2) --------------------------------------------------------------

char *km_v2_query(const char *token, const char *serial)
{
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateString(token));
    cJSON *s = cJSON_CreateArray();
    cJSON_AddItemToArray(s, cJSON_CreateString(serial));
    cJSON_AddItemToArray(a, s);
    return print(a);
}

char *km_v2_command(const char *token, const char *serial, const km_want_t *w)
{
    if (!sendable(w)) {
        return NULL;
    }
    cJSON *a = cJSON_CreateArray();
    cJSON_AddItemToArray(a, cJSON_CreateString(token));
    cJSON *units = cJSON_CreateObject();
    cJSON_AddItemToArray(a, units);
    cJSON *c = cJSON_AddObjectToObject(units, serial);
    if (w->mask & KM_W_OFF) {
        cJSON_AddNumberToObject(c, "power", 0);
        cJSON_AddNumberToObject(c, "operationMode", V2_OFF);
        return print(a);
    }
    if (w->mask & KM_W_MODE) {
        cJSON_AddNumberToObject(c, "power", 1);
        cJSON_AddNumberToObject(c, "operationMode", V2_MODE[w->mode]);
    }
    if (w->mask & KM_W_COOL) {
        cJSON_AddNumberToObject(c, "spCool", w->cool);
    }
    if (w->mask & KM_W_HEAT) {
        cJSON_AddNumberToObject(c, "spHeat", w->heat);
    }
    if (w->mask & KM_W_FAN) {
        cJSON_AddNumberToObject(c, "fanSpeed", V2_FAN[w->fan]);
    }
    if (w->mask & KM_W_VANE) {
        cJSON_AddNumberToObject(c, "airDirection", V2_VANE[w->vane]);
    }
    return print(a);
}

// A refused token: HTTP 401 or 403, null, or an array that starts false.
static bool v2_token_refused(int http, const cJSON *root)
{
    return http == 401 || http == 403 ||
           (http == 200 && (cJSON_IsNull(root) || (cJSON_IsArray(root) && cJSON_IsFalse(root->child))));
}

km_v2_t km_v2_status(int http, const cJSON *root, km_state_t *st)
{
    km_state_init(st);
    if (v2_token_refused(http, root)) {
        return KM_V2_TOKEN;
    }
    const cJSON *s = cJSON_GetArrayItem(cJSON_GetArrayItem(cJSON_GetArrayItem(root, 2), 0), 0);
    double mode = number(s, "operation_mode");
    if (http != 200 || !cJSON_IsObject(s) || isnan(mode)) {
        return KM_V2_ODD;
    }
    // 33 and 35 are auto while it heats or cools.
    int m = mode == 33 || mode == 35 ? 8 : (int)mode;
    for (int i = 0; i < KB_MODE_COUNT; i++) {
        if (V2_MODE[i] == m) {
            st->mode = (int8_t)i;
        }
    }
    double power = number(s, "power");
    st->power = m != V2_OFF && (isnan(power) || power != 0);
    if (st->power && st->mode < 0) {
        char w[12];
        snprintf(w, sizeof(w), "%d", m);
        odd(st, "mode", w);
    }
    if (!st->power) {
        st->prev_mode = st->mode;
        st->mode = -1;
    }
    st->cool = celsius(s, "sp_cool");
    st->heat = celsius(s, "sp_heat");
    st->room = celsius(s, "room_temp");
    st->humidity = (float)number(s, "humidity");
    double fan = number(s, "fan_speed"), vane = number(s, "air_direction");
    for (int i = 1; i < COUNT(V2_FAN); i++) {
        st->fan = V2_FAN[i] == fan ? (uint8_t)i : st->fan;
    }
    for (int i = 1; i < COUNT(V2_VANE); i++) {
        st->vane = V2_VANE[i] == vane ? (uint8_t)i : st->vane;
    }
    double silent = number(s, "seconds_since_contact");
    st->silent_s = silent >= 0 && silent < 1e9 ? (int32_t)silent : -1;
    return KM_V2_OK;
}

km_v2_t km_v2_taken(int http, const cJSON *root)
{
    if (v2_token_refused(http, root)) {
        return KM_V2_TOKEN;
    }
    return http == 200 && cJSON_IsArray(root) && cJSON_IsTrue(root->child) ? KM_V2_OK : KM_V2_ODD;
}

// ---- The local interface ------------------------------------------------------------------

const cJSON *km_local_reply(char *s, size_t len, const char *a, const char *b, cJSON **root, km_local_t *res,
                            char *why, size_t why_len)
{
    *root = NULL;
    // Out of memory can be reported anywhere inside an answer.
    if (says(s, "__no_memory") || says(s, "serializer_error")) {
        *res = KM_LOCAL_MEMORY;
        snprintf(why, why_len, "The adapter is short of memory");
        return NULL;
    }
    cJSON *o = km_json(s, len);
    const char *e = text(o, "_api_error");
    const cJSON *r = item(item(item(o, "r"), a), b);
    if (e[0]) {
        *res = !strcmp(e, "device_authentication_error") ? KM_LOCAL_REFUSED
               : says(e, "__set_")                       ? KM_LOCAL_VALUE
                                                         : KM_LOCAL_ODD;
        km_copy(why, why_len, *res == KM_LOCAL_REFUSED ? "The adapter refused its password" : e);
    } else if (says(s, "__set_no_such_option") || says(s, "__set_out_of_bounds")) {
        *res = KM_LOCAL_VALUE;
        snprintf(why, why_len, "The unit doesn't take that value");
    } else if (!cJSON_IsObject(r)) {
        *res = KM_LOCAL_ODD;
        snprintf(why, why_len, "%s", o ? "Nothing usable in the answer" : "Answer not readable");
    } else {
        *res = KM_LOCAL_OK;
        *root = o;
        return r;
    }
    cJSON_Delete(o);
    return NULL;
}

bool km_local_state(const cJSON *s, km_state_t *st)
{
    km_state_init(st);
    const char *mode = text(s, "mode");
    if (!mode[0]) {
        return false;
    }
    bool off;
    st->mode = mode_of(mode, &off);
    st->power = !off;
    if (!off && st->mode < 0) {
        odd(st, "mode", mode);
    }
    st->cool = celsius(s, "spCool");
    st->heat = celsius(s, "spHeat");
    st->room = celsius(s, "roomTemp");
    read_words(s, "fanSpeed", "vaneDir", st);
    return true;
}

void km_local_limits(const cJSON *adapter, km_limits_t *lim)
{
    km_limits_init(lim);
    lim->min_cool = celsius(adapter, "userMinCoolSetPoint");
    lim->max_heat = celsius(adapter, "userMaxHeatSetPoint");
    lim->auto_prevented = flag(adapter, "autoModePrevention");
    lim->no_dry = flag3(adapter, "userHasModeDry") == 0;
    lim->no_heat = flag3(adapter, "userHasModeHeat") == 0;
}

float km_local_humidity(const cJSON *node)
{
    double h = number(node, "indoorHumid");
    if (isnan(h) && text(node, "uuid")[0]) {
        h = number(node, "humidity");
    }
    return h > 0 && h <= 100 ? (float)h : NAN;
}

char *km_local_command(const km_want_t *w, int fans)
{
    if (!sendable(w)) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON *s = cJSON_AddObjectToObject(cJSON_AddObjectToObject(cJSON_AddObjectToObject(o, "c"), "indoorUnit"),
                                       "status");
    if (w->mask & KM_W_OFF) {
        cJSON_AddStringToObject(s, "mode", "off");
        return print(o);
    }
    if (w->mask & KM_W_MODE) {
        cJSON_AddStringToObject(s, "mode", MODE_WORDS[w->mode]);
    }
    if (w->mask & KM_W_COOL) {
        cJSON_AddNumberToObject(s, "spCool", w->cool);
    }
    if (w->mask & KM_W_HEAT) {
        cJSON_AddNumberToObject(s, "spHeat", w->heat);
    }
    if (w->mask & KM_W_FAN) {
        // The one client known to have met four speeds writes "Low".
        cJSON_AddStringToObject(s, "fanSpeed", w->fan == KM_FAN_LOW && fans == 4 ? "Low" : FAN_WORDS[w->fan]);
    }
    if (w->mask & KM_W_VANE) {
        cJSON_AddStringToObject(s, "vaneDir", VANE_WORDS[w->vane]);
    }
    return print(o);
}

// ---- Capabilities and mapping --------------------------------------------------------------

static const km_range_t NO_RANGE = {NAN, NAN};

void km_profile_init(km_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    p->auto_flag = -1;
    p->dry_target = true;
    p->cool_r = p->heat_r = p->auto_r = NO_RANGE;
}

void km_limits_init(km_limits_t *lim)
{
    memset(lim, 0, sizeof(*lim));
    lim->min_cool = lim->max_heat = NAN;
    lim->auto_on = -1;
}

static km_range_t range_of(const cJSON *min, const cJSON *max, const char *key)
{
    km_range_t r = {celsius(min, key), celsius(max, key)};
    return r.min >= 5 && r.max <= 40 && r.min < r.max ? r : NO_RANGE;
}

bool km_profile(const cJSON *root, km_profile_t *p)
{
    km_profile_init(p);
    const cJSON *o = cJSON_IsArray(root) ? root->child : root;
    if (!cJSON_IsObject(o) || !o->child) {
        return false;
    }
    const cJSON *min = item(o, "minimumSetPoints"), *max = item(o, "maximumSetPoints");
    p->ranges = cJSON_IsObject(min) && cJSON_IsObject(max);
    p->cool_r = range_of(min, max, "cool");
    p->heat_r = range_of(min, max, "heat");
    p->auto_r = range_of(min, max, "auto");
    p->dry = flag(o, "hasModeDry");
    p->vent = flag(o, "hasModeVent");
    int8_t heat = flag3(o, "hasModeHeat");
    p->heat = heat < 0 ? !isnan(p->heat_r.min) : heat > 0;
    p->auto_flag = flag3(o, "hasModeAuto");
    double fans = number(o, "numberOfFanSpeeds");
    p->fans = fans > 0 && fans < 100 ? (uint8_t)fans : 0;
    p->fan_auto = flag(o, "hasFanSpeedAuto");
    p->vane_swing = flag(o, "hasVaneSwing");
    p->dry_target = flag3(o, "usesSetPointInDryMode") != 0;
    return true;
}

// Narrow a mode's range by the person's limits, unless that leaves nothing.
static km_range_t narrowed(km_range_t r, float lo, float hi)
{
    km_range_t n = r;
    n.min = !isnan(lo) && lo > n.min ? lo : n.min;
    n.max = !isnan(hi) && hi < n.max ? hi : n.max;
    return n.max - n.min >= 1 ? n : r;
}

void km_caps_make(const km_profile_t *p, const km_limits_t *lim, km_caps_t *caps)
{
    memset(caps, 0, sizeof(*caps));
    km_range_t cool = isnan(p->cool_r.min) ? (km_range_t){COOL_MIN, RANGE_MAX} : p->cool_r;
    km_range_t heat = isnan(p->heat_r.min) ? (km_range_t){HEAT_MIN, RANGE_MAX} : p->heat_r;
    bool has_auto_r = !isnan(p->auto_r.min);
    km_range_t autom = has_auto_r ? p->auto_r : (km_range_t){COOL_MIN, RANGE_MAX};

    // There is no flag for cooling or auto: the setpoint maps name them.
    bool has_cool = !p->ranges || !isnan(p->cool_r.min);
    bool has_auto;
    if (lim->auto_on >= 0) {
        has_auto = lim->auto_on > 0;
    } else {
        // Installers set the prevention on units that do have auto; only
        // one without setpoints for it then really has none.
        has_auto = has_auto_r || (p->auto_flag > 0 && !lim->auto_prevented);
    }
    caps->modes = (uint8_t)((has_cool ? KB_MODE_BIT(KB_MODE_COOL) : 0) | (has_auto ? KB_MODE_BIT(KB_MODE_AUTO) : 0) |
                            (p->heat && !lim->no_heat ? KB_MODE_BIT(KB_MODE_HEAT) : 0) |
                            (p->dry && !lim->no_dry ? KB_MODE_BIT(KB_MODE_DRY) : 0) |
                            (p->vent ? KB_MODE_BIT(KB_MODE_FAN) : 0));
    caps->cool = narrowed(cool, lim->min_cool, NAN);
    caps->heat = narrowed(heat, NAN, lim->max_heat);
    caps->autom = narrowed(autom, lim->min_cool, lim->max_heat);
    // One speed is no choice. Two haven't been seen; the three words a
    // three-speed unit takes are the safest for them.
    caps->fans = p->fans <= 1 ? 0 : p->fans <= 3 ? 3 : p->fans == 4 ? 4 : 5;
    caps->fan_auto = caps->fans && p->fan_auto;
    caps->swing = p->vane_swing;
    caps->dry_target = p->dry_target;
}

void km_caps_default(km_caps_t *caps)
{
    km_profile_t p;
    km_limits_t lim;
    km_profile_init(&p);
    km_limits_init(&lim);
    p.dry = p.heat = p.vent = p.fan_auto = p.vane_swing = true;
    p.auto_flag = 1;
    p.fans = 5;
    km_caps_make(&p, &lim, caps);
}

static cJSON *pair_json(km_range_t r)
{
    const float v[2] = {r.min, r.max};
    return cJSON_CreateFloatArray(v, 2);
}

cJSON *km_caps_to_json(const km_caps_t *caps)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "modes", caps->modes);
    cJSON_AddNumberToObject(o, "fans", caps->fans);
    cJSON_AddBoolToObject(o, "fan_auto", caps->fan_auto);
    cJSON_AddBoolToObject(o, "swing", caps->swing);
    cJSON_AddBoolToObject(o, "dry_target", caps->dry_target);
    cJSON_AddBoolToObject(o, "humidity", caps->humidity);
    cJSON_AddItemToObject(o, "cool", pair_json(caps->cool));
    cJSON_AddItemToObject(o, "heat", pair_json(caps->heat));
    cJSON_AddItemToObject(o, "auto", pair_json(caps->autom));
    return o;
}

static km_range_t pair_read(const cJSON *o, const char *key, km_range_t def)
{
    const cJSON *a = item(o, key);
    double lo = number_of(cJSON_GetArrayItem(a, 0)), hi = number_of(cJSON_GetArrayItem(a, 1));
    return lo >= 5 && hi <= 40 && lo < hi ? (km_range_t){(float)lo, (float)hi} : def;
}

bool km_caps_from_json(const cJSON *o, km_caps_t *caps)
{
    km_caps_default(caps);
    double modes = number(o, "modes"), fans = number(o, "fans");
    if (!(modes >= 1) || modes >= (1 << KB_MODE_COUNT)) {
        return false;
    }
    caps->modes = (uint8_t)modes;
    caps->fans = fans == 0 || (fans >= 3 && fans <= 5) ? (uint8_t)fans : 3;
    caps->fan_auto = caps->fans && flag(o, "fan_auto");
    caps->swing = flag(o, "swing");
    caps->dry_target = flag3(o, "dry_target") != 0;
    caps->humidity = flag(o, "humidity");
    caps->cool = pair_read(o, "cool", caps->cool);
    caps->heat = pair_read(o, "heat", caps->heat);
    caps->autom = pair_read(o, "auto", caps->autom);
    return true;
}

static bool range_same(km_range_t a, km_range_t b)
{
    return fabsf(a.min - b.min) < 0.01f && fabsf(a.max - b.max) < 0.01f;
}

bool km_caps_same(const km_caps_t *a, const km_caps_t *b)
{
    return a->modes == b->modes && a->fans == b->fans && a->fan_auto == b->fan_auto && a->swing == b->swing &&
           a->dry_target == b->dry_target && a->humidity == b->humidity && range_same(a->cool, b->cool) &&
           range_same(a->heat, b->heat) && range_same(a->autom, b->autom);
}

uint8_t km_fan_to_kb(uint8_t fan, int fans)
{
    if (fan == KM_FAN_UNKNOWN || fan > KM_FAN_SUPER_POWERFUL || !fans) {
        return 0xFF;
    }
    if (fan == KM_FAN_AUTO) {
        return KB_FAN_AUTO;
    }
    if (fans >= 5) {
        return fan == KM_FAN_SUPER_QUIET ? KB_FAN_QUIET : KB_FAN_LEVEL(fan - KM_FAN_SUPER_QUIET);
    }
    // Fewer speeds: the outer words fall back to the nearest one there is.
    int level = fan <= KM_FAN_QUIET ? 1 : fan - KM_FAN_QUIET + 1;
    return KB_FAN_LEVEL(level > fans ? fans : level);
}

uint8_t km_fan_from_kb(uint8_t fan, int fans)
{
    if (fan == KB_FAN_AUTO) {
        return KM_FAN_AUTO;
    }
    if (fan == KB_FAN_QUIET) {
        return fans >= 5 ? KM_FAN_SUPER_QUIET : KM_FAN_QUIET;
    }
    int level = fan - KB_FAN_L1 + 1;
    int most = fans >= 5 ? 4 : fans;
    level = level > most ? most : level;
    return (uint8_t)(KM_FAN_QUIET + level - 1);
}

static float floor_half(float t)
{
    return floorf(t * 2 + 0.001f) / 2;
}

float km_band_middle(float heat, float cool)
{
    return floorf((heat + cool) + 0.501f) / 2; // halves of a step go up
}

void km_band(float target, float width, km_range_t r, float *heat, float *cool)
{
    float w = floor_half(width);
    w = w < KM_BAND_MIN ? KM_BAND_MIN : w;
    float h = floor_half(roundf(target * 2) / 2 - w / 2), c = h + w;
    // Moved into the range auto has, not made narrower.
    if (c > r.max) {
        h -= c - r.max;
        c = r.max;
    }
    if (h < r.min) {
        c += r.min - h;
        h = r.min;
    }
    c = c > r.max ? r.max : c;
    *heat = h;
    *cool = c;
}

void km_to_kb(const km_state_t *st, const km_caps_t *caps, kb_state_t *state, kb_caps_t *kc)
{
    state->power = st->power;
    if (st->mode >= 0) {
        state->mode = (uint8_t)st->mode;
    }
    bool has_heat = caps->modes & KB_MODE_BIT(KB_MODE_HEAT), has_auto = caps->modes & KB_MODE_BIT(KB_MODE_AUTO);
    bool has_dry = (caps->modes & KB_MODE_BIT(KB_MODE_DRY)) && caps->dry_target;
    state->setpoint[KB_MODE_COOL] = st->cool;
    state->setpoint[KB_MODE_DRY] = has_dry ? st->cool : NAN;
    state->setpoint[KB_MODE_HEAT] = has_heat ? st->heat : NAN;
    state->setpoint[KB_MODE_AUTO] = !has_auto          ? NAN
                                    : !isnan(st->mid) ? st->mid
                                                      : km_band_middle(st->heat, st->cool);
    state->setpoint[KB_MODE_FAN] = NAN;
    uint8_t fan = km_fan_to_kb(st->fan, caps->fans);
    if (fan != 0xFF) {
        state->fan = fan;
    }
    if (st->vane != KM_VANE_UNKNOWN) {
        state->swing_v = st->vane == KM_VANE_SWING;
    }
    state->swing_h = false;
    state->room_temp = st->room;
    state->humidity = st->humidity > 0 && st->humidity <= 100 ? st->humidity : NAN;
    // `standby` might tell, but its two known readings contradict each other.
    state->compressor = KB_COMPRESSOR_UNKNOWN;

    kc->modes = caps->modes;
    kc->fan_control = caps->fans > 0;
    kc->fan_auto = caps->fan_auto;
    kc->fan_quiet = caps->fans == 5;
    kc->fan_levels = caps->fans == 5 ? 4 : caps->fans;
    kc->swing_v = caps->swing;
    kc->swing_h = false;
    kc->room_temp = true;
    kc->outdoor_temp = false;
    kc->humidity = caps->humidity;
    float lo = NAN, hi = NAN;
    const km_range_t *const r[] = {&caps->cool, &caps->heat, &caps->autom};
    const bool on[] = {caps->modes & KB_MODE_BIT(KB_MODE_COOL), has_heat, has_auto};
    for (int i = 0; i < COUNT(on); i++) {
        if (on[i]) {
            lo = isnan(lo) || r[i]->min < lo ? r[i]->min : lo;
            hi = isnan(hi) || r[i]->max > hi ? r[i]->max : hi;
        }
    }
    kc->setpoint_min = isnan(lo) ? COOL_MIN : lo;
    kc->setpoint_max = isnan(hi) ? RANGE_MAX : hi;
    kc->setpoint_step = 0.5f;
}

// ---- The account document's units --------------------------------------------------------------

static const cJSON *unit_by_serial(const cJSON *units, const char *serial)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, list(units))
    {
        if (!strcasecmp(text(e, "s"), serial)) {
            return e;
        }
    }
    return NULL;
}

static void put(cJSON *o, const char *key, cJSON *v)
{
    if (!v) {
        return;
    }
    if (item(o, key)) {
        cJSON_ReplaceItemInObjectCaseSensitive(o, key, v);
    } else {
        cJSON_AddItemToObject(o, key, v);
    }
}

static void put_text(cJSON *o, const char *key, const char *v)
{
    if (v[0]) {
        put(o, key, cJSON_CreateString(v));
    }
}

static void put_mark(cJSON *o, const char *key, bool on)
{
    if (on) {
        put(o, key, cJSON_CreateNumber(1));
    } else {
        cJSON_DeleteItemFromObjectCaseSensitive(o, key);
    }
}

cJSON *km_units_merge(const cJSON *old, const km_rec_t *recs, int n, const km_pair_t *proved, int n_proved, int max)
{
    cJSON *out = cJSON_CreateArray();
    int count = 0;
    for (int i = 0; out && i < n && count < max; i++) {
        const km_rec_t *r = &recs[i];
        const cJSON *had = unit_by_serial(old, r->serial);
        // A copy of the stored entry, so keys of other versions stay.
        cJSON *u = had ? cJSON_Duplicate(had, true) : cJSON_CreateObject();
        if (!u) {
            break;
        }
        put_text(u, "s", r->serial);
        put_text(u, "n", r->name);
        put_text(u, "m", r->mac);
        const char *p = r->pass, *c = r->crypto;
        for (int k = 0; k < n_proved; k++) {
            if (!strcasecmp(proved[k].serial, r->serial)) {
                p = proved[k].pass;
                c = proved[k].crypto;
            }
        }
        if (p[0] && c[0]) {
            put_text(u, "p", p);
            put_text(u, "c", c);
        }
        put_mark(u, "x", r->headless);
        put_mark(u, "g", false);
        if (r->has_caps) {
            put(u, "caps", km_caps_to_json(&r->caps));
        }
        cJSON_AddItemToArray(out, u);
        count++;
    }
    const cJSON *e;
    cJSON_ArrayForEach(e, list(old))
    {
        const char *s = text(e, "s");
        if (count < max && s[0] && text(e, "p")[0] && text(e, "c")[0] && !unit_by_serial(out, s)) {
            cJSON *u = cJSON_Duplicate(e, true);
            if (u) {
                put_mark(u, "g", true);
                cJSON_AddItemToArray(out, u);
                count++;
            }
        }
    }
    return out;
}

int km_units_read(const cJSON *units, km_rec_t *out, int max)
{
    int n = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, list(units))
    {
        const char *s = text(e, "s"), *p = text(e, "p"), *c = text(e, "c");
        if (n >= max || !s[0] || strlen(s) >= KM_SERIAL_LEN) {
            continue;
        }
        km_rec_t *r = &out[n++];
        memset(r, 0, sizeof(*r));
        strcpy(r->serial, s);
        km_copy(r->name, sizeof(r->name), text(e, "n"));
        km_mac(text(e, "m"), r->mac);
        if (p[0] && c[0] && strlen(p) < sizeof(r->pass) && strlen(c) < sizeof(r->crypto)) {
            strcpy(r->pass, p);
            strcpy(r->crypto, c);
        }
        r->headless = flag(e, "x");
        r->gone = flag(e, "g");
        r->has_caps = km_caps_from_json(item(e, "caps"), &r->caps);
    }
    return n;
}
