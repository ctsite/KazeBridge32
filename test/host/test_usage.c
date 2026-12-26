// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdlib.h>

#include "check.h"
#include "kb_kinds.h"
#include "kb_usage_report.h"

static usage_report_t sample(void)
{
    usage_report_t r = {
        .id = "1804289383.846930886",
        .firmware = "1.0.0",
        .official = true,
        .updated_from = "0.10.0",
        .build = "esp32s3",
        .channel = "stable",
        .edition = "full",
        .platform = "matter",
        .psram = true,
        .paired = true,
    };
    // In no order, as units are added over time.
    usage_add_unit(&r, "panasonic", kb_kind_name(KB_KIND_DEHUMIDIFIER), true);
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), false);
    usage_add_unit(&r, "hitachi", kb_kind_name(KB_KIND_CLIMATE), true);
    usage_add_unit(&r, "panasonic", kb_kind_name(KB_KIND_AIR_PURIFIER), false);
    for (int i = 0; i < 5; i++) {
        usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), false);
    }
    return r;
}

static char *printed(cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return s;
}

// The relay's tests read the same files, so both sides agree on the format.
static void check_fixture(const char *path, usage_kind_t kind)
{
    char *text = check_read_file(path, NULL);
    CHECK(text != NULL);
    char *want = printed(cJSON_Parse(text));
    usage_report_t r = sample();
    char *got = printed(usage_report_json(&r, kind));
    CHECK_STR(got, want);
    free(text);
    free(want);
    free(got);
}

static void test_report(void)
{
    check_fixture("fixtures/usage/report.json", USAGE_DAILY);
    check_fixture("fixtures/usage/update.json", USAGE_UPDATE);

    usage_report_t r = sample();
    char *first = printed(usage_report_json(&r, USAGE_FIRST));
    CHECK(strstr(first, "\"report\":\"first\"") != NULL);
    CHECK(strstr(first, "updated_from") == NULL);
    free(first);

    // A new bridge: nothing on it, no platform yet, no number yet.
    usage_report_t none = {.id = "", .firmware = "1.0.0", .build = "esp32", .channel = "beta", .edition = "reduced"};
    char *s = printed(usage_report_json(&none, USAGE_DAILY));
    CHECK_STR(s, "{\"schema\":1,\"report\":\"daily\",\"id\":null,\"firmware\":\"1.0.0\",\"official\":false,\"build\":\"esp32\","
                 "\"channel\":\"beta\",\"edition\":\"reduced\",\"psram\":false,\"platform\":\"none\",\"paired\":false,"
                 "\"mqtt\":false,\"units\":0,\"groups\":[]}");
    free(s);
}

static void test_limits(void)
{
    usage_report_t r = {.id = "2147483647.2147483647",
                        .firmware = "100.100.100-beta.100",
                        .updated_from = "100.100.100-beta.100",
                        .build = "esp32-4mb",
                        .channel = "stable",
                        .edition = "reduced",
                        .platform = "homekit"};
    for (int i = 0; i < USAGE_GROUPS_MAX + 6; i++) {
        char brand[16];
        snprintf(brand, sizeof(brand), "abcdefghijklm%02d", i);
        usage_add_unit(&r, brand, kb_kind_name(KB_KIND_AIR_PURIFIER), true);
    }
    CHECK_INT(r.n_groups, USAGE_GROUPS_MAX);
    cJSON *o = usage_report_json(&r, USAGE_UPDATE);
    CHECK_INT(cJSON_GetArraySize(cJSON_GetObjectItem(o, "groups")), USAGE_GROUPS_MAX);
    CHECK_INT(cJSON_GetObjectItem(o, "units")->valueint, USAGE_GROUPS_MAX);
    char *s = printed(o);
    CHECK(strlen(s) < USAGE_BODY_MAX);
    free(s);
}

static void test_version(void)
{
    static const struct {
        const char *version, *told;
    } cases[] = {
        {"1.0.0", "1.0.0"},
        {"12.34.567", "12.34.567"},
        {"1.1.0-beta.2", "1.1.0-beta.2"},
        {"999.999.999-beta.999", "999.999.999-beta.999"},
        // What somebody added to a build of their own stays with them.
        {"1.0.0-somebody", "1.0.0"},
        {"1.0.0-beta.2-living-room", "1.0.0-beta.2"},
        {"1.0.0-beta.x", "1.0.0"},
        {"1.0.0-beta.1234", "1.0.0"},
        {"1.0.0+3", "1.0.0"},
        {"1.0", "0.0.0"},
        {"1.0.", "0.0.0"},
        {"1.0.1234", "0.0.0"},
        {"v1.0.0", "0.0.0"},
        {"my-build", "0.0.0"},
        {"", "0.0.0"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char out[USAGE_VERSION_LEN];
        usage_version(cases[i].version, out);
        CHECK_STR(out, cases[i].told);
    }
}

static void test_id(void)
{
    char id[USAGE_ID_LEN];
    usage_make_id(0, 0, id);
    CHECK_STR(id, "1.1"); // never zero
    usage_make_id(2147483646u, 2147483647u, id);
    CHECK_STR(id, "2147483647.1");
    usage_make_id(UINT32_MAX, 846930885u, id);
    CHECK_STR(id, "2.846930886");
}

#define H 3600
#define D (24 * H)
// 2026-12-26 00:00 in UTC+8.
#define MIDNIGHT 1798214400LL

static usage_when_t shared(void)
{
    return (usage_when_t){
        .share = true,
        .ready = true,
        .version = "1.0.0",
        .sent_version = "1.0.0",
        .sent_at = MIDNIGHT - 10 * H,
        .sent_uptime_s = -1,
        .now = MIDNIGHT + 9 * H,
        .uptime_s = 2 * H,
    };
}

#define DUE(want, ...)                                                                   \
    do {                                                                                 \
        usage_when_t w = shared();                                                       \
        __VA_ARGS__;                                                                     \
        CHECK_INT(usage_due(&w), want);                                                  \
    } while (0)

static void test_due(void)
{
    DUE(USAGE_DAILY, (void)w);
    // Nothing without the choice to share, whatever else is due.
    DUE(USAGE_NONE, w.share = false);
    DUE(USAGE_NONE, w.share = false, w.sent_version = "");
    DUE(USAGE_NONE, w.share = false, w.sent_version = "0.10.0");
    DUE(USAGE_NONE, w.ready = false);
    DUE(USAGE_NONE, w.refused = true);
    DUE(USAGE_DAILY, w.failures = USAGE_MAX_FAILURES - 1);
    DUE(USAGE_NONE, w.failures = USAGE_MAX_FAILURES);

    // Right after the choice; it needs no clock.
    DUE(USAGE_FIRST, w.sent_version = "", w.sent_at = 0);
    DUE(USAGE_FIRST, w.sent_version = "", w.sent_at = 0, w.now = 0, w.uptime_s = 20);
    // Another version, newer or older, before that day's report.
    DUE(USAGE_UPDATE, w.sent_version = "0.10.0");
    DUE(USAGE_UPDATE, w.sent_version = "1.1.0", w.sent_at = w.now - 60);
    DUE(USAGE_UPDATE, w.sent_version = "1.0.0-beta.1");

    // One a day, and the day changes at midnight in UTC+8.
    DUE(USAGE_NONE, w.sent_at = MIDNIGHT, w.now = MIDNIGHT + D - 1);
    DUE(USAGE_DAILY, w.sent_at = MIDNIGHT, w.now = MIDNIGHT + D);
    DUE(USAGE_DAILY, w.sent_at = MIDNIGHT - 1, w.now = MIDNIGHT);
    DUE(USAGE_NONE, w.sent_at = MIDNIGHT - 2, w.now = MIDNIGHT - 1);
    // The time of the last report got lost.
    DUE(USAGE_DAILY, w.sent_at = 0);

    // Without a clock: after an hour, then every 24 hours of uptime.
    DUE(USAGE_NONE, w.now = 0, w.uptime_s = H - 1);
    DUE(USAGE_DAILY, w.now = 0, w.uptime_s = H);
    DUE(USAGE_NONE, w.now = 0, w.sent_uptime_s = H, w.uptime_s = H + D - 1);
    DUE(USAGE_DAILY, w.now = 0, w.sent_uptime_s = H, w.uptime_s = H + D);
    // The clock is set after a report went out without one: still that day's.
    DUE(USAGE_NONE, w.sent_at = MIDNIGHT - 5 * D, w.sent_uptime_s = H, w.uptime_s = 3 * H);
    DUE(USAGE_DAILY, w.sent_at = MIDNIGHT - 5 * D, w.sent_uptime_s = H, w.uptime_s = 11 * H);
}

static void test_day(void)
{
    CHECK_INT(usage_day(MIDNIGHT, 5) - usage_day(MIDNIGHT - 1, 5), 1);
    CHECK_INT(usage_day(MIDNIGHT, 0), usage_day(MIDNIGHT + D - 1, 9 * D));
    // Failures counted before the clock was set don't carry over.
    CHECK_INT(usage_day(0, 0), -1);
    CHECK_INT(usage_day(0, D - 1), -1);
    CHECK_INT(usage_day(0, D), -2);
}

static void test_result(void)
{
    CHECK_INT(usage_result(204), USAGE_SENT);
    CHECK_INT(usage_result(200), USAGE_SENT);
    CHECK_INT(usage_result(400), USAGE_REFUSED);
    CHECK_INT(usage_result(403), USAGE_REFUSED);
    CHECK_INT(usage_result(404), USAGE_REFUSED);
    CHECK_INT(usage_result(429), USAGE_FAILED);
    CHECK_INT(usage_result(0), USAGE_FAILED);
    CHECK_INT(usage_result(302), USAGE_FAILED);
    CHECK_INT(usage_result(503), USAGE_FAILED);
}

static void test_host(void)
{
    char h[64];
    usage_host("https://kazebridge32.ctsite.cc/usage/v1", h, sizeof(h));
    CHECK_STR(h, "kazebridge32.ctsite.cc");
    usage_host("http://192.0.2.1:8080/usage/v1", h, sizeof(h));
    CHECK_STR(h, "192.0.2.1");
    usage_host("", h, sizeof(h));
    CHECK_STR(h, "");

    // A yes is for one host.
    const char *ours = "https://kazebridge32.ctsite.cc/usage/v1";
    CHECK(usage_covers("kazebridge32.ctsite.cc", ours));
    CHECK(usage_covers("KazeBridge32.ctsite.cc", ours));
    CHECK(usage_covers("kazebridge32.ctsite.cc", "https://kazebridge32.ctsite.cc:8443/usage/v2"));
    CHECK(!usage_covers("kazebridge32.ctsite.cc", "https://usage.example.net/usage/v1"));
    CHECK(!usage_covers("kazebridge32.ctsite.cc", "https://kazebridge32.ctsite.cc.example.net/usage/v1"));
    CHECK(!usage_covers("kazebridge32.ctsite.cc", "https://kazebridge32.ctsite.c/usage/v1"));
    CHECK(!usage_covers("kazebridge32.ctsite.cc", "https://example.net/kazebridge32.ctsite.cc"));
    CHECK(!usage_covers("kazebridge32.ctsite.cc", ""));
    CHECK(!usage_covers("", ours));
    CHECK(!usage_covers(NULL, ours));
}

int main(void)
{
    test_report();
    test_limits();
    test_version();
    test_id();
    test_due();
    test_day();
    test_result();
    test_host();
    return check_done();
}
