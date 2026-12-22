// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the airCloud Go integration's pure parts: sign-in and the
// choice between two clouds, tokens and when a session is over, families
// and units, what a model can do, the mapping to kb_core's climate kind,
// and commands with the repairs after a refusal. The fixtures under
// fixtures/aircloud/ were written by hand, with fake identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "aircloud_proto.h"
#include "cJSON.h"
#include "check.h"
#include "kb_integration.h"

#define ISSUED 1800000000LL             // when fixtures/aircloud/login.json's tokens were issued
#define DAY 86400LL

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/aircloud/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
        exit(1);
    }
    return s;
}

static const char *const GATE = "{\"error\":\"FORBIDDEN\",\"message\":\"Access Denied\"}";
static const char *const UNKNOWN_USER = "{\"errorState\":\"UNKNOWN_USER_OR_PASSWORD\"}";
static const char *const HTML = "<html><body>502 Bad Gateway</body></html>";

// ---- Refusals ------------------------------------------------------------------

static void test_refusals(void)
{
    ag_error_t e;
    ag_error_parse("{\"errorState\":\"SOFT_LOCK\",\"message\":\"user@example.com is locked\"}", &e);
    CHECK(e.json);
    CHECK_STR(e.state, "SOFT_LOCK");
    CHECK_STR(ag_error_text(&e), "SOFT_LOCK");
    // Nothing that may name the account gets out.
    ag_error_parse("{\"stackTrace\":\"no user user@example.com\",\"message\":\"+81 90 1234 5678\"}", &e);
    CHECK_STR(ag_error_text(&e), "");
    // Cut, printable ASCII, whatever the type.
    ag_error_parse("{\"stackTrace\":\"0123456789012345678901234567890123456789012345\",\"type\":7}", &e);
    CHECK_INT(strlen(e.trace), AG_WHY_LEN - 1);
    CHECK_STR(e.type, "");
    ag_error_parse("{\"error\":\"line\\nbreak\"}", &e);
    CHECK_STR(e.error, "line");
    ag_error_parse(HTML, &e);
    CHECK(!e.json);
    ag_error_parse(NULL, &e);
    CHECK_STR(ag_error_text(&e), "");
    ag_error_parse("{\"errorState\":\"NONE\",\"error\":\"Bad Request\"}", &e);
    CHECK_STR(ag_error_text(&e), "Bad Request");

    CHECK(ag_is_gate(403, GATE));
    CHECK(ag_is_gate(403, ""));
    CHECK(ag_is_gate(403, NULL));
    CHECK(ag_is_gate(403, HTML));
    CHECK(ag_is_gate(403, "{\"message\":\"Forbidden\"}"));
    CHECK(!ag_is_gate(403, "{\"errorState\":\"TOKEN_REVOKED\"}"));
    CHECK(!ag_is_gate(403, "{\"error\":\"invalid_grant\"}"));
    CHECK(!ag_is_gate(401, GATE));
}

// ---- Sign-in -------------------------------------------------------------------

static void user_is(const char *typed, ag_user_t kind, const char *sent)
{
    char out[96];
    CHECK_INT(ag_user_read(typed, out, sizeof(out)), kind);
    CHECK_STR(out, sent);
}

static void test_sign_in(void)
{
    user_is("  user@example.com ", AG_USER_EMAIL, "user@example.com");
    user_is("+81 90-1234-5678", AG_USER_PHONE, "+819012345678");
    user_is("0081 (90) 1234.5678", AG_USER_PHONE, "+819012345678");
    user_is("090-1234-5678", AG_USER_NO_COUNTRY, "09012345678");
    user_is("somebody", AG_USER_BAD, "");
    user_is("+81 90x", AG_USER_BAD, "");
    user_is("+8", AG_USER_BAD, "");
    user_is("81+9012345678", AG_USER_BAD, "");
    user_is("", AG_USER_BAD, "");
    user_is(NULL, AG_USER_BAD, "");
    char small[8];
    CHECK_INT(ag_user_read("user@example.com", small, sizeof(small)), AG_USER_BAD);

    // The password goes out as typed, spaces included.
    char *b = ag_login_body(AG_USER_EMAIL, "user@example.com", " p\"a\\ss \xE3\x81\x82 ");
    CHECK_STR(b, "{\"email\":\"user@example.com\",\"password\":\" p\\\"a\\\\ss \xE3\x81\x82 \"}");
    free(b);
    b = ag_login_body(AG_USER_PHONE, "+819012345678", "x");
    CHECK_STR(b, "{\"mobileNumber\":\"+819012345678\",\"password\":\"x\"}");
    free(b);

    CHECK_INT(ag_login_class(200, "{}", true), AG_LOGIN_OK);
    CHECK_INT(ag_login_class(401, UNKNOWN_USER, false), AG_LOGIN_UNKNOWN);
    CHECK_INT(ag_login_class(401, "{\"errorState\":\"UNKNOWN_USER\"}", false), AG_LOGIN_UNKNOWN);
    CHECK_INT(ag_login_class(401, "", false), AG_LOGIN_UNKNOWN);
    CHECK_INT(ag_login_class(400, "{\"error\":\"Bad Request\"}", false), AG_LOGIN_UNKNOWN);
    CHECK_INT(ag_login_class(401, "{\"errorState\":\"USER_NOT_VERIFIED\"}", false), AG_LOGIN_UNVERIFIED);
    CHECK_INT(ag_login_class(423, "{\"errorState\":\"SOFT_LOCK\"}", false), AG_LOGIN_LOCKED);
    CHECK_INT(ag_login_class(423, "", false), AG_LOGIN_LOCKED);
    CHECK_INT(ag_login_class(401, "{\"errorState\":\"HARD_LOCK\"}", false), AG_LOGIN_LOCKED);
    CHECK_INT(ag_login_class(429, "", false), AG_LOGIN_LIMITED);
    CHECK_INT(ag_login_class(403, GATE, false), AG_LOGIN_BLOCKED);
    CHECK_INT(ag_login_class(403, HTML, false), AG_LOGIN_BLOCKED);
    CHECK_INT(ag_login_class(200, HTML, false), AG_LOGIN_UNREACHABLE);
    CHECK_INT(ag_login_class(200, "{\"errorState\":\"NONE\"}", false), AG_LOGIN_UNREACHABLE);
    CHECK_INT(ag_login_class(502, HTML, false), AG_LOGIN_UNREACHABLE);
    CHECK_INT(ag_login_class(404, "", false), AG_LOGIN_UNREACHABLE);
}

static void test_clouds(void)
{
    CHECK_INT(ag_cloud_from_name("global"), AG_CLOUD_GLOBAL);
    CHECK_INT(ag_cloud_from_name(ag_cloud_name(AG_CLOUD_JAPAN)), AG_CLOUD_JAPAN);
    CHECK_INT(ag_cloud_from_name("mars"), -1);
    CHECK_INT(ag_cloud_from_name(NULL), -1);
    CHECK(strcmp(ag_cloud_base(AG_CLOUD_GLOBAL), ag_cloud_base(AG_CLOUD_JAPAN)) != 0);

    // Every pair: the order doesn't matter, and a wrong password is said
    // only when both clouds say so.
    for (int a = AG_LOGIN_OK; a <= AG_LOGIN_UNREACHABLE; a++) {
        for (int b = AG_LOGIN_OK; b <= AG_LOGIN_UNREACHABLE; b++) {
            ag_login_t r = ag_login_choose(a, b);
            CHECK_INT(r, ag_login_choose(b, a));
            CHECK(r == (ag_login_t)a || r == (ag_login_t)b);
            CHECK_INT(r == AG_LOGIN_UNKNOWN, a == AG_LOGIN_UNKNOWN && b == AG_LOGIN_UNKNOWN);
            CHECK_INT(r == AG_LOGIN_OK, a == AG_LOGIN_OK || b == AG_LOGIN_OK);
        }
    }
    CHECK_INT(ag_login_choose(AG_LOGIN_UNREACHABLE, AG_LOGIN_UNKNOWN), AG_LOGIN_UNREACHABLE);
    CHECK_INT(ag_login_choose(AG_LOGIN_UNKNOWN, AG_LOGIN_LOCKED), AG_LOGIN_LOCKED);
    CHECK_INT(ag_login_choose(AG_LOGIN_UNREACHABLE, AG_LOGIN_LOCKED), AG_LOGIN_LOCKED);
    CHECK_INT(ag_login_choose(AG_LOGIN_UNKNOWN, AG_LOGIN_LIMITED), AG_LOGIN_LIMITED);
    CHECK_INT(ag_login_choose(AG_LOGIN_UNVERIFIED, AG_LOGIN_BLOCKED), AG_LOGIN_UNVERIFIED);
}

// ---- Tokens and renewal ----------------------------------------------------------

static ag_tokens_res_t tokens(const char *body)
{
    ag_tokens_t t;
    ag_tokens_res_t r = ag_tokens_parse(body, &t);
    CHECK((r == AG_TOKENS_OK) == (t.access && t.refresh));
    ag_tokens_free(&t);
    CHECK(!t.access && !t.refresh);
    return r;
}

static int64_t life(const char *ms)
{
    char body[128];
    snprintf(body, sizeof(body), "{\"token\":\"a\",\"refreshToken\":\"b\",\"access_token_expires_in\":%s}", ms);
    ag_tokens_t t;
    CHECK_INT(ag_tokens_parse(body, &t), AG_TOKENS_OK);
    int64_t s = t.life_s;
    ag_tokens_free(&t);
    return s;
}

static void test_tokens(void)
{
    char *body = fixture("login.json");
    ag_tokens_t t;
    CHECK_INT(ag_tokens_parse(body, &t), AG_TOKENS_OK);
    CHECK_INT(t.life_s, 14 * DAY);
    CHECK_INT(t.issued, ISSUED);
    CHECK_INT(t.refresh_until, ISSUED + 90 * DAY);
    // Half the access token's life, by the token's own time.
    CHECK_INT(ag_renew_after(&t), 7 * DAY);
    CHECK_INT(ag_renew_at(&t, 0), ISSUED + 7 * DAY);
    CHECK_INT(ag_renew_at(&t, ISSUED + 100), ISSUED + 7 * DAY);
    CHECK_INT(ag_refresh_days(&t, ISSUED), 90);
    CHECK_INT(ag_refresh_days(&t, ISSUED + 80 * DAY), 10);
    CHECK_INT(ag_refresh_days(&t, ISSUED + 91 * DAY), 0);
    CHECK_INT(ag_refresh_days(&t, 0), 90); // without a clock, its whole life
    ag_tokens_free(&t);
    // An answer cut short holds no pair, whatever it starts with.
    body[strlen(body) - 20] = '\0';
    CHECK_INT(tokens(body), AG_TOKENS_NONE);
    free(body);

    // A renewal leaves out the refresh token's lifetime; the token has it.
    body = fixture("renewed.json");
    CHECK_INT(ag_tokens_parse(body, &t), AG_TOKENS_OK);
    CHECK_INT(ag_refresh_days(&t, ISSUED + 7 * DAY), 90);
    CHECK_INT(ag_renew_at(&t, 0), ISSUED + 14 * DAY);
    ag_tokens_free(&t);
    free(body);

    // One of the pair missing, empty, of another type, or unfit for a
    // header: no pair, and the old one stays.
    CHECK_INT(tokens(NULL), AG_TOKENS_NONE);
    CHECK_INT(tokens(""), AG_TOKENS_NONE);
    CHECK_INT(tokens(HTML), AG_TOKENS_NONE);
    CHECK_INT(tokens("[]"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"token\":\"a\"}"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"refreshToken\":\"b\"}"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"token\":\"\",\"refreshToken\":\"b\"}"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"token\":\"a\",\"refreshToken\":null}"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"token\":5,\"refreshToken\":\"b\"}"), AG_TOKENS_NONE);
    CHECK_INT(tokens("{\"token\":\"a\\r\\nX: y\",\"refreshToken\":\"b\"}"), AG_TOKENS_NONE);
    char *big = malloc(AG_TOKEN_MAX + 80);
    int n = sprintf(big, "{\"refreshToken\":\"b\",\"token\":\"");
    memset(big + n, 'a', AG_TOKEN_MAX + 1);
    strcpy(big + n + AG_TOKEN_MAX + 1, "\"}");
    CHECK_INT(tokens(big), AG_TOKENS_TOO_LONG);
    strcpy(big + n + AG_TOKEN_MAX, "\"}");
    CHECK_INT(tokens(big), AG_TOKENS_OK);
    free(big);

    // Tokens that aren't JWTs: the answer's lifetime, in milliseconds, or
    // nothing known. Absurd ones don't count.
    CHECK_INT(life("1209600000"), 14 * DAY);
    CHECK_INT(life("\"1209600000\""), 14 * DAY);
    CHECK_INT(life("0"), 0);
    CHECK_INT(life("-5"), 0);
    CHECK_INT(life("1000"), 0);
    CHECK_INT(life("9e18"), 0);
    CHECK_INT(life("null"), 0);
    CHECK_INT(ag_tokens_parse("{\"token\":\"a.!.c\",\"refreshToken\":\"..\"}", &t), AG_TOKENS_OK);
    CHECK_INT(t.life_s, 0);
    CHECK_INT(ag_renew_after(&t), 0);
    CHECK_INT(ag_renew_at(&t, ISSUED), 0);
    CHECK_INT(ag_refresh_days(&t, ISSUED), -1);
    ag_tokens_free(&t);
    // Neither the token nor the clock says when it was issued.
    CHECK_INT(ag_tokens_parse("{\"token\":\"a\",\"refreshToken\":\"b\",\"access_token_expires_in\":1209600000}", &t),
              AG_TOKENS_OK);
    CHECK_INT(ag_renew_at(&t, 0), 0);
    CHECK_INT(ag_renew_at(&t, ISSUED), ISSUED + 7 * DAY);
    ag_tokens_free(&t);
}

static void test_renewal(void)
{
    CHECK_INT(ag_renew_class(200, "{}", true), AG_RENEW_OK);
    CHECK_INT(ag_renew_class(201, "{}", true), AG_RENEW_OK);
    // Only a clear refusal ends the session.
    CHECK_INT(ag_renew_class(401, UNKNOWN_USER, false), AG_RENEW_OVER);
    CHECK_INT(ag_renew_class(401, "", false), AG_RENEW_OVER);
    CHECK_INT(ag_renew_class(403, "{\"errorState\":\"TOKEN_REVOKED\"}", false), AG_RENEW_OVER);
    CHECK_INT(ag_renew_class(403, GATE, false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(403, HTML, false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(403, "", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(400, "{\"error\":\"Bad Request\"}", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(423, "{\"errorState\":\"SOFT_LOCK\"}", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(429, "", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(500, "", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(502, HTML, false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(200, "{\"token\":\"a\"}", false), AG_RENEW_LATER);
    CHECK_INT(ag_renew_class(0, NULL, false), AG_RENEW_LATER);
    // Less and less often, and never given up.
    CHECK_INT(ag_renew_wait_s(0), 60);
    CHECK_INT(ag_renew_wait_s(1), 60);
    CHECK_INT(ag_renew_wait_s(2), 300);
    CHECK_INT(ag_renew_wait_s(3), 900);
    CHECK_INT(ag_renew_wait_s(4), 3600);
    CHECK_INT(ag_renew_wait_s(1000), 3600);
}

static void test_pace(void)
{
    CHECK_INT(ag_retry_after("120"), 120);
    CHECK_INT(ag_retry_after(" 5 "), 5);
    CHECK_INT(ag_retry_after("99999999999999999999"), 9999999);
    CHECK_INT(ag_retry_after("Tue, 22 Dec 2026 10:00:00 GMT"), -1);
    CHECK_INT(ag_retry_after("-5"), -1);
    CHECK_INT(ag_retry_after(""), -1);
    CHECK_INT(ag_retry_after(NULL), -1);

    ag_pace_t p = {0};
    CHECK_INT(ag_pace_interval(&p, 10), AG_LIST_EVERY_S);
    CHECK_INT(ag_pace_limited(&p, -1, 1000), 300);
    CHECK_INT(ag_pace_interval(&p, 1300), 240);
    CHECK_INT(ag_pace_limited(&p, 5, 1400), 60);
    CHECK_INT(ag_pace_interval(&p, 1460), 300);
    CHECK_INT(ag_pace_limited(&p, 86400, 1500), 1800);
    CHECK_INT(ag_pace_interval(&p, 3300), 300);
    CHECK_INT(ag_pace_limited(&p, 700, 3400), 700);
    // Back to the usual pace an hour after the last pause ended.
    CHECK_INT(ag_pace_interval(&p, 4100 + 3599), 300);
    CHECK_INT(ag_pace_interval(&p, 4100 + 3600), AG_LIST_EVERY_S);
}

// ---- Families and units ------------------------------------------------------------

static void test_families(void)
{
    int64_t ids[4];
    char *body = fixture("families.json");
    CHECK_INT(ag_families_parse(body, ids, 4), 2);
    CHECK_INT(ids[0], 100001);
    CHECK_INT(ids[1], 100002);
    CHECK_INT(ag_families_parse(body, ids, 1), 1);
    free(body);
    CHECK_INT(ag_families_parse("[{\"familyId\":\"5000000001\"}]", ids, 4), 1);
    CHECK_INT(ids[0], 5000000001LL);
    CHECK_INT(ag_families_parse("{\"result\":[]}", ids, 4), 0);
    CHECK_INT(ag_families_parse("{\"result\":null}", ids, 4), 0);
    CHECK_INT(ag_families_parse("{\"result\":[{\"familyId\":null},{\"familyId\":0},{\"familyId\":1.5},7]}", ids, 4), 0);
    CHECK_INT(ag_families_parse("{\"message\":\"\"}", ids, 4), -1);
    CHECK_INT(ag_families_parse("{\"result\":[{\"familyId\":1}", ids, 4), -1);
    CHECK_INT(ag_families_parse(HTML, ids, 4), -1);
    CHECK_INT(ag_families_parse(NULL, ids, 4), -1);
}

// A unit from a one-entry list. `fields` are its JSON members.
static ag_unit_t unit_of(const char *fields)
{
    char body[640];
    snprintf(body, sizeof(body), "[{\"id\":1,\"vendorThingId\":\"JCH-00AABB01\",%s}]", fields);
    ag_unit_t u;
    int total;
    CHECK_INT(ag_units_parse(body, 7, &u, 1, &total), 1);
    return u;
}

static void test_units(void)
{
    ag_unit_t u[8];
    int total;
    char *body = fixture("units.json");
    CHECK_INT(ag_units_parse(body, 100001, u, 8, &total), 3);
    CHECK_INT(total, 3);
    CHECK_STR(u[0].local, "jch-00aabb01");
    CHECK_STR(u[0].thing, "JCH-00AABB01");
    CHECK_INT(u[0].rac_id, 10001);
    CHECK_INT(u[0].family, 100001);
    CHECK_STR(u[0].name, "Unit One");
    CHECK_INT(u[0].kind, AG_KIND_RAC);
    CHECK_INT(u[0].type, 901);
    CHECK_STR(u[0].cloud_id, "");
    CHECK(u[0].online && !u[0].fault && u[0].power == 1);
    CHECK_STR(u[0].mode, "HEATING");
    CHECK_FLOAT(u[0].idu, 21);
    CHECK_FLOAT(u[0].room, 21.5);
    CHECK(!u[1].online && u[1].fault && u[1].power == 0);
    CHECK_FLOAT(u[1].idu, -1.5);
    CHECK_FLOAT(u[1].rel, -1.5);
    CHECK_FLOAT(u[1].room, NAN);
    CHECK_INT(u[1].humidity, -1);
    // Only what a unit can't do without.
    CHECK(u[2].online && !u[2].fault);
    CHECK_INT(u[2].type, -1);
    CHECK_FLOAT(u[2].rel, NAN);
    CHECK_FLOAT(u[2].room, NAN);
    CHECK_INT(u[2].humidity, -1);
    CHECK_STR(u[2].mode, "DRY_COOL");

    // More units than fit are counted; a list cut short is an error, not
    // fewer units.
    CHECK_INT(ag_units_parse(body, 1, u, 2, &total), 2);
    CHECK_INT(total, 3);
    char names[64];
    ag_unit_fields(body, names, sizeof(names));
    CHECK(strstr(names, "userId,serialNumber,model,id,") == names);
    CHECK(strlen(names) < sizeof(names) && !strstr(names, "Unit"));
    body[strlen(body) / 2] = '\0';
    CHECK_INT(ag_units_parse(body, 1, u, 8, &total), -1);
    ag_unit_fields(body, names, sizeof(names));
    CHECK_STR(names, "");
    free(body);

    // The push channel's names, and every kind of device.
    body = fixture("units_push.json");
    CHECK_INT(ag_units_parse(body, 1, u, 8, &total), 7);
    CHECK_INT(u[0].type, 901);
    CHECK_STR(u[0].cloud_id, "901_RAK-00AAA");
    CHECK_STR(ag_model(u[0].cloud_id), "RAK-00AAA");
    CHECK_INT(u[0].kind, AG_KIND_RAC);
    CHECK_INT(u[1].kind, AG_KIND_PAC);
    CHECK_INT(u[2].kind, AG_KIND_YUTAMPO);
    CHECK_INT(u[3].kind, AG_KIND_PAC);
    CHECK_INT(u[4].kind, AG_KIND_YUTAMPO);
    CHECK_INT(u[5].kind, AG_KIND_OTHER);
    // Without the hardware's id it is listed, and can't be added.
    CHECK_STR(u[6].thing, "");
    CHECK_STR(u[6].local, "id-10015");
    free(body);
    CHECK_STR(ag_model("903_"), "");
    CHECK_STR(ag_model("odd"), "");

    CHECK_INT(ag_units_parse("[]", 1, u, 8, &total), 0);
    CHECK_INT(ag_units_parse("{\"result\":null}", 1, u, 8, &total), 0);
    CHECK_INT(ag_units_parse("{}", 1, u, 8, &total), -1);
    CHECK_INT(ag_units_parse(NULL, 1, u, 8, &total), -1);
    CHECK_INT(ag_units_parse("[null,5,{\"id\":1,\"vendorThingId\":\"JCH-1\"},{\"id\":2,\"vendorThingId\":\"jch-1\"}]", 1, u, 8,
                             &total), 1);
    CHECK_INT(u[0].rac_id, 1);

    // Nulls and nonsense where a value belongs.
    u[0] = unit_of("\"name\":null,\"power\":null,\"mode\":7,\"iduTemperature\":\"24.5\",\"roomTemperature\":81,"
                   "\"humidity\":126,\"fanSpeed\":\"lv2\",\"fanSwing\":\"\\\",\\\"x\",\"cloudId\":null,\"online\":null");
    CHECK_STR(u[0].name, "");
    CHECK_INT(u[0].power, -1);
    CHECK_STR(u[0].mode, "");
    CHECK_FLOAT(u[0].idu, 24.5);
    CHECK_FLOAT(u[0].room, NAN);
    CHECK_INT(u[0].humidity, -1);
    CHECK_STR(u[0].fan, "LV2");
    CHECK_STR(u[0].swing, "");
    CHECK(u[0].online);
    u[0] = unit_of("\"roomTemperature\":-51,\"isOnline\":false,\"iduTemperature\":1e30");
    CHECK_FLOAT(u[0].room, NAN);
    CHECK(!u[0].online);
    CHECK_FLOAT(u[0].idu, NAN);
    // A name is cut between characters.
    u[0] = unit_of("\"name\":\"\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2"
                   "\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2"
                   "\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\xE5\xAE\xA2\"");
    CHECK_INT(strlen(u[0].name), 63);

    char id[AG_LOCAL_ID_MAX + 1], id2[AG_LOCAL_ID_MAX + 1];
    ag_local_id("JCH-0a:0B/0c", id);
    CHECK_STR(id, "jch-0a0b0c");
    ag_local_id("", id);
    CHECK_STR(id, "");
    ag_local_id("0123456789012345678901234567890123456789A", id);
    ag_local_id("0123456789012345678901234567890123456789B", id2);
    CHECK_INT(strlen(id), AG_LOCAL_ID_MAX);
    CHECK(strcmp(id, id2) != 0 && !strncmp(id, id2, 30));
    CHECK(strlen(AG_INTEGRATION_ID ":") + AG_LOCAL_ID_MAX < KB_ID_LEN);
}

// ---- Capabilities ------------------------------------------------------------------

static ag_caps_t caps_of(const char *cloud_id)
{
    char *body = fixture("caps.json");
    ag_caps_t c;
    CHECK(ag_caps_parse(body, cloud_id, &c));
    free(body);
    return c;
}

#define FAN_BIT(f) (1u << (f))
#define LV1_5 (FAN_BIT(AG_FAN_LV1) | FAN_BIT(AG_FAN_LV2) | FAN_BIT(AG_FAN_LV3) | FAN_BIT(AG_FAN_LV4) | FAN_BIT(AG_FAN_LV5))

static void test_caps(void)
{
    char *b = ag_caps_body("901_\"x");
    CHECK_STR(b, "[\"901_\\\"x\"]");
    free(b);

    ag_caps_t c = caps_of("901_RAK-00AAA");
    CHECK(c.known && c.swing_v && !c.swing_h);
    CHECK(!c.m[AG_MODE_HEAT].present && c.m[AG_MODE_COOL].present);
    CHECK(c.m[AG_MODE_COOL].temp);
    CHECK_FLOAT(c.m[AG_MODE_COOL].max, 30);
    CHECK_FLOAT(c.m[AG_MODE_COOL].def, 27);
    CHECK_INT(c.m[AG_MODE_COOL].fans, LV1_5 | FAN_BIT(AG_FAN_AUTO));
    CHECK(!c.m[AG_MODE_DRY].temp && !c.m[AG_MODE_DRY].fan);
    CHECK_INT(c.m[AG_MODE_DRY].fans, FAN_BIT(AG_FAN_LV1));
    CHECK_INT(c.m[AG_MODE_DRY].def_fan, AG_FAN_LV1);
    CHECK_INT(c.m[AG_MODE_FAN].fans, LV1_5);
    CHECK_INT(c.m[AG_MODE_FAN].def_fan, AG_FAN_LV3);
    CHECK(!c.m[AG_MODE_AUTO].temp);

    c = caps_of("902_RAK-00BBB");
    CHECK(c.swing_h && c.m[AG_MODE_HEAT].present);
    CHECK(c.m[AG_MODE_AUTO].relative);
    CHECK_FLOAT(c.m[AG_MODE_AUTO].ref, 25);
    CHECK_FLOAT(c.m[AG_MODE_AUTO].min, -3);
    CHECK_FLOAT(c.m[AG_MODE_DRY].step, 1);
    CHECK(c.m[AG_MODE_COOL].hum);
    CHECK_INT(c.m[AG_MODE_COOL].def_hum, 50);

    // Missing keys, limits the wrong way round, no default, one fixed value.
    c = caps_of("903_");
    CHECK(c.m[AG_MODE_COOL].temp && c.m[AG_MODE_COOL].fan && c.m[AG_MODE_COOL].swing && !c.m[AG_MODE_COOL].hum);
    CHECK_FLOAT(c.m[AG_MODE_COOL].min, 16);
    CHECK_FLOAT(c.m[AG_MODE_COOL].max, 32);
    CHECK_FLOAT(c.m[AG_MODE_COOL].def, NAN);
    CHECK_INT(c.m[AG_MODE_COOL].def_fan, AG_FAN_AUTO);
    CHECK_FLOAT(c.m[AG_MODE_AUTO].min, 24);
    CHECK_FLOAT(c.m[AG_MODE_AUTO].max, 24);

    char *body = fixture("caps.json");
    CHECK(!ag_caps_parse(body, "904_EMPTY", &c));
    CHECK(!ag_caps_parse(body, "905_NONE", &c));
    free(body);
    CHECK(!ag_caps_parse("[]", "901_RAK-00AAA", &c));
    CHECK(!ag_caps_parse(HTML, "901_RAK-00AAA", &c));

    // The ids of a family's models, in whatever form.
    char id[AG_CLOUD_ID_LEN];
    CHECK_INT(ag_cloud_id_find("[\"901_RAK-00AAA\",\"902_RAK-00BBB\"]", 902, id), 1);
    CHECK_STR(id, "902_RAK-00BBB");
    CHECK_INT(ag_cloud_id_find("{\"result\":[{\"racId\":1,\"cloudId\":\"903_\"}]}", 903, id), 1);
    CHECK_STR(id, "903_");
    CHECK_INT(ag_cloud_id_find("[\"901_A\",\"901_A\"]", 901, id), 1);
    CHECK_INT(ag_cloud_id_find("[\"901_A\",\"901_B\"]", 901, id), 2);
    CHECK_STR(id, "");
    CHECK_INT(ag_cloud_id_find("[\"19010_A\",5,null]", 901, id), 0);
    CHECK_INT(ag_cloud_id_find("[\"901_A\"]", -1, id), 0);
    CHECK_INT(ag_cloud_id_find(HTML, 901, id), -1);
}

// ---- Mapping ---------------------------------------------------------------------

// One unit as the session keeps it.
typedef struct {
    ag_unit_t u;
    ag_caps_t model, caps;
    ag_mem_t mem;
    kb_state_t st;
    kb_caps_t kc;
} rig_t;

static void see(rig_t *r)
{
    ag_mem_see(&r->mem, &r->model, &r->u);
    ag_caps_effective(&r->model, &r->mem, &r->caps);
    ag_unit_to_kb(&r->u, &r->caps, &r->mem, &r->st, &r->kc);
}

// `cloud_id`: NULL for a unit whose capabilities aren't known.
static rig_t rig(const char *cloud_id, const char *fields)
{
    rig_t r;
    memset(&r, 0, sizeof(r));
    ag_mem_init(&r.mem);
    if (cloud_id) {
        r.model = caps_of(cloud_id);
    } else {
        ag_caps_default(&r.model);
    }
    r.u = unit_of(fields);
    see(&r);
    return r;
}

#define COOL24 "\"power\":\"ON\",\"mode\":\"COOLING\",\"iduTemperature\":24.0,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\""

static void test_mapping(void)
{
    rig_t r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"HEATING\",\"iduTemperature\":21.5,\"roomTemperature\":19,"
                                   "\"humidity\":50,\"fanSpeed\":\"LV2\",\"fanSwing\":\"BOTH\"");
    CHECK(r.st.power);
    CHECK_INT(r.st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_HEAT], 21.5);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_COOL], 26);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_FAN], NAN);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 25);
    CHECK_FLOAT(r.st.room_temp, 19);
    CHECK_INT(r.st.fan, KB_FAN_LEVEL(1));
    CHECK(r.st.swing_v && r.st.swing_h);
    CHECK_INT(r.kc.modes, 0x1F);
    CHECK(r.kc.fan_control && r.kc.fan_auto && r.kc.fan_quiet);
    CHECK_INT(r.kc.fan_levels, 3);
    CHECK_FLOAT(r.kc.setpoint_min, 16);
    CHECK_FLOAT(r.kc.setpoint_max, 32);
    CHECK_FLOAT(r.kc.setpoint_step, 0.5);
    CHECK(r.kc.room_temp && r.kc.swing_h);
    // A target humidity isn't the room's.
    CHECK(!r.kc.humidity && !r.kc.energy && !r.kc.outdoor_temp);

    // Every word both ways.
    static const struct {
        const char *word;
        int mode;
    } MODES[] = {{"AUTO", KB_MODE_AUTO}, {"COOLING", KB_MODE_COOL}, {"HEATING", KB_MODE_HEAT},
                 {"DRY", KB_MODE_DRY},   {"FAN", KB_MODE_FAN},      {"DRY_COOL", KB_MODE_DRY}};
    for (size_t i = 0; i < sizeof(MODES) / sizeof(MODES[0]); i++) {
        snprintf(r.u.mode, sizeof(r.u.mode), "%s", MODES[i].word);
        see(&r);
        CHECK_INT(r.st.mode, MODES[i].mode);
    }
    // An unknown mode shows the last one.
    snprintf(r.u.mode, sizeof(r.u.mode), "UNKNOWN");
    see(&r);
    CHECK_INT(r.st.mode, KB_MODE_DRY);
    static const struct {
        const char *word;
        int fan;
    } FANS[] = {{"AUTO", KB_FAN_AUTO}, {"LV1", KB_FAN_QUIET}, {"LV2", KB_FAN_L1},      {"LV5", KB_FAN_L4},
                {"LV6", KB_FAN_L5},    {"LVA", KB_FAN_AUTO},  {"NOWIND", KB_FAN_QUIET}, {"TURBO", KB_FAN_AUTO}};
    for (size_t i = 0; i < sizeof(FANS) / sizeof(FANS[0]); i++) {
        snprintf(r.u.fan, sizeof(r.u.fan), "%s", FANS[i].word);
        see(&r);
        CHECK_INT(r.st.fan, FANS[i].fan);
    }
    // The louver on automatic: both ways this unit has, so that it can be
    // switched off.
    snprintf(r.u.swing, sizeof(r.u.swing), "AUTO");
    see(&r);
    CHECK(r.st.swing_v && r.st.swing_h);

    // A model that only cools, and has no target in its other modes.
    r = rig("901_RAK-00AAA", COOL24);
    CHECK_INT(r.kc.modes, KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) |
                              KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(r.kc.setpoint_max, 30);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], NAN);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_DRY], NAN);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_HEAT], NAN);
    CHECK(!r.kc.swing_h && !r.kc.room_temp);
    CHECK_INT(r.kc.fan_levels, 4);

    // The offset of automatic mode, in either field.
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":-1.5,\"relativeTemperature\":0");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 23.5);
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":0,\"relativeTemperature\":2");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 27);
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":26,\"relativeTemperature\":0");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 25);
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\"");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 25);
    // Of unknown reference, or none: no target shown.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":-1.5,\"relativeTemperature\":-1.5");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], NAN);
    r = rig("901_RAK-00AAA", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":0");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], NAN);
    // A temperature after all.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":24");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 24);
    r = rig("903_", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":24");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 24);

    // Without capabilities, the unit's own reports tell.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"DRY\",\"iduTemperature\":0,\"fanSwing\":\"OFF\"");
    CHECK_FLOAT(r.st.setpoint[KB_MODE_DRY], NAN);
    CHECK_INT(r.kc.modes, 0x1F);
    CHECK(r.kc.swing_v && !r.kc.swing_h);
    snprintf(r.u.swing, sizeof(r.u.swing), "HORIZONTAL");
    see(&r);
    CHECK(r.kc.swing_h && r.st.swing_h && !r.st.swing_v);
    snprintf(r.u.swing, sizeof(r.u.swing), "OFF");
    see(&r);
    CHECK(r.kc.swing_h);
    // Its limits don't move with what it does.
    kb_caps_t before = r.kc;
    static const char *const WORDS[] = {"AUTO", "COOLING", "HEATING", "DRY", "FAN"};
    for (size_t i = 0; i < 5; i++) {
        snprintf(r.u.mode, sizeof(r.u.mode), "%s", WORDS[i]);
        r.u.idu = i == 1 || i == 2 ? 24 : 0;
        see(&r);
        CHECK(!memcmp(&before, &r.kc, sizeof(before)));
    }

    // Until the cloud tells more.
    snprintf(r.u.mode, sizeof(r.u.mode), "DRY");
    r.u.idu = 0;
    see(&r);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_DRY], NAN);
    r.model = caps_of("902_RAK-00BBB");
    see(&r);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_DRY], 24);

    // The target of a mode the unit has left is remembered.
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"COOLING\",\"iduTemperature\":23.5");
    snprintf(r.u.mode, sizeof(r.u.mode), "HEATING");
    r.u.idu = 20;
    see(&r);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_COOL], 23.5);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_HEAT], 20);
}

// ---- Commands --------------------------------------------------------------------

static kb_change_t change(uint32_t mask)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = mask;
    return c;
}

// Build a command and compare the body for the usual path.
static ag_cmd_t sends(rig_t *r, const kb_change_t *chg, const char *want)
{
    ag_cmd_t c;
    CHECK_INT(ag_cmd_build(&r->u, &r->caps, &r->mem, chg, &c), AG_BUILD_OK);
    char *b = ag_cmd_body(&c, false);
    CHECK_STR(b, want);
    free(b);
    return c;
}

static ag_cmd_t turn_off(rig_t *r, const char *want)
{
    kb_change_t c = change(KB_CHG_POWER);
    return sends(r, &c, want);
}

static ag_cmd_t to_mode(rig_t *r, uint8_t mode, const char *want)
{
    kb_change_t c = change(KB_CHG_MODE);
    c.mode = mode;
    return sends(r, &c, want);
}

#define BODY(power, mode, fan, swing, hum, idu, rel)                                                          \
    "{\"power\":\"" power "\",\"mode\":\"" mode "\",\"fanSpeed\":\"" fan "\",\"fanSwing\":\"" swing            \
    "\",\"humidity\":\"" hum "\",\"iduTemperature\":" idu ",\"relativeTemperature\":" rel "}"

static void test_commands(void)
{
    rig_t r = rig("902_RAK-00BBB", COOL24);
    kb_change_t c = change(KB_CHG_SETPOINT);
    c.setpoint = 24.5f;
    ag_cmd_t cmd = sends(&r, &c, BODY("ON", "COOLING", "AUTO", "OFF", "50", "24.5", "0"));
    char *b = ag_cmd_body(&cmd, true);
    CHECK_STR(b, "{\"power\":\"ON\",\"mode\":\"COOLING\",\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\",\"iduTemperature\":24.5}");
    free(b);
    c.setpoint = 40;
    sends(&r, &c, BODY("ON", "COOLING", "AUTO", "OFF", "50", "32", "0"));
    turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "50", "24", "0"));
    // The unit's own target humidity is repeated, one it can't have isn't.
    r.u.humidity = 45;
    turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "45", "24", "0"));
    r.u.humidity = 70;
    turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "50", "24", "0"));

    // The fan: the nearest step the mode has.
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_QUIET;
    sends(&r, &c, BODY("ON", "COOLING", "LV1", "OFF", "50", "24", "0"));
    c.fan = KB_FAN_L5;
    sends(&r, &c, BODY("ON", "COOLING", "LV4", "OFF", "50", "24", "0"));
    c = change(KB_CHG_SWING_V);
    c.swing_v = true;
    sends(&r, &c, BODY("ON", "COOLING", "AUTO", "VERTICAL", "50", "24", "0"));
    c.mask |= KB_CHG_SWING_H;
    c.swing_h = true;
    sends(&r, &c, BODY("ON", "COOLING", "AUTO", "BOTH", "50", "24", "0"));
    // A louver on automatic: one way off leaves the other.
    snprintf(r.u.swing, sizeof(r.u.swing), "AUTO");
    c = change(KB_CHG_SWING_V);
    sends(&r, &c, BODY("ON", "COOLING", "AUTO", "HORIZONTAL", "50", "24", "0"));
    c.swing_v = true; // as shown already: left alone
    sends(&r, &c, BODY("ON", "COOLING", "AUTO", "AUTO", "50", "24", "0"));

    // Whole degrees where the mode takes no others, and its own fan steps.
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"HEATING\",\"iduTemperature\":21,\"fanSpeed\":\"LV4\",\"fanSwing\":\"OFF\"");
    c = change(KB_CHG_MODE | KB_CHG_SETPOINT);
    c.mode = KB_MODE_DRY;
    c.setpoint = 22.6f;
    sends(&r, &c, BODY("ON", "DRY", "AUTO", "OFF", "0", "23", "0"));

    // Words the bridge has no control for survive what doesn't touch them.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"DRY_COOL\",\"iduTemperature\":24.5,\"fanSpeed\":\"NOWIND\",\"fanSwing\":\"AUTO\"");
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 25;
    sends(&r, &c, BODY("ON", "DRY_COOL", "NOWIND", "AUTO", "0", "25", "0"));
    to_mode(&r, KB_MODE_DRY, BODY("ON", "DRY_COOL", "NOWIND", "AUTO", "0", "24.5", "0"));
    // Quiet is what it shows already.
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_QUIET;
    sends(&r, &c, BODY("ON", "DRY_COOL", "NOWIND", "AUTO", "0", "24.5", "0"));

    // UNKNOWN is never sent: the last mode is, or cooling before one was seen.
    r = rig("902_RAK-00BBB", COOL24);
    snprintf(r.u.mode, sizeof(r.u.mode), "HEATING");
    r.u.idu = 20;
    see(&r);
    snprintf(r.u.mode, sizeof(r.u.mode), "UNKNOWN");
    r.u.idu = 0;
    see(&r);
    turn_off(&r, BODY("OFF", "HEATING", "AUTO", "OFF", "0", "20", "0"));
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"UNKNOWN\"");
    turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "0", "26", "0"));

    // Another mode's target is remembered for the change to it.
    r = rig("902_RAK-00BBB", COOL24);
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 19;
    c.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_NOTHING);
    to_mode(&r, KB_MODE_HEAT, BODY("ON", "HEATING", "AUTO", "OFF", "0", "19", "0"));

    // What the unit doesn't have.
    r = rig("901_RAK-00AAA", COOL24);
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_HEAT;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_NO_MODE);
    c.mode = 200;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_NO_MODE);
    c = change(KB_CHG_SWING_H);
    c.swing_h = true;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_NOTHING);
    // A unit in a mode its model's list leaves out can still be switched off.
    r = rig("901_RAK-00AAA", "\"power\":\"ON\",\"mode\":\"HEATING\",\"iduTemperature\":21,\"fanSpeed\":\"LV2\",\"fanSwing\":\"OFF\"");
    CHECK(r.kc.modes & KB_MODE_BIT(KB_MODE_HEAT));
    turn_off(&r, BODY("OFF", "HEATING", "LV2", "OFF", "0", "21", "0"));
    r = rig("903_", "\"power\":\"ON\",\"mode\":\"DRY_COOL\",\"iduTemperature\":0,\"fanSpeed\":\"LV2\",\"fanSwing\":\"OFF\"");
    turn_off(&r, BODY("OFF", "DRY_COOL", "LV2", "OFF", "0", "0", "0"));
}

static void test_auto_mode(void)
{
    // Leaving automatic mode never sends the offset as a temperature.
    rig_t r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":2,\"relativeTemperature\":2,"
                                   "\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    to_mode(&r, KB_MODE_COOL, BODY("ON", "COOLING", "AUTO", "OFF", "50", "26", "0"));
    to_mode(&r, KB_MODE_HEAT, BODY("ON", "HEATING", "AUTO", "OFF", "0", "23", "0"));
    // The offset goes with every command in it, and changes with the target.
    ag_cmd_t cmd = turn_off(&r, BODY("OFF", "AUTO", "AUTO", "OFF", "0", "2", "2"));
    CHECK_FLOAT(cmd.short_idu, 2);
    kb_change_t c = change(KB_CHG_SETPOINT);
    c.setpoint = 24;
    cmd = sends(&r, &c, BODY("ON", "AUTO", "AUTO", "OFF", "0", "2", "-1"));
    char *b = ag_cmd_body(&cmd, true);
    CHECK_STR(b, "{\"power\":\"ON\",\"mode\":\"AUTO\",\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\",\"iduTemperature\":-1}");
    free(b);
    c.setpoint = 32; // no further than the offset goes
    sends(&r, &c, BODY("ON", "AUTO", "AUTO", "OFF", "0", "2", "3"));

    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":-3,\"relativeTemperature\":-3,"
                  "\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    to_mode(&r, KB_MODE_COOL, BODY("ON", "COOLING", "AUTO", "OFF", "0", "26", "0"));
    to_mode(&r, KB_MODE_HEAT, BODY("ON", "HEATING", "AUTO", "OFF", "0", "22", "0"));
    // Of unknown reference: a target can't be turned into one.
    c.setpoint = 24;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_NOTHING);
    turn_off(&r, BODY("OFF", "AUTO", "AUTO", "OFF", "0", "-3", "-3"));

    // Entering it never sends a temperature as the offset.
    static const char *const MODELS[] = {NULL, "902_RAK-00BBB"};
    for (int i = 0; i < 2; i++) {
        r = rig(MODELS[i], COOL24);
        c = change(KB_CHG_MODE);
        c.mode = KB_MODE_AUTO;
        CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_OK);
        CHECK_FLOAT(cmd.rel, 0);
        CHECK_FLOAT(cmd.short_idu, 0);
    }
    // Back to the one it had there.
    r.mem.target[AG_MODE_AUTO] = 26.5f;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_OK);
    CHECK_FLOAT(cmd.rel, 1.5);
    CHECK_FLOAT(cmd.short_idu, 1.5);
    // None at all, and a fixed one.
    r = rig("901_RAK-00AAA", COOL24);
    to_mode(&r, KB_MODE_AUTO, BODY("ON", "AUTO", "AUTO", "OFF", "0", "0", "0"));
    r = rig("903_", COOL24);
    to_mode(&r, KB_MODE_AUTO, BODY("ON", "AUTO", "AUTO", "OFF", "0", "24", "0"));
    // A temperature in automatic mode without capabilities.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":24,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 25;
    sends(&r, &c, BODY("ON", "AUTO", "AUTO", "OFF", "0", "25", "0"));
    // Nothing reported: still a number.
    r = rig("903_", "\"power\":\"ON\",\"mode\":\"AUTO\",\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    turn_off(&r, BODY("OFF", "AUTO", "AUTO", "OFF", "0", "24", "0"));
}

// ---- Refused commands --------------------------------------------------------------

static void test_answers(void)
{
    ag_field_t f;
    char why[AG_WHY_LEN];
    CHECK_INT(ag_cmd_answer(200, "{\"commandId\":\"x\",\"status\":\"DONE\"}", &f, why), AG_ANSWER_DONE);
    CHECK_INT(ag_cmd_answer(202, "", &f, why), AG_ANSWER_DONE);
    CHECK_INT(ag_cmd_answer(429, "{\"type\":\"command_in_progress\"}", &f, why), AG_ANSWER_RUNNING);
    CHECK_INT(ag_cmd_answer(429, "{\"message\":\"slow down\"}", &f, why), AG_ANSWER_LIMITED);
    CHECK_INT(ag_cmd_answer(429, NULL, &f, why), AG_ANSWER_LIMITED);
    static const struct {
        const char *trace;
        ag_field_t field;
    } WHY[] = {{"INVALID_IDU_TEMPERATURE", AG_FIELD_TEMP}, {"INVALID_FAN_SPEED", AG_FIELD_FAN},
               {"INVALID_HUMIDITY", AG_FIELD_HUM},        {"INVALID_FAN_SWING", AG_FIELD_SWING},
               {"INVALID_MODE", AG_FIELD_MODE},            {"SOMETHING_ELSE", AG_FIELD_NONE}};
    for (size_t i = 0; i < sizeof(WHY) / sizeof(WHY[0]); i++) {
        char body[96];
        snprintf(body, sizeof(body), "{\"stackTrace\":\"%s\",\"error\":\"Bad Request\"}", WHY[i].trace);
        CHECK_INT(ag_cmd_answer(400, body, &f, why), AG_ANSWER_REFUSED);
        CHECK_INT(f, WHY[i].field);
        CHECK_STR(why, WHY[i].trace);
    }
    CHECK_INT(ag_cmd_answer(400, "", &f, why), AG_ANSWER_NO_REASON);
    CHECK_INT(ag_cmd_answer(400, "{\"error\":\"Bad Request\"}", &f, why), AG_ANSWER_NO_REASON);
    CHECK_INT(ag_cmd_answer(404, "", &f, why), AG_ANSWER_NO_REASON);
    CHECK_INT(ag_cmd_answer(405, HTML, &f, why), AG_ANSWER_NO_REASON);
    CHECK_INT(ag_cmd_answer(401, "", &f, why), AG_ANSWER_FAILED);
    CHECK_INT(ag_cmd_answer(403, GATE, &f, why), AG_ANSWER_FAILED);
    CHECK_INT(ag_cmd_answer(502, HTML, &f, why), AG_ANSWER_FAILED);
}

// What a stand-in unit takes in one mode; anything else is refused with the
// reason, temperature first, as the cloud was seen to do.
typedef struct {
    float lo, hi;                       // hi 0: only 0
    bool whole;
    uint16_t fans;
    int hum;                            // -1: anything
    bool no_swing;
} takes_t;

static ag_field_t refuses(const takes_t *t, const ag_cmd_t *c)
{
    if (c->idu < t->lo || c->idu > t->hi || (t->whole && c->idu != roundf(c->idu))) {
        return AG_FIELD_TEMP;
    }
    if (!(t->fans & FAN_BIT(ag_fan_of(c->fan)))) {
        return AG_FIELD_FAN;
    }
    if (t->hum >= 0 && c->hum != t->hum) {
        return AG_FIELD_HUM;
    }
    return t->no_swing && strcmp(c->swing, "OFF") ? AG_FIELD_SWING : AG_FIELD_NONE;
}

// Send a command as the session does: the number of requests until it was
// taken, 0 when it never was.
static int send(rig_t *r, ag_cmd_t *c, const takes_t *t)
{
    ag_try_t tr = {0};
    bool power = c->power;
    ag_mode_t mode = c->mode;
    for (;;) {
        tr.sent++;
        CHECK(!isnan(c->idu) && !isnan(c->rel) && !isnan(c->short_idu));
        CHECK(c->power == power && c->mode == mode);
        ag_field_t f = refuses(t, c);
        if (f == AG_FIELD_NONE) {
            ag_cmd_learn(&r->mem, c, &tr, false);
            ag_cmd_to_unit(c, &r->u);
            see(r);
            return tr.sent;
        }
        if (!ag_cmd_repair(c, &r->caps, &tr, f, false)) {
            CHECK(tr.sent <= AG_SENDS_MAX);
            return 0;
        }
    }
}

static int send_change(rig_t *r, const kb_change_t *chg, const takes_t *t)
{
    ag_cmd_t c;
    CHECK_INT(ag_cmd_build(&r->u, &r->caps, &r->mem, chg, &c), AG_BUILD_OK);
    return send(r, &c, t);
}

// The unit reported to refuse a switch-off with any value its mode doesn't
// have, per mode (fixtures/aircloud/caps.json, 901).
static const takes_t STRICT[KB_MODE_COUNT] = {
    [KB_MODE_AUTO] = {0, 0, false, LV1_5 | FAN_BIT(AG_FAN_AUTO), 0, false},
    [KB_MODE_COOL] = {16, 30, false, LV1_5 | FAN_BIT(AG_FAN_AUTO), 0, false},
    [KB_MODE_DRY] = {0, 0, false, FAN_BIT(AG_FAN_LV1), 0, false},
    [KB_MODE_FAN] = {0, 0, false, LV1_5, 0, false},
};

static void test_strict_unit(void)
{
    static const struct {
        const char *word;
        uint8_t mode;
    } MODES[] = {{"AUTO", KB_MODE_AUTO}, {"COOLING", KB_MODE_COOL}, {"DRY", KB_MODE_DRY}, {"FAN", KB_MODE_FAN}};
    kb_change_t off = change(KB_CHG_POWER);
    for (size_t i = 0; i < 4; i++) {
        for (size_t j = 0; j < 4; j++) {
            char fields[200];
            snprintf(fields, sizeof(fields),
                     "\"power\":\"ON\",\"mode\":\"%s\",\"iduTemperature\":20,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"",
                     MODES[i].word);
            kb_change_t to = change(KB_CHG_MODE);
            to.mode = MODES[j].mode;
            // With its capabilities known, every command is right at once,
            // whatever the unit reports.
            rig_t r = rig("901_RAK-00AAA", fields);
            CHECK_INT(send_change(&r, &to, &STRICT[MODES[j].mode]), 1);
            CHECK_INT(send_change(&r, &off, &STRICT[MODES[j].mode]), 1);
            r = rig("901_RAK-00AAA", fields);
            CHECK_INT(send_change(&r, &off, &STRICT[MODES[i].mode]), 1);
            CHECK(!r.st.power);
            // Without them it gets there, and then knows.
            r = rig(NULL, fields);
            int n = send_change(&r, &off, &STRICT[MODES[i].mode]);
            CHECK(n >= 1 && n <= 4);
            CHECK(!r.st.power);
            CHECK_INT(send_change(&r, &off, &STRICT[MODES[i].mode]), 1);
            r = rig(NULL, fields);
            n = send_change(&r, &to, &STRICT[MODES[j].mode]);
            CHECK(n >= 1 && n <= 4);
            CHECK_INT(send_change(&r, &off, &STRICT[MODES[j].mode]), 1);
        }
    }
    // Off in dry mode ends in the one body that unit takes, and a status
    // that goes on naming a temperature doesn't undo what was learned.
    rig_t r = rig(NULL, "\"power\":\"ON\",\"mode\":\"DRY\",\"iduTemperature\":20,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    CHECK_INT(send_change(&r, &off, &STRICT[KB_MODE_DRY]), 3);
    turn_off(&r, BODY("OFF", "DRY", "LV1", "OFF", "0", "0", "0"));
    r.u.idu = 20;
    snprintf(r.u.fan, sizeof(r.u.fan), "AUTO");
    see(&r);
    turn_off(&r, BODY("OFF", "DRY", "LV1", "OFF", "0", "0", "0"));
    CHECK_FLOAT(r.st.setpoint[KB_MODE_DRY], NAN);
}

static void test_repairs(void)
{
    const uint16_t all = LV1_5 | FAN_BIT(AG_FAN_AUTO);
    // A target above what this unit takes: its upper end, then remembered.
    rig_t r = rig(NULL, COOL24);
    kb_change_t c = change(KB_CHG_SETPOINT);
    c.setpoint = 32;
    takes_t t = {16, 30, false, all, -1, false};
    CHECK_INT(send_change(&r, &c, &t), 2);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_COOL], 30);
    CHECK_INT(send_change(&r, &c, &t), 1);
    // Whole degrees only.
    r = rig(NULL, COOL24);
    c.setpoint = 23.5f;
    t.whole = true;
    CHECK_INT(send_change(&r, &c, &t), 2);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_COOL], 24);
    c.setpoint = 25.5f;
    CHECK_INT(send_change(&r, &c, &t), 1);
    // A target the person named isn't replaced by another one: the command
    // fails instead.
    r = rig(NULL, COOL24);
    t = (takes_t){26, 28, false, all, -1, false};
    c.setpoint = 20;
    CHECK_INT(send_change(&r, &c, &t), 0);
    // One that only came along is.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"COOLING\",\"iduTemperature\":20,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    c = change(KB_CHG_POWER);
    CHECK_INT(send_change(&r, &c, &t), 2);
    // Every part in turn, within the limit.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"DRY\",\"iduTemperature\":20,\"fanSpeed\":\"LV4\",\"fanSwing\":\"AUTO\"");
    t = (takes_t){0, 0, false, FAN_BIT(AG_FAN_LV1), 50, true};
    CHECK_INT(send_change(&r, &c, &t), 7);
    turn_off(&r, BODY("OFF", "DRY", "LV1", "OFF", "50", "0", "0"));
    // Nothing helps: it ends, and nothing is learned.
    r = rig(NULL, COOL24);
    t = (takes_t){99, 99, false, all, -1, false};
    ag_mem_t before = r.mem;
    CHECK_INT(send_change(&r, &c, &t), 0);
    CHECK(!memcmp(&before, &r.mem, sizeof(before)));
    t = (takes_t){0, 99, false, FAN_BIT(AG_FAN_LVA), -1, false};
    CHECK_INT(send_change(&r, &c, &t), 0);

    // An offset beside the number read, then 0, then a temperature.
    const char *in_auto = "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":-1.5,\"relativeTemperature\":-1.5,"
                          "\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"";
    r = rig(NULL, in_auto);
    t = (takes_t){0, 0, false, all, -1, false};
    CHECK_INT(send_change(&r, &c, &t), 2);
    turn_off(&r, BODY("OFF", "AUTO", "AUTO", "OFF", "0", "0", "-1.5"));
    r = rig("902_RAK-00BBB", in_auto);
    t = (takes_t){22, 28, false, all, -1, false};
    CHECK_INT(send_change(&r, &c, &t), 3);
    turn_off(&r, BODY("OFF", "AUTO", "AUTO", "OFF", "0", "23.5", "-1.5"));

    // The short path has the offset itself there: no offset when it came
    // along, a failure when the person named the target.
    ag_cmd_t cmd;
    ag_try_t tr = {.sent = 1};
    r = rig("902_RAK-00BBB", in_auto);
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_OK);
    CHECK(ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_TEMP, true));
    CHECK_FLOAT(cmd.short_idu, 0);
    CHECK_FLOAT(cmd.rel, 0);
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_TEMP, true));
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 27;
    CHECK_INT(ag_cmd_build(&r.u, &r.caps, &r.mem, &c, &cmd), AG_BUILD_OK);
    tr = (ag_try_t){.sent = 1};
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_TEMP, true));

    // Dry-cool, where it can be reported but not commanded.
    r = rig(NULL, "\"power\":\"ON\",\"mode\":\"DRY_COOL\",\"iduTemperature\":24,\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    cmd = turn_off(&r, BODY("OFF", "DRY_COOL", "AUTO", "OFF", "0", "24", "0"));
    tr = (ag_try_t){.sent = 1};
    CHECK(ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_MODE, false));
    CHECK_STR(cmd.mode_word, "DRY");
    CHECK(!cmd.power);
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_MODE, false));
    r = rig(NULL, COOL24);
    cmd = turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "0", "24", "0"));
    tr = (ag_try_t){.sent = 1};
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_MODE, false));
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_NONE, false));
    tr.sent = AG_SENDS_MAX;
    CHECK(!ag_cmd_repair(&cmd, &r.caps, &tr, AG_FIELD_TEMP, false));
}

// ---- After a command -----------------------------------------------------------------

static void test_overlay(void)
{
    // Off is sent; the list goes on saying on for a while.
    rig_t r = rig(NULL, COOL24);
    const ag_unit_t old = r.u;
    ag_overlay_t o = {0};
    ag_cmd_t cmd = turn_off(&r, BODY("OFF", "COOLING", "AUTO", "OFF", "0", "24", "0"));
    ag_overlay_add(&o, &old, &cmd, KB_CHG_POWER);
    CHECK_INT(o.mask, KB_CHG_POWER);
    ag_unit_t u = old;
    ag_overlay_lay(&o, &u, false);
    CHECK_INT(u.power, 0);
    u = old;
    ag_overlay_lay(&o, &u, true);
    CHECK_INT(u.power, 0);
    CHECK(o.mask);
    // Somebody changes the target meanwhile: that shows at once.
    u = old;
    u.idu = 22;
    ag_overlay_lay(&o, &u, true);
    CHECK_INT(u.power, 0);
    CHECK_FLOAT(u.idu, 22);
    // The list agrees: done, and it has the word from then on.
    u.power = 0;
    ag_overlay_lay(&o, &u, true);
    CHECK_INT(o.mask, 0);
    u.power = 1;
    ag_overlay_lay(&o, &u, true);
    CHECK_INT(u.power, 1);
    // An older list that agrees by chance ends nothing.
    ag_overlay_add(&o, &old, &cmd, KB_CHG_POWER);
    u = old;
    u.power = 0;
    ag_overlay_lay(&o, &u, false);
    CHECK_INT(o.mask, KB_CHG_POWER);

    // A new mode brings its own target; a second command before the list
    // caught up keeps the first one's parts.
    memset(&o, 0, sizeof(o));
    r = rig(NULL, COOL24);
    cmd = to_mode(&r, KB_MODE_HEAT, BODY("ON", "HEATING", "AUTO", "OFF", "0", "22", "0"));
    ag_overlay_add(&o, &r.u, &cmd, KB_CHG_MODE);
    CHECK_INT(o.mask, KB_CHG_MODE | KB_CHG_SETPOINT);
    ag_cmd_to_unit(&cmd, &r.u);
    see(&r);
    kb_change_t c = change(KB_CHG_FAN | KB_CHG_SWING_H);
    c.fan = KB_FAN_L2;
    cmd = sends(&r, &c, BODY("ON", "HEATING", "LV3", "OFF", "0", "22", "0"));
    ag_overlay_add(&o, &r.u, &cmd, c.mask);
    CHECK_INT(o.mask, KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN | KB_CHG_SWING_V);
    u = old;
    ag_overlay_lay(&o, &u, true);
    CHECK_STR(u.mode, "HEATING");
    CHECK_STR(u.fan, "LV3");
    CHECK_FLOAT(u.idu, 22);

    // What the person asked for counts even if the last list had it already.
    memset(&o, 0, sizeof(o));
    ag_overlay_add(&o, &u, &cmd, KB_CHG_POWER);
    CHECK_INT(o.mask, KB_CHG_POWER);

    // An offset sent in relativeTemperature comes back in iduTemperature,
    // or in both.
    memset(&o, 0, sizeof(o));
    r = rig("902_RAK-00BBB", "\"power\":\"ON\",\"mode\":\"AUTO\",\"iduTemperature\":0,\"relativeTemperature\":0,"
                             "\"fanSpeed\":\"AUTO\",\"fanSwing\":\"OFF\"");
    c = change(KB_CHG_SETPOINT);
    c.setpoint = 26.5f;
    cmd = sends(&r, &c, BODY("ON", "AUTO", "AUTO", "OFF", "0", "0", "1.5"));
    ag_overlay_add(&o, &r.u, &cmd, c.mask);
    r.mem.target[AG_MODE_AUTO] = NAN;
    ag_overlay_lay(&o, &r.u, true);
    see(&r);
    CHECK_FLOAT(r.st.setpoint[KB_MODE_AUTO], 26.5);
    CHECK_INT(o.mask, KB_CHG_SETPOINT);
    r.u.idu = 1.5f;
    r.u.rel = NAN;
    ag_overlay_lay(&o, &r.u, true);
    CHECK_INT(o.mask, 0);
}

int main(void)
{
    test_refusals();
    test_sign_in();
    test_clouds();
    test_tokens();
    test_renewal();
    test_pace();
    test_families();
    test_units();
    test_caps();
    test_mapping();
    test_commands();
    test_auto_mode();
    test_answers();
    test_strict_unit();
    test_repairs();
    test_overlay();
    return check_done();
}
