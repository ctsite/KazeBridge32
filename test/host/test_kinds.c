// SPDX-License-Identifier: GPL-3.0-or-later

#include "check.h"
#include "kb_kinds.h"

static void test_merge(void)
{
    kb_change_t a, b;
    kb_change_init(&a);
    kb_change_init(&b);
    a.mask = KB_CHG_POWER;
    a.power = true;
    b.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    b.mode = KB_MODE_COOL;
    b.setpoint = 25.5f;
    kb_change_merge(&a, &b);
    CHECK_INT(a.mask, KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT);
    CHECK(a.power);
    CHECK_INT(a.mode, KB_MODE_COOL);
    CHECK_FLOAT(a.setpoint, 25.5);

    kb_change_t f1, f2;
    kb_change_init(&f1);
    kb_change_init(&f2);
    f1.mask = KB_CHG_FEATURES;
    f1.feature_mask = KB_FEAT_ECONO | KB_FEAT_LED;
    f1.feature_values = KB_FEAT_ECONO;
    f2.mask = KB_CHG_FEATURES;
    f2.feature_mask = KB_FEAT_LED;
    f2.feature_values = KB_FEAT_LED;
    kb_change_merge(&f1, &f2);
    CHECK_INT(f1.feature_mask, KB_FEAT_ECONO | KB_FEAT_LED);
    CHECK_INT(f1.feature_values, KB_FEAT_ECONO | KB_FEAT_LED);
}

static void test_apply_and_activity(void)
{
    kb_state_t st;
    kb_state_init(&st);
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &st), KB_ACT_OFF);
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT;
    c.power = true;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 22;
    kb_state_apply(&st, &c);
    CHECK_FLOAT(kb_state_setpoint(&st), 22);
    st.room_temp = 20;
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &st), KB_ACT_HEATING);
    st.compressor = KB_COMPRESSOR_STOPPED;
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &st), KB_ACT_IDLE);
    // A ventilator or a fan moves air whatever its mode index says.
    CHECK_INT(kb_activity(KB_KIND_VENTILATOR, &st), KB_ACT_FAN);
    CHECK_INT(kb_activity(KB_KIND_FAN, &st), KB_ACT_FAN);
    st.power = false;
    CHECK_INT(kb_activity(KB_KIND_VENTILATOR, &st), KB_ACT_OFF);
    CHECK_INT(kb_activity(KB_KIND_FAN, &st), KB_ACT_OFF);
}

static void test_names(void)
{
    CHECK_STR(kb_kind_name(KB_KIND_AIR_PURIFIER), "air_purifier");
    CHECK_INT(kb_kind_from_name("dehumidifier"), KB_KIND_DEHUMIDIFIER);
    CHECK_STR(kb_kind_name(KB_KIND_VENTILATOR), "ventilator");
    CHECK_INT(kb_kind_from_name("ventilator"), KB_KIND_VENTILATOR);
    // Stored names: a new kind is appended after the others.
    CHECK_STR(kb_kind_name(KB_KIND_FAN), "fan");
    CHECK_INT(kb_kind_from_name("fan"), KB_KIND_FAN);
    CHECK_INT(KB_KIND_FAN, 5);
    CHECK_STR(kb_kind_name((kb_kind_t)99), "unknown");
    CHECK_INT(kb_mode_from_name("dry"), KB_MODE_DRY);
    CHECK_INT(kb_fan_from_name("3"), KB_FAN_L3);
    CHECK_INT(kb_feature_from_name("led"), KB_FEAT_LED);
    kb_caps_t caps;
    kb_caps_init(&caps);
    caps.setpoint_min = 18;
    caps.setpoint_max = 30;
    caps.setpoint_step = 1;
    CHECK_FLOAT(kb_caps_clamp_setpoint(&caps, 25.4f), 25);
    CHECK_FLOAT(kb_caps_clamp_setpoint(&caps, 12), 18);
}

int main(void)
{
    test_merge();
    test_apply_and_activity();
    test_names();
    return check_done();
}
