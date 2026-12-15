// SPDX-License-Identifier: GPL-3.0-or-later
//
// SkyFi codec.

#include "daikin_skyfi_codec.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// acmode: 1 auto (3 and 9 are auto while heating or cooling), 2 heat,
// 4 dry, 8 cool, 16 fan.
static int mode_from_acmode(const char *v)
{
    if (!v) {
        return -1;
    }
    if (!strcmp(v, "1") || !strcmp(v, "3") || !strcmp(v, "9")) {
        return KB_MODE_AUTO;
    }
    if (!strcmp(v, "2")) {
        return KB_MODE_HEAT;
    }
    if (!strcmp(v, "4")) {
        return KB_MODE_DRY;
    }
    if (!strcmp(v, "8")) {
        return KB_MODE_COOL;
    }
    if (!strcmp(v, "16")) {
        return KB_MODE_FAN;
    }
    return -1;
}

static const char *const ACMODE[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = "1", [KB_MODE_COOL] = "8", [KB_MODE_HEAT] = "2", [KB_MODE_DRY] = "4", [KB_MODE_FAN] = "16",
};

// fanflags=3 marks the automatic speed, which set.cgi takes as speed + 4.
#define FANFLAGS_AUTO "3"
#define AUTO_OFFSET 4

bool skyfi_is_state(const dk_kv_t *kv)
{
    return dk_kv_get(kv, "opmode") != NULL;
}

void skyfi_fill(const dk_kv_t *kv, kb_state_t *st, kb_caps_t *caps)
{
    kb_caps_init(caps);
    caps->modes = KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                  KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN);
    caps->fan_control = true;
    caps->fan_auto = true;
    caps->fan_quiet = false;
    caps->fan_levels = 3;
    caps->setpoint_min = 10.0f;
    caps->setpoint_max = 32.0f;
    caps->setpoint_step = 1.0f;

    st->power = dk_kv_is(kv, "opmode", "1");
    int mode = mode_from_acmode(dk_kv_get(kv, "acmode"));
    st->mode = mode >= 0 ? (uint8_t)mode : KB_MODE_AUTO;
    float v;
    // One setpoint for every mode that has one.
    float sp = dk_kv_num(kv, "settemp", &v) ? v : NAN;
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        st->setpoint[m] = m == KB_MODE_FAN ? NAN : sp;
    }
    if (dk_kv_is(kv, "fanflags", FANFLAGS_AUTO)) {
        st->fan = KB_FAN_AUTO;
    } else {
        const char *f = dk_kv_get(kv, "fanspeed");
        st->fan = f && f[0] >= '1' && f[0] <= '3' && !f[1] ? KB_FAN_LEVEL(f[0] - '0') : KB_FAN_AUTO;
    }
    st->swing_v = false;
    st->swing_h = false;
    st->room_temp = dk_kv_num(kv, "roomtemp", &v) ? v : NAN;
    caps->room_temp = !isnan(st->room_temp);
    st->outdoor_temp = dk_kv_num(kv, "outsidetemp", &v) ? v : NAN;
    caps->outdoor_temp = dk_kv_get(kv, "outsidetemp") != NULL;
    st->humidity = NAN;
    caps->humidity = false;
    st->compressor = KB_COMPRESSOR_UNKNOWN;
    st->features = 0;
    st->power_w = NAN;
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

int skyfi_build_set(const dk_kv_t *cur, const kb_change_t *chg, char *query, size_t cap, char *why, size_t why_len)
{
    if (why && why_len) {
        why[0] = '\0';
    }
    if (!cap) {
        return -1;
    }
    query[0] = '\0';
    const char *o_p = NULL, *o_m = NULL, *o_f = NULL;
    char t[16] = "";
    char f[4] = "";
    bool any = false;
    if (chg->mask & KB_CHG_POWER) {
        o_p = chg->power ? "1" : "0";
        any = true;
    }
    if (chg->mask & KB_CHG_MODE) {
        if (chg->mode < KB_MODE_COUNT) {
            o_m = ACMODE[chg->mode];
            // Off is the power alone, so choosing a mode switches the
            // unit on, as the reference behaviour does.
            if (!o_p) {
                o_p = "1";
            }
            any = true;
        } else {
            note(why, why_len, "unknown mode");
        }
    }
    if ((chg->mask & KB_CHG_SETPOINT) && !isnan(chg->setpoint)) {
        if (chg->setpoint_mode == KB_MODE_FAN) {
            note(why, why_len, "the unit has no fan setpoint");
        } else {
            // Whole degrees.
            snprintf(t, sizeof(t), "%.1f", (double)floorf(chg->setpoint + 0.5f));
            any = true;
        }
    }
    if (chg->mask & KB_CHG_FAN) {
        if (chg->fan == KB_FAN_AUTO) {
            o_f = "auto";
        } else {
            int level = chg->fan == KB_FAN_QUIET ? 1 : chg->fan - KB_FAN_L1 + 1;
            if (level > 3) {
                level = 3;
            }
            snprintf(f, sizeof(f), "%d", level);
            o_f = f;
        }
        any = true;
    }
    if (chg->mask & (KB_CHG_SWING_V | KB_CHG_SWING_H)) {
        note(why, why_len, "the unit has no swing");
    }
    if (chg->mask & KB_CHG_FEATURES) {
        note(why, why_len, "the unit has no special modes");
    }
    if (chg->mask & KB_CHG_TARGET_HUMIDITY) {
        note(why, why_len, "the unit has no target humidity");
    }
    if (!any) {
        return 0;
    }

    const char *power = o_p ? o_p : dk_kv_get(cur, "opmode");
    if (!power) {
        return -1;
    }
    if (strcmp(power, "0") == 0) {
        // Off is the power alone.
        return dk_query_append(query, cap, "p", "0") ? (int)strlen(query) : -1;
    }
    const char *settemp = t[0] ? t : dk_kv_get(cur, "settemp");
    const char *acmode = o_m ? o_m : dk_kv_get(cur, "acmode");
    if (!settemp || !acmode) {
        return -1;
    }
    // The current speed, + 4 while automatic; "auto" keeps the speed.
    const char *speed = dk_kv_get(cur, "fanspeed");
    if (!speed) {
        speed = "1";
    }
    bool automatic = (dk_kv_is(cur, "fanflags", FANFLAGS_AUTO) && !o_f) || (o_f && strcmp(o_f, "auto") == 0);
    const char *fan = o_f && strcmp(o_f, "auto") != 0 ? o_f : speed;
    char fv[16];
    if (automatic) {
        snprintf(fv, sizeof(fv), "%d", atoi(fan) + AUTO_OFFSET);
    } else {
        snprintf(fv, sizeof(fv), "%s", fan);
    }
    if (!dk_query_append(query, cap, "p", power) || !dk_query_append(query, cap, "t", settemp) ||
        !dk_query_append(query, cap, "f", fv) || !dk_query_append(query, cap, "m", acmode)) {
        return -1;
    }
    return (int)strlen(query);
}
