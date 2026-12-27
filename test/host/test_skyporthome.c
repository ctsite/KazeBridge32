// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Daikin SkyportHome integration's pure parts: what the
// cloud's answers mean, tokens, the account's list, a unit's reading and
// commands. The fixtures under fixtures/skyporthome/ have made-up values.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "skyporthome_proto.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/skyporthome/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
        exit(1);
    }
    return s;
}

static sk_unit_t unit(void)
{
    sk_unit_t u;
    char *s = fixture("unit.json");
    CHECK(sk_parse_unit(s, &u));
    free(s);
    return u;
}

static const char *body(const sk_settings_t *w)
{
    static char b[512];
    return sk_write_body(w, b, sizeof(b)) ? b : "";
}

// ---- Answers ------------------------------------------------------------------

static void test_answers(void)
{
    char why[SK_WHY_LEN];
    CHECK_INT(sk_answer(200, "{}", why), SK_ANSWER_OK);
    CHECK_STR(why, "");
    // One status, four meanings.
    CHECK_INT(sk_answer(400, "{\"message\":\"NotAuthorizedException\"}", why), SK_ANSWER_REFUSED);
    CHECK_STR(why, "NotAuthorizedException");
    CHECK_INT(sk_answer(400, "{\"message\":\"DeviceOfflineException\"}", why), SK_ANSWER_OFFLINE);
    CHECK_INT(sk_answer(400, "{\"message\":\"Invalid request body\"}", why), SK_ANSWER_UNCLEAR);
    CHECK_INT(sk_answer(400, "{\"message\":\"TooManyRequestsException\"}", why), SK_ANSWER_LIMITED);
    CHECK_INT(sk_answer(400, "{\"message\":\"PasswordResetRequiredException\"}", why), SK_ANSWER_APP);
    CHECK_INT(sk_answer(401, "{\"message\":\"Unauthorized\"}", why), SK_ANSWER_REFUSED);
    CHECK_INT(sk_answer(403, "<html>", why), SK_ANSWER_UNCLEAR);
    CHECK_STR(why, "");
    CHECK_INT(sk_answer(429, NULL, why), SK_ANSWER_LIMITED);
    CHECK_INT(sk_answer(408, NULL, why), SK_ANSWER_DOWN);
    CHECK_INT(sk_answer(302, NULL, why), SK_ANSWER_DOWN);
    CHECK_INT(sk_answer(502, "{\"message\":\"NotAuthorizedException\"}", why), SK_ANSWER_DOWN);
    // A long message is cut, and what a log line can't show is left out.
    sk_answer(400, "{\"message\":\"a\\nb\\u00e9 0123456789012345678901234567890123456789\"}", why);
    CHECK_INT(strlen(why), SK_WHY_LEN - 1);
    CHECK(!strncmp(why, "ab 0123", 7));
}

static void test_tokens(void)
{
    char *b = sk_login_body("a@example.com", "p\"w\\\xc3\xa9");
    CHECK_STR(b, "{\"email\":\"a@example.com\",\"password\":\"p\\\"w\\\\\xc3\xa9\"}");
    free(b);
    b = sk_renew_body("a@example.com", "r.t");
    CHECK_STR(b, "{\"email\":\"a@example.com\",\"refreshToken\":\"r.t\"}");
    free(b);
    sk_tokens_t t;
    CHECK(sk_parse_tokens("{\"accessToken\":\"a.b\",\"accessTokenExpiresIn\":1800,\"refreshToken\":\"r\",\"tokenType\":\"Bearer\"}", &t));
    CHECK_STR(t.access, "a.b");
    CHECK_STR(t.refresh, "r");
    CHECK_INT(t.seconds, 1800);
    free(t.access);
    free(t.refresh);
    // A renewal brings no refresh token.
    CHECK(sk_parse_tokens("{\"accessToken\":\"a.b\"}", &t));
    CHECK(t.refresh == NULL);
    CHECK_INT(t.seconds, 3600);
    free(t.access);
    CHECK(!sk_parse_tokens("{\"refreshToken\":\"r\"}", &t));
    CHECK(!sk_parse_tokens("{\"accessToken\":\"\"}", &t));
    CHECK(!sk_parse_tokens("nonsense", &t));
    CHECK(!sk_parse_tokens(NULL, &t));
}

// ---- The list -------------------------------------------------------------------

static void test_devices(void)
{
    sk_device_t d[4];
    int total;
    char *s = fixture("devices.json");
    CHECK_INT(sk_parse_devices(s, d, 4, &total), 2);
    CHECK_INT(total, 2);
    CHECK_STR(d[0].id, "00000000-0000-4000-8000-0000000000a1");
    CHECK(d[0].mini);
    CHECK_STR(d[0].firmware, "3.2.0");
    CHECK(!d[1].mini);
    CHECK_STR(d[1].name, "Hallway");
    CHECK_STR(d[1].model, "ONEPLUS");
    CHECK_INT(sk_parse_devices(s, d, 1, &total), 1);
    CHECK_INT(total, 2);
    free(s);
    char local[SK_LOCAL_ID_LEN];
    sk_local_of_cloud("00000000-0000-4000-8000-0000000000A2", local);
    CHECK_STR(local, "000000000000400080000000000000a2");
    CHECK_INT(sk_parse_devices("[]", d, 4, &total), 0);
    CHECK_INT(sk_parse_devices("{\"message\":\"x\"}", d, 4, &total), -1);
    CHECK_INT(sk_parse_devices("[{", d, 4, &total), -1);
    // An id that would need escaping in an address isn't used.
    CHECK_INT(sk_parse_devices("[{\"id\":\"../users/me\"},{\"id\":7},{\"name\":\"x\"},3]", d, 4, &total), 0);
}

// ---- Readings -------------------------------------------------------------------

static void test_reading(void)
{
    sk_unit_t u = unit();
    CHECK_STR(u.local, "0200005e1001");
    CHECK_STR(u.mac, "02:00:00:5e:10:01");
    CHECK_STR(u.name, "Living Room");
    CHECK_STR(u.firmware, "3.2.0");
    CHECK_STR(u.fault, "");
    sk_memory_t m;
    sk_memory_init(&m);
    CHECK(sk_remember(&m, &u));
    CHECK(!sk_remember(&m, &u));
    CHECK_INT(m.mode, KB_MODE_COOL);
    CHECK_INT(m.vane[0][KB_MODE_COOL], 23);
    CHECK_INT(m.vane[1][KB_MODE_COOL], -1);

    kb_state_t st;
    kb_caps_t c;
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK_INT(c.modes, 31);
    CHECK(c.fan_control && c.fan_auto && c.fan_quiet);
    CHECK_INT(c.fan_levels, 5);
    CHECK(c.swing_v && !c.swing_h);
    CHECK_FLOAT(c.setpoint_min, 10);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_INT(c.features, KB_FEAT_ECONO | KB_FEAT_POWERFUL);
    CHECK(!c.power_meter && !c.energy);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 24);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 20.5);
    CHECK(isnan(st.setpoint[KB_MODE_DRY]) && isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_INT(st.fan, KB_FAN_L3);
    CHECK(!st.swing_v);
    CHECK_FLOAT(st.room_temp, 23.5);
    CHECK_FLOAT(st.humidity, 35);
    CHECK_FLOAT(st.outdoor_temp, 27.5);
    CHECK_INT(st.compressor, KB_COMPRESSOR_STOPPED);
    CHECK_INT(st.features, 0);

    // Marked as cooling only: no heating, no auto, and the range of cooling.
    sk_unit_to_kb(&u, &m, true, &st, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(c.setpoint_min, 18);
}

// Change a field of the fixture and read it.
static sk_unit_t with(const char *key, cJSON *value, const char *key2, cJSON *value2)
{
    char *s = fixture("unit.json");
    cJSON *o = cJSON_Parse(s);
    free(s);
    cJSON_DeleteItemFromObjectCaseSensitive(o, key);
    if (value) {
        cJSON_AddItemToObject(o, key, value);
    }
    if (key2) {
        cJSON_DeleteItemFromObjectCaseSensitive(o, key2);
        if (value2) {
            cJSON_AddItemToObject(o, key2, value2);
        }
    }
    s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    sk_unit_t u;
    CHECK(sk_parse_unit(s, &u));
    free(s);
    return u;
}

static void test_reading_odd(void)
{
    sk_memory_t m;
    sk_memory_init(&m);
    kb_state_t st;
    kb_caps_t c;
    // Sensors without a value.
    sk_unit_t u = with("iduRoomTemp", cJSON_CreateNumber(127.5), "iduRoomHum", cJSON_CreateNumber(65535));
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK(!c.room_temp && isnan(st.room_temp) && !c.humidity && isnan(st.humidity));
    u = with("oduOutdoorTemp", cJSON_CreateNumber(655350), "iduThermoState", NULL);
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK(!c.outdoor_temp);
    CHECK_INT(st.compressor, KB_COMPRESSOR_UNKNOWN);
    // Off, the mode reads auto: the one it had last is shown.
    u = unit();
    sk_remember(&m, &u);
    u = with("iduOnOff", cJSON_CreateBool(0), "iduOperatingMode", cJSON_CreateNumber(3));
    CHECK(!sk_remember(&m, &u));
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    // Unless it says another one, or nothing is known yet.
    u = with("iduOnOff", cJSON_CreateBool(0), "iduOperatingMode", cJSON_CreateNumber(1));
    CHECK_INT(sk_mode(&u, &m), KB_MODE_HEAT);
    sk_memory_init(&m);
    u = with("iduOnOff", cJSON_CreateBool(0), "iduOperatingMode", cJSON_CreateNumber(3));
    CHECK_INT(sk_mode(&u, &m), KB_MODE_AUTO);
    // On in auto is auto.
    m.mode = KB_MODE_HEAT;
    u = with("iduOperatingMode", cJSON_CreateNumber(3), NULL, NULL);
    CHECK_INT(sk_mode(&u, &m), KB_MODE_AUTO);
    // Swinging, and a unit that also has a left and right vane.
    u = with("iduCoolAirDirectionUpDown", cJSON_CreateNumber(15), "iduCoolAirDirectionLeftRight", cJSON_CreateNumber(0));
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK(st.swing_v && c.swing_h && !st.swing_h);
    // A unit that only cools.
    u = with("iduHeatSetpoint", NULL, "iduAutoSetpoint", NULL);
    sk_unit_to_kb(&u, &m, false, &st, &c);
    CHECK(!(c.modes & (KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_AUTO))));
    CHECK_FLOAT(c.setpoint_min, 18);
    u = with("iduErrorCode", cJSON_CreateString("U4-01"), "adptMACaddress", cJSON_CreateString("n/a"));
    CHECK_STR(u.fault, "U4-01");
    CHECK_STR(u.local, "");

    // Inside "data", as in the list of all units; and what isn't a unit.
    char *s = fixture("unit.json");
    char *wrapped = malloc(strlen(s) + 16);
    sprintf(wrapped, "{\"data\":%s}", s);
    CHECK(sk_parse_unit(wrapped, &u));
    CHECK_STR(u.local, "0200005e1001");
    free(wrapped);
    s[strlen(s) / 2] = '\0';
    CHECK(!sk_parse_unit(s, &u));
    free(s);
    CHECK(!sk_parse_unit("{\"tempIndoor\":21,\"mode\":2}", &u));
    CHECK(!sk_parse_unit("[]", &u));
    CHECK(!sk_parse_unit(NULL, &u));
}

// ---- Commands --------------------------------------------------------------------

static kb_change_t change(uint32_t mask)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = mask;
    return c;
}

static void test_commands(void)
{
    sk_unit_t u = unit();
    sk_memory_t m;
    sk_memory_init(&m);
    sk_remember(&m, &u);
    sk_settings_t w;

    kb_change_t c = change(KB_CHG_POWER);
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_OK);
    CHECK_STR(body(&w), "{\"iduOnOff\":false}");
    c = change(KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN);
    c.mode = KB_MODE_HEAT;
    c.setpoint = 21.3f;
    c.setpoint_mode = -1;
    c.fan = KB_FAN_QUIET;
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_OK);
    CHECK_STR(body(&w), "{\"iduOperatingMode\":1,\"iduHeatSetpoint\":21.5,\"iduHeatFanSpeed\":11}");
    // A target for a mode the unit isn't in goes to that mode, in its range.
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 32;
    c.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_OK);
    CHECK_STR(body(&w), "{\"iduHeatSetpoint\":30}");
    c.setpoint = 10;
    c.setpoint_mode = -1;
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_OK);
    CHECK_STR(body(&w), "{\"iduCoolSetpoint\":18}");
    c.setpoint_mode = KB_MODE_DRY;
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_NOTHING);
    CHECK_STR(body(&w), "");
    c = change(KB_CHG_FAN);
    static const struct {
        uint8_t fan;
        const char *want;
    } FAN[] = {{KB_FAN_AUTO, "{\"iduCoolFanSpeed\":10}"}, {KB_FAN_L1, "{\"iduCoolFanSpeed\":3}"},
               {KB_FAN_L5, "{\"iduCoolFanSpeed\":7}"}, {KB_FAN_L10, "{\"iduCoolFanSpeed\":7}"}};
    for (size_t i = 0; i < sizeof(FAN) / sizeof(FAN[0]); i++) {
        c.fan = FAN[i].fan;
        sk_plan(&u, &m, &c, &w);
        CHECK_STR(body(&w), FAN[i].want);
    }
    // The vane swings, and goes back to where it stood.
    c = change(KB_CHG_SWING_V | KB_CHG_SWING_H);
    c.swing_v = c.swing_h = true;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduCoolAirDirectionUpDown\":15}"); // it has no other vane
    sk_settings_t pending = {0};
    sk_sent(&u, &m, &w, &pending);
    sk_remember(&m, &u);
    c.swing_v = false;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduCoolAirDirectionUpDown\":23}");
    // Econo and Powerful, one at a time.
    c = change(KB_CHG_FEATURES);
    c.feature_mask = c.feature_values = KB_FEAT_ECONO;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduEconoModeSetting\":true,\"oduPowerfulOperationRequest\":false}");
    c.feature_values = 0;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduEconoModeSetting\":false}");
    c.mask |= KB_CHG_MODE;
    c.mode = KB_MODE_FAN;
    c.feature_values = KB_FEAT_ECONO;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOperatingMode\":0}");
    // Something no unit here has.
    c = change(KB_CHG_TARGET_HUMIDITY);
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_NOTHING);
    u = with("iduHeatSetpoint", NULL, NULL, NULL);
    c = change(KB_CHG_MODE | KB_CHG_POWER);
    c.mode = KB_MODE_HEAT;
    CHECK_INT(sk_plan(&u, &m, &c, &w), SK_PLAN_NO_MODE);
    char small[20];
    c.mode = KB_MODE_COOL;
    sk_plan(&u, &m, &c, &w);
    CHECK(!sk_write_body(&w, small, sizeof(small)));
}

// Off, the unit's mode reads auto, so switching it on has to name the mode.
static void test_power(void)
{
    sk_unit_t u = unit();
    sk_memory_t m;
    sk_memory_init(&m);
    sk_settings_t w, pending = {0};
    kb_change_t c = change(KB_CHG_POWER);
    sk_unit_t off = with("iduOnOff", cJSON_CreateBool(0), "iduOperatingMode", cJSON_CreateNumber(3));
    c.power = true;
    sk_plan(&off, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOnOff\":true}"); // nothing known to go back to
    sk_remember(&m, &u);
    sk_plan(&off, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOnOff\":true,\"iduOperatingMode\":2}");
    c.mask |= KB_CHG_MODE;
    c.mode = KB_MODE_DRY;
    sk_plan(&off, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOnOff\":true,\"iduOperatingMode\":5}");
    // Already on: only what was asked for.
    c = change(KB_CHG_POWER);
    c.power = true;
    sk_plan(&u, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOnOff\":true}");

    // A mode chosen while it is off is kept for the start, and no reading
    // will show it before.
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_HEAT;
    sk_plan(&off, &m, &c, &w);
    CHECK_STR(body(&w), "{\"iduOperatingMode\":1}");
    sk_sent(&off, &m, &w, &pending);
    CHECK_INT(pending.has, 0);
    off = with("iduOnOff", cJSON_CreateBool(0), "iduOperatingMode", cJSON_CreateNumber(3));
    CHECK_INT(sk_mode(&off, &m), KB_MODE_HEAT);

    // Two commands before a reading shows the first.
    memset(&pending, 0, sizeof(pending));
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_AUTO;
    sk_plan(&u, &m, &c, &w);
    sk_sent(&u, &m, &w, &pending);
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 26;
    sk_plan(&u, &m, &c, &w);
    sk_sent(&u, &m, &w, &pending);
    sk_unit_t old = unit();
    CHECK(sk_shown(&pending, &u.set) && !sk_shown(&pending, &old.set));
    sk_lay(&pending, &old.set);
    CHECK_FLOAT(old.set.v[SK_SETPOINT + KB_MODE_COOL], 26);
    CHECK_FLOAT(old.set.v[SK_FAN + KB_MODE_COOL], 10);
}

int main(void)
{
    test_answers();
    test_tokens();
    test_devices();
    test_reading();
    test_reading_odd();
    test_commands();
    test_power();
    return check_done();
}
