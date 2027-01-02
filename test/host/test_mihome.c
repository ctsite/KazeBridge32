// SPDX-License-Identifier: GPL-3.0-or-later
//
// Xiaomi Home: packets, signed requests, the sign-in's answers, the device
// list as it arrives, and specifications. The expected bytes were computed
// apart from this code, from the published description of both protocols.

#include <stdlib.h>

#include "check.h"
#include "kb_crypto.h"
#include "xm_proto.h"
#include "xm_spec.h"

static void hex(const uint8_t *p, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + 2 * i, "%02x", p[i]);
    }
}

static size_t unhex(const char *s, uint8_t *out)
{
    size_t n = strlen(s) / 2;
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        sscanf(s + 2 * i, "%2x", &v);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void test_digests(void)
{
    uint8_t d[32];
    char s[65];
    CHECK(kb_sha1("abc", 3, d));
    hex(d, KB_SHA1_LEN, s);
    CHECK_STR(s, "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(kb_sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, d));
    hex(d, KB_SHA1_LEN, s);
    CHECK_STR(s, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(kb_md5("message digest", 14, d));
    hex(d, 16, s);
    CHECK_STR(s, "f96b697d7cb7938d525a2f31aaf161d0");
    CHECK(kb_md5("12345678901234567890123456789012345678901234567890123456789012345678901234567890", 80, d));
    hex(d, 16, s);
    CHECK_STR(s, "57edf4a22be3c955ac49da2e2107b67a");
}

static void test_lan(void)
{
    static const char PKT[] = "213100500000000001020304000012344e92e5963ba4cc7ef33a5d8eff40ff5dbedc0de9abdc9c7508570a7cec0b5d89"
                              "624acff3efb798bcb51e33c77f5ee31e60fa620c2d4c6645565c02a940fd41c8";
    static const char JSON[] = "{\"id\":1,\"method\":\"get_properties\",\"params\":[]}";
    uint8_t token[XM_TOKEN_LEN], pkt[200], want[200];
    char s[300];
    CHECK(xm_token_parse("101112131415161718191A1b1c1d1e1f", token));
    CHECK(!xm_token_parse("101112131415161718191a1b1c1d1e", token));
    CHECK(!xm_token_parse("101112131415161718191a1b1c1d1e1g", token));
    CHECK(!xm_token_parse(NULL, token));

    xm_lan_head_t head = {0, 0x01020304, 0x1234}, got;
    size_t n = xm_lan_seal(token, &head, JSON, pkt, sizeof(pkt));
    hex(pkt, n, s);
    CHECK_STR(s, PKT);
    CHECK_INT(xm_lan_seal(token, &head, JSON, pkt, 79), 0);
    n = unhex(PKT, want);
    CHECK(xm_lan_head(want, n, &got));
    CHECK_INT(got.did, 0x01020304);
    CHECK_INT(got.stamp, 0x1234);
    char *j = xm_lan_open(token, want, n);
    CHECK_STR(j, JSON);
    free(j);

    // Another token, a changed byte, a cut packet, and no packet at all.
    token[3] ^= 1;
    CHECK(!xm_lan_open(token, want, n));
    token[3] ^= 1;
    want[40] ^= 1;
    CHECK(!xm_lan_open(token, want, n));
    want[40] ^= 1;
    CHECK(!xm_lan_open(token, want, n - 16));
    CHECK(!xm_lan_open(token, want, 10));
    CHECK(!xm_lan_open(token, want, 0));

    xm_lan_hello(pkt);
    hex(pkt, XM_LAN_HEAD, s);
    CHECK_STR(s, "21310020ffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
    CHECK(xm_lan_head(pkt, XM_LAN_HEAD, &got));
    CHECK(!xm_lan_open(token, pkt, XM_LAN_HEAD));       // a head alone holds no answer
}

static void test_account(void)
{
    xm_link_t l;
    CHECK(xm_link_parse("&&&START&&&{\"loginUrl\":\"https://a.example/login?ticket=x\",\"qr\":\"https://a.example/qr\","
                        "\"lp\":\"https://b.example/lp/s?k=1\",\"timeout\":300,\"code\":0}", &l));
    CHECK_STR(l.page, "https://a.example/login?ticket=x");
    CHECK_STR(l.poll, "https://b.example/lp/s?k=1");
    CHECK_INT(l.valid_s, 300);
    xm_link_free(&l);
    CHECK(!xm_link_parse("&&&START&&&{\"loginUrl\":\"javascript:alert(1)\",\"lp\":\"https://b.example/\"}", &l));
    CHECK(!xm_link_parse("<html>", &l));
    CHECK(!l.page && !l.poll);

    xm_login_t in;
    int code;
    CHECK(xm_login_parse("&&&START&&&{\"psecurity\":\"p\",\"nonce\":1,\"ssecurity\":\"c2VjcmV0\",\"passToken\":\"V1:abc\","
                         "\"userId\":6012345678,\"cUserId\":\"c\",\"location\":\"https://sts.example/sts?d=1\",\"code\":0}",
                         &in, &code));
    CHECK_INT(code, 0);
    CHECK_STR(in.user, "6012345678");
    CHECK_STR(in.pass_token, "V1:abc");
    CHECK_STR(in.security, "c2VjcmV0");
    CHECK_STR(in.location, "https://sts.example/sts?d=1");
    CHECK_STR(in.c_user, "c");
    xm_login_free(&in);
    // The key may come with a later answer's head.
    CHECK(xm_login_parse("&&&START&&&{\"code\":0,\"userId\":9007199254740993,\"location\":\"https://a.example/\"}", &in, &code));
    CHECK(!in.security && !in.user);     // and a number JSON can't hold is nobody's
    xm_login_free(&in);
    char *s = xm_pragma_security("{\"nonce\":1,\"ssecurity\":\"bmV3ZXI=\"}");
    CHECK_STR(s, "bmV3ZXI=");
    free(s);
    CHECK(!xm_pragma_security("no json"));
    // Where a redirection leads.
    static const char *const JOIN[][3] = {{"https://a.example/x/y?z=1", "https://b.example/q", "https://b.example/q"},
                                          {"https://a.example/x/y?z=1", "/sts?d=2", "https://a.example/sts?d=2"},
                                          {"https://a.example?z=1", "/sts", "https://a.example/sts"},
                                          {"https://a.example/x", "http://a.example/", NULL},
                                          {"https://a.example/x", "//b.example/", NULL},
                                          {"https://a.example/x", "sts", NULL}};
    for (size_t i = 0; i < sizeof(JOIN) / sizeof(JOIN[0]); i++) {
        s = xm_url_join(JOIN[i][0], JOIN[i][1]);
        CHECK(JOIN[i][2] ? s && !strcmp(s, JOIN[i][2]) : !s);
        free(s);
    }
    static const char *const SKIP[][2] = {
        {"https://a.example/c?x=1&skipUrl=https%3A%2F%2Fb.example%2Fsts%3Fd%3D2%26e%3D3&y=2", "https://b.example/sts?d=2&e=3"},
        {"https://a.example/c?skipUrl=%2Fsts%3Fd%3D2", "https://a.example/sts?d=2"},
        {"https://a.example/c?skipUrl=http%3A%2F%2Fb.example", NULL},
        {"https://a.example/c?skipUrl=%2", NULL},
        {"https://a.example/c?noskipUrl=%2Fsts", NULL},
        {"https://a.example/skipUrl=1", NULL}};
    for (size_t i = 0; i < sizeof(SKIP) / sizeof(SKIP[0]); i++) {
        s = xm_url_skip(SKIP[i][0]);
        CHECK(SKIP[i][1] ? s && !strcmp(s, SKIP[i][1]) : !s);
        free(s);
    }
    // A renewal the service no longer grants leads to the sign-in page.
    CHECK(!xm_login_parse("&&&START&&&{\"code\":70016,\"location\":\"https://a.example/fe/login\",\"userId\":\"6\"}", &in,
                          &code));
    CHECK_INT(code, 70016);
    CHECK(!in.user && !in.location);
    CHECK(!xm_login_parse("&&&START&&&{\"code\":0,\"ssecurity\":\"\",\"location\":\"http://a.example/\"}", &in, &code));
    CHECK(!xm_login_parse(NULL, &in, &code));
    CHECK_INT(code, -1);

    char *c = xm_cookie("serviceToken=ab/c+d==; Path=/; HttpOnly", "serviceToken");
    CHECK_STR(c, "ab/c+d==");
    free(c);
    c = xm_cookie(" serviceToken=\"q\"", "serviceToken");
    CHECK_STR(c, "q");
    free(c);
    CHECK(!xm_cookie("serviceToken=EXPIRED; Path=/", "serviceToken"));
    CHECK(!xm_cookie("serviceToken=; Path=/", "serviceToken"));
    CHECK(!xm_cookie("yetAnotherServiceToken=x", "serviceToken"));

    char base[64], list[sizeof(XM_REGIONS)];
    CHECK(xm_region_base("TW", base, sizeof(base)));
    CHECK_STR(base, "https://tw.api.io.mi.com/app");
    CHECK(xm_region_base("CN", base, sizeof(base)));
    CHECK_STR(base, "https://api.io.mi.com/app");
    CHECK(!xm_region_base("XX", base, sizeof(base)));
    CHECK(!xm_region_base(NULL, base, sizeof(base)));
    strcpy(list, XM_REGIONS);
    for (char *r = strtok(list, ","); r; r = strtok(NULL, ",")) {
        CHECK(xm_region_server(r) != NULL);
    }
}

typedef struct {
    int n;
    char dids[64];
} seen_t;

static void on_item(const cJSON *item, void *ctx)
{
    seen_t *s = ctx;
    s->n++;
    strcat(s->dids, cJSON_GetStringValue(cJSON_GetObjectItem(item, "did")));
}

static cJSON *receive(const uint8_t *key, const char *text, size_t step, size_t max, const char *list, seen_t *seen, int *skipped)
{
    memset(seen, 0, sizeof(*seen));
    xm_rx_t *rx = xm_rx_new(key, list, max, on_item, seen);
    for (size_t i = 0, n = strlen(text); i < n; i += step) {
        xm_rx_feed(rx, text + i, n - i < step ? n - i : step);
    }
    return xm_rx_end(rx, skipped);
}

static void test_cloud(void)
{
    static const char ANSWER[] =
        "zomG8WARhr0ydJ6bzNuRf3pFeCj6VWBTYkQ69Wx2yx6tHB4NVgrrtPPtr8aaZHlPqE6GwjamA+458dXB9/iO2xZTKiYkahv5rp/l43yg5uibp5Na"
        "be46gWTI7TK3uw9tjOEVpvvW0JVo7+dy9ehaVje6wxgRf2LJZ2ReOuc1lV1D8NUwQunvXkhrn0YM+0nUtZUcYj+f";
    uint8_t key[XM_KEY_LEN];
    char s[65], why[80];
    char *body = xm_cloud_body("/home/device_list", "{\"limit\":200}", "AAECAwQFBgcICQoLDA0ODw==",
                               (const uint8_t[]){1, 2, 3, 4, 5, 6, 7, 8}, 30000000, key);
    CHECK_STR(body, "data=zomJ92kd0KU4aozG1A%3D%3D&rc4_hash__=2e6r20cTnfZ1MNeUhtmOSmh1PFCZfnkYfwwFrQ%3D%3D"
                    "&signature=%2B%2FkoAUPpaVYmwCetOLccATe0yqE%3D&ssecurity=AAECAwQFBgcICQoLDA0ODw%3D%3D"
                    "&_nonce=AQIDBAUGBwgBycOA");
    free(body);
    hex(key, sizeof(key), s);
    CHECK_STR(s, "2cdc9875c0ac72be5b786522ac0155c44028eda88b1d83b1948ef90e8c4a0661");
    uint8_t k2[XM_KEY_LEN];
    CHECK(!xm_cloud_body("/x", "{}", "not base64!", (const uint8_t[8]){0}, 1, k2));

    // Whole, in pieces, and one character at a time.
    for (size_t step = 1; step < 300; step = step * 3 + 1) {
        seen_t seen;
        int skipped;
        cJSON *o = receive(key, ANSWER, step, 4096, "list", &seen, &skipped);
        CHECK_INT(seen.n, 2);
        CHECK_STR(seen.dids, "12");
        CHECK_INT(skipped, 0);
        CHECK_INT(xm_verdict(o, why, sizeof(why)), XM_OK);
        const cJSON *r = cJSON_GetObjectItem(o, "result");
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(r, "max_did")), "2");
        CHECK_INT(cJSON_GetArraySize(cJSON_GetObjectItem(r, "list")), 0);
        cJSON_Delete(o);
    }
    // Nothing cut out: it has to fit.
    seen_t seen;
    cJSON *o = receive(key, ANSWER, 50, 4096, NULL, &seen, NULL);
    CHECK_INT(cJSON_GetArraySize(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "result"), "list")), 2);
    cJSON_Delete(o);
    CHECK(!receive(key, ANSWER, 50, 60, NULL, &seen, NULL));
    // An element too long to keep is left out, and the next one is read.
    char *big = malloc(9100);
    int at = sprintf(big, "{\"result\":{\"list\":[{\"did\":\"1\",\"x\":\"");
    memset(big + at, 'x', 9000);
    strcpy(big + at + 9000, "\"},{\"did\":\"2\"}]}}");
    int skipped;
    o = receive(key, big, 512, 4096, "list", &seen, &skipped);
    CHECK(o != NULL);
    CHECK_INT(skipped, 1);
    CHECK_STR(seen.dids, "2");
    cJSON_Delete(o);
    free(big);

    // Errors come as they are.
    o = receive(key, "{\"code\":0,\"message\":\"auth error\"}", 7, 4096, "list", &seen, NULL);
    CHECK_INT(xm_verdict(o, why, sizeof(why)), XM_SESSION_OVER);
    cJSON_Delete(o);
    o = receive(key, "{\"code\":3,\"message\":\"auth err\"}", 7, 4096, NULL, &seen, NULL);
    CHECK_INT(xm_verdict(o, why, sizeof(why)), XM_SESSION_OVER);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"code\":-10030,\"message\":\"\"}");
    CHECK_INT(xm_verdict(o, why, sizeof(why)), XM_SESSION_OVER);
    cJSON_Delete(o);
    o = receive(key, " {\"code\":-8,\"message\":\"data type not valid\"}", 7, 4096, NULL, &seen, NULL);
    CHECK_INT(xm_verdict(o, why, sizeof(why)), XM_REFUSED);
    CHECK_STR(why, "code -8, data type not valid");
    cJSON_Delete(o);
    CHECK_INT(xm_verdict(NULL, why, sizeof(why)), XM_REFUSED);
    CHECK(!receive(key, "<html>502</html>", 5, 4096, NULL, &seen, NULL));
}

static void test_device(void)
{
    xm_device_t d;
    cJSON *o = cJSON_Parse("{\"did\":\"500000001\",\"token\":\"000102030405060708090a0b0c0d0e0f\",\"name\":\"Living room\","
                           "\"localip\":\"192.0.2.7\",\"mac\":\"02:00:00:AA:BB:CC\",\"model\":\"example.airc.a1\",\"isOnline\":true,"
                           "\"spec_type\":\"urn:miot-spec-v2:device:air-conditioner:0000A004:example-a1:1\","
                           "\"extra\":{\"fw_version\":\"1.2.3\"}}");
    CHECK(xm_device_parse(o, &d));
    CHECK_STR(d.did, "500000001");
    CHECK_STR(d.ip, "192.0.2.7");
    CHECK_STR(d.mac, "02:00:00:aa:bb:cc");
    CHECK_STR(d.firmware, "1.2.3");
    CHECK_STR(d.token, "000102030405060708090a0b0c0d0e0f");
    CHECK(d.online);
    CHECK_INT(xm_kind_of(d.urn, d.model), KB_KIND_CLIMATE);
    cJSON_Delete(o);
    // No token, a number for an id, and a name cut between characters.
    o = cJSON_Parse("{\"did\":77,\"token\":\"\",\"name\":\"客廳客廳客廳客廳客廳客廳客廳客廳客廳客廳客廳客廳\",\"model\":\"example.light.a1\"}");
    CHECK(xm_device_parse(o, &d));
    CHECK_STR(d.did, "77");
    CHECK_STR(d.token, "");
    CHECK(d.online);                     // it says so when one isn't
    CHECK_INT(strlen(d.name), 63);
    CHECK_INT(xm_kind_of(d.urn, d.model), KB_KIND_UNKNOWN);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"did\":\"5\",\"isOnline\":false}");
    CHECK(xm_device_parse(o, &d) && !d.online);
    cJSON_Delete(o);
    o = cJSON_Parse("{\"name\":\"x\"}");
    CHECK(!xm_device_parse(o, &d));
    cJSON_Delete(o);

    // The types the bridge lists, and some it doesn't.
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:dehumidifier:0000A02D:a:1", NULL), KB_KIND_DEHUMIDIFIER);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:ceiling-fan:0000A000:a:1", NULL), KB_KIND_FAN);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:air-fresh:0000A000:a:1", NULL), KB_KIND_VENTILATOR);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:bath-heater:0000A028:a:1", NULL), KB_KIND_CLIMATE);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:foot-bath:0000A000:a:1", NULL), KB_KIND_UNKNOWN);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:light:0000A001:fan:1", "x.fan.y"), KB_KIND_UNKNOWN);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:heater:0000A01A:a:1", NULL), KB_KIND_CLIMATE);
    CHECK_INT(xm_kind_of("urn:miot-spec-v2:device:humidifier:0000A00E:a:1", NULL), KB_KIND_UNKNOWN);
    CHECK_INT(xm_kind_of("", "zhimi.airpurifier.ma2"), KB_KIND_AIR_PURIFIER);
    CHECK_INT(xm_kind_of(NULL, "nonsense"), KB_KIND_UNKNOWN);
}

// ---- Specifications ---------------------------------------------------------------------

static void load(const char *path, xm_profile_t *p)
{
    size_t n;
    char *t = check_read_file(path, &n);
    cJSON *o = cJSON_Parse(t);
    CHECK(xm_spec_parse(o, NULL, p));
    cJSON_Delete(o);
    free(t);
    // As it comes back from the unit document.
    xm_profile_t back;
    int rev;
    o = xm_profile_save(p);
    CHECK(xm_profile_load(o, &back, &rev));
    CHECK_INT(rev, XM_PROFILE_REV);
    cJSON *again = xm_profile_save(&back);
    CHECK(cJSON_Compare(o, again, true));
    cJSON_Delete(o);
    cJSON_Delete(again);
    *p = back;
}

static void take(const xm_profile_t *p, const char *json, xm_values_t *v)
{
    cJSON *o = cJSON_Parse(json);
    CHECK(o != NULL);
    xm_values_take(p, o, v);
    cJSON_Delete(o);
}

static const xm_values_t *s_seen;        // what was read just before the command, or NULL

static char *writes(const xm_profile_t *p, const kb_state_t *now, kb_change_t chg)
{
    static char out[600];
    // The changes below leave it out: the target of the mode it is in.
    chg.setpoint_mode = chg.setpoint_mode ? chg.setpoint_mode : -1;
    cJSON *a = xm_write_params(p, "1", now, &chg, s_seen), *e;
    out[0] = '\0';
    cJSON_ArrayForEach(e, a) {
        char *v = cJSON_PrintUnformatted(cJSON_GetObjectItem(e, "value"));
        sprintf(out + strlen(out), "%s%d.%d=%s", out[0] ? " " : "", cJSON_GetObjectItem(e, "siid")->valueint,
                cJSON_GetObjectItem(e, "piid")->valueint, v);
        free(v);
    }
    cJSON_Delete(a);
    return out;
}

static void test_climate(void)
{
    xm_profile_t p;
    load("fixtures/mihome/air-conditioner.json", &p);
    CHECK_INT(p.kind, KB_KIND_CLIMATE);
    CHECK_INT(p.at[XM_P_BUZZER].siid, 5);
    CHECK_INT(p.at[XM_P_OUTDOOR].piid, 7);

    // Every property is asked for once, in pieces the device can take.
    int next = 0, asked = 0, rounds = 0;
    do {
        cJSON *a = xm_read_params(&p, "1", next, 5, &next);
        CHECK(cJSON_GetArraySize(a) <= 5);
        asked += cJSON_GetArraySize(a);
        rounds++;
        cJSON_Delete(a);
    } while (next && rounds < 10);
    int have = 0;
    for (int i = 0; i < XM_P_COUNT; i++) {
        have += p.at[i].siid != 0;
    }
    CHECK_INT(asked, have);

    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":1,\"code\":0,\"value\":true},{\"siid\":2,\"piid\":2,\"code\":0,\"value\":5},"
             "{\"siid\":2,\"piid\":4,\"code\":0,\"value\":22.5},{\"siid\":3,\"piid\":2,\"code\":0,\"value\":3},"
             "{\"siid\":3,\"piid\":3,\"code\":0,\"value\":true},{\"siid\":4,\"piid\":7,\"code\":0,\"value\":21.4},"
             "{\"siid\":4,\"piid\":9,\"code\":-4004},{\"siid\":12,\"piid\":7,\"code\":0,\"value\":-3.5},"
             "{\"siid\":20,\"piid\":1,\"code\":0,\"value\":12.34},{\"siid\":2,\"piid\":7,\"code\":0,\"value\":true}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK(st.power);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN) |
                              KB_MODE_BIT(KB_MODE_HEAT));
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 22.5);
    CHECK_FLOAT(st.setpoint[KB_MODE_FAN], NAN);
    CHECK_FLOAT(caps.setpoint_min, 16);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK_FLOAT(caps.setpoint_step, 0.5);
    CHECK_INT(st.fan, KB_FAN_L3);
    CHECK_INT(caps.fan_levels, 8);
    CHECK(caps.fan_auto && !caps.fan_quiet);
    CHECK(st.swing_h && !st.swing_v && caps.swing_v && caps.swing_h);
    CHECK_FLOAT(st.room_temp, 21.4);
    CHECK_FLOAT(st.outdoor_temp, -3.5);
    CHECK_FLOAT(st.humidity, NAN);
    CHECK_INT(caps.features, KB_FEAT_ECONO | KB_FEAT_BUZZER | KB_FEAT_LED);
    CHECK_INT(st.features, KB_FEAT_ECONO);
    CHECK_FLOAT(xm_energy_wh(&p, &v), 12340);

    // A mode the bridge has no name for leaves the last one.
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":2,\"code\":0,\"value\":9}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK(st.power);
    CHECK_FLOAT(xm_energy_wh(&p, &v), NAN);

    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN,
                                            .power = true, .mode = KB_MODE_COOL, .setpoint = 24.3f, .fan = KB_FAN_AUTO}),
              "2.1=true 2.2=2 2.4=24.5 3.2=0");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_SETPOINT, .setpoint = 50}), "2.4=31");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_AUTO}), "");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_QUIET}), "");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L4}), "3.2=4");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_SWING_V | KB_CHG_FEATURES, .swing_v = true,
                                            .feature_mask = KB_FEAT_ECONO | KB_FEAT_LED | KB_FEAT_NANOE,
                                            .feature_values = KB_FEAT_LED}),
              "3.4=true 2.7=false 6.1=true");

    // One target for heating and cooling: a home app that moves the one for
    // the other mode changes nothing.
    st.mode = KB_MODE_HEAT;
    kb_change_t cool = {.mask = KB_CHG_SETPOINT, .setpoint = 30, .setpoint_mode = KB_MODE_COOL};
    CHECK_STR(writes(&p, &st, cool), "");
    CHECK_INT(xm_left_out(&p, &st, &cool), KB_CHG_SETPOINT);
    cool.mask |= KB_CHG_MODE;
    cool.mode = KB_MODE_COOL;
    CHECK_STR(writes(&p, &st, cool), "2.2=2 2.4=30");
    CHECK_INT(xm_left_out(&p, &st, &cool), 0);
    CHECK(!xm_mode_missing(&p, &cool));
    cool.mode = KB_MODE_AUTO;
    CHECK(xm_mode_missing(&p, &cool));

    // Each property has to be confirmed by name.
    static const struct {
        const char *answer, *why;
        bool later;
    } ACKS[] = {{"[{\"siid\":2,\"piid\":1,\"code\":0},{\"siid\":2,\"piid\":2,\"code\":0}]", NULL, false},
                {"[{\"siid\":2,\"piid\":2,\"code\":1},{\"siid\":2,\"piid\":1,\"code\":0}]", NULL, true},
                {"[{\"siid\":2,\"piid\":1,\"code\":0},{\"siid\":2,\"piid\":2,\"code\":-4004}]", "code -4004 for property 2.2", false},
                {"[{\"siid\":2,\"piid\":2,\"code\":0}]", "no word about property 2.1", false},
                {"[{\"siid\":2,\"piid\":1,\"code\":0},{\"siid\":2,\"piid\":2}]", "no word about property 2.2", false},
                {"[{\"did\":\"1\",\"code\":0},{\"did\":\"1\",\"code\":0}]", NULL, false},
                {"[{\"did\":\"1\",\"code\":0},{\"did\":\"1\",\"code\":-4005}]", "code -4005 for property 2.2", false},
                {"[{\"did\":\"1\",\"code\":0}]", "no word about property 2.1", false},
                {"[{},{}]", "no word about property 2.1", false},
                {"null", "no word about property 2.1", false}};
    cJSON *sent = cJSON_Parse("[{\"siid\":2,\"piid\":1,\"value\":true},{\"siid\":2,\"piid\":2,\"value\":2}]");
    for (size_t i = 0; i < sizeof(ACKS) / sizeof(ACKS[0]); i++) {
        char why[64] = "";
        bool later;
        cJSON *o = cJSON_Parse(ACKS[i].answer);
        CHECK_INT(xm_write_ok(sent, o, &later, why, sizeof(why)), !ACKS[i].why);
        CHECK_STR(why, ACKS[i].why ? ACKS[i].why : "");
        CHECK(ACKS[i].why || later == ACKS[i].later);
        cJSON_Delete(o);
    }
    cJSON_Delete(sent);
}

static void test_dehumidifier(void)
{
    xm_profile_t p;
    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    load("fixtures/mihome/dehumidifier.json", &p);
    kb_state_init(&st);
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":1,\"code\":0,\"value\":false},{\"siid\":2,\"piid\":2,\"code\":0,\"value\":1},"
             "{\"siid\":2,\"piid\":3,\"code\":0,\"value\":2},{\"siid\":2,\"piid\":5,\"code\":0,\"value\":55},"
             "{\"siid\":3,\"piid\":1,\"code\":0,\"value\":61},{\"siid\":3,\"piid\":2,\"code\":0,\"value\":24}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(p.kind, KB_KIND_DEHUMIDIFIER);
    CHECK(!st.power && st.tank_full);
    CHECK_INT(caps.modes, 3);
    CHECK_STR(caps.mode_names[0], "Smart");
    CHECK_STR(caps.mode_names[2], "Clothes Drying");
    CHECK_INT(st.mode, 2);
    CHECK_FLOAT(st.target_humidity, 55);
    CHECK_INT(caps.target_humidity_min, 30);
    CHECK_INT(caps.target_humidity_max, 70);
    CHECK_FLOAT(st.humidity, 61);
    CHECK_FLOAT(st.room_temp, 24);
    CHECK(!caps.fan_control);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_TARGET_HUMIDITY | KB_CHG_MODE, .target_humidity = 90, .mode = 1}),
              "2.3=1 2.5=70");
}

static void test_fan(void)
{
    xm_profile_t p;
    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    load("fixtures/mihome/fan.json", &p);
    kb_state_init(&st);
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":1,\"code\":0,\"value\":true},{\"siid\":2,\"piid\":2,\"code\":0,\"value\":4},"
             "{\"siid\":2,\"piid\":3,\"code\":0,\"value\":1},{\"siid\":2,\"piid\":4,\"code\":0,\"value\":true}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(p.kind, KB_KIND_FAN);
    CHECK_INT(st.fan, KB_FAN_L4);
    CHECK_STR(caps.mode_names[1], "Natural Wind");
    CHECK_INT(st.mode, 1);
    CHECK(caps.swing_h && !caps.swing_v && st.swing_h);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L2}), "2.2=2");
}

static void test_purifier(void)
{
    xm_profile_t p;
    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    load("fixtures/mihome/air-purifier.json", &p);
    CHECK_INT(p.kind, KB_KIND_AIR_PURIFIER);
    kb_state_init(&st);
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":1,\"code\":0,\"value\":true},{\"siid\":2,\"piid\":4,\"code\":0,\"value\":0},"
             "{\"siid\":2,\"piid\":5,\"code\":0,\"value\":2},{\"siid\":3,\"piid\":4,\"code\":0,\"value\":12}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(caps.modes, 4);
    CHECK_STR(caps.mode_names[3], "Manual");           // the specification's "None"
    CHECK(caps.fan_auto);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK_INT(st.pm25, 12);
    CHECK_INT(st.pm10, -1);
    // A speed counts in the manual mode only, so that goes first.
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L3}), "2.4=3 2.5=3");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_AUTO}), "2.4=0");
    take(&p, "[{\"siid\":2,\"piid\":4,\"code\":0,\"value\":3}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(st.mode, 3);
    CHECK_INT(st.fan, KB_FAN_L2);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L1}), "2.5=1");
}

// One property of one service, in the words some makers use.
static bool parse(const char *type, const char *service, const char *props, xm_profile_t *p)
{
    char t[2000];
    snprintf(t, sizeof(t),
             "{\"type\":\"urn:miot-spec-v2:device:%s:0000A000:x-y:1\",\"services\":[{\"iid\":2,\"type\":"
             "\"urn:miot-spec-v2:service:%s:00007800:x-y:1\",\"properties\":[{\"iid\":1,\"type\":"
             "\"urn:miot-spec-v2:property:on:00000006:x-y:1\",\"format\":\"bool\",\"access\":[\"read\",\"write\"]}%s]}]}",
             type, service, props);
    cJSON *o = cJSON_Parse(t);
    CHECK(o != NULL);
    bool ok = xm_spec_parse(o, NULL, p);
    cJSON_Delete(o);
    return ok;
}

#define PROP(iid, name, format, rest)                                                                              \
    ",{\"iid\":" #iid ",\"type\":\"urn:miot-spec-v2:property:" name ":00000008:x-y:1\",\"format\":\"" format       \
    "\",\"access\":[\"read\",\"write\"]," rest "}"

static void test_bath(void)
{
    xm_profile_t p;
    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    xm_values_init(&v);
    load("fixtures/mihome/bath-heater.json", &p);
    CHECK(p.bath);
    CHECK_INT(p.kind, KB_KIND_CLIMATE);
    CHECK_INT(p.at[XM_P_ON].siid, 0);                  // the light's switch is not the heater's
    // Two sources: "Dry" is a value of its mode, the others have a switch.
    take(&p, "[{\"siid\":3,\"piid\":1,\"code\":0,\"value\":0},{\"siid\":3,\"piid\":2,\"code\":0,\"value\":false},"
             "{\"siid\":3,\"piid\":3,\"code\":0,\"value\":false},{\"siid\":3,\"piid\":4,\"code\":0,\"value\":false},"
             "{\"siid\":3,\"piid\":6,\"code\":0,\"value\":38},{\"siid\":4,\"piid\":3,\"code\":0,\"value\":3},"
             "{\"siid\":10,\"piid\":1,\"code\":0,\"value\":21}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK(caps.bath && caps.cool_air && !caps.no_target);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_FAN);                   // never seen running: On only ventilates
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 38);
    CHECK(isnan(st.setpoint[KB_MODE_COOL]));
    CHECK(isnan(st.setpoint[KB_MODE_DRY]));
    CHECK_FLOAT(st.room_temp, 21);
    CHECK_INT(st.fan, KB_FAN_L2);
    CHECK_FLOAT(caps.setpoint_min, 25);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER, .power = true}), "3.4=true");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE, .power = true, .mode = KB_MODE_HEAT}), "3.3=true");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE, .power = true, .mode = KB_MODE_DRY}), "3.1=1");
    // A mode chosen while it is off starts nothing.
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_HEAT}), "");
    // Heating while it ventilates is heating.
    take(&p, "[{\"siid\":3,\"piid\":3,\"code\":0,\"value\":true},{\"siid\":3,\"piid\":4,\"code\":0,\"value\":true}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_DRY}), "3.3=false 3.1=1");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_COOL}), "3.3=false 3.2=true");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_SETPOINT, .setpoint = 47}), "3.6=45");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L1}), "4.3=1");
    // Both had been running, as just read: both end.
    s_seen = &v;
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_DRY}), "3.3=false 3.4=false 3.1=1");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_FAN}), "3.3=false 3.4=true");
    s_seen = NULL;
    // It doesn't say whether it heats, and nothing else runs: not off.
    xm_values_t part = v;
    part.v[XM_P_HEATING] = NAN;
    part.v[XM_P_VENT] = 0;
    CHECK(!xm_values_enough(&p, &part));
    xm_to_kb(&p, &part, &st, &caps);
    CHECK(st.power);
    part.v[XM_P_VENT] = 1;
    CHECK(xm_values_enough(&p, &part));  // on is enough to know
    // One this device doesn't have at all doesn't count.
    part.v[XM_P_VENT] = 0;
    take(&p, "[{\"siid\":3,\"piid\":3,\"code\":-704040003}]", &part);
    CHECK(xm_values_enough(&p, &part));
    kb_state_t other = st;
    xm_to_kb(&p, &part, &other, &caps);
    CHECK(!other.power);
    xm_values_init(&part);
    CHECK(!xm_values_enough(&p, &part));
    // Off ends everything, whatever runs.
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER}), "3.3=false 3.2=false 3.4=false 3.1=0");
    // Drying, then one with no word for it: on, and the mode stays.
    take(&p, "[{\"siid\":3,\"piid\":3,\"code\":0,\"value\":false},{\"siid\":3,\"piid\":4,\"code\":0,\"value\":false},"
             "{\"siid\":3,\"piid\":1,\"code\":0,\"value\":1}]", &v);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(st.mode, KB_MODE_DRY);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_HEAT}), "3.1=0 3.3=true");
    s_seen = &v;
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_HEAT}), "3.1=0 3.3=true");
    s_seen = NULL;
    v.v[XM_P_MODE] = 4;
    xm_to_kb(&p, &v, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_DRY);

    // Modes alone: several heat, and the plain word is the one to set.
    CHECK(parse("bath-heater", "ptc-bath-heater",
                PROP(2, "mode", "uint8", "\"value-list\":[{\"value\":0,\"description\":\"Idle\"},{\"value\":1,\"description\":\"Weak Warmth\"},"
                                         "{\"value\":2,\"description\":\"Heat\"},{\"value\":3,\"description\":\"Ventilate\"}]"), &p));
    xm_to_kb(&p, &v, &st, &caps);
    CHECK(caps.no_target);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_HEAT) | KB_MODE_BIT(KB_MODE_FAN));
    xm_values_init(&v);
    v.v[XM_P_MODE] = 1;
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_FAN}), "2.2=3");
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER}), "2.2=0");
    st.power = false;
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER, .power = true}), "2.2=2");
    // "Constant temperature" heats too: it isn't what On starts unasked.
    CHECK(parse("bath-heater", "ptc-bath-heater",
                PROP(2, "mode", "uint8", "\"value-list\":[{\"value\":0,\"description\":\"Idle\"},{\"value\":1,\"description\":\"Ventilate\"},"
                                         "{\"value\":2,\"description\":\"Constant Temperature Heating\"}]"), &p));
    CHECK_INT(xm_bath_first(&p), KB_MODE_FAN);
    // A room heater: its modes are left alone, and it heats.
    CHECK(parse("heater", "heater",
                PROP(2, "mode", "uint8", "\"value-list\":[{\"value\":0,\"description\":\"Auto\"},{\"value\":1,\"description\":\"Heat\"}]")
                PROP(3, "target-temperature", "float", "\"value-range\":[18,28,1]"), &p));
    xm_values_init(&v);
    take(&p, "[{\"siid\":2,\"piid\":1,\"code\":0,\"value\":false},{\"siid\":2,\"piid\":3,\"code\":0,\"value\":24}]", &v);
    kb_state_init(&st);
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_HEAT));
    CHECK(!caps.bath && !caps.no_target && !st.power);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 24);
    CHECK_STR(writes(&p, &st, (kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT, .power = true,
                                            .mode = KB_MODE_HEAT, .setpoint = 21}), "2.1=true 2.3=21");
    // Asked to cool, it must not start at all.
    CHECK(xm_mode_missing(&p, &(kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE, .power = true, .mode = KB_MODE_COOL}));
    CHECK(!xm_mode_missing(&p, &(kb_change_t){.mask = KB_CHG_POWER | KB_CHG_MODE, .power = true, .mode = KB_MODE_HEAT}));
    CHECK(!xm_mode_missing(&p, &(kb_change_t){.mask = KB_CHG_POWER, .power = true, .mode = KB_MODE_COOL}));
    cJSON *doc = xm_profile_save(&p);
    xm_profile_t back;
    int rev;
    CHECK(xm_profile_load(doc, &back, &rev));
    CHECK(back.heater);
    cJSON_Delete(doc);
    // Nothing would end these.
    CHECK(!parse("bath-heater", "ptc-bath-heater",
                 PROP(2, "mode", "uint8", "\"value-list\":[{\"value\":1,\"description\":\"Heat\"},{\"value\":2,\"description\":\"Dry\"}]"), &p));
}

static void test_odd_specs(void)
{
    xm_profile_t p;
    // An air conditioner without modes or target isn't one the bridge can show.
    CHECK(!parse("air-conditioner", "air-conditioner", "", &p));
    CHECK(!parse("light", "light", "", &p));
    CHECK(!parse("fan", "light", "", &p));
    CHECK(parse("fan", "fan", "", &p));
    CHECK(parse("ceiling-fan", "fan", "", &p));
    CHECK(!xm_spec_parse(NULL, NULL, &p));
    // Words in Chinese, and a target without a range.
    CHECK(parse("air-conditioner", "thermostat",
                PROP(2, "mode", "uint8", "\"value-list\":[{\"value\":0,\"description\":\"制冷\"},{\"value\":1,\"description\":\"除湿\"},"
                                         "{\"value\":2,\"description\":\"Eco\"}]")
                PROP(3, "target-temperature", "float", "\"unit\":\"celsius\""), &p));
    CHECK_INT(p.n_modes, 2);
    CHECK_INT(p.modes[1].mode, KB_MODE_DRY);
    CHECK_FLOAT(p.t_max, 32);
    // The words rank the speeds, not the values: this one counts downwards.
    CHECK(parse("fan", "fan",
                PROP(2, "fan-level", "uint8", "\"value-list\":[{\"value\":0,\"description\":\"High\"},{\"value\":1,\"description\":\"Medium\"},"
                                              "{\"value\":2,\"description\":\"Low\"},{\"value\":3,\"description\":\"Off\"},"
                                              "{\"value\":4,\"description\":\"Silent\"},{\"value\":5,\"description\":\"Auto\"}]"), &p));
    CHECK_INT(p.n_speeds, 3);
    CHECK_INT(p.speeds[0], 2);
    CHECK_INT(p.speeds[2], 0);
    CHECK_INT(p.fan_quiet, 4);
    CHECK_INT(p.fan_auto, 5);
    // A hundred speeds are offered as ten; one between two shows as the nearer.
    CHECK(parse("fan", "fan", PROP(2, "speed-level", "uint8", "\"value-range\":[0,100,1]"), &p));
    CHECK_INT(p.n_speeds, 10);
    CHECK_INT(p.speeds[9], 100);
    CHECK(p.speeds[0] > 0);
    xm_values_t v;
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    xm_values_init(&v);
    v.v[XM_P_FAN] = 97;
    xm_to_kb(&p, &v, &st, &caps);
    CHECK_INT(st.fan, KB_FAN_L10);
    // A maker's own property never stands for a standard one.
    CHECK(parse("fan", "fan", ",{\"iid\":9,\"type\":\"urn:x-spec:property:fan-level:1:x:1\",\"format\":\"uint8\",\"access\":"
                              "[\"read\",\"write\"],\"value-range\":[1,3,1]}", &p));
    CHECK_INT(p.at[XM_P_FAN].siid, 0);
    // A broken unit document is none.
    int rev;
    cJSON *o = cJSON_Parse("{\"rev\":1,\"kind\":\"fan\",\"at\":{\"on\":[0,1],\"mode\":\"x\"},\"modes\":[1,[2],[3,4]],\"speeds\":{}}");
    CHECK(!xm_profile_load(o, &p, &rev));
    cJSON_Delete(o);
    CHECK(!xm_profile_load(NULL, &p, &rev));
}

int main(void)
{
    test_digests();
    test_lan();
    test_account();
    test_cloud();
    test_device();
    test_climate();
    test_dehumidifier();
    test_fan();
    test_purifier();
    test_bath();
    test_odd_specs();
    return check_done();
}
