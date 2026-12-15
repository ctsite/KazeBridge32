// SPDX-License-Identifier: GPL-3.0-or-later
//
// Command lists and per-unit profiles. Models disagree on command codes and
// on the order of their enum values, so features are resolved from each
// model's command list by name where the reference does so, and fall back
// to the reference's fixed codes for models without a list.
//
// Command and value names are the vendor's labels, mostly in Traditional
// Chinese. The labels matched are kept as data in the LABEL_* tables below;
// comments refer to them by what they mean.
//
// Heat exchangers (ERV, type 14) follow the reference's accessory: the fan
// speed is the enum named for air volume (LABEL_SPEED), else the one at
// 0x56 (the FY-ZY series) or 0x02 (TaiSEIA's generic register); the
// ventilation mode is the enum named for a mode (LABEL_MODE), else the one
// at 0x15 or 0x01, and never the fan speed; 0x04 and 0x05 are temperatures
// when listed as readings named for temperature (LABEL_TEMPERATURE).
// Without a command list only power is known.
//
// Fans (type 15) have no reference accessory. They are resolved the same
// way, with TaiSEIA's fan registers as the fallback codes: the speed is the
// command named for air volume, an enum or a range, else the one at 0x02;
// the oscillation is an on/off enum named for oscillation
// (LABEL_OSCILLATION; LABEL_VERTICAL means up and down), else the one at
// 0x05; the mode is the enum named for a mode, else the one at 0x01, and
// never the speed or the oscillation. nanoe is found by name. Without a
// command list only power is known.

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pn_proto.h"

// ---- Strings and identifiers ---------------------------------------------

void pn_copy_utf8(char *dst, const char *src, size_t cap)
{
    if (!cap) {
        return;
    }
    size_t n = src ? strlen(src) : 0;
    if (n >= cap) {
        n = cap - 1;
        // Step back over continuation bytes, then drop a lead byte whose
        // sequence would not fit.
        size_t i = n;
        while (i > 0 && ((unsigned char)src[i] & 0xC0) == 0x80) {
            i--;
        }
        n = i;
    }
    if (n) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

bool pn_gwid_mac(const char *gwid, char mac12[13])
{
    size_t n = 0;
    mac12[0] = '\0';
    if (!gwid) {
        return false;
    }
    for (const char *p = gwid; *p; p++) {
        if (*p == ':' || *p == '-') {
            continue;
        }
        if (!isxdigit((unsigned char)*p) || n >= 12) {
            mac12[0] = '\0';
            return false;
        }
        mac12[n++] = (char)tolower((unsigned char)*p);
    }
    mac12[n] = '\0';
    if (n != 12) {
        mac12[0] = '\0';
        return false;
    }
    return true;
}

void pn_mac_colons(const char *mac12, char out[18])
{
    if (!mac12 || strlen(mac12) != 12) {
        out[0] = '\0';
        return;
    }
    for (int i = 0; i < 6; i++) {
        out[i * 3] = mac12[i * 2];
        out[i * 3 + 1] = mac12[i * 2 + 1];
        out[i * 3 + 2] = i < 5 ? ':' : '\0';
    }
}

kb_kind_t pn_kind_for_type(int type)
{
    switch (type) {
    case PN_TYPE_CLIMATE:
        return KB_KIND_CLIMATE;
    case PN_TYPE_DEHUMIDIFIER:
        return KB_KIND_DEHUMIDIFIER;
    case PN_TYPE_AIR_PURIFIER:
        return KB_KIND_AIR_PURIFIER;
    case PN_TYPE_ERV:
        return KB_KIND_VENTILATOR;
    case PN_TYPE_FAN:
        return KB_KIND_FAN;
    default:
        return KB_KIND_UNKNOWN;
    }
}

// ---- Status maps ----------------------------------------------------------

void pn_status_clear(pn_status_t *st)
{
    memset(st, 0, sizeof(*st));
}

void pn_status_set(pn_status_t *st, uint8_t code, uint16_t value)
{
    if (code < 128) {
        st->present[code >> 3] |= (uint8_t)(1u << (code & 7));
        st->value[code] = value;
    }
}

bool pn_status_has(const pn_status_t *st, uint8_t code)
{
    return code < 128 && (st->present[code >> 3] & (1u << (code & 7)));
}

uint16_t pn_status_get(const pn_status_t *st, uint8_t code)
{
    return pn_status_has(st, code) ? st->value[code] : 0;
}

int pn_status_count(const pn_status_t *st)
{
    int n = 0;
    for (int i = 0; i < 16; i++) {
        for (uint8_t b = st->present[i]; b; b &= (uint8_t)(b - 1)) {
            n++;
        }
    }
    return n;
}

// ---- Command list helpers --------------------------------------------------

static const char *str_of(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(it) && it->valuestring ? it->valuestring : "";
}

// A command code such as "0x0E", "0x0f" or "0xf"; PN_NONE when not one.
static uint8_t code_of(const cJSON *command)
{
    const char *s = str_of(command, "CommandType");
    char *end = NULL;
    long v = strtol(s, &end, 16);
    if (end == s || v < 0 || v > 0x7F) {
        return PN_NONE;
    }
    return (uint8_t)v;
}

static bool int_of(const cJSON *it, int *out)
{
    if (cJSON_IsNumber(it)) {
        *out = (int)it->valuedouble;
        return true;
    }
    if (cJSON_IsString(it) && it->valuestring) {
        char *end = NULL;
        long v = strtol(it->valuestring, &end, 10);
        if (end != it->valuestring) {
            *out = (int)v;
            return true;
        }
    }
    return false;
}

static const cJSON *params_of(const cJSON *command)
{
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(command, "Parameters");
    return cJSON_IsArray(p) ? p : NULL;
}

static bool is_enum(const cJSON *command)
{
    const cJSON *p = params_of(command);
    return strcmp(str_of(command, "ParameterType"), "enum") == 0 && p && cJSON_GetArraySize(p) > 0;
}

// A reading has nothing to choose from (PM2.5, humidity).
static bool is_reading(const cJSON *command)
{
    const cJSON *p = params_of(command);
    return str_of(command, "ParameterType")[0] == '\0' && (!p || cJSON_GetArraySize(p) == 0);
}

static bool contains(const char *hay, const char *needle)
{
    return strstr(hay, needle) != NULL;
}

static bool contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

// /PM\s*2\.?5/i
static bool names_pm25(const char *s)
{
    for (const char *p = s; *p; p++) {
        if (strncasecmp(p, "pm", 2) != 0) {
            continue;
        }
        const char *q = p + 2;
        while (*q == ' ' || *q == '\t') {
            q++;
        }
        if (*q != '2') {
            continue;
        }
        q++;
        if (*q == '.') {
            q++;
        }
        if (*q == '5') {
            return true;
        }
    }
    return false;
}

// ---- Vendor labels ----------------------------------------------------------
//
// Parts of names that mark what a command or value is. Most models label in
// Traditional Chinese; a few use Japanese or Simplified Chinese forms, which
// are listed next to them. Latin words are matched without case elsewhere.

static const char *const LABEL_SPEED[] = {"風量", "風速", NULL};              // air volume, wind speed
static const char *const LABEL_MODE[] = {"換氣", "換気", "模式", NULL};       // ventilation, mode
static const char *const LABEL_TEMPERATURE[] = {"溫", "温", NULL};            // temperature
static const char *const LABEL_OUTDOOR[] = {"外", NULL};                      // outside
static const char *const LABEL_INDOOR[] = {"內", "内", NULL};                 // inside
static const char *const LABEL_AUTO[] = {"自動", NULL};                       // automatic
static const char *const LABEL_SWINGING[] = {"擺動", NULL};                   // swinging
static const char *const LABEL_TIMER[] = {"時", "时", NULL};                  // hour, time
static const char *const LABEL_OSCILLATION[] = {"擺頭", "擺動", "摆头", "首振", NULL}; // head swing
static const char *const LABEL_VERTICAL[] = {"上下", NULL};                   // up and down
static const char *const LABEL_OFF[] = {"關", "关", "停", "固定", NULL};      // off, stop, fixed
static const char *const LABEL_ON[] = {"開", "开", "啟", "擺", NULL};         // on, start, swing

static bool has_label(const char *s, const char *const *labels)
{
    for (; *labels; labels++) {
        if (contains(s, *labels)) {
            return true;
        }
    }
    return false;
}

static bool names_temperature(const char *s)
{
    return has_label(s, LABEL_TEMPERATURE);
}

static bool names_mode(const char *s)
{
    return has_label(s, LABEL_MODE);
}

static bool names_speed(const char *s)
{
    return has_label(s, LABEL_SPEED);
}

static bool names_auto(const char *s)
{
    return has_label(s, LABEL_AUTO) || contains_ci(s, "auto");
}

static bool names_timer(const char *s)
{
    return has_label(s, LABEL_TIMER) || contains_ci(s, "timer");
}

static bool names_oscillation(const char *s)
{
    return has_label(s, LABEL_OSCILLATION) || contains_ci(s, "oscillat") || contains_ci(s, "swing");
}

static bool names_off(const char *s)
{
    return has_label(s, LABEL_OFF) || strcasecmp(s, "off") == 0;
}

static bool names_on(const char *s)
{
    return has_label(s, LABEL_ON) || strcasecmp(s, "on") == 0;
}

// Trim ASCII white space and the ideographic space (U+3000).
static void trim_copy(char *dst, size_t cap, const char *src)
{
    while (*src == ' ' || *src == '\t' || strncmp(src, "\xE3\x80\x80", 3) == 0) {
        src += *src == ' ' || *src == '\t' ? 1 : 3;
    }
    pn_copy_utf8(dst, src, cap);
    size_t n = strlen(dst);
    for (;;) {
        if (n && (dst[n - 1] == ' ' || dst[n - 1] == '\t')) {
            dst[--n] = '\0';
        } else if (n >= 3 && strcmp(dst + n - 3, "\xE3\x80\x80") == 0) {
            n -= 3;
            dst[n] = '\0';
        } else {
            break;
        }
    }
}

// One [name, value] pair of an enum.
static bool param_at(const cJSON *pair, char *name, size_t cap, int *value)
{
    if (!cJSON_IsArray(pair) || cJSON_GetArraySize(pair) < 2) {
        return false;
    }
    const cJSON *n = cJSON_GetArrayItem(pair, 0);
    if (cJSON_IsString(n) && n->valuestring) {
        trim_copy(name, cap, n->valuestring);
    } else if (cJSON_IsNumber(n)) {
        snprintf(name, cap, "%d", (int)n->valuedouble);
    } else {
        name[0] = '\0';
    }
    return int_of(cJSON_GetArrayItem(pair, 1), value);
}

// How fast each speed label found in command lists is, relative to the
// others, from quiet (10) through standard (50) to the fastest (100). The
// enum values are not ordered consistently: one dehumidifier model lists its
// speeds fastest first, most others slowest first.
static const struct {
    const char *name;
    int rank;
} SPEED_RANK[] = {
    {"靜音", 10}, {"微風", 15}, {"微", 15}, {"弱", 20}, {"低", 20}, {"標準", 50}, {"中", 50},
    {"強", 80},   {"高", 80},   {"急速", 100}, {"最強", 100}, {"強力", 100},
};

static int speed_rank(const char *name)
{
    for (size_t i = 0; i < sizeof(SPEED_RANK) / sizeof(SPEED_RANK[0]); i++) {
        if (strcmp(name, SPEED_RANK[i].name) == 0) {
            return SPEED_RANK[i].rank;
        }
    }
    if (*name) {
        for (const char *p = name; *p; p++) {
            if (!isdigit((unsigned char)*p)) {
                return -1;
            }
        }
        return atoi(name);
    }
    return -1;
}

// Which of n steps the i-th of k kept steps is: the slowest, the fastest
// and evenly spaced ones between.
static int kept_step(int i, int k, int n)
{
    return k > 1 ? (int)((long)i * (n - 1) * 2 / (k - 1) + 1) / 2 : 0;
}

// The Min and Max of a range command.
static bool range_of(const cJSON *command, int *lo, int *hi)
{
    if (strcmp(str_of(command, "ParameterType"), "range") != 0) {
        return false;
    }
    *lo = *hi = -1000;
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char pname[16];
        int value;
        if (param_at(pair, pname, sizeof(pname), &value)) {
            if (strcasecmp(pname, "Min") == 0) {
                *lo = value;
            } else if (strcasecmp(pname, "Max") == 0) {
                *hi = value;
            }
        }
    }
    return *lo > -1000 && *hi > -1000;
}

// A speed listed as a range: every whole step from Min, but at least 1
// (0 would be off), to Max.
static bool fan_from_range(const cJSON *command, pn_fan_t *out)
{
    int lo, hi;
    if (!range_of(command, &lo, &hi)) {
        return false;
    }
    lo = lo < 1 ? 1 : lo;
    if (hi < lo || hi - lo > 99 || code_of(command) == PN_NONE) {
        return false;
    }
    int n = hi - lo + 1;
    out->code = code_of(command);
    out->auto_value = -1;
    out->n = (uint8_t)(n < PN_MAX_STEPS ? n : PN_MAX_STEPS);
    for (int i = 0; i < out->n; i++) {
        out->steps[i] = (int16_t)(lo + kept_step(i, out->n, n));
    }
    return true;
}

bool pn_fan_from_command(const cJSON *command, pn_fan_t *out)
{
    if (!command || !is_enum(command)) {
        return false;
    }
    struct {
        int value;
        int rank;
    } manual[16];
    int n = 0;
    bool ranked = true;
    int auto_value = -1;
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char name[32];
        int value;
        if (!param_at(pair, name, sizeof(name), &value)) {
            continue;
        }
        if (names_auto(name)) {
            auto_value = value;
        } else if (n < 16) {
            manual[n].value = value;
            manual[n].rank = speed_rank(name);
            if (manual[n].rank < 0) {
                ranked = false;
            }
            n++;
        }
    }
    if (n == 0) {
        return false;
    }
    if (ranked) {
        // Stable insertion sort by rank, as the reference's Array.sort.
        for (int i = 1; i < n; i++) {
            int j = i;
            while (j > 0 && manual[j - 1].rank > manual[j].rank) {
                int v = manual[j].value, r = manual[j].rank;
                manual[j].value = manual[j - 1].value;
                manual[j].rank = manual[j - 1].rank;
                manual[j - 1].value = v;
                manual[j - 1].rank = r;
                j--;
            }
        }
    }
    out->code = code_of(command);
    out->auto_value = (int16_t)auto_value;
    out->n = (uint8_t)(n < PN_MAX_STEPS ? n : PN_MAX_STEPS);
    for (int i = 0; i < out->n; i++) {
        out->steps[i] = (int16_t)manual[kept_step(i, out->n, n)].value;
    }
    return out->code != PN_NONE;
}

static void swing_from_command(const cJSON *command, pn_swing_t *out)
{
    out->code = PN_NONE;
    if (!is_enum(command)) {
        return;
    }
    int auto_value = -1, fixed = -1;
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char name[32];
        int value;
        if (!param_at(pair, name, sizeof(name), &value)) {
            continue;
        }
        bool swings = names_auto(name) || has_label(name, LABEL_SWINGING) || contains_ci(name, "swing");
        if (swings && auto_value < 0) {
            auto_value = value;
        } else if (!swings && fixed < 0) {
            fixed = value;
        }
    }
    if (auto_value >= 0 && fixed >= 0) {
        out->code = code_of(command);
        out->auto_value = (int16_t)auto_value;
        out->fixed_value = (int16_t)fixed;
    }
}

// A fan's oscillation: an enum with an off value (named off, stop or fixed,
// else 0) and an on value (the first named on or swing, else the first other
// one).
static void osc_from_command(const cJSON *command, pn_swing_t *out)
{
    out->code = PN_NONE;
    if (!is_enum(command)) {
        return;
    }
    int values[16], kinds[16], n = 0; // kind: 0 plain, 1 off, 2 on
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char name[32];
        int value;
        if (n < 16 && param_at(pair, name, sizeof(name), &value)) {
            values[n] = value;
            kinds[n] = names_off(name) ? 1 : names_on(name) ? 2 : 0;
            n++;
        }
    }
    int off = -1, on = -1;
    for (int i = 0; i < n && off < 0; i++) {
        off = kinds[i] == 1 ? values[i] : -1;
    }
    for (int i = 0; i < n && off < 0; i++) {
        off = values[i] == 0 ? 0 : -1;
    }
    for (int i = 0; i < n && on < 0; i++) {
        on = kinds[i] == 2 && values[i] != off ? values[i] : -1;
    }
    for (int i = 0; i < n && on < 0; i++) {
        on = kinds[i] != 1 && values[i] != off ? values[i] : -1;
    }
    if (off >= 0 && on >= 0) {
        out->code = code_of(command);
        out->auto_value = (int16_t)on;
        out->fixed_value = (int16_t)off;
    }
}

// ---- Collecting a model's command list --------------------------------------

static void fan_none(pn_fan_t *f)
{
    memset(f, 0, sizeof(*f));
    f->code = PN_NONE;
    f->auto_value = -1;
}

void pn_acc_init(pn_model_acc_t *acc)
{
    memset(acc, 0, sizeof(*acc));
    acc->type = -1;
    fan_none(&acc->fan02);
    fan_none(&acc->fan0e);
    fan_none(&acc->fan56);
    fan_none(&acc->fan_named);
    acc->vmode_named[0].code = PN_NONE;
    acc->vmode_named[1].code = PN_NONE;
    acc->vmode15.code = PN_NONE;
    acc->temp_in = PN_NONE;
    acc->temp_out = PN_NONE;
    fan_none(&acc->fanr);
    acc->osc_h.code = PN_NONE;
    acc->osc_v.code = PN_NONE;
    acc->osc05.code = PN_NONE;
    acc->swv.code = PN_NONE;
    acc->swh.code = PN_NONE;
    acc->nanoe_named = PN_NONE;
    acc->pm25_named = PN_NONE;
    acc->pm25_37 = PN_NONE;
    acc->buzzer_inverted = -1;
}

static bool listed(const pn_model_acc_t *acc, uint8_t code)
{
    return code < 128 && (acc->listed[code >> 5] & (1u << (code & 31)));
}

static void enum_read(const cJSON *command, uint8_t code, pn_enum_t *out)
{
    out->code = PN_NONE;
    out->n = 0;
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char name[KB_MODE_NAME_LEN] = ""; // zero-filled: copied whole below
        int value;
        if (out->n < KB_MAX_MODES && param_at(pair, name, sizeof(name), &value)) {
            out->values[out->n] = (int16_t)value;
            memcpy(out->names[out->n], name, sizeof(name));
            out->n++;
        }
    }
    if (out->n) {
        out->code = code;
    }
}

// A temperature reading at 0x04 or 0x05: indoor or outdoor by its name,
// else 0x04 indoor and 0x05 outdoor, the order the reference lists them in.
static void temp_add(pn_model_acc_t *acc, uint8_t code, const char *name)
{
    bool out = has_label(name, LABEL_OUTDOOR) ? true : has_label(name, LABEL_INDOOR) ? false : code == 0x05;
    uint8_t *want = out ? &acc->temp_out : &acc->temp_in;
    uint8_t *other = out ? &acc->temp_in : &acc->temp_out;
    if (*want == PN_NONE) {
        *want = code;
    } else if (*other == PN_NONE) {
        *other = code;
    }
}

void pn_acc_add(pn_model_acc_t *acc, const cJSON *command)
{
    uint8_t code = code_of(command);
    if (code == PN_NONE) {
        return;
    }
    acc->any = true;
    acc->listed[code >> 5] |= 1u << (code & 31);
    const char *name = str_of(command, "CommandName");
    bool en = is_enum(command);

    if (code == 0x02 && !acc->fan02_ok) {
        acc->fan02_ok = pn_fan_from_command(command, &acc->fan02);
    }
    if (code == 0x0E && !acc->fan0e_ok) {
        acc->fan0e_ok = pn_fan_from_command(command, &acc->fan0e);
    }
    if (code == 0x56 && !acc->fan56_ok) {
        acc->fan56_ok = pn_fan_from_command(command, &acc->fan56);
    }
    if (en && names_mode(name) && acc->vmode_named_n < 2) {
        enum_read(command, code, &acc->vmode_named[acc->vmode_named_n]);
        if (acc->vmode_named[acc->vmode_named_n].code != PN_NONE) {
            acc->vmode_named_n++;
        }
    }
    if (code == 0x15 && en && acc->vmode15.code == PN_NONE) {
        enum_read(command, code, &acc->vmode15);
    }
    if ((code == 0x04 || code == 0x05) && is_reading(command) && names_temperature(name)) {
        temp_add(acc, code, name);
    }
    bool speed_named = names_speed(name);
    if (!acc->fan_named_ok && en && speed_named) {
        acc->fan_named_ok = pn_fan_from_command(command, &acc->fan_named);
    }
    if (!en && !acc->fanr_named && (speed_named || (code == 0x02 && !acc->fanr_ok && !names_timer(name)))) {
        pn_fan_t f;
        if (fan_from_range(command, &f)) {
            acc->fanr = f;
            acc->fanr_ok = true;
            acc->fanr_named = speed_named;
        }
    }
    if (en && names_oscillation(name)) {
        pn_swing_t *o = has_label(name, LABEL_VERTICAL) ? &acc->osc_v : &acc->osc_h;
        if (o->code == PN_NONE) {
            osc_from_command(command, o);
        }
    }
    if (code == 0x05 && en && acc->osc05.code == PN_NONE) {
        osc_from_command(command, &acc->osc05);
    }
    if (acc->nanoe_named == PN_NONE && en && contains_ci(name, "nanoe")) {
        acc->nanoe_named = code;
    }
    if (acc->pm25_named == PN_NONE && is_reading(command) && names_pm25(name) && !contains_ci(name, "level")) {
        acc->pm25_named = code;
    }
    if (code == 0x37 && is_reading(command)) {
        acc->pm25_37 = code;
    }
    if (code == 0x01 && en && !acc->modes_ok) {
        const cJSON *pair;
        cJSON_ArrayForEach(pair, params_of(command))
        {
            char mname[KB_MODE_NAME_LEN] = ""; // zero-filled: copied whole below
            int value;
            if (acc->mode_n < KB_MAX_MODES && param_at(pair, mname, sizeof(mname), &value)) {
                acc->mode_values[acc->mode_n] = (int16_t)value;
                memcpy(acc->mode_names[acc->mode_n], mname, sizeof(mname));
                acc->mode_n++;
            }
        }
        acc->modes_ok = acc->mode_n > 0;
    }
    int lo, hi;
    if (code == 0x03 && range_of(command, &lo, &hi)) {
        if (lo >= 8 && hi <= 40 && lo < hi) {
            acc->sp_ok = true;
            acc->sp_min = (int8_t)lo;
            acc->sp_max = (int8_t)hi;
        }
    }
    if (code == 0x04 && en && acc->hum_n == 0) {
        const cJSON *pair;
        cJSON_ArrayForEach(pair, params_of(command))
        {
            char hname[24];
            int value;
            if (acc->hum_n < PN_MAX_HUM && param_at(pair, hname, sizeof(hname), &value)) {
                int pct = -1;
                for (const char *p = hname; *p; p++) {
                    if (isdigit((unsigned char)*p)) {
                        pct = atoi(p);
                        break;
                    }
                }
                if (pct <= 0 || pct > 100) {
                    pct = value * 5 + 40;
                }
                acc->hum_values[acc->hum_n] = (int16_t)value;
                acc->hum_pct[acc->hum_n] = (uint8_t)(pct > 100 ? 100 : pct);
                acc->hum_n++;
            }
        }
    }
    if (code == 0x11 && acc->swv.code == PN_NONE) {
        swing_from_command(command, &acc->swv);
    }
    if (code == 0x0F && acc->swh.code == PN_NONE) {
        swing_from_command(command, &acc->swh);
    }
    if (code == 0x18 && en) {
        const cJSON *pair;
        cJSON_ArrayForEach(pair, params_of(command))
        {
            char bname[24];
            int value;
            if (param_at(pair, bname, sizeof(bname), &value) && names_on(bname)) {
                acc->buzzer_inverted = value == 0 ? 1 : 0;
                break;
            }
        }
    }
}

// ---- Profiles -----------------------------------------------------------------

static void profile_init(int type, pn_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    p->type = (uint8_t)type;
    fan_none(&p->fan);
    p->mode_code = PN_NONE;
    p->sp_min = 16;
    p->sp_max = 30;
    p->hum_code = PN_NONE;
    p->swing_v.code = PN_NONE;
    p->swing_h.code = PN_NONE;
    p->nanoe = PN_NONE;
    p->powerful = PN_NONE;
    p->buzzer = PN_NONE;
    p->pm25 = PN_NONE;
    p->outdoor = PN_NONE;
    p->indoor = PN_NONE;
}

// The fan speeds assumed without a command list: the enum of the first
// dehumidifier the reference supported (0 auto, 1 fast, 2 normal, 3 quiet).
static void legacy_fan(pn_fan_t *f)
{
    f->code = 0x0E;
    f->auto_value = 0;
    f->n = 3;
    f->steps[0] = 3;
    f->steps[1] = 2;
    f->steps[2] = 1;
}

static void default_humidity(pn_profile_t *p)
{
    p->hum_code = 0x04;
    p->hum_n = 7;
    for (int i = 0; i < 7; i++) {
        p->hum_values[i] = (int16_t)i;
        p->hum_pct[i] = (uint8_t)(40 + i * 5);
    }
}

#define ALL_CLIMATE_MODES                                                                                    \
    (KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |                       \
     KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN))

// Panasonic's climate mode values: 0 cool, 1 dry, 2 fan, 3 auto, 4 heat.
static const kb_mode_t CLIMATE_MODE[5] = {KB_MODE_COOL, KB_MODE_DRY, KB_MODE_FAN, KB_MODE_AUTO, KB_MODE_HEAT};

void pn_profile_default(int type, pn_profile_t *p)
{
    profile_init(type, p);
    switch (type) {
    case PN_TYPE_CLIMATE:
        p->mode_code = 0x01;
        p->climate_modes = ALL_CLIMATE_MODES;
        break;
    case PN_TYPE_DEHUMIDIFIER:
        p->mode_code = 0x01;
        legacy_fan(&p->fan);
        default_humidity(p);
        p->buzzer = 0x18;
        p->buzzer_inverted = true;
        p->nanoe = 0x0D;
        break;
    case PN_TYPE_AIR_PURIFIER:
        legacy_fan(&p->fan);
        p->nanoe = 0x0D;
        p->pm25 = 0x53;
        break;
    case PN_TYPE_ERV:
        // As in the reference: without a command list, power only.
        break;
    case PN_TYPE_FAN:
        // No reference and no list: power only.
        break;
    default:
        break;
    }
}

static void use_modes(pn_profile_t *p, uint8_t code, uint8_t n, const int16_t *values,
                      const char (*names)[KB_MODE_NAME_LEN])
{
    p->mode_code = code;
    p->mode_n = n;
    memcpy(p->mode_values, values, sizeof(p->mode_values));
    memcpy(p->mode_names, names, sizeof(p->mode_names));
}

static void resolve_erv(const pn_model_acc_t *acc, pn_profile_t *p)
{
    if (acc->fan_named_ok) {
        p->fan = acc->fan_named;
    } else if (acc->fan56_ok) {
        p->fan = acc->fan56;
    } else if (acc->fan02_ok) {
        p->fan = acc->fan02;
    }
    uint8_t fan = p->fan.code;
    const pn_enum_t *mode = NULL;
    for (int i = 0; i < acc->vmode_named_n && !mode; i++) {
        if (acc->vmode_named[i].code != fan) {
            mode = &acc->vmode_named[i];
        }
    }
    if (!mode && acc->vmode15.code != PN_NONE && acc->vmode15.code != fan) {
        mode = &acc->vmode15;
    }
    if (mode) {
        use_modes(p, mode->code, mode->n, mode->values, mode->names);
    } else if (acc->modes_ok && fan != 0x01) {
        use_modes(p, 0x01, acc->mode_n, acc->mode_values, acc->mode_names);
    }
    p->indoor = acc->temp_in;
    p->outdoor = acc->temp_out;
}

static void resolve_fan(const pn_model_acc_t *acc, pn_profile_t *p)
{
    if (acc->fan_named_ok) {
        p->fan = acc->fan_named;
    } else if (acc->fanr_ok && acc->fanr_named) {
        p->fan = acc->fanr;
    } else if (acc->fan02_ok) {
        p->fan = acc->fan02;
    } else if (acc->fanr_ok) {
        p->fan = acc->fanr;
    }
    uint8_t fan = p->fan.code;
    p->swing_v = acc->osc_v;
    if (acc->osc_h.code != PN_NONE) {
        p->swing_h = acc->osc_h;
    } else if (acc->osc_v.code == PN_NONE && acc->osc05.code != fan) {
        p->swing_h = acc->osc05;
    }
    uint8_t h = p->swing_h.code, v = p->swing_v.code;
    const pn_enum_t *mode = NULL;
    for (int i = 0; i < acc->vmode_named_n && !mode; i++) {
        uint8_t c = acc->vmode_named[i].code;
        if (c != fan && c != h && c != v) {
            mode = &acc->vmode_named[i];
        }
    }
    if (mode) {
        use_modes(p, mode->code, mode->n, mode->values, mode->names);
    } else if (acc->modes_ok && fan != 0x01 && h != 0x01 && v != 0x01) {
        use_modes(p, 0x01, acc->mode_n, acc->mode_values, acc->mode_names);
    }
    p->nanoe = acc->nanoe_named;
}

void pn_profile_resolve(const pn_model_acc_t *acc, int type, pn_profile_t *p)
{
    if (!acc || !acc->any) {
        pn_profile_default(type, p);
        return;
    }
    profile_init(type, p);
    p->from_list = true;
    switch (type) {
    case PN_TYPE_CLIMATE:
        p->mode_code = 0x01;
        p->climate_modes = 0;
        if (acc->modes_ok) {
            for (int i = 0; i < acc->mode_n; i++) {
                int v = acc->mode_values[i];
                if (v >= 0 && v < 5) {
                    p->climate_modes |= (uint8_t)KB_MODE_BIT(CLIMATE_MODE[v]);
                }
            }
        }
        if (!p->climate_modes) {
            p->climate_modes = ALL_CLIMATE_MODES;
        }
        if (acc->fan02_ok) {
            p->fan = acc->fan02;
        }
        if (acc->sp_ok) {
            p->sp_min = acc->sp_min;
            p->sp_max = acc->sp_max;
        }
        p->swing_v = acc->swv;
        p->swing_h = acc->swh;
        p->nanoe = listed(acc, 0x08) ? 0x08 : acc->nanoe_named;
        p->powerful = listed(acc, 0x1A) ? 0x1A : PN_NONE;
        p->pm25 = acc->pm25_37 != PN_NONE ? acc->pm25_37 : acc->pm25_named;
        p->outdoor = listed(acc, 0x21) ? 0x21 : PN_NONE;
        break;
    case PN_TYPE_DEHUMIDIFIER:
        p->mode_code = 0x01;
        if (acc->modes_ok) {
            p->mode_n = acc->mode_n;
            memcpy(p->mode_values, acc->mode_values, sizeof(p->mode_values));
            memcpy(p->mode_names, acc->mode_names, sizeof(p->mode_names));
        }
        if (acc->fan0e_ok) {
            p->fan = acc->fan0e;
        } else {
            legacy_fan(&p->fan);
        }
        if (acc->hum_n) {
            p->hum_code = 0x04;
            p->hum_n = acc->hum_n;
            memcpy(p->hum_values, acc->hum_values, sizeof(p->hum_values));
            memcpy(p->hum_pct, acc->hum_pct, sizeof(p->hum_pct));
        } else {
            default_humidity(p);
        }
        p->buzzer = 0x18;
        p->buzzer_inverted = acc->buzzer_inverted != 0;
        p->nanoe = 0x0D;
        p->pm25 = acc->pm25_named;
        break;
    case PN_TYPE_AIR_PURIFIER:
        if (acc->fan_named_ok) {
            p->fan = acc->fan_named;
        } else {
            legacy_fan(&p->fan);
        }
        p->nanoe = acc->nanoe_named != PN_NONE ? acc->nanoe_named : 0x0D;
        p->pm25 = acc->pm25_named != PN_NONE ? acc->pm25_named : 0x53;
        break;
    case PN_TYPE_ERV:
        resolve_erv(acc, p);
        break;
    case PN_TYPE_FAN:
        resolve_fan(acc, p);
        break;
    default:
        break;
    }
}

// ---- Profiles in unit documents ---------------------------------------------------

static void add_code(cJSON *o, const char *key, uint8_t code)
{
    if (code != PN_NONE) {
        cJSON_AddNumberToObject(o, key, code);
    }
}

static cJSON *int_array(const int16_t *v, int n)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; a && i < n; i++) {
        cJSON_AddItemToArray(a, cJSON_CreateNumber(v[i]));
    }
    return a;
}

static void add_swing(cJSON *o, const char *key, const pn_swing_t *s)
{
    if (s->code == PN_NONE) {
        return;
    }
    cJSON *j = cJSON_AddObjectToObject(o, key);
    cJSON_AddNumberToObject(j, "c", s->code);
    cJSON_AddNumberToObject(j, "a", s->auto_value);
    cJSON_AddNumberToObject(j, "f", s->fixed_value);
}

cJSON *pn_profile_to_json(const pn_profile_t *p)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "v", PN_PROFILE_VERSION);
    cJSON_AddBoolToObject(o, "list", p->from_list);
    if (p->fan.code != PN_NONE) {
        cJSON *f = cJSON_AddObjectToObject(o, "fan");
        cJSON_AddNumberToObject(f, "c", p->fan.code);
        cJSON_AddNumberToObject(f, "a", p->fan.auto_value);
        cJSON_AddItemToObject(f, "s", int_array(p->fan.steps, p->fan.n));
    }
    if (p->mode_code != PN_NONE) {
        cJSON *m = cJSON_AddObjectToObject(o, "mode");
        cJSON_AddNumberToObject(m, "c", p->mode_code);
        if (p->mode_n) {
            cJSON_AddItemToObject(m, "v", int_array(p->mode_values, p->mode_n));
            cJSON *names = cJSON_AddArrayToObject(m, "n");
            for (int i = 0; i < p->mode_n; i++) {
                cJSON_AddItemToArray(names, cJSON_CreateString(p->mode_names[i]));
            }
        }
    }
    if (p->type == PN_TYPE_CLIMATE) {
        cJSON_AddNumberToObject(o, "cmodes", p->climate_modes);
        cJSON *sp = cJSON_AddArrayToObject(o, "sp");
        cJSON_AddItemToArray(sp, cJSON_CreateNumber(p->sp_min));
        cJSON_AddItemToArray(sp, cJSON_CreateNumber(p->sp_max));
    }
    if (p->hum_code != PN_NONE && p->hum_n) {
        cJSON *h = cJSON_AddObjectToObject(o, "hum");
        cJSON_AddNumberToObject(h, "c", p->hum_code);
        cJSON_AddItemToObject(h, "v", int_array(p->hum_values, p->hum_n));
        int16_t pct[PN_MAX_HUM];
        for (int i = 0; i < p->hum_n; i++) {
            pct[i] = p->hum_pct[i];
        }
        cJSON_AddItemToObject(h, "p", int_array(pct, p->hum_n));
    }
    add_swing(o, "swing_v", &p->swing_v);
    add_swing(o, "swing_h", &p->swing_h);
    add_code(o, "nanoe", p->nanoe);
    add_code(o, "powerful", p->powerful);
    if (p->buzzer != PN_NONE) {
        cJSON_AddNumberToObject(o, "buzzer", p->buzzer);
        cJSON_AddBoolToObject(o, "buzzer_inv", p->buzzer_inverted);
    }
    add_code(o, "pm25", p->pm25);
    add_code(o, "outdoor", p->outdoor);
    add_code(o, "indoor", p->indoor);
    return o;
}

static uint8_t read_code(const cJSON *o, const char *key)
{
    int v;
    if (int_of(cJSON_GetObjectItemCaseSensitive(o, key), &v) && v >= 0 && v <= 0x7F) {
        return (uint8_t)v;
    }
    return PN_NONE;
}

static int read_ints(const cJSON *a, int16_t *out, int max)
{
    int n = 0;
    const cJSON *it;
    if (!cJSON_IsArray(a)) {
        return 0;
    }
    cJSON_ArrayForEach(it, a)
    {
        int v;
        if (n < max && int_of(it, &v)) {
            out[n++] = (int16_t)v;
        }
    }
    return n;
}

static void read_swing(const cJSON *o, const char *key, pn_swing_t *s)
{
    const cJSON *j = cJSON_GetObjectItemCaseSensitive(o, key);
    int a, f;
    s->code = read_code(j, "c");
    if (s->code == PN_NONE || !int_of(cJSON_GetObjectItemCaseSensitive(j, "a"), &a) ||
        !int_of(cJSON_GetObjectItemCaseSensitive(j, "f"), &f)) {
        s->code = PN_NONE;
        return;
    }
    s->auto_value = (int16_t)a;
    s->fixed_value = (int16_t)f;
}

bool pn_profile_from_json(const cJSON *j, int type, pn_profile_t *p)
{
    int v;
    if (!cJSON_IsObject(j) || !int_of(cJSON_GetObjectItemCaseSensitive(j, "v"), &v) || v < 1) {
        pn_profile_default(type, p);
        return false;
    }
    // Later versions only add keys, so an older reader still understands
    // the keys it knows.
    profile_init(type, p);
    p->from_list = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "list"));

    const cJSON *f = cJSON_GetObjectItemCaseSensitive(j, "fan");
    p->fan.code = read_code(f, "c");
    if (p->fan.code != PN_NONE) {
        int a = -1;
        int_of(cJSON_GetObjectItemCaseSensitive(f, "a"), &a);
        p->fan.auto_value = (int16_t)(a < 0 ? -1 : a);
        p->fan.n = (uint8_t)read_ints(cJSON_GetObjectItemCaseSensitive(f, "s"), p->fan.steps, PN_MAX_STEPS);
        if (!p->fan.n) {
            fan_none(&p->fan);
        }
    }

    const cJSON *m = cJSON_GetObjectItemCaseSensitive(j, "mode");
    p->mode_code = read_code(m, "c");
    if (p->mode_code != PN_NONE) {
        int nv = read_ints(cJSON_GetObjectItemCaseSensitive(m, "v"), p->mode_values, KB_MAX_MODES);
        const cJSON *names = cJSON_GetObjectItemCaseSensitive(m, "n");
        int nn = 0;
        const cJSON *it;
        if (cJSON_IsArray(names)) {
            cJSON_ArrayForEach(it, names)
            {
                if (nn < nv && cJSON_IsString(it)) {
                    pn_copy_utf8(p->mode_names[nn], it->valuestring, KB_MODE_NAME_LEN);
                    nn++;
                }
            }
        }
        p->mode_n = (uint8_t)(nn < nv ? nn : nv);
    }

    if (type == PN_TYPE_CLIMATE) {
        int cm;
        if (int_of(cJSON_GetObjectItemCaseSensitive(j, "cmodes"), &cm) && (cm & ALL_CLIMATE_MODES)) {
            p->climate_modes = (uint8_t)(cm & ALL_CLIMATE_MODES);
        } else {
            p->climate_modes = ALL_CLIMATE_MODES;
        }
        int16_t sp[2];
        if (read_ints(cJSON_GetObjectItemCaseSensitive(j, "sp"), sp, 2) == 2 && sp[0] >= 8 && sp[1] <= 40 &&
            sp[0] < sp[1]) {
            p->sp_min = (int8_t)sp[0];
            p->sp_max = (int8_t)sp[1];
        }
        if (p->mode_code == PN_NONE) {
            p->mode_code = 0x01;
        }
    }

    const cJSON *h = cJSON_GetObjectItemCaseSensitive(j, "hum");
    p->hum_code = read_code(h, "c");
    if (p->hum_code != PN_NONE) {
        int16_t pct[PN_MAX_HUM];
        int nv = read_ints(cJSON_GetObjectItemCaseSensitive(h, "v"), p->hum_values, PN_MAX_HUM);
        int np = read_ints(cJSON_GetObjectItemCaseSensitive(h, "p"), pct, PN_MAX_HUM);
        p->hum_n = (uint8_t)(nv < np ? nv : np);
        for (int i = 0; i < p->hum_n; i++) {
            p->hum_pct[i] = (uint8_t)(pct[i] < 0 ? 0 : pct[i] > 100 ? 100 : pct[i]);
        }
        if (!p->hum_n) {
            p->hum_code = PN_NONE;
        }
    }

    read_swing(j, "swing_v", &p->swing_v);
    read_swing(j, "swing_h", &p->swing_h);
    p->nanoe = read_code(j, "nanoe");
    p->powerful = read_code(j, "powerful");
    p->buzzer = read_code(j, "buzzer");
    p->buzzer_inverted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "buzzer_inv"));
    p->pm25 = read_code(j, "pm25");
    p->outdoor = read_code(j, "outdoor");
    p->indoor = read_code(j, "indoor");
    return true;
}

// ---- Unit documents -------------------------------------------------------------

cJSON *pn_unit_cfg_json(const pn_unit_cfg_t *u)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "gwid", u->gwid);
    cJSON_AddStringToObject(o, "auth", u->auth);
    cJSON_AddNumberToObject(o, "type", u->type);
    cJSON_AddStringToObject(o, "model", u->model);
    cJSON_AddStringToObject(o, "module", u->module);
    cJSON_AddStringToObject(o, "fw", u->fw);
    cJSON_AddStringToObject(o, "ip", u->ip);
    cJSON_AddItemToObject(o, "prof", pn_profile_to_json(&u->prof));
    return o;
}

bool pn_unit_cfg_read(const cJSON *cfg, pn_unit_cfg_t *out)
{
    memset(out, 0, sizeof(*out));
    pn_copy_utf8(out->gwid, str_of(cfg, "gwid"), sizeof(out->gwid));
    pn_copy_utf8(out->auth, str_of(cfg, "auth"), sizeof(out->auth));
    pn_copy_utf8(out->ip, str_of(cfg, "ip"), sizeof(out->ip));
    pn_copy_utf8(out->model, str_of(cfg, "model"), sizeof(out->model));
    pn_copy_utf8(out->module, str_of(cfg, "module"), sizeof(out->module));
    pn_copy_utf8(out->fw, str_of(cfg, "fw"), sizeof(out->fw));
    int type = 0;
    int_of(cJSON_GetObjectItemCaseSensitive(cfg, "type"), &type);
    out->type = type;
    pn_gwid_mac(out->gwid, out->mac);
    pn_profile_from_json(cJSON_GetObjectItemCaseSensitive(cfg, "prof"), type, &out->prof);
    return out->gwid[0] != '\0';
}
