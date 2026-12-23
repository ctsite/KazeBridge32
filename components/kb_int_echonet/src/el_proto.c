// SPDX-License-Identifier: GPL-3.0-or-later

#include "el_proto.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

// ---- Frames -------------------------------------------------------------------

#define HEAD 12

static uint32_t rd24(const uint8_t *p)
{
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}

static void wr24(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 16);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)v;
}

bool el_parse(const uint8_t *buf, size_t len, el_frame_t *f)
{
    memset(f, 0, sizeof(*f));
    if (len < HEAD || buf[0] != 0x10 || buf[1] != 0x81) {
        return false;
    }
    f->tid = (uint16_t)(buf[2] << 8 | buf[3]);
    f->from = rd24(buf + 4);
    f->to = rd24(buf + 7);
    f->esv = buf[10];
    f->count = buf[11];
    f->props = buf + HEAD;
    size_t pos = HEAD;
    for (int i = 0; i < f->count; i++) {
        if (pos + 2 > len || pos + 2 + buf[pos + 1] > len) {
            return false;
        }
        pos += 2u + buf[pos + 1];
    }
    f->props_len = pos - HEAD; // a second list (SetGet) or padding after it isn't read
    return true;
}

bool el_next(const el_frame_t *f, size_t *pos, el_prop_t *out)
{
    if (*pos + 2 > f->props_len) {
        return false;
    }
    const uint8_t *p = f->props + *pos;
    *out = (el_prop_t){.epc = p[0], .len = p[1], .data = p + 2};
    *pos += 2u + p[1];
    return true;
}

bool el_find(const el_frame_t *f, uint8_t epc, el_prop_t *out)
{
    size_t pos = 0;
    while (el_next(f, &pos, out)) {
        if (out->epc == epc) {
            return true;
        }
    }
    memset(out, 0, sizeof(*out));
    return false;
}

void el_begin(el_build_t *b, uint8_t *buf, size_t cap, uint16_t tid, uint32_t from, uint32_t to, uint8_t esv)
{
    *b = (el_build_t){.buf = buf, .cap = cap};
    if (cap < HEAD) {
        return;
    }
    buf[0] = 0x10;
    buf[1] = 0x81;
    buf[2] = (uint8_t)(tid >> 8);
    buf[3] = (uint8_t)tid;
    wr24(buf + 4, from);
    wr24(buf + 7, to);
    buf[10] = esv;
    buf[11] = 0;
    b->len = HEAD;
}

void el_add(el_build_t *b, uint8_t epc, const uint8_t *data, uint8_t len)
{
    if (!b->len || b->len + 2 + len > b->cap || b->buf[11] == 0xFF) {
        b->len = 0;
        return;
    }
    b->buf[b->len++] = epc;
    b->buf[b->len++] = len;
    if (len) {
        memcpy(b->buf + b->len, data, len);
        b->len += len;
    }
    b->buf[11]++;
}

// ---- Property maps ---------------------------------------------------------------

static void map_set(el_map_t *map, uint8_t epc)
{
    if (epc >= 0x80) {
        map->bits[(epc - 0x80) / 8] |= (uint8_t)(1u << (epc & 7));
    }
}

bool el_map_has(const el_map_t *map, uint8_t epc)
{
    return epc >= 0x80 && (map->bits[(epc - 0x80) / 8] >> (epc & 7) & 1);
}

// Up to 15 properties come as a list, more as a table: byte n is for the
// codes ending in n, its bit b for those starting with 8 + b.
bool el_map_read(const uint8_t *data, size_t len, el_map_t *map)
{
    memset(map, 0, sizeof(*map));
    if (len < 1) {
        return false;
    }
    if (data[0] < 16) {
        if (len < 1u + data[0]) {
            return false;
        }
        for (int i = 0; i < data[0]; i++) {
            map_set(map, data[1 + i]);
        }
        return true;
    }
    if (len < 17) {
        return false;
    }
    for (int low = 0; low < 16; low++) {
        for (int b = 0; b < 8; b++) {
            if (data[1 + low] >> b & 1) {
                map_set(map, (uint8_t)(0x80 + b * 16 + low));
            }
        }
    }
    return true;
}

// ---- Nodes ------------------------------------------------------------------------

bool el_node_id_ok(const uint8_t *id, size_t len)
{
    // FE, the maker's code, then 13 bytes of the maker's own. All the same
    // byte in those tells no node from another. 00 at the start is a number
    // never set, and older versions of the specification had other forms,
    // one of them drawn at random.
    if (len != EL_NODE_ID_LEN || id[0] != 0xFE) {
        return false;
    }
    for (int i = 5; i < EL_NODE_ID_LEN; i++) {
        if (id[i] != id[4]) {
            return true;
        }
    }
    return false;
}

bool el_local_id(const uint8_t *node_id, size_t node_len, const uint8_t mac[6], uint32_t obj, char out[EL_LOCAL_ID_LEN])
{
    char *p = out;
    if (el_node_id_ok(node_id, node_len)) {
        uint64_t h = 0xcbf29ce484222325ull; // FNV-1a, 64 bits
        for (int i = 0; i < EL_NODE_ID_LEN; i++) {
            h = (h ^ node_id[i]) * 0x100000001b3ull;
        }
        p += snprintf(p, 17, "%016" PRIx64, h);
    } else if (mac) {
        *p++ = 'm';
        for (int i = 0; i < 6; i++) {
            p += snprintf(p, 3, "%02x", mac[i]);
        }
    } else {
        out[0] = '\0';
        return false;
    }
    snprintf(p, 6, "-%04x", (unsigned)(obj & 0xFFFF));
    return true;
}

int el_air_objects(const el_prop_t *p, uint32_t *out, int cap)
{
    int n = 0;
    for (int i = 0; p->len && i < p->data[0] && 1 + 3 * (i + 1) <= p->len && n < cap; i++) {
        uint32_t obj = rd24(p->data + 1 + 3 * i);
        uint16_t cls = EL_CLASS(obj);
        if (cls == EL_CLASS_AC || cls == EL_CLASS_VENT || cls == EL_CLASS_AC_VENT || cls == EL_CLASS_PURIFIER) {
            out[n++] = obj;
        }
    }
    return n;
}

// Makers of home air conditioners, by the codes the ECHONET Consortium
// gives them.
static const struct {
    uint32_t code;
    const char *name;
} MAKERS[] = {
    {0x000001, "Hitachi"},
    {0x000005, "Sharp"},
    {0x000006, "Mitsubishi Electric"},
    {0x000008, "Daikin"},
    {EL_MAKER_PANASONIC, "Panasonic"},
    {0x000016, "Toshiba"},
    {0x000017, "Toshiba"},            // Toshiba Carrier
    {0x000067, "Corona"},
    {0x000069, "Toshiba"},            // Toshiba Lifestyle
    {0x00008A, "Fujitsu General"},
};

const char *el_maker(uint32_t code)
{
    for (size_t i = 0; i < sizeof(MAKERS) / sizeof(MAKERS[0]); i++) {
        if (MAKERS[i].code == code) {
            return MAKERS[i].name;
        }
    }
    return "";
}

uint32_t el_maker_code(const el_prop_t *p)
{
    return p->len == 3 ? rd24(p->data) : 0;
}

void el_text(const el_prop_t *p, char *out, size_t n)
{
    size_t w = 0;
    int zeros = 0, longest = 0;
    bool other = false;
    for (int i = 0; i < p->len && p->data[i]; i++) {
        char c = (char)p->data[i];
        if (c < 0x20 || c > 0x7E) {
            out[0] = '\0';
            return;
        }
        if (c == ' ' && !w) {
            continue;
        }
        zeros = c == '0' ? zeros + 1 : 0;
        longest = zeros > longest ? zeros : longest;
        other |= (c >= '1' && c <= '9');
        if (w + 1 < n) {
            out[w++] = c;
        }
    }
    while (w && out[w - 1] == ' ') {
        w--;
    }
    // "CS-0000OOOO": zeros where the model's number would be.
    out[!other && longest >= 3 ? 0 : w] = '\0';
}

// ---- Home air conditioner -----------------------------------------------------------

enum {
    EPC_POWER = 0x80,
    EPC_WATTS = 0x84,
    EPC_ENERGY = 0x85,
    EPC_SAVING = 0x8F,
    EPC_FAN = 0xA0,
    EPC_DIR = 0xA1,
    EPC_SWING = 0xA3,
    EPC_VPOS = 0xA4,
    EPC_HPOS = 0xA5,
    EPC_MODE = 0xB0,
    EPC_SPEED = 0xB2,
    EPC_TARGET = 0xB3,
    EPC_HUMIDITY = 0xBA,
    EPC_ROOM = 0xBB,
    EPC_OUTDOOR = 0xBE,
};

#define POWER_ON 0x30
#define POWER_OFF 0x31
#define MODE_AUTO 0x41                // then cool, heat, dry, fan; 0x40 is "other"
#define FAN_AUTO 0x41
#define FAN_FIRST 0x31
#define FAN_LAST 0x38
#define DIR_BOTH 0x41
#define DIR_NONE 0x42
#define DIR_V 0x43
#define DIR_H 0x44
#define SWING_NONE 0x31
#define SWING_V 0x41
#define SWING_H 0x42
#define SWING_BOTH 0x43
#define VPOS_MIDDLE 0x43
#define SAVING_ON 0x41
#define SAVING_OFF 0x42
#define SPEED_NORMAL 0x41
#define SPEED_HIGH 0x42
#define SPEED_SILENT 0x43
#define NO_TARGET 0xFD
#define NO_HUMIDITY 0xFD
#define NO_TEMP 0x7E                  // and 7F, 80: over and under the range
#define ENERGY_MAX 999999999u

static const kb_mode_t MODES[] = {KB_MODE_AUTO, KB_MODE_COOL, KB_MODE_HEAT, KB_MODE_DRY, KB_MODE_FAN};

int el_ac_poll_list(const el_map_t *get, uint8_t *out)
{
    static const uint8_t ALL[EL_AC_POLL_MAX] = {EPC_POWER, EPC_MODE,     EPC_TARGET, EPC_FAN,     EPC_DIR,
                                                EPC_SWING, EPC_VPOS,     EPC_SAVING, EPC_SPEED,   EPC_ROOM,
                                                EPC_HUMIDITY, EPC_OUTDOOR, EPC_WATTS, EPC_ENERGY};
    int n = 0;
    for (int i = 0; i < EL_AC_POLL_MAX; i++) {
        if (el_map_has(get, ALL[i])) {
            out[n++] = ALL[i];
        }
    }
    return n;
}

void el_ac_init(el_ac_t *ac)
{
    memset(ac, 0, sizeof(*ac));
    ac->target = ac->room = ac->outdoor = ac->humidity = ac->power_w = NAN;
    ac->energy_wh = NAN;
}

static float temp(uint8_t raw)
{
    return raw >= NO_TEMP && raw <= 0x80 ? NAN : (float)(int8_t)raw;
}

void el_ac_apply(el_ac_t *ac, const el_set_t *s)
{
    switch (s->epc) {
    case EPC_POWER:
        ac->have_power |= s->value == POWER_ON || s->value == POWER_OFF;
        ac->power = s->value == POWER_ON;
        break;
    case EPC_MODE:
        ac->mode = s->value;
        break;
    case EPC_TARGET:
        ac->target = s->value <= 50 ? s->value : NAN;
        break;
    case EPC_FAN:
        ac->fan = s->value;
        break;
    case EPC_DIR:
        ac->dir = s->value;
        break;
    case EPC_SWING:
        ac->swing = s->value;
        break;
    case EPC_VPOS:
        ac->vpos = s->value;
        break;
    case EPC_SAVING:
        ac->saving = s->value;
        break;
    case EPC_SPEED:
        ac->speed = s->value;
        break;
    case EPC_ROOM:
        ac->room = temp(s->value);
        break;
    case EPC_OUTDOOR:
        ac->outdoor = temp(s->value);
        break;
    case EPC_HUMIDITY:
        ac->humidity = s->value <= 100 ? s->value : NAN;
        break;
    default:
        break;
    }
}

void el_ac_take(el_ac_t *ac, const el_frame_t *f)
{
    size_t pos = 0;
    el_prop_t p;
    while (el_next(f, &pos, &p)) {
        if (p.len == 1) {
            el_ac_apply(ac, &(el_set_t){.epc = p.epc, .value = p.data[0]});
        } else if (p.epc == EPC_WATTS && p.len == 2) {
            unsigned w = (unsigned)p.data[0] << 8 | p.data[1];
            ac->power_w = w <= 0xFFFD ? (float)w : NAN;
        } else if (p.epc == EPC_ENERGY && p.len == 4) {
            uint32_t wh = (uint32_t)p.data[0] << 24 | rd24(p.data + 1);
            ac->energy_wh = wh <= ENERGY_MAX ? (double)wh : NAN;
        }
    }
}

// The class has eight fan speeds, and nothing says which of them a unit
// has. Panasonic's remote controls have silent and four; for others all
// eight are offered.
typedef struct {
    uint8_t quiet;                    // 0 = none
    uint8_t n;
    uint8_t raw[8];
} fans_t;

static const fans_t FANS_PANASONIC = {0x31, 4, {0x32, 0x33, 0x34, 0x36}};
static const fans_t FANS_ALL = {0, 8, {0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38}};

static const fans_t *fans_of(uint32_t maker)
{
    return maker == EL_MAKER_PANASONIC ? &FANS_PANASONIC : &FANS_ALL;
}

static uint8_t fan_to_kb(const fans_t *t, uint8_t raw)
{
    if (raw < FAN_FIRST || raw > FAN_LAST) {
        return KB_FAN_AUTO;
    }
    if (raw == t->quiet) {
        return KB_FAN_QUIET;
    }
    int level = 1;
    for (int i = 0; i < t->n; i++) {
        if (t->raw[i] <= raw) {
            level = i + 1;
        }
    }
    return KB_FAN_LEVEL(level);
}

static void range(const el_ac_t *ac, float *lo, float *hi)
{
    // What home units take. One that is set beyond it takes that too.
    *lo = isnan(ac->target) ? 16 : fminf(16, ac->target);
    *hi = isnan(ac->target) ? 30 : fmaxf(30, ac->target);
}

static bool swings_v(const el_ac_t *ac)
{
    return ac->swing == SWING_V || ac->swing == SWING_BOTH || ac->dir == DIR_V || ac->dir == DIR_BOTH;
}

static bool swings_h(const el_ac_t *ac)
{
    return ac->swing == SWING_H || ac->swing == SWING_BOTH || ac->dir == DIR_H || ac->dir == DIR_BOTH;
}

static int mode_of(uint8_t raw)
{
    return raw >= MODE_AUTO && raw < MODE_AUTO + KB_MODE_COUNT ? (int)MODES[raw - MODE_AUTO] : -1;
}

static uint8_t mode_raw(uint8_t mode)
{
    for (uint8_t i = 0; i < KB_MODE_COUNT; i++) {
        if (MODES[i] == (kb_mode_t)mode) {
            return (uint8_t)(MODE_AUTO + i);
        }
    }
    return 0;
}

void el_ac_to_kb(const el_ac_t *ac, const el_map_t *get, const el_map_t *set, uint32_t maker, kb_state_t *state,
                 kb_caps_t *caps)
{
    state->power = ac->power;
    int mode = mode_of(ac->mode);
    if (mode >= 0) {
        state->mode = (uint8_t)mode; // "other" (a mode of the maker's own) keeps the last one
    }
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (m == KB_MODE_FAN) {
            state->setpoint[m] = NAN;
        } else if (!isnan(ac->target) || m == state->mode) {
            state->setpoint[m] = ac->target; // one target for every mode
        }
    }
    const fans_t *fans = fans_of(maker);
    state->fan = ac->speed == SPEED_SILENT ? KB_FAN_QUIET : fan_to_kb(fans, ac->fan);
    state->swing_v = swings_v(ac);
    state->swing_h = swings_h(ac);
    state->room_temp = ac->room;
    state->outdoor_temp = ac->outdoor;
    state->humidity = ac->humidity;
    state->power_w = ac->power_w;
    state->features = (ac->saving == SAVING_ON ? KB_FEAT_ECONO : 0) | (ac->speed == SPEED_HIGH ? KB_FEAT_POWERFUL : 0);

    bool speed = el_map_has(set, EPC_SPEED);
    bool vanes = el_map_has(set, EPC_SWING) || el_map_has(set, EPC_DIR);
    caps->modes = 0;
    if (el_map_has(set, EPC_MODE)) {
        for (int i = 0; i < KB_MODE_COUNT; i++) {
            caps->modes |= KB_MODE_BIT(MODES[i]);
        }
    } else {
        caps->modes = KB_MODE_BIT(state->mode);
    }
    range(ac, &caps->setpoint_min, &caps->setpoint_max);
    caps->setpoint_step = 1;
    caps->fan_control = caps->fan_auto = el_map_has(set, EPC_FAN);
    caps->fan_levels = caps->fan_control ? fans->n : 0;
    caps->fan_quiet = speed || (caps->fan_control && fans->quiet);
    caps->swing_v = vanes;
    caps->swing_h = vanes && el_map_has(set, EPC_HPOS);
    caps->room_temp = el_map_has(get, EPC_ROOM);
    caps->outdoor_temp = el_map_has(get, EPC_OUTDOOR);
    caps->humidity = el_map_has(get, EPC_HUMIDITY);
    caps->power_meter = el_map_has(get, EPC_WATTS);
    caps->energy = el_map_has(get, EPC_ENERGY);
    caps->features = (el_map_has(set, EPC_SAVING) ? KB_FEAT_ECONO : 0) | (speed ? KB_FEAT_POWERFUL : 0);
}

typedef struct {
    const el_map_t *set;
    el_set_t *out;
    int n;
} sets_t;

static void put(sets_t *s, uint8_t epc, uint8_t value)
{
    if (el_map_has(s->set, epc) && s->n < EL_AC_SET_MAX) {
        s->out[s->n++] = (el_set_t){.epc = epc, .value = value};
    }
}

int el_ac_sets(const el_ac_t *cur, const el_map_t *set, uint32_t maker, uint8_t vpos, const kb_change_t *chg,
               el_set_t out[EL_AC_SET_MAX])
{
    sets_t s = {.set = set, .out = out};
    if ((chg->mask & KB_CHG_POWER) && chg->power) {
        put(&s, EPC_POWER, POWER_ON);
    }
    int mode = mode_of(cur->mode);
    if ((chg->mask & KB_CHG_MODE) && mode_raw(chg->mode)) {
        mode = chg->mode;
        put(&s, EPC_MODE, mode_raw(chg->mode));
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint) && mode != KB_MODE_FAN &&
        (chg->setpoint_mode < 0 || chg->setpoint_mode == mode || mode == KB_MODE_AUTO)) {
        float lo, hi;
        range(cur, &lo, &hi);
        put(&s, EPC_TARGET, (uint8_t)lroundf(fminf(fmaxf(chg->setpoint, lo), hi)));
    }
    uint8_t speed = cur->speed;
    if (chg->mask & KB_CHG_FAN) {
        const fans_t *fans = fans_of(maker);
        if (chg->fan == KB_FAN_AUTO) {
            put(&s, EPC_FAN, FAN_AUTO);
        } else if (chg->fan == KB_FAN_QUIET && fans->quiet) {
            put(&s, EPC_FAN, fans->quiet);
        } else if (chg->fan >= KB_FAN_L1 && chg->fan < KB_FAN_L1 + fans->n) {
            put(&s, EPC_FAN, fans->raw[chg->fan - KB_FAN_L1]);
        }
        if (chg->fan == KB_FAN_QUIET && !fans->quiet) {
            speed = SPEED_SILENT;
        } else if (speed == SPEED_SILENT) {
            speed = SPEED_NORMAL;
        }
    }
    if (chg->mask & KB_CHG_FEATURES) {
        if (chg->feature_mask & KB_FEAT_ECONO) {
            put(&s, EPC_SAVING, chg->feature_values & KB_FEAT_ECONO ? SAVING_ON : SAVING_OFF);
        }
        if (chg->feature_mask & KB_FEAT_POWERFUL) {
            if (chg->feature_values & KB_FEAT_POWERFUL) {
                speed = SPEED_HIGH;
            } else if (speed == SPEED_HIGH) {
                speed = SPEED_NORMAL;
            }
        }
    }
    if (speed != cur->speed) {
        put(&s, EPC_SPEED, speed);
    }
    if (chg->mask & (KB_CHG_SWING_V | KB_CHG_SWING_H)) {
        bool v = chg->mask & KB_CHG_SWING_V ? chg->swing_v : swings_v(cur);
        bool h = chg->mask & KB_CHG_SWING_H ? chg->swing_h : swings_h(cur);
        if (el_map_has(set, EPC_SWING)) {
            put(&s, EPC_SWING, v && h ? SWING_BOTH : v ? SWING_V : h ? SWING_H : SWING_NONE);
        } else {
            put(&s, EPC_DIR, v && h ? DIR_BOTH : v ? DIR_V : h ? DIR_H : DIR_NONE);
            if (!v && (chg->mask & KB_CHG_SWING_V)) {
                // Fixed louvres take their position with it.
                put(&s, EPC_VPOS, vpos ? vpos : VPOS_MIDDLE);
            }
        }
    }
    if ((chg->mask & KB_CHG_POWER) && !chg->power) {
        put(&s, EPC_POWER, POWER_OFF);
    }
    return s.n;
}
