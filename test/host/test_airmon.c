// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the AIRMON integration's pure parts: sign-in bodies and
// replies, the access token's claims, the device list, unit status in both
// message forms, the mapping to kb_core's climate kind, and the command
// messages. The fixtures under fixtures/airmon/ were written by hand from
// the fields the vendor's app reads and writes, with fake identifiers.

#include <stdlib.h>
#include <string.h>

#include "airmon_proto.h"
#include "check.h"
#include "cJSON.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/airmon/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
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

// A token of jwts.json, as a malloc'd copy.
static char *jwt(const char *name)
{
    char *s = fixture("jwts.json");
    cJSON *o = cJSON_Parse(s);
    const char *t = str_of(o, name);
    char *out = t ? strdup(t) : NULL;
    cJSON_Delete(o);
    free(s);
    CHECK(out != NULL);
    return out;
}

static void test_bodies(void)
{
    char *b = am_auth_body("tester@example.com", "p\"w\\d");
    cJSON *o = cJSON_Parse(b);
    CHECK_STR(str_of(o, "email"), "tester@example.com");
    CHECK_STR(str_of(o, "password"), "p\"w\\d");
    CHECK_STR(str_of(o, "grant_type"), "password");
    CHECK_STR(str_of(o, "client_id"), AM_CLIENT_ID);
    cJSON_Delete(o);
    free(b);

    b = am_refresh_body("fake-refresh-token-0001");
    o = cJSON_Parse(b);
    CHECK_STR(str_of(o, "grant_type"), "refresh_token");
    CHECK_STR(str_of(o, "refresh_token"), "fake-refresh-token-0001");
    CHECK_STR(str_of(o, "client_id"), AM_CLIENT_ID);
    CHECK(cJSON_GetObjectItem(o, "password") == NULL);
    cJSON_Delete(o);
    free(b);
}

static void test_tokens(void)
{
    char *s = fixture("auth.json");
    char *access, *refresh;
    CHECK(am_parse_tokens(s, &access, &refresh));
    CHECK(access && !strncmp(access, "eyJ", 3));
    CHECK_STR(refresh, "fake-refresh-token-0001");

    int64_t iat, exp;
    CHECK(am_jwt_times(access, &iat, &exp));
    CHECK_INT(iat, 1700000000);
    CHECK_INT(exp, 1700003600);

    // acl.all as a list: compared without regard to case or separators.
    CHECK(am_jwt_has_acl(access));
    CHECK(am_jwt_acl_covers(access, "0a1b2c3d4e5f"));
    CHECK(am_jwt_acl_covers(access, "0A:1B:2C:3D:4E:5F"));
    CHECK(am_jwt_acl_covers(access, "a0b1c2d3e4f5"));
    CHECK(!am_jwt_acl_covers(access, "0a1b2c3d4e50"));
    CHECK(!am_jwt_acl_covers(access, "0a1b2c3d4e5f00"));
    CHECK(!am_jwt_acl_covers(access, ""));
    CHECK(!am_jwt_acl_covers(access, NULL));
    free(access);
    free(refresh);
    free(s);

    // acl.all as one text.
    char *t = jwt("acl_text");
    CHECK(am_jwt_has_acl(t));
    CHECK(am_jwt_acl_covers(t, "0a1b2c3d4e5f"));
    CHECK(am_jwt_acl_covers(t, "A0B1C2D3E4F5"));
    CHECK(!am_jwt_acl_covers(t, "ffffffffffff"));
    free(t);

    t = jwt("no_acl");
    CHECK(am_jwt_times(t, &iat, &exp));
    CHECK_INT(exp, 1700003600);
    CHECK(!am_jwt_has_acl(t));
    CHECK(!am_jwt_acl_covers(t, "0a1b2c3d4e5f"));
    free(t);

    t = jwt("bad_payload");
    CHECK(!am_jwt_times(t, &iat, &exp));
    CHECK_INT(exp, 0);
    CHECK(!am_jwt_has_acl(t));
    free(t);
    t = jwt("not_jwt");
    CHECK(!am_jwt_times(t, &iat, &exp));
    free(t);
    CHECK(!am_jwt_times(NULL, &iat, &exp));

    // A refresh reply may carry no new refresh token.
    CHECK(am_parse_tokens("{\"access_token\":\"a.b.c\"}", &access, &refresh));
    CHECK_STR(access, "a.b.c");
    CHECK(refresh == NULL);
    free(access);
    CHECK(!am_parse_tokens("{\"error\":\"invalid_grant\"}", &access, &refresh));
    CHECK(access == NULL && refresh == NULL);
    CHECK(!am_parse_tokens("{\"access_token\":\"\"}", &access, &refresh));
    CHECK(!am_parse_tokens("not json", &access, &refresh));
    CHECK(!am_parse_tokens(NULL, &access, &refresh));
}

static void test_profile(void)
{
    char *s = fixture("profile.json");
    int64_t id;
    char email[64];
    CHECK(am_parse_profile(s, &id, email, sizeof(email)));
    CHECK_INT(id, 1001);
    CHECK_STR(email, "tester@example.com");
    free(s);

    CHECK(am_parse_profile("{\"user\":{\"id\":\"77\",\"email\":\"x@example.com\"}}", &id, email, sizeof(email)));
    CHECK_INT(id, 77);
    CHECK_STR(email, "x@example.com");
    CHECK(!am_parse_profile("{\"email\":\"x@example.com\"}", &id, email, sizeof(email)));
    CHECK_INT(id, 0);
    CHECK(!am_parse_profile("[]", &id, email, sizeof(email)));
}

static void test_ids_and_topics(void)
{
    char local[AM_LOCAL_ID_MAX + 1];
    am_local_id("0A:1B:2C:3D:4E:5F", local);
    CHECK_STR(local, "0a1b2c3d4e5f");
    am_local_id("0a1b2c3d4e5f", local);
    CHECK_STR(local, "0a1b2c3d4e5f");
    am_local_id(NULL, local);
    CHECK_STR(local, "");

    char shown[18];
    am_mac_display("0A1B2C3D4E5F", shown);
    CHECK_STR(shown, "0a:1b:2c:3d:4e:5f");
    am_mac_display("0a1b2c", shown);
    CHECK_STR(shown, "");

    char topic[AM_TOPIC_LEN];
    CHECK(am_topic(topic, sizeof(topic), "0a1b2c3d4e5f", "status/json"));
    CHECK_STR(topic, "devices/0a1b2c3d4e5f/status/json");
    CHECK(am_topic(topic, sizeof(topic), "A0B1C2D3E4F5", "control/json"));
    CHECK_STR(topic, "devices/A0B1C2D3E4F5/control/json");
    CHECK(!am_topic(topic, sizeof(topic), "a/b", "status/json"));
    CHECK(!am_topic(topic, sizeof(topic), "#", "status/json"));
    CHECK(!am_topic(topic, sizeof(topic), "", "status/json"));
    CHECK(!am_topic(topic, 10, "0a1b2c3d4e5f", "status/json"));

    char mac[AM_MAC_LEN];
    const char *t = "devices/0a1b2c3d4e5f/status/json";
    CHECK(am_topic_status_mac(t, strlen(t), mac, sizeof(mac)));
    CHECK_STR(mac, "0a1b2c3d4e5f");
    t = "devices/0a1b2c3d4e5f/control/json";
    CHECK(!am_topic_status_mac(t, strlen(t), mac, sizeof(mac)));
    t = "devices/a/b/status/json";
    CHECK(!am_topic_status_mac(t, strlen(t), mac, sizeof(mac)));
    t = "devices//status/json";
    CHECK(!am_topic_status_mac(t, strlen(t), mac, sizeof(mac)));
    // Topics from esp-mqtt are not NUL-terminated.
    t = "devices/0a1b2c3d4e5f/status/jsonXX";
    CHECK(am_topic_status_mac(t, strlen(t) - 2, mac, sizeof(mac)));
}

static void test_devices(void)
{
    char *s = fixture("devices.json");
    am_device_t d[4];
    CHECK_INT(am_parse_devices(s, d, 4), 2);
    CHECK_INT(d[0].id, 501);
    CHECK_STR(d[0].mac, "0a1b2c3d4e5f");
    CHECK_STR(d[0].name, "Living room");
    CHECK_STR(d[0].model, "TEST-MODEL-1");
    CHECK_STR(d[0].firmware, "1.0.0");
    CHECK_INT(d[0].online, 1);
    CHECK_INT(d[1].id, 502);
    CHECK_STR(d[1].mac, "A0B1C2D3E4F5");
    CHECK_STR(d[1].model, "");
    CHECK_INT(d[1].online, 0);
    CHECK_INT(am_parse_devices(s, d, 1), 1);
    free(s);

    CHECK_INT(am_parse_devices("[{\"id\":7,\"mac\":\"001122334455\"}]", d, 4), 1);
    CHECK_INT(d[0].online, -1);
    CHECK_INT(am_parse_devices("{\"devices\":[]}", d, 4), 0);
    CHECK_INT(am_parse_devices("{\"error\":\"x\"}", d, 4), -1);
    CHECK_INT(am_parse_devices("oops", d, 4), -1);

    // An account without devices: HTTP 504 at once, with no body.
    CHECK(am_devices_none(504, ""));
    CHECK(am_devices_none(504, NULL));
    CHECK(am_devices_none(504, " \r\n"));
    CHECK(!am_devices_none(504, "<html><body>504 Gateway Time-out</body></html>"));
    CHECK(!am_devices_none(502, ""));
    CHECK(!am_devices_none(200, ""));
}

static cJSON *full_status(float *room)
{
    char *s = fixture("full.json");
    am_device_t dev;
    cJSON *st = NULL;
    CHECK(am_parse_full(s, &dev, &st, room));
    free(s);
    return st;
}

static void test_full_and_state(void)
{
    char *s = fixture("full.json");
    am_device_t dev;
    cJSON *st;
    float room;
    CHECK(am_parse_full(s, &dev, &st, &room));
    free(s);
    CHECK_INT(dev.id, 501);
    CHECK_STR(dev.mac, "0a1b2c3d4e5f");
    CHECK_INT(dev.online, 1);
    CHECK_FLOAT(room, 27.5);
    CHECK(cJSON_IsObject(st));
    CHECK(cJSON_GetObjectItem(st, "action") == NULL); // never kept
    CHECK_STR(am_status_str(st, "louverPosition"), "P1");
    CHECK(am_status_str(st, "setPoint") == NULL);

    char keys[300];
    am_status_keys(st, keys, sizeof(keys));
    CHECK(strstr(keys, "energySaving,fanSpeed,") == keys);
    CHECK(strstr(keys, "setPoint") != NULL);
    am_status_keys(st, keys, 20);
    CHECK_STR(keys, "energySaving");

    kb_state_t state;
    kb_caps_t caps;
    am_to_kb(st, room, &state, &caps);
    CHECK(state.power);
    CHECK_INT(state.mode, KB_MODE_COOL);
    CHECK_FLOAT(state.setpoint[KB_MODE_COOL], 26.5);
    CHECK_FLOAT(state.setpoint[KB_MODE_HEAT], 26.5);
    CHECK_FLOAT(state.setpoint[KB_MODE_AUTO], 26.5);
    CHECK_FLOAT(state.setpoint[KB_MODE_DRY], 26.5);
    CHECK(isnan(state.setpoint[KB_MODE_FAN]));
    CHECK_INT(state.fan, KB_FAN_AUTO);
    CHECK(caps.fan_control && caps.fan_auto);
    CHECK(!caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 4);
    CHECK(caps.swing_v && !state.swing_v);
    CHECK(caps.swing_h && state.swing_h);
    CHECK(caps.room_temp);
    CHECK_FLOAT(state.room_temp, 27.5);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                              KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(caps.setpoint_min, 18);
    CHECK_FLOAT(caps.setpoint_max, 30);
    CHECK_FLOAT(caps.setpoint_step, 0.5);

    // Fan speeds and keys a unit may not have.
    static const struct {
        const char *name;
        uint8_t fan;
    } fans[] = {{"LOW", KB_FAN_L1}, {"MID", KB_FAN_L2}, {"HI", KB_FAN_L3}, {"POWERFUL", KB_FAN_L4}};
    for (size_t i = 0; i < sizeof(fans) / sizeof(fans[0]); i++) {
        cJSON_ReplaceItemInObjectCaseSensitive(st, "fanSpeed", cJSON_CreateString(fans[i].name));
        am_to_kb(st, room, &state, &caps);
        CHECK_INT(state.fan, fans[i].fan);
    }
    cJSON_ReplaceItemInObjectCaseSensitive(st, "operation", cJSON_CreateString("STOP"));
    cJSON_ReplaceItemInObjectCaseSensitive(st, "operationMode", cJSON_CreateString("FAN"));
    cJSON_DeleteItemFromObjectCaseSensitive(st, "leftRightSwing");
    cJSON_DeleteItemFromObjectCaseSensitive(st, "fanSpeed");
    am_to_kb(st, NAN, &state, &caps);
    CHECK(!state.power);
    CHECK_INT(state.mode, KB_MODE_FAN);
    CHECK(!caps.swing_h);
    CHECK(!caps.fan_control);
    CHECK(!caps.room_temp);
    cJSON_Delete(st);

    // A setpoint written as text reads the same.
    cJSON *t = cJSON_Parse("{\"operation\":\"OPERATION\",\"operationMode\":\"HEATING\",\"setPoint\":\"21.5\"}");
    am_to_kb(t, 19, &state, &caps);
    CHECK_INT(state.mode, KB_MODE_HEAT);
    CHECK_FLOAT(state.setpoint[KB_MODE_HEAT], 21.5);
    cJSON_Delete(t);

    CHECK(!am_parse_full("{\"id\":1}", &dev, &st, &room));
    CHECK(st == NULL);
}

static void test_pushes(void)
{
    float room;
    int online;
    char *s = fixture("push_wrapped.json");
    cJSON *w = am_parse_push(s, strlen(s), &room, &online);
    free(s);
    CHECK(w != NULL);
    CHECK_STR(am_status_str(w, "operationMode"), "HEATING");
    CHECK_FLOAT(room, 20.5);
    CHECK_INT(online, 1);

    s = fixture("push_flat.json");
    cJSON *f = am_parse_push(s, strlen(s), &room, &online);
    free(s);
    CHECK(f != NULL);
    CHECK_STR(am_status_str(f, "energySaving"), "ON");
    CHECK(cJSON_GetObjectItem(f, "mac") == NULL);
    CHECK(cJSON_GetObjectItem(f, "id") == NULL);
    CHECK(cJSON_GetObjectItem(f, "roomTemperature") == NULL);
    CHECK(cJSON_GetObjectItem(f, "action") == NULL);
    CHECK_FLOAT(room, 21);
    CHECK_INT(online, -1);

    s = fixture("push_other.json");
    CHECK(am_parse_push(s, strlen(s), &room, &online) == NULL);
    free(s);
    CHECK(am_parse_push("[1]", 3, &room, &online) == NULL);
    // Only the bytes given count (esp-mqtt data is not NUL-terminated).
    cJSON *cut = am_parse_push("{\"operation\":\"STOP\"}garbage", 20, &room, &online);
    CHECK(cut != NULL);
    CHECK_STR(am_status_str(cut, "operation"), "STOP");
    cJSON_Delete(cut);

    // Merging keeps keys seen once and never takes "action".
    float r0;
    cJSON *st = full_status(&r0);
    cJSON *partial = cJSON_Parse("{\"operationMode\":\"DRY\",\"newKey\":1,\"action\":{\"key\":\"x\"}}");
    am_status_merge(st, partial);
    CHECK_STR(am_status_str(st, "operationMode"), "DRY");
    CHECK_STR(am_status_str(st, "louverPosition"), "P1");
    CHECK(cJSON_GetObjectItem(st, "newKey") != NULL);
    CHECK(cJSON_GetObjectItem(st, "action") == NULL);
    am_status_merge(st, w);
    CHECK_STR(am_status_str(st, "operationMode"), "HEATING");
    cJSON_Delete(partial);
    cJSON_Delete(st);
    cJSON_Delete(w);
    cJSON_Delete(f);
}

// Parse message i and check its action.
static cJSON *msg(char *out[], int i, const char *key)
{
    cJSON *m = cJSON_Parse(out[i]);
    CHECK(m != NULL);
    const cJSON *a = cJSON_GetObjectItem(m, "action");
    CHECK(cJSON_IsObject(a));
    CHECK_STR(str_of(a, "key"), key);
    CHECK_FLOAT(num_of(a, "userId"), 1001);
    CHECK_FLOAT(num_of(a, "deviceId"), 501);
    // The action's status is the key's new value.
    const cJSON *v = cJSON_GetObjectItem(m, key);
    CHECK(cJSON_Compare(cJSON_GetObjectItem(a, "status"), v, true));
    return m;
}

static void free_msgs(char *out[], int n)
{
    for (int i = 0; i < n; i++) {
        free(out[i]);
    }
}

static void test_commands(void)
{
    float room;
    cJSON *st = full_status(&room);
    cJSON_AddStringToObject(st, "futureKey", "kept");
    kb_state_t cur;
    kb_caps_t caps;
    am_to_kb(st, room, &cur, &caps);
    char *out[AM_MAX_MESSAGES];
    const char *keys[AM_MAX_MESSAGES];
    kb_change_t c;

    // Power off: the whole status, one key changed.
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = false;
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 1);
    CHECK_STR(keys[0], "operation");
    cJSON *m = msg(out, 0, "operation");
    CHECK_STR(str_of(m, "operation"), "STOP");
    CHECK_STR(str_of(m, "louverPosition"), "P1");
    CHECK_STR(str_of(m, "futureKey"), "kept");
    CHECK_STR(str_of(m, "operationMode"), "COOLING");
    CHECK_FLOAT(num_of(m, "setPoint"), 26.5);
    cJSON_Delete(m);
    free_msgs(out, 1);

    // Mode, setpoint and fan: one message each, in order, cumulative.
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 23.3f;
    c.setpoint_mode = -1;
    c.fan = KB_FAN_L2;
    cJSON_ReplaceItemInObjectCaseSensitive(st, "powerfulMode", cJSON_CreateString("POWERFUL MODE"));
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 3);
    CHECK_STR(keys[0], "operationMode");
    CHECK_STR(keys[1], "setPoint");
    CHECK_STR(keys[2], "fanSpeed");
    m = msg(out, 0, "operationMode");
    CHECK_STR(str_of(m, "operationMode"), "HEATING");
    CHECK_STR(str_of(m, "powerfulMode"), "NORMAL");
    CHECK_STR(str_of(m, "energySaving"), "NORMAL");
    CHECK_STR(str_of(m, "mode3DAuto"), "OFF");
    CHECK_FLOAT(num_of(m, "setPoint"), 26.5);
    cJSON_Delete(m);
    m = msg(out, 1, "setPoint");
    CHECK_STR(str_of(m, "operationMode"), "HEATING");
    CHECK_FLOAT(num_of(m, "setPoint"), 23.5);
    CHECK_STR(str_of(m, "fanSpeed"), "AUTO");
    cJSON_Delete(m);
    m = msg(out, 2, "fanSpeed");
    CHECK_STR(str_of(m, "fanSpeed"), "MID");
    CHECK_FLOAT(num_of(m, "setPoint"), 23.5);
    CHECK_STR(str_of(m, "operationMode"), "HEATING");
    cJSON_Delete(m);
    free_msgs(out, 3);

    // Every key at once: six messages in the documented order.
    kb_change_init(&c);
    c.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN | KB_CHG_SWING_V | KB_CHG_SWING_H;
    c.power = true;
    c.mode = KB_MODE_AUTO;
    c.setpoint = 24;
    c.setpoint_mode = -1;
    c.fan = KB_FAN_AUTO;
    c.swing_v = true;
    c.swing_h = false;
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 6);
    static const char *const order[] = {"operation",   "operationMode",  "setPoint",
                                        "fanSpeed",    "louverSwinging", "leftRightSwing"};
    for (int i = 0; i < 6; i++) {
        CHECK_STR(keys[i], order[i]);
    }
    m = msg(out, 5, "leftRightSwing");
    CHECK_STR(str_of(m, "leftRightSwing"), "OFF");
    CHECK_STR(str_of(m, "louverSwinging"), "ON");
    CHECK_STR(str_of(m, "operationMode"), "AUTO");
    CHECK_STR(str_of(m, "operation"), "OPERATION");
    cJSON_Delete(m);
    free_msgs(out, 6);

    // The setpoint is rounded to halves and kept within 18..30.
    static const struct {
        float in, out;
    } sp[] = {{35, 30}, {10, 18}, {22.74f, 22.5f}, {22.76f, 23}, {18, 18}};
    for (size_t i = 0; i < sizeof(sp) / sizeof(sp[0]); i++) {
        kb_change_init(&c);
        c.mask = KB_CHG_SETPOINT;
        c.setpoint = sp[i].in;
        c.setpoint_mode = -1;
        CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 1);
        m = cJSON_Parse(out[0]);
        CHECK_FLOAT(num_of(m, "setPoint"), sp[i].out);
        cJSON_Delete(m);
        free_msgs(out, 1);
    }

    // A target for another mode than the unit's is left alone; fan mode has none.
    kb_change_init(&c);
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = 21;
    c.setpoint_mode = KB_MODE_HEAT; // the unit cools
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 0);
    c.setpoint_mode = KB_MODE_COOL;
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 1);
    free_msgs(out, 1);
    c.mask = KB_CHG_MODE | KB_CHG_SETPOINT;
    c.mode = KB_MODE_FAN;
    c.setpoint_mode = -1;
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 1);
    CHECK_STR(keys[0], "operationMode");
    free_msgs(out, 1);

    // Keys the unit doesn't report are never sent.
    cJSON *bare = cJSON_Parse("{\"operation\":\"OPERATION\",\"operationMode\":\"COOLING\",\"setPoint\":\"26.0\","
                              "\"action\":{\"key\":\"old\"}}");
    am_to_kb(bare, NAN, &cur, &caps);
    kb_change_init(&c);
    c.mask = KB_CHG_FAN | KB_CHG_SWING_V | KB_CHG_SWING_H;
    c.fan = KB_FAN_L3;
    CHECK_INT(am_change_messages(bare, &cur, &c, 1001, 501, out, keys), 0);
    // A setpoint the status writes as text goes back as text.
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = 23.5f;
    c.setpoint_mode = -1;
    CHECK_INT(am_change_messages(bare, &cur, &c, 1001, 501, out, keys), 1);
    m = msg(out, 0, "setPoint");
    CHECK_STR(str_of(m, "setPoint"), "23.5");
    CHECK_STR(str_of(cJSON_GetObjectItem(m, "action"), "key"), "setPoint"); // the old action is gone
    cJSON_Delete(m);
    free_msgs(out, 1);
    cJSON_Delete(bare);

    // Nothing to do, or nothing to work from.
    kb_change_init(&c);
    CHECK_INT(am_change_messages(st, &cur, &c, 1001, 501, out, keys), 0);
    c.mask = KB_CHG_POWER;
    CHECK_INT(am_change_messages(NULL, &cur, &c, 1001, 501, out, keys), 0);
    CHECK(out[0] == NULL && keys[0] == NULL);
    cJSON_Delete(st);
}

int main(void)
{
    test_bodies();
    test_tokens();
    test_profile();
    test_ids_and_topics();
    test_devices();
    test_full_and_state();
    test_pushes();
    test_commands();
    return check_done();
}
