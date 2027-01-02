// SPDX-License-Identifier: GPL-3.0-or-later

#include <math.h>

#include "check.h"
#include "kb_kinds.h"
#include "kb_platform.h"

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

    // A target waits for the last of a run of values, but not forever.
    kb_change_t t;
    kb_change_init(&t);
    t.mask = KB_CHG_SETPOINT;
    CHECK_INT(kb_change_due(&t, 1000, 1000), 1000 + KB_SETTLE_MS);
    CHECK_INT(kb_change_due(&t, 1000, 2100), 2100 + KB_SETTLE_MS);
    CHECK_INT(kb_change_due(&t, 1000, 3900), 1000 + KB_SETTLE_MAX_MS);
    t.mask = KB_CHG_SETPOINT | KB_CHG_TARGET_HUMIDITY;
    CHECK_INT(kb_change_due(&t, 1000, 1000), 1000 + KB_SETTLE_MS);
    // Everything else is due at once, and takes a waiting target with it.
    static const uint32_t now[] = {KB_CHG_POWER, KB_CHG_MODE, KB_CHG_FAN, KB_CHG_SWING_V, KB_CHG_SWING_H, KB_CHG_FEATURES};
    for (size_t i = 0; i < sizeof(now) / sizeof(now[0]); i++) {
        t.mask = now[i];
        CHECK(kb_change_due(&t, 1000, 2000) <= 2000);
        t.mask = now[i] | KB_CHG_SETPOINT;
        CHECK(kb_change_due(&t, 1000, 2000) <= 2000);
    }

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
    kb_caps_t air = caps;
    air.modes = 0;
    CHECK(!kb_caps_air_only(&air));
    air.modes = KB_MODE_BIT(KB_MODE_FAN) | KB_MODE_BIT(KB_MODE_DRY);
    CHECK(kb_caps_air_only(&air));
    air.modes |= KB_MODE_BIT(KB_MODE_HEAT);
    CHECK(!kb_caps_air_only(&air));
}

// A unit with no choice stored shows what 0.5.0 showed, so accessories
// already paired keep their services; choices and an integration's own
// default change only what the unit has.
static void test_show(void)
{
    kb_caps_t c;
    kb_caps_init(&c);
    c.room_temp = c.outdoor_temp = c.humidity = true;
    CHECK_INT(kb_show_effective(KB_KIND_CLIMATE, &c, 0, 0), KB_SHOW_OUTDOOR);
    CHECK_INT(kb_show_available(KB_KIND_CLIMATE, &c), KB_SHOW_OUTDOOR | KB_SHOW_HUMIDITY);
    CHECK_INT(kb_show_effective(KB_KIND_FAN, &c, 0, 0), KB_SHOW_OUTDOOR | KB_SHOW_TEMP);
    CHECK_INT(kb_show_effective(KB_KIND_VENTILATOR, &c, 0, 0), KB_SHOW_OUTDOOR | KB_SHOW_TEMP);
    CHECK_INT(kb_show_effective(KB_KIND_DEHUMIDIFIER, &c, 0, 0), 0);
    CHECK_INT(kb_show_available(KB_KIND_DEHUMIDIFIER, &c), KB_SHOW_OUTDOOR | KB_SHOW_TEMP);
    kb_caps_init(&c);
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &c, 0, 0), 0);
    c.pm25 = true;
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &c, 0, 0), KB_SHOW_AIR);
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &c, 0, KB_SHOW_AIR), 0);
    // A choice for a part the unit lacks changes nothing.
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &c, KB_SHOW_NIGHT, 0), KB_SHOW_AIR);
    c.features = KB_FEAT_NIGHT | KB_FEAT_FOCUS;
    c.room_temp = c.humidity = true;
    c.show_default_set = true;
    c.show_default = KB_SHOW_TEMP | KB_SHOW_HUMIDITY | KB_SHOW_AIR;
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &c, KB_SHOW_NIGHT, KB_SHOW_HUMIDITY),
              KB_SHOW_TEMP | KB_SHOW_AIR | KB_SHOW_NIGHT);
    CHECK_INT(kb_show_from_name("focus"), KB_SHOW_FOCUS);
    CHECK_STR(kb_show_name(KB_SHOW_MONITOR), "monitor");
    CHECK_INT(kb_show_from_name("nope"), 0);
    CHECK_INT(kb_fan_from_name("10"), KB_FAN_L10);
    CHECK_STR(kb_fan_name(KB_FAN_LEVEL(7)), "7");
    CHECK_INT(kb_feature_from_name("monitor"), KB_FEAT_MONITOR);

    // Matter shows only the outdoor temperature, and only once the person
    // turned it on: a paired home gets nothing new from an update, and a
    // choice made with HomeKit carries over.
    kb_platform_t hk = {.id = "homekit"};
    kb_platform_t mt = {.id = "matter", .parts = KB_SHOW_OUTDOOR, .parts_opt_in = KB_SHOW_OUTDOOR, .parts_max = 8};
    kb_caps_init(&c);
    c.outdoor_temp = c.humidity = true;
    CHECK_INT(kb_platform_parts(&hk, KB_KIND_CLIMATE, &c, 0, 0), KB_SHOW_OUTDOOR);
    CHECK_INT(kb_platform_parts(NULL, KB_KIND_CLIMATE, &c, 0, 0), KB_SHOW_OUTDOOR);
    CHECK_INT(kb_platform_parts(&mt, KB_KIND_CLIMATE, &c, 0, 0), 0);
    CHECK_INT(kb_platform_parts(&mt, KB_KIND_CLIMATE, &c, KB_SHOW_OUTDOOR | KB_SHOW_HUMIDITY, 0), KB_SHOW_OUTDOOR);
    CHECK_INT(kb_platform_parts(&mt, KB_KIND_CLIMATE, &c, 0, KB_SHOW_OUTDOOR), 0);
    CHECK_INT(kb_platform_parts(&hk, KB_KIND_CLIMATE, &c, KB_SHOW_HUMIDITY, KB_SHOW_OUTDOOR), KB_SHOW_HUMIDITY);
}

// A meter that starts again, rolls over or misreads still gives a total
// that only grows.
static void test_meter(void)
{
    kb_meter_t m;
    kb_meter_init(&m);
    CHECK(isnan(kb_meter_total(&m, NAN)));
    CHECK_FLOAT(kb_meter_total(&m, 1520300), 1520300);
    CHECK_FLOAT(kb_meter_total(&m, 1520400), 1520400);
    // A small drop is a misreading: the total stands, and so does the meter.
    CHECK_FLOAT(kb_meter_total(&m, 1520200), 1520400);
    CHECK_FLOAT(kb_meter_total(&m, 1520500), 1520500);
    // A rollover at 9999.9 kWh: what was counted is kept.
    CHECK_FLOAT(kb_meter_total(&m, 9999900), 9999900);
    CHECK_FLOAT(kb_meter_total(&m, 100), 9999900 + 100);
    CHECK_FLOAT(kb_meter_total(&m, 2000), 9999900 + 2000);
    // A meter that counts per run starts each run from zero.
    kb_meter_init(&m);
    CHECK_FLOAT(kb_meter_total(&m, 500), 500);
    CHECK_FLOAT(kb_meter_total(&m, 1250), 1250);
    CHECK_FLOAT(kb_meter_total(&m, 0), 1250);
    CHECK_FLOAT(kb_meter_total(&m, 250), 1500);
    // No reading leaves the total as it was.
    CHECK_FLOAT(kb_meter_total(&m, NAN), 1500);
    CHECK_FLOAT(kb_meter_total(&m, -1), 1500);
    kb_state_t st;
    kb_state_init(&st);
    CHECK(isnan(st.energy_wh) && isnan(st.energy_today_wh) && isnan(st.energy_month_wh));
}

int main(void)
{
    test_meter();
    test_merge();
    test_apply_and_activity();
    test_names();
    test_show();
    return check_done();
}
