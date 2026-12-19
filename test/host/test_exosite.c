// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Exosite integration's pure parts: the sign-in body
// and reply, WebSocket requests and replies, device state, and the mapping
// to kb_core's dehumidifier kind. The fixtures under fixtures/exosite/ are
// replies of the real cloud with every identifier replaced.

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "exosite_proto.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/exosite/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
}

static void test_apps(void)
{
    CHECK(EX_N_APPS >= 1);
    CHECK_STR(ex_app_host("hotai"), "karos.apps.exosite.io");
    CHECK(ex_app_host("unknown") == NULL);
    CHECK(ex_app_host(NULL) == NULL);
}

static void test_session(void)
{
    char *body = ex_session_body("a@example.com", "p\"w");
    cJSON *o = cJSON_Parse(body);
    CHECK_STR(cJSON_GetObjectItem(o, "email")->valuestring, "a@example.com");
    CHECK_STR(cJSON_GetObjectItem(o, "password")->valuestring, "p\"w");
    cJSON_Delete(o);
    free(body);

    char *reply = fixture("session.json");
    char token[EX_TOKEN_MAX];
    CHECK(ex_session_token(reply, token, sizeof(token)));
    CHECK(strncmp(token, "eyJ", 3) == 0);
    CHECK_INT(ex_token_expiry(token), 1800000000);
    char small[16];
    CHECK(!ex_session_token(reply, small, sizeof(small)));
    free(reply);

    CHECK(!ex_session_token("Auth fail.", token, sizeof(token)));
    CHECK(!ex_session_token("{\"id\":\"x\"}", token, sizeof(token)));
    CHECK_INT(ex_token_expiry("not-a-jwt"), 0);
    CHECK_INT(ex_token_expiry("a.!!!.b"), 0);
}

static void test_requests(void)
{
    char *s = ex_req_login(1, "tok");
    CHECK_STR(s, "{\"id\":1,\"request\":\"login\",\"data\":{\"token\":\"tok\"}}");
    free(s);
    s = ex_req_list(2);
    CHECK_STR(s, "{\"id\":2,\"request\":\"lst_device\"}");
    free(s);
    s = ex_req_get(3, "DEV");
    CHECK_STR(s, "{\"id\":3,\"request\":\"get\",\"device\":\"DEV\"}");
    free(s);
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "H00", 1);
    cJSON_AddNumberToObject(d, "H03", 55);
    s = ex_req_set(4, "DEV", d);
    CHECK_STR(s, "{\"id\":4,\"request\":\"set\",\"device\":\"DEV\",\"data\":{\"H00\":1,\"H03\":55}}");
    free(s);
    cJSON_Delete(d);
}

static void test_messages(void)
{
    cJSON *root;
    ex_msg_t m;
    const char *ok = "{\"status\":\"ok\",\"response\":\"login\",\"id\":1}";
    CHECK(ex_parse_msg(ok, strlen(ok), &root, &m));
    CHECK_INT(m.kind, EX_MSG_REPLY);
    CHECK_INT(m.id, 1);
    CHECK(m.ok);
    CHECK_STR(m.name, "login");
    cJSON_Delete(root);

    // An error as the app reads it: status other than "ok", a code.
    const char *bad = "{\"status\":\"error\",\"response\":\"get\",\"code\":100,\"message\":\"Invalid token\",\"id\":7}";
    CHECK(ex_parse_msg(bad, strlen(bad), &root, &m));
    CHECK_INT(m.kind, EX_MSG_REPLY);
    CHECK(!m.ok);
    CHECK_INT(m.code, EX_CODE_INVALID_TOKEN);
    CHECK_INT(m.id, 7);
    cJSON_Delete(root);

    char *ev = fixture("device_change.json");
    CHECK(ex_parse_msg(ev, strlen(ev), &root, &m));
    CHECK_INT(m.kind, EX_MSG_EVENT);
    CHECK_STR(m.name, "device_change");
    CHECK_STR(m.device, "02AABBCCDDEE0011223344FF");
    cJSON_Delete(root);
    free(ev);

    CHECK(!ex_parse_msg("nope", 4, &root, &m));
    CHECK(root == NULL);
    const char *other = "{\"hello\":1}";
    CHECK(ex_parse_msg(other, strlen(other), &root, &m));
    CHECK_INT(m.kind, EX_MSG_OTHER);
    cJSON_Delete(root);
}

static void test_devices(void)
{
    char *s = fixture("lst_device.json");
    cJSON *root;
    ex_msg_t m;
    CHECK(ex_parse_msg(s, strlen(s), &root, &m));
    ex_listed_t l[4];
    CHECK_INT(ex_parse_devices(m.data, l, 4), 2);
    CHECK_STR(l[0].device, "02AABBCCDDEE0011223344FF");
    CHECK_STR(l[0].name, "\xe9\x99\xa4\xe6\xbf\x95\xe6\xa9\x9f");
    CHECK(!l[0].owner);
    CHECK_STR(l[1].name, "");
    CHECK(l[1].owner);
    CHECK_INT(ex_parse_devices(m.data, l, 1), 1);
    cJSON_Delete(root);
    free(s);

    char local[EX_LOCAL_ID_MAX + 1];
    ex_local_id("02AABBCCDDEE0011223344FF", local);
    CHECK_STR(local, "02aabbccddee0011223344ff");
}

static void test_get_and_state(void)
{
    char *s = fixture("get.json");
    cJSON *root;
    ex_msg_t m;
    CHECK(ex_parse_msg(s, strlen(s), &root, &m));
    ex_info_t info;
    ex_status_t st;
    ex_parse_get(m.data, &info, &st);
    CHECK_STR(info.model, "HT016A");
    CHECK_STR(info.brand, "HOTAI");
    CHECK_INT(info.cls, EX_CLASS_DEHUMIDIFIER);
    CHECK_STR(info.firmware, "2.8.3");
    CHECK_STR(info.mac, "02:aa:bb:cc:dd:ee");
    CHECK_INT(info.connected, 1);
    CHECK(info.fields & EX_FIELD_BIT(EX_F_FAN));
    CHECK(!(info.fields & EX_FIELD_BIT(EX_F_TANK)));
    CHECK(!(info.fields & EX_FIELD_BIT(EX_F_MODE)));
    CHECK_INT(ex_kind(&info), KB_KIND_DEHUMIDIFIER);
    CHECK(ex_supported(&info));

    kb_state_t state;
    kb_caps_t caps;
    kb_state_init(&state);
    ex_to_kb(&info, &st, &state, &caps);
    CHECK(!state.power);
    CHECK_FLOAT(state.target_humidity, 48);
    CHECK_FLOAT(state.humidity, 74);
    CHECK_FLOAT(state.room_temp, 23);
    CHECK_INT(state.fan, KB_FAN_LEVEL(3));
    CHECK(!state.tank_full);
    CHECK_INT(caps.modes, 0);
    CHECK(caps.fan_control && caps.fan_auto && !caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 3);
    CHECK(caps.humidity && caps.room_temp);
    CHECK_INT(caps.target_humidity_min, 30);
    CHECK_INT(caps.target_humidity_max, 80);
    CHECK_INT(caps.target_humidity_step, 1);
    cJSON_Delete(root);
    free(s);

    // A pushed change: only what changed; 250 is -6 °C sent unsigned.
    char *ev = fixture("device_change.json");
    CHECK(ex_parse_msg(ev, strlen(ev), &root, &m));
    int connected = 1;
    const cJSON *changes = cJSON_GetObjectItem((cJSON *)m.data, "changes");
    CHECK(ex_parse_change(changes, &st, &connected));
    CHECK(!ex_parse_change(changes, &st, &connected)); // the same again changes nothing
    ex_to_kb(&info, &st, &state, &caps);
    CHECK(state.power);
    CHECK_INT(state.fan, KB_FAN_LEVEL(1));
    CHECK_FLOAT(state.room_temp, -6);
    CHECK_FLOAT(state.target_humidity, 48);
    cJSON_Delete(root);
    free(ev);

    cJSON *c = cJSON_Parse("{\"connected\":0,\"status\":{\"H0E\":0,\"H07\":-32767}}");
    CHECK(ex_parse_change(c, &st, &connected));
    CHECK_INT(connected, 0);
    ex_to_kb(&info, &st, &state, &caps);
    CHECK_INT(state.fan, KB_FAN_AUTO);
    CHECK(isnan(state.humidity));
    cJSON_Delete(c);

    // Another class is listed, but not run.
    ex_info_t ac = info;
    ac.cls = EX_CLASS_AIR_CONDITIONER;
    CHECK_INT(ex_kind(&ac), KB_KIND_CLIMATE);
    CHECK(!ex_supported(&ac));
    ex_info_t bare = info;
    bare.fields = EX_FIELD_BIT(EX_F_POWER);
    CHECK(!ex_supported(&bare));
}

static void test_changes(void)
{
    char *s = fixture("get.json");
    cJSON *root;
    ex_msg_t m;
    CHECK(ex_parse_msg(s, strlen(s), &root, &m));
    ex_info_t info;
    ex_status_t st;
    ex_parse_get(m.data, &info, &st);
    cJSON_Delete(root);
    free(s);

    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER | KB_CHG_TARGET_HUMIDITY | KB_CHG_FAN;
    chg.power = true;
    chg.target_humidity = 85; // clamped
    chg.fan = KB_FAN_LEVEL(2);
    cJSON *d = cJSON_CreateObject();
    CHECK_INT(ex_change_to_set(&info, &chg, d), 3);
    char *txt = cJSON_PrintUnformatted(d);
    CHECK_STR(txt, "{\"H00\":1,\"H03\":80,\"H0E\":2}");
    free(txt);
    cJSON_Delete(d);

    kb_change_init(&chg);
    chg.mask = KB_CHG_FAN | KB_CHG_TARGET_HUMIDITY;
    chg.fan = KB_FAN_LEVEL(5); // the top level
    chg.target_humidity = 52.4f;
    d = cJSON_CreateObject();
    CHECK_INT(ex_change_to_set(&info, &chg, d), 2);
    txt = cJSON_PrintUnformatted(d);
    CHECK_STR(txt, "{\"H03\":52,\"H0E\":3}");
    free(txt);
    cJSON_Delete(d);

    // Nothing the device has: a mode, and a fan on a device without one.
    kb_change_init(&chg);
    chg.mask = KB_CHG_MODE | KB_CHG_FAN;
    chg.fan = KB_FAN_AUTO;
    info.fields &= ~EX_FIELD_BIT(EX_F_FAN);
    d = cJSON_CreateObject();
    CHECK_INT(ex_change_to_set(&info, &chg, d), 0);
    cJSON_Delete(d);
}

static void test_faults(void)
{
    char buf[160];
    CHECK_STR(ex_fault_text(0, buf, sizeof(buf)), "");
    CHECK_STR(ex_fault_text(32 | 64, buf, sizeof(buf)), "fan failure, humidity sensor fault");
    CHECK_STR(ex_fault_text(1u << 12, buf, sizeof(buf)), "fault bits 0x1000");
    char tiny[8];
    ex_fault_text(1, tiny, sizeof(tiny));
    CHECK_INT(strlen(tiny), 7);
}

int main(void)
{
    test_apps();
    test_session();
    test_requests();
    test_messages();
    test_devices();
    test_get_and_state();
    test_changes();
    test_faults();
    return check_done();
}
