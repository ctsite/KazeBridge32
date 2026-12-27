// SPDX-License-Identifier: GPL-3.0-or-later
//
// Discovery replies, identifiers and the cfg object.

#include <stdlib.h>

#include "check.h"
#include "daikin_disc.h"

static void parse_file(const char *path, dk_basic_t *b)
{
    size_t len = 0;
    char *text = check_read_file(path, &len);
    if (!text) {
        memset(b, 0, sizeof(*b));
        return;
    }
    dk_basic_parse(text, len, b);
    free(text);
}

static void test_replies(void)
{
    dk_basic_t b;
    parse_file("fixtures/daikin/udp_dsiot.txt", &b);
    CHECK(b.ok);
    CHECK_STR(b.mac, "001122334455");
    CHECK_STR(b.name, "Living Room");
    CHECK_STR(b.firmware, "3.12.3");
    CHECK(!b.secure);
    CHECK(!b.cloud_only);
    CHECK(b.led_known && b.led_on);

    parse_file("fixtures/daikin/udp_secure.txt", &b);
    CHECK(b.ok);
    CHECK(b.secure);
    CHECK(!b.cloud_only);
    CHECK_STR(b.mac, "00112233446a");
    CHECK_STR(b.name, "Office");
    CHECK(b.led_known && !b.led_on);

    parse_file("fixtures/daikin/udp_cloud.txt", &b);
    CHECK(b.ok);
    CHECK(b.cloud_only);
    CHECK_STR(b.mac, "00112233446b");

    parse_file("fixtures/daikin/udp_cjk.txt", &b);
    CHECK(b.ok);
    CHECK_STR(b.name, "\xe5\xae\xa2\xe5\xbb\xb3\xe5\x86\xb7\xe6\xb0\xa3");
    CHECK_STR(b.mac, "00112233446c");
    CHECK_STR(b.firmware, "1.2.51");

    const char *bad = "ret=NG,mac=001122334455";
    CHECK(!dk_basic_parse(bad, strlen(bad), &b));
}

static void test_cloud_rule(void)
{
    CHECK(dk_cloud_only("DGC", "2_7_9", NULL));
    CHECK(dk_cloud_only("DGC", "1_14_0", NULL));
    CHECK(!dk_cloud_only("DGC", "2_8_0", NULL));
    CHECK(!dk_cloud_only("DGC", "3_1_0", NULL));
    CHECK(!dk_cloud_only("DGC", "2_7_9", "1"));
    CHECK(!dk_cloud_only(NULL, "2_7_9", NULL));
    CHECK(!dk_cloud_only("DGC", NULL, NULL));
    CHECK(!dk_cloud_only("DGC", "x", NULL));

    // By what the adapter does: only when all three answered that they
    // aren't there.
    CHECK(dk_no_local_api(&(dk_seen_t){.dsiot = 404, .brp = 404, .airbase = 404}));
    CHECK(!dk_no_local_api(&(dk_seen_t){0}));
    CHECK(!dk_no_local_api(&(dk_seen_t){.dsiot = 404, .brp = 404}));                  // time ran out
    CHECK(!dk_no_local_api(&(dk_seen_t){.dsiot = 404, .brp = 500, .airbase = 404}));  // busy, perhaps
    CHECK(!dk_no_local_api(&(dk_seen_t){.dsiot = 403, .brp = 404, .airbase = 404}));  // it may want a key
    CHECK(!dk_no_local_api(&(dk_seen_t){.dsiot = 404, .brp = 200, .airbase = 404}));
}

static void test_ids(void)
{
    char mac[13], colons[KB_MAC_LEN], id[KB_ID_LEN];
    CHECK(dk_mac_norm("00:11:22:AA:BB:CC", mac));
    CHECK_STR(mac, "001122aabbcc");
    CHECK(dk_mac_norm("001122AABBCC", mac));
    CHECK_STR(mac, "001122aabbcc");
    CHECK(!dk_mac_norm("0011", mac));
    CHECK(!dk_mac_norm("00112233445566", mac));
    CHECK(!dk_mac_norm("00112233445g", mac));
    dk_mac_colons("001122aabbcc", colons);
    CHECK_STR(colons, "00:11:22:aa:bb:cc");

    dk_unit_id_mac("001122aabbcc", id, sizeof(id));
    CHECK_STR(id, "daikin:001122aabbcc");
    dk_unit_id_skyfi("192.0.2.10", 0, id, sizeof(id));
    CHECK_STR(id, "daikin:skyfi-192-0-2-10");
    dk_unit_id_skyfi("192.0.2.10", 2000, id, sizeof(id));
    CHECK_STR(id, "daikin:skyfi-192-0-2-10");
    dk_unit_id_skyfi("192.0.2.10", 2001, id, sizeof(id));
    CHECK_STR(id, "daikin:skyfi-192-0-2-10-2001");
    dk_unit_id_skyfi("Ducted.Example", 0, id, sizeof(id));
    CHECK_STR(id, "daikin:skyfi-ducted-example");

    char name[KB_NAME_LEN];
    dk_default_name("001122aabbcc", name, sizeof(name));
    CHECK_STR(name, "Daikin BBCC");

    char fw[KB_FW_LEN];
    dk_firmware("1_14_88", fw, sizeof(fw));
    CHECK_STR(fw, "1.14.88");
}

static void test_address(void)
{
    char host[KB_IP_LEN];
    uint16_t port;
    CHECK(dk_split_address("192.0.2.5", host, sizeof(host), &port));
    CHECK_STR(host, "192.0.2.5");
    CHECK_INT(port, 0);
    CHECK(dk_split_address(" 192.0.2.5:2000", host, sizeof(host), &port));
    CHECK_STR(host, "192.0.2.5");
    CHECK_INT(port, 2000);
    CHECK(dk_split_address("aircon.local", host, sizeof(host), &port));
    CHECK_STR(host, "aircon.local");
    CHECK(dk_split_address("[2001:db8::1]:8080", host, sizeof(host), &port));
    CHECK_STR(host, "2001:db8::1");
    CHECK_INT(port, 8080);
    CHECK(dk_split_address("2001:db8::1", host, sizeof(host), &port));
    CHECK_STR(host, "2001:db8::1");
    CHECK_INT(port, 0);
    CHECK(!dk_split_address("192.0.2.5:99999", host, sizeof(host), &port));
    CHECK(!dk_split_address("", host, sizeof(host), &port));
    CHECK(!dk_split_address(":80", host, sizeof(host), &port));
}

static void test_cfg(void)
{
    cJSON *cfg = cJSON_Parse("{\"ip\":\"192.0.2.20\",\"proto\":\"brp072c\",\"key\":\"0123456789012\","
                             "\"future\":{\"x\":1},\"whole\":true}");
    dk_cfg_t c;
    CHECK(dk_cfg_read(cfg, &c));
    CHECK_STR(c.ip, "192.0.2.20");
    CHECK_INT(c.proto, DK_PROTO_BRP072C);
    CHECK(c.proto_stored);
    CHECK_STR(c.key, "0123456789012");
    CHECK(c.whole);
    CHECK_INT(c.port, 0);

    // Changing a key keeps the others, unknown ones included.
    dk_cfg_set_str(cfg, "ip", "192.0.2.21");
    dk_cfg_set_bool(cfg, "whole", false);
    CHECK(dk_cfg_read(cfg, &c));
    CHECK_STR(c.ip, "192.0.2.21");
    CHECK(!c.whole);
    CHECK(cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(cfg, "future")));
    cJSON_Delete(cfg);

    // A protocol from a newer firmware: stored but unknown here.
    cfg = cJSON_Parse("{\"ip\":\"192.0.2.22\",\"proto\":\"brp999\",\"port\":8080}");
    CHECK(dk_cfg_read(cfg, &c));
    CHECK_INT(c.proto, DK_PROTO_NONE);
    CHECK(c.proto_stored);
    CHECK_INT(c.port, 8080);
    cJSON_Delete(cfg);

    cfg = cJSON_Parse("{\"proto\":\"dsiot\"}");
    CHECK(!dk_cfg_read(cfg, &c));
    cJSON_Delete(cfg);

    // What a reduced bridge runs: DSIOT, or a protocol still to be found.
    const char *const reduced[][2] = {
        {"{\"ip\":\"192.0.2.30\",\"proto\":\"dsiot\"}", "y"},
        {"{\"ip\":\"192.0.2.30\"}", "y"},
        {"{\"ip\":\"192.0.2.30\",\"proto\":\"brp069\"}", "n"},
        {"{\"ip\":\"192.0.2.30\",\"proto\":\"brp999\"}", "n"},
        {"{\"ip\":\"192.0.2.30\",\"key\":\"0123456789012\"}", "n"},
        {"{\"ip\":\"192.0.2.30\",\"pass\":\"secret\"}", "n"},
    };
    for (size_t i = 0; i < sizeof(reduced) / sizeof(reduced[0]); i++) {
        cfg = cJSON_Parse(reduced[i][0]);
        CHECK(dk_cfg_read(cfg, &c));
        CHECK(dk_cfg_runs_reduced(&c) == (reduced[i][1][0] == 'y'));
        cJSON_Delete(cfg);
    }

    cfg = dk_cfg_new("192.0.2.23", 2000, DK_PROTO_SKYFI);
    char *s = cJSON_PrintUnformatted(cfg);
    CHECK_STR(s, "{\"ip\":\"192.0.2.23\",\"proto\":\"skyfi\"}");
    free(s);
    cJSON_Delete(cfg);
    cfg = dk_cfg_new("192.0.2.24", 8080, DK_PROTO_NONE);
    s = cJSON_PrintUnformatted(cfg);
    CHECK_STR(s, "{\"ip\":\"192.0.2.24\",\"port\":8080}");
    free(s);
    cJSON_Delete(cfg);

    CHECK(dk_key_valid("0123456789012"));
    CHECK(!dk_key_valid("012345678901"));
    CHECK(!dk_key_valid("012345678901a"));
    CHECK_STR(dk_proto_label(DK_PROTO_AIRBASE), "AIRBASE");
    CHECK_INT(dk_proto_from_key("skyfi"), DK_PROTO_SKYFI);
    CHECK_INT(dk_proto_default_port(DK_PROTO_BRP072C), 443);
}

int main(void)
{
    test_replies();
    test_cloud_rule();
    test_ids();
    test_address();
    test_cfg();
    return check_done();
}
