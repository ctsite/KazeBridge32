// SPDX-License-Identifier: GPL-3.0-or-later
//
// Airzone's Local API without the network. See az_proto.h.

#include "az_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define BIT(n) (1u << (n))

// Targets an air conditioner takes, in °C. What lies outside is a value the
// device has no reading for (6553.5), or a water circuit's.
#define TARGET_MIN 5.0f
#define TARGET_MAX 45.0f
// The range when a device tells none.
#define RANGE_MIN 15.0f
#define RANGE_MAX 30.0f

// ---- HTTP -----------------------------------------------------------------------

size_t az_http_request(char *out, size_t n, const char *method, const char *path, const char *host, uint16_t port,
                       const char *json)
{
    size_t body = json ? strlen(json) : 0;
    bool v6 = strchr(host, ':') != NULL;
    int len = snprintf(out, n,
                       "%s %s HTTP/1.1\r\nHost: %s%s%s:%u\r\nAccept: */*\r\nContent-Type: text/json\r\n"
                       "Content-Length: %u\r\n\r\n%s",
                       method, path, v6 ? "[" : "", host, v6 ? "]" : "", (unsigned)port, (unsigned)body,
                       json ? json : "");
    return len > 0 && (size_t)len < n ? (size_t)len : 0;
}

// Where the headers end, or NULL. Lines may end with a bare LF.
static char *headers_end(char *buf)
{
    for (char *p = strchr(buf, '\n'); p; p = strchr(p + 1, '\n')) {
        if (p[1] == '\n') {
            return p + 2;
        }
        if (p[1] == '\r' && p[2] == '\n') {
            return p + 3;
        }
    }
    return NULL;
}

// The value of a header, or NULL. Its line ends at any control character.
static const char *header(const char *buf, const char *end, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = strchr(buf, '\n'); p && p + 1 < end; p = strchr(p + 1, '\n')) {
        if (strncasecmp(p + 1, name, n) == 0 && p[1 + n] == ':') {
            p += n + 2;
            return p + strspn(p, " \t");
        }
    }
    return NULL;
}

// Join the chunks in place. The state is DONE once the last one is there.
static az_http_state_t unchunk(char *body, size_t len, size_t *out)
{
    size_t from = 0, to = 0;
    // First whether all is there: joining moves what a later look needs.
    for (int pass = 0; pass < 2; pass++) {
        from = to = 0;
        for (;;) {
            char *nl = memchr(body + from, '\n', len - from);
            if (!nl) {
                return AZ_HTTP_MORE;
            }
            char *stop;
            unsigned long size = strtoul(body + from, &stop, 16);
            if (stop == body + from) {
                return AZ_HTTP_BAD;
            }
            from = (size_t)(nl - body) + 1;
            if (size == 0) {
                break;
            }
            if (size > len - from) {
                return AZ_HTTP_MORE;
            }
            if (pass) {
                memmove(body + to, body + from, size);
            }
            to += size;
            from += size;
            nl = memchr(body + from, '\n', len - from);
            if (!nl) {
                return AZ_HTTP_MORE;
            }
            from = (size_t)(nl - body) + 1;
        }
    }
    body[to] = '\0';
    *out = to;
    return AZ_HTTP_DONE;
}

// Whether the text holds one whole JSON object or array.
static bool json_whole(const char *s)
{
    int depth = 0;
    bool text = false;
    for (; *s; s++) {
        if (text) {
            if (*s == '\\' && s[1]) {
                s++;
            } else if (*s == '"') {
                text = false;
            }
        } else if (*s == '"') {
            text = true;
        } else if (*s == '{' || *s == '[') {
            depth++;
        } else if ((*s == '}' || *s == ']') && --depth <= 0) {
            return true;
        }
    }
    return false;
}

az_http_state_t az_http_parse(char *buf, size_t len, bool closed, az_http_reply_t *r)
{
    memset(r, 0, sizeof(*r));
    buf[len] = '\0';
    size_t known = len < 5 ? len : 5;
    if (strncmp(buf, "HTTP/", known) != 0) {
        return AZ_HTTP_BAD;
    }
    char *body = headers_end(buf);
    if (!body) {
        return closed ? AZ_HTTP_BAD : AZ_HTTP_MORE;
    }
    const char *sp = strchr(buf, ' ');
    r->status = sp && sp < body ? atoi(sp + 1) : 0;
    if (r->status < 100) {
        return AZ_HTTP_BAD;
    }
    r->body = body;
    r->len = len - (size_t)(body - buf);
    const char *chunked = header(buf, body, "Transfer-Encoding");
    const char *length = header(buf, body, "Content-Length");
    if (chunked && strncasecmp(chunked, "chunked", 7) == 0) {
        az_http_state_t s = unchunk(body, r->len, &r->len);
        return s == AZ_HTTP_MORE && closed ? AZ_HTTP_BAD : s;
    }
    if (length) {
        size_t want = strtoul(length, NULL, 10);
        if (r->len < want) {
            return closed ? AZ_HTTP_BAD : AZ_HTTP_MORE;
        }
        r->len = want;
        body[want] = '\0';
        return AZ_HTTP_DONE;
    }
    return closed || json_whole(body) ? AZ_HTTP_DONE : AZ_HTTP_MORE;
}

// ---- Reading JSON ---------------------------------------------------------------

// The spelling of the keys varies between firmware versions in nothing but
// its capitals, which cJSON_GetObjectItem doesn't look at.
static float number(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItem(o, key);
    return cJSON_IsNumber(v) ? (float)v->valuedouble : cJSON_IsBool(v) ? (float)cJSON_IsTrue(v) : NAN;
}

static int integer(const cJSON *o, const char *key, int fallback)
{
    float v = number(o, key);
    return isnan(v) || v < -1000 || v > 100000 ? fallback : (int)v;
}

// A text without the spaces around it, cut between characters.
static void text(const cJSON *o, const char *key, char *out, size_t n)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(o, key));
    s = s ? s + strspn(s, " \t\r\n") : "";
    size_t len = strlen(s);
    if (len >= n) {
        len = n - 1;
        while (len && ((unsigned char)s[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    while (len && isspace((unsigned char)s[len - 1])) {
        len--;
    }
    memcpy(out, s, len);
    out[len] = '\0';
}

// The first text among a reply's errors: an array of objects, one object,
// or an object with the numbers of the zone beside the error.
static const char *first_text(const cJSON *errors)
{
    if (cJSON_IsString(errors)) {
        return errors->valuestring[0] ? errors->valuestring : NULL;
    }
    if (!cJSON_IsArray(errors) && !cJSON_IsObject(errors)) {
        return NULL;
    }
    const cJSON *e;
    cJSON_ArrayForEach(e, errors)
    {
        const char *s = cJSON_IsString(e) || cJSON_IsObject(e) ? first_text(e) : NULL;
        if (s) {
            return s;
        }
    }
    return NULL;
}

static bool has(const char *s, const char *part)
{
    size_t n = strlen(part);
    for (; *s; s++) {
        if (strncasecmp(s, part, n) == 0) {
            return true;
        }
    }
    return false;
}

az_refusal_t az_refusal(const cJSON *root, char *out, size_t n)
{
    const char *s = first_text(cJSON_GetObjectItem(root, "errors"));
    snprintf(out, n, "%s", s ? s : "");
    if (!s) {
        return AZ_REFUSED_NOT;
    }
    if (has(s, "malformed")) {
        return AZ_REFUSED_BUSY;
    }
    if (has(s, "method")) {
        return AZ_REFUSED_METHOD;
    }
    // "systemid not avaiable" is how the devices spell it.
    if ((has(s, "systemid") || has(s, "zoneid")) &&
        (has(s, "out of range") || has(s, "not ava") || has(s, "not provided"))) {
        return AZ_REFUSED_ID;
    }
    return AZ_REFUSED_OTHER;
}

bool az_server_read(const cJSON *root, az_server_t *s)
{
    memset(s, 0, sizeof(*s));
    const char *mac = cJSON_GetStringValue(cJSON_GetObjectItem(root, "mac"));
    int n = 0;
    for (; mac && *mac; mac++) {
        if (isxdigit((unsigned char)*mac)) {
            if (n == AZ_MAC_LEN - 1) {
                n = 0;
                break;
            }
            s->mac[n++] = (char)tolower((unsigned char)*mac);
        } else if (*mac != ':' && *mac != '-') {
            n = 0;
            break;
        }
    }
    s->mac[n == AZ_MAC_LEN - 1 ? n : 0] = '\0';
    // All zeros or all ones is a device that doesn't know its own.
    if (strspn(s->mac, "0") == AZ_MAC_LEN - 1 || strspn(s->mac, "f") == AZ_MAC_LEN - 1) {
        s->mac[0] = '\0';
    }
    char type[24];
    text(root, "ws_type", type, sizeof(type));
    s->aidoo = has(type, "aidoo");
    text(root, "ws_firmware", s->fw, sizeof(s->fw));
    return s->mac[0] != '\0';
}

// Call `each` for every object of a reply that stands for a zone or a
// system: {"data": [..]}, {"data": {..}}, {"systems": [{"data": [..]}, ..]}
// or {"systems": [{..}, ..]}. False when the reply has neither key.
typedef void (*each_t)(const cJSON *o, void *ctx);

static bool walk(const cJSON *root, each_t each, void *ctx)
{
    const cJSON *data = cJSON_GetObjectItem(root, "data"), *systems = cJSON_GetObjectItem(root, "systems"), *e;
    if (cJSON_IsObject(data)) {
        each(data, ctx);
        return true;
    }
    if (cJSON_IsArray(data)) {
        cJSON_ArrayForEach(e, data)
        {
            each(e, ctx);
        }
        return true;
    }
    if (!cJSON_IsArray(systems)) {
        return false;
    }
    cJSON_ArrayForEach(e, systems)
    {
        if (!walk(e, each, ctx)) {
            each(e, ctx);
        }
    }
    return true;
}

typedef struct {
    void *out;
    int n;
    int max;
} fill_t;

static void add_system(const cJSON *o, void *ctx)
{
    fill_t *f = ctx;
    int id = integer(o, "systemID", 0);
    if (id < 1 || id > AZ_MAX_ID || f->n >= f->max) {
        return;
    }
    az_system_t *s = (az_system_t *)f->out + f->n++;
    memset(s, 0, sizeof(*s));
    s->system = (uint8_t)id;
    int tech = integer(o, "system_technology", 0), type = integer(o, "system_type", 0);
    s->tech = tech > 0 && tech <= AZ_TECH_HOT_WATER ? (uint8_t)tech : AZ_TECH_UNKNOWN;
    s->type = type > 0 && type < 100 ? (uint8_t)type : 0;
    text(o, "manufacturer", s->maker, sizeof(s->maker));
}

int az_systems_read(const cJSON *root, az_system_t *out, int max)
{
    fill_t f = {.out = out, .max = max};
    walk(root, add_system, &f);
    return f.n;
}

// ---- Temperatures ---------------------------------------------------------------

static float to_c(bool fahrenheit, float t)
{
    return fahrenheit ? (t - 32) * 5 / 9 : t;
}

static float from_c(bool fahrenheit, float t)
{
    return fahrenheit ? t * 9 / 5 + 32 : t;
}

static float half(float t)
{
    return roundf(t * 2) / 2;
}

// A target as kb_core has it. Whole degrees Fahrenheit become half degrees
// Celsius, which name the same degree on the way back.
static float target_c(const az_zone_t *z, float t)
{
    return z->fahrenheit ? half(to_c(true, t)) : t;
}

static float target(const cJSON *o, const char *key, bool fahrenheit)
{
    float t = number(o, key), c = to_c(fahrenheit, t);
    return !isnan(c) && c >= TARGET_MIN && c <= TARGET_MAX ? t : NAN;
}

// A limit. Some firmware gives those in Fahrenheit ten times too small, or
// ten times too large.
static float limit(const cJSON *o, const char *key, bool fahrenheit)
{
    float t = number(o, key);
    if (fahrenheit && t > 0) {
        t = t < 20 ? t * 10 : t > 200 ? t / 10 : t;
    }
    float c = to_c(fahrenheit, t);
    return !isnan(c) && t != 0 && c >= TARGET_MIN && c <= TARGET_MAX ? t : NAN;
}

static az_range_t range(const cJSON *o, const char *min, const char *max, bool fahrenheit)
{
    az_range_t r = {limit(o, min, fahrenheit), limit(o, max, fahrenheit)};
    if (!isnan(r.min) && !isnan(r.max) && r.min >= r.max) {
        r.min = r.max = NAN;
    }
    return r;
}

// A reading, in °C. The devices say 0 for what they have no sensor for.
static float reading(const cJSON *o, const char *key, bool fahrenheit)
{
    float t = number(o, key), c = to_c(fahrenheit, t);
    return !isnan(c) && t != 0 && c > -50 && c < 80 ? roundf(c * 10) / 10 : NAN;
}

// ---- Zones ----------------------------------------------------------------------

static uint8_t number_bits(const cJSON *list)
{
    uint32_t bits = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, list)
    {
        if (cJSON_IsNumber(e) && e->valueint >= 0 && e->valueint < 8) {
            bits |= BIT(e->valueint);
        }
    }
    return (uint8_t)bits;
}

static bool any_key(const cJSON *o, const char *prefix)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, o)
    {
        if (e->string && strncasecmp(e->string, prefix, strlen(prefix)) == 0) {
            return true;
        }
    }
    return false;
}

static void add_zone(const cJSON *o, void *ctx)
{
    fill_t *f = ctx;
    int system = integer(o, "systemID", 0), zone = integer(o, "zoneID", 0);
    if (system < 1 || system > AZ_MAX_ID || zone < 1 || zone > AZ_MAX_ID || f->n >= f->max) {
        return;
    }
    if (!f->out) {
        f->n++; // only counted
        return;
    }
    az_zone_t *z = (az_zone_t *)f->out + f->n++;
    memset(z, 0, sizeof(*z));
    z->system = (uint8_t)system;
    z->zone = (uint8_t)zone;
    text(o, "name", z->name, sizeof(z->name));
    z->on = integer(o, "on", 0) != 0;
    int mode = integer(o, "mode", 0);
    z->mode = mode >= AZ_MODE_STOP && mode <= AZ_MODE_AUTO ? (uint8_t)mode : 0;
    z->modes = number_bits(cJSON_GetObjectItem(o, "modes")) & ~1u;
    int master = integer(o, "master_zoneID", 0);
    z->master = master >= 1 && master <= AZ_MAX_ID ? (uint8_t)master : 0;
    // No air conditioner's limit reaches 45 °C, and none in °F is below.
    float most = number(o, "maxTemp");
    const cJSON *units = cJSON_GetObjectItem(o, "units");
    z->fahrenheit = units ? integer(o, "units", 0) == 1 : most > TARGET_MAX && most < 100;
    const bool fh = z->fahrenheit;

    z->setpoint = target(o, "setpoint", fh);
    z->cool = target(o, "coolsetpoint", fh);
    z->heat = target(o, "heatsetpoint", fh);
    z->range = range(o, "minTemp", "maxTemp", fh);
    z->cool_range = range(o, "coolmintemp", "coolmaxtemp", fh);
    z->heat_range = range(o, "heatmintemp", "heatmaxtemp", fh);
    // Older firmware has no double_sp: there Auto has two targets when the
    // zone does.
    z->double_sp = !isnan(z->cool) && !isnan(z->heat) &&
                   integer(o, "double_sp", (z->modes & BIT(AZ_MODE_AUTO)) != 0) == 1;
    float step = number(o, "temp_step");
    z->step = step >= 0.1f && step <= 5 ? step : fh ? 1 : 0.5f;
    z->room = reading(o, "roomTemp", fh);
    z->outdoor = reading(o, "ext_temp", fh);
    float humidity = number(o, "humidity");
    z->humidity = humidity > 0 && humidity <= 100 ? humidity : NAN;

    const cJSON *values = cJSON_GetObjectItem(o, "speed_values");
    int speeds = integer(o, "speeds", 0);
    z->speeds = cJSON_IsArray(values)        ? number_bits(values)
                : speeds > 0 && speeds < 8 ? (uint8_t)((BIT(speeds + 1)) - 1)
                                           : 0;
    int speed = integer(o, "speed", -1);
    z->speed = speed >= 0 && speed < 8 ? (int8_t)speed : -1;
    int v = integer(o, "slats_vswing", -1), h = integer(o, "slats_hswing", -1);
    z->swing_v = (int8_t)(v < 0 ? -1 : v != 0);
    z->swing_h = (int8_t)(h < 0 ? -1 : h != 0);

    static const char *const demands[] = {"air_demand", "floor_demand", "cold_demand", "heat_demand"};
    z->demand = -1;
    for (int i = 0; i < COUNT(demands); i++) {
        int d = integer(o, demands[i], -1);
        if (d >= 0) {
            z->demand = z->demand == 1 || d > 0;
        }
    }
    z->recovery = any_key(o, "erv_");
    // Water circuits heat to 65 °C and cool to 5 °C.
    z->water = any_key(o, "hp_configuration") || to_c(fh, number(o, "heatmaxtemp")) > TARGET_MAX;
    const char *error = first_text(cJSON_GetObjectItem(o, "errors"));
    snprintf(z->error, sizeof(z->error), "%s", error ? error : "");
}

int az_zones_read(const cJSON *root, az_zone_t *out, int max)
{
    fill_t f = {.out = out, .max = max};
    return walk(root, add_zone, &f) ? f.n : -1;
}

const az_zone_t *az_zone_find(const az_zone_t *zones, int n, int system, int zone)
{
    for (int i = 0; i < n; i++) {
        if (zones[i].system == system && zones[i].zone == zone) {
            return &zones[i];
        }
    }
    return NULL;
}

const az_zone_t *az_zone_master(const az_zone_t *zones, int n, const az_zone_t *z)
{
    if (z->modes) {
        return z;
    }
    const az_zone_t *only = z->master ? az_zone_find(zones, n, z->system, z->master) : NULL;
    if (only && only->modes) {
        return only;
    }
    only = NULL;
    for (int i = 0; i < n; i++) {
        if (zones[i].system == z->system && zones[i].modes) {
            if (only) {
                return NULL; // which of several isn't told
            }
            only = &zones[i];
        }
    }
    return only;
}

void az_ask(char *out, size_t n, int system, int zone)
{
    if (zone < 0) {
        snprintf(out, n, "{\"systemID\":%d}", system);
    } else {
        snprintf(out, n, "{\"systemID\":%d,\"zoneID\":%d}", system, zone);
    }
}

void az_local_id(const char *mac, int system, int zone, char *out, size_t n)
{
    snprintf(out, n, "%s-%d-%d", mac, system, zone);
}

void az_model(const az_server_t *s, const az_system_t *sys, char out[AZ_MODEL_LEN])
{
    // The families as Airzone's documentation counts them.
    static const char *const types[] = {
        "Zone system", "Flexa 3.0 / IBPro 6 / Easyzone", "Acuazone / IBPro 32", "DZK", "RadianT365", "Flexa 2.0",
        "ZBS", "Easyzone / ZS6",
    };
    if (!s->aidoo) {
        snprintf(out, AZ_MODEL_LEN, "%s", types[sys && sys->type < COUNT(types) ? sys->type : 0]);
        return;
    }
    const char *maker = sys ? sys->maker : "";
    if (!maker[0]) {
        snprintf(out, AZ_MODEL_LEN, "Aidoo Pro");
    } else if (snprintf(out, AZ_MODEL_LEN, "Aidoo Pro (%s)", maker) >= AZ_MODEL_LEN) {
        // Who made the air conditioner says more than the controller's name.
        snprintf(out, AZ_MODEL_LEN, "%s", maker);
    }
}

// ---- kb_core's climate kind -------------------------------------------------------

static int mode_to_kb(uint8_t mode)
{
    switch (mode) {
    case AZ_MODE_COOL:
        return KB_MODE_COOL;
    case AZ_MODE_HEAT:
    case AZ_MODE_AUX_HEAT:
        return KB_MODE_HEAT;
    case AZ_MODE_FAN:
        return KB_MODE_FAN;
    case AZ_MODE_DRY:
        return KB_MODE_DRY;
    case AZ_MODE_AUTO:
        return KB_MODE_AUTO;
    default:
        return -1;
    }
}

// The zone's own mode for one of kb_core's, 0 when `modes` doesn't have it.
static uint8_t mode_from_kb(uint8_t modes, int mode)
{
    static const uint8_t order[] = {AZ_MODE_COOL, AZ_MODE_HEAT, AZ_MODE_FAN, AZ_MODE_DRY, AZ_MODE_AUTO,
                                    AZ_MODE_AUX_HEAT};
    for (int i = 0; i < COUNT(order); i++) {
        if ((modes & BIT(order[i])) && mode_to_kb(order[i]) == mode) {
            return order[i];
        }
    }
    return 0;
}

// Levels are counted, not copied: a unit may offer speeds 1, 3 and 5.
static int fan_levels(uint8_t speeds)
{
    int n = 0;
    for (int i = 1; i < 8; i++) {
        n += (speeds >> i) & 1;
    }
    return n;
}

static int fan_to_kb(uint8_t speeds, int speed)
{
    if (speed == 0) {
        return KB_FAN_AUTO;
    }
    if (speed < 0 || !(speeds & BIT(speed))) {
        return -1;
    }
    return KB_FAN_LEVEL(fan_levels((uint8_t)(speeds & (BIT(speed + 1) - 1))));
}

static int fan_from_kb(uint8_t speeds, uint8_t fan)
{
    if (fan == KB_FAN_AUTO) {
        return speeds & 1 ? 0 : -1;
    }
    int level = fan == KB_FAN_QUIET ? 1 : fan - KB_FAN_L1 + 1, last = -1;
    for (int i = 1; i < 8; i++) {
        if (speeds & BIT(i)) {
            last = i;
            if (--level == 0) {
                break;
            }
        }
    }
    return last;
}

static const az_range_t *mode_range(const az_zone_t *z, int mode)
{
    const az_range_t *r = mode == KB_MODE_COOL ? &z->cool_range : mode == KB_MODE_HEAT ? &z->heat_range : &z->range;
    return isnan(r->min) || isnan(r->max) ? &z->range : r;
}

static void widen(float *lo, float *hi, const az_zone_t *z, const az_range_t *r)
{
    if (!isnan(r->min) && !isnan(r->max)) {
        *lo = fminf(*lo, target_c(z, r->min));
        *hi = fmaxf(*hi, target_c(z, r->max));
    }
}

void az_zone_to_kb(const az_zone_t *z, const az_zone_t *master, kb_state_t *state, kb_caps_t *caps)
{
    const bool known = caps->modes != 0; // else what stands there are kb_core's defaults
    uint8_t zmode = z->mode ? z->mode : master ? master->mode : 0;
    bool told = zmode != 0;
    int mode = told ? mode_to_kb(zmode) : KB_MODE_AUTO;
    state->power = z->on && zmode != AZ_MODE_STOP;
    if (mode >= 0) {
        state->mode = (uint8_t)mode;
    }

    uint8_t modes = 0;
    for (int m = 0; master && m < KB_MODE_COUNT; m++) {
        modes |= mode_from_kb(master->modes, m) ? KB_MODE_BIT(m) : 0;
    }
    if (!modes) {
        // Nobody offers a choice: the modes it has been seen in.
        modes = caps->modes | (mode >= 0 ? KB_MODE_BIT(mode) : 0);
    }
    caps->modes = modes ? modes : KB_MODE_BIT(KB_MODE_AUTO);

    float set = isnan(z->setpoint) ? NAN : target_c(z, z->setpoint);
    float cool = isnan(z->cool) || mode == KB_MODE_COOL ? set : target_c(z, z->cool);
    float heat = isnan(z->heat) || mode == KB_MODE_HEAT ? set : target_c(z, z->heat);
    cool = isnan(cool) && !isnan(z->cool) ? target_c(z, z->cool) : cool;
    heat = isnan(heat) && !isnan(z->heat) ? target_c(z, z->heat) : heat;
    float middle = z->double_sp ? half((target_c(z, z->cool) + target_c(z, z->heat)) / 2) : set;
    state->setpoint[KB_MODE_COOL] = modes & KB_MODE_BIT(KB_MODE_COOL) ? cool : NAN;
    state->setpoint[KB_MODE_HEAT] = modes & KB_MODE_BIT(KB_MODE_HEAT) ? heat : NAN;
    state->setpoint[KB_MODE_AUTO] = caps->modes & KB_MODE_BIT(KB_MODE_AUTO) ? middle : NAN;
    state->setpoint[KB_MODE_DRY] = state->setpoint[KB_MODE_FAN] = NAN;

    // One range for every mode: a target outside the present mode's own is
    // brought into it when it is sent.
    float lo = known ? caps->setpoint_min : INFINITY, hi = known ? caps->setpoint_max : -INFINITY;
    widen(&lo, &hi, z, &z->range);
    widen(&lo, &hi, z, &z->cool_range);
    widen(&lo, &hi, z, &z->heat_range);
    caps->setpoint_min = lo < hi ? lo : RANGE_MIN;
    caps->setpoint_max = lo < hi ? hi : RANGE_MAX;
    caps->setpoint_step = !z->fahrenheit && z->step > 0.75f ? 1 : 0.5f;

    if (z->speeds) {
        int levels = fan_levels(z->speeds);
        caps->fan_control = levels > 0;
        caps->fan_auto = levels > 0 && (z->speeds & 1);
        caps->fan_quiet = false;
        caps->fan_levels = (uint8_t)levels;
        int fan = fan_to_kb(z->speeds, z->speed);
        if (fan >= 0) {
            state->fan = (uint8_t)fan;
        }
    }
    caps->swing_v |= z->swing_v >= 0;
    caps->swing_h |= z->swing_h >= 0;
    state->swing_v = z->swing_v == 1;
    state->swing_h = z->swing_h == 1;

    caps->room_temp = true;
    state->room_temp = z->room;
    caps->humidity |= !isnan(z->humidity);
    state->humidity = z->humidity;
    caps->outdoor_temp |= !isnan(z->outdoor);
    state->outdoor_temp = z->outdoor;
    state->compressor = z->demand < 0 ? KB_COMPRESSOR_UNKNOWN
                        : z->demand   ? KB_COMPRESSOR_RUNNING
                                      : KB_COMPRESSOR_STOPPED;
}

// ---- Changes ----------------------------------------------------------------------

static cJSON *body(const az_zone_t *z)
{
    cJSON *o = cJSON_CreateObject();
    if (o && cJSON_AddNumberToObject(o, "systemID", z->system) && cJSON_AddNumberToObject(o, "zoneID", z->zone)) {
        return o;
    }
    cJSON_Delete(o);
    return NULL;
}

// A target in °C as the device takes it: on its step and within the range.
// `now` is the device's own present value: half a degree Celsius isn't
// always a whole degree Fahrenheit, and a press of plus or minus must move
// it whichever way the rounding goes.
static float target_from_c(const az_zone_t *z, float celsius, float now, const az_range_t *r)
{
    float t = roundf(from_c(z->fahrenheit, celsius) / z->step) * z->step;
    if (z->fahrenheit && !isnan(now) && fabsf(t - now) < 0.01f) {
        float was = target_c(z, now);
        t += celsius > was + 0.2f ? z->step : celsius < was - 0.2f ? -z->step : 0;
    }
    if (!isnan(r->min) && !isnan(r->max)) {
        t = fminf(fmaxf(t, r->min), r->max);
    }
    return t;
}

// A temperature as short as it reads: 22.2, not 22.200000762939453.
static bool add_temp(cJSON *o, const char *key, float t)
{
    return cJSON_AddNumberToObject(o, key, round((double)t * 100) / 100) != NULL;
}

// Both targets of Auto around the one that was asked for, as far apart as
// they are now, moved into the limits rather than closer together.
static bool add_band(cJSON *o, const az_zone_t *z, float celsius)
{
    const az_range_t *cr = mode_range(z, KB_MODE_COOL), *hr = mode_range(z, KB_MODE_HEAT);
    float width = fmaxf(z->cool - z->heat, z->step);
    float heat = roundf((from_c(z->fahrenheit, celsius) - width / 2) / z->step) * z->step;
    float middle = half((target_c(z, z->cool) + target_c(z, z->heat)) / 2);
    if (fabsf(heat - z->heat) < 0.01f) {
        heat += celsius > middle + 0.2f ? z->step : celsius < middle - 0.2f ? -z->step : 0;
    }
    if (!isnan(cr->max) && heat + width > cr->max) {
        heat = cr->max - width;
    }
    if (!isnan(hr->min) && heat < hr->min) {
        heat = hr->min;
    }
    float cool = heat + width;
    if (!isnan(cr->max)) {
        cool = fminf(cool, cr->max);
    }
    return add_temp(o, "heatsetpoint", heat) && add_temp(o, "coolsetpoint", cool);
}

az_plan_t az_plan(const az_zone_t *z, const az_zone_t *master, const kb_state_t *current, const kb_change_t *c,
                  bool without_mode, cJSON *put[2], uint32_t *left_out)
{
    put[0] = put[1] = NULL;
    *left_out = 0;
    const uint8_t zmode = z->mode ? z->mode : master ? master->mode : 0;
    const bool stopped = zmode == AZ_MODE_STOP;
    const bool turns_on = (c->mask & KB_CHG_POWER) && c->power;
    int mode = zmode ? mode_to_kb(zmode) : KB_MODE_AUTO; // -1 while stopped
    uint8_t send = 0;                                    // the mode to send
    static const kb_change_t off = {.mask = KB_CHG_POWER, .power = false};
    if (master != z && (c->mask & KB_CHG_MODE) && c->mode != mode && (c->mask & KB_CHG_POWER) && !c->power) {
        *left_out = c->mask & ~(uint32_t)KB_CHG_POWER;
        c = &off; // a zone can always be turned off, whatever mode comes with it
    }
    kb_change_t rest;
    if ((c->mask & KB_CHG_MODE) && c->mode != mode && (!master || master != z)) {
        if (stopped) {
            return AZ_PLAN_STOPPED;
        }
        if (!without_mode) {
            return AZ_PLAN_NOT_MASTER;
        }
        // The target came for that mode, not for the one the system is in.
        rest = *c;
        rest.mask &= ~(uint32_t)KB_CHG_MODE;
        rest.setpoint_mode = c->setpoint_mode >= 0 ? c->setpoint_mode : (int8_t)c->mode;
        *left_out = KB_CHG_MODE;
        c = &rest;
    }
    if ((c->mask & KB_CHG_MODE) && c->mode != mode) {
        send = mode_from_kb(z->modes, c->mode);
        if (!send) {
            return AZ_PLAN_NO_MODE;
        }
    } else if (stopped && turns_on) {
        if (!master || master != z) {
            return AZ_PLAN_STOPPED;
        }
        // On again, in the mode it was in before the stop.
        send = mode_from_kb(z->modes, current->mode);
        for (int m = AZ_MODE_COOL; !send && m <= AZ_MODE_AUTO; m++) {
            send = z->modes & BIT(m) ? (uint8_t)m : 0;
        }
        if (!send) {
            return AZ_PLAN_NO_MODE;
        }
    }
    mode = send ? mode_to_kb(send) : mode;

    cJSON *o = body(z);
    if (!o) {
        return AZ_PLAN_NO_MEM;
    }
    const int bare = cJSON_GetArraySize(o);
    int want = bare;
    if (send) {
        cJSON_AddNumberToObject(o, "mode", send);
        want++;
    }
    if (c->mask & KB_CHG_POWER) {
        cJSON_AddNumberToObject(o, "on", c->power);
        want++;
    } else if (send && stopped && z->on) {
        // A stopped zone is shown as off, and choosing a mode doesn't turn
        // it on.
        cJSON_AddNumberToObject(o, "on", 0);
        want++;
    }
    int speed = (c->mask & KB_CHG_FAN) ? fan_from_kb(z->speeds, c->fan) : -1;
    if (speed >= 0) {
        cJSON_AddNumberToObject(o, "speed", speed);
        want++;
    }
    if ((c->mask & KB_CHG_SWING_V) && z->swing_v >= 0) {
        cJSON_AddNumberToObject(o, "slats_vswing", c->swing_v);
        want++;
    }
    if ((c->mask & KB_CHG_SWING_H) && z->swing_h >= 0) {
        cJSON_AddNumberToObject(o, "slats_hswing", c->swing_h);
        want++;
    }
    bool whole = cJSON_GetArraySize(o) == want;
    if (want > bare) {
        put[0] = o;
    } else {
        cJSON_Delete(o);
    }

    // The target last: it belongs to the mode the zone is in by then. One
    // for another mode goes to that mode's own, or nowhere: 20° meant for
    // heating must not become what the zone cools to.
    if (whole && (c->mask & KB_CHG_SETPOINT) && !isnan(c->setpoint)) {
        int of = c->setpoint_mode >= 0 ? c->setpoint_mode : mode >= 0 ? mode : current->mode;
        bool other = of != mode;
        bool own = (of == KB_MODE_COOL && !isnan(z->cool)) || (of == KB_MODE_HEAT && !isnan(z->heat)) ||
                   (of == KB_MODE_AUTO && z->double_sp);
        bool told = send || (zmode && !stopped); // what the zone is in is known
        bool skip = other && !own && (told || (*left_out & KB_CHG_MODE));
        o = skip ? NULL : body(z);
        if (skip) {
            *left_out |= KB_CHG_SETPOINT;
        } else if (!o) {
            whole = false;
        } else if (of == KB_MODE_AUTO && z->double_sp) {
            whole = add_band(o, z, c->setpoint);
        } else {
            const char *key = other && of == KB_MODE_COOL && !isnan(z->cool)   ? "coolsetpoint"
                              : other && of == KB_MODE_HEAT && !isnan(z->heat) ? "heatsetpoint"
                                                                               : "setpoint";
            float now = send ? NAN : key[0] == 'c' ? z->cool : key[0] == 'h' ? z->heat : z->setpoint;
            whole = add_temp(o, key, target_from_c(z, c->setpoint, now, mode_range(z, of)));
        }
        put[1] = o;
    }
    if (!whole) {
        cJSON_Delete(put[0]);
        cJSON_Delete(put[1]);
        put[0] = put[1] = NULL;
        return AZ_PLAN_NO_MEM;
    }
    return AZ_PLAN_OK;
}

void az_zones_confirm(az_zone_t *zones, int n, int system, int zone, const cJSON *put)
{
    az_zone_t *z = (az_zone_t *)az_zone_find(zones, n, system, zone);
    if (!z) {
        return;
    }
    int mode = integer(put, "mode", 0);
    for (int i = 0; mode && i < n; i++) {
        az_zone_t *o = &zones[i];
        if (az_zone_master(zones, n, o) == z) {
            o->mode = (uint8_t)mode;
            o->setpoint = mode == AZ_MODE_COOL ? o->cool : mode == AZ_MODE_HEAT ? o->heat : NAN;
        }
    }
    z->on = integer(put, "on", z->on) != 0;
    z->speed = (int8_t)integer(put, "speed", z->speed);
    z->swing_v = (int8_t)integer(put, "slats_vswing", z->swing_v);
    z->swing_h = (int8_t)integer(put, "slats_hswing", z->swing_h);
    float set = number(put, "setpoint"), cool = number(put, "coolsetpoint"), heat = number(put, "heatsetpoint");
    z->cool = !isnan(cool) ? cool : !isnan(set) && z->mode == AZ_MODE_COOL && !isnan(z->cool) ? set : z->cool;
    z->heat = !isnan(heat) ? heat : !isnan(set) && z->mode == AZ_MODE_HEAT && !isnan(z->heat) ? set : z->heat;
    z->setpoint = isnan(set) ? z->setpoint : set;
}
