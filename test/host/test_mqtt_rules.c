// SPDX-License-Identifier: GPL-3.0-or-later

#include <string.h>

#include "check.h"
#include "kb_mqtt_rules.h"

static void test_names(void)
{
    CHECK(mqr_name_ok("kaze_7F3A", MQR_TOPIC_MAX));
    CHECK(mqr_name_ok("living-room_2", MQR_TOPIC_MAX));
    CHECK(mqr_name_ok("abcdefghijklmnopqrstuvwxyz012345", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("abcdefghijklmnopqrstuvwxyz0123456", MQR_TOPIC_MAX));
    // Anything that would split a topic level, match as a wildcard or not
    // be a Home Assistant node ID.
    CHECK(!mqr_name_ok("", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok(NULL, MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("kaze/7F3A", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("kaze+", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("kaze#", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("kaze 7F3A", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("kaze.7F3A", MQR_TOPIC_MAX));
    CHECK(!mqr_name_ok("k\xc3\xa4ze", MQR_TOPIC_MAX));
}

static void test_topic(void)
{
    char out[MQR_TOPIC_MAX + 1];
    // A new bridge, or a 0.2 document with no prefix.
    mqr_topic(NULL, NULL, "7F3A", out, sizeof(out));
    CHECK_STR(out, "kaze_7F3A");
    // A 0.2 document with its own prefix keeps the bridge's old name, so
    // its LWT topic and client ID don't change on the upgrade.
    mqr_topic(NULL, "home", "7F3A", out, sizeof(out));
    CHECK_STR(out, "home_7F3A");
    mqr_topic("", "home", "7F3A", out, sizeof(out));
    CHECK_STR(out, "home_7F3A");
    // A topic set by the person wins.
    mqr_topic("attic", "home", "7F3A", out, sizeof(out));
    CHECK_STR(out, "attic");
    // A stored value no version would write reads as the default.
    mqr_topic("a/b", "home", "7F3A", out, sizeof(out));
    CHECK_STR(out, "home_7F3A");
    mqr_topic(NULL, "bad prefix", "7F3A", out, sizeof(out));
    CHECK_STR(out, "kaze_7F3A");
    // The longest default still fits.
    mqr_topic(NULL, "abcdefghijklmnop", "7F3A", out, sizeof(out));
    CHECK_STR(out, "abcdefghijklmnop_7F3A");

    CHECK_STR(mqr_prefix(NULL), "kaze");
    CHECK_STR(mqr_prefix("home"), "home");
    CHECK_STR(mqr_prefix("abcdefghijklmnopq"), "kaze");
}

static void test_split(void)
{
    char unit[33];
    const char *cmd = NULL;
    CHECK(mqr_split_cmnd("cmnd/kaze_7F3A/daikin_aabbcc/Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK_STR(unit, "daikin_aabbcc");
    CHECK_STR(cmd, "Power");
    CHECK(mqr_split_cmnd("cmnd/kaze_7F3A/living_room/SetTemp", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK_STR(unit, "living_room");
    CHECK_STR(cmd, "SetTemp");
    // Another device topic, a shared start, or the 0.2 layout.
    CHECK(!mqr_split_cmnd("cmnd/kaze_0A1B/daikin_aabbcc/Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A2/daikin_aabbcc/Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_daikin_aabbcc/Power", "kaze", unit, sizeof(unit), &cmd));
    // The bridge's own topic takes no commands; extra or empty levels.
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A/Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A/a/b/Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A//Power", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A/daikin_aabbcc/", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("stat/kaze_7F3A/daikin_aabbcc/RESULT", "kaze_7F3A", unit, sizeof(unit), &cmd));
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A/daikin_aabbcc/Power", "", unit, sizeof(unit), &cmd));
    // A unit part too long for the buffer.
    char small[4];
    CHECK(!mqr_split_cmnd("cmnd/kaze_7F3A/daikin_aabbcc/Power", "kaze_7F3A", small, sizeof(small), &cmd));
}

int main(void)
{
    test_names();
    test_topic();
    test_split();
    return check_done();
}
