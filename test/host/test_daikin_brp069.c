// SPDX-License-Identifier: GPL-3.0-or-later
//
// BRP069 and AirBase: control info to state, full-state writes, the
// half-degree retry, special modes.

#include <math.h>
#include <stdlib.h>

#include "check.h"
#include "daikin_brp069_codec.h"

// A fixture parsed in place; the text stays alive with the kv.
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
    dk_kv_parse(d->text, ',', &d->kv);
}

static void from_string(doc_t *d, const char *text)
{
    d->text = strdup(text);
    dk_kv_parse(d->text, ',', &d->kv);
}

static void unload(doc_t *d)
{
    free(d->text);
    d->text = NULL;
}

static void query_of(brp_dialect_t dialect, const dk_kv_t *ctrl, const brp_params_t *ovr, char *out, size_t cap)
{
    brp_params_t params;
    CHECK_INT(brp_build(dialect, ctrl, ovr, &params), 0);
    CHECK(brp_query(&params, out, cap) > 0);
}

static void test_fill(void)
{
    doc_t basic, model, ctrl, sensor;
    load(&basic, "brp069_basic_info.txt");
    load(&model, "brp069_model_info.txt");
    load(&ctrl, "brp069_control_info.txt");
    load(&sensor, "brp069_sensor_info.txt");
    brp_static_t s;
    brp_static_from(BRP_BRP069, &basic.kv, &model.kv, &s);
    CHECK_STR(s.mac, "001122334477");
    CHECK_STR(s.firmware, "1.2.51");
    CHECK_STR(s.model, "aircon");    // model_info NOTSUPPORT: basic_info type
    CHECK(s.led_known && s.led_on);

    kb_state_t st;
    kb_caps_t c;
    bool seen = false;
    kb_state_init(&st);
    brp_fill(BRP_BRP069, &ctrl.kv, &sensor.kv, &s, BRP_STEP_UNKNOWN, &seen, &st, &c);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 25);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 21);
    CHECK_FLOAT(st.setpoint[KB_MODE_AUTO], 24);
    CHECK(isnan(st.setpoint[KB_MODE_DRY]));     // dt2=M
    CHECK(isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(st.swing_v);
    CHECK(!st.swing_h);
    CHECK_FLOAT(st.room_temp, 24);
    CHECK(isnan(st.humidity));                  // hhum=-
    CHECK_FLOAT(st.outdoor_temp, 29.5);
    CHECK_INT(st.compressor, KB_COMPRESSOR_UNKNOWN);
    CHECK(seen);
    CHECK_INT(st.features, KB_FEAT_STREAMER | KB_FEAT_LED);
    CHECK(isnan(st.power_w));

    CHECK_INT(c.modes, 0x1F);
    CHECK(c.fan_control && c.fan_auto && c.fan_quiet);
    CHECK_INT(c.fan_levels, 5);
    CHECK(c.swing_v && c.swing_h);              // combined f_dir: both axes
    CHECK_FLOAT(c.setpoint_min, 10);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_FLOAT(c.setpoint_step, 0.5);
    CHECK_INT(c.features, KB_FEAT_ECONO | KB_FEAT_POWERFUL | KB_FEAT_STREAMER | KB_FEAT_LED);
    CHECK(c.room_temp && !c.humidity && c.outdoor_temp);

    // Whole degrees once learnt.
    brp_fill(BRP_BRP069, &ctrl.kv, &sensor.kv, &s, BRP_STEP_WHOLE, &seen, &st, &c);
    CHECK_FLOAT(c.setpoint_step, 1);

    // The compressor counts as stopped only after it was seen running.
    doc_t idle;
    from_string(&idle, "ret=OK,htemp=24.0,hhum=45,otemp=-,cmpfreq=0");
    bool fresh = false;
    brp_fill(BRP_BRP069, &ctrl.kv, &idle.kv, &s, BRP_STEP_UNKNOWN, &fresh, &st, &c);
    CHECK_INT(st.compressor, KB_COMPRESSOR_UNKNOWN);
    CHECK_FLOAT(st.humidity, 45);
    CHECK(isnan(st.outdoor_temp));
    CHECK(c.outdoor_temp);                      // BRP069: the key is there
    brp_fill(BRP_BRP069, &ctrl.kv, &idle.kv, &s, BRP_STEP_UNKNOWN, &seen, &st, &c);
    CHECK_INT(st.compressor, KB_COMPRESSOR_STOPPED);
    unload(&idle);

    // Split vane keys.
    doc_t split;
    from_string(&split, "ret=OK,pow=0,mode=4,stemp=21.0,f_rate=5,f_dir_ud=0,f_dir_lr=S");
    brp_fill(BRP_BRP069, &split.kv, NULL, &s, BRP_STEP_UNKNOWN, &seen, &st, &c);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK(!st.swing_v && st.swing_h);
    CHECK_INT(st.fan, KB_FAN_LEVEL(3));
    CHECK(!c.room_temp && !c.outdoor_temp);
    unload(&split);

    unload(&basic);
    unload(&model);
    unload(&ctrl);
    unload(&sensor);
}

static void test_build(void)
{
    doc_t ctrl;
    load(&ctrl, "brp069_control_info.txt");
    brp_static_t s;
    brp_static_from(BRP_BRP069, NULL, NULL, &s);
    kb_change_t chg;
    brp_params_t ovr;
    char why[160];
    char q[256];

    // A setpoint: everything else as the unit has it, from its memory.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 23.5f;
    chg.setpoint_mode = -1;
    why[0] = '\0';
    CHECK_INT(brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 1);
    CHECK_STR(why, "");
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=3&stemp=23.5&shum=0&f_rate=A&f_dir=1");

    // A mode: its remembered setpoint, humidity and fan rate come along.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_HEAT;
    CHECK_INT(brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 2);
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=4&stemp=21.0&shum=0&f_rate=4&f_dir=1");

    // Auto is written as 0, which has no memory: the current values stay.
    chg.mode = KB_MODE_AUTO;
    brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=0&stemp=25.0&shum=0&f_rate=A&f_dir=1");

    // Mode and setpoint together: the setpoint is for the new mode.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_POWER;
    chg.mode = KB_MODE_HEAT;
    chg.power = true;
    chg.setpoint = 22.2f;
    chg.setpoint_mode = -1;
    brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_WHOLE, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=4&stemp=22.0&shum=0&f_rate=4&f_dir=1");

    // A setpoint for a mode the unit isn't in can't be set.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 20;
    chg.setpoint_mode = KB_MODE_HEAT;
    why[0] = '\0';
    CHECK_INT(brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 0);
    CHECK_STR(why, "the heat setpoint can only be set in heat mode");

    // Fan, swing, power off.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN | KB_CHG_SWING_H | KB_CHG_POWER;
    chg.fan = KB_FAN_L5;
    chg.swing_h = true;
    chg.power = false;
    brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=0&mode=3&stemp=25.0&shum=0&f_rate=7&f_dir=3");
    chg.mask = KB_CHG_FAN | KB_CHG_SWING_V;
    chg.fan = KB_FAN_QUIET;
    chg.swing_v = false;
    brp_overrides(BRP_BRP069, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=3&stemp=25.0&shum=0&f_rate=B&f_dir=0");

    // Split vane keys are both written.
    doc_t split;
    from_string(&split, "ret=OK,pow=1,mode=4,stemp=21.0,shum=0,f_rate=5,f_dir_ud=0,f_dir_lr=S");
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = true;
    brp_overrides(BRP_BRP069, &split.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &split.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=4&stemp=21.0&shum=0&f_rate=5&f_dir_ud=S&f_dir_lr=S");
    unload(&split);

    // A mode switches the unit on, unless the change switches it off.
    doc_t off;
    from_string(&off, "ret=OK,pow=0,mode=3,stemp=25.0,shum=0,dt4=22.0");
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_HEAT;
    CHECK_INT(brp_overrides(BRP_BRP069, &off.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 2);
    query_of(BRP_BRP069, &off.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=1&mode=4&stemp=22.0&shum=0");
    chg.mask = KB_CHG_MODE | KB_CHG_POWER;
    chg.power = false;
    brp_overrides(BRP_BRP069, &off.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_BRP069, &off.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "pow=0&mode=4&stemp=22.0&shum=0");
    unload(&off);

    // Without pow, mode or stemp nothing is sent.
    doc_t partial;
    load(&partial, "brp069_control_partial.txt");
    brp_params_t params;
    CHECK_INT(brp_build(BRP_BRP069, &partial.kv, &ovr, &params), -1);
    CHECK_INT(params.n, 0);
    unload(&partial);

    // Values are URL-encoded.
    brp_params_t p = {0};
    brp_params_set(&p, "name", "a b&c");
    brp_params_set(&p, "lpw", "");
    CHECK(brp_query(&p, q, sizeof(q)) > 0);
    CHECK_STR(q, "name=a%20b%26c&lpw=");
    char tiny[8];
    CHECK_INT(brp_query(&p, tiny, sizeof(tiny)), -1);

    unload(&ctrl);
}

static void test_setpoint_step(void)
{
    char out[16];
    brp_format_setpoint(23.4f, false, out, sizeof(out));
    CHECK_STR(out, "23.5");
    brp_format_setpoint(23.2f, false, out, sizeof(out));
    CHECK_STR(out, "23.0");
    brp_format_setpoint(23.25f, false, out, sizeof(out));
    CHECK_STR(out, "23.5");
    brp_format_setpoint(23.5f, true, out, sizeof(out));
    CHECK_STR(out, "24.0");
    brp_format_setpoint(23.4f, true, out, sizeof(out));
    CHECK_STR(out, "23.0");

    doc_t ctrl;
    load(&ctrl, "brp069_control_info.txt");
    brp_params_t ovr = {0};
    brp_params_set(&ovr, "stemp", "23.5");
    CHECK(brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    CHECK(brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_WHOLE));
    CHECK(!brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_HALF));
    brp_params_set(&ovr, "stemp", "18.5");
    CHECK(brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    brp_params_set(&ovr, "stemp", "30.5");
    CHECK(!brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    brp_params_set(&ovr, "stemp", "17.5");
    CHECK(!brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    brp_params_set(&ovr, "stemp", "24.0");
    CHECK(!brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    // More than the setpoint changed: the refusal may be about that.
    brp_params_set(&ovr, "stemp", "23.5");
    brp_params_set(&ovr, "pow", "1");
    CHECK(!brp_may_retry_whole(BRP_BRP069, &ctrl.kv, &ovr, BRP_STEP_UNKNOWN));
    // Dry and fan have no setpoint of their own.
    doc_t dry;
    from_string(&dry, "ret=OK,pow=1,mode=2,stemp=M,shum=50");
    brp_params_t only = {0};
    brp_params_set(&only, "stemp", "23.5");
    CHECK(!brp_may_retry_whole(BRP_BRP069, &dry.kv, &only, BRP_STEP_UNKNOWN));
    unload(&dry);

    // The retry is dropped when the unit changed meanwhile.
    brp_params_t params;
    CHECK_INT(brp_build(BRP_BRP069, &ctrl.kv, &only, &params), 0);
    doc_t same, moved;
    load(&same, "brp069_control_info.txt");
    from_string(&moved, "ret=OK,pow=0,mode=3,stemp=25.0,shum=0,f_rate=A,f_dir=1");
    CHECK(brp_still_same(&ctrl.kv, &same.kv, &params));
    CHECK(!brp_still_same(&ctrl.kv, &moved.kv, &params));
    brp_round_whole(&params);
    CHECK_STR(brp_params_get(&params, "stemp"), "24.0");
    brp_params_set(&params, "stemp", "22.5");
    brp_round_whole(&params);
    CHECK_STR(brp_params_get(&params, "stemp"), "23.0");
    unload(&same);
    unload(&moved);

    // What the next read says settles the step.
    brp_learn_t l = {.pending = true, .mode = "3", .stemp = 23.5f, .retried = false};
    doc_t took;
    from_string(&took, "ret=OK,pow=1,mode=3,stemp=23.5");
    CHECK_INT(brp_learn(BRP_BRP069, &l, &took.kv, BRP_STEP_UNKNOWN), BRP_STEP_HALF);
    unload(&took);
    l.stemp = 24.0f;
    l.retried = true;
    from_string(&took, "ret=OK,pow=1,mode=3,stemp=24.0");
    CHECK_INT(brp_learn(BRP_BRP069, &l, &took.kv, BRP_STEP_UNKNOWN), BRP_STEP_WHOLE);
    unload(&took);
    from_string(&took, "ret=OK,pow=1,mode=3,stemp=25.0"); // changed again since
    CHECK_INT(brp_learn(BRP_BRP069, &l, &took.kv, BRP_STEP_UNKNOWN), BRP_STEP_UNKNOWN);
    unload(&took);
    l = (brp_learn_t){.pending = true, .mode = "6", .stemp = 23.5f};
    from_string(&took, "ret=OK,pow=1,mode=6,stemp=23.5"); // fan mode proves nothing
    CHECK_INT(brp_learn(BRP_BRP069, &l, &took.kv, BRP_STEP_UNKNOWN), BRP_STEP_UNKNOWN);
    unload(&took);
    l.pending = false;
    CHECK_INT(brp_learn(BRP_BRP069, &l, &ctrl.kv, BRP_STEP_HALF), BRP_STEP_HALF);
    unload(&ctrl);
}

static void test_features(void)
{
    doc_t ctrl, basic;
    load(&ctrl, "brp069_control_info.txt");
    load(&basic, "brp069_basic_info.txt");
    brp_static_t s;
    brp_static_from(BRP_BRP069, &basic.kv, NULL, &s);
    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_FEATURES;
    chg.feature_mask = KB_FEAT_POWERFUL | KB_FEAT_LED | KB_FEAT_COMFORT | KB_FEAT_ECONO | KB_FEAT_STREAMER;
    chg.feature_values = KB_FEAT_POWERFUL;
    brp_feature_req_t req[4];
    char why[128] = "";
    int n = brp_feature_requests(&ctrl.kv, &s, &chg, req, why, sizeof(why));
    CHECK_INT(n, 4);
    CHECK_STR(why, "the unit has no comfort");
    CHECK_STR(req[0].path, BRP_SET_SPECIAL);
    CHECK_STR(req[0].query, "spmode_kind=2&set_spmode=0");
    CHECK_STR(req[1].query, "en_streamer=0");
    CHECK_STR(req[2].path, BRP_SET_LED);
    CHECK_STR(req[2].query, "led=0");
    CHECK_STR(req[3].query, "spmode_kind=1&set_spmode=1");

    // No adv: no special modes.
    doc_t plain;
    from_string(&plain, "ret=OK,pow=1,mode=3,stemp=25.0");
    brp_static_t none;
    brp_static_from(BRP_BRP069, NULL, NULL, &none);
    CHECK_INT(brp_features(&plain.kv, &none), 0);
    why[0] = '\0';
    chg.feature_mask = KB_FEAT_ECONO;
    CHECK_INT(brp_feature_requests(&plain.kv, &none, &chg, req, why, sizeof(why)), 0);
    CHECK_STR(why, "the unit has no econo");
    unload(&plain);
    unload(&ctrl);
    unload(&basic);
}

static void test_airbase(void)
{
    doc_t ctrl, sensor, model;
    load(&ctrl, "airbase_control_info.txt");
    load(&sensor, "airbase_sensor_info.txt");
    load(&model, "airbase_model_info.txt");
    brp_static_t s;
    brp_static_from(BRP_AIRBASE, NULL, &model.kv, &s);
    CHECK_STR(s.model, "AirBase BRP15B61");
    CHECK_INT(s.frate_steps, '3');

    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "0"), KB_MODE_FAN);
    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "1"), KB_MODE_HEAT);
    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "2"), KB_MODE_COOL);
    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "3"), KB_MODE_AUTO);
    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "7"), KB_MODE_DRY);
    CHECK_INT(brp_mode_from_wire(BRP_AIRBASE, "4"), -1);
    CHECK_STR(brp_mode_to_wire(BRP_AIRBASE, KB_MODE_DRY), "7");
    CHECK_INT(brp_mode_from_wire(BRP_BRP069, "7"), KB_MODE_AUTO);
    CHECK_STR(brp_mode_to_wire(BRP_BRP069, KB_MODE_AUTO), "0");
    CHECK_STR(brp_setpoint_key(BRP_AIRBASE, KB_MODE_COOL), "dt2");
    CHECK_STR(brp_setpoint_key(BRP_BRP069, KB_MODE_COOL), "dt3");
    CHECK(brp_setpoint_key(BRP_AIRBASE, KB_MODE_FAN) == NULL);

    kb_state_t st;
    kb_caps_t c;
    bool seen = false;
    kb_state_init(&st);
    brp_fill(BRP_AIRBASE, &ctrl.kv, &sensor.kv, &s, BRP_STEP_UNKNOWN, &seen, &st, &c);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 23);
    CHECK_FLOAT(st.setpoint[KB_MODE_AUTO], 22);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 21);
    CHECK_FLOAT(st.setpoint[KB_MODE_DRY], 22);
    CHECK_INT(st.fan, KB_FAN_LEVEL(2));         // f_rate 3 of 1/3/5
    CHECK(!st.swing_v && !st.swing_h);
    CHECK(!c.swing_v && !c.swing_h);            // ducted
    CHECK(c.fan_control && c.fan_auto && !c.fan_quiet);
    CHECK_INT(c.fan_levels, 3);
    CHECK_FLOAT(st.room_temp, 22);
    CHECK(isnan(st.outdoor_temp));
    CHECK(!c.outdoor_temp);                     // otemp=- : no outdoor sensor
    CHECK_INT(c.features, 0);                   // no adv
    unload(&sensor);

    // Fan: levels onto 1/3/5 with f_auto off; auto raises the flag only.
    kb_change_t chg;
    brp_params_t ovr;
    char why[128] = "";
    char q[256];
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_LEVEL(3);
    brp_overrides(BRP_AIRBASE, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_AIRBASE, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "f_airside=0&f_auto=0&f_dir=0&f_rate=5&lpw=&mode=2&pow=1&shum=--&stemp=23");
    chg.fan = KB_FAN_AUTO;
    brp_overrides(BRP_AIRBASE, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_AIRBASE, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "f_airside=0&f_auto=1&f_dir=0&f_rate=3&lpw=&mode=2&pow=1&shum=--&stemp=23");

    // A mode change follows the mode's memory, auto<mode> included.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_AUTO;
    brp_overrides(BRP_AIRBASE, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    query_of(BRP_AIRBASE, &ctrl.kv, &ovr, q, sizeof(q));
    CHECK_STR(q, "f_airside=0&f_auto=1&f_dir=0&f_rate=1&lpw=&mode=3&pow=1&shum=--&stemp=22");

    // Swing is not offered.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = true;
    why[0] = '\0';
    CHECK_INT(brp_overrides(BRP_AIRBASE, &ctrl.kv, &s, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 0);
    CHECK_STR(why, "the unit has no swing");

    // Two speeds: 1 and 5.
    doc_t two;
    from_string(&two, "ret=OK,frate_steps=2,en_frate=1,en_frate_auto=0");
    brp_static_t s2;
    brp_static_from(BRP_AIRBASE, NULL, &two.kv, &s2);
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_LEVEL(2);
    brp_overrides(BRP_AIRBASE, &ctrl.kv, &s2, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why));
    CHECK_STR(brp_params_get(&ovr, "f_rate"), "5");
    chg.fan = KB_FAN_AUTO;
    why[0] = '\0';
    CHECK_INT(brp_overrides(BRP_AIRBASE, &ctrl.kv, &s2, BRP_STEP_UNKNOWN, &chg, &ovr, why, sizeof(why)), 0);
    CHECK_STR(why, "the unit has no automatic fan speed");
    bool seen2 = false;
    brp_fill(BRP_AIRBASE, &ctrl.kv, NULL, &s2, BRP_STEP_UNKNOWN, &seen2, &st, &c);
    CHECK_INT(c.fan_levels, 2);
    CHECK(!c.fan_auto);
    unload(&two);

    // Linear-zone systems set the fan through their dampers.
    doc_t linear;
    from_string(&linear, "ret=OK,en_linear_zone=1");
    brp_static_t s3;
    brp_static_from(BRP_AIRBASE, &linear.kv, NULL, &s3);
    brp_fill(BRP_AIRBASE, &ctrl.kv, NULL, &s3, BRP_STEP_UNKNOWN, &seen2, &st, &c);
    CHECK(!c.fan_control);
    CHECK_INT(c.fan_levels, 0);
    unload(&linear);

    unload(&model);
    unload(&ctrl);
}

int main(void)
{
    test_fill();
    test_build();
    test_setpoint_step();
    test_features();
    test_airbase();
    return check_done();
}
