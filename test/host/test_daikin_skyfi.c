// SPDX-License-Identifier: GPL-3.0-or-later
//
// SkyFi: state replies and set.cgi parameters.

#include <math.h>
#include <stdlib.h>

#include "check.h"
#include "daikin_skyfi_codec.h"

typedef struct {
    char *text;
    dk_kv_t kv;
} doc_t;

static void load(doc_t *d, const char *name)
{
    char path[128];
    size_t len;
    snprintf(path, sizeof(path), "fixtures/daikin/%s", name);
    d->text = check_read_file(path, &len);
    CHECK(d->text != NULL);
    if (!d->text) {
        d->text = calloc(1, 1);
    }
    dk_kv_parse(d->text, '&', &d->kv);
}

static int build(const dk_kv_t *cur, const kb_change_t *chg, char *q, size_t cap, char *why)
{
    return skyfi_build_set(cur, chg, q, cap, why, 128);
}

static void test_state(void)
{
    doc_t on, off;
    load(&on, "skyfi_ac.txt");
    load(&off, "skyfi_ac_auto_fan.txt");
    CHECK(skyfi_is_state(&on.kv));
    kb_state_t st;
    kb_caps_t c;
    kb_state_init(&st);
    skyfi_fill(&on.kv, &st, &c);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 24);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 24);
    CHECK(isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_INT(st.fan, KB_FAN_LEVEL(3));
    CHECK_FLOAT(st.room_temp, 23);
    CHECK_FLOAT(st.outdoor_temp, 0);
    CHECK(c.outdoor_temp);
    CHECK_INT(c.modes, 0x1F);
    CHECK_INT(c.fan_levels, 3);
    CHECK(c.fan_auto && !c.fan_quiet);
    CHECK(!c.swing_v && !c.swing_h);
    CHECK_FLOAT(c.setpoint_step, 1);

    skyfi_fill(&off.kv, &st, &c);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(isnan(st.outdoor_temp));
    CHECK(!c.outdoor_temp);

    char text[] = "ret=OK";
    dk_kv_t kv;
    dk_kv_parse(text, '&', &kv);
    CHECK(!skyfi_is_state(&kv));
    char modes[] = "opmode=1&acmode=9";
    dk_kv_parse(modes, '&', &kv);
    skyfi_fill(&kv, &st, &c);
    CHECK_INT(st.mode, KB_MODE_AUTO);
    CHECK(isnan(st.setpoint[KB_MODE_COOL]));
    free(on.text);
    free(off.text);
}

static void test_set(void)
{
    doc_t on, off;
    load(&on, "skyfi_ac.txt");
    load(&off, "skyfi_ac_auto_fan.txt");
    kb_change_t chg;
    char q[128];
    char why[128];

    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 22.5f;
    chg.setpoint_mode = -1;
    CHECK(build(&on.kv, &chg, q, sizeof(q), why) > 0);
    CHECK_STR(q, "p=1&t=23.0&f=3&m=8");

    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_AUTO;
    build(&on.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=24.0&f=7&m=8");
    chg.fan = KB_FAN_L1;
    build(&on.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=24.0&f=1&m=8");
    chg.fan = KB_FAN_L5;
    build(&on.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=24.0&f=3&m=8");

    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = false;
    build(&on.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=0");

    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_HEAT;
    build(&on.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=24.0&f=3&m=2");

    // Off, automatic fan: power on keeps the automatic speed (+4).
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = true;
    build(&off.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=21.0&f=6&m=2");
    // A mode switches the unit on.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_COOL;
    build(&off.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=1&t=21.0&f=6&m=8");
    // Unless it is switched off in the same change.
    chg.mask = KB_CHG_MODE | KB_CHG_POWER;
    chg.power = false;
    build(&off.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=0");
    // A setpoint alone while off: only the power.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 25;
    chg.setpoint_mode = -1;
    build(&off.kv, &chg, q, sizeof(q), why);
    CHECK_STR(q, "p=0");

    // Nothing SkyFi has.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V | KB_CHG_FEATURES;
    chg.feature_mask = KB_FEAT_ECONO;
    CHECK_INT(build(&on.kv, &chg, q, sizeof(q), why), 0);
    CHECK_STR(why, "the unit has no swing; the unit has no special modes");

    // A state without what the write needs.
    char partial[] = "opmode=1&acmode=8";
    dk_kv_t kv;
    dk_kv_parse(partial, '&', &kv);
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_L2;
    CHECK_INT(build(&kv, &chg, q, sizeof(q), why), -1);
    free(on.text);
    free(off.text);
}

int main(void)
{
    test_state();
    test_set();
    return check_done();
}
