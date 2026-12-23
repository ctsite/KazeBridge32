// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Dyson integration's pure parts: the MQTT 3.1 packets,
// status messages into kb_core's kinds, STATE-SET for each change, the
// account's device list and the mDNS instance names. Messages are made by
// hand in the shape the units send, with made-up serial numbers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "dyson_proto.h"

static void test_products(void)
{
    CHECK_STR(dy_product("438M")->model, "TP11");
    CHECK_STR(dy_product("438")->model, "TP04");
    CHECK_STR(dy_product("438Z")->model, "TP04"); // an unlisted variant acts as its type
    CHECK(dy_product("552") == NULL);              // a lamp
    CHECK(dy_product("") == NULL);
    CHECK_INT(dy_kind(dy_product("527E")), KB_KIND_CLIMATE);
    CHECK_INT(dy_kind(dy_product("635")), KB_KIND_CLIMATE);
    CHECK_INT(dy_kind(dy_product("438K")), KB_KIND_AIR_PURIFIER);
    // Named by what the type does to the air.
    CHECK_STR(dy_product_name(dy_product("438E")), "Purifier Cool");
    CHECK_STR(dy_product_name(dy_product("475")), "Purifier Cool");
    CHECK_STR(dy_product_name(dy_product("527")), "Purifier Hot+Cool");
    CHECK_STR(dy_product_name(dy_product("455")), "Purifier Hot+Cool");
    CHECK_STR(dy_product_name(dy_product("358E")), "Purifier Humidify+Cool");
    CHECK_STR(dy_product_name(dy_product("635")), "Hot+Cool"); // it has no filter
    CHECK_STR(dy_product_name(NULL), "");
    // Only air devices are listed: a known type, or category "ec" for one
    // the table doesn't know; without a category, a known type only.
    CHECK(dy_listed("ec", "438M"));
    CHECK(dy_listed("", "527K"));
    CHECK(dy_listed("ec", "999"));
    CHECK(!dy_listed("", "999"));
    CHECK(!dy_listed("light", "552"));
    CHECK(!dy_listed("robot", "276"));
    CHECK(!dy_listed(NULL, ""));
    char type[8], serial[24];
    CHECK(dy_instance_parse("438_AB1-XX-ABC1234A", type, sizeof(type), serial, sizeof(serial)));
    CHECK_STR(type, "438");
    CHECK_STR(serial, "AB1-XX-ABC1234A");
    CHECK(!dy_instance_parse("438-AB1-XX-ABC1234A", type, sizeof(type), serial, sizeof(serial)));
    CHECK(!dy_instance_parse("438_ab1 xx", type, sizeof(type), serial, sizeof(serial)));
}

static void test_mqtt(void)
{
    uint8_t b[256];
    size_t n = dy_mq_connect(b, sizeof(b), "kb32-001122aabbcc", "AB1-XX-ABC1234A", "pw==", 60);
    // Fixed header, then "MQIsdp", level 3, user + password + clean session.
    CHECK_INT(b[0], 0x10);
    CHECK_INT(b[1], (int)n - 2);
    CHECK(memcmp(b + 2, "\0\6MQIsdp\3\xC2\0\x3C", 12) == 0);
    CHECK_INT(dy_mq_connect(b, 20, "kb32", "u", "p", 60), 0);
    uint8_t type;
    size_t total, body;
    CHECK_INT(dy_mq_frame(b, n, &type, &total, &body), 1);
    CHECK_INT(total, n);
    CHECK_INT(dy_mq_frame(b, n - 1, &type, &total, &body), 0);

    n = dy_mq_subscribe(b, sizeof(b), 1, "438/S/status/current");
    CHECK_INT(b[0], 0x82);
    CHECK_INT(b[n - 1], 0);

    // A long publish needs two length bytes.
    char payload[300];
    memset(payload, 'x', sizeof(payload));
    uint8_t big[400];
    n = dy_mq_publish(big, sizeof(big), "t/c", payload, sizeof(payload));
    CHECK_INT(big[0], 0x30);
    CHECK_INT(dy_mq_frame(big, n, &type, &total, &body), 1);
    CHECK_INT(type, DY_MQ_PUBLISH);
    CHECK_INT(body, 3);
    const char *topic, *pl;
    size_t tl, pll;
    CHECK(dy_mq_publish_parse(big, big + body, total - body, &topic, &tl, &pl, &pll));
    CHECK_INT(tl, 3);
    CHECK(!strncmp(topic, "t/c", 3));
    CHECK_INT(pll, sizeof(payload));
    // At QoS 1 a packet id follows the topic.
    uint8_t q1[] = {0x32, 9, 0, 3, 'a', '/', 'b', 0, 7, '{', '}'};
    CHECK_INT(dy_mq_frame(q1, sizeof(q1), &type, &total, &body), 1);
    CHECK(dy_mq_publish_parse(q1, q1 + body, total - body, &topic, &tl, &pl, &pll));
    CHECK_INT(pll, 2);
    CHECK(!strncmp(pl, "{}", 2));
    uint8_t bad[] = {0x30, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    CHECK_INT(dy_mq_frame(bad, sizeof(bad), &type, &total, &body), -1);
    CHECK_INT(dy_mq_pingreq(b, sizeof(b)), 2);
    CHECK_INT(b[0], 0xC0);
}

static dy_msg_t feed(dy_stat_t *s, const char *json)
{
    return dy_parse(json, strlen(json), s);
}

static const char PURIFIER_STATE[] =
    "{\"msg\":\"CURRENT-STATE\",\"time\":\"2026-12-21T10:00:00.000Z\",\"mode-reason\":\"RAPP\","
    "\"product-state\":{\"fpwr\":\"ON\",\"fdir\":\"ON\",\"auto\":\"OFF\",\"oscs\":\"ON\",\"oson\":\"OION\","
    "\"nmod\":\"OFF\",\"rhtm\":\"ON\",\"fnst\":\"FAN\",\"ercd\":\"NONE\",\"wacd\":\"NONE\",\"nmdv\":\"0004\","
    "\"fnsp\":\"0007\",\"bril\":\"0002\",\"corf\":\"ON\",\"cflr\":\"0100\",\"hflr\":\"0100\",\"sltm\":\"OFF\","
    "\"osal\":\"0063\",\"osau\":\"0243\",\"ancp\":\"CUST\"}}";

static const char ENV[] = "{\"msg\":\"ENVIRONMENTAL-CURRENT-SENSOR-DATA\",\"time\":\"x\",\"data\":"
                          "{\"tact\":\"2977\",\"hact\":\"0058\",\"pm25\":\"0012\",\"pm10\":\"0005\",\"va10\":\"0004\","
                          "\"noxl\":\"0011\",\"p25r\":\"0009\",\"p10r\":\"0006\",\"hchr\":\"0002\",\"sltm\":\"OFF\"}}";

static void test_purifier(void)
{
    dy_stat_t s;
    dy_stat_init(&s);
    CHECK_INT(feed(&s, PURIFIER_STATE), DY_MSG_STATE);
    CHECK(s.have_state && !s.have_env);
    CHECK_INT(feed(&s, ENV), DY_MSG_ENV);
    CHECK_INT(feed(&s, "{\"msg\":\"HELLO\"}"), DY_MSG_OTHER);
    CHECK_INT(feed(&s, "not json"), DY_MSG_OTHER);

    const dy_product_t *p = dy_product("438E");
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    dy_to_kb(&s, p, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.fan, KB_FAN_LEVEL(7));
    CHECK(st.swing_h); // OION is on
    CHECK_INT(st.features, KB_FEAT_FOCUS | KB_FEAT_MONITOR);
    CHECK_FLOAT(st.room_temp, 24.6f); // 297.7 K is 24.55 °C
    CHECK_FLOAT(st.humidity, 58);
    CHECK_INT(st.pm25, 9); // p25r before pm25
    CHECK_INT(st.pm10, 6);
    CHECK_FLOAT(st.voc, 0.4f);
    CHECK_FLOAT(st.no2, 1.1f);
    CHECK_FLOAT(st.hcho, 0.002f);
    CHECK(caps.fan_control && caps.fan_auto && !caps.fan_quiet);
    CHECK(!caps.cool_air);
    CHECK_INT(caps.fan_levels, 10);
    CHECK(caps.swing_h && caps.room_temp && caps.humidity && caps.pm25 && caps.pm10 && caps.voc && caps.no2 &&
          caps.hcho);
    CHECK_INT(caps.features, KB_FEAT_NIGHT | KB_FEAT_FOCUS | KB_FEAT_MONITOR);
    CHECK_INT(kb_show_effective(KB_KIND_AIR_PURIFIER, &caps, 0, 0), KB_SHOW_TEMP | KB_SHOW_HUMIDITY | KB_SHOW_AIR);

    // A STATE-CHANGE carries [old, new] pairs of what changed only.
    feed(&s, "{\"msg\":\"STATE-CHANGE\",\"product-state\":{\"auto\":[\"OFF\",\"ON\"],\"fnsp\":[\"0007\",\"AUTO\"],"
             "\"oson\":[\"OION\",\"OIOF\"]}}");
    dy_to_kb(&s, p, &st, &caps);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(!st.swing_h);
    CHECK(s.osc_oi);
    // Sensors warming up or off read as unknown; the unit still has them.
    feed(&s, "{\"msg\":\"ENVIRONMENTAL-CURRENT-SENSOR-DATA\",\"data\":{\"tact\":\"OFF\",\"hact\":\"OFF\",\"p25r\":\"INIT\","
             "\"p10r\":\"INIT\",\"va10\":\"INIT\",\"noxl\":\"FAIL\",\"hchr\":\"NONE\"}}");
    dy_to_kb(&s, p, &st, &caps);
    CHECK(isnan(st.room_temp) && isnan(st.humidity) && isnan(st.voc) && isnan(st.no2) && isnan(st.hcho));
    CHECK_INT(st.pm25, -1);
    CHECK(caps.room_temp && caps.pm25 && caps.no2);

    // Commands, in the unit's own words.
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_SWING_H;
    c.swing_h = true;
    cJSON *d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "oson")), "OION");
    cJSON_Delete(d);
    kb_change_init(&c);
    c.mask = KB_CHG_FAN;
    c.fan = KB_FAN_LEVEL(3);
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fnsp")), "0003");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "auto")), "OFF");
    cJSON_Delete(d);
    c.fan = KB_FAN_AUTO;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "auto")), "ON");
    CHECK(cJSON_GetObjectItem(d, "fnsp") == NULL);
    cJSON_Delete(d);
    kb_change_init(&c);
    c.mask = KB_CHG_FEATURES;
    c.feature_mask = KB_FEAT_NIGHT | KB_FEAT_FOCUS | KB_FEAT_MONITOR;
    c.feature_values = KB_FEAT_NIGHT;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "nmod")), "ON");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fdir")), "OFF");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "rhtm")), "OFF");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fpwr")), "ON"); // monitoring goes with power
    cJSON_Delete(d);
    // A change the unit has nothing for asks nothing.
    kb_change_init(&c);
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = 22;
    CHECK(dy_state_set_data(&s, p, &c) == NULL);

    char *m = dy_message("REQUEST-CURRENT-STATE", "2026-12-21T10:00:00Z", NULL);
    CHECK_STR(m, "{\"msg\":\"REQUEST-CURRENT-STATE\",\"time\":\"2026-12-21T10:00:00Z\"}");
    free(m);
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = false;
    m = dy_message("STATE-SET", "T", dy_state_set_data(&s, p, &c));
    CHECK_STR(m, "{\"msg\":\"STATE-SET\",\"time\":\"T\",\"mode-reason\":\"LAPP\",\"data\":{\"fpwr\":\"OFF\"}}");
    free(m);
}

static void test_heater(void)
{
    const dy_product_t *p = dy_product("527");
    dy_stat_t s;
    dy_stat_init(&s);
    feed(&s, "{\"msg\":\"CURRENT-STATE\",\"product-state\":{\"fpwr\":\"OFF\",\"auto\":\"OFF\",\"fnsp\":\"0004\","
             "\"oson\":\"OFF\",\"nmod\":\"OFF\",\"rhtm\":\"OFF\",\"fnst\":\"OFF\",\"fdir\":\"OFF\","
             "\"hmax\":\"2950\",\"hmod\":\"HEAT\",\"hsta\":\"OFF\",\"tilt\":\"OK\"}}");
    feed(&s, ENV);
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    dy_to_kb(&s, p, &st, &caps);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 22); // 295.0 K with 273
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_COOL));
    CHECK_FLOAT(caps.setpoint_min, 1);
    CHECK_FLOAT(caps.setpoint_max, 37);
    CHECK(caps.cool_air); // its cool mode moves air only
    // An air conditioner's main service shows the room temperature itself.
    CHECK_INT(kb_show_effective(KB_KIND_CLIMATE, &caps, 0, 0), KB_SHOW_HUMIDITY | KB_SHOW_AIR);

    // Switching on alone leaves heating off, as the Dyson app does.
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = true;
    cJSON *d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fpwr")), "ON");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmod")), "OFF");
    cJSON_Delete(d);
    // Unless heating is asked for with it.
    c.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 23.4f;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmod")), "HEAT");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmax")), "2964");
    cJSON_Delete(d);
    kb_change_init(&c);
    c.mask = KB_CHG_MODE;
    c.mode = KB_MODE_COOL;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmod")), "OFF");
    cJSON_Delete(d);
    kb_change_init(&c);
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = 45;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmax")), "3100"); // 37 °C at most
    cJSON_Delete(d);

    // The Link heater (HP02) switches on through fmod, and heating stays off
    // the same way.
    {
        const dy_product_t *hp02 = dy_product("455");
        dy_stat_t ls;
        dy_stat_init(&ls);
        feed(&ls, "{\"msg\":\"CURRENT-STATE\",\"product-state\":{\"fmod\":\"OFF\",\"fnsp\":\"0004\","
                  "\"hmod\":\"HEAT\",\"hmax\":\"2950\",\"ffoc\":\"OFF\"}}");
        kb_change_init(&c);
        c.mask = KB_CHG_POWER;
        c.power = true;
        d = dy_state_set_data(&ls, hp02, &c);
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fmod")), "FAN");
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "hmod")), "OFF");
        cJSON_Delete(d);
    }

    // Heating now: an air conditioner that heats.
    feed(&s, "{\"msg\":\"STATE-CHANGE\",\"product-state\":{\"fpwr\":[\"OFF\",\"ON\"],\"hsta\":[\"OFF\",\"HEAT\"]}}");
    dy_to_kb(&s, p, &st, &caps);
    CHECK(st.power);
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &st), KB_ACT_HEATING);
}

static void test_link(void)
{
    const dy_product_t *p = dy_product("475");
    dy_stat_t s;
    dy_stat_init(&s);
    feed(&s, "{\"msg\":\"CURRENT-STATE\",\"product-state\":{\"fmod\":\"AUTO\",\"fnst\":\"FAN\",\"fnsp\":\"AUTO\","
             "\"qtar\":\"0002\",\"oson\":\"ON\",\"rhtm\":\"OFF\",\"filf\":\"1500\",\"ercd\":\"NONE\",\"nmod\":\"OFF\","
             "\"wacd\":\"NONE\"}}");
    feed(&s, "{\"msg\":\"ENVIRONMENTAL-CURRENT-SENSOR-DATA\",\"data\":{\"tact\":\"OFF\",\"hact\":\"OFF\",\"pact\":\"0003\","
             "\"vact\":\"0004\",\"sltm\":\"OFF\"}}");
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    dy_to_kb(&s, p, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK_FLOAT(st.voc, 4);
    CHECK(!caps.pm25 && caps.voc);
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_FAN;
    c.fan = KB_FAN_LEVEL(10);
    cJSON *d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fmod")), "FAN");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fnsp")), "0010");
    cJSON_Delete(d);
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = false;
    d = dy_state_set_data(&s, p, &c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(d, "fmod")), "OFF");
    cJSON_Delete(d);
}

static int g_devices;
static void each(const dy_device_t *d, void *ctx)
{
    (void)ctx;
    if (g_devices == 0) {
        CHECK_STR(d->serial, "AB1-XX-ABC1234A");
        CHECK_STR(d->name, "Living room");
        CHECK_STR(d->root, "438M");
        CHECK_STR(d->model, "TP11");
        CHECK_STR(d->category, "ec");
        CHECK_STR(d->cred, "c2VjcmV0");
        CHECK_STR(d->firmware, "438MPF.00.01.003.0011");
    } else {
        CHECK_STR(d->root, "552"); // type and variant when there is no topic root
        CHECK_STR(d->category, "light");
        CHECK_STR(d->cred, "");
    }
    g_devices++;
}

static void test_manifest(void)
{
    const char *m = "[{\"serialNumber\":\"AB1-XX-ABC1234A\",\"name\":\"Living room\",\"type\":\"438\",\"variant\":\"M\","
                    "\"model\":\"TP11\",\"category\":\"ec\",\"connectedConfiguration\":{\"firmware\":{\"version\":"
                    "\"438MPF.00.01.003.0011\"},\"mqtt\":{\"localBrokerCredentials\":\"c2VjcmV0\","
                    "\"mqttRootTopicLevel\":\"438M\"}}},"
                    "{\"serialNumber\":\"CD2-XX-DEF5678B\",\"name\":\"Lamp\",\"type\":\"552\",\"variant\":null,"
                    "\"category\":\"light\"},"
                    "{\"name\":\"no serial\"}]";
    CHECK_INT(dy_manifest_parse(m, each, NULL), 2);
    CHECK_INT(g_devices, 2);
    CHECK_INT(dy_manifest_parse("{}", each, NULL), 0);
    char pass[100];
    const char *plain = "{\"serial\":\"AB1-XX-ABC1234A\",\"apPasswordHash\":\"abc+/==\"}";
    CHECK(dy_cred_password(plain, strlen(plain), pass, sizeof(pass)));
    CHECK_STR(pass, "abc+/==");
    CHECK(!dy_cred_password("{}", 2, pass, sizeof(pass)));
}

int main(void)
{
    test_products();
    test_mqtt();
    test_purifier();
    test_heater();
    test_link();
    test_manifest();
    return check_done();
}
