// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Mitsubishi Electric integration's MELCloud Home side:
// the sign-in's pieces (PKCE, URLs, forms, the login page, cookies,
// tokens), the account context, the mapping to kb_core's climate kind,
// commands and energy. fixtures/melec/context.json holds made-up values and
// fake identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "melec_home_proto.h"

static void test_pkce(void)
{
    // RFC 7636, appendix B.
    static const uint8_t r[32] = {116, 24, 223, 180, 151, 153, 224, 37, 79, 250, 96, 125, 216, 173, 187, 186,
                                  22, 212, 37, 77, 105, 214, 191, 240, 91, 88, 5, 88, 83, 132, 141, 121};
    char v[KB_WA_PKCE_LEN], c[KB_WA_PKCE_LEN];
    CHECK(kb_wa_pkce(r, v, c));
    CHECK_STR(v, "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
    CHECK_STR(c, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    char t[KB_WA_PKCE_LEN];
    CHECK(kb_wa_random_token(r, t));
    CHECK_INT(strlen(t), 43);
}

static void test_urls(void)
{
    char out[256];
    CHECK(kb_wa_url_encode("melcloudhome://", out, sizeof(out)));
    CHECK_STR(out, "melcloudhome%3A%2F%2F");
    CHECK(kb_wa_url_encode("openid profile", out, sizeof(out)));
    CHECK_STR(out, "openid%20profile");
    CHECK(!kb_wa_url_encode("abcdef", out, 4));

    char body[128] = "";
    CHECK(kb_wa_form_add(body, sizeof(body), "client_id", "homemobile"));
    CHECK(kb_wa_form_add(body, sizeof(body), "password", "p&s=s w"));
    CHECK_STR(body, "client_id=homemobile&password=p%26s%3Ds%20w");
    char small[24] = "";
    CHECK(kb_wa_form_add(small, sizeof(small), "a", "b"));
    CHECK(!kb_wa_form_add(small, sizeof(small), "long_name", "long_value"));
    CHECK_STR(small, "a=b"); // cut back to what it was

    CHECK(kb_wa_url_origin("https://auth.example.com/connect/par?x=1", out, sizeof(out)));
    CHECK_STR(out, "https://auth.example.com");
    CHECK(kb_wa_url_host("https://Auth.Example.com:8443/x", out, sizeof(out)));
    CHECK_STR(out, "auth.example.com:8443");
    CHECK(!kb_wa_url_host("/relative", out, sizeof(out)));
    CHECK(!kb_wa_url_host("melcloudhome://?code=1", out, sizeof(out)));

    char *u = kb_wa_url_resolve("https://a.example.com/Account/Login?ReturnUrl=x", "/ExternalLogin/Challenge?s=1");
    CHECK_STR(u, "https://a.example.com/ExternalLogin/Challenge?s=1");
    free(u);
    u = kb_wa_url_resolve("https://a.example.com/x/y?z=/w", "next?q=1");
    CHECK_STR(u, "https://a.example.com/x/next?q=1");
    free(u);
    u = kb_wa_url_resolve("https://a.example.com", "next");
    CHECK_STR(u, "https://a.example.com/next");
    free(u);
    u = kb_wa_url_resolve("https://a.example.com/x", "https://b.example.com/login?c=1");
    CHECK_STR(u, "https://b.example.com/login?c=1");
    free(u);
    u = kb_wa_url_resolve("https://a.example.com/x", "/resume?to=https://b.example.com/y");
    CHECK_STR(u, "https://a.example.com/resume?to=https://b.example.com/y");
    free(u);
    u = kb_wa_url_resolve("https://a.example.com/x", "melcloudhome://?code=abc");
    CHECK_STR(u, "melcloudhome://?code=abc");
    free(u);
    CHECK(kb_wa_url_resolve("https://a.example.com/x", "") == NULL);

    // The page before the authorization callback names it, encoded once, in
    // its own address.
    const char *redirect = "https://a.example.com/Redirect?RedirectUri=%2Fconnect%2Fauthorize%2Fcallback%3Frequest_uri"
                           "%3Durn%253Aietf%253Aparams%253Aoauth%253Arequest_uri%253AABC%26client_id%3Dhomemobile";
    CHECK(kb_wa_url_param(redirect, "RedirectUri", out, sizeof(out)));
    CHECK_STR(out, "/connect/authorize/callback?request_uri=urn%3Aietf%3Aparams%3Aoauth%3Arequest_uri%3AABC"
                   "&client_id=homemobile");
    const char *app = "melcloudhome://?code=0123abcd-1&scope=openid%20profile&state=st4te&iss=https%3A%2F%2Fa";
    CHECK(kb_wa_url_param(app, "code", out, sizeof(out)));
    CHECK_STR(out, "0123abcd-1");
    CHECK(kb_wa_url_param(app, "state", out, sizeof(out)));
    CHECK_STR(out, "st4te");
    CHECK(!kb_wa_url_param(app, "nonce", out, sizeof(out)));
    CHECK(!kb_wa_url_param(app, "code", out, 4));
}

static void test_page(void)
{
    const char *page = "<html><body><form name=\"cognitoSignInForm\" method=\"POST\" "
                       "action=\"/login?client_id=abc&amp;redirect_uri=https://a/b&amp;scope=openid profile\">"
                       "<input type=\"hidden\" name=\"_csrf\" value=\"0000-aaaa\"/>"
                       "<input id=\"signInFormUsername\" name=\"username\" type=\"text\">"
                       "<input type=\"hidden\" name=\"cognitoAsfData\"/></form>"
                       "<form><input value=\"other\" name='_other'></form></body></html>";
    char v[128];
    CHECK(kb_wa_html_input(page, "_csrf", v, sizeof(v)));
    CHECK_STR(v, "0000-aaaa");
    CHECK(kb_wa_html_input(page, "_other", v, sizeof(v)));
    CHECK_STR(v, "other");
    CHECK(!kb_wa_html_input(page, "cognitoAsfData", v, sizeof(v))); // no value
    CHECK(!kb_wa_html_input(page, "missing", v, sizeof(v)));
    CHECK(kb_wa_html_form_action(page, v, sizeof(v)));
    CHECK_STR(v, "/login?client_id=abc&redirect_uri=https://a/b&scope=openid profile");
    char e[] = "a&amp;b&quot;c&#39;d&#x2F;e&bogus;";
    kb_wa_html_unescape(e);
    CHECK_STR(e, "a&b\"c'd/e&bogus;");
}

static void test_jar(void)
{
    kb_wa_jar_t jar = {0};
    CHECK(kb_wa_jar_take(&jar, "auth.example.com", "idsrv.external=abc; path=/; secure; samesite=none; httponly"));
    CHECK(kb_wa_jar_take(&jar, "auth.example.com", ".AspNetCore.Correlation.x=N; expires=Mon, 01 Jan 2035 00:00:00 GMT"));
    CHECK(kb_wa_jar_take(&jar, "login.example.com", "XSRF-TOKEN=t0k; Path=/; Secure"));
    char *h = kb_wa_jar_header(&jar, "auth.example.com");
    CHECK_STR(h, "idsrv.external=abc; .AspNetCore.Correlation.x=N");
    free(h);
    h = kb_wa_jar_header(&jar, "login.example.com");
    CHECK_STR(h, "XSRF-TOKEN=t0k");
    free(h);
    CHECK(kb_wa_jar_header(&jar, "other.example.com") == NULL);
    // Replaced, then removed by an expiry in the past or Max-Age=0.
    CHECK(kb_wa_jar_take(&jar, "auth.example.com", "idsrv.external=def; path=/"));
    h = kb_wa_jar_header(&jar, "auth.example.com");
    CHECK_STR(h, "idsrv.external=def; .AspNetCore.Correlation.x=N");
    free(h);
    CHECK(kb_wa_jar_take(&jar, "auth.example.com", ".AspNetCore.Correlation.x=; expires=Thu, 01 Jan 1970 00:00:00 GMT"));
    CHECK(kb_wa_jar_take(&jar, "auth.example.com", "idsrv.external=gone; Max-Age=0"));
    CHECK(kb_wa_jar_header(&jar, "auth.example.com") == NULL);
    CHECK_INT(jar.n, 1);
    CHECK(!kb_wa_jar_take(&jar, "x", "no equals sign"));
    kb_wa_jar_clear(&jar);
    CHECK_INT(jar.n, 0);
}

static void test_tokens(void)
{
    kb_wa_tokens_t t;
    CHECK(kb_wa_tokens_parse("{\"id_token\":\"i\",\"access_token\":\"acc\",\"expires_in\":3600,\"token_type\":\"Bearer\","
                          "\"refresh_token\":\"ref\",\"scope\":\"openid\"}",
                          &t));
    CHECK_STR(t.access, "acc");
    CHECK_STR(t.refresh, "ref");
    CHECK_INT(t.expires_in, 3600);
    kb_wa_tokens_free(&t);
    CHECK(t.access == NULL);
    CHECK(!kb_wa_tokens_parse("{\"error\":\"invalid_grant\"}", &t));
    CHECK_STR(t.error, "invalid_grant");
    kb_wa_tokens_free(&t);
    CHECK(!kb_wa_tokens_parse("not json", &t));
    kb_wa_tokens_free(&t);
}

static int context(mh_ata_t *u, int max)
{
    char *json = check_read_file("fixtures/melec/context.json", NULL);
    CHECK(json != NULL);
    int n = json ? mh_context_parse(json, u, max) : -1;
    free(json);
    return n;
}

static void test_context(void)
{
    mh_ata_t u[8];
    CHECK_INT(context(u, 8), 3); // the shared copy of the first unit counts once
    CHECK_STR(u[0].id, "00000000-0000-4000-8000-0000000000a1");
    CHECK_STR(u[0].name, "Living Room");
    CHECK_STR(u[0].mac, "02000000a0a1");
    CHECK(!u[0].atw);
    CHECK(u[0].connected);
    CHECK(u[0].have && u[0].power);
    CHECK_INT(u[0].mode, MH_MODE_HEAT);
    CHECK_FLOAT(u[0].set_temp, 22.5);
    CHECK_FLOAT(u[0].room_temp, 21.5);
    CHECK_INT(u[0].fan, 1);
    CHECK_INT(u[0].vane_v, MH_VANE_SWING); // "7"
    CHECK_INT(u[0].vane_h, 2);             // LeftCentre
    CHECK(u[0].caps_known && u[0].heat && u[0].half && u[0].energy_meter && !u[0].multi_split);
    CHECK_INT(u[0].fan_speeds, 5);

    CHECK_STR(u[1].name, "Bedroom");
    CHECK_STR(u[1].mac, ""); // a 16-digit identifier isn't a MAC
    CHECK(!u[1].connected);
    CHECK(!u[1].power);
    CHECK_INT(u[1].mode, MH_MODE_COOL); // "3"
    CHECK_INT(u[1].fan, 0);             // "0": auto
    CHECK_INT(u[1].vane_v, 5);
    CHECK_INT(u[1].vane_h, 0);
    CHECK_INT(u[1].fan_speeds, 3);
    CHECK_FLOAT(u[1].cool_min, 19);
    CHECK(u[1].multi_split && !u[1].half);

    CHECK(u[2].atw);
    CHECK_STR(u[2].mac, "02000000c0c1");
    CHECK_STR(u[2].name, "Heat Pump");

    mh_ata_t two[2];
    CHECK_INT(context(two, 2), 2);
    CHECK_INT(mh_context_parse("{\"buildings\":[]}", two, 2), 0);
    CHECK_INT(mh_context_parse("{\"other\":1}", two, 2), -1);
    CHECK_INT(mh_context_parse("[", two, 2), -1);
}

static void test_to_kb(void)
{
    mh_ata_t u[4];
    CHECK_INT(context(u, 4), 3);
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    memset(&caps, 0, sizeof(caps));
    mh_to_kb(&u[0], false, &st, &caps);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_HEAT) |
                              KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(caps.setpoint_min, 10);
    CHECK_FLOAT(caps.setpoint_max, 31);
    CHECK_FLOAT(caps.setpoint_step, 0.5);
    CHECK(caps.fan_auto && caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 4);
    CHECK(caps.swing_v && !caps.swing_h);
    CHECK(caps.room_temp && !caps.outdoor_temp);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 22.5);
    CHECK(isnan(st.setpoint[KB_MODE_FAN]));
    CHECK_INT(st.fan, KB_FAN_QUIET); // speed one of five
    CHECK(st.swing_v && !st.swing_h);
    CHECK_FLOAT(st.room_temp, 21.5);

    kb_state_init(&st);
    memset(&caps, 0, sizeof(caps));
    mh_to_kb(&u[1], true, &st, &caps);
    CHECK_INT(caps.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    CHECK_FLOAT(caps.setpoint_min, 19);
    CHECK_FLOAT(caps.setpoint_max, 30);
    CHECK_FLOAT(caps.setpoint_step, 1);
    CHECK(!caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 3);
    CHECK(!caps.swing_v && caps.swing_h);
    CHECK(!st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_INT(st.fan, KB_FAN_AUTO);
}

static cJSON *parse(const char *s)
{
    cJSON *o = s ? cJSON_Parse(s) : NULL;
    CHECK(o != NULL);
    return o;
}

static const char *str(const cJSON *o, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(o, key));
}

static bool is_null(const cJSON *o, const char *key)
{
    return cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(o, key));
}

static void test_commands(void)
{
    mh_ata_t u[4], after;
    CHECK_INT(context(u, 4), 3);
    char *body[2];
    mh_mode_t pending = MH_MODE_NONE;

    // Setpoint and fan on a running unit: rounded and clamped; every key is
    // there, null when unchanged.
    kb_change_t c = {.mask = KB_CHG_SETPOINT | KB_CHG_FAN, .setpoint = 23.3f, .setpoint_mode = -1, .fan = KB_FAN_L4};
    CHECK_INT(mh_command(&u[0], &c, &pending, 3, 0, body, &after), KB_CHG_SETPOINT | KB_CHG_FAN);
    CHECK(body[0] && !body[1]);
    cJSON *o = parse(body[0]);
    CHECK_FLOAT(cJSON_GetObjectItemCaseSensitive(o, "setTemperature")->valuedouble, 23.5);
    CHECK_STR(str(o, "setFanSpeed"), "Five"); // level 4 of quiet and four
    CHECK(is_null(o, "power") && is_null(o, "operationMode") && is_null(o, "vaneVerticalDirection") &&
          is_null(o, "vaneHorizontalDirection") && is_null(o, "temperatureIncrementOverride") &&
          is_null(o, "inStandbyMode"));
    CHECK_INT(cJSON_GetArraySize(o), 8);
    cJSON_Delete(o);
    free(body[0]);
    CHECK_FLOAT(after.set_temp, 23.5);
    CHECK_INT(after.fan, 5);

    c = (kb_change_t){.mask = KB_CHG_SETPOINT, .setpoint = 40, .setpoint_mode = -1};
    mh_command(&u[0], &c, &pending, 3, 0, body, &after);
    CHECK_FLOAT(after.set_temp, 31); // heat's range
    free(body[0]);
    // A setpoint for a mode the unit isn't in changes nothing it keeps.
    c = (kb_change_t){.mask = KB_CHG_SETPOINT, .setpoint = 20, .setpoint_mode = KB_MODE_COOL};
    CHECK_INT(mh_command(&u[0], &c, &pending, 3, 0, body, &after), 0);
    CHECK(!body[0] && !body[1]);

    // A mode for an off unit waits for the power-on, which carries it.
    c = (kb_change_t){.mask = KB_CHG_MODE, .mode = KB_MODE_DRY};
    CHECK_INT(mh_command(&u[1], &c, &pending, 5, 0, body, &after), KB_CHG_MODE);
    CHECK(!body[0] && !body[1]);
    CHECK_INT(pending, MH_MODE_DRY);
    CHECK_INT(after.mode, MH_MODE_DRY);
    c = (kb_change_t){.mask = KB_CHG_POWER, .power = true};
    CHECK_INT(mh_command(&u[1], &c, &pending, 5, 0, body, &after), KB_CHG_POWER | KB_CHG_MODE);
    o = parse(body[0]);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "power")));
    CHECK_STR(str(o, "operationMode"), "Dry");
    cJSON_Delete(o);
    free(body[0]);
    CHECK_INT(pending, MH_MODE_NONE);

    // A power-on always names the mode, the unit's own without a pending one.
    c = (kb_change_t){.mask = KB_CHG_POWER, .power = true};
    mh_command(&u[1], &c, &pending, 5, 0, body, &after);
    o = parse(body[0]);
    CHECK_STR(str(o, "operationMode"), "Cool");
    cJSON_Delete(o);
    free(body[0]);
    // A mode that wasn't read is never sent, not even with a power-on.
    mh_ata_t unread = u[1];
    unread.mode = MH_MODE_NONE;
    c = (kb_change_t){.mask = KB_CHG_POWER, .power = true};
    CHECK_INT(mh_command(&unread, &c, &pending, 5, 0, body, &after), KB_CHG_POWER);
    o = parse(body[0]);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(o, "power")));
    CHECK(is_null(o, "operationMode"));
    cJSON_Delete(o);
    free(body[0]);
    CHECK_INT(after.mode, MH_MODE_NONE);
    // Power-off alone.
    c = (kb_change_t){.mask = KB_CHG_POWER, .power = false};
    mh_command(&u[0], &c, &pending, 3, 0, body, &after);
    o = parse(body[0]);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(o, "power")));
    CHECK(is_null(o, "operationMode"));
    cJSON_Delete(o);
    free(body[0]);

    // Both vane axes: two requests, one axis each. Stopping a swing goes
    // back to the last fixed position.
    c = (kb_change_t){.mask = KB_CHG_SWING_V | KB_CHG_SWING_H, .swing_v = false, .swing_h = true};
    CHECK_INT(mh_command(&u[0], &c, &pending, 3, 0, body, &after), KB_CHG_SWING_V | KB_CHG_SWING_H);
    CHECK(body[0] && body[1]);
    o = parse(body[0]);
    CHECK_STR(str(o, "vaneVerticalDirection"), "Three");
    CHECK(is_null(o, "vaneHorizontalDirection"));
    cJSON_Delete(o);
    o = parse(body[1]);
    CHECK_STR(str(o, "vaneHorizontalDirection"), "Swing");
    CHECK(is_null(o, "vaneVerticalDirection"));
    cJSON_Delete(o);
    free(body[0]);
    free(body[1]);
    // The horizontal axis alone goes in the first body.
    c = (kb_change_t){.mask = KB_CHG_SWING_H, .swing_h = false};
    mh_command(&u[0], &c, &pending, 3, 4, body, &after);
    CHECK(body[0] && !body[1]);
    o = parse(body[0]);
    CHECK_STR(str(o, "vaneHorizontalDirection"), "RightCentre");
    cJSON_Delete(o);
    free(body[0]);

    // Three speeds: levels one to three, no quiet.
    c = (kb_change_t){.mask = KB_CHG_FAN, .fan = KB_FAN_L2};
    mh_command(&u[1], &c, &pending, 5, 0, body, &after);
    o = parse(body[0]);
    CHECK_STR(str(o, "setFanSpeed"), "Two");
    cJSON_Delete(o);
    free(body[0]);

    // Overlay.
    mh_ata_t shown = u[0];
    after.fan = 4;
    after.mode = MH_MODE_COOL;
    mh_overlay(&shown, &after, KB_CHG_FAN);
    CHECK_INT(shown.fan, 4);
    CHECK_INT(shown.mode, MH_MODE_HEAT);
}

static void test_energy(void)
{
    char q[200];
    // 2026-01-14 00:30:00 UTC to 10:05: from floored to the hour.
    CHECK(mh_energy_query(1768350600LL, 1768385100LL, q, sizeof(q)));
    CHECK_STR(q, "from=2026-01-14%2000%3A00&to=2026-01-14%2010%3A05&interval=Hour"
                 "&measure=cumulative_energy_consumed_since_last_upload");
    // Over a day: the last 23 hours.
    CHECK(mh_energy_query(1768350600LL - 86400, 1768385100LL, q, sizeof(q)));
    CHECK(strncmp(q, "from=2026-01-13%2011%3A00&", 26) == 0);
    double wh = -1;
    CHECK(mh_energy_sum("{\"deviceId\":\"x\",\"measureData\":[{\"deviceId\":\"x\",\"type\":\"t\",\"values\":["
                        "{\"time\":\"2026-01-14 00:00:00.000000000\",\"value\":\"100.0\"},"
                        "{\"time\":\"2026-01-14 01:00:00.000000000\",\"value\":\"6553600.0\"},"
                        "{\"time\":\"2026-01-14 02:00:00.000000000\",\"value\":250}]}]}",
                        &wh));
    CHECK_FLOAT(wh, 350); // the wrapped hour skipped
    CHECK(mh_energy_sum("{\"measureData\":[]}", &wh));
    CHECK_FLOAT(wh, 0);
    CHECK(!mh_energy_sum("{}", &wh));
}

int main(void)
{
    test_pkce();
    test_urls();
    test_page();
    test_jar();
    test_tokens();
    test_context();
    test_to_kb();
    test_commands();
    test_energy();
    return check_done();
}
