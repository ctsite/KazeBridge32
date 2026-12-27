// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Daikin Onecta integration's pure parts: the requests
// of the sign-in and what the answers mean, tokens, the request budget, the
// list as it arrives, the mapping to kb_core's kinds, and commands. The
// fixtures under fixtures/onecta/ were written by hand, with fake
// identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "check.h"
#include "kb_webauth.h"
#include "onecta_proto.h"

static const oc_app_t APP = {"example-key", "example-client", "example-secret"};
#define CDC "https://cdc.example"
#define API "https://api.example/v1"
#define OP(mode, rest) "\"/operationModes/" mode rest "\""

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/onecta/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
        exit(1);
    }
    return s;
}

// ---- Sign-in ------------------------------------------------------------------

static void test_requests(void)
{
    char url[OC_URL_CAP], v[OC_URL_CAP], why[OC_WHY_LEN];
    CHECK(oc_url_authorize(url, sizeof(url), CDC, &APP, "chal", "0011"));
    CHECK(!strncmp(url, CDC "/oidc/op/v1.0/example-key/authorize?client_id=example-client&", 73));
    CHECK(kb_wa_url_param(url, "redirect_uri", v, sizeof(v)));
    CHECK_STR(v, "daikinunified://cdc/");
    CHECK(kb_wa_url_param(url, "scope", v, sizeof(v)));
    CHECK_STR(v, "openid onecta:onecta.application offline_access");
    CHECK(kb_wa_url_param(url, "code_challenge_method", v, sizeof(v)));
    CHECK_STR(v, "S256");
    CHECK(kb_wa_url_param(url, "state", v, sizeof(v)));
    CHECK_STR(v, "0011");

    // The page's address is a value itself, with encoded values of its own.
    CHECK(oc_url_bootstrap(url, sizeof(url), CDC, &APP, "ab+cd=="));
    CHECK(!strncmp(url, CDC "/accounts.webSdkBootstrap?apiKey=example-key&pageURL=https%3A%2F%2Fid.daikin.eu%2F", 84));
    CHECK(kb_wa_url_param(url, "pageURL", v, sizeof(v)));
    CHECK(strstr(v, "context=ab%2Bcd%3D%3D&client_id=example-client&mode=login&") != NULL);
    CHECK(!oc_url_bootstrap(url, 64, CDC, &APP, "ab"));

    CHECK(oc_url_continue(url, sizeof(url), CDC, &APP, "ab+cd==", "st2.x/y"));
    CHECK_STR(url, CDC "/oidc/op/v1.0/example-key/authorize/continue?context=ab%2Bcd%3D%3D&login_token=st2.x%2Fy");

    CHECK(oc_login_form(url, sizeof(url), &APP, "a+b@example.com", "p&w=\xc3\xa9"));
    CHECK(!strncmp(url, "loginID=a%2Bb%40example.com&password=p%26w%3D%C3%A9&", 52));
    CHECK(strstr(url, "&APIKey=example-key&") && strstr(url, "gig_client_id%3Dexample-client"));
    CHECK(!strstr(url, "riskContext"));
    CHECK(!oc_login_form(url, 200, &APP, "a@example.com", "p"));

    CHECK(oc_code_form(url, sizeof(url), "st2.abc/def", "ver"));
    CHECK_STR(url, "grant_type=authorization_code&code=st2.abc%2Fdef&redirect_uri=daikinunified%3A%2F%2Fcdc%2F&code_verifier=ver");
    CHECK(oc_renew_form(url, sizeof(url), "r/t"));
    CHECK_STR(url, "grant_type=refresh_token&refresh_token=r%2Ft");
    CHECK(oc_basic(url, sizeof(url), &APP));
    CHECK_STR(url, "Basic ZXhhbXBsZS1jbGllbnQ6ZXhhbXBsZS1zZWNyZXQ=");

    CHECK(oc_context("https://id.daikin.eu/cdc/onecta/oidc/proxy.html?context=ab%2Bcd%3D%3D&mode=login", v, sizeof(v), why));
    CHECK_STR(v, "ab+cd==");
    CHECK(!oc_context("https://id.daikin.eu/x?error=invalid_request&error_description=bad%20client", v, sizeof(v), why));
    CHECK_STR(why, "bad client");
    CHECK(!oc_unknown_app("https://id.daikin.eu/cdc/onecta/oidc/proxy.html?context=ab%2Bcd%3D%3D&mode=login"));
    CHECK(oc_unknown_app("https://id.daikin.eu/x?error=invalid_request&error_description=bad%20client"));
    const char *unknown = "https://id.daikin.eu/cdc/onecta/oidc/proxy.html?mode=error"
                          "&errorMessage=The+client+was+not+found.&errorCode=unauthorized_client&state=00&client_id=x";
    CHECK(oc_unknown_app(unknown));
    CHECK(!oc_context(unknown, v, sizeof(v), why));
    CHECK_STR(why, "The client was not found.");
    CHECK(!oc_unknown_app("https://id.daikin.eu/x?errorCode=server_error"));
    CHECK(!oc_unknown_app(NULL));
    CHECK(!oc_context(NULL, v, sizeof(v), why));

    CHECK(oc_code("daikinunified://cdc/?code=st2.abc%2Fdef&state=0011", "0011", v, sizeof(v), why));
    CHECK_STR(v, "st2.abc/def");
    CHECK(oc_code("daikinunified://cdc/?code=x", "0011", v, sizeof(v), why));
    CHECK(!oc_code("daikinunified://cdc/?code=x&state=0012", "0011", v, sizeof(v), why));
    CHECK_STR(why, "an answer to another request");
    CHECK(!oc_code("daikinunified://cdc/?error=access_denied&error_description=no%20consent", "0", v, sizeof(v), why));
    CHECK_STR(why, "no consent");
    CHECK(!oc_code("https://id.daikin.eu/?code=x", "0", v, sizeof(v), why));
    CHECK(!oc_code("daikinunified://cdc/?code=0123456789", "0", v, 8, why)); // never half of one
}

static oc_login_t login(const char *body, long *code)
{
    static char token[64];
    oc_login_t r = oc_login_read(body, code, token, sizeof(token));
    CHECK((r == OC_LOGIN_OK) == (token[0] != '\0'));
    return r;
}

static void test_login(void)
{
    long code;
    char token[8];
    CHECK_INT(login("{\"errorCode\":0,\"sessionInfo\":{\"login_token\":\"st2.x\"}}", &code), OC_LOGIN_OK);
    CHECK_INT(login("{\"errorCode\":0,\"UID\":\"1\"}", &code), OC_LOGIN_UNREADABLE);
    CHECK_INT(oc_login_read("{\"errorCode\":0,\"sessionInfo\":{\"login_token\":\"st2.long\"}}", &code, token, sizeof(token)),
              OC_LOGIN_UNREADABLE);
    CHECK_INT(login("{\"errorCode\":206001,\"regToken\":\"r\",\"sessionInfo\":{\"login_token\":\"st2.x\"}}", &code),
              OC_LOGIN_UNFINISHED);
    CHECK_INT(code, 206001);
    CHECK_INT(login("{\"errorCode\":403042}", &code), OC_LOGIN_WRONG);
    CHECK_INT(login("{\"errorCode\":403047}", &code), OC_LOGIN_WRONG);
    CHECK_INT(login("{\"errorCode\":401020}", &code), OC_LOGIN_LOCKED);
    CHECK_INT(login("{\"errorCode\":403120}", &code), OC_LOGIN_LOCKED);
    CHECK_INT(login("{\"errorCode\":403101}", &code), OC_LOGIN_TWO_STEP);
    CHECK_INT(login("{\"errorCode\":400006}", &code), OC_LOGIN_REFUSED);
    CHECK_INT(login("{\"errorCode\":500001}", &code), OC_LOGIN_LATER);
    CHECK_INT(login("<html>", &code), OC_LOGIN_UNREADABLE);
    CHECK_INT(code, -1);
    CHECK_INT(login(NULL, &code), OC_LOGIN_UNREADABLE);
}

static void test_tokens(void)
{
    char why[OC_WHY_LEN];
    CHECK_INT(oc_tokens_class(200, "{\"access_token\":\"a\"}", true, why), OC_TOKENS_OK);
    CHECK_INT(oc_tokens_class(200, "{}", false, why), OC_TOKENS_LATER);
    CHECK_INT(oc_tokens_class(400, "{\"error\":\"invalid_grant\",\"error_description\":\"x\"}", false, why), OC_TOKENS_ENDED);
    CHECK_STR(why, "invalid_grant");
    CHECK_INT(oc_tokens_class(401, "{\"error\":\"invalid_grant\"}", false, why), OC_TOKENS_ENDED);
    // The service's own answer to made-up identifiers.
    CHECK_INT(oc_tokens_class(403, "{\"error\":\"invalid_client\",\"error_description\":\"Client authentication failed.\"}",
                              false, why), OC_TOKENS_WITHDRAWN);
    CHECK_INT(oc_tokens_class(403, "<html>Request blocked</html>", false, why), OC_TOKENS_LATER);
    CHECK_STR(why, "");
    CHECK_INT(oc_tokens_class(500, "", false, why), OC_TOKENS_LATER);
    CHECK_INT(oc_tokens_class(400, "{\"error\":\"user@example.com is locked\"}", false, why), OC_TOKENS_LATER);
    CHECK_STR(why, ""); // nothing that may name the person

    CHECK_INT(oc_renew_in(3600), 3300);
    CHECK_INT(oc_renew_in(0), 3300);
    CHECK_INT(oc_renew_in(300), 150);
    CHECK_INT(oc_renew_wait(1), 120);
    CHECK_INT(oc_renew_wait(2), 300);
    CHECK_INT(oc_renew_wait(9), 600);
}

static void test_budget(void)
{
    oc_limits_t l;
    oc_limits_init(&l);
    CHECK_INT(oc_list_every(&l), 300);
    CHECK_INT(oc_pause(&l), 60);
    oc_limits_header(&l, "x-ratelimit-limit-DAY", "3000");
    oc_limits_header(&l, "X-RateLimit-Remaining-day", "2999");
    CHECK_INT(oc_list_every(&l), 300);
    oc_limits_header(&l, "X-RateLimit-Remaining-day", "99");
    CHECK_INT(oc_list_every(&l), 1800);
    oc_limits_header(&l, "X-RateLimit-Remaining-day", "x");
    CHECK_INT(l.day_left, 99);
    oc_limits_header(&l, "X-RateLimit-Limit-day", "200");
    oc_limits_header(&l, "X-RateLimit-Remaining-day", "180");
    CHECK_INT(oc_list_every(&l), 1800);
    oc_limits_header(&l, "Retry-After", "0");
    CHECK_INT(oc_pause(&l), 1);
    oc_limits_header(&l, "Retry-After", "999999");
    CHECK_INT(oc_pause(&l), 86400);
    oc_limits_header(&l, "Retry-After", "Wed, 21 Oct 2026 07:28:00 GMT");
    CHECK_INT(oc_pause(&l), 86400);

    // Without a word from the service: 15 in any minute, the first at once.
    oc_burst_t b = {0};
    oc_limits_init(&l);
    for (int i = 0; i < OC_BURST; i++) {
        CHECK_INT(oc_burst_wait(&b, &l, 1000 + i * 100), 0);
    }
    CHECK_INT(oc_burst_wait(&b, &l, 3000), 58000);
    CHECK_INT(oc_burst_wait(&b, &l, 61000), 0);
    CHECK_INT(oc_burst_wait(&b, &l, 61000), 100);
    // With one: until the minute is over when fewer than three are left.
    l.minute_left = 10;
    CHECK_INT(oc_burst_wait(&b, &l, 61050), 0);
    l.minute_left = 2;
    CHECK_INT(oc_burst_wait(&b, &l, 71050), 50000);
    CHECK_INT(oc_burst_wait(&b, &l, 121050), 0);
}

// ---- The list ------------------------------------------------------------------

typedef struct {
    oc_unit_t u[8];
    int n;
} got_t;

static void on_object(const char *object, size_t len, void *ctx)
{
    got_t *g = ctx;
    CHECK_INT(strlen(object), len);
    cJSON *o = cJSON_Parse(object);
    CHECK(o != NULL);
    if (g->n < 8 && oc_unit_read(o, &g->u[g->n])) {
        g->n++;
    }
    cJSON_Delete(o);
}

static bool feed(const char *text, size_t piece, size_t max, got_t *g, int *left_out)
{
    memset(g, 0, sizeof(*g));
    oc_list_t *l = oc_list_new(max, on_object, g);
    size_t len = strlen(text);
    for (size_t i = 0; i < len; i += piece) {
        if (!oc_list_feed(l, text + i, len - i < piece ? len - i : piece)) {
            break;
        }
    }
    bool whole = oc_list_whole(l);
    if (left_out) {
        *left_out = oc_list_left_out(l);
    }
    oc_list_free(l);
    return whole;
}

// A fixture's first unit, with `find` replaced by `put` in its text.
static oc_unit_t unit_with(const char *name, const char *find, const char *put)
{
    char *s = fixture(name);
    cJSON *min = cJSON_Parse(s);
    free(s);
    s = cJSON_PrintUnformatted(min);
    cJSON_Delete(min);
    char *at = find ? strstr(s, find) : NULL;
    if (find) {
        CHECK(at != NULL);
    }
    char *text = calloc(1, strlen(s) + (put ? strlen(put) : 0) + 1);
    if (at) {
        memcpy(text, s, (size_t)(at - s));
        strcat(text, put);
        strcat(text, at + strlen(find));
    } else {
        strcpy(text, s);
    }
    got_t g;
    CHECK(feed(text, 1460, 65536, &g, NULL));
    CHECK_INT(g.n, 1);
    free(text);
    free(s);
    return g.u[0];
}

static cJSON *reversed(const cJSON *o)
{
    if (!cJSON_IsObject(o) && !cJSON_IsArray(o)) {
        return cJSON_Duplicate(o, true);
    }
    cJSON *r = cJSON_IsObject(o) ? cJSON_CreateObject() : cJSON_CreateArray();
    const cJSON *c;
    cJSON_ArrayForEach(c, o) {
        if (cJSON_IsObject(o)) {
            cJSON *v = reversed(c);
            // A copied value brought its name along.
            cJSON_free(v->string);
            v->string = strdup(c->string);
            cJSON_InsertItemInArray(r, 0, v);
        } else {
            cJSON_AddItemToArray(r, reversed(c));
        }
    }
    return r;
}

static void check_wall_unit(const oc_unit_t *u)
{
    CHECK_STR(u->id, "00000000-0000-4000-8000-000000000001");
    CHECK_STR(u->local, "020000000001");
    CHECK_STR(u->mac, "02:00:00:00:00:01");
    CHECK_STR(u->point, "climateControl");
    CHECK_STR(u->name, "Living Room");
    CHECK_STR(u->model, "FTXM35R");
    CHECK_STR(u->gateway, "BRP069C4x");
    CHECK_STR(u->firmware, "2.6.2");
    CHECK_INT(u->kind, KB_KIND_CLIMATE);
    CHECK(u->online && !u->hub && !u->holiday);
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    kb_caps_init(&caps);
    oc_unit_to_kb(u, &st, &caps);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_COOL);
    CHECK_INT(caps.modes, (1 << KB_MODE_COUNT) - 1);
    CHECK_FLOAT(kb_state_setpoint(&st), 25.5);
    CHECK_FLOAT(st.setpoint[KB_MODE_HEAT], 21);
    CHECK_FLOAT(st.setpoint[KB_MODE_DRY], NAN);
    CHECK_FLOAT(caps.setpoint_min, 10);
    CHECK_FLOAT(caps.setpoint_max, 33);
    CHECK_FLOAT(caps.setpoint_step, 0.5);
    CHECK_INT(st.fan, KB_FAN_L3);
    CHECK(caps.fan_control && caps.fan_auto && caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(st.swing_v && !st.swing_h && caps.swing_v && caps.swing_h);
    CHECK_FLOAT(st.room_temp, 26);
    CHECK_FLOAT(st.outdoor_temp, 31.5);
    CHECK(caps.room_temp && caps.outdoor_temp && !caps.humidity && !caps.energy);
    CHECK_INT(caps.features, KB_FEAT_POWERFUL);
    CHECK_INT(st.features, 0);
}

static void test_list(void)
{
    char *s = fixture("wall_unit.json");
    static const size_t PIECES[] = {1, 7, 1460, 1000000};
    got_t g;
    for (size_t i = 0; i < 4; i++) {
        CHECK(feed(s, PIECES[i], 65536, &g, NULL));
        CHECK_INT(g.n, 1);
        check_wall_unit(&g.u[0]);
    }
    // Keys in any order.
    cJSON *o = cJSON_Parse(s), *r = reversed(o);
    char *t = cJSON_Print(r);
    CHECK(strstr(t, "\"id\"") < strstr(t, "\"managementPoints\""));
    CHECK(feed(t, 7, 65536, &g, NULL));
    CHECK_INT(g.n, 1);
    check_wall_unit(&g.u[0]);
    free(t);
    cJSON_Delete(o);
    cJSON_Delete(r);

    // Two, with brackets and quotes in strings between; one that is too long.
    int left_out;
    CHECK(feed("[{\"id\":\"a\",\"x\":\"]}\\\"{[\"},{\"id\":\"b\"}]", 1, 64, &g, &left_out));
    CHECK_INT(g.n, 2);
    CHECK_STR(g.u[1].id, "b");
    CHECK_INT(left_out, 0);
    CHECK(feed("[{\"id\":\"a\",\"x\":\"]}\\\"{[\"},{\"id\":\"b\"}]", 3, 12, &g, &left_out));
    CHECK_INT(g.n, 1);
    CHECK_STR(g.u[0].id, "b");
    CHECK_INT(left_out, 1);
    // Nothing on the account, half a list, and no list at all.
    CHECK(feed(" [ ]\n", 1, 64, &g, NULL));
    CHECK_INT(g.n, 0);
    CHECK(!feed("[{\"id\":\"a\"},{\"id\":", 5, 64, &g, NULL));
    CHECK(!feed("[{\"id\":\"a\"}", 5, 64, &g, NULL));
    CHECK(!feed("{\"message\":\"Unauthorized\"}", 5, 64, &g, NULL));
    CHECK(!feed("", 5, 64, &g, NULL));
    free(s);

    oc_unit_t u;
    cJSON *bad = cJSON_Parse("{\"id\":\"../x?y\"}");
    CHECK(!oc_unit_read(bad, &u)); // it goes into an address
    cJSON_Delete(bad);
}

static void test_units(void)
{
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    kb_caps_init(&caps);
    // Dry: the fan is automatic, and no louver or target; what the unit
    // offers over all its modes stays, so no accessory changes.
    oc_unit_t u = unit_with("wall_unit.json", "\"value\":\"cooling\"", "\"value\":\"dry\"");
    oc_unit_to_kb(&u, &st, &caps);
    CHECK_INT(st.mode, KB_MODE_DRY);
    CHECK_INT(st.fan, KB_FAN_AUTO);
    CHECK(!st.swing_v && !st.swing_h);
    CHECK_FLOAT(kb_state_setpoint(&st), NAN);
    CHECK_INT(caps.fan_levels, 5);
    CHECK(caps.swing_v && caps.swing_h);

    u = unit_with("wall_unit.json", "\"value\":\"cooling\"", "\"value\":\"humidification\"");
    CHECK_INT(u.mode, KB_MODE_DRY);
    // The sign some adapters lose.
    u = unit_with("wall_unit.json", "\"value\":31.5", "\"value\":251");
    CHECK_FLOAT(u.outdoor, -5);
    u = unit_with("wall_unit.json", "\"value\":31.5", "\"value\":130");
    CHECK_FLOAT(u.outdoor, NAN);
    u = unit_with("wall_unit.json", "\"minValue\":18,\"maxValue\":33,\"stepValue\":0.5",
                  "\"minValue\":18,\"maxValue\":33,\"stepValue\":0.1");
    CHECK_FLOAT(u.target[KB_MODE_COOL].step, 0.5);
    u = unit_with("wall_unit.json", "\"isCloudConnectionUp\":{\"settable\":false,\"value\":true}",
                  "\"isCloudConnectionUp\":{\"settable\":false,\"value\":false}");
    CHECK(!u.online);
    // No MAC address: a stable id from the cloud's.
    u = unit_with("wall_unit.json", "\"macAddress\"", "\"other\"");
    CHECK_INT(strlen(u.local), 16);
    CHECK_STR(u.mac, "");
    u = unit_with("wall_unit.json", "\"value\":\"Living Room\"", "\"value\":\"\"");
    CHECK_STR(u.name, "FTXM35R");

    u = unit_with("heat_pump.json", NULL, NULL);
    CHECK_INT(u.kind, KB_KIND_UNKNOWN);
    CHECK_STR(u.local, "020000000002");
    CHECK(!u.hub);
    u = unit_with("heat_pump.json", "\"deviceModel\":\"Altherma\",", "");
    CHECK_INT(u.kind, KB_KIND_UNKNOWN); // for its hot water tank
    u = unit_with("heat_pump.json", "\"Altherma\"", "\"homehub\"");
    CHECK(u.hub);
}

static void test_purifier(void)
{
    oc_unit_t u = unit_with("air_purifier.json", NULL, NULL);
    CHECK_INT(u.kind, KB_KIND_AIR_PURIFIER);
    CHECK_STR(u.local, "020000000004");
    CHECK_STR(u.name, "MC80Z");
    kb_state_t st;
    kb_caps_t caps;
    kb_state_init(&st);
    kb_caps_init(&caps);
    oc_unit_to_kb(&u, &st, &caps);
    CHECK(st.power);
    CHECK_INT(caps.modes, 7);
    CHECK_STR(caps.mode_names[0], "Manual");
    CHECK_STR(caps.mode_names[3], "Anti-Pollen");
    CHECK_INT(st.mode, 0);
    CHECK_INT(st.fan, KB_FAN_L2);
    CHECK(caps.fan_control && caps.fan_auto && !caps.fan_quiet);
    CHECK_INT(caps.fan_levels, 4);
    CHECK_INT(st.pm25, 2);
    CHECK_INT(st.pm10, 2);
    CHECK_FLOAT(st.humidity, 56);
    CHECK_FLOAT(st.room_temp, 21);
    CHECK(caps.pm25 && caps.pm10 && caps.humidity && caps.room_temp && !caps.outdoor_temp);
}

// ---- Commands ------------------------------------------------------------------

static kb_change_t change(uint32_t mask)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = mask;
    return c;
}

// The plan as text: "characteristic body; …".
static const char *plan(const oc_unit_t *u, const kb_change_t *c, bool fresh)
{
    static char out[2048];
    oc_step_t s[OC_STEPS_MAX];
    int n;
    out[0] = '\0';
    oc_plan_t r = oc_plan(u, c, fresh, s, &n);
    if (r != OC_PLAN_OK) {
        return r == OC_PLAN_NO_MODE ? "no mode" : "nothing";
    }
    for (int i = 0; i < n; i++) {
        char url[256], body[160];
        CHECK(oc_step_url(url, sizeof(url), API, u, &s[i]));
        CHECK(oc_step_body(body, sizeof(body), &s[i]));
        cJSON *j = cJSON_Parse(body);
        CHECK(j != NULL);
        cJSON_Delete(j);
        size_t len = strlen(out);
        snprintf(out + len, sizeof(out) - len, "%s%s %s", i ? "; " : "", strrchr(url, '/') + 1, body);
    }
    return out;
}

static void test_commands(void)
{
    oc_unit_t u = unit_with("wall_unit.json", NULL, NULL);
    char url[256];
    CHECK(oc_step_url(url, sizeof(url), API, &u, &(oc_step_t){.set = OC_SET_POWER}));
    CHECK_STR(url, API "/gateway-devices/00000000-0000-4000-8000-000000000001/management-points/climateControl/"
                   "characteristics/onOffMode");
    CHECK(!oc_step_url(url, 40, API, &u, &(oc_step_t){.set = OC_SET_POWER}));

    kb_change_t c = change(KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT);
    c.power = true;
    c.mode = KB_MODE_HEAT;
    c.setpoint = 22;
    u.power = 0;
    CHECK_STR(plan(&u, &c, true),
              "onOffMode {\"value\":\"on\"}; operationMode {\"value\":\"heating\"}; "
              "temperatureControl {\"path\":" OP("heating", "/setpoints/roomTemperature") ",\"value\":22}");
    c.setpoint = 35; // over the mode's range
    CHECK(strstr(plan(&u, &c, true), "\"value\":31}") != NULL);
    c.setpoint = 21.4f;
    CHECK(strstr(plan(&u, &c, true), "\"value\":21.5}") != NULL);
    // Off goes alone.
    c.power = false;
    u.power = 1;
    CHECK_STR(plan(&u, &c, true), "onOffMode {\"value\":\"off\"}");
    // What a fresh list shows already is left out, but not what an older
    // one shows: the remote may have changed it.
    c = change(KB_CHG_POWER);
    c.power = true;
    CHECK_STR(plan(&u, &c, true), "");
    CHECK_STR(plan(&u, &c, false), "onOffMode {\"value\":\"on\"}");

    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_L2;
    CHECK_STR(plan(&u, &c, true), "fanControl {\"path\":" OP("cooling", "/fanSpeed/modes/fixed") ",\"value\":2}");
    u.fan[KB_MODE_COOL].now = OC_FAN_AUTO;
    CHECK_STR(plan(&u, &c, true),
              "fanControl {\"path\":" OP("cooling", "/fanSpeed/currentMode") ",\"value\":\"fixed\"}; "
              "fanControl {\"path\":" OP("cooling", "/fanSpeed/modes/fixed") ",\"value\":2}");
    c.fan = KB_FAN_LEVEL(9);
    CHECK(strstr(plan(&u, &c, true), "\"value\":5}") != NULL);
    c.fan = KB_FAN_QUIET;
    CHECK_STR(plan(&u, &c, true), "fanControl {\"path\":" OP("cooling", "/fanSpeed/currentMode") ",\"value\":\"quiet\"}");
    // Only what the mode offers: dry has the automatic fan alone.
    u.mode = KB_MODE_DRY;
    c.fan = KB_FAN_L2;
    CHECK_STR(plan(&u, &c, false), "nothing");
    c = change(KB_CHG_SWING_V | KB_CHG_SETPOINT);
    c.swing_v = true;
    c.setpoint = 24;
    CHECK_STR(plan(&u, &c, false), "nothing");
    c.setpoint_mode = KB_MODE_HEAT; // another mode's target can be set
    CHECK(strstr(plan(&u, &c, false), "/operationModes/heating/setpoints/") != NULL);
    u.mode = KB_MODE_COOL;

    c = change(KB_CHG_SWING_V | KB_CHG_SWING_H);
    c.swing_h = true;
    CHECK_STR(plan(&u, &c, true),
              "fanControl {\"path\":" OP("cooling", "/fanDirection/vertical/currentMode") ",\"value\":\"stop\"}; "
              "fanControl {\"path\":" OP("cooling", "/fanDirection/horizontal/currentMode") ",\"value\":\"swing\"}");
    c = change(KB_CHG_FEATURES);
    c.feature_mask = KB_FEAT_POWERFUL | KB_FEAT_ECONO;
    c.feature_values = KB_FEAT_POWERFUL;
    CHECK_STR(plan(&u, &c, true), "powerfulMode {\"value\":\"on\"}"); // it has no econoMode
    c = change(KB_CHG_MODE);
    c.mode = KB_MODE_FAN;
    u.modes = KB_MODE_BIT(KB_MODE_COOL);
    CHECK_STR(plan(&u, &c, true), "no mode");

    oc_unit_t a = unit_with("air_purifier.json", "\"value\":\"manualFan\"", "\"value\":\"econo\"");
    c = change(KB_CHG_FAN);
    c.fan = KB_FAN_L4;
    CHECK_STR(plan(&a, &c, true),
              "airPurificationMode {\"value\":\"manualFan\"}; "
              "fanControl {\"path\":\"/airPurificationModes/manualFan/fanSpeed/modes/fixed\",\"value\":4}");
    c.fan = KB_FAN_AUTO;
    CHECK_STR(plan(&a, &c, true), "airPurificationMode {\"value\":\"autoFan\"}");
    c = change(KB_CHG_MODE);
    c.mode = 5;
    CHECK_STR(plan(&a, &c, true), "airPurificationMode {\"value\":\"auto\"}");
    c.mode = 7;
    CHECK_STR(plan(&a, &c, true), "no mode");
}

static void test_answers(void)
{
    char why[OC_WHY_LEN];
    CHECK_INT(oc_answer(204, "", why), OC_ANSWER_DONE);
    CHECK_INT(oc_answer(401, "{\"message\":\"Unauthorized\"}", why), OC_ANSWER_TOKEN);
    CHECK_INT(oc_answer(429, NULL, why), OC_ANSWER_LIMITED);
    CHECK_INT(oc_answer(503, "<html>", why), OC_ANSWER_AGAIN);
    CHECK_INT(oc_answer(400, "{\"code\":\"READ_ONLY_CHARACTERISTIC\",\"message\":\"x\"}", why), OC_ANSWER_REFUSED);
    CHECK_STR(why, "READ_ONLY_CHARACTERISTIC");
    CHECK_INT(oc_answer(403, "", why), OC_ANSWER_REFUSED);
}

static void test_overlay(void)
{
    const oc_unit_t list = unit_with("wall_unit.json", NULL, NULL);
    kb_change_t c = change(KB_CHG_SETPOINT | KB_CHG_FAN | KB_CHG_FEATURES);
    c.setpoint = 23;
    c.fan = KB_FAN_AUTO;
    c.feature_mask = c.feature_values = KB_FEAT_POWERFUL;
    oc_step_t s[OC_STEPS_MAX];
    int n;
    CHECK_INT(oc_plan(&list, &c, true, s, &n), OC_PLAN_OK);
    CHECK_INT(n, 3);
    oc_overlay_t o = {0};
    oc_overlay_add(&o, s, n, 100000);
    // A list from before the command, and one that lags.
    oc_unit_t u = list;
    oc_overlay_lay(&o, &u, 90000, 101000);
    CHECK_FLOAT(u.target[KB_MODE_COOL].value, 23);
    CHECK_INT(u.fan[KB_MODE_COOL].now, OC_FAN_AUTO);
    CHECK_INT(u.feat_on, KB_FEAT_POWERFUL);
    u = list;
    u.target[KB_MODE_COOL].value = 23; // only this has arrived
    oc_overlay_lay(&o, &u, 120000, 121000);
    CHECK_INT(o.n, 2);
    CHECK_INT(u.fan[KB_MODE_COOL].now, OC_FAN_AUTO);
    // A new command takes the place of an older one for the same thing.
    c = change(KB_CHG_FEATURES);
    c.feature_mask = KB_FEAT_POWERFUL;
    CHECK_INT(oc_plan(&u, &c, true, s, &n), OC_PLAN_OK);
    CHECK_INT(n, 1);
    oc_overlay_add(&o, s, n, 130000);
    CHECK_INT(o.n, 2);
    u = list;
    oc_overlay_lay(&o, &u, 140000, 141000);
    CHECK_INT(u.feat_on, 0);
    CHECK_INT(u.fan[KB_MODE_COOL].now, OC_FAN_AUTO);
    // After three minutes the list has the last word.
    u = list;
    oc_overlay_lay(&o, &u, 311000, 311000);
    CHECK_INT(o.n, 0);
    CHECK_INT(u.fan[KB_MODE_COOL].now, OC_FAN_FIXED);
}

// The app's client ID and secret, from the file both the firmware and the
// website have.
static void test_ids(void)
{
    oc_ids_t ids, back;
    char *file = check_read_file("../components/kb_int_onecta/onecta-app.json", NULL);
    CHECK(oc_ids_parse(file, &ids));
    CHECK(ids.revision >= 1 && ids.client[0] && ids.secret[0]);
    free(file);
    cJSON *o = oc_ids_doc(&ids);
    CHECK(oc_ids_get(o, &back));
    CHECK(back.revision == ids.revision);
    CHECK_STR(back.client, ids.client);
    CHECK_STR(back.secret, ids.secret);
    cJSON_Delete(o);

#define IDS(rev, client, secret) \
    "{\"schema\":1,\"revision\":" rev ",\"client\":\"" client "\",\"secret\":\"" secret "\",\"new\":[1]}"
    CHECK(oc_ids_parse(IDS("7", "c-1", "s_2.~"), &ids));
    CHECK(ids.revision == 7);
    const char *const NOT[] = {
        NULL, "", "[]", "<html>", "{\"schema\":2,\"revision\":1,\"client\":\"c\",\"secret\":\"s\"}",
        "{\"schema\":1,\"client\":\"c\",\"secret\":\"s\"}", IDS("0", "c", "s"), IDS("-1", "c", "s"), IDS("\"2\"", "c", "s"),
        IDS("2", "", "s"), IDS("2", "c", ""), IDS("2", "a:b", "s"), IDS("2", "c&x=1", "s"), IDS("2", "c", "s\\r\\nX: y"),
        IDS("2", "0123456789012345678901234567890123456789012345678901234567890123456789", "s"),
    };
    for (size_t i = 0; i < sizeof(NOT) / sizeof(NOT[0]); i++) {
        CHECK(!oc_ids_parse(NOT[i], &ids));
        CHECK(ids.revision == 0 && !ids.client[0] && !ids.secret[0]);
    }
}

int main(void)
{
    test_requests();
    test_ids();
    test_login();
    test_tokens();
    test_budget();
    test_list();
    test_units();
    test_purifier();
    test_commands();
    test_answers();
    test_overlay();
    return check_done();
}
