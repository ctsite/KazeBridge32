// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdlib.h>

#include "check.h"
#include "kb_kinds.h"
#include "kb_usage_report.h"

static usage_report_t sample(void)
{
    usage_report_t r = {
        .id = "1804289383.846930886",
        .firmware = "1.0.3",
        .official = true,
        .updated_from = "1.0.2",
        .build = "esp32s3",
        .channel = "stable",
        .edition = "full",
        .platform = "matter",
        .psram = true,
        .paired = true,
        .uptime_s = 17 * 3600 + 3599,
        .restarts = {.n = {[KB_RESTART_PLANNED] = 1, [KB_RESTART_CRASH] = 2},
                     .crash_after_h = 5,
                     .crash_at = {0x4201848e, 0x42018a10, 0x4201b0c4}},
    };
    // In no order, as units are added over time.
    usage_add_unit(&r, "panasonic", kb_kind_name(KB_KIND_DEHUMIDIFIER), "Smart App", "F-Y00XX", true);
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "DSIOT", "FTX00XX", false);
    usage_add_unit(&r, "hitachi", kb_kind_name(KB_KIND_CLIMATE), "AirCloud Home", "RAS-00XX", true);
    usage_add_unit(&r, "panasonic", kb_kind_name(KB_KIND_AIR_PURIFIER), "TaiSEIA", "F-P00X", false);
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "DSIOT", "FTX00XX", false);
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "BRP072C", "", false);
    for (int i = 0; i < 3; i++) {
        usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "DSIOT", "", false);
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
    CHECK_STR(s, "{\"schema\":2,\"report\":\"daily\",\"id\":null,\"firmware\":\"1.0.0\",\"official\":false,\"build\":\"esp32\","
                 "\"channel\":\"beta\",\"edition\":\"reduced\",\"psram\":false,\"platform\":\"none\",\"paired\":false,"
                 "\"mqtt\":false,\"uptime_h\":0,\"restarts\":{\"power\":0,\"planned\":0,\"rollback\":0,\"low_voltage\":0,"
                 "\"crash\":0,\"watchdog\":0,\"other\":0},\"crash_after_h\":null,\"crash_at\":null,\"units\":0,\"groups\":[]}");
    free(s);

    // Nobody can look up the addresses of a build of one's own.
    r = sample();
    r.official = false;
    s = printed(usage_report_json(&r, USAGE_DAILY));
    CHECK(strstr(s, "\"crash_after_h\":5,\"crash_at\":null") != NULL);
    free(s);
    // A place without a crash would have the relay refuse the report.
    r = sample();
    r.restarts.n[KB_RESTART_CRASH] = 0;
    s = printed(usage_report_json(&r, USAGE_DAILY));
    CHECK(strstr(s, "\"crash_after_h\":null,\"crash_at\":null") != NULL);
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
                        .platform = "homekit",
                        .official = true,
                        .uptime_s = INT64_MAX,
                        .restarts = {.crash_after_h = KB_CRASH_AFTER_UNKNOWN - 1}};
    for (int i = 0; i < KB_RESTART_CAUSES; i++) {
        r.restarts.n[i] = UINT16_MAX;
    }
    for (int i = 0; i < KB_CRASH_AT; i++) {
        r.restarts.crash_at[i] = UINT32_MAX;
    }
    for (int i = 0; i < USAGE_GROUPS_MAX + 6; i++) {
        char brand[16];
        snprintf(brand, sizeof(brand), "abcdefghijklm%02d", i);
        usage_add_unit(&r, brand, kb_kind_name(KB_KIND_AIR_PURIFIER), "ABCDEFGHIJKLMNO", "", true);
    }
    CHECK_INT(r.n_groups, USAGE_GROUPS_MAX);
    // The longest there can be: as many models as fit.
    for (int i = 0; i < USAGE_GROUPS_MAX; i++) {
        memset(r.groups[i].model, 'X', USAGE_MODEL_LEN - 1);
    }
    cJSON *o = usage_report_json(&r, USAGE_UPDATE);
    CHECK_INT(cJSON_GetArraySize(cJSON_GetObjectItem(o, "groups")), USAGE_GROUPS_MAX);
    CHECK_INT(cJSON_GetObjectItem(o, "units")->valueint, USAGE_GROUPS_MAX);
    CHECK_INT(cJSON_GetObjectItem(o, "uptime_h")->valueint, USAGE_HOURS_MAX);
    CHECK_INT(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "restarts"), "crash")->valueint, USAGE_RESTARTS_MAX);
    char *s = printed(o);
    CHECK(strlen(s) < USAGE_BODY_MAX);
    free(s);
}

// More models than there is room for: every unit still counts.
static void test_many_models(void)
{
    usage_report_t r = {.id = "1.1", .firmware = "1.0.3", .build = "esp32s3", .channel = "stable", .edition = "full"};
    usage_add_unit(&r, "dyson", kb_kind_name(KB_KIND_AIR_PURIFIER), "Dyson", "TP00", false);
    for (int i = 0; i < 64; i++) {
        char model[USAGE_MODEL_LEN];
        snprintf(model, sizeof(model), "X%02d", i);
        usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), i % 2 ? "DSIOT" : "BRP069", model, i % 4 == 0);
        CHECK_INT(r.no_models, i + 2 > USAGE_GROUPS_MAX);
    }
    char *s = printed(usage_report_json(&r, USAGE_DAILY));
    CHECK(strstr(s, "\"units\":65,\"groups\":["
                    "{\"brand\":\"daikin\",\"kind\":\"climate\",\"protocol\":\"BRP069\",\"model\":null,\"units\":32,\"cloud_units\":16},"
                    "{\"brand\":\"daikin\",\"kind\":\"climate\",\"protocol\":\"DSIOT\",\"model\":null,\"units\":32,\"cloud_units\":0},"
                    "{\"brand\":\"dyson\",\"kind\":\"air_purifier\",\"protocol\":\"Dyson\",\"model\":null,\"units\":1,\"cloud_units\":0}]}") != NULL);
    free(s);

    // A protocol's name that is none, as a changed backup could hold.
    r = (usage_report_t){.id = "1.1", .firmware = "1.0.3", .build = "esp32s3", .channel = "stable", .edition = "full"};
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "\xE5\xAE\xA2\xE5\xBB\xB3", "", false);
    usage_add_unit(&r, "daikin", kb_kind_name(KB_KIND_CLIMATE), "", "", false);
    CHECK_INT(r.n_groups, 1);
    CHECK_STR(r.groups[0].protocol, "");
}

// The relay's tests read the same list: what is told here, it takes.
static void test_models(void)
{
    char *text = check_read_file("fixtures/usage/models.json", NULL);
    cJSON *list = cJSON_Parse(text), *c;
    CHECK(cJSON_GetArraySize(list) > 20);
    cJSON_ArrayForEach(c, list)
    {
        const cJSON *serial = cJSON_GetObjectItem(c, "serial"), *id = cJSON_GetObjectItem(c, "id");
        const char *told = cJSON_GetStringValue(cJSON_GetObjectItem(c, "told"));
        char out[USAGE_MODEL_LEN];
        const bool is = usage_model(cJSON_GetObjectItem(c, "given")->valuestring, serial ? serial->valuestring : "",
                                    id ? id->valuestring : "daikin:001122aabbcc", out);
        CHECK_STR(out, told ? told : "");
        CHECK_INT(is, told != NULL);
    }
    cJSON_Delete(list);
    free(text);
}

static void test_answer(void)
{
    char yes[USAGE_ANSWER_LEN], no[USAGE_ANSWER_LEN];
    usage_answer("2147483647.2147483647", yes);
    usage_answer("", no);
    CHECK(usage_answered(yes, "2147483647.2147483647"));
    CHECK(usage_answered(no, ""));
    // Another number: an older version, which leaves this note alone, was
    // told no and yes again since.
    CHECK(!usage_answered(yes, "1.1"));
    CHECK(!usage_answered(yes, ""));
    CHECK(!usage_answered(no, "1.1"));
    // Nothing noted, or an earlier question.
    CHECK(!usage_answered("", ""));
    CHECK(!usage_answered("1 1.1", "1.1"));
    CHECK(!usage_answered("1 ", ""));
}

static const uint32_t WHERE[KB_CRASH_AT] = {0x42000100, 0x42000200};

#define COUNT(want_cause, img, reason, ran)                                              \
    do {                                                                                 \
        const uint16_t was = r.image == (img) ? r.n[want_cause] : 0;                     \
        kb_restarts_count(&r, img, reason, ran, WHERE);                                    \
        CHECK_INT(r.n[want_cause], was + 1);                                             \
    } while (0)

static int restarts_in(const kb_restarts_t *r)
{
    int sum = 0;
    for (int i = 0; i < KB_RESTART_CAUSES; i++) {
        sum += r->n[i];
    }
    return sum;
}

static void test_restarts(void)
{
    kb_restarts_t r = {0};
    // Every reason kb_sys_restart_reason() and the pages may give.
    COUNT(KB_RESTART_POWER, 7, "power_on", -1);
    COUNT(KB_RESTART_POWER, 7, "reset_button", -1);
    COUNT(KB_RESTART_PLANNED, 7, "restart", -1);
    COUNT(KB_RESTART_PLANNED, 7, "update", -1);
    COUNT(KB_RESTART_PLANNED, 7, "platform_switch", -1);
    COUNT(KB_RESTART_PLANNED, 7, "restore", -1);
    COUNT(KB_RESTART_ROLLBACK, 7, "rollback", -1);
    COUNT(KB_RESTART_LOW_VOLTAGE, 7, "brownout", -1);
    COUNT(KB_RESTART_OTHER, 7, "unknown", -1);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN);
    CHECK_INT(r.crash_at[0], 0);
    COUNT(KB_RESTART_CRASH, 7, "crash", 3599);
    CHECK_INT(r.crash_after_h, 0);
    CHECK_INT(r.crash_at[1], 0x42000200);
    // The last crash counts, and nothing is known about this one.
    kb_restarts_count(&r, 7, "crash", -1, NULL);
    CHECK_INT(r.crash_at[0], 0);
    r.n[KB_RESTART_CRASH]--;
    COUNT(KB_RESTART_WATCHDOG, 7, "watchdog", 50 * 3600);
    CHECK_INT(r.crash_after_h, 50);
    COUNT(KB_RESTART_CRASH, 7, "crash", -1);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN);
    COUNT(KB_RESTART_CRASH, 7, "crash", INT64_MAX);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN - 1);
    CHECK_INT(restarts_in(&r), 13);

    // Another version doesn't answer for the crashes of the one before.
    COUNT(KB_RESTART_PLANNED, 8, "update", -1);
    CHECK_INT(restarts_in(&r), 1);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN);
    CHECK_INT(r.crash_at[0], 0);
    // It crashed during its self-test, and the bootloader went back.
    COUNT(KB_RESTART_ROLLBACK, 7, "crash", 20);
    CHECK_INT(restarts_in(&r), 1);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN);
    CHECK_INT(r.crash_at[0], 0);
    // Nothing was counted before the first start: its crash is its own.
    kb_restarts_t first = {0};
    kb_restarts_count(&first, 7, "crash", 4, WHERE);
    CHECK_INT(first.n[KB_RESTART_CRASH], 1);

    r.n[KB_RESTART_POWER] = UINT16_MAX;
    kb_restarts_count(&r, 7, "power_on", -1, NULL);
    CHECK_INT(r.n[KB_RESTART_POWER], UINT16_MAX);
    // Told: the hours of a crash go with it, or the relay refuses the next report.
    kb_restarts_count(&r, 7, "crash", 5 * 3600, WHERE);
    CHECK_INT(r.crash_after_h, 5);
    kb_restarts_clear(&r);
    CHECK_INT(restarts_in(&r), 0);
    CHECK_INT(r.crash_after_h, KB_CRASH_AFTER_UNKNOWN);
    CHECK_INT(r.crash_at[0], 0);
    CHECK_INT(r.image, 7);
}

static bool code(uint32_t a)
{
    return a >= 0x42000000 && a < 0x42200000;
}

static void check_where(const uint32_t *trace, int n, uint32_t pc, const char *why, uint32_t first, uint32_t second)
{
    uint32_t at[KB_CRASH_AT + 1];
    memset(at, 0xff, sizeof(at));
    kb_crash_where(at, trace, n, pc, why, code);
    CHECK_INT(at[0], first);
    CHECK_INT(at[1], second);
    CHECK_INT(at[KB_CRASH_AT], UINT32_MAX);
}

static void test_where(void)
{
    static const uint32_t good[12] = {0x42000001, 0x42000002, 0x42000003, 0x42000004, 0x42000005, 0x42000006,
                                      0x42000007, 0x42000008, 0x42000009, 0x4200000a, 0x4200000b, 0x4200000c};
    check_where(good, 12, 0x42000001, "LoadProhibited", 0x42000001, 0x42000002);
    // A damaged stack: text from it isn't taken, nor what lies behind it.
    static const uint32_t text[4] = {0x42000001, 0x73736170, 0x42000003};
    check_where(text, 4, 0x42000001, "LoadProhibited", 0x42000001, 0);
    // A jump to nowhere: who jumped is what counts.
    static const uint32_t nowhere[4] = {0xfffffffd, 0x42000002, 0x42000003};
    check_where(nowhere, 4, 0, "InstrFetchProhibited", 0x42000002, 0x42000003);
    // No trace, as on the ESP32-C6.
    static const uint32_t none[12] = {0};
    check_where(none, 12, 0x42000009, "Load access fault", 0x42000009, 0);
    check_where(none, 12, 0x42000009, "abort() was called at PC 0x42000005 on core 0", 0x42000005, 0x42000009);
    check_where(none, 12, 0x73736170, "abort() was called at PC 0x73736170 on core 0", 0, 0);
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
    test_many_models();
    test_models();
    test_answer();
    test_restarts();
    test_where();
    test_version();
    test_id();
    test_due();
    test_day();
    test_result();
    test_host();
    return check_done();
}
