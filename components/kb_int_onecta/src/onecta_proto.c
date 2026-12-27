// SPDX-License-Identifier: GPL-3.0-or-later
//
// See onecta_proto.h.

#include "onecta_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "kb_crypto.h"
#include "kb_webauth.h"

#define REDIRECT "daikinunified://cdc/"
#define REDIRECT_SCHEME "daikinunified://"
#define SCOPE "openid onecta:onecta.application offline_access"
#define PAGE "https://id.daikin.eu/cdc/onecta/oidc/"
#define SDK_BUILD "18305"

static const cJSON *item(const cJSON *o, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(o, key);
}

static const char *text(const cJSON *o, const char *key)
{
    return cJSON_GetStringValue(item(o, key));
}

// Copy UTF-8 without cutting a character in two.
static void copy(char *out, size_t cap, const char *in)
{
    size_t n = in ? strlen(in) : 0;
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)in[n] & 0xC0) == 0x80) {
            n--;
        }
    }
    if (n) {
        memcpy(out, in, n);
    }
    out[n] = '\0';
}

// A reason from the service: printable ASCII only, and nothing that may
// name the person.
static void reason(char out[OC_WHY_LEN], const char *in)
{
    size_t n = 0;
    for (; in && in[n] && n < OC_WHY_LEN - 1; n++) {
        if (!isprint((unsigned char)in[n])) {
            break;
        }
        if (in[n] == '@') {
            n = 0;
            break;
        }
        out[n] = in[n];
    }
    out[n] = '\0';
}

// ---- Sign-in ------------------------------------------------------------------

// Append name=value to an address that has its '?' already.
static bool add(char *url, size_t cap, const char *name, const char *value)
{
    char *q = strchr(url, '?');
    return q && kb_wa_form_add(q + 1, cap - (size_t)(q + 1 - url), name, value);
}

static bool begin(char *url, size_t cap, const char *base, const char *key, const char *path)
{
    int n = key ? snprintf(url, cap, "%s/oidc/op/v1.0/%s/%s?", base, key, path) : snprintf(url, cap, "%s/%s?", base, path);
    return n > 0 && (size_t)n < cap;
}

bool oc_url_authorize(char *out, size_t cap, const char *base, const oc_app_t *app, const char *challenge,
                      const char *state)
{
    return begin(out, cap, base, app->key, "authorize") && add(out, cap, "client_id", app->client) &&
           add(out, cap, "redirect_uri", REDIRECT) && add(out, cap, "response_type", "code") &&
           add(out, cap, "scope", SCOPE) && add(out, cap, "code_challenge", challenge) &&
           add(out, cap, "code_challenge_method", "S256") && add(out, cap, "state", state);
}

bool oc_url_bootstrap(char *out, size_t cap, const char *base, const oc_app_t *app, const char *context)
{
    char *page = malloc(cap);
    bool ok = page && snprintf(page, cap, PAGE "proxy.html?") > 0 && add(page, cap, "context", context) &&
              add(page, cap, "client_id", app->client) && add(page, cap, "mode", "login") &&
              add(page, cap, "scope", SCOPE) && add(page, cap, "gig_skipConsent", "true") &&
              begin(out, cap, base, NULL, "accounts.webSdkBootstrap") && add(out, cap, "apiKey", app->key) &&
              add(out, cap, "pageURL", page) && add(out, cap, "sdk", "js_latest") &&
              add(out, cap, "sdkBuild", SDK_BUILD) && add(out, cap, "format", "json");
    free(page);
    return ok;
}

bool oc_url_continue(char *out, size_t cap, const char *base, const oc_app_t *app, const char *context,
                     const char *login_token)
{
    return begin(out, cap, base, app->key, "authorize/continue") && add(out, cap, "context", context) &&
           add(out, cap, "login_token", login_token);
}

bool oc_login_form(char *out, size_t cap, const oc_app_t *app, const char *user, const char *password)
{
    char page[256];
    int n = snprintf(page, sizeof(page), PAGE "registration-login.html?gig_client_id=%s", app->client);
    if (n < 0 || (size_t)n >= sizeof(page) || !cap) {
        return false;
    }
    const char *const fields[][2] = {
        {"loginID", user},
        {"password", password},
        {"sessionExpiration", "31536000"},
        {"targetEnv", "jssdk"},
        {"include", "profile,data,emails,subscriptions,preferences,"},
        {"includeUserInfo", "true"},
        {"loginMode", "standard"},
        {"lang", "en"},
        {"APIKey", app->key},
        {"source", "showScreenSet"},
        {"sdk", "js_latest"},
        {"authMode", "cookie"},
        {"pageURL", page},
        {"sdkBuild", SDK_BUILD},
        {"format", "json"},
        // The page also sends "riskContext", its script's description of the
        // browser. There is none here to describe.
    };
    out[0] = '\0';
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (!kb_wa_form_add(out, cap, fields[i][0], fields[i][1])) {
            return false;
        }
    }
    return true;
}

bool oc_code_form(char *out, size_t cap, const char *code, const char *verifier)
{
    out[0] = '\0';
    return kb_wa_form_add(out, cap, "grant_type", "authorization_code") && kb_wa_form_add(out, cap, "code", code) &&
           kb_wa_form_add(out, cap, "redirect_uri", REDIRECT) && kb_wa_form_add(out, cap, "code_verifier", verifier);
}

bool oc_renew_form(char *out, size_t cap, const char *refresh)
{
    out[0] = '\0';
    return kb_wa_form_add(out, cap, "grant_type", "refresh_token") && kb_wa_form_add(out, cap, "refresh_token", refresh);
}

bool oc_basic(char *out, size_t cap, const oc_app_t *app)
{
    char pair[256];
    int n = snprintf(pair, sizeof(pair), "%s:%s", app->client, app->secret);
    return n > 0 && (size_t)n < sizeof(pair) && cap > 6 && snprintf(out, cap, "Basic ") == 6 &&
           kb_base64_encode(out + 6, cap - 6, pair, (size_t)n);
}

// What an address says went wrong.
static void refusal(const char *location, char why[OC_WHY_LEN])
{
    char said[160] = "";
    // Step 1 has names of its own for them.
    static const char *const NAMES[] = {"error_description", "errorMessage", "error", "errorCode"};
    for (size_t i = 0; i < sizeof(NAMES) / sizeof(NAMES[0]) && !said[0]; i++) {
        if (!kb_wa_url_param(location, NAMES[i], said, sizeof(said))) {
            said[0] = '\0';
        }
    }
    reason(why, said);
}

bool oc_unknown_app(const char *location)
{
    char code[40] = "";
    if (!location || (!kb_wa_url_param(location, "errorCode", code, sizeof(code)) &&
                      !kb_wa_url_param(location, "error", code, sizeof(code)))) {
        return false;
    }
    // invalid_request: the address the app is sent back to isn't one of its own.
    return !strcmp(code, "unauthorized_client") || !strcmp(code, "invalid_client") || !strcmp(code, "invalid_request");
}

// ---- The app's identifiers ----------------------------------------------------

static bool take_id(const cJSON *o, const char *name, char *out, size_t cap)
{
    const char *v = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, name));
    size_t n = v ? strlen(v) : 0;
    if (!n || n >= cap || strspn(v, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~") != n) {
        return false;
    }
    memcpy(out, v, n + 1);
    return true;
}

bool oc_ids_get(const cJSON *o, oc_ids_t *ids)
{
    memset(ids, 0, sizeof(*ids));
    const cJSON *schema = cJSON_GetObjectItemCaseSensitive(o, "schema");
    const cJSON *rev = cJSON_GetObjectItemCaseSensitive(o, "revision");
    if (!cJSON_IsNumber(schema) || schema->valueint != 1 || !cJSON_IsNumber(rev) || rev->valueint < 1 ||
        !take_id(o, "client", ids->client, sizeof(ids->client)) ||
        !take_id(o, "secret", ids->secret, sizeof(ids->secret))) {
        memset(ids, 0, sizeof(*ids));
        return false;
    }
    ids->revision = rev->valueint;
    return true;
}

bool oc_ids_parse(const char *json, oc_ids_t *ids)
{
    cJSON *o = json ? cJSON_Parse(json) : NULL;
    bool ok = oc_ids_get(o, ids);
    cJSON_Delete(o);
    return ok;
}

cJSON *oc_ids_doc(const oc_ids_t *ids)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "schema", 1);
    cJSON_AddNumberToObject(o, "revision", ids->revision);
    cJSON_AddStringToObject(o, "client", ids->client);
    cJSON_AddStringToObject(o, "secret", ids->secret);
    return o;
}

bool oc_context(const char *location, char *context, size_t cap, char why[OC_WHY_LEN])
{
    why[0] = '\0';
    if (location && kb_wa_url_param(location, "context", context, cap) && context[0]) {
        return true;
    }
    if (location) {
        refusal(location, why);
    }
    return false;
}

bool oc_code(const char *location, const char *state, char *code, size_t cap, char why[OC_WHY_LEN])
{
    why[0] = '\0';
    if (!location || strncmp(location, REDIRECT_SCHEME, strlen(REDIRECT_SCHEME))) {
        reason(why, "not sent back to the app");
        return false;
    }
    if (!kb_wa_url_param(location, "code", code, cap) || !code[0]) {
        refusal(location, why);
        return false;
    }
    char back[KB_WA_PKCE_LEN + 8] = "";
    if (strstr(location, "state=") &&
        (!kb_wa_url_param(location, "state", back, sizeof(back)) || strcmp(back, state))) {
        reason(why, "an answer to another request");
        return false;
    }
    return true;
}

oc_login_t oc_login_read(const char *body, long *code, char *token, size_t cap)
{
    *code = -1;
    token[0] = '\0';
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    const cJSON *c = item(root, "errorCode");
    if (!cJSON_IsNumber(c)) {
        cJSON_Delete(root);
        return OC_LOGIN_UNREADABLE;
    }
    *code = (long)c->valuedouble;
    oc_login_t r;
    switch (*code) {
    case 0: {
        const char *t = text(item(root, "sessionInfo"), "login_token");
        bool fits = t && t[0] && strlen(t) < cap;
        if (fits) {
            strcpy(token, t);
        }
        r = fits ? OC_LOGIN_OK : OC_LOGIN_UNREADABLE;
        break;
    }
    case 403042: // invalid login or password
    case 403047: // no such account
        r = OC_LOGIN_WRONG;
        break;
    case 206001: // the registration isn't finished: a consent is missing
    case 206002: // the address isn't confirmed
    case 403100: // the password must be changed
        r = OC_LOGIN_UNFINISHED;
        break;
    case 401020: // a CAPTCHA wanted
    case 401021:
    case 403120: // locked after too many tries
    case 403048: // too many requests
        r = OC_LOGIN_LOCKED;
        break;
    case 403101: // a second factor
    case 403102:
        r = OC_LOGIN_TWO_STEP;
        break;
    default:
        r = *code >= 500000 ? OC_LOGIN_LATER : OC_LOGIN_REFUSED;
        break;
    }
    cJSON *t = cJSON_GetObjectItemCaseSensitive(item(root, "sessionInfo"), "login_token");
    if (cJSON_IsString(t)) {
        memset(t->valuestring, 0, strlen(t->valuestring));
    }
    cJSON_Delete(root);
    return r;
}

oc_tokens_t oc_tokens_class(int status, const char *body, bool has_access, char why[OC_WHY_LEN])
{
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    const char *e = text(root, "error");
    reason(why, e);
    oc_tokens_t r = OC_TOKENS_LATER;
    if (e && !strcmp(e, "invalid_grant")) {
        r = OC_TOKENS_ENDED;
    } else if (e && (!strcmp(e, "invalid_client") || !strcmp(e, "unauthorized_client"))) {
        r = OC_TOKENS_WITHDRAWN;
    } else if (!e && status == 200 && has_access) {
        r = OC_TOKENS_OK;
    }
    cJSON_Delete(root);
    return r;
}

#define RENEW_EARLY 300

int oc_renew_in(int expires_in)
{
    int life = expires_in > 0 ? expires_in : 3600;
    return life > 2 * RENEW_EARLY ? life - RENEW_EARLY : life / 2;
}

int oc_renew_wait(int nth)
{
    return nth <= 1 ? 120 : nth == 2 ? 300 : 600;
}

// ---- Request budget ---------------------------------------------------------------

#define MINUTE_MS 60000

void oc_limits_init(oc_limits_t *l)
{
    l->day = l->day_left = l->minute = l->minute_left = l->retry_after = -1;
}

void oc_limits_header(oc_limits_t *l, const char *name, const char *value)
{
    const struct {
        const char *name;
        int *to;
    } known[] = {
        {"X-RateLimit-Limit-day", &l->day},
        {"X-RateLimit-Remaining-day", &l->day_left},
        {"X-RateLimit-Limit-minute", &l->minute},
        {"X-RateLimit-Remaining-minute", &l->minute_left},
        // Of an unnamed period. Taken for the shorter one: a day's number
        // is large enough not to matter there.
        {"X-RateLimit-Remaining", &l->minute_left},
        {"RateLimit-Remaining", &l->minute_left},
        {"Retry-After", &l->retry_after},
    };
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (!strcasecmp(name, known[i].name)) {
            char *end;
            long v = strtol(value, &end, 10);
            if (end != value && v >= 0 && v < 100000000 && (!*end || *end == ' ' || *end == ',' || *end == ';')) {
                *known[i].to = (int)v;
            }
            return;
        }
    }
}

int oc_list_every(const oc_limits_t *l)
{
    bool small = l->day >= 0 && l->day < 1000;
    bool used_up = l->day_left >= 0 && l->day_left < 100;
    return small || used_up ? 1800 : 300;
}

int oc_pause(const oc_limits_t *l)
{
    int s = l->retry_after;
    return s < 0 ? 60 : s < 1 ? 1 : s > 86400 ? 86400 : s;
}

int oc_burst_wait(oc_burst_t *b, const oc_limits_t *l, int64_t now_ms)
{
    int64_t last = b->at[(b->next + OC_BURST - 1) % OC_BURST], oldest = b->at[b->next];
    int64_t from = 0;
    if (l->minute_left >= 0) {
        from = l->minute_left < 3 ? last : 0;
    } else {
        from = oldest;
    }
    if (from && now_ms - from < MINUTE_MS) {
        return (int)(MINUTE_MS - (now_ms - from));
    }
    b->at[b->next] = now_ms ? now_ms : 1;
    b->next = (b->next + 1) % OC_BURST;
    return 0;
}

// ---- Units ------------------------------------------------------------------------

// The service's words, by kb_mode_t.
static const char *const MODES[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "auto", [KB_MODE_COOL] = "cooling", [KB_MODE_HEAT] = "heating",
    [KB_MODE_DRY] = "dry",   [KB_MODE_FAN] = "fanOnly",
};

static const struct {
    const char *word, *shown;
} AIR[OC_PURIFIER_MODES] = {
    [OC_PURIFIER_MANUAL] = {"manualFan", "Manual"},
    {"autoFan", "Auto Fan"},
    {"econo", "Econo"},
    {"antiPollen", "Anti-Pollen"},
    {"circulator", "Circulator"},
    {"auto", "Auto"},
    {"moist", "Moist"},
};
#define AIR_AUTO_FAN 1
#define AIR_AUTO 5

static const struct {
    const char *name;
    uint32_t feature;
} FEATURES[] = {
    {"powerfulMode", KB_FEAT_POWERFUL},
    {"econoMode", KB_FEAT_ECONO},
    {"streamerMode", KB_FEAT_STREAMER},
};
#define N_FEATURES (sizeof(FEATURES) / sizeof(FEATURES[0]))

typedef struct {
    const char *word;
    uint8_t bit;
} word_t;
static const word_t FANS[] = {{"auto", OC_FAN_AUTO}, {"quiet", OC_FAN_QUIET}, {"fixed", OC_FAN_FIXED}, {0}};
static const word_t DIRS[] = {{"stop", OC_DIR_STOP}, {"swing", OC_DIR_SWING}, {"fixed", OC_DIR_FIXED}, {0}};

static uint8_t bit_of(const word_t *table, const char *word)
{
    for (; word && table->word; table++) {
        if (!strcmp(table->word, word)) {
            return table->bit;
        }
    }
    return 0;
}

static const char *word_of(const word_t *table, uint32_t bit)
{
    for (; table->word; table++) {
        if (table->bit == bit) {
            return table->word;
        }
    }
    return "";
}

// A characteristic's value as a word, a number, or an object.
static const char *word_at(const cJSON *o, const char *name)
{
    return text(item(o, name), "value");
}

static float number_of(const cJSON *o, const char *key)
{
    const cJSON *v = item(o, key);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : NAN;
}

static bool offers(const cJSON *characteristic, const char *word)
{
    const cJSON *v;
    cJSON_ArrayForEach(v, item(characteristic, "values")) {
        if (cJSON_IsString(v) && !strcmp(v->valuestring, word)) {
            return true;
        }
    }
    return false;
}

static uint8_t words_of(const word_t *table, const cJSON *characteristic)
{
    uint8_t bits = 0;
    const cJSON *v;
    cJSON_ArrayForEach(v, item(characteristic, "values")) {
        bits |= bit_of(table, cJSON_GetStringValue(v));
    }
    return bits;
}

static void read_target(const cJSON *control, const char *mode, oc_target_t *t)
{
    const cJSON *r = item(item(item(item(item(control, "value"), "operationModes"), mode), "setpoints"), "roomTemperature");
    t->value = number_of(r, "value");
    t->min = number_of(r, "minValue");
    t->max = number_of(r, "maxValue");
    float step = number_of(r, "stepValue");
    t->step = step >= 1 ? 1 : 0.5f;
}

static void read_fan(const cJSON *mode, oc_fan_t *f)
{
    const cJSON *speed = item(mode, "fanSpeed"), *now = item(speed, "currentMode");
    f->words = words_of(FANS, now);
    f->now = bit_of(FANS, text(now, "value"));
    const cJSON *fixed = item(item(speed, "modes"), "fixed");
    float v = number_of(fixed, "value"), lo = number_of(fixed, "minValue"), hi = number_of(fixed, "maxValue");
    if (hi >= 1 && hi <= KB_FAN_MAX_LEVELS) {
        f->level_max = (int8_t)hi;
        f->level_min = lo >= 1 && lo <= hi ? (int8_t)lo : 1;
        f->level = v >= f->level_min && v <= f->level_max ? (int8_t)v : 0;
    }
    const cJSON *dir = item(mode, "fanDirection");
    const cJSON *vert = item(item(dir, "vertical"), "currentMode"), *hor = item(item(dir, "horizontal"), "currentMode");
    f->v_words = words_of(DIRS, vert);
    f->v_now = bit_of(DIRS, text(vert, "value"));
    f->h_words = words_of(DIRS, hor);
    f->h_now = bit_of(DIRS, text(hor, "value"));
}

// Some adapters lose the sign of temperatures below zero: 251 for -5.
static float temperature(const cJSON *sensors, const char *name)
{
    float t = number_of(item(sensors, name), "value");
    if (t >= 128 && t <= 255) {
        t -= 256;
    }
    return t >= -50 && t <= 60 ? t : NAN;
}

static float within(const cJSON *sensors, const char *name, float max)
{
    float v = number_of(item(sensors, name), "value");
    return v >= 0 && v <= max ? v : NAN;
}

static bool starts_with(const char *s, const char *prefix)
{
    return s && !strncasecmp(s, prefix, strlen(prefix));
}

// The MAC address as 12 lower-case hex digits and with colons.
static bool read_mac(const char *in, char hex[OC_LOCAL_LEN], char colons[KB_MAC_LEN])
{
    int n = 0;
    bool any = false;
    for (const char *p = in ? in : ""; *p; p++) {
        if (*p == ':' || *p == '-' || *p == '.') {
            continue;
        }
        if (!isxdigit((unsigned char)*p) || n == 12) {
            return false;
        }
        any |= *p != '0';
        hex[n++] = (char)tolower((unsigned char)*p);
    }
    if (n != 12 || !any) {
        return false;
    }
    hex[12] = '\0';
    snprintf(colons, KB_MAC_LEN, "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s", hex, hex + 2, hex + 4, hex + 6, hex + 8, hex + 10);
    return true;
}

// Whether a name from the cloud can go into an address as it is.
static bool plain(const char *s, size_t cap)
{
    if (!s || !s[0] || strlen(s) >= cap) {
        return false;
    }
    for (; *s; s++) {
        if (!isalnum((unsigned char)*s) && !strchr("-_.", *s)) {
            return false;
        }
    }
    return true;
}

static void read_climate(const cJSON *point, oc_unit_t *u)
{
    const cJSON *op = item(point, "operationMode");
    const char *now = text(op, "value");
    const cJSON *fans = item(item(item(point, "fanControl"), "value"), "operationModes");
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (offers(op, MODES[m])) {
            u->modes |= KB_MODE_BIT(m);
        }
        if (now && !strcmp(now, MODES[m])) {
            u->mode = (int8_t)m;
        }
        read_target(item(point, "temperatureControl"), MODES[m], &u->target[m]);
        read_fan(item(fans, MODES[m]), &u->fan[m]);
    }
    if (now && !strcmp(now, "humidification")) {
        u->mode = KB_MODE_DRY;
    }
}

static void read_purifier(const cJSON *point, oc_unit_t *u)
{
    const cJSON *mode = item(point, "airPurificationMode"), *v;
    const char *now = text(mode, "value");
    cJSON_ArrayForEach(v, item(mode, "values")) {
        for (int i = 0; cJSON_IsString(v) && i < OC_PURIFIER_MODES; i++) {
            if (!strcmp(v->valuestring, AIR[i].word) && u->n_air < OC_PURIFIER_MODES) {
                if (now && !strcmp(now, AIR[i].word)) {
                    u->air_now = (int8_t)u->n_air;
                }
                u->air[u->n_air++] = (uint8_t)i;
                break;
            }
        }
    }
    read_fan(item(item(item(item(point, "fanControl"), "value"), "airPurificationModes"), AIR[OC_PURIFIER_MANUAL].word),
             &u->fan[0]);
}

bool oc_unit_read(const cJSON *gateway, oc_unit_t *u)
{
    memset(u, 0, sizeof(*u));
    u->power = u->mode = u->air_now = -1;
    u->room = u->outdoor = u->humidity = NAN;
    u->pm25 = u->pm10 = -1;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        u->target[m].value = NAN;
    }
    const char *id = text(gateway, "id");
    if (!id) {
        id = text(gateway, "_id"); // deprecated
    }
    if (!plain(id, sizeof(u->id))) {
        return false;
    }
    strcpy(u->id, id);
    const char *family = text(gateway, "deviceModel");
    u->hub = starts_with(family, "homehub") || starts_with(family, "home-control");
    bool water = starts_with(family, "altherma");
    // Without the field the unit counts as connected.
    u->online = !cJSON_IsFalse(item(item(gateway, "isCloudConnectionUp"), "value"));

    const cJSON *point, *own = NULL;
    const char *name = NULL, *indoor = NULL;
    cJSON_ArrayForEach(point, item(gateway, "managementPoints")) {
        const char *type = text(point, "managementPointType");
        if (!type) {
            continue;
        }
        if (!strcmp(type, "gateway")) {
            read_mac(word_at(point, "macAddress"), u->local, u->mac);
            copy(u->gateway, sizeof(u->gateway), word_at(point, "modelInfo"));
            copy(u->firmware, sizeof(u->firmware), word_at(point, "firmwareVersion"));
        } else if (!strcmp(type, "climateControl")) {
            own = own ? own : point;
        } else if (!strcmp(type, "indoorUnit")) {
            indoor = word_at(point, "modelInfo");
        } else if (!strncmp(type, "domesticHotWater", 16) || !strcmp(type, "indoorUnitHydro")) {
            water = true;
        }
    }
    for (char *p = u->firmware; *p; p++) {
        *p = *p == '_' ? '.' : *p;
    }
    if (!u->mac[0]) {
        uint8_t h[KB_SHA256_LEN];
        kb_sha256(u->id, strlen(u->id), h);
        for (int i = 0; i < 8; i++) {
            snprintf(u->local + 2 * i, 3, "%02x", h[i]);
        }
    }
    const char *point_id = text(own, "embeddedId");
    if (own && plain(point_id, sizeof(u->point))) {
        strcpy(u->point, point_id);
        name = word_at(own, "name");
        if (item(own, "airPurificationMode")) {
            read_purifier(own, u);
            u->kind = u->n_air ? KB_KIND_AIR_PURIFIER : KB_KIND_UNKNOWN;
        } else if (item(own, "operationMode") && !water) {
            read_climate(own, u);
            for (int m = 0; m < KB_MODE_COUNT; m++) {
                if (!isnan(u->target[m].value)) {
                    u->kind = KB_KIND_CLIMATE;
                }
            }
        }
    }
    copy(u->model, sizeof(u->model), indoor && indoor[0] ? indoor : u->gateway);
    copy(u->name, sizeof(u->name), name && name[0] ? name : u->model);
    if (!u->kind) {
        return true;
    }
    const char *on = word_at(own, "onOffMode");
    u->power = !on ? -1 : !strcmp(on, "on");
    u->holiday = cJSON_IsTrue(item(item(own, "isHolidayModeActive"), "value"));
    for (size_t i = 0; i < N_FEATURES; i++) {
        const cJSON *f = item(own, FEATURES[i].name);
        const char *v = text(f, "value");
        // `settable` may be false for a moment, for a unit that is off; the
        // words it takes stay.
        if (offers(f, "on") && offers(f, "off")) {
            u->feat |= FEATURES[i].feature;
            u->feat_on |= v && !strcmp(v, "on") ? FEATURES[i].feature : 0;
        }
    }
    const cJSON *sensors = item(item(own, "sensoryData"), "value");
    u->room = temperature(sensors, "roomTemperature");
    u->outdoor = temperature(sensors, "outdoorTemperature");
    u->humidity = within(sensors, "roomHumidity", 100);
    float pm25 = within(sensors, "pm25Concentration", 9999), pm10 = within(sensors, "pm10Concentration", 9999);
    u->pm25 = isnan(pm25) ? -1 : (int32_t)lroundf(pm25);
    u->pm10 = isnan(pm10) ? -1 : (int32_t)lroundf(pm10);
    return true;
}

static uint8_t kb_fan(const oc_fan_t *f)
{
    if (f->now == OC_FAN_QUIET) {
        return KB_FAN_QUIET;
    }
    return f->now == OC_FAN_FIXED && f->level > 0 ? KB_FAN_LEVEL(f->level) : KB_FAN_AUTO;
}

static void climate_to_kb(const oc_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (u->mode >= 0) {
        state->mode = (uint8_t)u->mode;
    }
    caps->modes = u->modes;
    float lo = NAN, hi = NAN, step = 1;
    uint8_t words = 0, v = 0, h = 0;
    int top = 0;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        const oc_target_t *t = &u->target[m];
        const oc_fan_t *f = &u->fan[m];
        state->setpoint[m] = t->value;
        if (!isnan(t->value) && t->max > t->min) {
            lo = isnan(lo) || t->min < lo ? t->min : lo;
            hi = isnan(hi) || t->max > hi ? t->max : hi;
            step = t->step < step ? t->step : step;
        }
        words |= f->words;
        v |= f->v_words;
        h |= f->h_words;
        top = (f->words & OC_FAN_FIXED) && f->level_max > top ? f->level_max : top;
    }
    if (hi > lo) {
        caps->setpoint_min = lo;
        caps->setpoint_max = hi;
        caps->setpoint_step = step;
    }
    caps->fan_auto = words & OC_FAN_AUTO;
    caps->fan_quiet = words & OC_FAN_QUIET;
    caps->fan_levels = (uint8_t)top;
    caps->fan_control = caps->fan_auto + caps->fan_quiet + caps->fan_levels > 1;
    caps->swing_v = v & OC_DIR_SWING;
    caps->swing_h = h & OC_DIR_SWING;
    const oc_fan_t *now = &u->fan[state->mode < KB_MODE_COUNT ? state->mode : 0];
    state->fan = kb_fan(now);
    state->swing_v = now->v_now == OC_DIR_SWING;
    state->swing_h = now->h_now == OC_DIR_SWING;
}

static bool has_air(const oc_unit_t *u, int mode)
{
    for (int i = 0; i < u->n_air; i++) {
        if (u->air[i] == mode) {
            return true;
        }
    }
    return false;
}

static void purifier_to_kb(const oc_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    caps->modes = u->n_air;
    for (int i = 0; i < u->n_air; i++) {
        copy(caps->mode_names[i], KB_MODE_NAME_LEN, AIR[u->air[i]].shown);
    }
    const oc_fan_t *f = &u->fan[0];
    caps->fan_auto = has_air(u, AIR_AUTO_FAN) || has_air(u, AIR_AUTO);
    caps->fan_quiet = false;
    caps->fan_levels = has_air(u, OC_PURIFIER_MANUAL) ? (uint8_t)f->level_max : 0;
    caps->fan_control = caps->fan_auto + caps->fan_levels > 1;
    if (u->air_now >= 0) {
        state->mode = (uint8_t)u->air_now;
        state->fan = u->air[u->air_now] == OC_PURIFIER_MANUAL && f->level > 0 ? KB_FAN_LEVEL(f->level) : KB_FAN_AUTO;
    }
}

void oc_unit_to_kb(const oc_unit_t *u, kb_state_t *state, kb_caps_t *caps)
{
    if (u->power >= 0) {
        state->power = u->power == 1;
    }
    if (u->kind == KB_KIND_AIR_PURIFIER) {
        purifier_to_kb(u, state, caps);
    } else {
        climate_to_kb(u, state, caps);
    }
    caps->features = u->feat;
    state->features = u->feat_on;
    // A part once reported stays, whether or not this list has it.
    caps->room_temp |= !isnan(u->room);
    caps->outdoor_temp |= !isnan(u->outdoor);
    caps->humidity |= !isnan(u->humidity);
    caps->pm25 |= u->pm25 >= 0;
    caps->pm10 |= u->pm10 >= 0;
    state->room_temp = u->room;
    state->outdoor_temp = u->outdoor;
    state->humidity = u->humidity;
    state->pm25 = u->pm25;
    state->pm10 = u->pm10;
}

// ---- The list as it arrives ---------------------------------------------------------

struct oc_list {
    size_t max;
    oc_list_cb cb;
    void *ctx;
    char *buf;
    size_t len, cap;
    size_t object;                      // bytes of the current one, kept or not
    int depth;                          // 0 before the list, 1 in it, more in an object
    bool in_string, escaped, begun, whole, bad;
    size_t bytes, longest;
    int left_out;
};

oc_list_t *oc_list_new(size_t max, oc_list_cb cb, void *ctx)
{
    oc_list_t *l = calloc(1, sizeof(*l));
    if (l) {
        l->max = max;
        l->cb = cb;
        l->ctx = ctx;
    }
    return l;
}

static bool keep(oc_list_t *l, char c)
{
    if (l->object++ >= l->max) {
        return true; // too long: only counted from here on
    }
    if (l->len + 2 > l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 8192;
        char *more = realloc(l->buf, cap);
        if (!more) {
            return false;
        }
        l->buf = more;
        l->cap = cap;
    }
    l->buf[l->len++] = c;
    return true;
}

static void object_done(oc_list_t *l)
{
    l->longest = l->object > l->longest ? l->object : l->longest;
    if (l->object > l->max) {
        l->left_out++;
    } else {
        l->buf[l->len] = '\0';
        l->cb(l->buf, l->len, l->ctx);
    }
    l->len = l->object = 0;
}

bool oc_list_feed(oc_list_t *l, const char *data, size_t len)
{
    for (size_t i = 0; i < len && !l->bad && !l->whole; i++) {
        char c = data[i];
        l->bytes++;
        if (l->depth <= 1) {
            if (isspace((unsigned char)c) || (l->depth && c == ',')) {
                continue;
            }
            if (!l->depth && c == '[') {
                l->depth = 1;
            } else if (l->depth && c == ']') {
                l->whole = true;
            } else if (l->depth && c == '{') {
                l->depth = 2;
                l->bad = !keep(l, c);
            } else {
                l->bad = true;
            }
            continue;
        }
        l->bad = !keep(l, c);
        if (l->in_string) {
            if (l->escaped) {
                l->escaped = false;
            } else if (c == '\\') {
                l->escaped = true;
            } else if (c == '"') {
                l->in_string = false;
            }
        } else if (c == '"') {
            l->in_string = true;
        } else if (c == '{' || c == '[') {
            l->depth++;
        } else if ((c == '}' || c == ']') && --l->depth == 1 && !l->bad) {
            object_done(l);
        }
    }
    return !l->bad;
}

bool oc_list_whole(const oc_list_t *l)
{
    return l->whole && !l->bad;
}

size_t oc_list_bytes(const oc_list_t *l)
{
    return l->bytes;
}

size_t oc_list_longest(const oc_list_t *l)
{
    return l->longest;
}

int oc_list_left_out(const oc_list_t *l)
{
    return l->left_out;
}

void oc_list_free(oc_list_t *l)
{
    if (l) {
        free(l->buf);
        free(l);
    }
}

// ---- Commands -----------------------------------------------------------------------

static const oc_fan_t *fan_at(const oc_unit_t *u, const oc_step_t *s)
{
    return &u->fan[s->mode < KB_MODE_COUNT ? s->mode : 0];
}

void oc_step_apply(oc_unit_t *u, const oc_step_t *s)
{
    oc_fan_t *f = &u->fan[s->mode < KB_MODE_COUNT ? s->mode : 0];
    switch ((oc_set_t)s->set) {
    case OC_SET_POWER:
        u->power = (int8_t)s->arg;
        break;
    case OC_SET_MODE:
        u->mode = (int8_t)s->arg;
        break;
    case OC_SET_AIR:
        for (int i = 0; i < u->n_air; i++) {
            if (u->air[i] == s->arg) {
                u->air_now = (int8_t)i;
            }
        }
        break;
    case OC_SET_TARGET:
        u->target[s->mode].value = s->number;
        break;
    case OC_SET_FAN:
        f->now = (uint8_t)s->arg;
        break;
    case OC_SET_LEVEL:
        f->level = (int8_t)s->number;
        break;
    case OC_SET_DIR_V:
        f->v_now = (uint8_t)s->arg;
        break;
    case OC_SET_DIR_H:
        f->h_now = (uint8_t)s->arg;
        break;
    case OC_SET_FEATURE: {
        uint32_t bit = s->arg & ~OC_FEATURE_ON;
        u->feat_on = s->arg & OC_FEATURE_ON ? u->feat_on | bit : u->feat_on & ~bit;
        break;
    }
    }
}

bool oc_step_done(const oc_unit_t *u, const oc_step_t *s)
{
    const oc_fan_t *f = fan_at(u, s);
    switch ((oc_set_t)s->set) {
    case OC_SET_POWER:
        return u->power == (int8_t)s->arg;
    case OC_SET_MODE:
        return u->mode == (int8_t)s->arg;
    case OC_SET_AIR:
        return u->air_now >= 0 && u->air[u->air_now] == s->arg;
    case OC_SET_TARGET:
        return fabsf(u->target[s->mode].value - s->number) < 0.05f;
    case OC_SET_FAN:
        return f->now == s->arg;
    case OC_SET_LEVEL:
        return f->level == (int8_t)s->number;
    case OC_SET_DIR_V:
        return f->v_now == s->arg;
    case OC_SET_DIR_H:
        return f->h_now == s->arg;
    case OC_SET_FEATURE:
        return !(u->feat_on & s->arg) == !(s->arg & OC_FEATURE_ON);
    }
    return false;
}

typedef struct {
    const oc_unit_t *u;
    bool fresh;
    oc_step_t *steps;
    int n;
    bool any;                           // something was asked for that this unit has
} plan_t;

static void put(plan_t *p, oc_step_t s)
{
    p->any = true;
    s.air = p->u->kind == KB_KIND_AIR_PURIFIER;
    if (p->n < OC_STEPS_MAX && !(p->fresh && oc_step_done(p->u, &s))) {
        p->steps[p->n++] = s;
    }
}

// A numbered level in the mode the unit will be in.
static void plan_level(plan_t *p, const oc_fan_t *f, int mode, int level)
{
    if (!(f->words & OC_FAN_FIXED) || !f->level_max) {
        return;
    }
    level = level < f->level_min ? f->level_min : level > f->level_max ? f->level_max : level;
    if (f->words != OC_FAN_FIXED) {
        put(p, (oc_step_t){.set = OC_SET_FAN, .mode = (uint8_t)mode, .arg = OC_FAN_FIXED});
    }
    put(p, (oc_step_t){.set = OC_SET_LEVEL, .mode = (uint8_t)mode, .number = (float)level});
}

static void plan_louver(plan_t *p, oc_set_t set, int mode, uint8_t words, bool on)
{
    uint8_t want = on ? OC_DIR_SWING : words & OC_DIR_STOP ? OC_DIR_STOP : OC_DIR_FIXED;
    if ((words & OC_DIR_SWING) && (words & want)) {
        put(p, (oc_step_t){.set = (uint8_t)set, .mode = (uint8_t)mode, .arg = want});
    }
}

static oc_plan_t plan_climate(plan_t *p, const kb_change_t *chg)
{
    const oc_unit_t *u = p->u;
    int mode = u->mode;
    if (chg->mask & KB_CHG_MODE) {
        if (chg->mode >= KB_MODE_COUNT || !(u->modes & KB_MODE_BIT(chg->mode))) {
            return OC_PLAN_NO_MODE;
        }
        mode = chg->mode;
        put(p, (oc_step_t){.set = OC_SET_MODE, .arg = (uint32_t)mode});
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 ? chg->setpoint_mode : mode;
        const oc_target_t *t = m >= 0 && m < KB_MODE_COUNT ? &u->target[m] : NULL;
        if (t && !isnan(t->value)) {
            float v = roundf(chg->setpoint / t->step) * t->step;
            v = v < t->min ? t->min : v > t->max ? t->max : v;
            put(p, (oc_step_t){.set = OC_SET_TARGET, .mode = (uint8_t)m, .number = v});
        }
    }
    if (mode < 0) {
        return OC_PLAN_OK; // the rest belongs to a mode
    }
    const oc_fan_t *f = &u->fan[mode];
    if (chg->mask & KB_CHG_FAN) {
        if (chg->fan == KB_FAN_AUTO || chg->fan == KB_FAN_QUIET) {
            uint8_t word = chg->fan == KB_FAN_AUTO ? OC_FAN_AUTO : OC_FAN_QUIET;
            if (f->words & word) {
                put(p, (oc_step_t){.set = OC_SET_FAN, .mode = (uint8_t)mode, .arg = word});
            } else if (word == OC_FAN_QUIET) {
                plan_level(p, f, mode, 1);
            }
        } else {
            plan_level(p, f, mode, chg->fan - KB_FAN_L1 + 1);
        }
    }
    if (chg->mask & KB_CHG_SWING_V) {
        plan_louver(p, OC_SET_DIR_V, mode, f->v_words, chg->swing_v);
    }
    if (chg->mask & KB_CHG_SWING_H) {
        plan_louver(p, OC_SET_DIR_H, mode, f->h_words, chg->swing_h);
    }
    return OC_PLAN_OK;
}

static oc_plan_t plan_purifier(plan_t *p, const kb_change_t *chg)
{
    const oc_unit_t *u = p->u;
    if (chg->mask & KB_CHG_MODE) {
        if (chg->mode >= u->n_air) {
            return OC_PLAN_NO_MODE;
        }
        put(p, (oc_step_t){.set = OC_SET_AIR, .arg = u->air[chg->mode]});
    }
    if (chg->mask & KB_CHG_FAN) {
        if (chg->fan >= KB_FAN_L1) {
            if (has_air(u, OC_PURIFIER_MANUAL)) {
                put(p, (oc_step_t){.set = OC_SET_AIR, .arg = OC_PURIFIER_MANUAL});
                plan_level(p, &u->fan[0], 0, chg->fan - KB_FAN_L1 + 1);
            }
        } else if (chg->mask & KB_CHG_MODE) {
            // The mode asked for sets the fan by itself.
        } else if (has_air(u, AIR_AUTO_FAN) || has_air(u, AIR_AUTO)) {
            put(p, (oc_step_t){.set = OC_SET_AIR, .arg = has_air(u, AIR_AUTO_FAN) ? AIR_AUTO_FAN : AIR_AUTO});
        }
    }
    return OC_PLAN_OK;
}

oc_plan_t oc_plan(const oc_unit_t *u, const kb_change_t *chg, bool fresh, oc_step_t *steps, int *n)
{
    plan_t p = {.u = u, .fresh = fresh, .steps = steps};
    *n = 0;
    if (chg->mask & KB_CHG_POWER) {
        put(&p, (oc_step_t){.set = OC_SET_POWER, .arg = chg->power});
        if (!chg->power) {
            *n = p.n;
            return OC_PLAN_OK;
        }
    }
    oc_plan_t r = u->kind == KB_KIND_AIR_PURIFIER ? plan_purifier(&p, chg) : plan_climate(&p, chg);
    if (r != OC_PLAN_OK) {
        return r;
    }
    for (size_t i = 0; (chg->mask & KB_CHG_FEATURES) && i < N_FEATURES; i++) {
        uint32_t bit = FEATURES[i].feature;
        if (chg->feature_mask & u->feat & bit) {
            put(&p, (oc_step_t){.set = OC_SET_FEATURE, .arg = bit | (chg->feature_values & bit ? OC_FEATURE_ON : 0)});
        }
    }
    *n = p.n;
    return p.any ? OC_PLAN_OK : OC_PLAN_NOTHING;
}

static const char *step_name(const oc_step_t *s)
{
    switch ((oc_set_t)s->set) {
    case OC_SET_POWER:
        return "onOffMode";
    case OC_SET_MODE:
        return "operationMode";
    case OC_SET_AIR:
        return "airPurificationMode";
    case OC_SET_TARGET:
        return "temperatureControl";
    case OC_SET_FEATURE:
        for (size_t i = 0; i < N_FEATURES; i++) {
            if (s->arg & FEATURES[i].feature) {
                return FEATURES[i].name;
            }
        }
        return "";
    default:
        return "fanControl";
    }
}

bool oc_step_url(char *out, size_t cap, const char *base, const oc_unit_t *u, const oc_step_t *s)
{
    int n = snprintf(out, cap, "%s/gateway-devices/%s/management-points/%s/characteristics/%s", base, u->id, u->point,
                     step_name(s));
    return n > 0 && (size_t)n < cap;
}

bool oc_step_body(char *out, size_t cap, const oc_step_t *s)
{
    char fan[64];
    snprintf(fan, sizeof(fan), "%s/%s", s->air ? "/airPurificationModes" : "/operationModes",
             s->air ? AIR[OC_PURIFIER_MANUAL].word : MODES[s->mode]);
    int n = -1;
    switch ((oc_set_t)s->set) {
    case OC_SET_POWER:
        n = snprintf(out, cap, "{\"value\":\"%s\"}", s->arg ? "on" : "off");
        break;
    case OC_SET_FEATURE:
        n = snprintf(out, cap, "{\"value\":\"%s\"}", s->arg & OC_FEATURE_ON ? "on" : "off");
        break;
    case OC_SET_MODE:
        n = snprintf(out, cap, "{\"value\":\"%s\"}", MODES[s->arg]);
        break;
    case OC_SET_AIR:
        n = snprintf(out, cap, "{\"value\":\"%s\"}", AIR[s->arg].word);
        break;
    case OC_SET_TARGET:
        n = snprintf(out, cap, "{\"path\":\"/operationModes/%s/setpoints/roomTemperature\",\"value\":%g}", MODES[s->mode],
                     (double)s->number);
        break;
    case OC_SET_FAN:
        n = snprintf(out, cap, "{\"path\":\"%s/fanSpeed/currentMode\",\"value\":\"%s\"}", fan, word_of(FANS, s->arg));
        break;
    case OC_SET_LEVEL:
        n = snprintf(out, cap, "{\"path\":\"%s/fanSpeed/modes/fixed\",\"value\":%d}", fan, (int)s->number);
        break;
    case OC_SET_DIR_V:
    case OC_SET_DIR_H:
        n = snprintf(out, cap, "{\"path\":\"%s/fanDirection/%s/currentMode\",\"value\":\"%s\"}", fan,
                     s->set == OC_SET_DIR_V ? "vertical" : "horizontal", word_of(DIRS, s->arg));
        break;
    }
    return n > 0 && (size_t)n < cap;
}

oc_answer_t oc_answer(int status, const char *body, char why[OC_WHY_LEN])
{
    why[0] = '\0';
    if (status >= 200 && status < 300) {
        return OC_ANSWER_DONE;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    reason(why, text(root, "code"));
    cJSON_Delete(root);
    return status == 401 ? OC_ANSWER_TOKEN
           : status == 429 ? OC_ANSWER_LIMITED
           : status >= 500 ? OC_ANSWER_AGAIN
                           : OC_ANSWER_REFUSED;
}

// Whether two steps set the same thing.
static bool same_place(const oc_step_t *a, const oc_step_t *b)
{
    return a->set == b->set && a->mode == b->mode &&
           (a->set != OC_SET_FEATURE || (a->arg & b->arg & ~OC_FEATURE_ON));
}

void oc_overlay_add(oc_overlay_t *o, const oc_step_t *steps, int n, int64_t now_ms)
{
    for (int i = 0; i < n; i++) {
        int kept = 0;
        for (int j = 0; j < o->n; j++) {
            if (!same_place(&o->s[j], &steps[i])) {
                o->s[kept++] = o->s[j];
            }
        }
        o->n = kept;
        if (o->n == OC_STEPS_MAX) { // the oldest goes
            memmove(o->s, o->s + 1, sizeof(o->s[0]) * (OC_STEPS_MAX - 1));
            o->n--;
        }
        o->s[o->n++] = steps[i];
    }
    o->sent_ms = now_ms;
}

void oc_overlay_lay(oc_overlay_t *o, oc_unit_t *u, int64_t read_ms, int64_t now_ms)
{
    bool newer = read_ms > o->sent_ms;
    if (newer && now_ms - o->sent_ms > OC_OVERLAY_MS) {
        o->n = 0;
    }
    int kept = 0;
    for (int i = 0; i < o->n; i++) {
        if (newer && oc_step_done(u, &o->s[i])) {
            continue;
        }
        o->s[kept++] = o->s[i];
    }
    o->n = kept;
    for (int i = 0; i < o->n; i++) {
        oc_step_apply(u, &o->s[i]);
    }
}
