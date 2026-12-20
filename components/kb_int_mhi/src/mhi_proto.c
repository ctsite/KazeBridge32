// SPDX-License-Identifier: GPL-3.0-or-later
//
// The WF-RAC module's local API. See mhi_proto.h and
// docs/mhi-wfrac-protocols.md.

#include "mhi_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The "nothing to send" trailer: one segment whose code is 0xFF.
static const uint8_t TRAILER[5] = {0x01, 0xFF, 0xFF, 0xFF, 0xFF};

// ---- CRC and base64 -------------------------------------------------------

uint16_t mhi_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t mhi_b64_encode(const uint8_t *in, size_t len, char *out, size_t cap)
{
    size_t need = (len + 2) / 3 * 4;
    if (!out || cap < need + 1) {
        return 0;
    }
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        if (i + 2 < len) {
            v |= in[i + 2];
        }
        out[o++] = B64[(v >> 18) & 63];
        out[o++] = B64[(v >> 12) & 63];
        out[o++] = i + 1 < len ? B64[(v >> 6) & 63] : '=';
        out[o++] = i + 2 < len ? B64[v & 63] : '=';
    }
    out[o] = '\0';
    return o;
}

static int b64_value(char c)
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
    if (c == '+') {
        return 62;
    }
    if (c == '/') {
        return 63;
    }
    return -1;
}

int mhi_b64_decode(const char *in, uint8_t *out, size_t cap)
{
    if (!in) {
        return -1;
    }
    uint32_t acc = 0;
    int bits = 0;
    size_t n = 0;
    bool pad = false;
    for (const char *p = in; *p; p++) {
        char c = *p;
        if (c == '\r' || c == '\n' || c == ' ') {
            continue;
        }
        if (c == '=') {
            pad = true;
            continue;
        }
        int v = b64_value(c);
        if (v < 0 || pad) {
            return -1;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) {
                return -1;
            }
            out[n++] = (uint8_t)(acc >> bits);
            acc &= (1u << bits) - 1;
        }
    }
    return (int)n;
}

// ---- Decoding -------------------------------------------------------------

static int mode_from_bits(uint8_t bits)
{
    switch (bits & 0x3C) {
    case 0x00:
        return KB_MODE_AUTO;
    case 0x04:
        return KB_MODE_DRY;
    case 0x08:
        return KB_MODE_COOL;
    case 0x0C:
        return KB_MODE_FAN;
    case 0x10:
        return KB_MODE_HEAT;
    default:
        return -1;
    }
}

static uint8_t mode_bits(uint8_t mode)
{
    switch (mode) {
    case KB_MODE_DRY:
        return 0x04;
    case KB_MODE_COOL:
        return 0x08;
    case KB_MODE_FAN:
        return 0x0C;
    case KB_MODE_HEAT:
        return 0x10;
    default:
        return 0x00;
    }
}

// Receive nibble (state[3] & 0x0F) of each fan speed; the command nibble
// is the same value with its set-bit 0x08.
static int fan_from_nibble(uint8_t nibble)
{
    switch (nibble & 0x0F) {
    case 0x07:
        return KB_FAN_AUTO;
    case 0x00:
        return KB_FAN_LEVEL(1);
    case 0x01:
        return KB_FAN_LEVEL(2);
    case 0x02:
        return KB_FAN_LEVEL(3);
    case 0x06:
        return KB_FAN_LEVEL(4);
    default:
        return -1;
    }
}

static uint8_t fan_nibble(uint8_t fan)
{
    switch (fan) {
    case KB_FAN_AUTO:
        return 0x07;
    case KB_FAN_QUIET:
    case KB_FAN_L1:
        return 0x00;
    case KB_FAN_L2:
        return 0x01;
    case KB_FAN_L3:
        return 0x02;
    default: // levels 4 and 5
        return 0x06;
    }
}

static float tenths(int16_t v)
{
    return (float)v / 10.0f;
}

bool mhi_stat_parse(const uint8_t *data, size_t len, mhi_stat_t *out)
{
    memset(out, 0, sizeof(*out));
    out->setpoint = NAN;
    out->room_temp = NAN;
    out->outdoor_temp = NAN;
    out->energy_kwh = NAN;
    if (!data || len < 19) {
        return false;
    }
    size_t rs = (size_t)data[18] * 4 + 21;
    if (len < rs + MHI_STATE_LEN + 1) {
        return false;
    }
    const uint8_t *s = data + rs;
    memcpy(out->raw, s, MHI_STATE_LEN);

    out->power = (s[2] & 0x03) == 1;
    int m = mode_from_bits(s[2]);
    out->mode_known = m >= 0;
    out->mode = m >= 0 ? (uint8_t)m : KB_MODE_AUTO;
    uint8_t sp = s[4] & 0x7F;
    if (sp >= 20 && sp <= 80) { // 10..40 °C
        out->setpoint = (float)sp / 2.0f;
    }
    int f = fan_from_nibble(s[3]);
    out->fan_known = f >= 0;
    out->fan = f >= 0 ? (uint8_t)f : KB_FAN_AUTO;
    out->swing_v = (s[2] & 0xC0) == 0x40;
    out->ud_pos = (s[3] >> 4) & 0x03;
    // Legacy-signature units overwrite byte 12 with 1: left/right and 3D
    // auto are then not reported at all. Any other value proves the unit
    // reports them.
    out->lr_reported = s[12] != 1;
    out->swing_h = (s[12] & 0x03) == 1;
    out->lr_pos = s[11] & 0x1F;
    out->entrust = (s[12] & 0x0C) == 0x04;
    out->compressor = (s[9] & 0x02) != 0;
    out->defrost = (s[9] & 0x01) != 0;
    out->model = s[0] & 0x7F;
    out->error = s[6];
    out->room_temp = tenths(MHI_INDOOR_TENTHS[s[5]]);

    // Segments of 4 bytes after the state and its count, before the CRC.
    size_t seg = rs + MHI_STATE_LEN + 1;
    size_t count = s[MHI_STATE_LEN];
    size_t end = len >= 2 ? len - 2 : 0;
    for (size_t i = 0; i < count && seg + 4 <= end; i++, seg += 4) {
        const uint8_t *g = data + seg;
        if (g[0] == 0x80 && g[1] == 0x20) {
            out->room_temp = tenths(MHI_INDOOR_TENTHS[g[2]]);
            out->room_from_segment = true;
        } else if (g[0] == 0x80 && g[1] == 0x10) {
            out->outdoor_temp = tenths(MHI_OUTDOOR_TENTHS[g[2]]);
        } else if (g[0] == 0x94 && g[1] == 0x10) {
            out->energy_kwh = (float)((uint16_t)g[3] << 8 | g[2]) * 0.25f;
        }
    }
    return true;
}

bool mhi_stat_decode(const char *b64, mhi_stat_t *out)
{
    uint8_t buf[512];
    int n = mhi_b64_decode(b64, buf, sizeof(buf));
    if (n < 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return mhi_stat_parse(buf, (size_t)n, out);
}

void mhi_error_label(uint8_t raw, char out[8])
{
    unsigned code = raw & 0x7F;
    // The family bit comes first: M00 is a code, not "no error".
    if (raw & 0x80) {
        snprintf(out, 8, "M%02u", code);
    } else if (code == 0) {
        snprintf(out, 8, "00");
    } else {
        snprintf(out, 8, "E%u", code);
    }
}

void mhi_stat_to_kb(const mhi_stat_t *st, bool lr_capable, kb_state_t *state, kb_caps_t *caps)
{
    kb_caps_init(caps);
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                  KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN);
    caps->setpoint_min = MHI_SETPOINT_MIN;
    caps->setpoint_max = MHI_SETPOINT_MAX;
    caps->setpoint_step = 0.5f;
    caps->fan_control = true;
    caps->fan_auto = true;
    caps->fan_levels = 4;
    caps->swing_v = true;
    caps->swing_h = lr_capable;
    caps->room_temp = true;
    caps->outdoor_temp = !isnan(st->outdoor_temp);

    state->power = st->power;
    if (st->mode_known) {
        state->mode = st->mode;
    }
    if (!isnan(st->setpoint)) {
        // One setpoint for every mode but fan.
        state->setpoint[KB_MODE_AUTO] = st->setpoint;
        state->setpoint[KB_MODE_COOL] = st->setpoint;
        state->setpoint[KB_MODE_HEAT] = st->setpoint;
        state->setpoint[KB_MODE_DRY] = st->setpoint;
    }
    state->setpoint[KB_MODE_FAN] = NAN;
    if (st->fan_known) {
        state->fan = st->fan;
    }
    state->swing_v = st->swing_v;
    if (lr_capable) {
        state->swing_h = st->swing_h;
    }
    state->room_temp = st->room_temp;
    if (!isnan(st->outdoor_temp)) {
        state->outdoor_temp = st->outdoor_temp;
    }
    state->compressor = st->power && st->compressor ? KB_COMPRESSOR_RUNNING : KB_COMPRESSOR_STOPPED;
}

// ---- Commands -------------------------------------------------------------

// pywfrac's grouping of the model byte for the frame's model-dependent bits:
// 5 shares model 0's handling, 3, 4 and 6 model 2's.
static int model_group(uint8_t model)
{
    if (model == 5) {
        return 0;
    }
    if (model == 3 || model == 4 || model == 6) {
        return 2;
    }
    return model <= 2 ? model : -1;
}

// The RECEIVE block the official app sends with every command: the state
// after the change, in receive encoding, with the unit's model byte.
static void receive_block(const mhi_stat_t *a, bool lr_capable, uint8_t r[MHI_STATE_LEN])
{
    memset(r, 0, MHI_STATE_LEN);
    r[5] = 0xFF;
    r[0] = a->model & 0x7F;
    r[2] = (uint8_t)((a->power ? 0x01 : 0x00) | (a->mode_known ? mode_bits(a->mode) : (a->raw[2] & 0x3C)) |
                     (a->swing_v ? 0x40 : 0x00));
    r[3] = a->fan_known ? fan_nibble(a->fan) : (a->raw[3] & 0x0F);
    if (!a->swing_v) {
        r[3] |= (uint8_t)((a->ud_pos & 0x03) << 4);
    }
    if (!isnan(a->setpoint)) {
        r[4] = (uint8_t)lroundf(a->setpoint * 2.0f) & 0x7F;
    }
    r[8] = a->raw[8] & 0x08;
    if (lr_capable) {
        if (a->swing_h) {
            r[12] |= 0x01;
        } else {
            r[11] |= (uint8_t)(a->lr_pos & 0x1F);
        }
    } else {
        r[11] = a->raw[11] & 0x1F;
        r[12] = a->raw[12] & 0x03;
    }
    if (a->entrust) {
        r[12] |= 0x04;
    }
    int g = model_group(a->model);
    if (g == 1) {
        r[10] |= a->raw[10] & 0x01;
    }
    if (g == 1 || g == 2) {
        r[12] |= (a->raw[15] & 0x01) ? 0x90 : 0x80;
    }
}

static size_t block(const uint8_t state[MHI_STATE_LEN], uint8_t *out)
{
    memcpy(out, state, MHI_STATE_LEN);
    memcpy(out + MHI_STATE_LEN, TRAILER, sizeof(TRAILER));
    size_t n = MHI_STATE_LEN + sizeof(TRAILER);
    uint16_t crc = mhi_crc16(out, n);
    out[n++] = (uint8_t)(crc & 0xFF);
    out[n++] = (uint8_t)(crc >> 8);
    return n;
}

int mhi_command_build(const mhi_stat_t *cur, const kb_change_t *chg, uint8_t ud_fixed, uint8_t lr_fixed,
                      bool lr_capable, char *out, size_t cap, mhi_stat_t *after)
{
    mhi_stat_t a = *cur;
    uint8_t c[MHI_STATE_LEN] = {0};
    c[5] = 0xFF; // keep the unit's own room sensor
    bool any = false;

    if (chg->mask & KB_CHG_POWER) {
        c[2] |= (uint8_t)(0x02 | (chg->power ? 0x01 : 0x00));
        a.power = chg->power;
        any = true;
    }
    if ((chg->mask & KB_CHG_MODE) && chg->mode < KB_MODE_COUNT) {
        c[2] |= (uint8_t)(0x20 | mode_bits(chg->mode));
        a.mode = chg->mode;
        a.mode_known = true;
        any = true;
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        // One setpoint: written when the change is for the mode the unit is
        // in afterwards (or for whatever mode that is), never in fan mode.
        int m = a.mode_known ? a.mode : -1;
        bool for_now = chg->setpoint_mode < 0 || chg->setpoint_mode == m || m == KB_MODE_AUTO;
        if (m != KB_MODE_FAN && for_now) {
            float v = roundf(chg->setpoint * 2.0f) / 2.0f;
            if (v < MHI_SETPOINT_MIN) {
                v = MHI_SETPOINT_MIN;
            }
            if (v > MHI_SETPOINT_MAX) {
                v = MHI_SETPOINT_MAX;
            }
            c[4] = (uint8_t)((uint8_t)lroundf(v * 2.0f) | 0x80);
            a.setpoint = v;
            any = true;
        }
    }
    if ((chg->mask & KB_CHG_FAN) && chg->fan <= KB_FAN_L5) {
        uint8_t nib = fan_nibble(chg->fan);
        c[3] |= (uint8_t)(0x08 | nib);
        a.fan = (uint8_t)fan_from_nibble(nib);
        a.fan_known = true;
        any = true;
    }
    if (chg->mask & KB_CHG_SWING_V) {
        if (chg->swing_v) {
            c[2] |= 0xC0;
            c[3] |= 0x80;
        } else {
            a.ud_pos = ud_fixed & 0x03;
            c[2] |= 0x80;
            c[3] |= (uint8_t)(0x80 | (a.ud_pos << 4));
        }
        a.swing_v = chg->swing_v;
        any = true;
    }
    if ((chg->mask & KB_CHG_SWING_H) && lr_capable) {
        if (chg->swing_h) {
            c[12] |= 0x03;
            c[11] |= 0x10;
        } else {
            a.lr_pos = lr_fixed <= 6 ? lr_fixed : 3;
            c[12] |= 0x02;
            c[11] |= (uint8_t)(0x10 | a.lr_pos);
        }
        a.swing_h = chg->swing_h;
        any = true;
    }
    if (after) {
        *after = a;
    }
    if (!any) {
        return 0;
    }
    // Carried as the app carries it, not a change.
    c[8] |= cur->raw[8] & 0x08;

    uint8_t r[MHI_STATE_LEN];
    receive_block(&a, lr_capable, r);
    uint8_t blob[2 * (MHI_STATE_LEN + sizeof(TRAILER) + 2)];
    size_t n = block(c, blob);
    n += block(r, blob + n);
    size_t w = mhi_b64_encode(blob, n, out, cap);
    return w ? (int)w : -1;
}

// ---- Envelopes and replies -------------------------------------------------

char *mhi_request(const char *command, const char *api_ver, const char *device_id, const char *operator_id,
                  int64_t timestamp, cJSON *contents, bool opemode)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        cJSON_Delete(contents);
        return NULL;
    }
    cJSON_AddStringToObject(o, "apiVer", api_ver);
    cJSON_AddStringToObject(o, "command", command);
    cJSON_AddStringToObject(o, "deviceId", device_id);
    cJSON_AddStringToObject(o, "operatorId", operator_id);
    cJSON_AddNumberToObject(o, "timestamp", (double)timestamp);
    if (opemode) {
        cJSON_AddNumberToObject(o, "opemode", 0);
    }
    if (contents) {
        cJSON_AddItemToObject(o, "contents", contents);
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

cJSON *mhi_contents_aircon(const char *aircon_id)
{
    cJSON *c = cJSON_CreateObject();
    if (c) {
        cJSON_AddStringToObject(c, "airconId", aircon_id);
    }
    return c;
}

cJSON *mhi_contents_set(const char *aircon_id, const char *stat_b64)
{
    cJSON *c = mhi_contents_aircon(aircon_id);
    if (c) {
        cJSON_AddStringToObject(c, "airconStat", stat_b64);
    }
    return c;
}

cJSON *mhi_contents_account(const char *account_id, const char *aircon_id, const char *timezone)
{
    cJSON *c = cJSON_CreateObject();
    if (c) {
        cJSON_AddStringToObject(c, "accountId", account_id);
        cJSON_AddStringToObject(c, "airconId", aircon_id);
        cJSON_AddNumberToObject(c, "remote", 0);
        cJSON_AddStringToObject(c, "timezone", timezone);
    }
    return c;
}

// A number, or a string holding one; `def` otherwise.
static int64_t num_of(const cJSON *v, int64_t def)
{
    if (cJSON_IsNumber(v)) {
        return (int64_t)v->valuedouble;
    }
    if (cJSON_IsString(v) && v->valuestring[0]) {
        char *end;
        long long n = strtoll(v->valuestring, &end, 10);
        if (*end == '\0') {
            return n;
        }
    }
    return def;
}

static void str_of(const cJSON *v, char *out, size_t len)
{
    out[0] = '\0';
    if (cJSON_IsString(v)) {
        snprintf(out, len, "%s", v->valuestring);
    } else if (cJSON_IsNumber(v)) {
        snprintf(out, len, "%lld", (long long)v->valuedouble);
    }
}

bool mhi_reply_parse(const char *body, mhi_reply_t *r)
{
    memset(r, 0, sizeof(*r));
    r->result = -1;
    if (!body) {
        return false;
    }
    r->root = cJSON_Parse(body);
    if (!cJSON_IsObject(r->root)) {
        cJSON_Delete(r->root);
        r->root = NULL;
        return false;
    }
    r->result = (int)num_of(cJSON_GetObjectItemCaseSensitive(r->root, "result"), -1);
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(r->root, "contents");
    r->contents = cJSON_IsObject(c) ? c : NULL;
    return true;
}

void mhi_reply_free(mhi_reply_t *r)
{
    cJSON_Delete(r->root);
    memset(r, 0, sizeof(*r));
    r->result = -1;
}

bool mhi_devinfo_read(const cJSON *contents, mhi_devinfo_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!contents) {
        return false;
    }
    str_of(cJSON_GetObjectItemCaseSensitive(contents, "airconId"), out->aircon_id, sizeof(out->aircon_id));
    str_of(cJSON_GetObjectItemCaseSensitive(contents, "macAddress"), out->mac, sizeof(out->mac));
    return out->aircon_id[0] != '\0';
}

bool mhi_statinfo_read(const cJSON *contents, mhi_statinfo_t *out)
{
    memset(out, 0, sizeof(*out));
    out->accounts = -1;
    if (!contents) {
        return false;
    }
    const cJSON *stat = cJSON_GetObjectItemCaseSensitive(contents, "airconStat");
    out->stat = cJSON_IsString(stat) && stat->valuestring[0] ? stat->valuestring : NULL;
    str_of(cJSON_GetObjectItemCaseSensitive(contents, "firmType"), out->firm_type, sizeof(out->firm_type));
    const cJSON *w = cJSON_GetObjectItemCaseSensitive(contents, "wireless");
    if (cJSON_IsObject(w)) {
        str_of(cJSON_GetObjectItemCaseSensitive(w, "firmVer"), out->wireless, sizeof(out->wireless));
    }
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(contents, "mcu");
    if (cJSON_IsObject(m)) {
        str_of(cJSON_GetObjectItemCaseSensitive(m, "firmVer"), out->mcu, sizeof(out->mcu));
    }
    out->expires = num_of(cJSON_GetObjectItemCaseSensitive(contents, "expires"), 0);
    out->accounts = (int)num_of(cJSON_GetObjectItemCaseSensitive(contents, "numOfAccount"), -1);
    return out->stat != NULL;
}

const char *mhi_result_text(const char *command, int code)
{
    bool read = command && strcmp(command, "getAirconStat") == 0;
    bool reg = command && strcmp(command, "updateAccountInfo") == 0;
    switch (code) {
    case 0:
        return "ok";
    case 1:
        return read ? "no fresh data from the indoor unit"
                    : "refused: another client holds the write lock, or the indoor unit declined";
    case 2:
        return reg ? "refused: the unit's four account slots are full"
                   : "refused: not registered with the unit, or the request was rejected";
    case 10:
        return "internal error in the air conditioner";
    case 11:
    case 12:
        return "refused: another client holds the write lock, or the indoor unit declined";
    case 20:
        return "refused: the unit's firmware wants the other account format";
    case 99:
        return "the unit did not confirm the command within 30 s";
    case 429:
        return "too many requests";
    case -1:
        return "no result in the answer";
    default:
        return "meaning unknown";
    }
}

bool mhi_result_write_refused(int code)
{
    return code == 1 || code == 11 || code == 12;
}

// ---- Identity ---------------------------------------------------------------

// FNV-1a, 64 bits.
static uint64_t fnv64(const char *a, const char *b)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (const char *s = a; s && *s; s++) {
        h = (h ^ (uint8_t)*s) * 0x100000001b3ULL;
    }
    for (const char *s = b; s && *s; s++) {
        h = (h ^ (uint8_t)tolower((unsigned char)*s)) * 0x100000001b3ULL;
    }
    return h;
}

void mhi_operator_id(const char *bridge_mac12, char out[MHI_UUID_LEN])
{
    // A UUID in version 4 layout, from hashes of the bridge's MAC: stable
    // across restarts and updates, and not the MAC itself.
    uint64_t a = fnv64("KazeBridge32 WF-RAC operator ", bridge_mac12);
    uint64_t b = fnv64("KazeBridge32 WF-RAC operator 2 ", bridge_mac12);
    uint16_t ver = (uint16_t)(0x4000 | ((a >> 16) & 0x0FFF));
    uint16_t var = (uint16_t)(0x8000 | (b >> 48 & 0x3FFF));
    snprintf(out, MHI_UUID_LEN, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(a >> 32), (unsigned)(a & 0xFFFF), ver,
             var, (unsigned long long)(b & 0xFFFFFFFFFFFFULL));
}

void mhi_device_id(const char *bridge_mac12, char out[MHI_UUID_LEN])
{
    uint64_t h = fnv64("KazeBridge32 WF-RAC device ", bridge_mac12);
    snprintf(out, MHI_UUID_LEN, "KazeBridge32-%012llx", (unsigned long long)(h & 0xFFFFFFFFFFFFULL));
}

bool mhi_local_id(const char *aircon_id, char *out, size_t len)
{
    size_t n = aircon_id ? strlen(aircon_id) : 0;
    if (n == 0 || n + 1 > len || n > 32) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)aircon_id[i];
        if (!isalnum(c) && c != '-' && c != '_') {
            return false;
        }
        out[i] = (char)tolower(c);
    }
    out[n] = '\0';
    return true;
}

static int version_number(const char *s)
{
    if (!s || !*s) {
        return -1;
    }
    char *end;
    long v = strtol(s, &end, 10);
    while (*end == ' ') {
        end++;
    }
    return *end == '\0' && v >= 0 && v < 100000 ? (int)v : -1;
}

bool mhi_account_v2(int model, const char *wireless, const char *mcu)
{
    if (model == 3) {
        int w = version_number(wireless);
        return w >= 40;
    }
    int m = version_number(mcu);
    return (m >= 140 && m <= 199) || (m >= 220 && m <= 299);
}
