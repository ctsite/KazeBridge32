// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Airzone integration's pure parts: HTTP replies, the
// JSON of zones, systems and web servers, and zones to and from the climate
// kind. The fixtures are made up, in the shape of the documentation.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "az_proto.h"
#include "check.h"

static cJSON *load(const char *name)
{
    char path[64];
    snprintf(path, sizeof(path), "fixtures/airzone/%s.json", name);
    char *text = check_read_file(path, NULL);
    cJSON *o = text ? cJSON_Parse(text) : NULL;
    CHECK(o != NULL);
    free(text);
    return o;
}

static int zones(const char *name, az_zone_t *z, int max)
{
    cJSON *o = load(name);
    int n = az_zones_read(o, z, max);
    cJSON_Delete(o);
    return n;
}

// ---- HTTP -----------------------------------------------------------------------

static az_http_state_t http(const char *s, bool closed, az_http_reply_t *r)
{
    static char buf[512];
    snprintf(buf, sizeof(buf), "%s", s);
    return az_http_parse(buf, strlen(buf), closed, r);
}

static void test_http(void)
{
    char out[256];
    size_t n = az_http_request(out, sizeof(out), "PUT", "/api/v1/hvac", "192.0.2.5", 3000, "{\"on\":1}");
    CHECK_INT(n, strlen(out));
    CHECK(strncmp(out, "PUT /api/v1/hvac HTTP/1.1\r\nHost: 192.0.2.5:3000\r\n", 49) == 0);
    CHECK(strstr(out, "Content-Length: 8\r\n") != NULL);
    CHECK_STR(strstr(out, "\r\n\r\n"), "\r\n\r\n{\"on\":1}");
    CHECK_INT(az_http_request(out, 60, "PUT", "/api/v1/hvac", "192.0.2.5", 3000, "{}"), 0);
    n = az_http_request(out, sizeof(out), "POST", "/api/v1/webserver", "192.0.2.5", 3000, NULL);
    CHECK(n && strstr(out, "Content-Length: 0\r\n\r\n") != NULL);

    az_http_reply_t r;
    CHECK_INT(http("", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("HTT", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("SSH-2.0", false, &r), AZ_HTTP_BAD);
    CHECK_INT(http("HTTP/1.1 200 OK\r\nContent-Len", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("HTTP/1.1 200 OK\r\nContent-Len", true, &r), AZ_HTTP_BAD);
    // By its length, whatever the capitals and the line ends.
    CHECK_INT(http("HTTP/1.1 200 OK\r\ncontent-length: 4\r\n\r\n{}", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("HTTP/1.1 200 OK\r\ncontent-length: 4\r\n\r\n{}", true, &r), AZ_HTTP_BAD);
    CHECK_INT(http("HTTP/1.1 500 Internal Server Error\nContent-Length:2\n\n{}tail", false, &r), AZ_HTTP_DONE);
    CHECK_INT(r.status, 500);
    CHECK_STR(r.body, "{}");
    CHECK_INT(r.len, 2);
    // In chunks, whose sizes may carry an extension.
    const char *ch = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n";
    char s[256];
    snprintf(s, sizeof(s), "%s4\r\n{\"a\"\r\n3;x=1\r\n:1}\r\n0\r\n\r\n", ch);
    CHECK_INT(http(s, false, &r), AZ_HTTP_DONE);
    CHECK_STR(r.body, "{\"a\":1}");
    CHECK_INT(r.len, 7);
    for (size_t cut = strlen(ch); cut < strlen(s) - 4; cut++) {
        char part[256];
        snprintf(part, sizeof(part), "%.*s", (int)cut, s);
        CHECK_INT(http(part, false, &r), AZ_HTTP_MORE);
    }
    snprintf(s, sizeof(s), "%szz\r\n", ch);
    CHECK_INT(http(s, false, &r), AZ_HTTP_BAD);
    // Neither: by the end of the JSON, or of the connection.
    CHECK_INT(http("HTTP/1.0 200 OK\r\n\r\n{\"a\":\"}\\\"\"", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("HTTP/1.0 200 OK\r\n\r\n{\"a\":\"}\\\"\"}", false, &r), AZ_HTTP_DONE);
    CHECK_INT(http("HTTP/1.0 200 OK\r\n\r\n", false, &r), AZ_HTTP_MORE);
    CHECK_INT(http("HTTP/1.0 204 No Content\r\n\r\n", true, &r), AZ_HTTP_DONE);
    CHECK_INT(r.len, 0);
    CHECK_INT(http("HTTP/1.1\r\n\r\n{}", false, &r), AZ_HTTP_BAD);
}

// ---- Replies --------------------------------------------------------------------

static void refusal(const char *json, az_refusal_t want, const char *words)
{
    char text[AZ_TEXT_LEN];
    cJSON *o = cJSON_Parse(json);
    CHECK_INT(az_refusal(o, text, sizeof(text)), want);
    CHECK_STR(text, words);
    cJSON_Delete(o);
}

static void test_refusals(void)
{
    refusal("{\"data\":[]}", AZ_REFUSED_NOT, "");
    refusal("{\"data\":{},\"errors\":[]}", AZ_REFUSED_NOT, "");
    refusal("{\"errors\":[{}]}", AZ_REFUSED_NOT, "");
    refusal("{\"errors\":[{\"error\":\"systemid out of range\"}]}", AZ_REFUSED_ID, "systemid out of range");
    refusal("{\"errors\":[{\"error\":\"zoneid not avaiable\"}]}", AZ_REFUSED_ID, "zoneid not avaiable");
    refusal("{\"errors\":[{\"error\":\"zoneid not provided\"}]}", AZ_REFUSED_ID, "zoneid not provided");
    refusal("{\"errors\":[{\"error\":\"request malformed\"}]}", AZ_REFUSED_BUSY, "request malformed");
    refusal("{\"errors\":[{\"error\":\"Method not provided or not supported\"}]}", AZ_REFUSED_METHOD,
            "Method not provided or not supported");
    // Beside the numbers of the zone, as an answer to a change has it.
    refusal("{\"data\":{\"on\":1},\"errors\":{\"systemID\":1,\"zoneID\":1,\"mode\":\"value not available\"}}",
            AZ_REFUSED_OTHER, "value not available");
}

static void test_server(void)
{
    az_server_t s;
    cJSON *o = load("webserver");
    CHECK(az_server_read(o, &s));
    CHECK_STR(s.mac, "020000e40001");
    CHECK(s.aidoo);
    CHECK_STR(s.fw, "10.20");
    cJSON_Delete(o);
    static const char *const bad[] = {"{}", "{\"mac\":\"\"}", "{\"mac\":5}", "{\"mac\":\"02:00:00:e4:00\"}",
                                      "{\"mac\":\"02:00:00:e4:00:01:02\"}", "{\"mac\":\"02:00:00:e4:00:0x\"}",
                                      "{\"mac\":\"00:00:00:00:00:00\"}", "{\"mac\":\"FF:FF:FF:FF:FF:FF\"}"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        o = cJSON_Parse(bad[i]);
        CHECK(!az_server_read(o, &s));
        CHECK_STR(s.mac, "");
        cJSON_Delete(o);
    }
    o = cJSON_Parse("{\"mac\":\"02-00-00-E4-00-02\",\"ws_type\":\"ws_az\"}");
    CHECK(az_server_read(o, &s) && !s.aidoo);
    CHECK_STR(s.mac, "020000e40002");
    cJSON_Delete(o);

    char id[32];
    az_local_id("020000e40001", 32, 32, id, sizeof(id));
    CHECK_STR(id, "020000e40001-32-32");
    CHECK(strlen(AZ_INTEGRATION_ID ":") + strlen(id) <= 32); // Matter's UniqueID takes no more
    char ask[48];
    az_ask(ask, sizeof(ask), 0, 0);
    CHECK_STR(ask, "{\"systemID\":0,\"zoneID\":0}");
    az_ask(ask, sizeof(ask), AZ_ALL_SYSTEMS, -1);
    CHECK_STR(ask, "{\"systemID\":127}");
}

static void test_systems(void)
{
    az_system_t s[4];
    cJSON *o = load("systems");
    CHECK_INT(az_systems_read(o, s, 4), 3);
    CHECK_INT(az_systems_read(o, s, 2), 2);
    CHECK_INT(az_systems_read(o, s, 4), 3);
    cJSON_Delete(o);
    CHECK_INT(s[0].type, 1);
    CHECK_INT(s[0].tech, AZ_TECH_UNKNOWN);
    CHECK_STR(s[1].maker, "Fujitsu 3 wires");
    CHECK_INT(s[1].tech, AZ_TECH_AIR);
    CHECK_INT(s[2].tech, AZ_TECH_WATER);

    az_server_t aidoo = {.aidoo = true}, web = {0};
    char m[AZ_MODEL_LEN];
    az_model(&aidoo, &s[1], m);
    CHECK_STR(m, "Aidoo Pro (Fujitsu 3 wires)");
    az_model(&aidoo, &s[2], m);
    CHECK_STR(m, "Mitsubishi Electric 3 wires");
    az_model(&aidoo, NULL, m);
    CHECK_STR(m, "Aidoo Pro");
    az_model(&web, &s[0], m);
    CHECK_STR(m, "Flexa 3.0 / IBPro 6 / Easyzone");
    az_model(&web, NULL, m);
    CHECK_STR(m, "Zone system");
    // One system alone, as an object.
    o = cJSON_Parse("{\"data\":{\"systemID\":1,\"system_type\":200}}");
    CHECK_INT(az_systems_read(o, s, 4), 1);
    CHECK_INT(s[0].type, 0);
    cJSON_Delete(o);
}

// ---- Zones ----------------------------------------------------------------------

static void test_aidoo(void)
{
    az_zone_t z[2];
    CHECK_INT(zones("aidoo", z, 2), 1);
    const az_zone_t *m = az_zone_master(z, 1, z);
    CHECK(m == z);
    kb_state_t st;
    kb_caps_t c;
    kb_state_init(&st);
    kb_caps_init(&c);
    az_zone_to_kb(z, m, &st, &c);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 24.5);
    // 6553.5 is no target, and the only real one counts in every mode.
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 24.5);
    CHECK_FLOAT(st.setpoint[KB_MODE_AUTO], 24.5);
    CHECK(isnan(st.setpoint[KB_MODE_DRY]) && isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_FLOAT(st.room_temp, 26.3);
    CHECK_FLOAT(st.outdoor_temp, 31.5);
    CHECK(isnan(st.humidity));
    CHECK_INT(st.fan, KB_FAN_L3);
    CHECK_INT(st.compressor, KB_COMPRESSOR_RUNNING);
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &st), KB_ACT_COOLING);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_COUNT) - 1);
    CHECK_FLOAT(c.setpoint_min, 16);
    CHECK_FLOAT(c.setpoint_max, 30);
    CHECK_FLOAT(c.setpoint_step, 0.5);
    CHECK(c.fan_control && c.fan_auto && !c.fan_quiet);
    CHECK_INT(c.fan_levels, 4);
    CHECK(c.room_temp && c.outdoor_temp && !c.humidity && !c.swing_v && !c.swing_h);
    // The next reading leaves things out: nothing it can do goes away.
    kb_caps_t was = c;
    z[0].range = z[0].cool_range = z[0].heat_range = (az_range_t){NAN, NAN};
    z[0].outdoor = NAN;
    z[0].speeds = 0;
    z[0].mode = AZ_MODE_HEAT;
    az_zone_to_kb(z, m, &st, &c);
    CHECK(memcmp(&was, &c, sizeof(c)) == 0);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_INT(st.fan, KB_FAN_L3);
}

static void test_zone_system(void)
{
    az_zone_t z[8];
    CHECK_INT(zones("zones", z, 3), 3);
    CHECK_INT(zones("zones", z, 8), 5);
    CHECK_STR(z[1].name, "Habitación 2");
    CHECK_STR(z[1].error, "Error 8");
    CHECK_STR(z[2].error, "");
    CHECK(az_zone_find(z, 5, 2, 2) == &z[4]);
    CHECK(az_zone_find(z, 5, 2, 3) == NULL);
    // Nobody names the main zone in the first system; one offers modes.
    CHECK(az_zone_master(z, 5, &z[1]) == &z[0]);
    CHECK(az_zone_master(z, 5, &z[4]) == &z[3]);

    kb_state_t st;
    kb_caps_t main_caps, c;
    kb_state_init(&st);
    kb_caps_init(&main_caps);
    az_zone_to_kb(&z[0], &z[0], &st, &main_caps);
    CHECK_INT(main_caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_DRY) |
                                   KB_MODE_BIT(KB_MODE_FAN));
    CHECK(isnan(st.setpoint[KB_MODE_AUTO]));
    CHECK(main_caps.swing_v && !main_caps.swing_h && main_caps.humidity && !main_caps.outdoor_temp);
    CHECK_INT(st.compressor, KB_COMPRESSOR_RUNNING);
    CHECK_INT(st.fan, KB_FAN_AUTO);

    // A zone offers what its main zone does, whatever the present mode.
    kb_state_init(&st);
    kb_caps_init(&c);
    az_zone_to_kb(&z[1], &z[0], &st, &c);
    CHECK_INT(c.modes, main_caps.modes);
    CHECK(!st.power && !c.fan_control);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 19);
    kb_caps_t before = c;
    z[0].mode = z[1].mode = AZ_MODE_COOL;
    az_zone_to_kb(&z[1], &z[0], &st, &c);
    CHECK(memcmp(&before, &c, sizeof(c)) == 0);
    CHECK_INT(st.mode, KB_MODE_COOL);

    // No sensor: 0 isn't a reading.
    kb_state_init(&st);
    kb_caps_init(&c);
    az_zone_to_kb(&z[2], &z[0], &st, &c);
    CHECK(isnan(st.room_temp) && isnan(st.humidity) && !c.humidity);

    // Stopped as a whole: off, though the zone says on, and the mode stays.
    kb_state_init(&st);
    st.mode = KB_MODE_FAN;
    kb_caps_init(&c);
    az_zone_to_kb(&z[3], &z[3], &st, &c);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_FAN);
    CHECK_FLOAT(c.setpoint_max, 28);
    CHECK_FLOAT(st.room_temp, 25.2);

    // Nobody tells the modes: those it was seen in, one after the other.
    az_zone_t lone = z[1];
    lone.mode = AZ_MODE_HEAT;
    CHECK(az_zone_master(&lone, 1, &lone) == NULL);
    kb_state_init(&st);
    kb_caps_init(&c);
    az_zone_to_kb(&lone, NULL, &st, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_HEAT));
    lone.mode = AZ_MODE_COOL;
    az_zone_to_kb(&lone, NULL, &st, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_COOL));
    // Not even the present one, as very old firmware.
    lone.mode = 0;
    kb_caps_init(&c);
    az_zone_to_kb(&lone, NULL, &st, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_AUTO));
}

static void test_fahrenheit(void)
{
    az_zone_t z[2];
    CHECK_INT(zones("fahrenheit", z, 2), 2);
    CHECK(z[0].fahrenheit && z[0].double_sp && !z[1].double_sp);
    // Limits ten times too small.
    CHECK_FLOAT(z[1].range.min, 60);
    CHECK_FLOAT(z[1].range.max, 90);
    kb_state_t st;
    kb_caps_t c;
    kb_state_init(&st);
    kb_caps_init(&c);
    az_zone_to_kb(z, z, &st, &c);
    CHECK_FLOAT(st.setpoint[KB_MODE_COOL], 25);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 21.5);
    CHECK_FLOAT(st.setpoint[KB_MODE_AUTO], 23.5); // 74 °F, halves of a half going up
    CHECK_FLOAT(st.room_temp, 22.8);
    CHECK_FLOAT(c.setpoint_min, 15.5);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_FLOAT(c.setpoint_step, 0.5);
    CHECK_INT(c.fan_levels, 2);
    // Without the unit, from the limits.
    cJSON *o = cJSON_Parse("{\"data\":{\"systemID\":1,\"zoneID\":1,\"maxTemp\":88,\"minTemp\":60,\"setpoint\":72}}");
    CHECK_INT(az_zones_read(o, z, 2), 1);
    CHECK(z[0].fahrenheit);
    CHECK_FLOAT(z[0].setpoint, 72);
    cJSON_Delete(o);
}

static void test_others(void)
{
    az_zone_t z[8];
    CHECK_INT(zones("others", z, 8), 2);
    CHECK(z[0].water && !z[0].recovery);
    CHECK(z[1].recovery && !z[1].water);
    cJSON *o = cJSON_Parse("{\"mac\":\"x\"}");
    CHECK_INT(az_zones_read(o, z, 8), -1);
    cJSON_Delete(o);
    CHECK_INT(az_zones_read(NULL, z, 8), -1);
}

// ---- Changes ----------------------------------------------------------------------

// The bodies a change makes, one after the other.
static uint32_t s_left_out;   // by the last plan

static const char *plan_as(const az_zone_t *z, const az_zone_t *m, const kb_change_t *c, bool without_mode,
                           az_plan_t want)
{
    static char out[256];
    kb_state_t cur;
    kb_state_init(&cur);
    cur.mode = KB_MODE_COOL;
    cJSON *put[2];
    CHECK_INT(az_plan(z, m, &cur, c, without_mode, put, &s_left_out), want);
    out[0] = '\0';
    for (int i = 0; i < 2; i++) {
        char *s = put[i] ? cJSON_PrintUnformatted(put[i]) : NULL;
        if (s) {
            snprintf(out + strlen(out), sizeof(out) - strlen(out), "%s", s);
        }
        free(s);
        cJSON_Delete(put[i]);
    }
    return out;
}

static const char *plan(const az_zone_t *z, const az_zone_t *m, const kb_change_t *c, az_plan_t want)
{
    return plan_as(z, m, c, false, want);
}

static kb_change_t change(uint32_t mask)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = mask;
    return c;
}

// A mode the main zone doesn't take over: the rest of the change goes out,
// and the target only where that mode has one of its own.
static void test_plan_without_mode(az_zone_t *z)
{
    kb_change_t c = change(KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_SWING_V);
    c.power = c.swing_v = true;
    c.setpoint = 25;
    c.mode = KB_MODE_COOL; // while the system heats
    z[1].swing_v = 0;
    const char *on = "{\"systemID\":1,\"zoneID\":2,\"on\":1,\"slats_vswing\":1}";
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK), on);
    CHECK_INT(s_left_out, KB_CHG_MODE | KB_CHG_SETPOINT);
    CHECK_STR(plan_as(&z[1], NULL, &c, true, AZ_PLAN_OK), on);
    c.setpoint_mode = KB_MODE_COOL; // as HomeKit says it
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK), on);
    z[1].cool = 24;
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK),
              "{\"systemID\":1,\"zoneID\":2,\"on\":1,\"slats_vswing\":1}"
              "{\"systemID\":1,\"zoneID\":2,\"coolsetpoint\":25}");
    CHECK_INT(s_left_out, KB_CHG_MODE);
    z[1].cool = NAN;
    c.setpoint_mode = KB_MODE_HEAT; // for the mode the system is in
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK),
              "{\"systemID\":1,\"zoneID\":2,\"on\":1,\"slats_vswing\":1}"
              "{\"systemID\":1,\"zoneID\":2,\"setpoint\":25}");
    CHECK_INT(s_left_out, KB_CHG_MODE);
    c.setpoint_mode = -1;
    c.mode = KB_MODE_HEAT; // the system's: nothing is left out
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK),
              "{\"systemID\":1,\"zoneID\":2,\"on\":1,\"slats_vswing\":1}"
              "{\"systemID\":1,\"zoneID\":2,\"setpoint\":25}");
    CHECK_INT(s_left_out, 0);
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_COOL; // nothing else to send
    CHECK_STR(plan_as(&z[1], &z[0], &c, true, AZ_PLAN_OK), "");
    CHECK_INT(s_left_out, KB_CHG_MODE);
    // A target alone, of a mode it isn't in: 25° for cooling is not what
    // the room is to be heated to. The main zone's neither.
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 25;
    c.setpoint_mode = KB_MODE_COOL;
    for (int i = 0; i < 2; i++) {
        CHECK_STR(plan(&z[i], &z[0], &c, AZ_PLAN_OK), "");
        CHECK_INT(s_left_out, KB_CHG_SETPOINT);
    }
}

static void test_plan(void)
{
    az_zone_t z[8];
    zones("aidoo", z, 8);
    kb_change_t c = change(KB_CHG_POWER);
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"on\":0}");
    c = change(KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN | KB_CHG_SWING_V);
    c.power = true;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 22;
    c.fan = KB_FAN_L4;
    // The target goes out alone, once the mode it belongs to is there; it
    // has no louvre to swing.
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"mode\":3,\"on\":1,\"speed\":4}"
                                          "{\"systemID\":1,\"zoneID\":1,\"setpoint\":22}");
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 23.5f;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"setpoint\":23.5}");
    c.setpoint = 16; // below what cooling takes
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"setpoint\":18}");
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_COOL; // it is
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "");
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_AUTO;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"speed\":0}");
    z[0].speeds = 0x2A; // 1, 3 and 5
    c.fan = KB_FAN_L2;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"speed\":3}");
    c.fan = KB_FAN_L5;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"speed\":5}");
    c.fan = KB_FAN_AUTO; // it has none
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "");
    // Auxiliary heat is heat.
    z[0].mode = AZ_MODE_AUX_HEAT;
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_HEAT;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "");

    zones("zones", z, 8);
    c = change(KB_CHG_POWER | KB_CHG_MODE);
    c.power = true;
    c.mode = KB_MODE_HEAT; // what the system does
    CHECK_STR(plan(&z[1], &z[0], &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":2,\"on\":1}");
    c.mode = KB_MODE_COOL; // the main zone's to choose: it may be about to
    CHECK_STR(plan(&z[1], &z[0], &c, AZ_PLAN_NOT_MASTER), "");
    CHECK_STR(plan(&z[1], NULL, &c, AZ_PLAN_NOT_MASTER), "");
    CHECK_INT(s_left_out, 0);
    test_plan_without_mode(z);
    zones("zones", z, 8);
    c.mode = KB_MODE_AUTO;
    CHECK_STR(plan(&z[0], &z[0], &c, AZ_PLAN_NO_MODE), "");
    c = change(KB_CHG_SWING_V);
    c.swing_v = true;
    CHECK_STR(plan(&z[0], &z[0], &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"slats_vswing\":1}");

    // A stopped system starts from its main zone, in the mode before.
    c = change(KB_CHG_POWER);
    c.power = true;
    CHECK_STR(plan(&z[3], &z[3], &c, AZ_PLAN_OK), "{\"systemID\":2,\"zoneID\":1,\"mode\":2,\"on\":1}");
    CHECK_STR(plan(&z[4], &z[3], &c, AZ_PLAN_STOPPED), "");
    c = change(KB_CHG_POWER | KB_CHG_MODE);
    c.power = true;
    c.mode = KB_MODE_HEAT; // nor with a mode, which doesn't count there
    CHECK_STR(plan_as(&z[4], &z[3], &c, true, AZ_PLAN_STOPPED), "");
    c = change(KB_CHG_POWER);
    c.power = true;
    z[3].modes = 1u << AZ_MODE_STOP | 1u << AZ_MODE_FAN;
    CHECK_STR(plan(&z[3], &z[3], &c, AZ_PLAN_OK), "{\"systemID\":2,\"zoneID\":1,\"mode\":4,\"on\":1}");
    c.power = false;
    CHECK_STR(plan(&z[4], &z[3], &c, AZ_PLAN_OK), "{\"systemID\":2,\"zoneID\":2,\"on\":0}");
    // Off goes through whatever comes with it, as from a scene.
    c = change(KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT);
    c.setpoint = 25;
    c.mode = KB_MODE_HEAT; // the system's: the target counts
    CHECK_STR(plan(&z[1], &z[0], &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":2,\"on\":0}"
                                                  "{\"systemID\":1,\"zoneID\":2,\"setpoint\":25}");
    c.mode = KB_MODE_COOL; // another: it was meant for that one
    CHECK_STR(plan(&z[1], &z[0], &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":2,\"on\":0}");
    CHECK_INT(s_left_out, KB_CHG_MODE | KB_CHG_SETPOINT);
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_FAN; // it is off, and stays off
    CHECK_STR(plan(&z[3], &z[3], &c, AZ_PLAN_OK), "{\"systemID\":2,\"zoneID\":1,\"mode\":4,\"on\":0}");
}

// What the device confirms counts at once: the next change may come before
// the next reading.
static void test_confirm(void)
{
    az_zone_t z[8];
    int n = zones("zones", z, 8);
    CHECK_INT(z[0].mode, AZ_MODE_HEAT);
    cJSON *put = cJSON_Parse("{\"systemID\":1,\"zoneID\":1,\"mode\":2,\"on\":1,\"speed\":2,\"slats_vswing\":1}");
    az_zones_confirm(z, n, 1, 1, put);
    cJSON_Delete(put);
    CHECK(z[0].on && z[0].mode == AZ_MODE_COOL && z[0].speed == 2 && z[0].swing_v == 1);
    kb_change_t c = change(KB_CHG_MODE);
    c.mode = KB_MODE_COOL; // the whole system follows, so this is no change
    CHECK_STR(plan(&z[1], az_zone_master(z, n, &z[1]), &c, AZ_PLAN_OK), "");
    CHECK(z[3].mode == AZ_MODE_STOP); // the other system doesn't
    c.mode = KB_MODE_HEAT; // back again at once goes out
    CHECK_STR(plan(&z[0], &z[0], &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"mode\":3}");
    put = cJSON_Parse("{\"setpoint\":21.5}");
    az_zones_confirm(z, n, 1, 2, put);
    CHECK(z[1].setpoint == 21.5f && z[0].setpoint != 21.5f);
    az_zones_confirm(z, n, 9, 9, put); // not there
    cJSON_Delete(put);
}

static void test_plan_fahrenheit(void)
{
    az_zone_t z[2];
    zones("fahrenheit", z, 2);
    // Auto between two targets, 6 °F apart: they move together.
    kb_change_t c = change(KB_CHG_SETPOINT);
    c.setpoint = 25;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"heatsetpoint\":74,\"coolsetpoint\":80}");
    c.setpoint = 32; // up to the limit, still 6 apart
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"heatsetpoint\":84,\"coolsetpoint\":90}");
    c.setpoint = 15.5f;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"heatsetpoint\":60,\"coolsetpoint\":66}");
    // The target of a mode it isn't in.
    c.setpoint = 20;
    c.setpoint_mode = KB_MODE_HEAT;
    CHECK_STR(plan(z, z, &c, AZ_PLAN_OK), "{\"systemID\":1,\"zoneID\":1,\"heatsetpoint\":68}");

    // Every whole degree survives the way to Celsius and back, and half a
    // degree more or less always moves it.
    z[0].mode = AZ_MODE_COOL;
    for (int f = 65; f < 90; f++) {
        z[0].setpoint = (float)f;
        kb_state_t st;
        kb_caps_t caps;
        kb_state_init(&st);
        kb_caps_init(&caps);
        az_zone_to_kb(z, z, &st, &caps);
        float shown = st.setpoint[KB_MODE_COOL];
        for (int d = -1; d <= 1; d++) {
            c = change(KB_CHG_SETPOINT);
            c.setpoint = shown + d * 0.5f;
            kb_state_t cur = st;
            cJSON *put[2];
            CHECK_INT(az_plan(z, z, &cur, &c, false, put, &s_left_out), AZ_PLAN_OK);
            double got = cJSON_GetNumberValue(cJSON_GetObjectItem(put[1], "setpoint"));
            CHECK(put[0] == NULL && (d < 0 ? got == f - 1 : d > 0 ? got == f + 1 : got == f));
            cJSON_Delete(put[1]);
        }
    }
}

int main(void)
{
    test_http();
    test_refusals();
    test_server();
    test_systems();
    test_aidoo();
    test_zone_system();
    test_fahrenheit();
    test_others();
    test_plan();
    test_confirm();
    test_plan_fahrenheit();
    printf("%d checks, %d failures\n", check_count, check_failures);
    return check_failures ? 1 : 0;
}
