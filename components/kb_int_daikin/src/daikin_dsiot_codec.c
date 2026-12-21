// SPDX-License-Identifier: GPL-3.0-or-later
//
// dsiot codec: requests, reply reading, value decoding and writes.

#include "daikin_dsiot_codec.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char DSIOT_REQ_PROBE[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge.adp_i?filter=pv\"}]}";
const char DSIOT_REQ_IDENT[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge.adp_i?filter=pv\"},"
                               "{\"op\":2,\"to\":\"/dsiot/edge.adp_d?filter=pv\"}]}";
const char DSIOT_REQ_INFO[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge.adp_i?filter=pv\"},"
                              "{\"op\":2,\"to\":\"/dsiot/edge.adp_d?filter=pv\"},"
                              "{\"op\":2,\"to\":\"/dsiot/edge.dev_i?filter=pv\"}]}";
const char DSIOT_REQ_STATUS[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge/adr_0100.dgc_status?filter=pv\"},"
                                "{\"op\":2,\"to\":\"/dsiot/edge/adr_0200.dgc_status?filter=pv\"}]}";
const char DSIOT_REQ_MD_INDOOR[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge/adr_0100.dgc_status\"}]}";
const char DSIOT_REQ_MD_OUTDOOR[] = "{\"requests\":[{\"op\":2,\"to\":\"/dsiot/edge/adr_0200.dgc_status\"}]}";
// The narrow paths answer in about 500 bytes; i_power alone answers 4041.
const char DSIOT_REQ_HISTORY[] = "{\"requests\":[{\"op\":2,\"to\":\"" DSIOT_FR_WEEK "?filter=pv\"},"
                                 "{\"op\":2,\"to\":\"" DSIOT_FR_YEAR "?filter=pv\"}]}";

typedef struct {
    uint8_t outdoor;
    const char *group;
    const char *pn;
} prop_def_t;

static const prop_def_t PROPS[DP_COUNT] = {
    [DP_POWER] = {0, "e_A002", "p_01"},
    [DP_OPERATE] = {0, "e_3003", "p_2D"},
    [DP_MODE] = {0, "e_3001", "p_01"},
    [DP_SP_COOL] = {0, "e_3001", "p_02"},
    [DP_SP_HEAT] = {0, "e_3001", "p_03"},
    [DP_SP_AUTO] = {0, "e_3001", "p_1D"},
    [DP_COOL_X1] = {0, "e_3001", "p_0B"},
    [DP_COOL_X2] = {0, "e_3001", "p_0C"},
    [DP_FAN_COOL] = {0, "e_3001", "p_09"},
    [DP_FAN_HEAT] = {0, "e_3001", "p_0A"},
    [DP_FAN_AUTO] = {0, "e_3001", "p_26"},
    [DP_FAN_DRY] = {0, "e_3001", "p_27"},
    [DP_FAN_FAN] = {0, "e_3001", "p_28"},
    [DP_SWV_COOL] = {0, "e_3001", "p_05"},
    [DP_SWH_COOL] = {0, "e_3001", "p_06"},
    [DP_SWV_HEAT] = {0, "e_3001", "p_07"},
    [DP_SWH_HEAT] = {0, "e_3001", "p_08"},
    [DP_SWV_AUTO] = {0, "e_3001", "p_20"},
    [DP_SWH_AUTO] = {0, "e_3001", "p_21"},
    [DP_SWV_DRY] = {0, "e_3001", "p_22"},
    [DP_SWH_DRY] = {0, "e_3001", "p_23"},
    [DP_SWV_FAN] = {0, "e_3001", "p_24"},
    [DP_SWH_FAN] = {0, "e_3001", "p_25"},
    [DP_ECONO] = {0, "e_3003", "p_24"},
    [DP_COMFORT] = {0, "e_3003", "p_1D"},
    [DP_ROOM] = {0, "e_A00B", "p_01"},
    [DP_HUMIDITY] = {0, "e_A00B", "p_02"},
    [DP_MODEL] = {0, "e_A001", "p_01"},
    [DP_OUTDOOR] = {1, "e_A00D", "p_01"},
    [DP_COMP_FLAG] = {1, "e_2006", "p_01"},
    [DP_COMP_HZ] = {1, "e_2006", "p_04"},
    [DP_POWER_METER] = {1, "e_A005", "p_01"},
    [DP_ENERGY_METER] = {1, "e_A005", "p_05"},
};

static const char *const ROOT[2] = {"e_1002", "e_1003"};
static const char *const FR[2] = {DSIOT_FR_INDOOR, DSIOT_FR_OUTDOOR};

// Mode codes (first byte of p_01): 0 fan, 1 heat, 2 cool, 3 auto, 5 dry.
static const int MODE_CODE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = 3, [KB_MODE_COOL] = 2, [KB_MODE_HEAT] = 1, [KB_MODE_DRY] = 5, [KB_MODE_FAN] = 0,
};

static const int SP_PROP[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = DP_SP_AUTO, [KB_MODE_COOL] = DP_SP_COOL, [KB_MODE_HEAT] = DP_SP_HEAT,
    [KB_MODE_DRY] = -1, [KB_MODE_FAN] = -1,
};

static const int FAN_PROP[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = DP_FAN_AUTO, [KB_MODE_COOL] = DP_FAN_COOL, [KB_MODE_HEAT] = DP_FAN_HEAT,
    [KB_MODE_DRY] = DP_FAN_DRY, [KB_MODE_FAN] = DP_FAN_FAN,
};

static const int SWV_PROP[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = DP_SWV_AUTO, [KB_MODE_COOL] = DP_SWV_COOL, [KB_MODE_HEAT] = DP_SWV_HEAT,
    [KB_MODE_DRY] = DP_SWV_DRY, [KB_MODE_FAN] = DP_SWV_FAN,
};

static const int SWH_PROP[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = DP_SWH_AUTO, [KB_MODE_COOL] = DP_SWH_COOL, [KB_MODE_HEAT] = DP_SWH_HEAT,
    [KB_MODE_DRY] = DP_SWH_DRY, [KB_MODE_FAN] = DP_SWH_FAN,
};

// The setpoint metadata slots: cool, heat, auto.
static const int SP_SLOT_PROP[3] = {DP_SP_COOL, DP_SP_HEAT, DP_SP_AUTO};
static const int SP_SLOT_MODE[3] = {KB_MODE_COOL, KB_MODE_HEAT, KB_MODE_AUTO};

#define SWING_CODE 0x0F
#define SWING_BIT(prop) (1u << ((prop) - DP_SWV_COOL))

void dsiot_status_init(dsiot_status_t *st)
{
    memset(st, 0, sizeof(*st));
}

void dsiot_info_init(dsiot_info_t *info)
{
    memset(info, 0, sizeof(*info));
    info->en_ipower = -1;
    info->is_multi = -1;
    info->n_inu = -1;
}

void dsiot_md_init(dsiot_md_t *md)
{
    memset(md, 0, sizeof(*md));
    md->power_step = 1.0f;
    md->energy_max = 0xFFFFFE;
}

// ---- Reading the tree ---------------------------------------------------------------

bool dsiot_response(dj_t root, const char *fr, dj_t *resp)
{
    dj_t arr;
    if (!dj_get(root, "responses", &arr)) {
        return false;
    }
    dj_t it = {0};
    while (dj_next(arr, &it)) {
        dj_t v;
        if (dj_get(it, "fr", &v) && dj_str_eq(v, fr)) {
            *resp = it;
            return true;
        }
    }
    return false;
}

int dsiot_rsc(dj_t root, const char *fr)
{
    dj_t resp, v;
    long rsc;
    if (dsiot_response(root, fr, &resp) && dj_get(resp, "rsc", &v) && dj_long(v, &rsc)) {
        return (int)rsc;
    }
    return -1;
}

bool dsiot_node(dj_t resp, const char *path, dj_t *node)
{
    dj_t pc, level;
    if (!dj_get(resp, "pc", &pc) || !dj_get(pc, "pch", &level)) {
        return false;
    }
    const char *seg = path;
    for (;;) {
        const char *slash = strchr(seg, '/');
        size_t len = slash ? (size_t)(slash - seg) : strlen(seg);
        char name[24];
        if (len == 0 || len >= sizeof(name)) {
            return false;
        }
        memcpy(name, seg, len);
        name[len] = '\0';
        dj_t it = {0};
        bool found = false;
        while (dj_next(level, &it)) {
            dj_t pn;
            if (dj_is_obj(it) && dj_get(it, "pn", &pn) && dj_str_eq(pn, name)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        if (!slash) {
            dj_t pv;
            if (!dj_get(it, "pv", &pv)) {
                return false;
            }
            *node = it;
            return true;
        }
        if (!dj_get(it, "pch", &level)) {
            return false;
        }
        seg = slash + 1;
    }
}

static bool prop_node(dj_t resp, int prop, dj_t *node)
{
    char path[40];
    snprintf(path, sizeof(path), "%s/%s/%s", ROOT[PROPS[prop].outdoor], PROPS[prop].group, PROPS[prop].pn);
    return dsiot_node(resp, path, node);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int hexbyte(const char *s)
{
    int h = hexval(s[0]);
    int l = h >= 0 ? hexval(s[1]) : -1;
    return l >= 0 ? (h << 4) | l : -1;
}

static bool all_hex(const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (hexval(s[i]) < 0) {
            return false;
        }
    }
    return true;
}

// "4654584D20" -> "FTXM", padding spaces and NULs trimmed.
static void decode_ascii(const char *hex, char *out, size_t cap)
{
    size_t len = strlen(hex);
    size_t n = 0;
    out[0] = '\0';
    if (len % 2 || !all_hex(hex, len)) {
        return;
    }
    for (size_t i = 0; i < len && n + 1 < cap; i += 2) {
        int b = hexbyte(hex + i);
        if (n == 0 && (b == 0 || b == ' ')) {
            continue;
        }
        if (b == 0) {
            break;
        }
        out[n++] = (b >= 0x20 && b < 0x7F) ? (char)b : '?';
    }
    while (n > 0 && out[n - 1] == ' ') {
        n--;
    }
    out[n] = '\0';
}

bool dsiot_parse_status(const char *json, size_t len, dsiot_status_t *st)
{
    dj_t root;
    if (!dj_root(json, len, &root)) {
        return false;
    }
    bool any = false;
    for (int r = 0; r < 2; r++) {
        dj_t resp, pc;
        if (!dsiot_response(root, FR[r], &resp) || !dj_get(resp, "pc", &pc)) {
            continue;
        }
        any = true;
        if (r == 0) {
            st->indoor = true;
            st->model[0] = '\0';
        } else {
            st->outdoor = true;
        }
        for (int p = 0; p < DP_COUNT; p++) {
            if (PROPS[p].outdoor != r) {
                continue;
            }
            st->have &= ~(1ull << p);
            st->pv[p][0] = '\0';
            dj_t node, pv;
            if (!prop_node(resp, p, &node) || !dj_get(node, "pv", &pv)) {
                continue;
            }
            if (p == DP_MODEL) {
                char hex[80];
                size_t n = dj_str(pv, hex, sizeof(hex));
                if (n != (size_t)-1 && n < sizeof(hex)) {
                    decode_ascii(hex, st->model, sizeof(st->model));
                }
                if (st->model[0]) {
                    st->have |= 1ull << p;
                }
                continue;
            }
            size_t n = dj_str(pv, st->pv[p], DSIOT_PV_LEN);
            if (n == (size_t)-1 || n >= DSIOT_PV_LEN) {
                st->pv[p][0] = '\0';
                continue;
            }
            st->have |= 1ull << p;
        }
    }
    return any;
}

static bool get_str(dj_t resp, const char *path, char *out, size_t cap)
{
    dj_t node, pv;
    if (!dsiot_node(resp, path, &node) || !dj_get(node, "pv", &pv)) {
        return false;
    }
    return dj_str(pv, out, cap) != (size_t)-1;
}

static bool get_int(dj_t resp, const char *path, int *out)
{
    dj_t node, pv;
    long v;
    if (!dsiot_node(resp, path, &node) || !dj_get(node, "pv", &pv) || !dj_long(pv, &v)) {
        return false;
    }
    *out = (int)v;
    return true;
}

bool dsiot_parse_info(const char *json, size_t len, dsiot_info_t *info)
{
    dj_t root, resp;
    if (!dj_root(json, len, &root)) {
        return false;
    }
    bool any = false;
    if (dsiot_response(root, DSIOT_FR_ADP_I, &resp)) {
        char mac[24];
        if (get_str(resp, "mac", mac, sizeof(mac))) {
            // 12 hex digits, lower case, separators dropped.
            int n = 0;
            bool bad = false;
            for (const char *p = mac; *p; p++) {
                if (*p == ':' || *p == '-') {
                    continue;
                }
                if (hexval(*p) < 0 || n >= 12) {
                    bad = true;
                    break;
                }
                info->mac[n++] = (char)((*p >= 'A' && *p <= 'F') ? *p - 'A' + 'a' : *p);
            }
            info->mac[bad || n != 12 ? 0 : 12] = '\0';
            info->ok = !bad && n == 12;
        }
        get_str(resp, "ver", info->ver, sizeof(info->ver));
        get_str(resp, "enlv", info->enlv, sizeof(info->enlv));
        get_int(resp, "func/en_ipower", &info->en_ipower);
        any = true;
    }
    if (dsiot_response(root, DSIOT_FR_ADP_D, &resp)) {
        get_str(resp, "name", info->name, sizeof(info->name));
        info->tmdf_known = get_int(resp, "timz/tmdf", &info->tmdf) && info->tmdf >= -720 && info->tmdf <= 840;
        any = true;
    }
    if (dsiot_response(root, DSIOT_FR_DEV_I, &resp)) {
        get_str(resp, "type", info->type, sizeof(info->type));
        get_int(resp, "is_multi", &info->is_multi);
        get_int(resp, "n_inu", &info->n_inu);
        any = true;
    }
    return any;
}

static bool md_str(dj_t node, const char *key, char *out, size_t cap)
{
    dj_t md, v;
    if (!dj_get(node, "md", &md) || !dj_get(md, key, &v)) {
        return false;
    }
    size_t n = dj_str(v, out, cap);
    return n != (size_t)-1 && n < cap;
}

bool dsiot_parse_md(const char *json, size_t len, dsiot_md_t *md)
{
    dj_t root, resp, pc, node;
    if (!dj_root(json, len, &root)) {
        return false;
    }
    bool any = false;
    if (dsiot_response(root, DSIOT_FR_INDOOR, &resp) && dj_get(resp, "pc", &pc)) {
        any = true;
        md->indoor = true;
        char mx[24], mi[24];
        md->mode_mask_known = false;
        if (prop_node(resp, DP_MODE, &node) && md_str(node, "mx", mx, sizeof(mx)) && strlen(mx) == 4 &&
            all_hex(mx, 4)) {
            // Little-endian: "2F00" = 0x002F.
            md->mode_mask = (uint32_t)(hexbyte(mx + 2) << 8 | hexbyte(mx));
            md->mode_mask_known = true;
        }
        for (int s = 0; s < 3; s++) {
            md->sp_known[s] = false;
            if (prop_node(resp, SP_SLOT_PROP[s], &node) && md_str(node, "mi", mi, sizeof(mi)) &&
                md_str(node, "mx", mx, sizeof(mx))) {
                float lo = dsiot_decode_setpoint(mi);
                float hi = dsiot_decode_setpoint(mx);
                if (!isnan(lo) && !isnan(hi) && hi > lo) {
                    md->sp_min[s] = lo;
                    md->sp_max[s] = hi;
                    md->sp_known[s] = true;
                }
            }
        }
        md->swing_md = 0;
        md->swing_ok = 0;
        for (int p = DP_SWV_COOL; p <= DP_SWH_FAN; p++) {
            if (prop_node(resp, p, &node) && md_str(node, "mx", mx, sizeof(mx))) {
                md->swing_md |= SWING_BIT(p);
                if (dsiot_mx_allows(mx, SWING_CODE)) {
                    md->swing_ok |= SWING_BIT(p);
                }
            }
        }
    }
    if (dsiot_response(root, DSIOT_FR_OUTDOOR, &resp) && dj_get(resp, "pc", &pc)) {
        any = true;
        md->outdoor = true;
        md->power_step_known = false;
        dj_t mdn, st;
        long v;
        if (prop_node(resp, DP_POWER_METER, &node)) {
            if (dj_get(node, "md", &mdn) && dj_get(mdn, "st", &st) && dj_long(st, &v)) {
                md->power_step = dsiot_decode_step(v);
            } else {
                md->power_step = 1.0f;
            }
            md->power_step_known = true;
        }
        md->energy_step_known = false;
        md->energy_max = 0xFFFFFE;
        if (prop_node(resp, DP_ENERGY_METER, &node) && dj_get(node, "md", &mdn) && dj_get(mdn, "st", &st) &&
            dj_long(st, &v)) {
            // Without its step the count means nothing.
            md->energy_step = dsiot_decode_step(v);
            md->energy_step_known = md->energy_step > 0;
            char mx[24];
            if (md_str(node, "mx", mx, sizeof(mx)) && strlen(mx) == 6 && all_hex(mx, 6)) {
                md->energy_max = (uint32_t)hexbyte(mx) | (uint32_t)hexbyte(mx + 2) << 8 | (uint32_t)hexbyte(mx + 4) << 16;
            }
        }
    }
    return any;
}

// Up to `cap` whole numbers from a node's pv array; -1 when it has none.
static int pv_numbers(dj_t resp, const char *path, float *out, int cap)
{
    dj_t node, pv, it = {0};
    if (!dsiot_node(resp, path, &node) || !dj_get(node, "pv", &pv) || !dj_is_arr(pv)) {
        return -1;
    }
    int n = 0;
    long v;
    while (dj_next(pv, &it)) {
        if (!dj_long(it, &v) || v < 0) {
            return -1;
        }
        if (n < cap) {
            out[n] = (float)v;
        }
        n++;
    }
    return n;
}

bool dsiot_parse_history(const char *json, size_t len, dsiot_hist_t *h)
{
    dj_t root, resp;
    memset(h, 0, sizeof(*h));
    if (!dj_root(json, len, &root)) {
        return false;
    }
    if (dsiot_response(root, DSIOT_FR_WEEK, &resp) && !dsiot_rsc_refused(dsiot_rsc(root, DSIOT_FR_WEEK))) {
        float older[7], recent[7];
        int n2 = pv_numbers(resp, "datas2", older, 7);
        int n1 = pv_numbers(resp, "datas", recent, 7);
        if (n1 == 7) {
            if (n2 == 7) {
                memcpy(h->day_wh, older, sizeof(older));
                h->n_days = 7;
            }
            memcpy(h->day_wh + h->n_days, recent, sizeof(recent));
            h->n_days += 7;
            h->week = true;
        }
    }
    if (dsiot_response(root, DSIOT_FR_YEAR, &resp) && !dsiot_rsc_refused(dsiot_rsc(root, DSIOT_FR_YEAR))) {
        float months[12];
        int n = pv_numbers(resp, "this_year", months, 12);
        if (n >= 1 && n <= 12) {
            h->n_months = n;
            memcpy(h->month_kwh, months, sizeof(months[0]) * n);
            h->year = true;
        }
    }
    return h->week || h->year;
}

float dsiot_history_today(const dsiot_hist_t *h)
{
    return h->week ? h->day_wh[h->n_days - 1] : NAN;
}

float dsiot_history_month(const dsiot_hist_t *h, int mon, int mday, dsiot_month_t *m)
{
    if (mon < 1 || mon > 12) {
        return NAN;
    }
    if (m->month != mon) {
        m->month = mon;
        m->days_wh = NAN;
    }
    // Every day since the 1st is in the list.
    bool covered = h->week && mday >= 1 && mday <= h->n_days;
    if (covered) {
        float sum = 0;
        for (int i = h->n_days - mday; i < h->n_days; i++) {
            sum += h->day_wh[i];
        }
        if (isnan(m->days_wh) || sum > m->days_wh) {
            m->days_wh = sum;
        }
    }
    // The month's slot: this_year may hold all twelve or only the months so far.
    if (!h->year || mon > h->n_months) {
        return covered ? m->days_wh : NAN;
    }
    float wh = h->month_kwh[mon - 1] * 1000.0f;
    return m->days_wh > wh ? m->days_wh : wh;
}

bool dsiot_history_same_day(const dsiot_hist_t *old, const dsiot_hist_t *cur)
{
    if (!old->week || !cur->week || old->n_days != cur->n_days || cur->n_days < 3) {
        return false;
    }
    int n = cur->n_days;
    bool same = cur->day_wh[n - 1] >= old->day_wh[n - 1];
    bool moved = cur->day_wh[n - 2] >= old->day_wh[n - 1];
    for (int i = 0; i < n - 1; i++) {
        same = same && cur->day_wh[i] == old->day_wh[i];
    }
    for (int i = 0; i < n - 2; i++) {
        moved = moved && cur->day_wh[i] == old->day_wh[i + 1];
    }
    return same && !moved;
}

double dsiot_energy_meter_wh(const dsiot_status_t *st, const dsiot_md_t *md)
{
    const char *raw = st->pv[DP_ENERGY_METER];
    if (!DSIOT_HAS(st, DP_ENERGY_METER) || !md->energy_step_known || strlen(raw) != 6 || !all_hex(raw, 6)) {
        return NAN;
    }
    uint32_t count = (uint32_t)hexbyte(raw) | (uint32_t)hexbyte(raw + 2) << 8 | (uint32_t)hexbyte(raw + 4) << 16;
    if (count > md->energy_max) {
        return NAN; // FFFFFF, or past the meter's own end: no reading
    }
    // Steps of 0.1 kWh: rounded to whole Wh so the total doesn't drift.
    return round((double)count * md->energy_step * 1000.0);
}

// ---- Value decoding --------------------------------------------------------------------

float dsiot_decode_signed_le(const char *hex)
{
    size_t len = hex ? strlen(hex) : 0;
    if (len == 0 || len % 2 || len > 16 || !all_hex(hex, len)) {
        return NAN;
    }
    uint64_t v = 0;
    for (size_t i = len; i >= 2; i -= 2) {
        v = (v << 8) | (uint64_t)hexbyte(hex + i - 2);
    }
    unsigned bits = (unsigned)len * 4;
    int64_t s;
    if (bits < 64 && (v >> (bits - 1)) & 1) {
        s = (int64_t)v - ((int64_t)1 << bits);
    } else {
        s = (int64_t)v;
    }
    return (float)s;
}

float dsiot_decode_setpoint(const char *hex)
{
    if (!hex || hexval(hex[0]) < 0) {
        return NAN;
    }
    long v = strtol(hex, NULL, 16);
    return (float)v / 2.0f;
}

float dsiot_decode_step(long st)
{
    int exponent = (int)((st >> 4) & 0x0F);
    if (exponent >= 8) {
        exponent -= 16;
    }
    return (float)(st & 0x0F) * powf(10.0f, (float)exponent);
}

bool dsiot_mx_allows(const char *mx, unsigned code)
{
    size_t len = mx ? strlen(mx) : 0;
    if (len < 2 || len % 2) {
        return true;
    }
    size_t index = code >> 3;
    if ((index + 1) * 2 > len) {
        return false;
    }
    int byte = hexbyte(mx + index * 2);
    if (byte < 0) {
        return true;
    }
    return (byte & (1 << (code & 7))) != 0;
}

static int mode_from_pv(const char *pv)
{
    int code = pv && pv[0] ? hexbyte(pv) : -1;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (MODE_CODE[m] == code) {
            return m;
        }
    }
    return -1;
}

static bool mode_has(const dsiot_md_t *md, int mode)
{
    return !md->mode_mask_known || (md->mode_mask >> MODE_CODE[mode]) & 1u;
}

static bool swing_allowed(const dsiot_status_t *st, const dsiot_md_t *md, int prop)
{
    if (!DSIOT_HAS(st, prop)) {
        return false;
    }
    return !(md->swing_md & SWING_BIT(prop)) || (md->swing_ok & SWING_BIT(prop));
}

static uint8_t fan_from_pv(const char *pv)
{
    int code = pv && pv[0] ? hexbyte(pv) : -1;
    if (code == 0x0A) {
        return KB_FAN_AUTO;
    }
    if (code == 0x0B) {
        return KB_FAN_QUIET;
    }
    if (code >= 3 && code <= 7) {
        return KB_FAN_LEVEL(code - 2);
    }
    return KB_FAN_AUTO;
}

static const char *fan_to_pv(uint8_t fan)
{
    static const char *const PV[] = {"0A00", "0B00", "0300", "0400", "0500", "0600", "0700"};
    return fan < sizeof(PV) / sizeof(PV[0]) ? PV[fan] : NULL;
}

static bool swing_on(const char *pv)
{
    return pv && (pv[0] == '0') && (pv[1] == 'F' || pv[1] == 'f');
}

static float humidity_of(const dsiot_status_t *st)
{
    if (!DSIOT_HAS(st, DP_HUMIDITY) || hexval(st->pv[DP_HUMIDITY][0]) < 0) {
        return NAN;
    }
    long v = strtol(st->pv[DP_HUMIDITY], NULL, 16);
    return v >= 0 && v <= 100 ? (float)v : NAN;
}

static float power_of(const dsiot_status_t *st, const dsiot_md_t *md)
{
    const char *raw = st->pv[DP_POWER_METER];
    if (!DSIOT_HAS(st, DP_POWER_METER) || strlen(raw) != 6 || !all_hex(raw, 6) || !md->power_step_known) {
        return NAN;
    }
    uint32_t count = (uint32_t)hexbyte(raw) | (uint32_t)hexbyte(raw + 2) << 8 | (uint32_t)hexbyte(raw + 4) << 16;
    return (float)count * md->power_step;
}

void dsiot_fill(const dsiot_status_t *st, const dsiot_info_t *info, const dsiot_md_t *md, bool cool_only,
                kb_state_t *state, kb_caps_t *caps)
{
    kb_caps_init(caps);
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (mode_has(md, m)) {
            caps->modes |= KB_MODE_BIT(m);
        }
    }
    // Marked as cooling only: Heat and Auto go before the swing and the
    // setpoint limits are read from the modes, so the heating slot's wider
    // range doesn't widen the cooling one.
    if (cool_only && (caps->modes & KB_MODE_BIT(KB_MODE_COOL))) {
        caps->modes &= ~(KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_AUTO));
    }
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        if (DSIOT_HAS(st, FAN_PROP[m])) {
            caps->fan_control = true;
        }
        if ((caps->modes & KB_MODE_BIT(m)) && swing_allowed(st, md, SWV_PROP[m])) {
            caps->swing_v = true;
        }
        if ((caps->modes & KB_MODE_BIT(m)) && swing_allowed(st, md, SWH_PROP[m])) {
            caps->swing_h = true;
        }
    }
    if (caps->fan_control) {
        caps->fan_auto = true;
        caps->fan_quiet = true;
        caps->fan_levels = 5;
    }
    float lo = NAN, hi = NAN;
    for (int s = 0; s < 3; s++) {
        if (md->sp_known[s] && (caps->modes & KB_MODE_BIT(SP_SLOT_MODE[s])) && DSIOT_HAS(st, SP_SLOT_PROP[s])) {
            lo = isnan(lo) || md->sp_min[s] < lo ? md->sp_min[s] : lo;
            hi = isnan(hi) || md->sp_max[s] > hi ? md->sp_max[s] : hi;
        }
    }
    caps->setpoint_min = isnan(lo) ? 10.0f : lo;
    caps->setpoint_max = isnan(hi) ? 32.0f : hi;
    caps->setpoint_step = 0.5f;
    if (DSIOT_HAS(st, DP_ECONO)) {
        caps->features |= KB_FEAT_ECONO;
    }
    if (DSIOT_HAS(st, DP_COMFORT)) {
        caps->features |= KB_FEAT_COMFORT;
    }
    // The step comes with the outdoor metadata; without it the count
    // means nothing.
    caps->power_meter = info->en_ipower == 1 && md->power_step_known;
    // The meter is the outdoor unit's: on a multi-split system it counts
    // every indoor unit, so it isn't this unit's.
    caps->energy = info->en_ipower == 1 && info->is_multi == 0 && info->n_inu == 1 && !isnan(dsiot_energy_meter_wh(st, md));

    state->power = strcmp(st->pv[DP_POWER], "01") == 0;
    int mode = mode_from_pv(DSIOT_HAS(st, DP_MODE) ? st->pv[DP_MODE] : NULL);
    state->mode = mode >= 0 ? (uint8_t)mode : KB_MODE_AUTO;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        int p = SP_PROP[m];
        state->setpoint[m] = p >= 0 && DSIOT_HAS(st, p) ? dsiot_decode_setpoint(st->pv[p]) : NAN;
    }
    int fp = mode >= 0 ? FAN_PROP[mode] : DP_FAN_COOL;
    state->fan = fan_from_pv(DSIOT_HAS(st, fp) ? st->pv[fp] : NULL);
    int sv = mode >= 0 ? SWV_PROP[mode] : DP_SWV_COOL;
    int sh = mode >= 0 ? SWH_PROP[mode] : DP_SWH_COOL;
    state->swing_v = DSIOT_HAS(st, sv) && swing_on(st->pv[sv]);
    state->swing_h = DSIOT_HAS(st, sh) && swing_on(st->pv[sh]);

    state->room_temp = DSIOT_HAS(st, DP_ROOM) ? dsiot_decode_signed_le(st->pv[DP_ROOM]) : NAN;
    caps->room_temp = !isnan(state->room_temp);
    state->humidity = humidity_of(st);
    caps->humidity = !isnan(state->humidity);
    state->outdoor_temp = DSIOT_HAS(st, DP_OUTDOOR) ? dsiot_decode_signed_le(st->pv[DP_OUTDOOR]) / 2.0f : NAN;
    caps->outdoor_temp = !isnan(state->outdoor_temp);

    // Compressor: run flag plus frequency, which must agree. "running"
    // only when the outdoor unit serves this indoor unit alone.
    state->compressor = KB_COMPRESSOR_UNKNOWN;
    if (DSIOT_HAS(st, DP_COMP_FLAG)) {
        const char *flag = st->pv[DP_COMP_FLAG];
        float hz = NAN;
        if (DSIOT_HAS(st, DP_COMP_HZ)) {
            hz = dsiot_decode_signed_le(st->pv[DP_COMP_HZ]);
            if (!isnan(hz) && hz < 0) {
                hz += powf(2.0f, (float)(strlen(st->pv[DP_COMP_HZ]) * 4));
            }
        }
        bool exclusive = info->is_multi == 0 && info->n_inu == 1;
        if (strcmp(flag, "00") == 0 && (isnan(hz) || hz == 0)) {
            state->compressor = KB_COMPRESSOR_STOPPED;
        } else if (strcmp(flag, "01") == 0 && (isnan(hz) || hz > 0) && exclusive) {
            state->compressor = KB_COMPRESSOR_RUNNING;
        }
    }

    uint32_t features = 0;
    if (DSIOT_HAS(st, DP_ECONO) && strcmp(st->pv[DP_ECONO], "01") == 0) {
        features |= KB_FEAT_ECONO;
    }
    if (DSIOT_HAS(st, DP_COMFORT) && strcmp(st->pv[DP_COMFORT], "01") == 0) {
        features |= KB_FEAT_COMFORT;
    }
    state->features = features;
    state->power_w = caps->power_meter ? power_of(st, md) : NAN;
}

// ---- Writes ---------------------------------------------------------------------------

static void add_set(dsiot_write_t *w, int prop, const char *pv)
{
    if (w->n >= DSIOT_WRITE_MAX || !pv) {
        return;
    }
    for (int i = 0; i < w->n; i++) {
        if (w->prop[i] == prop) {
            snprintf(w->pv[i], DSIOT_PV_LEN, "%s", pv);
            return;
        }
    }
    w->prop[w->n] = (uint8_t)prop;
    snprintf(w->pv[w->n], DSIOT_PV_LEN, "%s", pv);
    w->n++;
}

static void note(char *why, size_t why_len, const char *text)
{
    if (!why || !why_len) {
        return;
    }
    size_t n = strlen(why);
    if (n && n + 2 < why_len) {
        strcat(why, "; ");
        n += 2;
    }
    if (n < why_len) {
        snprintf(why + n, why_len - n, "%s", text);
    }
}

int dsiot_plan(const dsiot_status_t *st, const dsiot_md_t *md, const kb_state_t *cur, const kb_change_t *chg,
               dsiot_plan_t *plan, char *why, size_t why_len)
{
    memset(plan, 0, sizeof(*plan));
    if (why && why_len) {
        why[0] = '\0';
    }
    int unit_mode = mode_from_pv(DSIOT_HAS(st, DP_MODE) ? st->pv[DP_MODE] : NULL);
    if (unit_mode < 0) {
        unit_mode = cur->mode < KB_MODE_COUNT ? cur->mode : KB_MODE_COOL;
    }
    int mode = unit_mode;
    char text[64];
    dsiot_write_t *s = &plan->settings;

    if (chg->mask & KB_CHG_MODE) {
        if (chg->mode >= KB_MODE_COUNT || !mode_has(md, chg->mode)) {
            snprintf(text, sizeof(text), "the unit has no %s mode", kb_mode_name((kb_mode_t)chg->mode));
            note(why, why_len, text);
        } else {
            mode = chg->mode;
            char pv[8];
            snprintf(pv, sizeof(pv), "%02X00", MODE_CODE[mode]);
            add_set(s, DP_MODE, pv);
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        int m = chg->setpoint_mode >= 0 && chg->setpoint_mode < KB_MODE_COUNT ? chg->setpoint_mode : mode;
        int p = SP_PROP[m];
        if (p < 0 || !DSIOT_HAS(st, p)) {
            // Writing a property the unit lacks is acknowledged and ignored.
            snprintf(text, sizeof(text), "the unit has no %s setpoint", kb_mode_name((kb_mode_t)m));
            note(why, why_len, text);
        } else {
            long v = lroundf(chg->setpoint * 2.0f);
            if (v < 0) {
                v = 0;
            }
            if (v > 255) {
                v = 255;
            }
            char pv[8];
            snprintf(pv, sizeof(pv), "%02lx", v);
            add_set(s, p, pv);
            if (p == DP_SP_COOL) {
                add_set(s, DP_COOL_X1, "0A");
                add_set(s, DP_COOL_X2, "01");
            }
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        int p = FAN_PROP[mode];
        if (!DSIOT_HAS(st, p) || !fan_to_pv(chg->fan)) {
            note(why, why_len, "the unit has no fan speed in this mode");
        } else {
            add_set(s, p, fan_to_pv(chg->fan));
        }
    }
    for (int axis = 0; axis < 2; axis++) {
        uint32_t bit = axis ? KB_CHG_SWING_H : KB_CHG_SWING_V;
        if (!(chg->mask & bit)) {
            continue;
        }
        int p = axis ? SWH_PROP[mode] : SWV_PROP[mode];
        bool on = axis ? chg->swing_h : chg->swing_v;
        if (!swing_allowed(st, md, p)) {
            note(why, why_len, axis ? "the unit has no horizontal swing" : "the unit has no vertical swing");
            continue;
        }
        // The first byte selects swing (0F) or a fixed vane (00); the rest
        // stores the fixed position and its length varies: keep it.
        const char *curv = st->pv[p];
        const char *tail = strlen(curv) > 2 ? curv + 2 : "0000";
        char pv[DSIOT_PV_LEN];
        snprintf(pv, sizeof(pv), "%s%s", on ? "0F" : "00", tail);
        add_set(s, p, pv);
    }
    if (s->n) {
        // The operation type the official app sends with a setting.
        dsiot_write_t tmp = *s;
        s->n = 0;
        add_set(s, DP_OPERATE, "02");
        for (int i = 0; i < tmp.n; i++) {
            add_set(s, tmp.prop[i], tmp.pv[i]);
        }
    }

    if (chg->mask & KB_CHG_POWER) {
        add_set(&plan->power, DP_OPERATE, chg->power ? "00" : "01");
        add_set(&plan->power, DP_POWER, chg->power ? "01" : "00");
        plan->power_first = !chg->power;
    }

    if (chg->mask & KB_CHG_FEATURES) {
        uint32_t fm = chg->feature_mask;
        static const struct {
            uint32_t bit;
            int prop;
        } FEAT[] = {{KB_FEAT_ECONO, DP_ECONO}, {KB_FEAT_COMFORT, DP_COMFORT}};
        for (unsigned i = 0; i < sizeof(FEAT) / sizeof(FEAT[0]); i++) {
            if (!(fm & FEAT[i].bit)) {
                continue;
            }
            fm &= ~FEAT[i].bit;
            if (!DSIOT_HAS(st, FEAT[i].prop)) {
                snprintf(text, sizeof(text), "the unit has no %s", kb_feature_name(FEAT[i].bit));
                note(why, why_len, text);
                continue;
            }
            add_set(&plan->features, FEAT[i].prop, (chg->feature_values & FEAT[i].bit) ? "01" : "00");
        }
        for (uint32_t b = 1; fm && b; b <<= 1) {
            if (fm & b) {
                snprintf(text, sizeof(text), "%s is not offered over dsiot", kb_feature_name(b));
                note(why, why_len, text);
                fm &= ~b;
            }
        }
    }
    if (chg->mask & KB_CHG_TARGET_HUMIDITY) {
        note(why, why_len, "the unit has no target humidity");
    }
    if (!plan->settings.n && !plan->power.n && !plan->features.n) {
        if (why && why_len && !why[0]) {
            snprintf(why, why_len, "nothing to change");
        }
        return -1;
    }
    return 0;
}

int dsiot_write_json(const dsiot_write_t *w, char *out, size_t cap)
{
    static const char *const ORDER[] = {"e_3003", "e_A002", "e_3001"};
    int n = snprintf(out, cap,
                     "{\"requests\":[{\"op\":3,\"to\":\"%s\",\"pc\":{\"pn\":\"dgc_status\",\"pch\":[{\"pn\":\"%s\",\"pch\":[",
                     DSIOT_FR_INDOOR, ROOT[0]);
    bool first_group = true;
    for (unsigned g = 0; g < sizeof(ORDER) / sizeof(ORDER[0]); g++) {
        bool open = false;
        for (int i = 0; i < w->n; i++) {
            const prop_def_t *d = &PROPS[w->prop[i]];
            if (d->outdoor || strcmp(d->group, ORDER[g]) != 0) {
                continue;
            }
            if (n < 0 || (size_t)n >= cap) {
                return -1;
            }
            if (!open) {
                n += snprintf(out + n, cap - (size_t)n, "%s{\"pn\":\"%s\",\"pch\":[", first_group ? "" : ",", ORDER[g]);
                first_group = false;
                open = true;
            } else {
                n += snprintf(out + n, cap - (size_t)n, ",");
            }
            if (n < 0 || (size_t)n >= cap) {
                return -1;
            }
            n += snprintf(out + n, cap - (size_t)n, "{\"pn\":\"%s\",\"pv\":\"%s\"}", d->pn, w->pv[i]);
        }
        if (open) {
            if (n < 0 || (size_t)n >= cap) {
                return -1;
            }
            n += snprintf(out + n, cap - (size_t)n, "]}");
        }
    }
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    n += snprintf(out + n, cap - (size_t)n, "]}]}}]}");
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}

void dsiot_write_commit(dsiot_status_t *st, const dsiot_write_t *w)
{
    for (int i = 0; i < w->n; i++) {
        int p = w->prop[i];
        if (DSIOT_HAS(st, p)) {
            snprintf(st->pv[p], DSIOT_PV_LEN, "%s", w->pv[i]);
        }
    }
}

bool dsiot_rsc_refused(int rsc)
{
    return rsc >= 0 && (rsc < 2000 || rsc >= 3000);
}
