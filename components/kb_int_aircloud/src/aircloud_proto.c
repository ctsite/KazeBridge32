// SPDX-License-Identifier: GPL-3.0-or-later

#include "aircloud_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Targets to assume where the cloud names none, °C.
#define TARGET_MIN 16.0f
#define TARGET_MAX 32.0f
#define TARGET_COOL 26.0f
#define TARGET_HEAT 22.0f
// The upper end every unit is sure to take: some stop at 30.
#define TARGET_SAFE_MAX 30.0f
// Around what an offset is taken when a target is needed for one of an
// unknown reference.
#define AUTO_CENTRE 25.0f
#define OFFSET_LIMIT 5.0f               // a value up to this is an offset, not a temperature
#define TEMP_LOW 10.0f                  // from here on it is a temperature

#define BIT_OF(i) (1u << (i))
#define FANS_USUAL (BIT_OF(AG_FAN_AUTO) | BIT_OF(AG_FAN_LV1) | BIT_OF(AG_FAN_LV2) | BIT_OF(AG_FAN_LV3) | \
                    BIT_OF(AG_FAN_LV4) | BIT_OF(AG_FAN_LV5))

static const char *const MODE_WORDS[AG_MODE_COUNT] = {
    [AG_MODE_AUTO] = "AUTO", [AG_MODE_COOL] = "COOLING", [AG_MODE_HEAT] = "HEATING",
    [AG_MODE_DRY] = "DRY",   [AG_MODE_FAN] = "FAN",      [AG_MODE_DRY_COOL] = "DRY_COOL",
};

static const char *const FAN_WORDS[AG_FAN_COUNT] = {
    [AG_FAN_AUTO] = "AUTO", [AG_FAN_LV1] = "LV1", [AG_FAN_LV2] = "LV2", [AG_FAN_LV3] = "LV3",
    [AG_FAN_LV4] = "LV4",   [AG_FAN_LV5] = "LV5", [AG_FAN_LV6] = "LV6", [AG_FAN_LVA] = "LVA",
    [AG_FAN_NOWIND] = "NOWIND",
};

// ---- Reading -------------------------------------------------------------------

static const cJSON *item(const cJSON *o, const char *key)
{
    return cJSON_IsObject(o) ? cJSON_GetObjectItemCaseSensitive(o, key) : NULL;
}

static const cJSON *either(const cJSON *o, const char *a, const char *b)
{
    const cJSON *v = item(o, a);
    return v ? v : item(o, b);
}

static double number(const cJSON *v)
{
    if (cJSON_IsNumber(v)) {
        return v->valuedouble;
    }
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) {
        char *end;
        double d = strtod(v->valuestring, &end);
        return *end == '\0' && isfinite(d) ? d : NAN;
    }
    return NAN;
}

static float number_in(const cJSON *v, double lo, double hi)
{
    double d = number(v);
    return d >= lo && d <= hi ? (float)d : NAN;
}

static int int_in(const cJSON *v, int lo, int hi, int absent)
{
    double d = number(v);
    return d >= lo && d <= hi ? (int)d : absent;
}

// The cloud's ids are integers, larger than an int may hold.
static int64_t id_of(const cJSON *v)
{
    double d = number(v);
    return d >= 1 && d <= 9007199254740991.0 && d == floor(d) ? (int64_t)d : 0;
}

static bool flag_of(const cJSON *v, bool absent)
{
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : absent;
}

// A string cut to fit, in whole UTF-8 characters.
static void copy_text(const cJSON *v, char *out, size_t len)
{
    out[0] = '\0';
    if (!cJSON_IsString(v) || !v->valuestring) {
        return;
    }
    size_t n = strlen(v->valuestring);
    if (n >= len) {
        n = len - 1;
        while (n > 0 && ((unsigned char)v->valuestring[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    memcpy(out, v->valuestring, n);
    out[n] = '\0';
}

// A word of the protocol in upper case, "" when it is none. It goes back
// out in commands, so nothing but such characters is taken.
static void copy_word(const cJSON *v, char out[AG_WORD_LEN])
{
    out[0] = '\0';
    const char *s = cJSON_GetStringValue(v);
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n >= AG_WORD_LEN) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!isalnum(c) && c != '_') {
            out[0] = '\0';
            return;
        }
        out[i] = (char)toupper(c);
    }
    out[n] = '\0';
}

static int word_index(const char *word, const char *const *words, int n)
{
    for (int i = 0; word && i < n; i++) {
        if (!strcmp(word, words[i])) {
            return i;
        }
    }
    return -1;
}

ag_mode_t ag_mode_of(const char *word)
{
    return (ag_mode_t)word_index(word, MODE_WORDS, AG_MODE_COUNT);
}

ag_fan_t ag_fan_of(const char *word)
{
    return (ag_fan_t)word_index(word, FAN_WORDS, AG_FAN_COUNT);
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

static void wipe_free(char *s)
{
    if (s) {
        memset(s, 0, strlen(s));
        free(s);
    }
}

static char *print_delete(cJSON *o)
{
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

// ---- Clouds --------------------------------------------------------------------

static const struct {
    const char *name, *base;
} CLOUDS[AG_CLOUD_COUNT] = {
    [AG_CLOUD_GLOBAL] = {"global", "https://api-global-prod.aircloudhome.com"},
    [AG_CLOUD_JAPAN] = {"japan", "https://api-kuma.aircloudhome.com"},
};

const char *ag_cloud_name(ag_cloud_t c)
{
    return CLOUDS[c].name;
}

int ag_cloud_from_name(const char *name)
{
    for (int i = 0; name && i < AG_CLOUD_COUNT; i++) {
        if (!strcmp(name, CLOUDS[i].name)) {
            return i;
        }
    }
    return -1;
}

const char *ag_cloud_base(ag_cloud_t c)
{
    return CLOUDS[c].base;
}

// ---- Refusals ------------------------------------------------------------------

// Words for the log: cut, printable ASCII, and nothing that looks like an
// email address.
static void copy_reason(const cJSON *v, char out[AG_WHY_LEN])
{
    out[0] = '\0';
    const char *s = cJSON_GetStringValue(v);
    if (!s || strchr(s, '@')) {
        return;
    }
    size_t n = 0;
    for (; s[n] && n < AG_WHY_LEN - 1; n++) {
        unsigned char c = (unsigned char)s[n];
        if (c < 0x20 || c > 0x7E) {
            break;
        }
        out[n] = (char)c;
    }
    out[n] = '\0';
}

void ag_error_parse(const char *body, ag_error_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (cJSON_IsObject(root)) {
        out->json = true;
        copy_reason(item(root, "errorState"), out->state);
        if (!strcmp(out->state, "NONE")) {
            out->state[0] = '\0';
        }
        copy_reason(item(root, "stackTrace"), out->trace);
        copy_reason(item(root, "type"), out->type);
        copy_reason(item(root, "error"), out->error);
    }
    cJSON_Delete(root);
}

const char *ag_error_text(const ag_error_t *e)
{
    return e->trace[0] ? e->trace : e->state[0] ? e->state : e->type[0] ? e->type : e->error;
}

static bool contains(const char *text, const char *upper)
{
    size_t n = strlen(upper);
    for (; *text; text++) {
        size_t i = 0;
        while (i < n && toupper((unsigned char)text[i]) == upper[i]) {
            i++;
        }
        if (i == n) {
            return true;
        }
    }
    return false;
}

bool ag_is_gate(int status, const char *body)
{
    if (status != 403) {
        return false;
    }
    ag_error_t e;
    ag_error_parse(body, &e);
    // Only a reason of the service's own speaks of the session. The check
    // answers {"error": "FORBIDDEN", "message": "Access Denied"}, and what
    // stands in front of the service answers with a page or with nothing.
    return !e.state[0] && !e.trace[0] && !e.type[0] && (!e.error[0] || contains(e.error, "FORBIDDEN"));
}

// ---- Sign-in -------------------------------------------------------------------

ag_user_t ag_user_read(const char *text, char *out, size_t len)
{
    out[0] = '\0';
    const char *s = text ? text : "";
    while (*s == ' ') {
        s++;
    }
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == ' ') {
        n--;
    }
    if (n == 0 || n >= len) {
        return AG_USER_BAD;
    }
    if (memchr(s, '@', n)) {
        memcpy(out, s, n);
        out[n] = '\0';
        return AG_USER_EMAIL;
    }
    // A number: "+81 90-1234-5678". "00" in front stands for the '+'.
    size_t o = 0;
    int digits = 0;
    bool country = false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c == '+' && o == 0) {
            out[o++] = c;
            country = true;
        } else if (c >= '0' && c <= '9') {
            out[o++] = c;
            digits++;
        } else if (!strchr(" -().", c)) {
            out[0] = '\0';
            return AG_USER_BAD;
        }
    }
    out[o] = '\0';
    if (!country && o > 2 && out[0] == '0' && out[1] == '0') {
        out[0] = '+';
        memmove(out + 1, out + 2, o - 1);
        digits -= 2;
        country = true;
    }
    if (digits < 6) {
        out[0] = '\0';
        return AG_USER_BAD;
    }
    return country ? AG_USER_PHONE : AG_USER_NO_COUNTRY;
}

char *ag_login_body(ag_user_t kind, const char *user, const char *password)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, kind == AG_USER_PHONE ? "mobileNumber" : "email", user);
    cJSON *p = cJSON_AddStringToObject(o, "password", password);
    char *s = cJSON_PrintUnformatted(o);
    if (p) {
        memset(p->valuestring, 0, strlen(p->valuestring));
    }
    cJSON_Delete(o);
    return s;
}

static bool ok(int status)
{
    return status >= 200 && status < 300;
}

ag_login_t ag_login_class(int status, const char *body, bool tokens)
{
    if (ok(status) && tokens) {
        return AG_LOGIN_OK;
    }
    ag_error_t e;
    ag_error_parse(body, &e);
    if (status == 423 || contains(e.state, "LOCK")) {
        return AG_LOGIN_LOCKED;
    }
    if (contains(e.state, "NOT_VERIFIED") || contains(e.state, "UNVERIFIED")) {
        return AG_LOGIN_UNVERIFIED;
    }
    if (status == 429) {
        return AG_LOGIN_LIMITED;
    }
    if (ag_is_gate(status, body)) {
        return AG_LOGIN_BLOCKED;
    }
    if (status == 400 || status == 401 || status == 403 || status == 422 || (ok(status) && e.state[0])) {
        return AG_LOGIN_UNKNOWN;
    }
    return AG_LOGIN_UNREACHABLE;
}

ag_login_t ag_login_choose(ag_login_t first, ag_login_t second)
{
    // From the most telling to the least.
    static const ag_login_t ORDER[] = {AG_LOGIN_OK,      AG_LOGIN_LOCKED,  AG_LOGIN_UNVERIFIED,
                                       AG_LOGIN_LIMITED, AG_LOGIN_BLOCKED, AG_LOGIN_UNREACHABLE};
    for (size_t i = 0; i < sizeof(ORDER) / sizeof(ORDER[0]); i++) {
        if (first == ORDER[i] || second == ORDER[i]) {
            return ORDER[i];
        }
    }
    return AG_LOGIN_UNKNOWN;
}

// ---- Tokens --------------------------------------------------------------------

#define LIFE_MIN_S 60
#define LIFE_MAX_S (400LL * 86400)

static int b64url(char c)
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
    return c == '-' || c == '+' ? 62 : c == '_' || c == '/' ? 63 : -1;
}

// When a JWT was issued and when it ends, 0 for what it doesn't say. Its
// signature is the cloud's business.
static void jwt_times(const char *jwt, int64_t *iat, int64_t *exp)
{
    *iat = *exp = 0;
    const char *p = strchr(jwt, '.');
    const char *end = p ? strchr(++p, '.') : NULL;
    if (!end) {
        return;
    }
    char *json = malloc((size_t)(end - p) * 3 / 4 + 4);
    if (!json) {
        return;
    }
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (; p < end && *p != '='; p++) {
        int v = b64url(*p);
        if (v < 0) {
            n = 0;
            break;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            json[n++] = (char)(acc >> bits);
        }
    }
    json[n] = '\0';
    cJSON *o = cJSON_Parse(json);
    *iat = id_of(item(o, "iat"));
    *exp = id_of(item(o, "exp"));
    cJSON_Delete(o);
    memset(json, 0, n);
    free(json);
}

// A token goes into a header: visible ASCII only.
static bool token_ok(const char *s)
{
    if (!s || !s[0]) {
        return false;
    }
    for (; *s; s++) {
        if (*s <= 0x20 || *s > 0x7E) {
            return false;
        }
    }
    return true;
}

// The answer states lifetimes in milliseconds.
static int64_t life_of(const cJSON *v)
{
    double s = number(v) / 1000.0;
    return s >= LIFE_MIN_S && s <= (double)LIFE_MAX_S ? (int64_t)s : 0;
}

ag_tokens_res_t ag_tokens_parse(const char *body, ag_tokens_t *out)
{
    memset(out, 0, sizeof(*out));
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    const char *a = cJSON_GetStringValue(item(root, "token"));
    const char *r = cJSON_GetStringValue(item(root, "refreshToken"));
    ag_tokens_res_t res = AG_TOKENS_OK;
    if (!token_ok(a) || !token_ok(r)) {
        res = AG_TOKENS_NONE;
    } else if (strlen(a) > AG_TOKEN_MAX || strlen(r) > AG_TOKEN_MAX) {
        res = AG_TOKENS_TOO_LONG;
    } else {
        out->access = dup_str(a);
        out->refresh = dup_str(r);
        if (!out->access || !out->refresh) {
            res = AG_TOKENS_NO_MEMORY;
        }
    }
    if (res == AG_TOKENS_OK) {
        int64_t iat, exp;
        jwt_times(a, &iat, &exp);
        int64_t own = iat && exp - iat >= LIFE_MIN_S && exp - iat <= LIFE_MAX_S ? exp - iat : 0;
        int64_t said = life_of(item(root, "access_token_expires_in"));
        out->life_s = own && said ? (own < said ? own : said) : own ? own : said;
        out->issued = iat;
        jwt_times(r, &iat, &exp);
        out->refresh_until = exp;
        out->refresh_life_s = exp && iat && exp > iat ? exp - iat : life_of(item(root, "refresh_token_expires_in"));
    } else {
        ag_tokens_free(out);
    }
    // The tree holds copies of both.
    if (a) {
        memset((char *)a, 0, strlen(a));
    }
    if (r) {
        memset((char *)r, 0, strlen(r));
    }
    cJSON_Delete(root);
    return res;
}

void ag_tokens_free(ag_tokens_t *t)
{
    wipe_free(t->access);
    wipe_free(t->refresh);
    memset(t, 0, sizeof(*t));
}

int64_t ag_renew_after(const ag_tokens_t *t)
{
    return t->life_s / 2;
}

int64_t ag_renew_at(const ag_tokens_t *t, int64_t now)
{
    int64_t from = t->issued ? t->issued : now;
    return t->life_s && from ? from + t->life_s / 2 : 0;
}

int ag_refresh_days(const ag_tokens_t *t, int64_t now)
{
    if (t->refresh_until && now) {
        return t->refresh_until > now ? (int)((t->refresh_until - now) / 86400) : 0;
    }
    return t->refresh_life_s ? (int)(t->refresh_life_s / 86400) : -1;
}

ag_renew_t ag_renew_class(int status, const char *body, bool tokens)
{
    if (ok(status) && tokens) {
        return AG_RENEW_OK;
    }
    // The refresh token is the only way back in without the person, so it
    // goes only when the cloud itself refuses it.
    return status == 401 || (status == 403 && !ag_is_gate(status, body)) ? AG_RENEW_OVER : AG_RENEW_LATER;
}

int ag_renew_wait_s(int nth)
{
    static const int WAITS[] = {60, 300, 900, 3600};
    int n = (int)(sizeof(WAITS) / sizeof(WAITS[0]));
    return WAITS[nth < 1 ? 0 : nth > n ? n - 1 : nth - 1];
}

// ---- Request budget ------------------------------------------------------------

static const int PACE_S[] = {AG_LIST_EVERY_S, 240, 300};
#define PACE_STEPS ((int)(sizeof(PACE_S) / sizeof(PACE_S[0])))
#define PACE_FORGET_S 3600

int ag_pace_interval(ag_pace_t *p, int64_t now_s)
{
    if (p->step && now_s - p->limited_s >= PACE_FORGET_S) {
        p->step = 0;
    }
    return PACE_S[p->step];
}

int ag_pace_limited(ag_pace_t *p, int retry_after, int64_t now_s)
{
    ag_pace_interval(p, now_s); // an old one no longer counts
    if (p->step < PACE_STEPS - 1) {
        p->step++;
    }
    int wait = retry_after < 0 ? 300 : retry_after < 60 ? 60 : retry_after > 1800 ? 1800 : retry_after;
    p->limited_s = now_s + wait;
    return wait;
}

int ag_retry_after(const char *header)
{
    int v = 0, digits = 0;
    for (const char *p = header ? header : ""; *p; p++) {
        if (*p == ' ') {
            continue;
        }
        if (*p < '0' || *p > '9') {
            return -1; // a date
        }
        if (++digits > 7) {
            return 9999999;
        }
        v = v * 10 + (*p - '0');
    }
    return digits ? v : -1;
}

// ---- Families and units ----------------------------------------------------------

// The array of an answer: bare, or as "result". An empty family list comes
// as null. NULL when the answer holds neither.
static const cJSON *list_of(const cJSON *root, bool *none)
{
    *none = false;
    if (cJSON_IsArray(root)) {
        return root;
    }
    const cJSON *r = item(root, "result");
    *none = r && cJSON_IsNull(r);
    return cJSON_IsArray(r) ? r : NULL;
}

int ag_families_parse(const char *body, int64_t *out, int max)
{
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    bool none;
    const cJSON *list = list_of(root, &none);
    int n = list || none ? 0 : -1;
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        int64_t id = id_of(item(e, "familyId"));
        bool had = id == 0;
        for (int i = 0; i < n && !had; i++) {
            had = out[i] == id;
        }
        if (!had && n < max) {
            out[n++] = id;
        }
    }
    cJSON_Delete(root);
    return n;
}

void ag_local_id(const char *thing, char out[AG_LOCAL_ID_MAX + 1])
{
    char clean[AG_THING_LEN];
    size_t n = 0;
    for (const char *p = thing ? thing : ""; *p && n < sizeof(clean) - 1; p++) {
        unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_') {
            clean[n++] = (char)tolower(c);
        }
    }
    clean[n] = '\0';
    if (n <= AG_LOCAL_ID_MAX) {
        memcpy(out, clean, n + 1);
        return;
    }
    // Too long: the start, then a hash of the whole id (FNV-1a).
    uint32_t h = 2166136261u;
    for (const char *p = thing; *p; p++) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    snprintf(out, AG_LOCAL_ID_MAX + 1, "%.29s-%08x", clean, (unsigned)h);
}

const char *ag_model(const char *cloud_id)
{
    const char *u = strchr(cloud_id, '_');
    return u ? u + 1 : "";
}

static ag_kind_t kind_of(const cJSON *e)
{
    double sys = number(either(e, "SysType", "sysType"));
    if (sys == 1) {
        return AG_KIND_RAC;
    }
    if (sys == 2) {
        return AG_KIND_PAC;
    }
    if (sys == 3) {
        return AG_KIND_YUTAMPO;
    }
    if (sys > 3) {
        return AG_KIND_OTHER;
    }
    // Not stated: the other types give themselves away by fields of their own.
    if (item(e, "boost") || item(e, "boostTemperature")) {
        return AG_KIND_YUTAMPO;
    }
    if (item(e, "iduIndexPosition") || item(e, "indexPosition")) {
        return AG_KIND_PAC;
    }
    return AG_KIND_RAC;
}

static void unit_parse(const cJSON *e, int64_t family, ag_unit_t *u)
{
    memset(u, 0, sizeof(*u));
    const char *thing = cJSON_GetStringValue(item(e, "vendorThingId"));
    u->rac_id = id_of(item(e, "id"));
    if (thing) {
        ag_local_id(thing, u->local);
        copy_text(item(e, "vendorThingId"), u->thing, sizeof(u->thing));
    }
    if (!u->local[0]) {
        // Listed only: the number may change with the next pairing, so no
        // unit may be kept under it.
        u->thing[0] = '\0';
        snprintf(u->local, sizeof(u->local), "id-%lld", (long long)u->rac_id);
    }
    u->family = family;
    copy_text(item(e, "name"), u->name, sizeof(u->name));
    u->kind = kind_of(e);
    u->type = int_in(either(e, "racTypeId", "modelTypeId"), 0, 100000000, -1);
    copy_reason(item(e, "cloudId"), u->cloud_id);
    u->online = flag_of(either(e, "online", "isOnline"), true);
    u->fault = flag_of(item(e, "criticalError"), false);
    copy_word(item(e, "power"), u->mode);
    u->power = !strcmp(u->mode, "ON") ? 1 : !strcmp(u->mode, "OFF") ? 0 : -1;
    copy_word(item(e, "mode"), u->mode);
    copy_word(item(e, "fanSpeed"), u->fan);
    copy_word(item(e, "fanSwing"), u->swing);
    u->idu = number_in(item(e, "iduTemperature"), -10, 60);
    u->rel = number_in(item(e, "relativeTemperature"), -10, 10);
    u->room = number_in(item(e, "roomTemperature"), -50, 80);
    u->humidity = int_in(item(e, "humidity"), 0, 100, -1);
}

int ag_units_parse(const char *body, int64_t family, ag_unit_t *out, int max, int *total)
{
    *total = 0;
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    bool none;
    const cJSON *list = list_of(root, &none);
    int n = list || none ? 0 : -1;
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        if (!cJSON_IsObject(e)) {
            continue;
        }
        (*total)++;
        if (n < max) {
            unit_parse(e, family, &out[n]);
            bool twice = false;
            for (int i = 0; i < n && !twice; i++) {
                twice = !strcmp(out[i].local, out[n].local);
            }
            n += !twice;
        }
    }
    cJSON_Delete(root);
    return n;
}

void ag_unit_fields(const char *body, char *out, size_t len)
{
    size_t n = 0;
    out[0] = '\0';
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    bool none;
    const cJSON *list = list_of(root, &none);
    const cJSON *first = list ? list->child : NULL;
    const cJSON *f;
    cJSON_ArrayForEach(f, first)
    {
        const char *k = f->string ? f->string : "";
        size_t l = strlen(k);
        if (n + l + 2 > len) {
            break;
        }
        n += (size_t)snprintf(out + n, len - n, "%s%s", n ? "," : "", k);
    }
    cJSON_Delete(root);
}

// ---- Capabilities ----------------------------------------------------------------

void ag_caps_default(ag_caps_t *caps)
{
    memset(caps, 0, sizeof(*caps));
    caps->swing_v = true;
    for (int m = 0; m < AG_MODE_COUNT; m++) {
        ag_mode_caps_t *c = &caps->m[m];
        c->present = m != AG_MODE_DRY_COOL;
        // Fan modes have no target on any model whose capabilities are known.
        c->temp = m != AG_MODE_FAN;
        c->fan = c->swing = true;
        c->min = TARGET_MIN;
        c->max = TARGET_MAX;
        c->def = m == AG_MODE_HEAT ? TARGET_HEAT : TARGET_COOL;
        c->step = 0.5f;
        c->fans = FANS_USUAL;
        // Nor do they take an automatic fan.
        c->def_fan = m == AG_MODE_FAN ? AG_FAN_LV3 : AG_FAN_AUTO;
    }
}

char *ag_caps_body(const char *cloud_id)
{
    cJSON *a = cJSON_CreateArray();
    cJSON *s = a ? cJSON_CreateString(cloud_id) : NULL;
    if (!s || !cJSON_AddItemToArray(a, s)) {
        cJSON_Delete(s);
        cJSON_Delete(a);
        return NULL;
    }
    return print_delete(a);
}

static uint16_t fans_of(const cJSON *o)
{
    uint16_t bits = 0;
    const cJSON *f;
    cJSON_ArrayForEach(f, o)
    {
        ag_fan_t i = ag_fan_of(f->string);
        if (i >= 0 && cJSON_IsTrue(f)) {
            bits |= (uint16_t)BIT_OF(i);
        }
    }
    return bits;
}

static ag_fan_t first_fan(uint16_t bits)
{
    for (int i = 0; i < AG_FAN_COUNT; i++) {
        if (bits & BIT_OF(i)) {
            return (ag_fan_t)i;
        }
    }
    return AG_FAN_OTHER;
}

static void mode_parse(const cJSON *e, ag_mode_caps_t *c)
{
    const cJSON *en = item(e, "enableSettings");
    c->present = true;
    c->temp = flag_of(item(en, "temperature"), true);
    c->fan = flag_of(item(en, "fan"), true);
    c->swing = flag_of(item(en, "swing"), true);
    c->hum = flag_of(item(en, "humidity"), false);
    const char *setting = cJSON_GetStringValue(item(e, "temperatureSetting"));
    c->relative = setting && !strcmp(setting, "RELATIVE");
    float lo = c->relative ? -10 : 5, hi = c->relative ? 10 : 45;
    float min = number_in(item(e, "minTemperature"), -100, 100), max = number_in(item(e, "maxTemperature"), -100, 100);
    if (min == 0 && max == 0) {
        c->temp = false;
    }
    bool sane = min >= lo && max <= hi && min <= max;
    c->min = sane ? min : c->relative ? -3 : TARGET_MIN;
    c->max = sane ? max : c->relative ? 3 : TARGET_MAX;
    c->def = number_in(item(e, "defaultTemperature"), c->min, c->max);
    float ref = number_in(item(e, "referenceTemperature"), 0, 45);
    c->ref = isnan(ref) ? 0 : ref;
    float step = number_in(item(e, "temperatureSettingPitchType"), 0.5, 1);
    c->step = step == 1 ? 1 : 0.5f;
    c->fans = fans_of(item(e, "enableFanSpeed"));
    c->def_fan = first_fan(fans_of(item(e, "defaultFanSpeed")));
    if (!c->fans) {
        c->fan = false;
        c->fans = (uint16_t)BIT_OF(c->def_fan >= 0 ? c->def_fan : AG_FAN_AUTO);
    }
    if (c->def_fan < 0 || !(c->fans & BIT_OF(c->def_fan))) {
        c->def_fan = c->fans & BIT_OF(AG_FAN_AUTO)  ? AG_FAN_AUTO
                     : c->fans & BIT_OF(AG_FAN_LV3) ? AG_FAN_LV3
                                                    : first_fan(c->fans);
    }
    c->def_hum = int_in(item(e, "defaultHumidity"), 0, 100, 0);
}

bool ag_caps_parse(const char *body, const char *cloud_id, ag_caps_t *caps)
{
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    bool none;
    const cJSON *list = list_of(root, &none);
    const cJSON *entry = NULL, *e;
    cJSON_ArrayForEach(e, list)
    {
        const char *id = cJSON_GetStringValue(item(e, "cloudId"));
        if (id && !strcmp(id, cloud_id)) {
            entry = e;
            break;
        }
    }
    // A mode the entry leaves out keeps the defaults' numbers, for a unit
    // that is in it all the same.
    ag_caps_default(caps);
    for (int m = 0; m < AG_MODE_COUNT; m++) {
        caps->m[m].present = false;
    }
    const cJSON *swing = item(entry, "swing");
    caps->swing_v = flag_of(item(swing, "VERTICAL"), false);
    caps->swing_h = flag_of(item(swing, "HORIZONTAL"), false);
    const cJSON *modes = item(entry, "racOperationModes");
    cJSON_ArrayForEach(e, modes)
    {
        ag_mode_t m = ag_mode_of(cJSON_GetStringValue(item(e, "mode")));
        if (m >= 0) {
            mode_parse(e, &caps->m[m]);
            caps->known = true;
        }
    }
    cJSON_Delete(root);
    return caps->known;
}

// Every string anywhere in the answer: its form isn't known.
static int id_walk(const cJSON *v, const char *prefix, char *out, int found)
{
    const char *s = cJSON_GetStringValue(v);
    if (s && !strncmp(s, prefix, strlen(prefix)) && strlen(s) < AG_CLOUD_ID_LEN) {
        if (!found) {
            strcpy(out, s);
            return 1;
        }
        return strcmp(out, s) ? 2 : found;
    }
    const cJSON *c;
    if (cJSON_IsArray(v) || cJSON_IsObject(v)) {
        cJSON_ArrayForEach(c, v)
        {
            found = id_walk(c, prefix, out, found);
        }
    }
    return found;
}

int ag_cloud_id_find(const char *body, int type, char out[AG_CLOUD_ID_LEN])
{
    out[0] = '\0';
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    if (!root) {
        return -1;
    }
    char prefix[16];
    snprintf(prefix, sizeof(prefix), "%d_", type);
    int found = type >= 0 ? id_walk(root, prefix, out, 0) : 0;
    cJSON_Delete(root);
    if (found != 1) {
        out[0] = '\0';
    }
    return found;
}

// ---- One unit's memory -------------------------------------------------------------

// Dry-cool takes dry's capabilities when the model's list doesn't name it.
static const ag_mode_caps_t *mode_caps(const ag_caps_t *caps, int m)
{
    if (m == AG_MODE_DRY_COOL && !caps->m[m].present && caps->m[AG_MODE_DRY].present) {
        m = AG_MODE_DRY;
    }
    return &caps->m[m];
}

// Whether the cloud said nothing about a mode, so that only the unit's own
// reports and refusals tell.
static bool guessed(const ag_caps_t *caps, int m)
{
    return !caps->known || !mode_caps(caps, m)->present;
}

static int shown_mode(int m)
{
    return m == AG_MODE_DRY_COOL ? AG_MODE_DRY : m;
}

typedef enum {
    AUTO_NONE,                          // nothing to set
    AUTO_ABSOLUTE,                      // a temperature, as in the other modes
    AUTO_RELATIVE,                      // an offset from a known reference
    AUTO_OFFSET,                        // an offset from something unknown
} auto_t;

// What a target means in automatic mode. Where the cloud doesn't say, the
// value reported there does.
static auto_t auto_kind(const ag_unit_t *u, const ag_caps_t *caps)
{
    const ag_mode_caps_t *c = &caps->m[AG_MODE_AUTO];
    bool in_auto = ag_mode_of(u->mode) == AG_MODE_AUTO;
    if (!c->temp) {
        return AUTO_NONE;
    }
    if (guessed(caps, AG_MODE_AUTO)) {
        return in_auto && u->idu >= TEMP_LOW ? AUTO_ABSOLUTE : AUTO_OFFSET;
    }
    if (c->relative) {
        return c->ref >= TEMP_LOW ? AUTO_RELATIVE : AUTO_OFFSET;
    }
    return in_auto && fabsf(u->idu) <= OFFSET_LIMIT ? AUTO_OFFSET : AUTO_ABSOLUTE;
}

// The offset a unit in automatic mode reports. It comes in iduTemperature,
// usually mirrored in relativeTemperature.
static float offset_of(const ag_unit_t *u, float ref)
{
    if (fabsf(u->idu) <= OFFSET_LIMIT && (u->idu != 0 || isnan(u->rel))) {
        return u->idu;
    }
    if (!isnan(u->rel) && fabsf(u->rel) <= OFFSET_LIMIT) {
        return u->rel;
    }
    return u->idu >= TEMP_LOW && ref >= TEMP_LOW ? u->idu - ref : 0;
}

static float auto_target(const ag_unit_t *u, const ag_caps_t *caps)
{
    switch (auto_kind(u, caps)) {
    case AUTO_ABSOLUTE:
        return u->idu;
    case AUTO_RELATIVE:
        return caps->m[AG_MODE_AUTO].ref + offset_of(u, caps->m[AG_MODE_AUTO].ref);
    default:
        return NAN;
    }
}

void ag_mem_init(ag_mem_t *mem)
{
    memset(mem, 0, sizeof(*mem));
    mem->last_mode = AG_MODE_UNKNOWN;
    for (int m = 0; m < AG_MODE_COUNT; m++) {
        mem->target[m] = NAN;
        mem->learned[m].hum = -1;
    }
}

void ag_mem_see(ag_mem_t *mem, const ag_caps_t *model, const ag_unit_t *u)
{
    if (!strcmp(u->swing, "VERTICAL") || !strcmp(u->swing, "BOTH")) {
        mem->seen_v = true;
    }
    if (!strcmp(u->swing, "HORIZONTAL") || !strcmp(u->swing, "BOTH")) {
        mem->seen_h = true;
    }
    int m = ag_mode_of(u->mode);
    if (m < 0) {
        return;
    }
    mem->last_mode = m;
    if (m == AG_MODE_AUTO) {
        float t = auto_target(u, model);
        if (!isnan(t)) {
            mem->target[m] = t;
        }
        return;
    }
    bool open = guessed(model, m) && !mem->learned[m].sure;
    if (u->idu >= TEMP_LOW) {
        mem->target[m] = u->idu;
        if (open) {
            mem->learned[m].has_temp = true;
            mem->learned[m].no_temp = false;
        }
    } else if (u->idu == 0 && open && m != AG_MODE_COOL && m != AG_MODE_HEAT) {
        // What a mode without a target reports. Cooling and heating always
        // have one.
        mem->learned[m].no_temp = true;
        mem->learned[m].has_temp = false;
    }
}

void ag_caps_effective(const ag_caps_t *model, const ag_mem_t *mem, ag_caps_t *out)
{
    *out = *model;
    out->m[AG_MODE_DRY_COOL] = *mode_caps(model, AG_MODE_DRY_COOL); // with refusals of its own
    out->swing_v |= mem->seen_v;
    out->swing_h |= mem->seen_h;
    for (int m = 0; m < AG_MODE_COUNT; m++) {
        ag_mode_caps_t *c = &out->m[m];
        // What a status suggested counts only while the cloud says nothing.
        bool told = mem->learned[m].sure || guessed(model, m);
        if (told && mem->learned[m].no_temp) {
            c->temp = false;
        } else if (told && mem->learned[m].has_temp) {
            c->temp = true;
        }
        if (mem->learned[m].max > 0 && c->max > mem->learned[m].max) {
            c->max = mem->learned[m].max;
        }
        if (mem->learned[m].step > 0) {
            c->step = mem->learned[m].step;
        }
        uint16_t left = c->fans & (uint16_t)~mem->learned[m].bad_fans;
        if (left) {
            c->fans = left;
            if (!(left & BIT_OF(c->def_fan))) {
                c->def_fan = first_fan(left);
            }
        }
    }
}

// ---- Status ----------------------------------------------------------------------

static float snap(float v, float lo, float hi, float step)
{
    v = roundf(v / step) * step;
    return v < lo ? lo : v > hi ? hi : v;
}

// The target of a mode the unit isn't in, or has none to show for.
static float usual_target(const ag_mode_caps_t *c, const ag_mem_t *mem, int m)
{
    float t = mem->target[m];
    if (isnan(t)) {
        t = c->def;
    }
    if (isnan(t)) {
        t = m == AG_MODE_HEAT ? TARGET_HEAT : TARGET_COOL;
    }
    return snap(t, c->min, c->max, c->step);
}

static uint8_t kb_fan_of(const char *word)
{
    ag_fan_t f = ag_fan_of(word);
    switch (f) {
    case AG_FAN_OTHER:
    case AG_FAN_AUTO:
    case AG_FAN_LVA:
        return KB_FAN_AUTO;
    case AG_FAN_LV1:
    case AG_FAN_NOWIND:
        return KB_FAN_QUIET;
    default:
        return (uint8_t)(KB_FAN_L1 + (f - AG_FAN_LV2));
    }
}

static void louver_of(const char *word, const ag_caps_t *caps, bool *v, bool *h)
{
    // The unit moves the louver as it likes: shown as swinging, so that it
    // can be switched off.
    bool any = !strcmp(word, "AUTO");
    *v = any ? caps->swing_v : !strcmp(word, "VERTICAL") || !strcmp(word, "BOTH");
    *h = any ? caps->swing_h : !strcmp(word, "HORIZONTAL") || !strcmp(word, "BOTH");
}

void ag_unit_to_kb(const ag_unit_t *u, const ag_caps_t *caps, const ag_mem_t *mem, kb_state_t *state,
                   kb_caps_t *out)
{
    int m = ag_mode_of(u->mode);
    if (m < 0) {
        m = mem->last_mode;
    }
    int shown = shown_mode(m);
    state->power = u->power == 1;
    if (shown >= 0) {
        state->mode = (uint8_t)shown;
    }

    auto_t kind = auto_kind(u, caps);
    out->modes = 0;
    float lo = NAN, hi = NAN, step = 1;
    uint16_t fans = 0;
    for (int k = 0; k < AG_MODE_COUNT; k++) {
        const ag_mode_caps_t *c = &caps->m[k];
        if (!c->present && k != m) {
            continue;
        }
        out->modes |= KB_MODE_BIT(shown_mode(k));
        fans |= c->fans;
        if (!c->temp || (k == AG_MODE_AUTO && (kind == AUTO_NONE || kind == AUTO_OFFSET))) {
            continue; // no target to give limits for
        }
        float ref = k == AG_MODE_AUTO && c->relative ? c->ref : 0;
        lo = isnan(lo) || c->min + ref < lo ? c->min + ref : lo;
        hi = isnan(hi) || c->max + ref > hi ? c->max + ref : hi;
        step = c->step < step ? c->step : step;
    }
    bool ranged = hi > lo;
    out->setpoint_min = ranged ? lo : TARGET_MIN;
    out->setpoint_max = ranged ? hi : TARGET_MAX;
    out->setpoint_step = ranged ? step : 0.5f;

    for (int k = 0; k < KB_MODE_COUNT; k++) {
        const ag_mode_caps_t *c = &caps->m[k];
        float t = NAN;
        if (k == AG_MODE_AUTO) {
            if (m == AG_MODE_AUTO) {
                t = auto_target(u, caps);
            } else if (kind != AUTO_NONE) {
                t = mem->target[k];
                if (isnan(t) && kind != AUTO_OFFSET) {
                    t = kind == AUTO_RELATIVE ? c->ref : usual_target(c, mem, k);
                }
            }
        } else if (k == shown && mode_caps(caps, m)->temp) {
            t = u->idu >= TEMP_LOW ? u->idu : usual_target(mode_caps(caps, m), mem, m);
        } else if (k != shown && c->present && c->temp) {
            t = usual_target(c, mem, k);
        }
        state->setpoint[k] = t;
    }

    int top = 0;
    for (int f = AG_FAN_LV2; f <= AG_FAN_LV6; f++) {
        top = fans & BIT_OF(f) ? f - AG_FAN_LV1 : top;
    }
    out->fan_auto = fans & BIT_OF(AG_FAN_AUTO);
    out->fan_quiet = fans & BIT_OF(AG_FAN_LV1);
    out->fan_levels = (uint8_t)top;
    out->fan_control = (fans & (fans - 1)) != 0; // more than one
    state->fan = kb_fan_of(u->fan);

    out->swing_v = caps->swing_v;
    out->swing_h = caps->swing_h;
    louver_of(u->swing, caps, &state->swing_v, &state->swing_h);

    // Once a unit has reported its room it keeps the part, whether or not
    // this answer has it.
    out->room_temp |= !isnan(u->room);
    state->room_temp = u->room;
    // What the cloud calls humidity is a target, not the room's.
    out->humidity = false;
    out->outdoor_temp = false;
    out->energy = false;
}

// ---- Commands ----------------------------------------------------------------------

static void set_word(char out[AG_WORD_LEN], const char *word)
{
    snprintf(out, AG_WORD_LEN, "%s", word);
}

// The nearest step a mode takes to the one asked for, the lower of two.
static ag_fan_t fit_fan(const ag_mode_caps_t *c, uint8_t kb_fan)
{
    if (kb_fan == KB_FAN_AUTO) {
        return c->fans & BIT_OF(AG_FAN_AUTO) ? AG_FAN_AUTO : c->def_fan;
    }
    int want = AG_FAN_LV1 + (kb_fan - KB_FAN_QUIET);
    for (int d = 0; d < AG_FAN_COUNT + KB_FAN_L10; d++) {
        for (int s = -1; s <= 1; s += 2) {
            int f = want + s * d;
            if (f >= AG_FAN_LV1 && f <= AG_FAN_LV6 && (c->fans & BIT_OF(f))) {
                return (ag_fan_t)f;
            }
        }
    }
    return c->def_fan;
}

static float default_target(const ag_mode_caps_t *c, int m)
{
    float t = isnan(c->def) ? (m == AG_MODE_HEAT ? TARGET_HEAT : TARGET_COOL) : c->def;
    return snap(t, c->min, c->max, c->step);
}

static float centre_of(const ag_caps_t *caps)
{
    const ag_mode_caps_t *c = &caps->m[AG_MODE_AUTO];
    return caps->known && c->relative && c->ref >= TEMP_LOW ? c->ref : AUTO_CENTRE;
}

static void build_auto(const ag_unit_t *u, const ag_caps_t *caps, const ag_mem_t *mem, bool same, float ask,
                       ag_cmd_t *out)
{
    const ag_mode_caps_t *c = &caps->m[AG_MODE_AUTO];
    auto_t kind = auto_kind(u, caps);
    if (kind == AUTO_NONE) {
        return; // all zero
    }
    if (kind == AUTO_ABSOLUTE) {
        bool read = same && u->idu >= TEMP_LOW;
        float t = !isnan(ask) ? ask : read ? u->idu : usual_target(c, mem, AG_MODE_AUTO);
        bool as_is = read && isnan(ask) && guessed(caps, AG_MODE_AUTO);
        out->idu = out->short_idu = as_is ? t : snap(t, c->min, c->max, c->step);
        return;
    }
    // The offset the unit had, or none when it comes from another mode: a
    // temperature must never end up as an offset, nor the other way round.
    out->offset = true;
    float ref = kind == AUTO_RELATIVE ? c->ref : 0;
    float off = same ? offset_of(u, ref) : 0;
    if (kind == AUTO_RELATIVE) {
        if (!isnan(ask)) {
            off = ask - ref;
        } else if (!same && !isnan(mem->target[AG_MODE_AUTO])) {
            off = mem->target[AG_MODE_AUTO] - ref;
        }
        off = snap(off, c->min, c->max, c->step);
    }
    out->rel = out->short_idu = off;
    switch (mem->learned[AG_MODE_AUTO].auto_idu) {
    case AG_IDU_ZERO:
        out->idu = 0;
        break;
    case AG_IDU_ABSOLUTE:
        out->idu = centre_of(caps) + off;
        break;
    default:
        out->idu = isnan(u->idu) ? 0 : u->idu;
    }
}

ag_build_t ag_cmd_build(const ag_unit_t *u, const ag_caps_t *caps, ag_mem_t *mem, const kb_change_t *chg,
                        ag_cmd_t *out)
{
    memset(out, 0, sizeof(*out));
    bool any = false;
    int now = ag_mode_of(u->mode);
    int cur = now >= 0 ? now : mem->last_mode; // the cloud reports UNKNOWN at times, and refuses it
    int want = cur;
    if (chg->mask & KB_CHG_MODE) {
        any = true;
        if (chg->mode >= KB_MODE_COUNT) {
            return AG_BUILD_NO_MODE;
        }
        if (cur < 0 || chg->mode != shown_mode(cur)) {
            want = chg->mode;
            if (want == AG_MODE_DRY && !caps->m[want].present && caps->m[AG_MODE_DRY_COOL].present) {
                want = AG_MODE_DRY_COOL;
            }
            if (!caps->m[want].present) {
                return AG_BUILD_NO_MODE;
            }
        }
    }
    for (int m = AG_MODE_COOL; want < 0; m = (m + 1) % KB_MODE_COUNT) {
        if (caps->m[m].present || m == AG_MODE_AUTO) {
            want = m;
        }
    }
    bool same = want == now;
    const ag_mode_caps_t *c = mode_caps(caps, want);
    out->mode = (ag_mode_t)want;
    set_word(out->mode_word, MODE_WORDS[want]);

    out->power = u->power == 1;
    if (chg->mask & KB_CHG_POWER) {
        any = true;
        out->power = chg->power;
    }

    // The target: of the mode the unit will be in, or remembered for another.
    float ask = NAN;
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 ? chg->setpoint_mode : shown_mode(want);
        if (m == shown_mode(want)) {
            ask = chg->setpoint;
        } else if (m < KB_MODE_COUNT) {
            mem->target[m] = chg->setpoint;
        }
    }
    if (want == AG_MODE_AUTO) {
        auto_t kind = auto_kind(u, caps);
        if (kind == AUTO_NONE || kind == AUTO_OFFSET) {
            ask = NAN;
        }
        build_auto(u, caps, mem, same, ask, out);
    } else if (!c->temp) {
        ask = NAN;
    } else {
        bool read = same && u->idu >= TEMP_LOW;
        float t = !isnan(ask) ? ask : read ? u->idu : usual_target(c, mem, want);
        // What a unit reports is the best guess where its limits aren't known.
        if (!isnan(ask) || !read || !guessed(caps, want)) {
            t = snap(t, c->min, c->max, c->step);
        }
        out->idu = out->short_idu = t;
    }
    if (!isnan(ask)) {
        any = true;
        out->asked_temp = true;
    }

    ag_fan_t raw = ag_fan_of(u->fan);
    bool bad = raw >= 0 && (mem->learned[want].bad_fans & BIT_OF(raw));
    bool fits = raw >= 0 && (c->fans & BIT_OF(raw));
    if ((chg->mask & KB_CHG_FAN) && c->fan) {
        any = true;
        ag_fan_t f = fit_fan(c, chg->fan);
        // Shown as the same step: leave what the unit has.
        set_word(out->fan, same && !bad && u->fan[0] && kb_fan_of(u->fan) == chg->fan ? u->fan : FAN_WORDS[f]);
    } else if (same && !bad && u->fan[0] && (fits || raw < 0 || !caps->known)) {
        set_word(out->fan, u->fan);
    } else {
        set_word(out->fan, FAN_WORDS[fits ? raw : c->def_fan]);
    }

    bool v, h;
    louver_of(u->swing, caps, &v, &h);
    bool v2 = v, h2 = h;
    if (c->swing && (chg->mask & KB_CHG_SWING_V) && caps->swing_v) {
        any = true;
        v2 = chg->swing_v;
    }
    if (c->swing && (chg->mask & KB_CHG_SWING_H) && caps->swing_h) {
        any = true;
        h2 = chg->swing_h;
    }
    if (v2 != v || h2 != h || !u->swing[0]) {
        set_word(out->swing, v2 && h2 ? "BOTH" : v2 ? "VERTICAL" : h2 ? "HORIZONTAL" : "OFF");
    } else {
        set_word(out->swing, u->swing);
    }

    // Where the target humidity can be set, the unit's own is repeated.
    if (mem->learned[want].hum >= 0) {
        out->hum = mem->learned[want].hum;
    } else {
        out->hum = caps->known && c->hum && same && u->humidity >= 40 && u->humidity <= 60 ? u->humidity : c->def_hum;
    }
    return any ? AG_BUILD_OK : AG_BUILD_NOTHING;
}

static double json_temp(float t)
{
    return round((double)t * 10) / 10;
}

char *ag_cmd_body(const ag_cmd_t *c, bool short_path)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "power", c->power ? "ON" : "OFF");
    cJSON_AddStringToObject(o, "mode", c->mode_word);
    cJSON_AddStringToObject(o, "fanSpeed", c->fan);
    cJSON_AddStringToObject(o, "fanSwing", c->swing);
    if (short_path) {
        cJSON_AddNumberToObject(o, "iduTemperature", json_temp(c->short_idu));
    } else {
        char hum[12];
        snprintf(hum, sizeof(hum), "%d", c->hum);
        cJSON_AddStringToObject(o, "humidity", hum); // a number is refused
        cJSON_AddNumberToObject(o, "iduTemperature", json_temp(c->idu));
        cJSON_AddNumberToObject(o, "relativeTemperature", json_temp(c->rel));
    }
    return print_delete(o);
}

static ag_field_t field_of(const char *why)
{
    // "INVALID_IDU_TEMPERATURE", "INVALID_FAN_SPEED" and "INVALID_HUMIDITY"
    // are the known ones.
    return contains(why, "SWING")   ? AG_FIELD_SWING
           : contains(why, "HUMID") ? AG_FIELD_HUM
           : contains(why, "TEMP")  ? AG_FIELD_TEMP
           : contains(why, "FAN")   ? AG_FIELD_FAN
           : contains(why, "MODE")  ? AG_FIELD_MODE
                                    : AG_FIELD_NONE;
}

ag_answer_t ag_cmd_answer(int status, const char *body, ag_field_t *field, char why[AG_WHY_LEN])
{
    *field = AG_FIELD_NONE;
    ag_error_t e;
    ag_error_parse(body, &e);
    // The bare "Bad Request" of a refused body is no reason.
    bool reason = e.trace[0] || e.state[0] || e.type[0];
    snprintf(why, AG_WHY_LEN, "%s", ag_error_text(&e));
    if (ok(status)) {
        return AG_ANSWER_DONE;
    }
    if (status == 429) {
        return body && contains(body, "COMMAND_IN_PROGRESS") ? AG_ANSWER_RUNNING : AG_ANSWER_LIMITED;
    }
    if (status == 404 || status == 405 || (status == 400 && !reason)) {
        return AG_ANSWER_NO_REASON;
    }
    if (status == 400) {
        *field = field_of(why);
        return AG_ANSWER_REFUSED;
    }
    return AG_ANSWER_FAILED;
}

static bool temp_tried(const ag_try_t *t, float v)
{
    for (int i = 0; i < t->n_temps; i++) {
        if (fabsf(t->temps[i] - v) < 0.05f) {
            return true;
        }
    }
    return false;
}

static bool repair_temp(ag_cmd_t *c, const ag_caps_t *caps, ag_try_t *t, bool short_path)
{
    const ag_mode_caps_t *mc = mode_caps(caps, c->mode);
    float now = short_path ? c->short_idu : c->idu;
    if (t->n_temps >= (int)(sizeof(t->temps) / sizeof(t->temps[0]))) {
        return false;
    }
    t->temps[t->n_temps++] = now;
    float next[3];
    int n = 0;
    // Nothing here replaces a target the person named by another
    // temperature: only by its limits, or by none where the mode has none.
    if (c->mode == AG_MODE_COOL || c->mode == AG_MODE_HEAT) {
        float hi = !guessed(caps, c->mode) || mc->max < TARGET_SAFE_MAX ? mc->max : TARGET_SAFE_MAX;
        if (now >= TEMP_LOW) {
            float in = now < mc->min ? mc->min : now > hi ? hi : now;
            next[n++] = in;
            next[n++] = roundf(in);
        }
        if (!c->asked_temp || !n) {
            next[n++] = default_target(mc, c->mode);
        }
    } else if (c->offset && !short_path) {
        // The offset itself is in relativeTemperature.
        next[n++] = 0;
        next[n++] = centre_of(caps) + c->rel;
    } else {
        if (!c->offset || !c->asked_temp) {
            next[n++] = 0;
        }
        if (!c->offset && !c->asked_temp) {
            next[n++] = mc->relative ? AUTO_CENTRE : default_target(mc, c->mode);
        }
    }
    for (int i = 0; i < n; i++) {
        if (!temp_tried(t, next[i])) {
            if (!c->offset) {
                c->idu = c->short_idu = next[i];
            } else if (short_path) {
                c->short_idu = c->rel = next[i];
            } else {
                c->idu = next[i];
            }
            return true;
        }
    }
    return false;
}

bool ag_cmd_repair(ag_cmd_t *c, const ag_caps_t *caps, ag_try_t *t, ag_field_t field, bool short_path)
{
    if (t->sent >= AG_SENDS_MAX) {
        return false;
    }
    const ag_mode_caps_t *mc = mode_caps(caps, c->mode);
    switch (field) {
    case AG_FIELD_TEMP:
        return repair_temp(c, caps, t, short_path);
    case AG_FIELD_FAN: {
        ag_fan_t now = ag_fan_of(c->fan);
        if (now >= 0) {
            t->fans |= (uint16_t)BIT_OF(now);
        }
        const ag_fan_t next[] = {mc->def_fan, AG_FAN_LV1, AG_FAN_AUTO};
        for (size_t i = 0; i < sizeof(next) / sizeof(next[0]); i++) {
            if (!(t->fans & BIT_OF(next[i]))) {
                set_word(c->fan, FAN_WORDS[next[i]]);
                return true;
            }
        }
        return false;
    }
    case AG_FIELD_SWING: {
        // Automatic, where the unit doesn't take it back: the axes it has.
        bool v, h;
        louver_of(c->swing, caps, &v, &h);
        const char *next = !strcmp(c->swing, "AUTO") && !t->swing && (v || h)
                               ? (v && h ? "BOTH" : v ? "VERTICAL" : "HORIZONTAL")
                               : "OFF";
        t->swing = true;
        if (!strcmp(c->swing, "OFF")) {
            return false;
        }
        set_word(c->swing, next);
        return true;
    }
    case AG_FIELD_HUM:
        if (t->hum || short_path) {
            return false;
        }
        t->hum = true;
        c->hum = c->hum ? 0 : mc->def_hum ? mc->def_hum : 50;
        return true;
    case AG_FIELD_MODE:
        if (t->mode || c->mode != AG_MODE_DRY_COOL) {
            return false;
        }
        t->mode = true;
        c->mode = AG_MODE_DRY;
        set_word(c->mode_word, MODE_WORDS[AG_MODE_DRY]);
        return true;
    default:
        return false;
    }
}

void ag_cmd_learn(ag_mem_t *mem, const ag_cmd_t *c, const ag_try_t *t, bool short_path)
{
    if (t->mode) {
        return; // the refusals were partly about another mode
    }
    if (t->n_temps && c->offset) {
        if (!short_path) {
            mem->learned[c->mode].auto_idu = c->idu < TEMP_LOW ? AG_IDU_ZERO : AG_IDU_ABSOLUTE;
        }
    } else if (t->n_temps) {
        mem->learned[c->mode].sure = true;
        mem->learned[c->mode].no_temp = c->idu == 0;
        mem->learned[c->mode].has_temp = c->idu != 0;
    }
    if (t->n_temps && !c->offset && c->idu == 0) {
        mem->target[c->mode] = NAN;
    } else if (t->n_temps && !c->offset) {
        bool higher = false, half = false;
        for (int i = 0; i < t->n_temps; i++) {
            higher |= t->temps[i] > c->idu + 0.6f;
            half |= t->temps[i] != roundf(t->temps[i]);
        }
        if (higher && c->idu >= TARGET_SAFE_MAX - 0.05f) {
            mem->learned[c->mode].max = c->idu;
        } else if (half && c->idu == roundf(c->idu)) {
            mem->learned[c->mode].step = 1;
        }
    }
    mem->learned[c->mode].bad_fans |= t->fans;
    if (t->hum) {
        mem->learned[c->mode].hum = c->hum;
    }
}

void ag_cmd_to_unit(const ag_cmd_t *c, ag_unit_t *u)
{
    u->power = c->power;
    set_word(u->mode, c->mode_word);
    set_word(u->fan, c->fan);
    set_word(u->swing, c->swing);
    // As the cloud reports it: in automatic mode the offset comes back in
    // iduTemperature, wherever it was sent.
    u->idu = c->short_idu;
    u->rel = c->rel;
}

// ---- Overlay -------------------------------------------------------------------------

static bool same_target(const ag_unit_t *u, const ag_cmd_t *c)
{
    if (fabsf(u->idu - c->short_idu) < 0.05f) {
        return true;
    }
    return c->mode == AG_MODE_AUTO && c->rel == c->short_idu && fabsf(u->rel - c->rel) < 0.05f;
}

// The parts of a unit that differ from a command, as KB_CHG_* bits (the
// louver is one part).
static uint32_t differing(const ag_unit_t *u, const ag_cmd_t *c)
{
    uint32_t d = 0;
    d |= (u->power == 1) != c->power ? KB_CHG_POWER : 0;
    d |= strcmp(u->mode, c->mode_word) ? KB_CHG_MODE : 0;
    d |= same_target(u, c) ? 0 : KB_CHG_SETPOINT;
    d |= strcmp(u->fan, c->fan) ? KB_CHG_FAN : 0;
    d |= strcmp(u->swing, c->swing) ? KB_CHG_SWING_V : 0;
    return d;
}

void ag_overlay_add(ag_overlay_t *o, const ag_unit_t *before, const ag_cmd_t *sent, uint32_t asked)
{
    if (asked & KB_CHG_SWING_H) {
        asked = (asked & ~(uint32_t)KB_CHG_SWING_H) | KB_CHG_SWING_V;
    }
    o->mask |= differing(before, sent) |
               (asked & (KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN | KB_CHG_SWING_V));
    o->sent = *sent;
}

void ag_overlay_lay(ag_overlay_t *o, ag_unit_t *u, bool newer)
{
    if (newer) {
        o->mask &= differing(u, &o->sent);
    }
    ag_unit_t after = *u;
    ag_cmd_to_unit(&o->sent, &after);
    if (o->mask & KB_CHG_POWER) {
        u->power = after.power;
    }
    if (o->mask & KB_CHG_MODE) {
        set_word(u->mode, after.mode);
    }
    if (o->mask & KB_CHG_SETPOINT) {
        u->idu = after.idu;
        u->rel = after.rel;
    }
    if (o->mask & KB_CHG_FAN) {
        set_word(u->fan, after.fan);
    }
    if (o->mask & KB_CHG_SWING_V) {
        set_word(u->swing, after.swing);
    }
}
