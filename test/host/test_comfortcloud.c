// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Comfort Cloud messages and for when they are sent
// (cc_proto, cc_sched). Fixtures are hand-made from the field names and
// shapes in docs/comfort-cloud-protocols.md; every ID and name in them is
// made up.

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cc_proto.h"
#include "cc_sched.h"
#include "check.h"

static cc_ac_t status_file(const char *name, int type)
{
    char path[96];
    snprintf(path, sizeof(path), "fixtures/comfortcloud/%s", name);
    char *json = check_read_file(path, NULL);
    cc_ac_t ac;
    cc_ac_init(&ac);
    CHECK(json && cc_status_parse(json, type, &ac));
    free(json);
    return ac;
}

// A status text with some fields replaced: `outer` beside "parameters",
// `inner` in it.
static bool status_with(const char *file, const char *outer, const char *inner, int type, cc_ac_t *ac)
{
    char path[96];
    snprintf(path, sizeof(path), "fixtures/comfortcloud/%s", file);
    char *json = check_read_file(path, NULL);
    cJSON *root = cJSON_Parse(json);
    free(json);
    cJSON *o = cJSON_Parse(outer), *p = cJSON_Parse(inner), *v;
    cJSON *into[2] = {root, cJSON_GetObjectItem(root, "parameters")}, *from[2] = {o, p};
    for (int i = 0; i < 2; i++) {
        while (from[i] && (v = from[i]->child) != NULL) {
            cJSON_DetachItemViaPointer(from[i], v);
            cJSON_DeleteItemFromObjectCaseSensitive(into[i], v->string);
            if (cJSON_IsNull(v)) {
                cJSON_Delete(v);
            } else {
                char *name = strdup(v->string);
                cJSON_AddItemToObject(into[i], name, v);
                free(name);
            }
        }
    }
    cJSON_Delete(o);
    cJSON_Delete(p);
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    bool ok = cc_status_parse(json, type, ac);
    free(json);
    return ok;
}

static void test_requests(void)
{
    char stamp[CC_TIMESTAMP_LEN], key[CC_KEY_LEN];
    cc_timestamp(1767323045, stamp);
    CHECK_STR(stamp, "2026-01-02 03:04:05");
    CHECK(cc_api_key(1767323045, "test-access-token", key));
    CHECK_STR(key, "1772a62c0cfc72d6e1bdc1079275447b9771e4b7a68e79be71553c7375b9abaa6e2");
    cc_timestamp(1798761599, stamp);
    CHECK_STR(stamp, "2026-12-31 23:59:59");
    CHECK(cc_api_key(1798761599, "a.b.c", key));
    CHECK_STR(key, "a189a5ad7cfcdde7827bbd89c8b20079d3744f08ab91fb5ddb9be9c9d31cc9c167b");

    char out[CC_GUID_PATH_LEN], id[33];
    CHECK(cc_guid_path("CS-AB12CDE+E000000001", false, out, sizeof(out)));
    CHECK_STR(out, "CS-AB12CDE%2BE000000001");
    CHECK(cc_guid_path("CS-C10000000/20200101/M000001#", false, out, sizeof(out)));
    CHECK_STR(out, "CS-C10000000f20200101fM000001%23");
    CHECK(cc_guid_path("CS-C10000000/20200101/M000001#", true, out, sizeof(out)));
    CHECK_STR(out, "CS-C10000000%2F20200101%2FM000001%23");
    CHECK(!cc_guid_path("CS-AB12CDE+E000000001", false, out, 10));
    CHECK(cc_local_id("CS-AB12CDE+E000000001", id));
    CHECK_STR(id, "8d309b1cd510e6a5efa78c85d0a2c7df");
    CHECK(cc_local_id("CS-C10000000/20200101/M000001#", id));
    CHECK_STR(id, "c13765b36f73038e3e611aac2790becd");
    CHECK(cc_local_id("A000000001", id));
    CHECK_STR(id, "44df45f835bbcac7f1f964e26c333c2c");

    char longest[CC_GUID_LEN + 1];
    memset(longest, '#', sizeof(longest));
    longest[CC_GUID_LEN] = '\0';
    CHECK(!cc_guid_ok(longest));
    longest[CC_GUID_LEN - 1] = '\0';
    CHECK(cc_guid_ok(longest));
    CHECK(cc_guid_path(longest, false, out, sizeof(out)));
    CHECK_INT(strlen(out), 3 * (CC_GUID_LEN - 1));
    CHECK_STR(cc_guid_serial("CS-AB12CDE+E000000001"), "E000000001");
    CHECK_STR(cc_guid_serial("A000000001"), "A000000001");
    CHECK_STR(cc_guid_serial("CS-AB12CDE+"), "CS-AB12CDE+");
    CHECK(!cc_guid_ok(NULL));
    CHECK(!cc_guid_ok(""));
    CHECK(!cc_guid_ok("a\r\nb"));
    CHECK(!cc_guid_ok("\xc3\xa9"));

    char client[16];
    CHECK(cc_client_id_parse("{\"result\":0,\"clientId\":\"abc-123\"}", client, sizeof(client)));
    CHECK_STR(client, "abc-123");
    CHECK(!cc_client_id_parse("{\"clientId\":\"\"}", client, sizeof(client)));
    CHECK(!cc_client_id_parse("{\"clientId\":\"a\\r\\nX: b\"}", client, sizeof(client)));
    CHECK(!cc_client_id_parse("{\"clientId\":\"0123456789abcdef\"}", client, sizeof(client)));
    CHECK(!cc_client_id_parse("{\"clientId\":7}", client, sizeof(client)));
    CHECK(!cc_client_id_parse("<html>", client, sizeof(client)));
    CHECK(!cc_client_id_parse(NULL, client, sizeof(client)));
}

static void test_version(void)
{
    CHECK(cc_version_ok(CC_APP_VERSION));
    CHECK(cc_version_ok("10.0.12"));
    static const char *const BAD[] = {"", "5", "5.1", "5.1.2.3", "5..2", "a.b.c", "5.1.2 ", "5.1.2\n", "99999.1.1",
                                      "-1.0.0"};
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        CHECK(!cc_version_ok(BAD[i]));
    }
    CHECK(!cc_version_ok(NULL));
    CHECK_INT(cc_version_cmp("5.1.2", "5.1.2"), 0);
    CHECK_INT(cc_version_cmp("5.1.10", "5.1.9"), 1);
    CHECK_INT(cc_version_cmp("5.1.2", "5.2.0"), -1);
    CHECK_INT(cc_version_cmp("6.0.0", "5.9.9"), 1);
    CHECK_INT(cc_version_cmp("x", "5.1.2"), -1);
    CHECK_INT(cc_version_cmp(NULL, "5.1.2"), -1);
    CHECK_INT(cc_version_cmp("5.1.2", NULL), 1);

    char v[CC_VERSION_LEN] = "";
    CHECK(cc_version_parse("{\"resultCount\":1,\"results\":[{\"minimumOsVersion\":\"16.0\",\"version\":\"5.2.0\"}]}", v));
    CHECK_STR(v, "5.2.0");
    CHECK(!cc_version_parse("{\"resultCount\":0,\"results\":[]}", v));
    CHECK(!cc_version_parse("{\"results\":[{\"version\":\"5.2.0\\r\\nX: y\"}]}", v));
    CHECK(!cc_version_parse("{\"results\":[{\"version\":5}]}", v));
    CHECK(!cc_version_parse("[]", v));
    CHECK(!cc_version_parse(NULL, v));
    CHECK_STR(v, "5.2.0");
}

static void test_answers(void)
{
    static const struct {
        int status;
        const char *body;
        cc_answer_t want;
        int code;
    } A[] = {
        {200, "{\"result\":0}", CC_ANS_OK, 0},
        {200, NULL, CC_ANS_OK, 0},
        {401, "{\"code\":4106,\"message\":\"new version app has been published\"}", CC_ANS_VERSION, 4106},
        {401, "{\"code\":\"4106\"}", CC_ANS_VERSION, 4106},
        {401, "error 4106", CC_ANS_VERSION, 0},
        {401, "{\"code\":4100,\"message\":\"Token expires\"}", CC_ANS_TOKEN, 4100},
        {401, "<html>", CC_ANS_TOKEN, 0},
        {401, NULL, CC_ANS_TOKEN, 0},
        {403, "{\"code\":4103,\"message\":\"Terms\"}", CC_ANS_TERMS, 4103},
        {400, "{\"code\":4103}", CC_ANS_TERMS, 4103},
        {403, "{\"code\":4300}", CC_ANS_DENIED, 4300},
        {403, "{\"message\":\"Missing Authentication Token\"}", CC_ANS_PATH, 0},
        {404, "", CC_ANS_PATH, 0},
        {429, "{\"code\":42901,\"message\":\"Too Many Requests\"}", CC_ANS_LIMIT, 42901},
        {429, "<html>", CC_ANS_LIMIT, 0},
        {400, "{\"code\":42901}", CC_ANS_LIMIT, 42901},
        {500, "{\"code\":5005,\"message\":\"Adapter Communication error\"}", CC_ANS_NO_ANSWER, 5005},
        {500, "{\"code\":5001}", CC_ANS_TROUBLE, 5001},
        {502, "<html>", CC_ANS_TROUBLE, 0},
        {302, NULL, CC_ANS_TROUBLE, 0},
        {500, "{\"code\":-1}", CC_ANS_TROUBLE, 0},
        {500, "{\"code\":1e300}", CC_ANS_TROUBLE, 0},
    };
    for (size_t i = 0; i < sizeof(A) / sizeof(A[0]); i++) {
        int code = -7;
        CHECK_INT(cc_answer(A[i].status, A[i].body, &code), A[i].want);
        CHECK_INT(code, A[i].code);
    }
}

static void test_devices(void)
{
    char *json = check_read_file("fixtures/comfortcloud/group.json", NULL);
    cc_device_t d[8];
    int total;
    CHECK_INT(cc_devices_parse(json, d, 8, &total), 4);
    CHECK_INT(total, 4);
    CHECK_STR(d[0].guid, "CS-AB12CDE+E000000001");
    CHECK_STR(d[0].name, "Bedroom");
    CHECK_STR(d[0].model, "CS-AB12CDE");
    CHECK(d[0].ac);
    CHECK_INT(d[0].st.type, 3);
    CHECK_INT(d[0].st.operate, 1);
    CHECK_INT(d[0].st.has_auto, 1);
    CHECK_INT(d[0].st.has_heat, -1);
    CHECK(isnan(d[0].st.inside));
    CHECK_STR(d[1].name, "Heat pump");
    CHECK(!d[1].ac);
    CHECK_INT(d[1].st.type, 2);
    CHECK_STR(d[2].guid, "CS-C10000000/20200101/M000001#");
    CHECK_STR(d[2].name, "");
    CHECK(d[2].ac);
    CHECK_INT(d[2].st.type, 4);
    CHECK_FLOAT(d[2].st.set_temp, 21.5);
    CHECK(!d[3].ac); // a hot-water unit, with "parameters" all the same

    // More than there is room for.
    CHECK_INT(cc_devices_parse(json, d, 1, &total), 1);
    CHECK_INT(total, 4);
    CHECK_STR(d[0].name, "Bedroom");
    free(json);

    CHECK_INT(cc_devices_parse("{\"groupCount\":0,\"groupList\":[]}", d, 8, &total), 0);
    CHECK_INT(total, 0);
    CHECK_INT(cc_devices_parse("{\"groupList\":[{\"deviceList\":null},{},7]}", d, 8, &total), 0);
    CHECK_INT(cc_devices_parse("{\"groupCount\":0}", d, 8, &total), -1);
    CHECK_INT(cc_devices_parse("[]", d, 8, &total), -1);
    CHECK_INT(cc_devices_parse("{\"groupList\":[", d, 8, &total), -1);
    CHECK_INT(cc_devices_parse(NULL, d, 8, &total), -1);

    // A long name is cut between characters, and an ID that can't go into
    // a request is left out.
    char text[512];
    char name[CC_NAME_LEN + 8] = "";
    for (int i = 0; i < 23; i++) {
        strcat(name, "\xe2\x82\xac"); // three bytes each
    }
    snprintf(text, sizeof(text),
             "{\"groupList\":[{\"deviceList\":[{\"deviceGuid\":\"a\\nb\",\"parameters\":{}},"
             "{\"deviceGuid\":\"G1\",\"deviceName\":\"%s\",\"deviceType\":11,\"parameters\":{\"operate\":1}}]}]}",
             name);
    CHECK_INT(cc_devices_parse(text, d, 8, &total), 1);
    CHECK_INT(strlen(d[0].name), 63);
    CHECK(!strncmp(d[0].name, name, 63));
    CHECK(!d[0].ac);
}

static void test_state(void)
{
    // A cooling-only unit that is off.
    cc_ac_t ac = status_file("status.json", 3);
    CHECK_INT(ac.stamp_ms, 1767323045000LL);
    kb_state_t st;
    kb_caps_t caps;
    cc_mem_t m;
    cc_mem_init(&m);
    cc_mem_seen(&m, &ac);
    CHECK_INT(m.on_fan, -1); // it says nothing about the time it ran
    CHECK_INT(m.nanoe_on, 4);
    kb_caps_init(&caps);
    cc_to_caps(&ac, &caps);
    cc_to_state(&ac, &m, &st);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 23);
    CHECK_FLOAT(st.setpoint[KB_MODE_DRY], 23);
    CHECK_FLOAT(st.setpoint[KB_MODE_FAN], NAN);
    CHECK_FLOAT(st.room_temp, 28);
    CHECK_FLOAT(st.outdoor_temp, NAN); // 126
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(st.swing_v && st.swing_h);
    CHECK_INT(st.features, KB_FEAT_NANOE);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY)); // no fan mode: its flag says so
    CHECK(caps.fan_control && caps.fan_auto && caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(caps.swing_v && caps.swing_h);
    CHECK_INT(caps.features, KB_FEAT_NANOE | KB_FEAT_ECONO);
    CHECK(caps.room_temp && !caps.outdoor_temp && !caps.energy);
    CHECK_FLOAT(caps.setpoint_min, 16);
    CHECK_FLOAT(caps.setpoint_max, 30);
    CHECK_FLOAT(caps.setpoint_step, 0.5);

    // A sensor once seen stays, or its accessory would come and go.
    CHECK(status_with("status.json", "{}", "{\"insideTemperature\":null,\"outTemperature\":127}", 3, &ac));
    cc_to_caps(&ac, &caps);
    CHECK(caps.room_temp && !caps.outdoor_temp);
    cc_to_state(&ac, &m, &st);
    CHECK_FLOAT(st.room_temp, NAN);

    // One that runs.
    ac = status_file("status_heat.json", 3);
    kb_caps_init(&caps);
    cc_to_caps(&ac, &caps);
    cc_mem_seen(&m, &ac);
    cc_to_state(&ac, &m, &st);
    CHECK_INT(m.on_fan, 4);
    CHECK_INT(m.nanoe_on, 4); // off now, and what it was
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 21.5);
    CHECK_FLOAT(st.outdoor_temp, -3);
    CHECK_INT(st.fan, KB_FAN_L4);
    CHECK(!st.swing_v && !st.swing_h);
    CHECK_INT(st.features, KB_FEAT_ECONO);
    CHECK_INT(caps.modes, 0x1f);
    CHECK_INT(caps.features, KB_FEAT_NANOE | KB_FEAT_ECONO | KB_FEAT_POWERFUL);
    CHECK(caps.outdoor_temp);

    // Quiet hides the speed, Powerful doesn't.
    CHECK(status_with("status_heat.json", "{}", "{\"ecoMode\":2}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.fan, KB_FAN_QUIET);
    CHECK(status_with("status_heat.json", "{}", "{\"ecoMode\":1}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.fan, KB_FAN_L4);
    CHECK(st.features & KB_FEAT_POWERFUL);

    // nanoe on its own and drying clothes, both set from the app.
    CHECK(status_with("status_heat.json", "{}", "{\"operationMode\":4,\"lastSettingMode\":2}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.mode, KB_MODE_FAN);
    CHECK(status_with("status_heat.json", "{}", "{\"operationMode\":6}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.mode, KB_MODE_DRY);

    // iAUTO-X on a unit without Auto mode.
    CHECK(status_with("status.json", "{}", "{\"operationMode\":0,\"iAuto\":2,\"operate\":1}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK(status_with("status_heat.json", "{}", "{\"operationMode\":0}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_INT(st.mode, KB_MODE_AUTO);

    // Heating against frost: a target below the unit's range is shown.
    CHECK(status_with("status_heat.json", "{}", "{\"temperatureSet\":8,\"ecoMode\":1,\"fanSpeed\":5}", 3, &ac));
    cc_to_state(&ac, &m, &st);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 8);

    // Which louvres move.
    static const struct {
        const char *params;
        bool v, h;
    } SWING[] = {
        {"{\"fanAutoMode\":0}", true, true},
        {"{\"fanAutoMode\":1}", false, false},
        {"{\"fanAutoMode\":2}", true, false},
        {"{\"fanAutoMode\":3}", false, true},
        {"{\"fanAutoMode\":1,\"airSwingUD\":5}", true, false},
        {"{\"fanAutoMode\":null}", false, false},
    };
    for (size_t i = 0; i < sizeof(SWING) / sizeof(SWING[0]); i++) {
        CHECK(status_with("status_heat.json", "{}", SWING[i].params, 3, &ac));
        cc_to_state(&ac, &m, &st);
        CHECK_INT(st.swing_v, SWING[i].v);
        CHECK_INT(st.swing_h, SWING[i].h);
    }

    // Whether there are horizontal ones.
    static const struct {
        const char *outer, *params;
        int type;
        bool has;
    } LR[] = {
        {"{}", "{}", 3, true},
        {"{\"airSwingLR\":false}", "{}", 3, false},
        {"{}", "{\"airSwingLR\":6}", 3, false},
        {"{}", "{\"airDirection\":1}", 3, false},
        {"{}", "{\"airDirection\":3}", 3, false},
        {"{}", "{\"airDirection\":2}", 3, true},
        {"{}", "{\"airDirection\":1}", 7, true},
        {"{}", "{}", 4, false},
        {"{}", "{}", -1, true},
    };
    for (size_t i = 0; i < sizeof(LR) / sizeof(LR[0]); i++) {
        CHECK(status_with("status_heat.json", LR[i].outer, LR[i].params, LR[i].type, &ac));
        kb_caps_init(&caps);
        cc_to_caps(&ac, &caps);
        CHECK_INT(caps.swing_h, LR[i].has);
    }

    // No flags at all.
    CHECK(cc_status_parse("{\"parameters\":{\"operate\":1}}", 3, &ac));
    kb_caps_init(&caps);
    cc_to_caps(&ac, &caps);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY));
    cc_to_state(&ac, &m, &st);
    CHECK(st.power);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], NAN);

    CHECK(!cc_status_parse("{\"parameters\":{}}", 3, &ac));
    CHECK(!cc_status_parse("{\"parameters\":{\"operate\":\"x\"}}", 3, &ac));
    CHECK(!cc_status_parse("{\"code\":5005}", 3, &ac));
    CHECK(!cc_status_parse("", 3, &ac));
    CHECK(!cc_status_parse(NULL, 3, &ac));
}

static void test_ducted(void)
{
    // Numbers as text, three fan speeds, no louvres.
    cc_ac_t ac = status_file("status_ducted.json", 4);
    kb_state_t st;
    kb_caps_t caps;
    cc_mem_t m;
    cc_mem_init(&m);
    kb_caps_init(&caps);
    cc_to_caps(&ac, &caps);
    cc_to_state(&ac, &m, &st);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_FAN);
    CHECK_FLOAT(st.room_temp, 24);
    CHECK_FLOAT(st.outdoor_temp, NAN);
    CHECK_INT(caps.fan_levels, 3);
    CHECK_INT(st.fan, KB_FAN_L3); // the service's 5
    CHECK(!caps.fan_quiet && !caps.swing_v && !caps.swing_h);
    CHECK_INT(caps.features, 0);

    static const struct {
        const char *outer;
        int levels;
        bool swing;
    } D[] = {
        {"{\"fanSpeedMode\":0,\"fanDirectionMode\":5}", 0, true},
        {"{\"fanSpeedMode\":5,\"fanDirectionMode\":3}", 5, false},
        {"{\"fanSpeedMode\":null,\"fanDirectionMode\":null}", 5, true},
    };
    for (size_t i = 0; i < sizeof(D) / sizeof(D[0]); i++) {
        CHECK(status_with("status_ducted.json", D[i].outer, "{}", 10, &ac));
        kb_caps_init(&caps);
        cc_to_caps(&ac, &caps);
        CHECK_INT(caps.fan_levels, D[i].levels);
        CHECK_INT(caps.fan_control, D[i].levels > 0);
        CHECK_INT(caps.fan_auto, D[i].levels > 0);
        CHECK_INT(caps.swing_v, D[i].swing);
    }
}

// The "parameters" a change sends, as text; "" for no request.
static char s_params[256];
static cc_command_t s_cmd;

static const char *params_of(const cc_ac_t *ac, const cc_mem_t *m, const kb_change_t *chg)
{
    s_params[0] = '\0';
    CHECK(cc_command("G+1", ac, m, chg, &s_cmd));
    if (s_cmd.body) {
        cJSON *root = cJSON_Parse(s_cmd.body);
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(root, "deviceGuid")), "G+1");
        cJSON *p = cJSON_GetObjectItem(root, "parameters");
        CHECK(p && p->child); // an empty one is refused with 500
        char *s = cJSON_PrintUnformatted(p);
        CHECK(strlen(s) < sizeof(s_params));
        snprintf(s_params, sizeof(s_params), "%s", s);
        free(s);
        cJSON_Delete(root);
        free(s_cmd.body);
        s_cmd.body = NULL;
        CHECK(s_cmd.sent != 0);
    } else {
        CHECK_INT(s_cmd.sent, 0);
    }
    return s_params;
}

static kb_change_t change(uint32_t mask)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = mask;
    c.setpoint_mode = -1;
    return c;
}

static void test_commands(void)
{
    cc_ac_t on = status_file("status_heat.json", 3), off;
    CHECK(status_with("status_heat.json", "{}", "{\"operate\":0}", 3, &off));
    cc_mem_t none, m;
    cc_mem_init(&none);
    m = none;
    cc_mem_seen(&m, &on);

    // Power.
    kb_change_t c = change(KB_CHG_POWER);
    CHECK_STR(params_of(&on, &m, &c), "{\"operate\":0}");
    CHECK_INT(s_cmd.after.operate, 0);
    c.power = true;
    CHECK_STR(params_of(&on, &m, &c), "{\"operate\":1}");
    CHECK_STR(params_of(&off, &none, &c), "{\"operate\":1}"); // nothing is remembered
    CHECK_STR(params_of(&off, &m, &c), "{\"operate\":1,\"fanSpeed\":4,\"ecoMode\":0}");
    cc_mem_t was = m;
    was.on_eco = 2;
    CHECK_STR(params_of(&off, &was, &c), "{\"operate\":1,\"fanSpeed\":4,\"ecoMode\":2}");
    was.on_eco = 1; // Powerful doesn't come back
    CHECK_STR(params_of(&off, &was, &c), "{\"operate\":1,\"fanSpeed\":4,\"ecoMode\":0}");
    c.mask |= KB_CHG_FAN; // unless the person chose a speed
    c.fan = KB_FAN_L2;
    CHECK_STR(params_of(&off, &was, &c), "{\"operate\":1,\"fanSpeed\":2,\"ecoMode\":0}");

    // Mode.
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_COOL;
    CHECK_STR(params_of(&on, &m, &c), "{\"operationMode\":2}");
    static const struct {
        uint8_t mode;
        const char *want;
    } MODES[] = {
        {KB_MODE_AUTO, "{\"operationMode\":0}"}, {KB_MODE_HEAT, "{\"operationMode\":3}"},
        {KB_MODE_DRY, "{\"operationMode\":1}"},  {KB_MODE_FAN, "{\"operationMode\":4}"},
    };
    for (size_t i = 0; i < sizeof(MODES) / sizeof(MODES[0]); i++) {
        c.mode = MODES[i].mode;
        CHECK_STR(params_of(&on, &m, &c), MODES[i].want);
    }
    cc_ac_t x = on;
    x.iauto = 2; // or it would stay in iAUTO-X
    c.mode = KB_MODE_HEAT;
    CHECK_STR(params_of(&x, &m, &c), "{\"operationMode\":3,\"iAuto\":1}");
    x.has_heat = 0;
    CHECK_STR(params_of(&x, &m, &c), "");

    // A mode chosen while it is off starts nothing. It goes with the next
    // "on" and shows until then.
    c.mode = KB_MODE_COOL;
    CHECK_STR(params_of(&off, &m, &c), "");
    CHECK_INT(s_cmd.mem.pending, CC_MODE_COOL);
    cc_mem_t waits = s_cmd.mem;
    kb_state_t st;
    cc_to_state(&off, &waits, &st);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK(!st.power);
    cc_mem_seen(&waits, &off);
    CHECK_INT(waits.pending, CC_MODE_COOL);
    c = change(KB_CHG_POWER);
    c.power = true;
    CHECK_STR(params_of(&off, &waits, &c), "{\"operate\":1,\"operationMode\":2,\"fanSpeed\":4,\"ecoMode\":0}");
    CHECK_INT(s_cmd.mem.pending, -1);
    cc_mem_seen(&waits, &on); // it was turned on elsewhere
    CHECK_INT(waits.pending, -1);
    c.mask |= KB_CHG_MODE;
    c.mode = KB_MODE_DRY;
    CHECK_STR(params_of(&off, &m, &c), "{\"operate\":1,\"operationMode\":1,\"fanSpeed\":4,\"ecoMode\":0}");
    c.power = false;
    CHECK_STR(params_of(&on, &m, &c), "{\"operate\":0}");
    CHECK_INT(s_cmd.mem.pending, CC_MODE_DRY);

    // The target never says "operate", whatever the unit does.
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 24.26f;
    CHECK_STR(params_of(&on, &m, &c), "{\"temperatureSet\":24.5}");
    CHECK_STR(params_of(&off, &m, &c), "{\"temperatureSet\":24.5}");
    c.setpoint = 8;
    CHECK_STR(params_of(&on, &m, &c), "{\"temperatureSet\":16}");
    c.setpoint = 32;
    CHECK_STR(params_of(&on, &m, &c), "{\"temperatureSet\":30}");
    c.setpoint = NAN;
    CHECK_STR(params_of(&on, &m, &c), "");
    c.setpoint = 25;
    c.setpoint_mode = KB_MODE_COOL; // the unit heats: that target isn't in use
    CHECK_STR(params_of(&on, &m, &c), "");
    c.setpoint_mode = KB_MODE_HEAT;
    CHECK_STR(params_of(&on, &m, &c), "{\"temperatureSet\":25}");
    c.setpoint_mode = KB_MODE_COOL;
    c.mask |= KB_CHG_MODE;
    c.mode = KB_MODE_COOL;
    CHECK_STR(params_of(&on, &m, &c), "{\"operationMode\":2,\"temperatureSet\":25}");
    CHECK_STR(params_of(&off, &m, &c), "{\"temperatureSet\":25}"); // and the mode waits
    c.setpoint_mode = -1;
    c.mode = KB_MODE_FAN;
    CHECK_STR(params_of(&on, &m, &c), "{\"operationMode\":4}");

    // Fan speeds end Quiet and Powerful.
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_AUTO;
    CHECK_STR(params_of(&on, &m, &c), "{\"fanSpeed\":0,\"ecoMode\":0}");
    c.fan = KB_FAN_L5;
    CHECK_STR(params_of(&on, &m, &c), "{\"fanSpeed\":5,\"ecoMode\":0}");
    c.fan = KB_FAN_L10;
    CHECK_STR(params_of(&on, &m, &c), "{\"fanSpeed\":5,\"ecoMode\":0}");
    c.fan = KB_FAN_QUIET;
    CHECK_STR(params_of(&on, &m, &c), "{\"ecoMode\":2}");
    CHECK_INT(s_cmd.after.fan, 4); // its speed stays
    x = on;
    x.has_quiet = 0;
    CHECK_STR(params_of(&x, &m, &c), "{\"fanSpeed\":1,\"ecoMode\":0}");

    // Features.
    c = change(KB_CHG_FEATURES);
    c.feature_mask = c.feature_values = KB_FEAT_POWERFUL;
    CHECK_STR(params_of(&on, &m, &c), "{\"ecoMode\":1}");
    c.feature_values = 0;
    CHECK_STR(params_of(&on, &m, &c), ""); // it is off already
    x = on;
    x.eco = 1;
    CHECK_STR(params_of(&x, &m, &c), "{\"ecoMode\":0}");
    x.eco = 2; // Quiet isn't Powerful
    CHECK_STR(params_of(&x, &m, &c), "");
    c.feature_mask = c.feature_values = KB_FEAT_NANOE;
    CHECK_STR(params_of(&on, &m, &c), "{\"nanoe\":2}");
    cc_mem_t four = m;
    four.nanoe_on = 4;
    CHECK_STR(params_of(&on, &four, &c), "{\"nanoe\":4}");
    c.feature_values = 0;
    CHECK_STR(params_of(&on, &four, &c), "{\"nanoe\":1}");
    c.feature_mask = c.feature_values = KB_FEAT_ECONO;
    CHECK_STR(params_of(&on, &m, &c), "{\"ecoNavi\":2}");
    x = status_file("status.json", 3);
    CHECK_STR(params_of(&x, &none, &c), "{\"ecoFunctionData\":2}");
    c.feature_mask = c.feature_values = KB_FEAT_STREAMER; // not Panasonic's
    CHECK_STR(params_of(&on, &m, &c), "");
    CHECK_INT(s_cmd.mem.pending, m.pending);
    c = change(0);
    CHECK_STR(params_of(&on, &m, &c), "");

    // Nothing the bridge must never send is among them.
    c = change(0x7f);
    c.power = true;
    c.setpoint = 20;
    c.fan = KB_FAN_L1;
    c.feature_mask = c.feature_values = 0xffffffff;
    params_of(&off, &m, &c);
    static const char *const NEVER[] = {"zone", "fireplace", "insideCleaning", "summerHouse", "-1", "null"};
    for (size_t i = 0; i < sizeof(NEVER) / sizeof(NEVER[0]); i++) {
        CHECK(!strstr(s_params, NEVER[i]));
    }

    // A ducted unit: three speeds are the service's 1, 3 and 5.
    x = status_file("status_ducted.json", 4);
    c = change(KB_CHG_FAN);
    static const uint8_t FAN[] = {KB_FAN_L1, KB_FAN_L2, KB_FAN_L3, KB_FAN_L5};
    static const char *const SPEED[] = {"{\"fanSpeed\":1,\"ecoMode\":0}", "{\"fanSpeed\":3,\"ecoMode\":0}",
                                        "{\"fanSpeed\":5,\"ecoMode\":0}", "{\"fanSpeed\":5,\"ecoMode\":0}"};
    for (int i = 0; i < 4; i++) {
        c.fan = FAN[i];
        CHECK_STR(params_of(&x, &none, &c), SPEED[i]);
    }
    x.fan_steps = 0;
    CHECK_STR(params_of(&x, &none, &c), "");
    c = change(KB_CHG_SWING_V | KB_CHG_SWING_H | KB_CHG_FEATURES);
    c.swing_v = c.swing_h = true;
    c.feature_mask = c.feature_values = KB_FEAT_POWERFUL | KB_FEAT_NANOE;
    CHECK_STR(params_of(&x, &none, &c), "");
    x.operate = 0; // no speed to send again
    c = change(KB_CHG_POWER);
    c.power = true;
    CHECK_STR(params_of(&x, &m, &c), "{\"operate\":1}");
}

static void test_louvres(void)
{
    // Every state of the two louvres against every wish for one of them.
    cc_mem_t none;
    cc_mem_init(&none);
    static const int AUTO[2][2] = {{1, 3}, {2, 0}}; // [vertical][horizontal]
    for (int v = 0; v < 2; v++) {
        for (int h = 0; h < 2; h++) {
            char p[64];
            cc_ac_t ac;
            snprintf(p, sizeof(p), "{\"fanAutoMode\":%d,\"airSwingUD\":3,\"airSwingLR\":4}", AUTO[v][h]);
            CHECK(status_with("status_heat.json", "{}", p, 3, &ac));
            for (int want = 0; want < 2; want++) {
                kb_change_t c = change(KB_CHG_SWING_V);
                c.swing_v = want;
                char w[96];
                snprintf(w, sizeof(w), "{\"fanAutoMode\":%d%s}", AUTO[want][h], want ? "" : ",\"airSwingUD\":2");
                CHECK_STR(params_of(&ac, &none, &c), w);
                CHECK_INT(s_cmd.after.lr, 4); // the other louvre's position is let be
                c = change(KB_CHG_SWING_H);
                c.swing_h = want;
                snprintf(w, sizeof(w), "{\"fanAutoMode\":%d%s}", AUTO[v][want], want ? "" : ",\"airSwingLR\":2");
                CHECK_STR(params_of(&ac, &none, &c), w);
                CHECK_INT(s_cmd.after.ud, 3);
                // What the bridge then shows is what was asked for.
                kb_state_t st;
                cc_to_state(&s_cmd.after, &none, &st);
                CHECK_INT(st.swing_h, want);
                CHECK_INT(st.swing_v, v);
            }
            for (int both = 0; both < 4; both++) {
                kb_change_t c = change(KB_CHG_SWING_V | KB_CHG_SWING_H);
                c.swing_v = both & 1;
                c.swing_h = both & 2;
                params_of(&ac, &none, &c);
                CHECK_INT(s_cmd.after.fan_auto, AUTO[both & 1][both >> 1]);
            }
        }
    }
    // Swinging by its position: stopping it moves it to the middle, and
    // the other louvre's change doesn't touch it.
    cc_ac_t ac;
    CHECK(status_with("status_heat.json", "{}", "{\"fanAutoMode\":1,\"airSwingUD\":5}", 3, &ac));
    kb_change_t c = change(KB_CHG_SWING_V);
    CHECK_STR(params_of(&ac, &none, &c), "{\"fanAutoMode\":1,\"airSwingUD\":2}");
    c = change(KB_CHG_SWING_H);
    c.swing_h = true;
    CHECK_STR(params_of(&ac, &none, &c), "{\"fanAutoMode\":3}");
    // Without horizontal louvres.
    CHECK(status_with("status_heat.json", "{\"airSwingLR\":false}", "{}", 3, &ac));
    CHECK_STR(params_of(&ac, &none, &c), "");
}

static void test_overlay(void)
{
    // The cloud still shows what was before the command.
    cc_ac_t old = status_file("status_heat.json", 3), now = old;
    cc_mem_t none;
    cc_mem_init(&none);
    kb_change_t c = change(KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN);
    c.mode = KB_MODE_COOL;
    c.setpoint = 26;
    c.fan = KB_FAN_L1;
    params_of(&old, &none, &c);
    CHECK_INT(s_cmd.sent, CC_P_MODE | CC_P_TEMP | CC_P_FAN | CC_P_ECO);
    now.inside = 25;
    now.nanoe = 3;
    cc_overlay(&now, &s_cmd.after, s_cmd.sent);
    CHECK_INT(now.mode, CC_MODE_COOL);
    CHECK_FLOAT(now.set_temp, 26);
    CHECK_INT(now.fan, 1);
    CHECK_FLOAT(now.inside, 25); // and what the command didn't touch is the cloud's
    CHECK_INT(now.nanoe, 3);
    now = old;
    cc_overlay(&now, &s_cmd.after, 0);
    CHECK_INT(now.mode, CC_MODE_HEAT);
    now = old;
    cc_overlay(&now, &s_cmd.after, CC_P_FAN);
    CHECK_INT(now.fan, 1);
    CHECK_INT(now.mode, CC_MODE_HEAT);
}

static void test_budget(void)
{
    cc_budget_t b = {0};
    int64_t t = 5 * CC_US;
    CHECK_INT(cc_budget_wait_ms(&b, t), 0);
    for (int i = 0; i < CC_BUDGET_HOLD; i++) {
        CHECK(cc_budget_take(&b, t, false));
    }
    CHECK(!cc_budget_take(&b, t, false));
    uint32_t wait = cc_budget_wait_ms(&b, t);
    CHECK(wait > 59000 && wait <= 60001);
    CHECK(cc_budget_take(&b, t, true)); // a person's command goes out all the same,
    wait = cc_budget_wait_ms(&b, t);
    CHECK(wait > 119000 && wait <= 120001); // and polls wait longer for it
    CHECK(cc_budget_take(&b, t + 121 * CC_US, false));
    // At most so much is saved up, and at most so much owed.
    t += 100 * 3600 * CC_US;
    for (int i = 0; i < CC_BUDGET_HOLD; i++) {
        CHECK(cc_budget_take(&b, t, false));
    }
    CHECK(!cc_budget_take(&b, t, false));
    for (int i = 0; i < 100; i++) {
        cc_budget_take(&b, t, true);
    }
    CHECK(cc_budget_wait_ms(&b, t) <= (CC_BUDGET_HOLD + 1) * 60000 + 1);

    static const struct {
        int units;
        uint32_t on, off;
    } I[] = {{1, 300, 900}, {3, 300, 900}, {4, 320, 960}, {8, 640, 1800}, {12, 960, 1800}, {24, 1920, 1920}};
    for (size_t i = 0; i < sizeof(I) / sizeof(I[0]); i++) {
        CHECK_INT(cc_interval_s(I[i].units, true), I[i].on);
        CHECK_INT(cc_interval_s(I[i].units, false), I[i].off);
        // All of them running stay within the budget.
        CHECK(3600.0 * I[i].units / I[i].on <= CC_BUDGET_HOUR);
    }
    CHECK_INT(cc_interval_s(0, true), 300);

    cc_pause_t p = {0};
    t = CC_US;
    CHECK(!cc_pause_on(&p, t));
    static const uint32_t MIN[] = {15, 30, 60, 120, 240, 240};
    for (int i = 0; i < 6; i++) {
        CHECK_INT(cc_pause_begin(&p, t), MIN[i] * 60);
        CHECK(cc_pause_on(&p, t + (MIN[i] * 60 - 1) * CC_US));
        t += MIN[i] * 60 * CC_US;
        CHECK(!cc_pause_on(&p, t));
    }
    t += 9 * 3600 * CC_US;
    CHECK_INT(cc_pause_begin(&p, t), 15 * 60);
}

static void test_reads(void)
{
    cc_sched_t s;
    uint32_t wait;
    int64_t t = 10 * CC_US, start = 0;

    // A new unit needs its status, one known from before starts with the
    // device list and gets its status in its turn.
    cc_sched_init(&s);
    CHECK_INT(cc_sched_plan(&s, t, false, &wait), CC_READ_CACHED);
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_LIST);
    wait = cc_sched_done(&s, t, CC_READ_LIST, CC_GOT_STATE, 300, &start);
    CHECK(wait > 19000 && wait <= 20001);
    CHECK_INT(cc_sched_plan(&s, t + 5 * CC_US, true, &wait), CC_READ_WAIT);
    CHECK(wait > 14000 && wait <= 15001);
    t += 20 * CC_US;

    // Every sixth read asks the unit itself.
    int live = 0;
    for (int i = 1; i <= 24; i++) {
        cc_read_t r = cc_sched_plan(&s, t, true, &wait);
        CHECK_INT(r, i % CC_LIVE_EVERY ? CC_READ_CACHED : CC_READ_LIVE);
        live += r == CC_READ_LIVE;
        wait = cc_sched_done(&s, t, r, CC_GOT_STATE, 300, &start);
        CHECK(wait > 299000 && wait <= 300001);
        t += 300 * CC_US;
    }
    CHECK_INT(live, 4);

    // After a command: 8 s, then the unit itself, once.
    cc_sched_done(&s, t, CC_READ_CACHED, CC_GOT_STATE, 300, &start);
    t += 100 * CC_US;
    cc_sched_command(&s, t, true);
    CHECK_INT(cc_sched_plan(&s, t + 2 * CC_US, true, &wait), CC_READ_WAIT);
    CHECK(wait > 5000 && wait <= 6001);
    CHECK_INT(cc_sched_plan(&s, t + 8 * CC_US, true, &wait), CC_READ_LIVE);
    t += 8 * CC_US;
    cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_STATE, 300, &start);
    CHECK_INT(cc_sched_plan(&s, t + 2 * CC_US, true, &wait), CC_READ_WAIT);

    // A command that failed is no reason to read; a person's wish is, but
    // not twice in half a minute.
    t += 100 * CC_US;
    cc_sched_command(&s, t, false);
    CHECK_INT(cc_sched_plan(&s, t + CC_US, true, &wait), CC_READ_WAIT);
    CHECK_INT(cc_sched_plan(&s, t + 10 * CC_US, true, &wait), CC_READ_LIVE);
    t += 10 * CC_US;
    cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_STATE, 300, &start);
    CHECK_INT(cc_sched_plan(&s, t + 20 * CC_US, true, &wait), CC_READ_WAIT);
    CHECK_INT(cc_sched_plan(&s, t + 31 * CC_US, true, &wait), CC_READ_LIVE);

    // It answered live before and stops: gone after three, back with one.
    for (int i = 0; i < 3; i++) {
        CHECK(!cc_sched_gone(&s));
        t += 300 * CC_US;
        CHECK_INT(cc_sched_plan(&s, t, true, &wait), i ? CC_READ_LIVE : CC_READ_CACHED);
        cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_NO_ANSWER, 300, &start);
        cc_sched_t after = s;
        cc_sched_done(&after, t, CC_READ_CACHED, CC_GOT_STATE, 300, &start);
        CHECK_INT(after.live_fails, i + 1); // what the cloud last heard isn't an answer
        CHECK_INT(after.cached_left, 0);
    }
    CHECK(cc_sched_gone(&s));
    t += 300 * CC_US;
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_LIVE);
    cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_STATE, 300, &start);
    CHECK(!cc_sched_gone(&s));

    // One that never answers live is read from the cloud's memory.
    cc_sched_init(&s);
    cc_sched_done(&s, t, CC_READ_CACHED, CC_GOT_STATE, 300, &start);
    cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_NO_ANSWER, 300, &start);
    for (int i = 0; i < CC_LIVE_AGAIN; i++) {
        t += 300 * CC_US;
        CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_CACHED);
        cc_sched_done(&s, t, CC_READ_CACHED, CC_GOT_STATE, 300, &start);
    }
    t += 300 * CC_US;
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_LIVE);
    for (int i = 0; i < 5; i++) {
        cc_sched_done(&s, t, CC_READ_LIVE, CC_GOT_NO_ANSWER, 300, &start);
    }
    CHECK(!cc_sched_gone(&s));

    // Trouble: longer and longer, up to half an hour.
    static const uint32_t AGAIN[] = {300, 600, 1200, 1800, 1800};
    for (int i = 0; i < 5; i++) {
        wait = cc_sched_done(&s, t, CC_READ_CACHED, CC_GOT_TROUBLE, 300, &start);
        CHECK(wait > AGAIN[i] * 1000 - 1000 && wait <= AGAIN[i] * 1000 + 1);
        t += (int64_t)wait * 1000;
    }
    wait = cc_sched_done(&s, t, CC_READ_CACHED, CC_GOT_STATE, 300, &start);
    CHECK(wait > 299000 && wait <= 300001);

    // Trouble before the first state: a minute, then longer.
    cc_sched_init(&s);
    wait = cc_sched_done(&s, t, CC_READ_LIST, CC_GOT_TROUBLE, 300, &start);
    CHECK(wait > 59000 && wait <= 60001);
    CHECK_INT(cc_sched_plan(&s, t + 10 * CC_US, true, &wait), CC_READ_WAIT);
    CHECK_INT(cc_sched_plan(&s, t + 61 * CC_US, true, &wait), CC_READ_LIST);
}

// A bridge that runs for a day: how often it asks, and that it never asks
// in a burst.
static void test_day(int units, bool known)
{
    cc_sched_t s[24];
    int64_t next[24], start = 0;
    cc_budget_t b = {0};
    int64_t sent[4096];
    int n = 0, seen = 0;
    int64_t listed = -1;
    for (int i = 0; i < units; i++) {
        cc_sched_init(&s[i]);
        next[i] = (10 + 2 * i) * CC_US;
    }
    for (int64_t t = CC_US; t < 24 * 3600 * CC_US; t += CC_US) {
        for (int i = 0; i < units; i++) {
            if (t < next[i]) {
                continue;
            }
            uint32_t wait;
            cc_read_t r = cc_sched_plan(&s[i], t, known, &wait);
            if (r == CC_READ_WAIT) {
                next[i] = t + (int64_t)wait * 1000;
                continue;
            }
            if (r != CC_READ_LIST || listed < 0) {
                if (!cc_budget_take(&b, t, false)) {
                    next[i] = t + (int64_t)cc_budget_wait_ms(&b, t) * 1000;
                    continue;
                }
                CHECK(n < 4096);
                sent[n++] = t;
                listed = r == CC_READ_LIST ? t : listed;
            }
            if (!s[i].seen) {
                seen++;
            }
            next[i] = t + (int64_t)cc_sched_done(&s[i], t, r, CC_GOT_STATE, cc_interval_s(units, true), &start) * 1000;
        }
    }
    CHECK_INT(seen, units);
    int most = 0, first = 0;
    for (int i = 0, j = 0; i < n; i++) { // the most in any hour
        while (sent[i] - sent[j] >= 3600 * CC_US) {
            j++;
        }
        most = i - j + 1 > most ? i - j + 1 : most;
        first += sent[i] < 60 * CC_US;
    }
    CHECK(most <= CC_BUDGET_HOUR + CC_BUDGET_HOLD);
    CHECK(n <= 24 * CC_BUDGET_HOUR + CC_BUDGET_HOLD);
    CHECK(first <= (known ? 5 : CC_BUDGET_HOLD + 1));
}

// The account works again after polls failed without it: every unit is due,
// and none of them asks live, however its reads stood.
static void test_again(void)
{
    int64_t t = 5000 * CC_US;
    uint32_t wait;
    cc_sched_t s;
    cc_sched_init(&s);
    s.seen = true;
    s.cached_left = 0;
    s.due_us = t + 1800 * CC_US;
    s.read_us = t - 60 * CC_US;
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_LIVE);
    cc_sched_again(&s, t);
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_CACHED);
    CHECK_INT(cc_sched_plan(&s, t + 5 * CC_US, true, &wait), CC_READ_CACHED); // put off first
    cc_sched_command(&s, t - 60 * CC_US, true);
    cc_sched_again(&s, t);
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_CACHED);

    cc_sched_init(&s); // failed before its first state
    s.due_us = t + 1800 * CC_US;
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_WAIT);
    cc_sched_again(&s, t);
    CHECK_INT(cc_sched_plan(&s, t, true, &wait), CC_READ_LIST);
    CHECK_INT(cc_sched_plan(&s, t, false, &wait), CC_READ_CACHED);
}

int main(void)
{
    test_requests();
    test_version();
    test_answers();
    test_devices();
    test_state();
    test_ducted();
    test_commands();
    test_louvres();
    test_overlay();
    test_budget();
    test_reads();
    test_again();
    static const int UNITS[] = {1, 3, 8, 24};
    for (int i = 0; i < 4; i++) {
        test_day(UNITS[i], true);
        test_day(UNITS[i], false);
    }
    return check_done();
}
