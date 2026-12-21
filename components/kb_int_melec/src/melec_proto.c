// SPDX-License-Identifier: GPL-3.0-or-later
//
// Plaintext of the /smart interface: the status reply's tags and the bus
// frames inside them, the mapping to kb_core's climate kind, and settings
// commands. Byte offsets count from the frame's first byte (0xFC).

#include "melec_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- Frames --------------------------------------------------------------------

uint8_t melec_checksum(const uint8_t f[MELEC_FRAME_LEN])
{
    unsigned sum = 0;
    for (int i = 1; i <= 20; i++) {
        sum += f[i];
    }
    return (uint8_t)((0x100 - (sum & 0xFF)) & 0xFF);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = (char)tolower((unsigned char)c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

// A frame from its hex text; false when malformed or its checksum is wrong.
static bool frame_from_hex(const char *hex, size_t len, uint8_t f[MELEC_FRAME_LEN])
{
    if (len != MELEC_FRAME_LEN * 2) {
        return false;
    }
    for (int i = 0; i < MELEC_FRAME_LEN; i++) {
        int hi = hex_digit(hex[2 * i]), lo = hex_digit(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        f[i] = (uint8_t)(hi << 4 | lo);
    }
    return f[0] == 0xFC && f[MELEC_FRAME_LEN - 1] == melec_checksum(f);
}

// The enhanced scale: (x - 0x80) / 2; 0 means none.
static float half_scale(uint8_t x)
{
    return x ? (float)((int)x - 0x80) / 2.0f : NAN;
}

static bool sane_temp(float t)
{
    return !isnan(t) && t >= -40 && t <= 60;
}

static void take_settings(const uint8_t *f, melec_status_t *st)
{
    st->have_settings = true;
    st->power = f[8] != 0;
    st->mode_raw = f[9];
    float fine = half_scale(f[16]);
    if (sane_temp(fine)) {
        st->setpoint = fine;
        st->fine_setpoint = true;
    } else {
        st->setpoint = 31.0f - (float)(f[10] & 0x0F) + ((f[10] & 0x10) ? 0.5f : 0.0f);
        st->fine_setpoint = false;
    }
    st->fan_raw = f[11];
    st->vane_v = f[12];
    st->vane_h = f[15] & 0x0F;
}

static void take_temps(const uint8_t *f, melec_status_t *st)
{
    st->have_temps = true;
    float fine = half_scale(f[11]);
    st->room = sane_temp(fine) ? fine : f[8] ? 10.0f + (float)f[8] : NAN;
    // 0x00: no sensor; 0x01: sent while the unit is off.
    st->outdoor = f[10] > 1 ? half_scale(f[10]) : NAN;
    if (!sane_temp(st->outdoor)) {
        st->outdoor = NAN;
    }
}

static void take_caps(const uint8_t *f, melec_status_t *st)
{
    st->caps_known = true;
    st->heat = !(f[12] & 0x02);
    st->has_vane = (f[12] & 0x20) != 0;
    st->has_swing = st->has_vane && (f[12] & 0x40);
    st->dry = !(f[13] & 0x01);
    st->fan_mode = !(f[13] & 0x02);
    st->ext_range = (f[13] & 0x04) != 0;
    st->fan_auto = !(f[13] & 0x10);
    st->outdoor_sensor = (f[14] & 0x20) != 0;
    int raw = ((f[12] & 0x10) >> 2) + ((f[13] & 0x08) >> 2) + ((f[14] & 0x02) >> 1);
    switch (raw) {
    case 1: st->fan_speeds = 1; break;
    case 2: st->fan_speeds = 2; break;
    case 0: st->fan_speeds = 3; break;
    case 4: st->fan_speeds = 4; break;
    default: st->fan_speeds = 5; break;
    }
    if (st->ext_range) {
        st->cool_min = half_scale(f[15]);
        st->cool_max = half_scale(f[16]);
        st->heat_min = half_scale(f[17]);
        st->heat_max = half_scale(f[18]);
        st->auto_min = half_scale(f[19]);
        st->auto_max = half_scale(f[20]);
        bool ok = sane_temp(st->cool_min) && sane_temp(st->cool_max) && st->cool_min < st->cool_max &&
                  sane_temp(st->heat_min) && sane_temp(st->heat_max) && st->heat_min < st->heat_max &&
                  sane_temp(st->auto_min) && sane_temp(st->auto_max) && st->auto_min < st->auto_max;
        if (!ok) {
            st->ext_range = false;
        }
    }
}

static void take_frame(const uint8_t *f, melec_status_t *st)
{
    if (f[1] == 0x7B && f[5] == 0xC9) {
        take_caps(f, st);
        return;
    }
    if (f[1] != 0x62) {
        return;
    }
    switch (f[5]) {
    case 0x02:
        take_settings(f, st);
        break;
    case 0x03:
        take_temps(f, st);
        break;
    case 0x04:
        st->have_error = true;
        st->error_code = (uint16_t)(f[9] << 8 | f[10]);
        break;
    case 0x06:
        st->have_op = true;
        st->operating = f[9] != 0;
        st->power_w = (uint16_t)(f[10] << 8 | f[11]);
        st->energy_100wh = (uint16_t)(f[12] << 8 | f[13]);
        break;
    case 0x09:
        st->have_run = true;
        st->run_flags = f[8];
        st->auto_sub = f[10] & (uint8_t)~0x40;
        break;
    default:
        break;
    }
}

// ---- Reply text ---------------------------------------------------------------

// The text of the first <tag>…</tag> at or after `from`, before `end`.
static const char *tag_text(const char *from, const char *end, const char *tag, size_t *len)
{
    char open[24], close[24];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    const char *a = strstr(from, open);
    if (!a || (end && a >= end)) {
        return NULL;
    }
    a += strlen(open);
    const char *b = strstr(a, close);
    if (!b || (end && b > end)) {
        return NULL;
    }
    *len = (size_t)(b - a);
    return a;
}

static void copy_text(const char *xml, const char *tag, char *out, size_t cap)
{
    size_t n = 0;
    const char *t = tag_text(xml, NULL, tag, &n);
    out[0] = '\0';
    if (t) {
        if (n >= cap) {
            n = cap - 1;
        }
        memcpy(out, t, n);
        out[n] = '\0';
    }
}

// Every <VALUE> inside the section <tag>…</tag> (nested <DATA> included).
static void take_section(const char *xml, const char *tag, melec_status_t *st)
{
    size_t len = 0;
    const char *sec = tag_text(xml, NULL, tag, &len);
    if (!sec) {
        return;
    }
    const char *end = sec + len, *p = sec;
    size_t n;
    const char *v;
    while ((v = tag_text(p, end, "VALUE", &n)) != NULL) {
        uint8_t f[MELEC_FRAME_LEN];
        if (frame_from_hex(v, n, f)) {
            take_frame(f, st);
        } else {
            st->bad_frames++;
        }
        p = v + n;
    }
}

static bool mac_from(const char *text, char out[MELEC_MAC_LEN])
{
    int n = 0;
    for (const char *p = text; *p; p++) {
        if (*p == ':' || *p == '-') {
            continue;
        }
        if (hex_digit(*p) < 0 || n >= 12) {
            return false;
        }
        out[n++] = (char)tolower((unsigned char)*p);
    }
    out[n] = '\0';
    return n == 12;
}

bool melec_status_parse(const char *xml, melec_status_t *st)
{
    memset(st, 0, sizeof(*st));
    st->setpoint = st->room = st->outdoor = NAN;
    st->error_code = 0x8000;
    if (!xml || !strstr(xml, "<LSV>")) {
        return false;
    }
    char mac[32];
    copy_text(xml, "MAC", mac, sizeof(mac));
    if (!mac_from(mac, st->mac)) {
        st->mac[0] = '\0';
        return false;
    }
    copy_text(xml, "SERIAL", st->serial, sizeof(st->serial));
    copy_text(xml, "APP_VER", st->app_ver, sizeof(st->app_ver));
    char rssi[8];
    copy_text(xml, "RSSI", rssi, sizeof(rssi));
    st->rssi = rssi[0] ? (int)strtol(rssi, NULL, 10) : 0;
    take_section(xml, "PROFILECODE", st);
    take_section(xml, "CODE", st);
    return true;
}

void melec_status_merge(melec_status_t *into, const melec_status_t *from)
{
    melec_status_t m = *into;
    memcpy(m.mac, from->mac, sizeof(m.mac));
    if (from->serial[0]) {
        memcpy(m.serial, from->serial, sizeof(m.serial));
    }
    if (from->app_ver[0]) {
        memcpy(m.app_ver, from->app_ver, sizeof(m.app_ver));
    }
    if (from->rssi) {
        m.rssi = from->rssi;
    }
    if (from->caps_known) {
        m.caps_known = true;
        m.heat = from->heat;
        m.dry = from->dry;
        m.fan_mode = from->fan_mode;
        m.fan_auto = from->fan_auto;
        m.has_vane = from->has_vane;
        m.has_swing = from->has_swing;
        m.outdoor_sensor = from->outdoor_sensor;
        m.ext_range = from->ext_range;
        m.fan_speeds = from->fan_speeds;
        m.cool_min = from->cool_min;
        m.cool_max = from->cool_max;
        m.heat_min = from->heat_min;
        m.heat_max = from->heat_max;
        m.auto_min = from->auto_min;
        m.auto_max = from->auto_max;
    }
    if (from->have_settings) {
        m.have_settings = true;
        m.power = from->power;
        m.mode_raw = from->mode_raw;
        m.setpoint = from->setpoint;
        m.fine_setpoint = from->fine_setpoint;
        m.fan_raw = from->fan_raw;
        m.vane_v = from->vane_v;
        m.vane_h = from->vane_h;
    }
    if (from->have_temps) {
        m.have_temps = true;
        m.room = from->room;
        m.outdoor = from->outdoor;
    }
    if (from->have_error) {
        m.have_error = true;
        m.error_code = from->error_code;
    }
    if (from->have_op) {
        m.have_op = true;
        m.operating = from->operating;
        m.power_w = from->power_w;
        m.energy_100wh = from->energy_100wh;
    }
    if (from->have_run) {
        m.have_run = true;
        m.run_flags = from->run_flags;
        m.auto_sub = from->auto_sub;
    }
    m.bad_frames = from->bad_frames;
    *into = m;
}

// ---- Mapping --------------------------------------------------------------------

kb_mode_t melec_mode_from_raw(uint8_t raw)
{
    // 8 is auto; 0x19 and 0x1b (and 0x21, 0x23 in another vendor's cloud)
    // are auto while heating or cooling; 9..11 heat, dry and cool with
    // i-See on.
    if (raw == 0 || raw == 8 || (raw & 0x30)) {
        return KB_MODE_AUTO;
    }
    switch (raw & 0x07) {
    case 1: return KB_MODE_HEAT;
    case 2: return KB_MODE_DRY;
    case 3: return KB_MODE_COOL;
    case 7: return KB_MODE_FAN;
    default: return KB_MODE_AUTO;
    }
}

static uint8_t mode_to_raw(uint8_t m)
{
    switch (m) {
    case KB_MODE_HEAT: return 1;
    case KB_MODE_DRY: return 2;
    case KB_MODE_COOL: return 3;
    case KB_MODE_FAN: return 7;
    default: return 8;
    }
}

int melec_fan_values(uint8_t speeds, bool *quiet, uint8_t out[5])
{
    // Five speeds are quiet and four levels (1, then 2, 3, 5, 6); three are
    // 2, 3, 5 (both seen); four and two are inferred.
    static const uint8_t five[] = {1, 2, 3, 5, 6}, four[] = {2, 3, 5, 6}, three[] = {2, 3, 5}, two[] = {2, 5};
    const uint8_t *v = five;
    int n = 5;
    *quiet = false;
    switch (speeds) {
    case 1: return 0;
    case 2: v = two; n = 2; break;
    case 3: v = three; n = 3; break;
    case 4: v = four; n = 4; break;
    default: *quiet = true; break;
    }
    memcpy(out, v, (size_t)n);
    return n;
}

static uint8_t speeds_of(const melec_status_t *st)
{
    return st->caps_known ? st->fan_speeds : 5;
}

static uint8_t fan_to_kb(const melec_status_t *st)
{
    if (st->fan_raw == 0) {
        return KB_FAN_AUTO;
    }
    bool quiet;
    uint8_t v[5];
    int n = melec_fan_values(speeds_of(st), &quiet, v);
    int best = -1, dist = 99;
    for (int i = 0; i < n; i++) {
        int d = v[i] > st->fan_raw ? v[i] - st->fan_raw : st->fan_raw - v[i];
        if (d < dist) {
            dist = d;
            best = i;
        }
    }
    if (best < 0) {
        return KB_FAN_AUTO;
    }
    if (quiet) {
        return best == 0 ? (uint8_t)KB_FAN_QUIET : KB_FAN_LEVEL(best);
    }
    return KB_FAN_LEVEL(best + 1);
}

static int fan_from_kb(const melec_status_t *st, uint8_t fan)
{
    if (fan == KB_FAN_AUTO) {
        return st->caps_known && !st->fan_auto ? -1 : 0;
    }
    bool quiet;
    uint8_t v[5];
    int n = melec_fan_values(speeds_of(st), &quiet, v);
    int i;
    if (fan == KB_FAN_QUIET) {
        i = quiet ? 0 : -1;
    } else {
        i = fan - KB_FAN_L1 + (quiet ? 1 : 0);
    }
    return i >= 0 && i < n ? v[i] : -1;
}

static void range_for(const melec_status_t *st, kb_mode_t m, float *lo, float *hi)
{
    *lo = 16;
    *hi = 31;
    if (!st->caps_known || !st->ext_range) {
        return;
    }
    switch (m) {
    case KB_MODE_HEAT: *lo = st->heat_min; *hi = st->heat_max; break;
    case KB_MODE_AUTO: *lo = st->auto_min; *hi = st->auto_max; break;
    default: *lo = st->cool_min; *hi = st->cool_max; break;
    }
}

void melec_to_kb(const melec_status_t *st, bool wide_vane, kb_state_t *state, kb_caps_t *caps)
{
    bool known = st->caps_known;
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL);
    if (!known || st->heat) {
        caps->modes |= KB_MODE_BIT(KB_MODE_HEAT);
    }
    if (!known || st->dry) {
        caps->modes |= KB_MODE_BIT(KB_MODE_DRY);
    }
    if (!known || st->fan_mode) {
        caps->modes |= KB_MODE_BIT(KB_MODE_FAN);
    }
    float lo = 16, hi = 31;
    if (known && st->ext_range) {
        lo = fminf(st->cool_min, st->auto_min);
        hi = fmaxf(st->cool_max, st->auto_max);
        if (st->heat) {
            lo = fminf(lo, st->heat_min);
            hi = fmaxf(hi, st->heat_max);
        }
    }
    caps->setpoint_min = lo;
    caps->setpoint_max = hi;
    caps->setpoint_step = st->fine_setpoint ? 0.5f : 1.0f;

    bool quiet;
    uint8_t v[5];
    int n = melec_fan_values(speeds_of(st), &quiet, v);
    caps->fan_auto = !known || st->fan_auto;
    caps->fan_quiet = quiet;
    caps->fan_levels = (uint8_t)(quiet ? n - 1 : n);
    caps->fan_control = caps->fan_auto || n > 0;
    caps->swing_v = !known || st->has_swing;
    caps->swing_h = wide_vane;
    caps->room_temp = st->have_temps && !isnan(st->room);
    caps->outdoor_temp = known ? st->outdoor_sensor : !isnan(st->outdoor);

    if (st->have_settings) {
        state->power = st->power;
        state->mode = (uint8_t)melec_mode_from_raw(st->mode_raw);
        for (int m = 0; m < KB_MODE_COUNT; m++) {
            state->setpoint[m] = m == KB_MODE_FAN ? NAN : st->setpoint;
        }
        state->fan = fan_to_kb(st);
        state->swing_v = st->vane_v == 7;
        state->swing_h = st->vane_h == 12;
    }
    state->room_temp = st->room;
    state->outdoor_temp = caps->outdoor_temp ? st->outdoor : NAN;
    if (st->have_op) {
        state->compressor = st->operating ? KB_COMPRESSOR_RUNNING : KB_COMPRESSOR_STOPPED;
        state->power_w = st->power_w;
    }
}

// ---- Commands -------------------------------------------------------------------

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

uint16_t melec_command(const melec_status_t *cur, const kb_change_t *chg, uint8_t vane_fixed, uint8_t hvane_fixed,
                       char *out, size_t cap, melec_status_t *after)
{
    uint8_t f[MELEC_FRAME_LEN] = {0xFC, 0x41, 0x01, 0x30, 0x10, 0x01};
    uint8_t flags6 = 0, flags7 = 0x02;
    uint16_t done = 0;
    *after = *cur;
    // Fields without their flag carry the current values, which the unit
    // ignores; the lock (byte 16) is never written.
    f[8] = cur->power ? 1 : 0;
    f[9] = cur->mode_raw;
    f[11] = cur->fan_raw;
    f[12] = cur->vane_v;
    f[18] = cur->vane_h;
    kb_mode_t after_mode = melec_mode_from_raw(cur->mode_raw);

    if (chg->mask & KB_CHG_POWER) {
        flags6 |= 0x01;
        f[8] = chg->power ? 1 : 0;
        after->power = chg->power;
        done |= KB_CHG_POWER;
    }
    if ((chg->mask & KB_CHG_MODE) && chg->mode < KB_MODE_COUNT) {
        flags6 |= 0x02;
        after_mode = (kb_mode_t)chg->mode;
        f[9] = mode_to_raw(chg->mode);
        after->mode_raw = f[9];
        done |= KB_CHG_MODE;
    }
    float t = cur->setpoint;
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint) && after_mode != KB_MODE_FAN &&
        (chg->setpoint_mode < 0 || chg->setpoint_mode == (int8_t)after_mode || after_mode == KB_MODE_AUTO)) {
        float lo, hi;
        range_for(cur, after_mode == KB_MODE_DRY ? KB_MODE_COOL : after_mode, &lo, &hi);
        t = clampf(chg->setpoint, lo, hi);
        t = cur->fine_setpoint ? roundf(t * 2) / 2 : roundf(t);
        flags6 |= 0x04;
        after->setpoint = t;
        done |= KB_CHG_SETPOINT;
    }
    if (!isnan(t)) {
        f[10] = (uint8_t)(31 - (int)clampf(t, 16, 31));
        f[19] = cur->fine_setpoint ? (uint8_t)(0x80 + (int)lroundf(t * 2)) : 0;
    }
    if (chg->mask & KB_CHG_FAN) {
        int raw = fan_from_kb(cur, chg->fan);
        if (raw >= 0) {
            flags6 |= 0x08;
            f[11] = (uint8_t)raw;
            after->fan_raw = f[11];
            done |= KB_CHG_FAN;
        }
    }
    if (chg->mask & KB_CHG_SWING_V) {
        flags6 |= 0x10;
        f[12] = chg->swing_v ? 7 : (vane_fixed <= 5 ? vane_fixed : 0);
        after->vane_v = f[12];
        done |= KB_CHG_SWING_V;
    }
    if (chg->mask & KB_CHG_SWING_H) {
        flags7 |= 0x01;
        f[18] = chg->swing_h ? 12 : (hvane_fixed <= 9 ? hvane_fixed : 0);
        after->vane_h = f[18];
        done |= KB_CHG_SWING_H;
    }
    if (!done) {
        return 0;
    }
    f[6] = flags6;
    f[7] = flags7;
    f[20] = 0x41;
    f[21] = melec_checksum(f);
    char hex[MELEC_FRAME_LEN * 2 + 1];
    for (int i = 0; i < MELEC_FRAME_LEN; i++) {
        snprintf(hex + 2 * i, 3, "%02x", f[i]);
    }
    int n = snprintf(out, cap, "<CSV><CODE><VALUE>%s</VALUE></CODE></CSV>", hex);
    return n > 0 && (size_t)n < cap ? done : 0;
}

bool melec_status_overlay(melec_status_t *st, const melec_status_t *sent, uint16_t mask)
{
    bool shown = true;
    if (mask & KB_CHG_POWER) {
        shown &= st->power == sent->power;
        st->power = sent->power;
    }
    if (mask & KB_CHG_MODE) {
        shown &= melec_mode_from_raw(st->mode_raw) == melec_mode_from_raw(sent->mode_raw);
        st->mode_raw = sent->mode_raw;
    }
    if (mask & KB_CHG_SETPOINT) {
        shown &= !isnan(st->setpoint) && fabsf(st->setpoint - sent->setpoint) < 0.26f;
        st->setpoint = sent->setpoint;
    }
    if (mask & KB_CHG_FAN) {
        shown &= st->fan_raw == sent->fan_raw;
        st->fan_raw = sent->fan_raw;
    }
    if (mask & KB_CHG_SWING_V) {
        shown &= st->vane_v == sent->vane_v;
        st->vane_v = sent->vane_v;
    }
    if (mask & KB_CHG_SWING_H) {
        shown &= st->vane_h == sent->vane_h;
        st->vane_h = sent->vane_h;
    }
    return shown;
}
