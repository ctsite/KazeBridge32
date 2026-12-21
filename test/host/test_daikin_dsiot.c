// SPDX-License-Identifier: GPL-3.0-or-later
//
// dsiot: reading replies, decoding values, building writes.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "daikin_dsiot_codec.h"

static char *load(const char *name, size_t *len)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/daikin/%s", name);
    char *text = check_read_file(path, len);
    CHECK(text != NULL);
    return text;
}

// A unit read the way the integration reads it: info, then the two
// unfiltered resources (values and metadata), then a values-only poll.
typedef struct {
    dsiot_status_t st;
    dsiot_info_t info;
    dsiot_md_t md;
} unit_t;

static void read_unit(unit_t *u, bool poll)
{
    dsiot_status_init(&u->st);
    dsiot_info_init(&u->info);
    dsiot_md_init(&u->md);
    size_t len;
    char *text = load("dsiot_info.json", &len);
    CHECK(dsiot_parse_info(text, len, &u->info));
    free(text);
    static const char *const MD[] = {"dsiot_md_indoor.json", "dsiot_md_outdoor.json"};
    for (int i = 0; i < 2; i++) {
        text = load(MD[i], &len);
        CHECK(dsiot_parse_md(text, len, &u->md));
        CHECK(dsiot_parse_status(text, len, &u->st));
        free(text);
    }
    if (poll) {
        text = load("dsiot_status_pv.json", &len);
        CHECK(dsiot_parse_status(text, len, &u->st));
        free(text);
    }
}

static void test_decode(void)
{
    CHECK_FLOAT(dsiot_decode_signed_le("F7"), -9);
    CHECK_FLOAT(dsiot_decode_signed_le("27"), 39);
    CHECK_FLOAT(dsiot_decode_signed_le("EEFF"), -18);
    CHECK_FLOAT(dsiot_decode_signed_le("3A00"), 58);
    CHECK_FLOAT(dsiot_decode_signed_le("FFFFFF"), -1);
    CHECK(isnan(dsiot_decode_signed_le("")));
    CHECK(isnan(dsiot_decode_signed_le("ABC")));
    CHECK(isnan(dsiot_decode_signed_le("zz")));
    CHECK(isnan(dsiot_decode_signed_le(NULL)));

    CHECK_FLOAT(dsiot_decode_setpoint("32"), 25.0);
    CHECK_FLOAT(dsiot_decode_setpoint("2D"), 22.5);
    CHECK_FLOAT(dsiot_decode_setpoint("2b"), 21.5);
    CHECK(isnan(dsiot_decode_setpoint("")));
    CHECK(isnan(dsiot_decode_setpoint("--")));

    CHECK_FLOAT(dsiot_decode_step(17), 10);
    CHECK_FLOAT(dsiot_decode_step(241), 0.1);
    CHECK_FLOAT(dsiot_decode_step(1), 1);

    // Bit n of a little-endian mask: code 0x0F is bit 7 of byte 1.
    CHECK(dsiot_mx_allows("3F808100", 0x0F));
    CHECK(!dsiot_mx_allows("1F0000", 0x0F));
    CHECK(dsiot_mx_allows("1F8000", 0x0F));
    CHECK(!dsiot_mx_allows("1F", 0x0F));     // too short: not offered
    CHECK(dsiot_mx_allows(NULL, 0x0F));      // no metadata: allowed
    CHECK(dsiot_mx_allows("ABC", 0x0F));
    CHECK(dsiot_mx_allows("2F00", 5));
    CHECK(!dsiot_mx_allows("2F00", 4));
}

static void test_info(void)
{
    unit_t u;
    read_unit(&u, false);
    CHECK(u.info.ok);
    CHECK_STR(u.info.mac, "001122334455");
    CHECK_STR(u.info.ver, "3_12_3");
    CHECK_STR(u.info.name, "Study \xe5\xae\xa2\xe5\xbb\xb3");
    CHECK_STR(u.info.type, "RA");
    CHECK_INT(u.info.en_ipower, 1);
    CHECK_INT(u.info.is_multi, 0);
    CHECK_INT(u.info.n_inu, 1);

    CHECK(u.md.indoor && u.md.outdoor);
    CHECK(u.md.mode_mask_known);
    CHECK_INT(u.md.mode_mask, 0x2F);
    CHECK(u.md.sp_known[0] && u.md.sp_known[1] && u.md.sp_known[2]);
    CHECK_FLOAT(u.md.sp_min[0], 18);
    CHECK_FLOAT(u.md.sp_max[0], 32);
    CHECK_FLOAT(u.md.sp_min[1], 10);
    CHECK_FLOAT(u.md.sp_max[1], 30);
    CHECK(u.md.power_step_known);
    CHECK_FLOAT(u.md.power_step, 10);
    CHECK(u.md.energy_step_known);
    CHECK_FLOAT(u.md.energy_step, 0.1);
    CHECK_INT(u.md.energy_max, 99999);
    CHECK(u.info.tmdf_known);
    CHECK_INT(u.info.tmdf, 480);
    CHECK_STR(u.st.model, "FTXM25");
}

static void test_fill(void)
{
    unit_t u;
    read_unit(&u, false);
    kb_state_t s;
    kb_caps_t c;
    kb_state_init(&s);
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK(s.power);
    CHECK_INT(s.mode, KB_MODE_COOL);
    CHECK_FLOAT(s.setpoint[KB_MODE_COOL], 25);
    CHECK_FLOAT(s.setpoint[KB_MODE_HEAT], 21);
    CHECK_FLOAT(s.setpoint[KB_MODE_AUTO], 24);
    CHECK(isnan(s.setpoint[KB_MODE_DRY]));
    CHECK(isnan(s.setpoint[KB_MODE_FAN]));
    CHECK_INT(s.fan, KB_FAN_AUTO);
    CHECK(s.swing_v);
    CHECK(!s.swing_h);
    CHECK_FLOAT(s.room_temp, 24);
    CHECK_FLOAT(s.humidity, 55);
    CHECK_FLOAT(s.outdoor_temp, 29);
    CHECK_INT(s.compressor, KB_COMPRESSOR_RUNNING);
    CHECK_INT(s.features, KB_FEAT_ECONO);
    CHECK_FLOAT(s.power_w, 1050);

    CHECK_INT(c.modes, 0x1F);
    CHECK(c.fan_control && c.fan_auto && c.fan_quiet);
    CHECK_INT(c.fan_levels, 5);
    CHECK(c.swing_v);
    CHECK(c.swing_h); // heating only, per its metadata
    CHECK_FLOAT(c.setpoint_min, 10);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_FLOAT(c.setpoint_step, 0.5);
    CHECK_INT(c.features, KB_FEAT_ECONO | KB_FEAT_COMFORT);
    CHECK(c.room_temp && c.humidity && c.outdoor_temp && c.power_meter);
    CHECK(c.energy);
    CHECK_FLOAT(dsiot_energy_meter_wh(&u.st, &u.md), 4200000);

    // Marked as cooling only: no Heat or Auto, the cooling slot's limits,
    // and no horizontal swing, which its metadata allows only for heating.
    // The state stays as the unit reports it.
    dsiot_fill(&u.st, &u.info, &u.md, true, &s, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(c.setpoint_min, 18);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK(c.swing_v);
    CHECK(!c.swing_h);
    CHECK_INT(s.mode, KB_MODE_COOL);
    CHECK_FLOAT(s.setpoint[KB_MODE_HEAT], 21);

    // A values-only poll replaces the values and keeps the metadata.
    read_unit(&u, true);
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK_INT(s.mode, KB_MODE_HEAT);
    CHECK_FLOAT(s.setpoint[KB_MODE_HEAT], 21.5);
    CHECK_INT(s.fan, KB_FAN_LEVEL(3));
    CHECK(!s.swing_v);
    CHECK_FLOAT(s.room_temp, -9);
    CHECK(isnan(s.humidity)); // FF is out of range
    CHECK(!c.humidity);
    CHECK_FLOAT(s.outdoor_temp, -9);
    CHECK_INT(s.compressor, KB_COMPRESSOR_STOPPED);
    CHECK_INT(s.features, 0);
    CHECK_FLOAT(s.power_w, 0);
    CHECK_FLOAT(dsiot_energy_meter_wh(&u.st, &u.md), 4200100);
    CHECK_STR(u.st.model, "FTXM25");

    // An outdoor unit's meter counts every unit of a multi-split system.
    u.info.is_multi = 1;
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK(!c.energy && c.power_meter);
    u.info.is_multi = 0;
    u.info.n_inu = 2;
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK(!c.energy);
    u.info.n_inu = 1;
    // Without its step, the count means nothing.
    u.md.energy_step_known = false;
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK(!c.energy);
    CHECK(isnan(dsiot_energy_meter_wh(&u.st, &u.md)));
    u.md.energy_step_known = true;
    // Past the meter's own end, or FFFFFF: no reading, not a restart.
    snprintf(u.st.pv[DP_ENERGY_METER], DSIOT_PV_LEN, "FFFFFF");
    CHECK(isnan(dsiot_energy_meter_wh(&u.st, &u.md)));
    snprintf(u.st.pv[DP_ENERGY_METER], DSIOT_PV_LEN, "A08601"); // 100000
    CHECK(isnan(dsiot_energy_meter_wh(&u.st, &u.md)));
    snprintf(u.st.pv[DP_ENERGY_METER], DSIOT_PV_LEN, "9F8601"); // 99999
    CHECK_FLOAT(dsiot_energy_meter_wh(&u.st, &u.md), 9999900);

    // Running is only claimed for a single split.
    u.info.n_inu = 2;
    u.st.have |= 1ull << DP_COMP_FLAG;
    snprintf(u.st.pv[DP_COMP_FLAG], DSIOT_PV_LEN, "01");
    snprintf(u.st.pv[DP_COMP_HZ], DSIOT_PV_LEN, "2400");
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK_INT(s.compressor, KB_COMPRESSOR_UNKNOWN);
    // Flag and frequency disagree.
    u.info.n_inu = 1;
    snprintf(u.st.pv[DP_COMP_HZ], DSIOT_PV_LEN, "0000");
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    CHECK_INT(s.compressor, KB_COMPRESSOR_UNKNOWN);
}

static void test_partial(void)
{
    // No metadata, no outdoor answer, a malformed node: what is there is read.
    dsiot_status_t st;
    dsiot_info_t info;
    dsiot_md_t md;
    dsiot_status_init(&st);
    dsiot_info_init(&info);
    dsiot_md_init(&md);
    size_t len;
    char *text = load("dsiot_status_no_outdoor.json", &len);
    CHECK(dsiot_parse_status(text, len, &st));
    dj_t root;
    CHECK(dj_root(text, len, &root));
    CHECK_INT(dsiot_rsc(root, DSIOT_FR_INDOOR), 2000);
    CHECK_INT(dsiot_rsc(root, DSIOT_FR_OUTDOOR), 4004);
    CHECK_INT(dsiot_rsc(root, DSIOT_FR_ADP_I), -1);
    free(text);
    CHECK(st.indoor);
    CHECK(!st.outdoor);
    kb_state_t s;
    kb_caps_t c;
    kb_state_init(&s);
    dsiot_fill(&st, &info, &md, false, &s, &c);
    CHECK(!s.power);
    CHECK_INT(s.mode, KB_MODE_AUTO);
    CHECK(isnan(s.setpoint[KB_MODE_AUTO]));
    CHECK_FLOAT(s.setpoint[KB_MODE_COOL], 24.5);
    CHECK_INT(s.fan, KB_FAN_AUTO);
    CHECK_INT(c.modes, 0x1F);
    CHECK(c.fan_control);
    CHECK(!c.swing_v && !c.swing_h);
    CHECK_FLOAT(c.setpoint_min, 10);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_INT(c.features, 0);
    CHECK(!c.outdoor_temp && !c.power_meter && !c.humidity);
    CHECK_INT(s.compressor, KB_COMPRESSOR_UNKNOWN);
    CHECK(isnan(s.power_w));

    CHECK(!dsiot_parse_status("{\"responses\":[]}", 16, &st));
    CHECK(!dsiot_parse_status("not json", 8, &st));

    CHECK(!dsiot_rsc_refused(2000));
    CHECK(!dsiot_rsc_refused(2004));
    CHECK(dsiot_rsc_refused(4000));
    CHECK(dsiot_rsc_refused(1000));
    CHECK(!dsiot_rsc_refused(-1));
}

static void write_json(const dsiot_write_t *w, char *out, size_t cap)
{
    CHECK(dsiot_write_json(w, out, cap) > 0);
}

#define HEAD "{\"requests\":[{\"op\":3,\"to\":\"/dsiot/edge/adr_0100.dgc_status\",\"pc\":{\"pn\":\"dgc_status\",\"pch\":[{\"pn\":\"e_1002\",\"pch\":["
#define TAIL "]}]}}]}"

static void test_plan(void)
{
    unit_t u;
    read_unit(&u, false); // cooling
    kb_state_t s;
    kb_caps_t c;
    kb_state_init(&s);
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    kb_change_t chg;
    dsiot_plan_t plan;
    char why[128];
    char json[1024];

    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 23.5f;
    chg.setpoint_mode = -1;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK_INT(plan.power.n, 0);
    CHECK_INT(plan.features.n, 0);
    write_json(&plan.settings, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_2D\",\"pv\":\"02\"}]},"
                         "{\"pn\":\"e_3001\",\"pch\":[{\"pn\":\"p_02\",\"pv\":\"2f\"},{\"pn\":\"p_0B\",\"pv\":\"0A\"},"
                         "{\"pn\":\"p_0C\",\"pv\":\"01\"}]}" TAIL);

    // The setpoint goes to the mode set in the same change.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_HEAT;
    chg.setpoint = 22;
    chg.setpoint_mode = -1;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    write_json(&plan.settings, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_2D\",\"pv\":\"02\"}]},"
                         "{\"pn\":\"e_3001\",\"pch\":[{\"pn\":\"p_01\",\"pv\":\"0100\"},{\"pn\":\"p_03\",\"pv\":\"2c\"}]}" TAIL);

    // Power off goes first; on its own it is the power write only.
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = false;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK_INT(plan.settings.n, 0);
    CHECK(plan.power_first);
    write_json(&plan.power, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_2D\",\"pv\":\"01\"}]},"
                         "{\"pn\":\"e_A002\",\"pch\":[{\"pn\":\"p_01\",\"pv\":\"00\"}]}" TAIL);

    // Power on comes after the settings.
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER | KB_CHG_FAN;
    chg.power = true;
    chg.fan = KB_FAN_QUIET;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK(!plan.power_first);
    CHECK_INT(plan.power.n, 2);
    write_json(&plan.settings, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_2D\",\"pv\":\"02\"}]},"
                         "{\"pn\":\"e_3001\",\"pch\":[{\"pn\":\"p_09\",\"pv\":\"0B00\"}]}" TAIL);

    // Swing flips the first byte and keeps the stored position.
    read_unit(&u, true); // heating: p_07 "00020000", p_08 "000000"
    dsiot_fill(&u.st, &u.info, &u.md, false, &s, &c);
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V | KB_CHG_SWING_H;
    chg.swing_v = true;
    chg.swing_h = true;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    write_json(&plan.settings, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_2D\",\"pv\":\"02\"}]},"
                         "{\"pn\":\"e_3001\",\"pch\":[{\"pn\":\"p_07\",\"pv\":\"0F020000\"},{\"pn\":\"p_08\",\"pv\":\"0F0000\"}]}" TAIL);
    // The write lands in the cache the next command plans from.
    dsiot_write_commit(&u.st, &plan.settings);
    CHECK_STR(u.st.pv[DP_SWV_HEAT], "0F020000");

    // Back in cooling, horizontal swing isn't offered by the metadata.
    read_unit(&u, false);
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_H;
    chg.swing_h = true;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), -1);
    CHECK_STR(why, "the unit has no horizontal swing");
    // Vertical swing off: "0F000000" -> "00000000".
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = false;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK_STR(plan.settings.pv[1], "00000000");

    // Features: Econo and Comfort only, without the operation flag.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FEATURES;
    chg.feature_mask = KB_FEAT_COMFORT | KB_FEAT_POWERFUL;
    chg.feature_values = KB_FEAT_COMFORT | KB_FEAT_POWERFUL;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK_STR(why, "powerful is not offered over dsiot");
    write_json(&plan.features, json, sizeof(json));
    CHECK_STR(json, HEAD "{\"pn\":\"e_3003\",\"pch\":[{\"pn\":\"p_1D\",\"pv\":\"01\"}]}" TAIL);
    chg.feature_mask = KB_FEAT_POWERFUL;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), -1);

    // A mode the metadata doesn't list, and a mode without a setpoint.
    u.md.mode_mask = 0x0F; // no dry
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE;
    chg.mode = KB_MODE_DRY;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), -1);
    CHECK_STR(why, "the unit has no dry mode");
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 24;
    chg.setpoint_mode = KB_MODE_DRY;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), -1);
    CHECK_STR(why, "the unit has no dry setpoint");
    // A setpoint for another mode is written to that mode's property.
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(dsiot_plan(&u.st, &u.md, &s, &chg, &plan, why, sizeof(why)), 0);
    CHECK_INT(plan.settings.prop[1], DP_SP_HEAT);
    CHECK_STR(plan.settings.pv[1], "30");

    // Too small a buffer fails cleanly.
    char tiny[40];
    CHECK_INT(dsiot_write_json(&plan.settings, tiny, sizeof(tiny)), -1);
}

// The narrow history read: days to today and this year's months.
static void test_history(void)
{
    size_t len;
    char *text = load("dsiot_history.json", &len);
    dsiot_hist_t h;
    CHECK(dsiot_parse_history(text, len, &h));
    free(text);
    CHECK(h.week && h.year);
    CHECK_INT(h.n_days, 14);
    CHECK_FLOAT(h.day_wh[0], 400);
    CHECK_FLOAT(h.day_wh[13], 700);
    CHECK_INT(h.n_months, 12);
    CHECK_FLOAT(h.month_kwh[0], 38);
    CHECK_FLOAT(h.month_kwh[11], 11);
    CHECK_FLOAT(dsiot_history_today(&h), 700);

    // Past the 14th the days no longer cover the month: its whole kWh, in
    // its own slot, January first.
    dsiot_month_t m = {0};
    CHECK_FLOAT(dsiot_history_month(&h, 12, 21, &m), 11000);
    m = (dsiot_month_t){0};
    CHECK_FLOAT(dsiot_history_month(&h, 3, 21, &m), 18000);
    // Until then the days since the 1st, when they are more, and that sum
    // stands for the rest of the month: on the 15th the whole kWh fall
    // short of the 14 days' 11.6 kWh.
    m = (dsiot_month_t){0};
    CHECK_FLOAT(dsiot_history_month(&h, 12, 5, &m), 11000);
    CHECK_FLOAT(dsiot_history_month(&h, 12, 14, &m), 11600);
    CHECK_FLOAT(dsiot_history_month(&h, 12, 15, &m), 11600);
    h.month_kwh[11] = 12;
    CHECK_FLOAT(dsiot_history_month(&h, 12, 16, &m), 12000);
    h.month_kwh[11] = 11;
    // A new month starts again; no date, no month.
    CHECK_FLOAT(dsiot_history_month(&h, 1, 20, &m), 38000);
    CHECK(isnan(dsiot_history_month(&h, 0, 0, &m)));
    // A list of the months so far only.
    h.n_months = 3;
    m = (dsiot_month_t){0};
    CHECK_FLOAT(dsiot_history_month(&h, 3, 20, &m), 18000);
    CHECK(isnan(dsiot_history_month(&h, 4, 20, &m)));
    CHECK_FLOAT(dsiot_history_month(&h, 4, 3, &m), 2200);
    h.n_months = 12;
    // Days alone make the month only when they cover all of it.
    h.year = false;
    m = (dsiot_month_t){0};
    CHECK_FLOAT(dsiot_history_month(&h, 12, 3, &m), 2200);
    CHECK(isnan(dsiot_history_month(&h, 12, 20, &m)));
    h.week = false;
    CHECK(isnan(dsiot_history_today(&h)));
    CHECK(isnan(dsiot_history_month(&h, 12, 3, &m)));

    // After the date turned: the same list (today grown) is still the old
    // day; one moved on by a day is the new one.
    dsiot_hist_t old = h, cur = h;
    old.week = cur.week = true;
    cur.day_wh[13] += 100;
    CHECK(dsiot_history_same_day(&old, &cur));
    for (int i = 0; i < 13; i++) {
        cur.day_wh[i] = old.day_wh[i + 1];
    }
    cur.day_wh[13] = 0;
    CHECK(!dsiot_history_same_day(&old, &cur));
    // Days of nothing can't tell: taken as moved on.
    memset(old.day_wh, 0, sizeof(old.day_wh));
    memset(cur.day_wh, 0, sizeof(cur.day_wh));
    CHECK(!dsiot_history_same_day(&old, &cur));

    // Adapters without the history refuse the paths.
    text = load("dsiot_history_4041.json", &len);
    CHECK(!dsiot_parse_history(text, len, &h));
    free(text);
    // The request asks for the two narrow paths only.
    CHECK(strstr(DSIOT_REQ_HISTORY, "adr_0100.i_power.week_power?filter=pv") != NULL);
    CHECK(strstr(DSIOT_REQ_HISTORY, "adr_0100.i_power.year_power?filter=pv") != NULL);
}

int main(void)
{
    test_decode();
    test_info();
    test_fill();
    test_partial();
    test_plan();
    test_history();
    return check_done();
}
