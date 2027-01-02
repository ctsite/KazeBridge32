// SPDX-License-Identifier: GPL-3.0-or-later
//
// See xm_spec.h and docs/mihome-protocols.md#specifications.

#include "xm_spec.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- The words of a specification ---------------------------------------------------

typedef enum {
    XM_W_NONE = 0,
    XM_W_MODE_COOL,
    XM_W_MODE_HEAT,
    XM_W_MODE_DRY,
    XM_W_MODE_FAN,
    XM_W_MODE_AUTO,
    XM_W_MODE_SLEEP,
    XM_W_MODE_MANUAL,
    XM_W_MODE_OFF,
    XM_W_BATH_HEAT,
    XM_W_BATH_AIR,
    XM_W_BATH_DRY,
    XM_W_BATH_VENT,
    XM_W_BATH_AUTO,
    XM_W_BATH_OFF,
    XM_W_SPEED_AUTO,
    XM_W_SPEED_QUIET,
    XM_W_SPEED_SKIP,
    XM_W_RANK,
    XM_W_FAULT_TANK_FULL,
} xm_role_t;

typedef struct {
    xm_role_t role;
    int rank;
    const char *word;
} xm_word_t;

#include "xm_vocab.h"                    // generated from vocab/vocab.json

// The word of `section` that `text` is, spaces around it and the case of
// its letters aside.
static const xm_word_t *word_of(const char *text, xm_role_t from, xm_role_t to)
{
    char w[40];
    while (text && *text == ' ') {
        text++;
    }
    size_t n = text ? strlen(text) : 0;
    while (n && text[n - 1] == ' ') {
        n--;
    }
    if (!n || n >= sizeof(w)) {
        return NULL;
    }
    for (size_t i = 0; i < n; i++) {
        w[i] = (char)((unsigned char)text[i] < 128 ? tolower((unsigned char)text[i]) : text[i]);
    }
    w[n] = '\0';
    for (size_t i = 0; i < sizeof(XM_VOCAB) / sizeof(XM_VOCAB[0]); i++) {
        if (XM_VOCAB[i].role >= from && XM_VOCAB[i].role <= to && !strcmp(w, XM_VOCAB[i].word)) {
            return &XM_VOCAB[i];
        }
    }
    return NULL;
}

// ---- Which devices ------------------------------------------------------------------

// The device types that treat a room's air. An account's other devices
// aren't shown at all (docs/mihome-protocols.md
// #which-devices-are-listed).
static const struct {
    const char *type;                    // in the specification's type, and its main service
    const char *other;                   // what some call that service instead
    const char *models;                  // the type in a model's second part
    kb_kind_t kind;
} TYPES[] = {
    {"air-conditioner", "thermostat", " aircondition airc acpartner ", KB_KIND_CLIMATE},
    {"bath-heater", "ptc-bath-heater", " bhf_light ", KB_KIND_CLIMATE},
    {"heater", NULL, " heater ", KB_KIND_CLIMATE},
    {"dehumidifier", NULL, " derh ", KB_KIND_DEHUMIDIFIER},
    {"fan", NULL, " fan ", KB_KIND_FAN},
    {"ceiling-fan", "fan", " ven_fan ", KB_KIND_FAN},
    {"air-purifier", NULL, " airpurifier airp ", KB_KIND_AIR_PURIFIER},
    {"air-fresh", NULL, " airfresh ", KB_KIND_VENTILATOR},
};
#define N_TYPES (sizeof(TYPES) / sizeof(TYPES[0]))

// Part `n` (from 0) of a name divided by `sep`, into `out`.
static bool part(const char *s, char sep, int n, char *out, size_t cap)
{
    for (; s && n > 0; n--) {
        s = strchr(s, sep);
        s = s ? s + 1 : NULL;
    }
    if (!s) {
        return false;
    }
    size_t len = strcspn(s, (char[]){sep, '\0'});
    if (!len || len >= cap) {
        return false;
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

// urn:<whose>:<what>:<name>:<number>...
static bool urn_name(const char *urn, char *out, size_t cap)
{
    return urn && !strncmp(urn, "urn:", 4) && part(urn, ':', 3, out, cap);
}

static int type_of(const char *urn, const char *model)
{
    char name[32], padded[36];
    if (urn_name(urn, name, sizeof(name))) {
        for (size_t i = 0; i < N_TYPES; i++) {
            if (!strcmp(name, TYPES[i].type)) {
                return (int)i;
            }
        }
        return -1;
    }
    if (part(model, '.', 1, name, sizeof(name))) {
        snprintf(padded, sizeof(padded), " %s ", name);
        for (size_t i = 0; i < N_TYPES; i++) {
            if (strstr(TYPES[i].models, padded)) {
                return (int)i;
            }
        }
    }
    return -1;
}

kb_kind_t xm_kind_of(const char *urn, const char *model)
{
    int t = type_of(urn, model);
    return t < 0 ? KB_KIND_UNKNOWN : TYPES[t].kind;
}

// ---- Which property is which function -------------------------------------------------

typedef enum { F_BOOL, F_NUMBER, F_LIST, F_ANY } form_t;

// In order of preference for each function. "$" is the device's main
// service. Other services are named as the specification names them.
static const struct {
    xm_prop_t prop;
    const char *service, *name;
    form_t form;
    bool write;
    bool maker;                          // the maker's own property, not one of the standard's
} RULES[] = {
    {XM_P_ON, "$", "on", F_BOOL, true, false},
    {XM_P_MODE, "$", "mode", F_LIST, true, false},
    {XM_P_TARGET, "$", "target-temperature", F_NUMBER, true, false},
    {XM_P_TARGET_HUM, "$", "target-humidity", F_ANY, true, false},
    {XM_P_FAN, "fan-control", "fan-level", F_ANY, true, false},
    {XM_P_FAN, "$", "fan-level", F_ANY, true, false},
    {XM_P_FAN, "$", "speed-level", F_NUMBER, true, false},
    {XM_P_SWING_V, "fan-control", "vertical-swing", F_BOOL, true, false},
    {XM_P_SWING_V, "$", "vertical-swing", F_BOOL, true, false},
    {XM_P_SWING_H, "fan-control", "horizontal-swing", F_BOOL, true, false},
    {XM_P_SWING_H, "$", "horizontal-swing", F_BOOL, true, false},
    {XM_P_ROOM, "environment", "temperature", F_NUMBER, false, false},
    {XM_P_ROOM, "environment", "indoor-temperature", F_NUMBER, false, false},
    {XM_P_ROOM, "temperature-humidity-sensor", "temperature", F_NUMBER, false, false},
    {XM_P_ROOM, "$", "temperature", F_NUMBER, false, false},
    {XM_P_ROOM, "$", "indoor-temperature", F_NUMBER, false, false},
    {XM_P_HUMIDITY, "environment", "relative-humidity", F_NUMBER, false, false},
    {XM_P_HUMIDITY, "temperature-humidity-sensor", "relative-humidity", F_NUMBER, false, false},
    {XM_P_HUMIDITY, "$", "relative-humidity", F_NUMBER, false, false},
    {XM_P_PM25, "environment", "pm2.5-density", F_NUMBER, false, false},
    {XM_P_PM10, "environment", "pm10-density", F_NUMBER, false, false},
    {XM_P_HCHO, "environment", "hcho-density", F_NUMBER, false, false},
    {XM_P_FAULT, "$", "fault", F_LIST, false, false},
    {XM_P_ECO, "$", "eco", F_BOOL, true, false},
    {XM_P_BUZZER, "alarm", "alarm", F_BOOL, true, false},
    {XM_P_BUZZER, "$", "alarm", F_BOOL, true, false},
    {XM_P_LED, "indicator-light", "on", F_BOOL, true, false},
    {XM_P_OUTDOOR, "machine-state", "outdoor-temp", F_NUMBER, false, true},
    {XM_P_ENERGY, "power-consumption", "power-consumption", F_NUMBER, false, false},
    {XM_P_HEATING, "ptc-bath-heater", "heating", F_BOOL, true, false},
    {XM_P_BLOW, "ptc-bath-heater", "blow", F_BOOL, true, false},
    {XM_P_DRYER, "ptc-bath-heater", "dryer", F_BOOL, true, false},
    {XM_P_VENT, "ptc-bath-heater", "ventilation", F_BOOL, true, false},
};
#define N_RULES (sizeof(RULES) / sizeof(RULES[0]))

static const char *const NAMES[XM_P_COUNT] = {
    [XM_P_ON] = "on",           [XM_P_MODE] = "mode",       [XM_P_TARGET] = "target",
    [XM_P_TARGET_HUM] = "hum",  [XM_P_FAN] = "fan",         [XM_P_SWING_V] = "swing_v",
    [XM_P_SWING_H] = "swing_h", [XM_P_ROOM] = "room",       [XM_P_HUMIDITY] = "rh",
    [XM_P_PM25] = "pm25",       [XM_P_PM10] = "pm10",       [XM_P_HCHO] = "hcho",
    [XM_P_FAULT] = "fault",     [XM_P_ECO] = "eco",         [XM_P_BUZZER] = "buzzer",
    [XM_P_LED] = "led",         [XM_P_OUTDOOR] = "outdoor", [XM_P_ENERGY] = "energy",
    [XM_P_HEATING] = "heating", [XM_P_BLOW] = "blow",       [XM_P_DRYER] = "dryer",
    [XM_P_VENT] = "vent",
};

// A bathroom heater's functions as climate modes, in the order in which one
// is shown when several run at once.
static const struct {
    xm_prop_t prop;
    xm_role_t role;
    kb_mode_t mode;
} BATH[] = {{XM_P_HEATING, XM_W_BATH_HEAT, KB_MODE_HEAT},
            {XM_P_DRYER, XM_W_BATH_DRY, KB_MODE_DRY},
            {XM_P_BLOW, XM_W_BATH_AIR, KB_MODE_COOL},
            {XM_P_VENT, XM_W_BATH_VENT, KB_MODE_FAN},
            {XM_P_COUNT, XM_W_BATH_AUTO, KB_MODE_AUTO}};
#define N_BATH (sizeof(BATH) / sizeof(BATH[0]))

static const char *str_of(const cJSON *o, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, name));
}

static int id_of(const cJSON *o)
{
    const cJSON *i = cJSON_GetObjectItemCaseSensitive(o, "iid");
    return cJSON_IsNumber(i) && i->valueint > 0 && i->valueint < 65536 ? i->valueint : 0;
}

static bool may(const cJSON *prop, const char *what)
{
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(prop, "access")) {
        if (cJSON_IsString(a) && !strcmp(a->valuestring, what)) {
            return true;
        }
    }
    return false;
}

static bool form_fits(const cJSON *prop, form_t want)
{
    const char *f = str_of(prop, "format");
    bool list = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(prop, "value-list")) > 0;
    bool range = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(prop, "value-range")) == 3;
    if (!f) {
        return false;
    }
    bool number = strcmp(f, "bool") && strcmp(f, "string");
    switch (want) {
    case F_BOOL:
        return !strcmp(f, "bool");
    case F_LIST:
        return number && list;
    case F_NUMBER:
        return number && !list;
    default:
        return number && (list || range);
    }
}

static const cJSON *find(const cJSON *spec, const char *main, size_t rule, int *siid)
{
    const cJSON *s, *p;
    const char *service = RULES[rule].service[0] == '$' ? main : RULES[rule].service;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(spec, "services")) {
        char name[48];
        if (!urn_name(str_of(s, "type"), name, sizeof(name)) || strcmp(name, service)) {
            continue;
        }
        cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(s, "properties")) {
            const char *type = str_of(p, "type");
            if (!urn_name(type, name, sizeof(name)) || strcmp(name, RULES[rule].name) ||
                (!RULES[rule].maker && strncmp(type, "urn:miot-spec-v2:", 17)) || !may(p, "read") ||
                (RULES[rule].write && !may(p, "write")) || !form_fits(p, RULES[rule].form) || !id_of(s) || !id_of(p)) {
                continue;
            }
            *siid = id_of(s);
            return p;
        }
    }
    return NULL;
}

static bool range_of(const cJSON *prop, double *min, double *max, double *step)
{
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(prop, "value-range");
    const cJSON *a = cJSON_GetArrayItem(r, 0), *b = cJSON_GetArrayItem(r, 1), *c = cJSON_GetArrayItem(r, 2);
    if (!cJSON_IsNumber(a) || !cJSON_IsNumber(b) || !cJSON_IsNumber(c) || b->valuedouble <= a->valuedouble) {
        return false;
    }
    *min = a->valuedouble;
    *max = b->valuedouble;
    *step = c->valuedouble > 0 ? c->valuedouble : 1;
    return true;
}

// The value and the words of one entry of a value list.
static const char *entry(const cJSON *e, int16_t *value)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(e, "value");
    const char *d = str_of(e, "description");
    if (!cJSON_IsNumber(v) || v->valuedouble <= XM_NONE || v->valuedouble > INT16_MAX || !d) {
        return NULL;
    }
    *value = (int16_t)v->valueint;
    return d;
}

// A bathroom heater's modes. Several of its values may heat ("Heat", "Weak
// Warmth"): the vocabulary lists the one to set first, the others are read.
static void take_bath_modes(const cJSON *prop, xm_profile_t *p)
{
    const cJSON *e;
    const xm_word_t *best[N_BATH] = {NULL};
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(prop, "value-list")) {
        int16_t value;
        const xm_word_t *w = word_of(entry(e, &value), XM_W_BATH_HEAT, XM_W_BATH_OFF);
        if (w && w->role == XM_W_BATH_OFF && p->mode_off == XM_NONE) {
            p->mode_off = value;
        }
        for (size_t i = 0; w && i < N_BATH; i++) {
            if (w->role != BATH[i].role || p->n_modes == XM_MAX_MODES) {
                continue;
            }
            int at = p->n_modes++;
            if (!best[i] || w < best[i]) {
                best[i] = w;
                memmove(p->modes + 1, p->modes, (size_t)at * sizeof(p->modes[0]));
                at = 0;
            }
            p->modes[at].value = value;
            p->modes[at].mode = (uint8_t)BATH[i].mode;
        }
    }
    if (p->mode_off == XM_NONE) {
        p->n_modes = 0;                  // nothing would end them
    }
}

static void take_modes(const cJSON *prop, xm_profile_t *p)
{
    const cJSON *e;
    unsigned seen = 0;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(prop, "value-list")) {
        int16_t value;
        const char *d = entry(e, &value);
        if (!d || p->n_modes == KB_MAX_MODES) {
            continue;
        }
        const xm_word_t *w = word_of(d, XM_W_MODE_COOL, XM_W_MODE_OFF);
        xm_mode_t *m = &p->modes[p->n_modes];
        m->value = value;
        if (p->kind == KB_KIND_CLIMATE) {
            static const struct {
                xm_role_t role;
                kb_mode_t mode;
            } MODES[] = {{XM_W_MODE_COOL, KB_MODE_COOL},
                         {XM_W_MODE_HEAT, KB_MODE_HEAT},
                         {XM_W_MODE_DRY, KB_MODE_DRY},
                         {XM_W_MODE_FAN, KB_MODE_FAN},
                         {XM_W_MODE_AUTO, KB_MODE_AUTO}};
            for (size_t i = 0; w && i < sizeof(MODES) / sizeof(MODES[0]); i++) {
                if (w->role == MODES[i].role && !(seen & KB_MODE_BIT(MODES[i].mode))) {
                    seen |= KB_MODE_BIT(MODES[i].mode);
                    m->mode = (uint8_t)MODES[i].mode;
                    p->n_modes++;
                    break;
                }
            }
            continue;
        }
        if (w && w->role == XM_W_MODE_OFF) {
            continue;                    // the switch does that
        }
        if (w && w->role == XM_W_MODE_AUTO && p->mode_auto == XM_NONE) {
            p->mode_auto = value;
        }
        bool manual = w && w->role == XM_W_MODE_MANUAL;
        if (manual && p->mode_manual == XM_NONE) {
            p->mode_manual = value;
        }
        // A mode called "None" is the one in which the person sets the speed.
        const char *name = manual ? "Manual" : d;
        while (*name == ' ') {
            name++;
        }
        size_t n = strlen(name);
        while (n && (n >= sizeof(m->name) || name[n - 1] == ' ' ||
                     (name[n] && ((unsigned char)name[n] & 0xc0) == 0x80))) {
            n--;
        }
        memcpy(m->name, name, n);
        m->name[n] = '\0';
        m->mode = p->n_modes;
        if (n) {
            p->n_modes++;
        }
    }
}

typedef struct {
    int16_t value;
    int rank;
} xm_speed_t;

static int by_rank(const void *a, const void *b)
{
    return ((const xm_speed_t *)a)->rank - ((const xm_speed_t *)b)->rank;
}

static void take_speeds(const cJSON *prop, xm_profile_t *p)
{
    xm_speed_t s[64];
    int n = 0;
    bool ranked = true;
    double min, max, step;
    const cJSON *e, *list = cJSON_GetObjectItemCaseSensitive(prop, "value-list");
    cJSON_ArrayForEach(e, list) {
        int16_t value;
        const char *d = entry(e, &value);
        const xm_word_t *w = word_of(d, XM_W_SPEED_AUTO, XM_W_RANK);
        if (!d || n == (int)(sizeof(s) / sizeof(s[0])) || (w && w->role == XM_W_SPEED_SKIP)) {
            continue;
        }
        if (w && w->role == XM_W_SPEED_AUTO) {
            p->fan_auto = value;
        } else if (w && w->role == XM_W_SPEED_QUIET) {
            p->fan_quiet = value;
        } else {
            ranked = ranked && w;
            s[n++] = (xm_speed_t){value, w ? w->rank : 0};
        }
    }
    if (!list && range_of(prop, &min, &max, &step) && max <= 1000) {
        min = min <= 0 && max > step ? step : min; // none at all is what the switch is for
        double by = step * ceil((max - min) / step / 60);
        for (double v = min; v <= max && n < (int)(sizeof(s) / sizeof(s[0])); v += by) {
            s[n++] = (xm_speed_t){(int16_t)v, 0};
        }
        if (n && s[n - 1].value != (int16_t)max && n < (int)(sizeof(s) / sizeof(s[0]))) {
            s[n++] = (xm_speed_t){(int16_t)max, 0};
        }
        ranked = false;
    }
    // Words say which speed is faster ("High" can be 0); levels with a
    // number go by their value.
    for (int i = 0; i < n && !ranked; i++) {
        s[i].rank = s[i].value;
    }
    qsort(s, (size_t)n, sizeof(s[0]), by_rank);
    p->n_speeds = (uint8_t)(n < XM_MAX_SPEEDS ? n : XM_MAX_SPEEDS);
    for (int i = 0; i < p->n_speeds; i++) {
        // More than ten: ten of them, evenly, the slowest and the fastest among them.
        p->speeds[i] = s[n <= XM_MAX_SPEEDS ? i : (i * (n - 1) + (XM_MAX_SPEEDS - 1) / 2) / (XM_MAX_SPEEDS - 1)].value;
    }
}

static void take_target_hum(const cJSON *prop, xm_profile_t *p)
{
    double min, max, step;
    const cJSON *e, *list = cJSON_GetObjectItemCaseSensitive(prop, "value-list");
    if (list) {
        min = 100;
        max = 0;
        step = 5;
        cJSON_ArrayForEach(e, list) {
            int16_t v;
            // "40", not "Continuous": a value the person can read as one.
            const char *d = entry(e, &v);
            if (d && v > 0 && v <= 100 && atoi(d) == v) {
                min = v < min ? v : min;
                max = v > max ? v : max;
            }
        }
    } else if (!range_of(prop, &min, &max, &step)) {
        return;
    }
    if (min < max && min >= 0 && max <= 100) {
        p->h_min = (uint8_t)min;
        p->h_max = (uint8_t)max;
        p->h_step = (uint8_t)(step < 1 ? 1 : step);
    }
}

static uint8_t bath_modes(const xm_profile_t *p)
{
    uint8_t modes = 0;
    for (size_t i = 0; i < N_BATH; i++) {
        if (BATH[i].prop != XM_P_COUNT && p->at[BATH[i].prop].siid) {
            modes |= (uint8_t)KB_MODE_BIT(BATH[i].mode);
        }
    }
    for (int i = 0; i < p->n_modes; i++) {
        modes |= (uint8_t)KB_MODE_BIT(p->modes[i].mode);
    }
    return modes;
}

static void profile_init(xm_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    p->mode_auto = p->mode_manual = p->mode_off = p->fan_auto = p->fan_quiet = p->tank_full = XM_NONE;
    p->t_min = 16;
    p->t_max = 32;
    p->t_step = 1;
}

bool xm_spec_parse(const cJSON *spec, const char *urn, xm_profile_t *out)
{
    profile_init(out);
    int t = type_of(str_of(spec, "type"), NULL);
    if (t < 0) {
        t = type_of(urn, NULL);
    }
    if (t < 0) {
        return false;
    }
    out->kind = TYPES[t].kind;
    out->bath = !strcmp(TYPES[t].type, "bath-heater");
    out->heater = !strcmp(TYPES[t].type, "heater");
    const char *main = TYPES[t].type;
    int ignored;
    if (!find(spec, main, 0, &ignored) && TYPES[t].other) {
        main = TYPES[t].other;
    }
    for (size_t i = 0; i < N_RULES; i++) {
        xm_prop_t k = RULES[i].prop;
        int siid = 0;
        const cJSON *p = out->at[k].siid ? NULL : find(spec, main, i, &siid);
        if (!p) {
            continue;
        }
        double min = 0, max = 0, step = 0;
        switch (k) {
        case XM_P_MODE:
            if (out->bath) {
                take_bath_modes(p, out);
            } else if (!out->heater) {   // its modes are ways to heat
                take_modes(p, out);
            }
            if (!out->n_modes) {
                continue;
            }
            break;
        case XM_P_FAN:
            take_speeds(p, out);
            if (!out->n_speeds && out->fan_auto == XM_NONE) {
                continue;
            }
            break;
        case XM_P_TARGET:
            if (out->kind != KB_KIND_CLIMATE) {
                continue;
            }
            if (range_of(p, &min, &max, &step) && min >= -10 && max <= 60) {
                out->t_min = (float)min;
                out->t_max = (float)max;
                out->t_step = step >= 1 ? 1.0f : step >= 0.5 ? 0.5f : 0.1f;
            }
            break;
        case XM_P_TARGET_HUM:
            if (out->kind == KB_KIND_DEHUMIDIFIER) {
                take_target_hum(p, out);
            }
            if (!out->h_max) {
                continue;
            }
            break;
        case XM_P_FAULT: {
            const cJSON *e;
            cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(p, "value-list")) {
                int16_t v;
                if (word_of(entry(e, &v), XM_W_FAULT_TANK_FULL, XM_W_FAULT_TANK_FULL)) {
                    out->tank_full = v;
                }
            }
            if (out->kind != KB_KIND_DEHUMIDIFIER || out->tank_full == XM_NONE) {
                continue;
            }
            break;
        }
        case XM_P_ENERGY: {
            const char *unit = str_of(p, "unit");
            if (!unit || (strcmp(unit, "kWh") && strcmp(unit, "kwh"))) {
                continue;                // other units are anybody's guess
            }
            break;
        }
        default:
            break;
        }
        out->at[k].siid = (uint16_t)siid;
        out->at[k].piid = (uint16_t)id_of(p);
    }
    if (out->bath) {
        return bath_modes(out) != 0;
    }
    if (out->heater) {
        return out->at[XM_P_ON].siid;
    }
    // An air conditioner nobody can set to cool at a temperature is a remote
    // control's stand-in, or nothing the bridge can show as one.
    return out->at[XM_P_ON].siid &&
           (out->kind != KB_KIND_CLIMATE || (out->at[XM_P_MODE].siid && out->at[XM_P_TARGET].siid));
}

// ---- The unit document ---------------------------------------------------------------

static void add_value(cJSON *o, const char *name, int16_t v)
{
    if (v != XM_NONE) {
        cJSON_AddNumberToObject(o, name, v);
    }
}

cJSON *xm_profile_save(const xm_profile_t *p)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "rev", XM_PROFILE_REV);
    cJSON_AddStringToObject(o, "kind", kb_kind_name(p->kind));
    if (p->bath) {
        cJSON_AddBoolToObject(o, "bath", true);
    }
    if (p->heater) {
        cJSON_AddBoolToObject(o, "heater", true);
    }
    cJSON *at = cJSON_AddObjectToObject(o, "at");
    for (int i = 0; i < XM_P_COUNT; i++) {
        if (p->at[i].siid) {
            cJSON_AddItemToObject(at, NAMES[i], cJSON_CreateIntArray((int[]){p->at[i].siid, p->at[i].piid}, 2));
        }
    }
    cJSON *modes = cJSON_AddArrayToObject(o, "modes");
    for (int i = 0; i < p->n_modes; i++) {
        cJSON *m = cJSON_CreateArray();
        cJSON_AddItemToArray(m, cJSON_CreateNumber(p->modes[i].value));
        cJSON_AddItemToArray(m, cJSON_CreateString(p->kind == KB_KIND_CLIMATE ? kb_mode_name((kb_mode_t)p->modes[i].mode)
                                                                              : p->modes[i].name));
        cJSON_AddItemToArray(modes, m);
    }
    add_value(o, "mode_auto", p->mode_auto);
    add_value(o, "mode_manual", p->mode_manual);
    add_value(o, "mode_off", p->mode_off);
    add_value(o, "fan_auto", p->fan_auto);
    add_value(o, "fan_quiet", p->fan_quiet);
    add_value(o, "tank_full", p->tank_full);
    cJSON *speeds = cJSON_AddArrayToObject(o, "speeds");
    for (int i = 0; i < p->n_speeds; i++) {
        cJSON_AddItemToArray(speeds, cJSON_CreateNumber(p->speeds[i]));
    }
    if (p->at[XM_P_TARGET].siid) {
        cJSON *t = cJSON_AddArrayToObject(o, "temp");
        cJSON_AddItemToArray(t, cJSON_CreateNumber(p->t_min));
        cJSON_AddItemToArray(t, cJSON_CreateNumber(p->t_max));
        cJSON_AddItemToArray(t, cJSON_CreateNumber(roundf(p->t_step * 10) / 10.0));
    }
    if (p->at[XM_P_TARGET_HUM].siid) {
        cJSON_AddItemToObject(o, "hum", cJSON_CreateIntArray((int[]){p->h_min, p->h_max, p->h_step}, 3));
    }
    return o;
}

static int16_t value_of(const cJSON *o)
{
    return cJSON_IsNumber(o) && o->valuedouble > XM_NONE && o->valuedouble <= INT16_MAX ? (int16_t)o->valueint : XM_NONE;
}

static double item(const cJSON *a, int i, double def)
{
    const cJSON *v = cJSON_GetArrayItem(a, i);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

bool xm_profile_load(const cJSON *o, xm_profile_t *out, int *rev)
{
    profile_init(out);
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(o, "rev"), *at = cJSON_GetObjectItemCaseSensitive(o, "at"), *e;
    *rev = cJSON_IsNumber(r) ? r->valueint : 0;
    out->kind = kb_kind_from_name(str_of(o, "kind"));
    out->bath = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "bath"));
    out->heater = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "heater"));
    for (int i = 0; i < XM_P_COUNT; i++) {
        const cJSON *a = cJSON_GetObjectItemCaseSensitive(at, NAMES[i]);
        double s = item(a, 0, 0), p = item(a, 1, 0);
        if (s >= 1 && s < 65536 && p >= 1 && p < 65536) {
            out->at[i].siid = (uint16_t)s;
            out->at[i].piid = (uint16_t)p;
        }
    }
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "modes")) {
        const char *name = cJSON_GetStringValue(cJSON_GetArrayItem(e, 1));
        int16_t v = value_of(cJSON_GetArrayItem(e, 0));
        int mode = out->kind == KB_KIND_CLIMATE ? kb_mode_from_name(name) : out->n_modes;
        if (!name || v == XM_NONE || mode < 0 || out->n_modes == (out->bath ? XM_MAX_MODES : KB_MAX_MODES)) {
            continue;
        }
        xm_mode_t *m = &out->modes[out->n_modes++];
        m->value = v;
        m->mode = (uint8_t)mode;
        if (out->kind != KB_KIND_CLIMATE) {
            snprintf(m->name, sizeof(m->name), "%s", name);
        }
    }
    out->mode_auto = value_of(cJSON_GetObjectItemCaseSensitive(o, "mode_auto"));
    out->mode_manual = value_of(cJSON_GetObjectItemCaseSensitive(o, "mode_manual"));
    out->mode_off = value_of(cJSON_GetObjectItemCaseSensitive(o, "mode_off"));
    out->fan_auto = value_of(cJSON_GetObjectItemCaseSensitive(o, "fan_auto"));
    out->fan_quiet = value_of(cJSON_GetObjectItemCaseSensitive(o, "fan_quiet"));
    out->tank_full = value_of(cJSON_GetObjectItemCaseSensitive(o, "tank_full"));
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(o, "speeds")) {
        if (out->n_speeds < XM_MAX_SPEEDS && value_of(e) != XM_NONE) {
            out->speeds[out->n_speeds++] = value_of(e);
        }
    }
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(o, "temp"), *h = cJSON_GetObjectItemCaseSensitive(o, "hum");
    out->t_min = (float)item(t, 0, out->t_min);
    out->t_max = (float)item(t, 1, out->t_max);
    out->t_step = (float)item(t, 2, out->t_step);
    out->h_min = (uint8_t)item(h, 0, 0);
    out->h_max = (uint8_t)item(h, 1, 0);
    out->h_step = (uint8_t)item(h, 2, 1);
    return out->kind != KB_KIND_UNKNOWN && (out->at[XM_P_ON].siid || (out->bath && bath_modes(out)));
}

// ---- Values ----------------------------------------------------------------------------

void xm_values_init(xm_values_t *v)
{
    for (int i = 0; i < XM_P_COUNT; i++) {
        v->v[i] = NAN;
    }
    v->absent = 0;
}

static cJSON *param(const xm_profile_t *p, const char *did, xm_prop_t k)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "did", did);
    cJSON_AddNumberToObject(o, "siid", p->at[k].siid);
    cJSON_AddNumberToObject(o, "piid", p->at[k].piid);
    return o;
}

cJSON *xm_read_params(const xm_profile_t *p, const char *did, int from, int max, int *next)
{
    cJSON *a = cJSON_CreateArray();
    int n = 0, i = from;
    for (; a && i < XM_P_COUNT && n < max; i++) {
        if (p->at[i].siid) {
            cJSON_AddItemToArray(a, param(p, did, (xm_prop_t)i));
            n++;
        }
    }
    while (i < XM_P_COUNT && !p->at[i].siid) {
        i++;
    }
    *next = i < XM_P_COUNT ? i : 0;
    return a;
}

int xm_values_take(const xm_profile_t *p, const cJSON *result, xm_values_t *v)
{
    const cJSON *e;
    int n = 0;
    cJSON_ArrayForEach(e, result) {
        const cJSON *s = cJSON_GetObjectItemCaseSensitive(e, "siid"), *i = cJSON_GetObjectItemCaseSensitive(e, "piid");
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(e, "code"), *val = cJSON_GetObjectItemCaseSensitive(e, "value");
        if (!cJSON_IsNumber(s) || !cJSON_IsNumber(i)) {
            continue;
        }
        int code = cJSON_IsNumber(c) ? c->valueint : 0;
        // "No such property", as the device and the cloud say it. The
        // specification of a type may name more than each device has.
        bool absent = code == -4003 || code == -704040002 || code == -704040003;
        bool has = !code && (cJSON_IsNumber(val) || cJSON_IsBool(val));
        double x = !has ? NAN : cJSON_IsBool(val) ? cJSON_IsTrue(val) : val->valuedouble;
        for (int k = 0; k < XM_P_COUNT; k++) {
            if (p->at[k].siid == s->valueint && p->at[k].piid == i->valueint) {
                v->absent |= absent ? 1u << k : 0;
                if (has) {
                    v->v[k] = x;
                    n++;
                }
            }
        }
    }
    return n;
}

// Whether a bathroom heater runs: 1, 0, or -1 when a function that could be
// running isn't among the values.
static int bath_runs(const xm_profile_t *p, const xm_values_t *v)
{
    bool told = false, missing = false;
    for (size_t i = 0; i <= N_BATH; i++) {
        // The functions with a switch, then the mode.
        xm_prop_t k = i < N_BATH ? BATH[i].prop : p->mode_off != XM_NONE ? XM_P_MODE : XM_P_COUNT;
        if (k == XM_P_COUNT || !p->at[k].siid) {
            continue;
        }
        if (isnan(v->v[k])) {
            missing = missing || !(v->absent & 1u << k);
        } else if (v->v[k] != (k == XM_P_MODE ? p->mode_off : 0)) {
            return 1;                    // also in a mode the bridge has no word for
        } else {
            told = true;
        }
    }
    return told && !missing ? 0 : -1;
}

bool xm_values_enough(const xm_profile_t *p, const xm_values_t *v)
{
    return p->bath ? bath_runs(p, v) >= 0 : !isnan(v->v[XM_P_ON]);
}

static bool within(double v, double min, double max)
{
    return !isnan(v) && v >= min && v <= max;
}

// The speeds of a unit that sets them in "Manual" and chooses them itself
// in "Auto": automatic then is that mode.
static bool auto_by_mode(const xm_profile_t *p)
{
    return p->fan_auto == XM_NONE && p->mode_auto != XM_NONE && p->n_speeds && p->at[XM_P_MODE].siid &&
           (p->kind == KB_KIND_AIR_PURIFIER || p->kind == KB_KIND_VENTILATOR);
}

static uint8_t fan_of(const xm_profile_t *p, double v, uint8_t last)
{
    if (isnan(v)) {
        return last;
    }
    if (v == p->fan_auto) {
        return KB_FAN_AUTO;
    }
    if (v == p->fan_quiet) {
        return KB_FAN_QUIET;
    }
    int best = -1;
    for (int i = 0; i < p->n_speeds; i++) {
        if (best < 0 || fabs(p->speeds[i] - v) < fabs(p->speeds[best] - v)) {
            best = i;
        }
    }
    // Only ten of many speeds are offered: one between two shows as the nearer.
    return best < 0 || (p->n_speeds < XM_MAX_SPEEDS && p->speeds[best] != v) ? last : KB_FAN_LEVEL(best + 1);
}

kb_mode_t xm_bath_first(const xm_profile_t *p)
{
    static const kb_mode_t FIRST[] = {KB_MODE_FAN, KB_MODE_COOL, KB_MODE_DRY, KB_MODE_AUTO, KB_MODE_HEAT};
    uint8_t modes = bath_modes(p);
    for (size_t i = 0; i < sizeof(FIRST) / sizeof(FIRST[0]); i++) {
        if (modes & KB_MODE_BIT(FIRST[i])) {
            return FIRST[i];
        }
    }
    return KB_MODE_FAN;
}

// A bathroom heater is on while any of its functions runs.
static void bath_state(const xm_profile_t *p, const xm_values_t *v, kb_state_t *state, kb_caps_t *caps)
{
    caps->modes = bath_modes(p);
    caps->cool_air = caps->bath = true;
    caps->no_target = !p->at[XM_P_TARGET].siid;
    double m = p->mode_off == XM_NONE ? NAN : v->v[XM_P_MODE];
    int mode = -1, by_value = -1, runs = bath_runs(p, v);
    for (int i = 0; m != p->mode_off && i < p->n_modes; i++) {
        if (p->modes[i].value == m) {
            by_value = p->modes[i].mode;
        }
    }
    for (size_t i = 0; i < N_BATH; i++) {
        double x = BATH[i].prop == XM_P_COUNT ? NAN : v->v[BATH[i].prop];
        if (mode < 0 && ((!isnan(x) && x != 0) || by_value == (int)BATH[i].mode)) {
            mode = BATH[i].mode;
        }
    }
    if (runs >= 0) {
        state->power = runs;
    }
    if (mode >= 0) {
        state->mode = (uint8_t)mode;
    } else if (!(caps->modes & KB_MODE_BIT(state->mode))) {
        state->mode = (uint8_t)xm_bath_first(p);
    }
}

void xm_to_kb(const xm_profile_t *p, const xm_values_t *v, kb_state_t *state, kb_caps_t *caps)
{
    bool climate = p->kind == KB_KIND_CLIMATE;
    kb_caps_init(caps);
    if (!isnan(v->v[XM_P_ON])) {
        state->power = v->v[XM_P_ON] != 0;
    }
    caps->modes = 0;
    if (p->bath) {
        bath_state(p, v, state, caps);
    } else if (p->heater) {
        caps->modes = KB_MODE_BIT(KB_MODE_HEAT);
        caps->no_target = !p->at[XM_P_TARGET].siid;
        state->mode = KB_MODE_HEAT;
    }
    for (int i = 0; i < p->n_modes && !p->bath; i++) {
        if (climate) {
            caps->modes |= (uint8_t)KB_MODE_BIT(p->modes[i].mode);
        } else {
            snprintf(caps->mode_names[i], sizeof(caps->mode_names[i]), "%s", p->modes[i].name);
            caps->modes++;
        }
        if (v->v[XM_P_MODE] == p->modes[i].value) {
            state->mode = p->modes[i].mode;
        }
    }
    if (p->at[XM_P_TARGET].siid) {
        caps->setpoint_min = p->t_min;
        caps->setpoint_max = p->t_max;
        caps->setpoint_step = p->t_step >= 1 ? 1 : 0.5f;
        for (int m = 0; m < KB_MODE_COUNT; m++) {
            // One target for every mode that has one.
            if (m == KB_MODE_FAN || m == KB_MODE_DRY || (m == KB_MODE_COOL && p->bath) ||
                !(caps->modes & KB_MODE_BIT(m))) {
                state->setpoint[m] = NAN;
            } else if (within(v->v[XM_P_TARGET], -20, 60)) {
                state->setpoint[m] = (float)v->v[XM_P_TARGET];
            }
        }
    }
    bool by_mode = auto_by_mode(p);
    caps->fan_control = p->n_speeds > 0;
    caps->fan_auto = caps->fan_control && (p->fan_auto != XM_NONE || by_mode);
    caps->fan_quiet = caps->fan_control && p->fan_quiet != XM_NONE;
    caps->fan_levels = p->n_speeds;
    state->fan = by_mode && v->v[XM_P_MODE] == p->mode_auto ? KB_FAN_AUTO
                                                            : fan_of(p, v->v[XM_P_FAN], state->fan);
    if (by_mode && state->fan == KB_FAN_AUTO && !isnan(v->v[XM_P_MODE]) && v->v[XM_P_MODE] != p->mode_auto) {
        state->fan = KB_FAN_L1;          // it says nothing about its speed now
    }
    caps->swing_v = p->at[XM_P_SWING_V].siid;
    caps->swing_h = p->at[XM_P_SWING_H].siid;
    if (!isnan(v->v[XM_P_SWING_V])) {
        state->swing_v = v->v[XM_P_SWING_V] != 0;
    }
    if (!isnan(v->v[XM_P_SWING_H])) {
        state->swing_h = v->v[XM_P_SWING_H] != 0;
    }
    // Sensors count only once they have given a value in range: some
    // specifications name one the device never fills.
    state->room_temp = within(v->v[XM_P_ROOM], -40, 80) ? (float)v->v[XM_P_ROOM] : NAN;
    state->outdoor_temp = within(v->v[XM_P_OUTDOOR], -50, 70) ? (float)v->v[XM_P_OUTDOOR] : NAN;
    state->humidity = within(v->v[XM_P_HUMIDITY], 0, 100) ? (float)v->v[XM_P_HUMIDITY] : NAN;
    state->pm25 = within(v->v[XM_P_PM25], 0, 5000) ? (int32_t)v->v[XM_P_PM25] : -1;
    state->pm10 = within(v->v[XM_P_PM10], 0, 5000) ? (int32_t)v->v[XM_P_PM10] : -1;
    state->hcho = within(v->v[XM_P_HCHO], 0, 100) ? (float)v->v[XM_P_HCHO] : NAN;
    caps->room_temp = p->at[XM_P_ROOM].siid;
    caps->outdoor_temp = p->at[XM_P_OUTDOOR].siid;
    caps->humidity = p->at[XM_P_HUMIDITY].siid;
    caps->pm25 = p->at[XM_P_PM25].siid;
    caps->pm10 = p->at[XM_P_PM10].siid;
    caps->hcho = p->at[XM_P_HCHO].siid;
    caps->energy = p->at[XM_P_ENERGY].siid;
    if (p->at[XM_P_TARGET_HUM].siid) {
        caps->target_humidity_min = p->h_min;
        caps->target_humidity_max = p->h_max;
        caps->target_humidity_step = p->h_step;
        if (within(v->v[XM_P_TARGET_HUM], 0, 100)) {
            state->target_humidity = (float)v->v[XM_P_TARGET_HUM];
        }
    }
    if (!isnan(v->v[XM_P_FAULT])) {
        state->tank_full = v->v[XM_P_FAULT] == p->tank_full;
    }
    static const struct {
        xm_prop_t prop;
        uint32_t feat;
    } FEATS[] = {{XM_P_ECO, KB_FEAT_ECONO}, {XM_P_BUZZER, KB_FEAT_BUZZER}, {XM_P_LED, KB_FEAT_LED}};
    for (size_t i = 0; i < sizeof(FEATS) / sizeof(FEATS[0]); i++) {
        if (p->at[FEATS[i].prop].siid) {
            caps->features |= FEATS[i].feat;
            if (!isnan(v->v[FEATS[i].prop])) {
                state->features = v->v[FEATS[i].prop] != 0 ? state->features | FEATS[i].feat
                                                           : state->features & ~FEATS[i].feat;
            }
        }
    }
}

double xm_energy_wh(const xm_profile_t *p, const xm_values_t *v)
{
    return p->at[XM_P_ENERGY].siid && within(v->v[XM_P_ENERGY], 0, 1e8) ? v->v[XM_P_ENERGY] * 1000 : NAN;
}

// ---- Changes ----------------------------------------------------------------------------

static void put(cJSON *a, const xm_profile_t *p, const char *did, xm_prop_t k, cJSON *value)
{
    if (!p->at[k].siid) {
        cJSON_Delete(value);
        return;
    }
    cJSON *o = param(p, did, k);
    cJSON_AddItemToObject(o, "value", value);
    cJSON_AddItemToArray(a, o);
}

// Whether function `i` of BATH runs: as just read, else by the last state,
// which knows of one only.
static bool bath_runs_now(size_t i, const kb_state_t *now, const xm_values_t *seen)
{
    double x = seen ? seen->v[BATH[i].prop] : NAN;
    return isnan(x) ? now->power && BATH[i].mode == now->mode : x != 0;
}

// A bathroom heater's functions: whatever runs is ended before another
// starts. A mode chosen while it is off waits for the switch, since choosing
// one would start it.
static void put_bath(cJSON *a, const xm_profile_t *p, const char *did, const kb_state_t *now, const kb_change_t *chg,
                     const xm_values_t *seen)
{
    bool on = chg->mask & KB_CHG_POWER ? chg->power : now->power;
    int mode = chg->mask & KB_CHG_MODE ? chg->mode : now->mode;
    if (!(chg->mask & KB_CHG_POWER) && (!on || !(chg->mask & KB_CHG_MODE))) {
        return;
    }
    if (on && !(bath_modes(p) & KB_MODE_BIT(mode))) {
        return;
    }
    const xm_prop_t none = XM_P_COUNT;
    xm_prop_t start = none;
    bool by_switch = false;              // the mode it was last in has a switch of its own
    for (size_t i = 0; i < N_BATH; i++) {
        xm_prop_t k = BATH[i].prop;
        if (k == none || !p->at[k].siid) {
            continue;
        }
        by_switch = by_switch || BATH[i].mode == now->mode;
        if (on && (int)BATH[i].mode == mode) {
            start = k;
        } else if (!on || bath_runs_now(i, now, seen)) {
            put(a, p, did, k, cJSON_CreateFalse());
        }
    }
    double m = seen ? seen->v[XM_P_MODE] : NAN;
    bool by_mode = isnan(m) ? now->power && !by_switch : m != p->mode_off;
    if (!on) {
        if (p->mode_off != XM_NONE) {
            put(a, p, did, XM_P_MODE, cJSON_CreateNumber(p->mode_off));
        }
    } else if (start != none) {
        if (by_mode && p->mode_off != XM_NONE) {
            put(a, p, did, XM_P_MODE, cJSON_CreateNumber(p->mode_off));
        }
        put(a, p, did, start, cJSON_CreateTrue());
    } else {
        for (int i = 0; i < p->n_modes; i++) {
            if (p->modes[i].mode == mode) {
                put(a, p, did, XM_P_MODE, cJSON_CreateNumber(p->modes[i].value));
                break;
            }
        }
    }
}

bool xm_mode_missing(const xm_profile_t *p, const kb_change_t *chg)
{
    if (!(chg->mask & KB_CHG_MODE) || p->kind != KB_KIND_CLIMATE) {
        return false;
    }
    uint8_t modes = p->bath ? bath_modes(p) : p->heater ? KB_MODE_BIT(KB_MODE_HEAT) : 0;
    for (int i = 0; i < p->n_modes && !p->bath; i++) {
        modes |= (uint8_t)KB_MODE_BIT(p->modes[i].mode);
    }
    return modes && !(modes & KB_MODE_BIT(chg->mode));
}

uint32_t xm_left_out(const xm_profile_t *p, const kb_state_t *now, const kb_change_t *chg)
{
    if (!(chg->mask & KB_CHG_SETPOINT) || p->kind != KB_KIND_CLIMATE) {
        return 0;
    }
    int mode = chg->mask & KB_CHG_MODE ? chg->mode : now->mode;
    bool for_now = chg->setpoint_mode < 0 || chg->setpoint_mode == mode || mode == KB_MODE_AUTO;
    return for_now && p->at[XM_P_TARGET].siid ? 0 : KB_CHG_SETPOINT;
}

cJSON *xm_write_params(const xm_profile_t *p, const char *did, const kb_state_t *now, const kb_change_t *chg,
                       const xm_values_t *seen)
{
    cJSON *a = cJSON_CreateArray();
    int16_t mode = XM_NONE, fan = XM_NONE;
    if (!a) {
        return NULL;
    }
    if (p->bath) {
        put_bath(a, p, did, now, chg, seen);
    } else if (chg->mask & KB_CHG_POWER) {
        put(a, p, did, XM_P_ON, cJSON_CreateBool(chg->power));
    }
    for (int i = 0; (chg->mask & KB_CHG_MODE) && !p->bath && i < p->n_modes; i++) {
        if (p->modes[i].mode == chg->mode) {
            mode = p->modes[i].value;
        }
    }
    if ((chg->mask & KB_CHG_FAN) && p->at[XM_P_FAN].siid) {
        bool by_mode = auto_by_mode(p);
        int level = chg->fan - KB_FAN_L1;
        if (chg->fan == KB_FAN_AUTO) {
            fan = p->fan_auto;
            if (by_mode) {
                mode = p->mode_auto;
            }
        } else if (chg->fan == KB_FAN_QUIET) {
            fan = p->fan_quiet;
        } else if (level >= 0 && level < p->n_speeds) {
            fan = p->speeds[level];
        }
        // The speed counts only in the mode for it.
        if (chg->fan != KB_FAN_AUTO && fan != XM_NONE && p->mode_manual != XM_NONE && mode == XM_NONE &&
            !(now->mode < p->n_modes && p->modes[now->mode].value == p->mode_manual)) {
            mode = p->mode_manual;
        }
    }
    if (mode != XM_NONE) {
        put(a, p, did, XM_P_MODE, cJSON_CreateNumber(mode));
    }
    if ((chg->mask & ~xm_left_out(p, now, chg) & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        float t = chg->setpoint < p->t_min ? p->t_min : chg->setpoint > p->t_max ? p->t_max : chg->setpoint;
        float step = p->t_step > 0 ? p->t_step : 1;
        t = p->t_min + roundf((t - p->t_min) / step) * step;
        put(a, p, did, XM_P_TARGET, cJSON_CreateNumber(round(t * 10.0) / 10.0));
    }
    if ((chg->mask & KB_CHG_TARGET_HUMIDITY) && !isnan(chg->target_humidity) && p->h_step) {
        int h = (int)lroundf(chg->target_humidity);
        h = h < p->h_min ? p->h_min : h > p->h_max ? p->h_max : h;
        h = p->h_min + (h - p->h_min + p->h_step / 2) / p->h_step * p->h_step;
        put(a, p, did, XM_P_TARGET_HUM, cJSON_CreateNumber(h > p->h_max ? p->h_max : h));
    }
    if (fan != XM_NONE) {
        put(a, p, did, XM_P_FAN, cJSON_CreateNumber(fan));
    }
    if (chg->mask & KB_CHG_SWING_V) {
        put(a, p, did, XM_P_SWING_V, cJSON_CreateBool(chg->swing_v));
    }
    if (chg->mask & KB_CHG_SWING_H) {
        put(a, p, did, XM_P_SWING_H, cJSON_CreateBool(chg->swing_h));
    }
    if (chg->mask & KB_CHG_FEATURES) {
        if (chg->feature_mask & KB_FEAT_ECONO) {
            put(a, p, did, XM_P_ECO, cJSON_CreateBool((chg->feature_values & KB_FEAT_ECONO) != 0));
        }
        if (chg->feature_mask & KB_FEAT_BUZZER) {
            put(a, p, did, XM_P_BUZZER, cJSON_CreateBool((chg->feature_values & KB_FEAT_BUZZER) != 0));
        }
        if (chg->feature_mask & KB_FEAT_LED) {
            put(a, p, did, XM_P_LED, cJSON_CreateBool((chg->feature_values & KB_FEAT_LED) != 0));
        }
    }
    return a;
}

static int int_of(const cJSON *o, const char *name, int missing)
{
    const cJSON *n = cJSON_GetObjectItemCaseSensitive(o, name);
    return cJSON_IsNumber(n) ? n->valueint : missing;
}

bool xm_write_ok(const cJSON *params, const cJSON *result, bool *later, char *why, size_t why_len)
{
    const cJSON *p;
    bool all = cJSON_GetArraySize(result) == cJSON_GetArraySize(params);
    int at = -1;
    *later = false;
    cJSON_ArrayForEach(p, params) {
        at++;
        int siid = int_of(p, "siid", 0), piid = int_of(p, "piid", 0), code = INT32_MIN;
        const cJSON *e;
        cJSON_ArrayForEach(e, result) {
            if (int_of(e, "siid", 0) == siid && int_of(e, "piid", 0) == piid) {
                code = int_of(e, "code", INT32_MIN);
                break;
            }
        }
        // One that names no properties at all answers in their order.
        e = all ? cJSON_GetArrayItem(result, at) : NULL;
        if (e && !cJSON_GetObjectItemCaseSensitive(e, "siid") && !cJSON_GetObjectItemCaseSensitive(e, "piid")) {
            code = int_of(e, "code", INT32_MIN);
        }
        if (code == INT32_MIN) {
            snprintf(why, why_len, "no word about property %d.%d", siid, piid);
            return false;
        }
        // 1: taken, and carried out after the answer.
        if (code != 0 && code != 1) {
            snprintf(why, why_len, "code %d for property %d.%d", code, siid, piid);
            return false;
        }
        *later = *later || code == 1;
    }
    return true;
}
