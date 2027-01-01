// SPDX-License-Identifier: GPL-3.0-or-later
//
// Command lists and per-unit profiles. A command's code is a TaiSEIA
// service id and its DeviceType the TaiSEIA appliance class, but models
// disagree on codes and on the order of enum values, so what a command does
// is read first from its name, as the reference does, and then from its
// code. The words are data: vocab/vocab.json, built into the table
// pn_vocab.h, holds every word in every language seen, and the code names
// only roles (PN_W_*). Matching needs no language setting: a name either
// holds a known word or it doesn't.
//
// Each feature is looked for in this order: a command named for it; then
// the codes models are known to use, in the order the reference gives; for
// models without a command list, the reference's fixed codes. A list whose
// names match no word at all (a wording or language the vocabulary lacks)
// is resolved by codes alone, and the profile says so (by_codes), so the
// integration can log it and the words can be added.
//
// Value names come first too. A fan speed enum is ordered by its speed
// words when every manual value has one; else by the value rules: 0 is
// the automatic value, and the other speeds go from slowest to fastest by
// value. MODEL_RULES corrects the value rules for models known to break
// them, by ModelType. A louvre swings at the values named auto or swinging,
// else at 0; a fan's oscillation is off at the value named off, else 0.
//
// Heat exchangers (ERV, type 14) follow the reference's accessory: the fan
// speed is the enum named for it, else at 0x56 (the FY-ZY series), else at
// 0x02; the ventilation mode is the enum named for a mode, else at 0x15,
// else the operating mode at 0x01, never the fan speed. 0x04 and 0x05 are
// the indoor and outdoor temperatures when listed as readings named for a
// temperature (by codes alone: when listed as readings). Without a command
// list only power is known.
//
// Fans (type 15) have no reference accessory and no published command
// list, so they follow TaiSEIA's fan registers where names don't say: the
// speed at 0x02, an enum or a range (not a range named or measured in a
// timer's words); the oscillation at 0x05; the mode at 0x01; the ion
// generator (nanoe) at 0x06. Without a command list only power is known.

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "pn_proto.h"
#include "pn_vocab.h"

// ---- Vocabulary ---------------------------------------------------------------

static const pn_vocab_t *s_vocab = &PN_VOCAB_BUILTIN;

void pn_vocab_use(const pn_vocab_t *vocab)
{
    s_vocab = vocab ? vocab : &PN_VOCAB_BUILTIN;
}

// A part of s, ASCII letters in any case. Bytes of other UTF-8 characters
// compare as they are, and a lead byte never equals a continuation byte,
// so a word only matches whole characters.
static bool part_of(const char *s, const char *word)
{
    size_t n = strlen(word);
    if (!n) {
        return false;
    }
    for (; *s; s++) {
        if (strncasecmp(s, word, n) == 0) {
            return true;
        }
    }
    return false;
}

bool pn_names(const char *name, pn_role_t role)
{
    if (!name || !*name) {
        return false;
    }
    for (size_t i = 0; i < s_vocab->n_words; i++) {
        const pn_word_t *w = &s_vocab->words[i];
        if (w->role == role && (w->exact ? strcasecmp(name, w->word) == 0 : part_of(name, w->word))) {
            return true;
        }
    }
    return false;
}

// Whether a command name holds any word for what a command is.
static bool names_command(const char *name)
{
    for (int r = PN_W_FAN_SPEED; r <= PN_W_PM25_LEVEL; r++) {
        if (pn_names(name, (pn_role_t)r)) {
            return true;
        }
    }
    return false;
}

int pn_speed_rank(const char *name)
{
    if (!name || !*name) {
        return -1;
    }
    for (size_t i = 0; i < s_vocab->n_speeds; i++) {
        if (strcasecmp(name, s_vocab->speeds[i].word) == 0) {
            return s_vocab->speeds[i].rank;
        }
    }
    // A plain number ranks as itself.
    for (const char *p = name; *p; p++) {
        if (!isdigit((unsigned char)*p)) {
            return -1;
        }
    }
    return atoi(name);
}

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

void pn_local_id(const char *gwid, char out[PN_LOCAL_ID_LEN])
{
    char mac[13];
    if (pn_gwid_mac(gwid, mac)) {
        memcpy(out, mac, sizeof(mac));
        return;
    }
    // The GWID as the cloud spells it: its letters' case counts.
    uint64_t h = 0xcbf29ce484222325ull; // FNV-1a, 64 bits
    for (const unsigned char *p = (const unsigned char *)(gwid ? gwid : ""); *p; p++) {
        h ^= *p;
        h *= 0x100000001b3ull;
    }
    snprintf(out, PN_LOCAL_ID_LEN, "gw%016" PRIx64, h);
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

// Which of n steps the i-th of k kept steps is: the slowest, the fastest
// and evenly spaced ones between.
static int kept_step(int i, int k, int n)
{
    return k > 1 ? (int)((long)i * (n - 1) * 2 / (k - 1) + 1) / 2 : 0;
}

// The Min and Max of a range command, and the value its Auto row names, or
// -1. Air conditioners list the fan speed and the louvres as "rangeA": a
// range with such a row.
static bool range_of(const cJSON *command, int *lo, int *hi, int *auto_value)
{
    const char *type = str_of(command, "ParameterType");
    if (strcmp(type, "range") != 0 && strcmp(type, "rangeA") != 0) {
        return false;
    }
    *lo = *hi = -1000;
    *auto_value = -1;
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
            } else if (pn_names(pname, PN_W_AUTO)) {
                *auto_value = value;
            }
        }
    }
    return *lo > -1000 && *hi > -1000;
}

// A speed listed as a range: every whole step from Min, but at least 1
// (0 would be off, or automatic), to Max.
static bool fan_from_range(const cJSON *command, pn_fan_t *out)
{
    int lo, hi, auto_value;
    if (!range_of(command, &lo, &hi, &auto_value)) {
        return false;
    }
    lo = lo < 1 ? 1 : lo;
    if (hi < lo || hi - lo > 99 || code_of(command) == PN_NONE) {
        return false;
    }
    int n = hi - lo + 1;
    memset(out, 0, sizeof(*out));
    out->code = code_of(command);
    out->auto_value = (int16_t)auto_value;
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
        if (pn_names(name, PN_W_AUTO)) {
            auto_value = value;
        } else if (n < 16) {
            manual[n].value = value;
            manual[n].rank = pn_speed_rank(name);
            ranked = ranked && manual[n].rank >= 0;
            n++;
        }
    }
    if (!ranked) {
        // The value rules: 0 is automatic unless a name says otherwise,
        // and the values order the speeds.
        for (int i = 0; i < n; i++) {
            if (manual[i].value == 0 && auto_value < 0) {
                auto_value = 0;
                memmove(&manual[i], &manual[i + 1], (size_t)(n - i - 1) * sizeof(manual[0]));
                n--;
                i--;
            } else {
                manual[i].rank = manual[i].value;
            }
        }
    }
    if (n == 0) {
        return false;
    }
    // Stable insertion sort, slowest first.
    for (int i = 1; i < n; i++) {
        for (int j = i; j > 0 && manual[j - 1].rank > manual[j].rank; j--) {
            int v = manual[j].value, r = manual[j].rank;
            manual[j] = manual[j - 1];
            manual[j - 1].value = v;
            manual[j - 1].rank = r;
        }
    }
    out->code = code_of(command);
    out->auto_value = (int16_t)auto_value;
    out->ranked = ranked;
    out->n = (uint8_t)(n < PN_MAX_STEPS ? n : PN_MAX_STEPS);
    for (int i = 0; i < out->n; i++) {
        out->steps[i] = (int16_t)manual[kept_step(i, out->n, n)].value;
    }
    return out->code != PN_NONE;
}

// A climate louvre: it swings at the value named auto or swinging (else at
// 0), and the first other value is the fixed position written to stop
// swinging. A louvre without such a value only has positions: no swing.
// Listed as a range, it swings at the Auto row's value, and Min is the
// first position.
static void swing_from_command(const cJSON *command, pn_swing_t *out)
{
    out->code = PN_NONE;
    int lo, hi, range_auto;
    if (range_of(command, &lo, &hi, &range_auto)) {
        int first = lo == range_auto ? lo + 1 : lo;
        if (range_auto >= 0 && first >= 0 && first <= hi) {
            out->code = code_of(command);
            out->auto_value = (int16_t)range_auto;
            out->fixed_value = (int16_t)first;
        }
        return;
    }
    if (!is_enum(command)) {
        return;
    }
    int values[16];
    bool swings[16];
    int n = 0;
    bool named = false;
    const cJSON *pair;
    cJSON_ArrayForEach(pair, params_of(command))
    {
        char name[32];
        int value;
        if (n < 16 && param_at(pair, name, sizeof(name), &value)) {
            values[n] = value;
            swings[n] = pn_names(name, PN_W_AUTO) || pn_names(name, PN_W_SWINGING);
            named = named || swings[n];
            n++;
        }
    }
    int auto_value = -1, fixed = -1;
    for (int i = 0; i < n; i++) {
        bool sw = named ? swings[i] : values[i] == 0;
        if (sw && auto_value < 0) {
            auto_value = values[i];
        } else if (!sw && fixed < 0) {
            fixed = values[i];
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
            kinds[n] = pn_names(name, PN_W_OFF) ? 1 : pn_names(name, PN_W_ON) ? 2 : 0;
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

// Codes whose command names are kept even when the vocabulary doesn't know
// them, to name the parts Home and Home Assistant show separately: fan
// speeds (0x01 purifier, 0x02, 0x0E, 0x56), temperatures (0x04, 0x05,
// 0x21) and PM2.5 (0x37, 0x50, 0x53). Commands named for these parts are
// kept at any code.
static const uint8_t NAMED_CODES[] = {0x01, 0x02, 0x04, 0x05, 0x0E, 0x21, 0x37, 0x50, 0x53, 0x56};

static bool named_code(uint8_t code)
{
    for (size_t i = 0; i < sizeof(NAMED_CODES); i++) {
        if (NAMED_CODES[i] == code) {
            return true;
        }
    }
    return false;
}

static void keep_name(pn_model_acc_t *acc, uint8_t code, const char *name)
{
    for (int i = 0; i < acc->named_n; i++) {
        if (acc->named[i].code == code) {
            return;
        }
    }
    if (acc->named_n < PN_NAMED_MAX && *name) {
        acc->named[acc->named_n].code = code;
        pn_copy_utf8(acc->named[acc->named_n].name, name, KB_MODE_NAME_LEN);
        acc->named_n++;
    }
}

void pn_acc_init(pn_model_acc_t *acc)
{
    memset(acc, 0, sizeof(*acc));
    acc->type = -1;
    fan_none(&acc->fan01);
    fan_none(&acc->fan02);
    fan_none(&acc->fan0e);
    fan_none(&acc->fan56);
    fan_none(&acc->fanr);
    fan_none(&acc->fan_named);
    acc->vmode15.code = PN_NONE;
    acc->vmode_named[0].code = PN_NONE;
    acc->vmode_named[1].code = PN_NONE;
    acc->swv.code = PN_NONE;
    acc->swh.code = PN_NONE;
    acc->osc05.code = PN_NONE;
    acc->osc_h.code = PN_NONE;
    acc->osc_v.code = PN_NONE;
    acc->temp_in = PN_NONE;
    acc->temp_out = PN_NONE;
    acc->nanoe_named = PN_NONE;
    acc->pm25_named = PN_NONE;
    acc->buzzer_inverted = -1;
}

static bool bit_set(const uint32_t *bits, uint8_t code)
{
    return code < 128 && (bits[code >> 5] & (1u << (code & 31)));
}

static bool listed(const pn_model_acc_t *acc, uint8_t code)
{
    return bit_set(acc->listed, code);
}

// Listed as a reading, with nothing to choose from.
static bool reading(const pn_model_acc_t *acc, uint8_t code)
{
    return bit_set(acc->readings, code);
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
    bool out = pn_names(name, PN_W_OUTDOOR) ? true : pn_names(name, PN_W_INDOOR) ? false : code == 0x05;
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
    bool en = is_enum(command);
    bool rd = is_reading(command);
    if (rd) {
        acc->readings[code >> 5] |= 1u << (code & 31);
    }
    char name[64];
    trim_copy(name, sizeof(name), str_of(command, "CommandName"));
    bool speed_named = pn_names(name, PN_W_FAN_SPEED);
    bool temp_named = rd && pn_names(name, PN_W_TEMPERATURE);
    bool pm25_named = rd && pn_names(name, PN_W_PM25) && !pn_names(name, PN_W_PM25_LEVEL);
    bool timer = pn_names(name, PN_W_TIMER) || pn_names(str_of(command, "ParameterUnit"), PN_W_TIMER);
    if (names_command(name)) {
        acc->vocab_hits++;
    }
    if (named_code(code) || speed_named || temp_named || pm25_named) {
        keep_name(acc, code, name);
    }

    // By name.
    if (!acc->fan_named_ok && en && speed_named) {
        acc->fan_named_ok = pn_fan_from_command(command, &acc->fan_named);
    }
    if (!en && speed_named && !acc->fanr_named) {
        pn_fan_t f;
        if (fan_from_range(command, &f)) {
            acc->fanr = f;
            acc->fanr_ok = true;
            acc->fanr_named = true;
        }
    }
    if (en && pn_names(name, PN_W_MODE) && acc->vmode_named_n < 2) {
        enum_read(command, code, &acc->vmode_named[acc->vmode_named_n]);
        if (acc->vmode_named[acc->vmode_named_n].code != PN_NONE) {
            acc->vmode_named_n++;
        }
    }
    if ((code == 0x04 || code == 0x05) && temp_named) {
        temp_add(acc, code, name);
    }
    if (en && pn_names(name, PN_W_OSCILLATION)) {
        pn_swing_t *o = pn_names(name, PN_W_VERTICAL) ? &acc->osc_v : &acc->osc_h;
        if (o->code == PN_NONE) {
            osc_from_command(command, o);
        }
    }
    if (acc->nanoe_named == PN_NONE && en && pn_names(name, PN_W_NANOE)) {
        acc->nanoe_named = code;
    }
    if (acc->pm25_named == PN_NONE && pm25_named) {
        acc->pm25_named = code;
    }
    if (code == 0x18 && en) {
        const cJSON *pair;
        cJSON_ArrayForEach(pair, params_of(command))
        {
            char bname[24];
            int value;
            if (param_at(pair, bname, sizeof(bname), &value) && pn_names(bname, PN_W_ON)) {
                acc->buzzer_inverted = value == 0 ? 1 : 0;
                break;
            }
        }
    }

    // By code.
    if (code == 0x01 && en && !acc->fan01_ok) {
        acc->fan01_ok = pn_fan_from_command(command, &acc->fan01);
    }
    if (code == 0x02 && !acc->fan02_ok) {
        acc->fan02_ok = pn_fan_from_command(command, &acc->fan02);
    }
    if (code == 0x02 && !en && !acc->fanr_ok && !timer) {
        acc->fanr_ok = fan_from_range(command, &acc->fanr);
    }
    if (code == 0x0E && !acc->fan0e_ok) {
        acc->fan0e_ok = pn_fan_from_command(command, &acc->fan0e);
    }
    if (code == 0x56 && !acc->fan56_ok) {
        acc->fan56_ok = pn_fan_from_command(command, &acc->fan56);
    }
    if (code == 0x15 && en && acc->vmode15.code == PN_NONE) {
        enum_read(command, code, &acc->vmode15);
    }
    if (code == 0x05 && en && acc->osc05.code == PN_NONE) {
        osc_from_command(command, &acc->osc05);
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
    int lo, hi, range_auto;
    if (code == 0x03 && range_of(command, &lo, &hi, &range_auto)) {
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
    if (code == 0x0F || code == 0x11) {
        // By name, else as every known model and TaiSEIA have them: 0x0F
        // up and down, 0x11 left and right.
        bool vertical = pn_names(name, PN_W_VERTICAL)     ? true
                        : pn_names(name, PN_W_HORIZONTAL) ? false
                                                          : code == 0x0F;
        pn_swing_t *louvre = vertical ? &acc->swv : &acc->swh;
        if (louvre->code == PN_NONE) {
            swing_from_command(command, louvre);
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

// Models known to break the value rules, by ModelType. A speed enum whose
// names the vocabulary doesn't rank is ordered by its values, slowest
// first, as TaiSEIA's levels go; these models list one fastest first.
static const struct {
    const char *model_type;
    uint8_t fastest_first; // a fan speed code listed fastest first
} MODEL_RULES[] = {
    {"GXW", 0x0E}, // F-Y24GX dehumidifier: 1 fast, 2 normal, 3 quiet
};

static void apply_model_rules(const char *model_type, pn_profile_t *p)
{
    if (p->fan.ranked) {
        return; // the names gave the order
    }
    for (size_t i = 0; i < sizeof(MODEL_RULES) / sizeof(MODEL_RULES[0]); i++) {
        if (strcmp(model_type, MODEL_RULES[i].model_type) == 0 && p->fan.code == MODEL_RULES[i].fastest_first) {
            for (int a = 0, b = p->fan.n - 1; a < b; a++, b--) {
                int16_t t = p->fan.steps[a];
                p->fan.steps[a] = p->fan.steps[b];
                p->fan.steps[b] = t;
            }
        }
    }
}

// The command list's name for the command the profile uses at `code`.
static void copy_name(const pn_model_acc_t *acc, uint8_t code, char *dst)
{
    for (int i = 0; code != PN_NONE && i < acc->named_n; i++) {
        if (acc->named[i].code == code) {
            memcpy(dst, acc->named[i].name, KB_MODE_NAME_LEN);
            return;
        }
    }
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
    if (acc->vocab_hits) {
        // As the reference: only readings named for a temperature.
        p->indoor = acc->temp_in;
        p->outdoor = acc->temp_out;
    } else {
        p->indoor = reading(acc, 0x04) ? 0x04 : PN_NONE;
        p->outdoor = reading(acc, 0x05) ? 0x05 : PN_NONE;
    }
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
    p->nanoe = acc->nanoe_named != PN_NONE ? acc->nanoe_named : listed(acc, 0x06) ? 0x06 : PN_NONE;
}

void pn_profile_resolve(const pn_model_acc_t *acc, int type, pn_profile_t *p)
{
    if (!acc || !acc->any) {
        pn_profile_default(type, p);
        return;
    }
    profile_init(type, p);
    p->from_list = true;
    p->by_codes = acc->vocab_hits == 0;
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
        } else if (acc->fanr_ok && acc->fanr.code == 0x02) {
            p->fan = acc->fanr;
        }
        if (acc->sp_ok) {
            p->sp_min = acc->sp_min;
            p->sp_max = acc->sp_max;
        }
        p->swing_v = acc->swv;
        p->swing_h = acc->swh;
        p->nanoe = listed(acc, 0x08) ? 0x08 : acc->nanoe_named;
        p->powerful = listed(acc, 0x1A) ? 0x1A : PN_NONE;
        p->pm25 = reading(acc, 0x37) ? 0x37 : acc->pm25_named;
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
        // The buzzer is inverted when its value named "on" is 0; without
        // such a name, as the reference assumes for all.
        p->buzzer = 0x18;
        p->buzzer_inverted = acc->buzzer_inverted != 0;
        p->nanoe = 0x0D;
        p->pm25 = acc->pm25_named != PN_NONE ? acc->pm25_named : reading(acc, 0x53) ? 0x53 : PN_NONE;
        break;
    case PN_TYPE_AIR_PURIFIER:
        // Current models: fan 0x01, nanoe 0x07, PM2.5 0x50; earlier ones
        // 0x0E, 0x0D and 0x53, as in the reference. 0x0E comes first: an
        // earlier model may list something else, such as a mode, at 0x01.
        if (acc->fan_named_ok) {
            p->fan = acc->fan_named;
        } else if (acc->fan0e_ok) {
            p->fan = acc->fan0e;
        } else if (acc->fan01_ok) {
            p->fan = acc->fan01;
        } else {
            legacy_fan(&p->fan);
        }
        p->nanoe = acc->nanoe_named != PN_NONE ? acc->nanoe_named : listed(acc, 0x07) ? 0x07 : 0x0D;
        p->pm25 = acc->pm25_named != PN_NONE ? acc->pm25_named : reading(acc, 0x50) ? 0x50 : 0x53;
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
    apply_model_rules(acc->model_type, p);
    p->fan.ranked = false; // only for the model rules; not stored
    copy_name(acc, p->fan.code, p->name_fan);
    copy_name(acc, p->indoor, p->name_indoor);
    copy_name(acc, p->outdoor, p->name_outdoor);
    copy_name(acc, p->pm25, p->name_pm25);
}

// ---- Profiles in unit documents ---------------------------------------------------

static void add_code(cJSON *o, const char *key, uint8_t code)
{
    if (code != PN_NONE) {
        cJSON_AddNumberToObject(o, key, code);
    }
}

// Add a new item, freeing it when it isn't taken: the parent is NULL, or
// its key couldn't be copied (both only when memory runs out).
static void put(cJSON *parent, const char *key, cJSON *item)
{
    if (!cJSON_AddItemToObject(parent, key, item)) {
        cJSON_Delete(item);
    }
}

static void push(cJSON *array, cJSON *item)
{
    if (!cJSON_AddItemToArray(array, item)) {
        cJSON_Delete(item);
    }
}

static cJSON *int_array(const int16_t *v, int n)
{
    cJSON *a = cJSON_CreateArray();
    for (int i = 0; a && i < n; i++) {
        push(a, cJSON_CreateNumber(v[i]));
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
    if (p->by_codes) {
        cJSON_AddBoolToObject(o, "codes", true);
    }
    if (p->fan.code != PN_NONE) {
        cJSON *f = cJSON_AddObjectToObject(o, "fan");
        cJSON_AddNumberToObject(f, "c", p->fan.code);
        cJSON_AddNumberToObject(f, "a", p->fan.auto_value);
        put(f, "s", int_array(p->fan.steps, p->fan.n));
    }
    if (p->mode_code != PN_NONE) {
        cJSON *m = cJSON_AddObjectToObject(o, "mode");
        cJSON_AddNumberToObject(m, "c", p->mode_code);
        if (p->mode_n) {
            put(m, "v", int_array(p->mode_values, p->mode_n));
            cJSON *names = cJSON_AddArrayToObject(m, "n");
            for (int i = 0; i < p->mode_n; i++) {
                push(names, cJSON_CreateString(p->mode_names[i]));
            }
        }
    }
    if (p->type == PN_TYPE_CLIMATE) {
        cJSON_AddNumberToObject(o, "cmodes", p->climate_modes);
        cJSON *sp = cJSON_AddArrayToObject(o, "sp");
        push(sp, cJSON_CreateNumber(p->sp_min));
        push(sp, cJSON_CreateNumber(p->sp_max));
    }
    if (p->hum_code != PN_NONE && p->hum_n) {
        cJSON *h = cJSON_AddObjectToObject(o, "hum");
        cJSON_AddNumberToObject(h, "c", p->hum_code);
        put(h, "v", int_array(p->hum_values, p->hum_n));
        int16_t pct[PN_MAX_HUM];
        for (int i = 0; i < p->hum_n; i++) {
            pct[i] = p->hum_pct[i];
        }
        put(h, "p", int_array(pct, p->hum_n));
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
    // The command list's names, added in the same version: absent before.
    const char *const names[][2] = {
        {"fan", p->name_fan}, {"in", p->name_indoor}, {"out", p->name_outdoor}, {"pm25", p->name_pm25}};
    cJSON *n = NULL;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (names[i][1][0]) {
            if (!n) {
                n = cJSON_AddObjectToObject(o, "names");
            }
            cJSON_AddStringToObject(n, names[i][0], names[i][1]);
        }
    }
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
    p->by_codes = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(j, "codes"));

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
    const cJSON *n = cJSON_GetObjectItemCaseSensitive(j, "names");
    pn_copy_utf8(p->name_fan, str_of(n, "fan"), KB_MODE_NAME_LEN);
    pn_copy_utf8(p->name_indoor, str_of(n, "in"), KB_MODE_NAME_LEN);
    pn_copy_utf8(p->name_outdoor, str_of(n, "out"), KB_MODE_NAME_LEN);
    pn_copy_utf8(p->name_pm25, str_of(n, "pm25"), KB_MODE_NAME_LEN);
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
    put(o, "prof", pn_profile_to_json(&u->prof));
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
