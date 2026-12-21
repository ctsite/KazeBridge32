// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Mitsubishi Electric Taiwan integration's pure parts:
// the reply envelope in either key casing, sign-in bodies and tokens, the
// device lists and unit ids, an air conditioner's status and its mapping
// to kb_core's climate kind, and the command bodies. The fixtures under
// fixtures/melectw/ were written by hand, with fake identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "melectw_proto.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/melectw/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
}

static cJSON *reply(const char *name, me_reply_t *r)
{
    char *text = fixture(name);
    cJSON *root = me_reply_parse(text, r);
    free(text);
    CHECK(root != NULL);
    return root;
}

static const char *str_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double num_of(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) ? v->valuedouble : NAN;
}

static void test_envelope(void)
{
    me_reply_t r;
    cJSON *root = reply("refused.json", &r);
    CHECK(r.has_status && !r.success && r.pascal);
    CHECK_STR(r.code, "40101");
    CHECK(me_code_is_token(r.code));
    CHECK(r.data == NULL);
    cJSON_Delete(root);

    CHECK(!me_code_is_token("40019"));
    CHECK(!me_code_is_token(""));

    // A device list refused for an account in no family.
    root = reply("no_family.json", &r);
    CHECK(!r.success);
    CHECK(me_refusal_no_family(403, r.code));
    CHECK(!me_refusal_no_family(401, r.code));
    CHECK(!me_code_is_token(r.code));
    cJSON_Delete(root);
    CHECK(!me_refusal_no_family(403, "40302"));
    CHECK(!me_refusal_no_family(403, NULL));
    CHECK(me_reply_parse("not json", &r) == NULL);
    CHECK(me_reply_parse(NULL, &r) == NULL);
    // A number for a code reads as its digits.
    root = me_reply_parse("{\"Status\":{\"Success\":false,\"Code\":40102}}", &r);
    CHECK(root && !r.success);
    CHECK_STR(r.code, "40102");
    cJSON_Delete(root);
}

static void test_sign_in(void)
{
    char *b = me_login_body("someone@example.com", "pass word", "DEVICE-KEY", "0.7.0");
    cJSON *o = cJSON_Parse(b);
    CHECK(o != NULL);
    CHECK_INT((int)num_of(o, "brandType"), 1);
    CHECK_INT((int)num_of(o, "loginType"), 0);
    CHECK_INT((int)num_of(o, "osType"), 0);
    CHECK_STR(str_of(o, "account"), "someone@example.com");
    CHECK_STR(str_of(o, "password"), "pass word");
    CHECK_STR(str_of(o, "deviceKey"), "DEVICE-KEY");
    CHECK_STR(str_of(o, "deviceModel"), "KazeBridge32");
    CHECK_STR(str_of(o, "deviceSystemVersion"), "0.7.0");
    CHECK_STR(str_of(o, "notifyToken"), "");
    CHECK(cJSON_GetObjectItemCaseSensitive(o, "thirdPartyToken") == NULL);
    cJSON_Delete(o);
    free(b);

    b = me_refresh_body("rt", "DEVICE-KEY");
    o = cJSON_Parse(b);
    CHECK_STR(str_of(o, "refreshToken"), "rt");
    CHECK_STR(str_of(o, "deviceKey"), "DEVICE-KEY");
    cJSON_Delete(o);
    free(b);

    // Tokens, in either casing.
    me_reply_t r;
    char *access, *refresh;
    cJSON *root = reply("login.json", &r);
    CHECK(r.success && r.pascal);
    CHECK(me_parse_tokens(r.data, &access, &refresh));
    CHECK_STR(access, "access-token-fake-0001");
    CHECK_STR(refresh, "refresh-token-fake-0001");
    CHECK_INT(me_parse_has_family(r.data), 0);
    free(access);
    free(refresh);
    cJSON_Delete(root);
    root = reply("login_camel.json", &r);
    CHECK(r.success && !r.pascal);
    CHECK(me_parse_tokens(r.data, &access, &refresh));
    CHECK_STR(access, "access-token-fake-0002");
    CHECK_INT(me_parse_has_family(r.data), -1);
    o = cJSON_Parse("{\"hasGroup\":true}");
    CHECK_INT(me_parse_has_family(o), 1);
    cJSON_Delete(o);
    free(access);
    free(refresh);
    cJSON_Delete(root);
    // No access token: nothing.
    o = cJSON_Parse("{\"RefreshToken\":\"x\"}");
    CHECK(!me_parse_tokens(o, &access, &refresh));
    CHECK(access == NULL && refresh == NULL);
    cJSON_Delete(o);

    uint8_t rnd[16];
    memset(rnd, 0xAB, sizeof(rnd));
    char uuid[37];
    me_uuid(rnd, uuid);
    CHECK_STR(uuid, "ABABABAB-ABAB-4BAB-ABAB-ABABABABABAB");
}

static void test_lists(void)
{
    me_reply_t r;
    me_device_t d[4];
    cJSON *root = reply("ac_list.json", &r);
    int n = me_parse_devices(r.data, d, 4);
    CHECK_INT(n, 2); // the third has no id
    CHECK_STR(d[0].id, "3f2a9c1e-0b7d-4e55-9a10-6c2d8e4f1a07");
    CHECK_STR(d[0].name, "Living Room");
    CHECK_INT(d[0].status, 1);
    CHECK_INT(d[0].machine, ME_MACHINE_AC);
    CHECK_STR(d[1].id, "120045"); // a number
    CHECK_INT(d[1].status, 0);
    CHECK_INT(me_parse_devices(r.data, d, 1), 1);
    cJSON_Delete(root);

    root = reply("other_list.json", &r);
    CHECK_INT(me_parse_devices(r.data, d, 4), 1);
    CHECK_INT(d[0].machine, 8);
    cJSON_Delete(root);

    // A list one level down, and no list.
    root = cJSON_Parse("{\"Devices\":[{\"DeviceId\":\"a\"}]}");
    CHECK_INT(me_parse_devices(root, d, 4), 1);
    cJSON_Delete(root);
    CHECK_INT(me_parse_devices(NULL, d, 4), 0);

    char local[ME_LOCAL_ID_MAX + 1];
    me_local_id("3F2A9C1E-0B7D-4E55-9A10-6C2D8E4F1A07", local);
    CHECK_STR(local, "3f2a9c1e-0b7d-4e55-9a10-6c2d8e4f1a07");
    me_local_id("a/b c:d", local);
    CHECK_STR(local, "abcd");
    me_local_id("", local);
    CHECK_STR(local, "");
    // Too long: cut, with a hash of the whole, and two ids stay apart.
    char other[ME_LOCAL_ID_MAX + 1];
    me_local_id("0123456789012345678901234567890123456789A", local);
    me_local_id("0123456789012345678901234567890123456789B", other);
    CHECK_INT((int)strlen(local), ME_LOCAL_ID_MAX);
    CHECK(strncmp(local, "012345678901234567890123456789-", 31) == 0);
    CHECK(strcmp(local, other) != 0);
}

static void test_status(void)
{
    me_reply_t r;
    me_ac_t ac;
    kb_state_t st;
    kb_caps_t caps;
    cJSON *root = reply("ac.json", &r);
    CHECK(me_parse_ac(r.data, &ac));
    cJSON_Delete(root);
    CHECK_INT(ac.status, 1);
    CHECK_INT(ac.mode, 2);
    CHECK_INT(ac.mode_list, 0x1F);
    CHECK_FLOAT(ac.set_temp, 23.5);
    CHECK(ac.half);
    CHECK_FLOAT(ac.heat.min, 10);
    CHECK_FLOAT(ac.heat.max, 31);
    CHECK_FLOAT(ac.autom.min, 19);
    CHECK_INT(ac.n_winds, 5);
    CHECK_INT(ac.winds[0], 1); // sorted
    CHECK_INT(ac.winds[4], 5);
    CHECK_STR(ac.model, "MSZ-XX00NA");

    me_ac_to_kb(&ac, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_INT(caps.modes, 0x1F);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 23.5);
    CHECK_FLOAT(st.setpoint[KB_MODE_DRY], 23.5);
    CHECK(isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_FLOAT(caps.setpoint_min, 10);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK_FLOAT(caps.setpoint_step, 0.5);
    CHECK(caps.fan_control && caps.fan_auto);
    CHECK_INT(caps.fan_levels, 5);
    CHECK_INT(st.fan, KB_FAN_LEVEL(3));
    CHECK(caps.swing_v && !st.swing_v && !caps.swing_h);
    CHECK(!caps.room_temp && isnan(st.room_temp));
    CHECK(!caps.energy && !caps.power_meter);

    // Without lists: every mode, the default range, no manual fan levels.
    root = reply("ac_bare.json", &r);
    CHECK(me_parse_ac(r.data, &ac));
    cJSON_Delete(root);
    me_ac_to_kb(&ac, &st, &caps);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_INT(caps.modes, 0x1F);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 25.5);
    CHECK_FLOAT(caps.setpoint_min, 16);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK_FLOAT(caps.setpoint_step, 1);
    CHECK(!caps.fan_control && caps.fan_levels == 0);
    CHECK(!caps.swing_v);

    // A short mode list; swinging; on auto fan.
    root = cJSON_Parse("{\"DeviceStatus\":1,\"ACMode\":1,\"ACModeList\":[1,3,4],\"WindDirectionMode\":6,"
                       "\"WindSpeedModeList\":[1,2,3],\"WindSpeedMode\":2,\"IsAutomaticAirVolume\":true}");
    CHECK(me_parse_ac(root, &ac));
    cJSON_Delete(root);
    me_ac_to_kb(&ac, &st, &caps);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK(caps.swing_v && st.swing_v);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK_INT(caps.fan_levels, 3);
    // Offline: not on.
    root = cJSON_Parse("{\"DeviceStatus\":0,\"ACMode\":1}");
    CHECK(me_parse_ac(root, &ac));
    cJSON_Delete(root);
    me_ac_to_kb(&ac, &st, &caps);
    CHECK(!st.power);
    CHECK(!me_parse_ac(NULL, &ac));
}

static cJSON *command(const me_ac_t *ac, const kb_change_t *chg, int last_dir, me_ac_t *after)
{
    char *body = NULL;
    CHECK(me_command_body("dev-1", ac, chg, last_dir, &body, after));
    cJSON *o = body ? cJSON_Parse(body) : NULL;
    free(body);
    if (o) {
        CHECK_STR(str_of(o, "deviceId"), "dev-1");
    }
    return o;
}

static void test_commands(void)
{
    me_reply_t r;
    me_ac_t ac, after;
    cJSON *root = reply("ac.json", &r);
    me_parse_ac(r.data, &ac);
    cJSON_Delete(root);

    // Only what changes goes out.
    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER;
    chg.power = false;
    cJSON *o = command(&ac, &chg, 0, &after);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(o, "isPower")));
    CHECK_INT(cJSON_GetArraySize(o), 2);
    CHECK_INT(after.status, 2);
    cJSON_Delete(o);

    // Mode and setpoint together: clamped to the new mode's own range.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_COOL;
    chg.setpoint = 12.2f;
    chg.setpoint_mode = -1;
    o = command(&ac, &chg, 0, &after);
    CHECK_INT((int)num_of(o, "acMode"), 1);
    CHECK_FLOAT(num_of(o, "setTemp"), 16);
    CHECK_INT(after.mode, 1);
    cJSON_Delete(o);
    // Heat goes lower; half degrees round to the step.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 12.2f;
    chg.setpoint_mode = KB_MODE_HEAT;
    o = command(&ac, &chg, 0, &after);
    CHECK_FLOAT(num_of(o, "setTemp"), 12);
    cJSON_Delete(o);
    // A setpoint for another mode than the unit's isn't written.
    chg.setpoint_mode = KB_MODE_COOL;
    o = command(&ac, &chg, 0, &after);
    CHECK(o == NULL);
    // Nor in fan mode.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.mode = KB_MODE_FAN;
    chg.setpoint = 24;
    chg.setpoint_mode = -1;
    o = command(&ac, &chg, 0, &after);
    CHECK(cJSON_GetObjectItemCaseSensitive(o, "setTemp") == NULL);
    CHECK_INT((int)num_of(o, "acMode"), 4);
    cJSON_Delete(o);

    // Fan: a level is its place in the list; auto is a flag.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN;
    chg.fan = KB_FAN_LEVEL(5);
    o = command(&ac, &chg, 0, &after);
    CHECK_INT((int)num_of(o, "windSpeedMode"), 5);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(o, "isAutomaticAirVolume")));
    CHECK_INT(after.wind, 5);
    cJSON_Delete(o);
    chg.fan = KB_FAN_L10; // past the unit's levels: its highest
    o = command(&ac, &chg, 0, &after);
    CHECK_INT((int)num_of(o, "windSpeedMode"), 5);
    cJSON_Delete(o);
    chg.fan = KB_FAN_AUTO;
    o = command(&ac, &chg, 0, &after);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "isAutomaticAirVolume")));
    CHECK(cJSON_GetObjectItemCaseSensitive(o, "windSpeedMode") == NULL);
    CHECK_INT(after.auto_air, 1);
    cJSON_Delete(o);

    // Swing on, and off back to the last fixed position, else automatic.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SWING_V;
    chg.swing_v = true;
    o = command(&ac, &chg, 0, &after);
    CHECK_INT((int)num_of(o, "windDirectionMode"), ME_DIR_SWING);
    cJSON_Delete(o);
    chg.swing_v = false;
    o = command(&ac, &chg, 3, &after);
    CHECK_INT((int)num_of(o, "windDirectionMode"), 3);
    cJSON_Delete(o);
    o = command(&ac, &chg, ME_DIR_SWING, &after);
    CHECK_INT((int)num_of(o, "windDirectionMode"), 0);
    cJSON_Delete(o);

    // A mode the unit lacks, and fan levels it doesn't list, send nothing.
    root = reply("ac_bare.json", &r);
    me_parse_ac(r.data, &ac);
    cJSON_Delete(root);
    ac.mode_list = 1u << 1;
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_FAN | KB_CHG_SWING_V;
    chg.mode = KB_MODE_HEAT;
    chg.fan = KB_FAN_LEVEL(2);
    chg.swing_v = true;
    o = command(&ac, &chg, 0, &after);
    CHECK(o == NULL);
    // Whole degrees on a unit without half steps.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 24.4f;
    chg.setpoint_mode = -1;
    o = command(&ac, &chg, 0, &after);
    CHECK_FLOAT(num_of(o, "setTemp"), 24);
    CHECK_FLOAT(after.set_temp, 24);
    cJSON_Delete(o);
}

int main(void)
{
    test_envelope();
    test_sign_in();
    test_lists();
    test_status();
    test_commands();
    return check_done();
}
