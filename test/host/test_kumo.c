// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the kumo integration (Mitsubishi Electric in the United
// States and Canada): the local interface's token, sign-ins, the three
// paths' readings and commands, capabilities, auto's band, the rules for
// units that are off, liveness, the account document, and the limits.
// fixtures/kumo/ holds made-up values and identifiers.

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "kb_crypto.h"
#include "kumo_model.h"
#include "kumo_proto.h"

#define PASS "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwd"
#define CRYPTO "0123000102030405ee"

static cJSON *parse(const char *text)
{
    char *s = strdup(text);
    cJSON *o = km_json(s, strlen(s));
    free(s);
    return o;
}

static cJSON *fixture(const char *path)
{
    size_t len;
    char *s = check_read_file(path, &len);
    CHECK(s != NULL);
    cJSON *o = s ? km_json(s, len) : NULL;
    CHECK(o != NULL);
    free(s);
    return o;
}

// ---- 1. The token -----------------------------------------------------------------------

static void test_token(void)
{
    km_key_t k;
    char t[KM_TOKEN_LEN];
    CHECK(km_key_parse(PASS, CRYPTO, &k));
    CHECK_INT(k.p_len, 30);
    CHECK(km_token(&k, KM_LOCAL_STATUS, strlen(KM_LOCAL_STATUS), t));
    CHECK_STR(t, "625b3147bcfcae679d6afd56531f308b1afd62047339845520c0e08e71343b7e");

    // The bytes a command is built as are the bytes that are signed.
    km_want_t w = {.mask = KM_W_MODE | KM_W_COOL | KM_W_HEAT, .mode = KB_MODE_COOL, .cool = 24, .heat = 20};
    char *body = km_local_command(&w, 5);
    CHECK_STR(body, "{\"c\":{\"indoorUnit\":{\"status\":{\"mode\":\"cool\",\"spCool\":24,\"spHeat\":20}}}}");
    CHECK(km_token(&k, body, strlen(body), t));
    CHECK_STR(t, "e0c8ba788d04005f15b4b1b18159635ffdfb1b2841851d91539bbecbe19dfb79");
    free(body);

    // Only the first nine bytes of a longer cryptoSerial count.
    km_key_t longer;
    char t2[KM_TOKEN_LEN];
    CHECK(km_key_parse(PASS, "0123000102030405EEaabbcc", &longer));
    CHECK(km_token(&longer, KM_LOCAL_STATUS, strlen(KM_LOCAL_STATUS), t2));
    CHECK_STR(t2, "625b3147bcfcae679d6afd56531f308b1afd62047339845520c0e08e71343b7e");

    CHECK(!km_key_parse(PASS, "0123000102030405", &k));   // eight bytes
    CHECK(!km_key_parse(PASS, "0123000102030405e", &k));  // half a byte
    CHECK(!km_key_parse(PASS, "0123000102030405zz", &k));
    CHECK(!km_key_parse("not base64!", CRYPTO, &k));
    CHECK(!km_key_parse("", CRYPTO, &k));
    CHECK(!km_key_parse(NULL, NULL, &k));
}

// ---- 2. A token's life ----------------------------------------------------------------------

static char *jwt(const char *payload)
{
    char b[512];
    CHECK(kb_base64_encode(b, sizeof(b), payload, strlen(payload)));
    char *out = malloc(600);
    strcpy(out, "aGVhZA.");
    char *p = out + strlen(out);
    for (const char *s = b; *s && *s != '='; s++) {
        *p++ = *s == '+' ? '-' : *s == '/' ? '_' : *s;
    }
    strcpy(p, ".c2ln");
    return out;
}

static void test_jwt(void)
{
    static const struct {
        const char *payload;
        int life;
    } CASE[] = {
        {"{\"sub\":1,\"iat\":1764580000,\"exp\":1764581200}", 1200},
        {"{\"iat\":1764580000,\"exp\":1767172000,\"n\":\"\xC3\xBF\xC3\xBE\xC3\xBE\"}", 2592000},
        {"{\"iat\":1764580000}", -1},
        {"{\"iat\":1764581200,\"exp\":1764580000}", -1},
        {"{\"exp\":1764580000,\"iat\":0}", -1},
        {"[]", -1},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        char *t = jwt(CASE[i].payload);
        CHECK_INT(km_jwt_life(t), CASE[i].life);
        free(t);
    }
    CHECK_INT(km_jwt_life("a.!!!.c"), -1);
    CHECK_INT(km_jwt_life("a.b"), -1);
    CHECK_INT(km_jwt_life("a..c"), -1);
    CHECK_INT(km_jwt_life(""), -1);
    CHECK_INT(km_jwt_life(NULL), -1);
}

// ---- 3. Signing in to v3 ----------------------------------------------------------------------

static void test_v3_sign_in(void)
{
    char *b = km_sign_in_body("person@example.com", "p\"w\\", KM_V3_APP_VERSION);
    CHECK_STR(b, "{\"username\":\"person@example.com\",\"password\":\"p\\\"w\\\\\",\"appVersion\":\"3.2.4\"}");
    free(b);
    b = km_v3_refresh_body("r.r.r");
    CHECK_STR(b, "{\"refresh\":\"r.r.r\"}");
    free(b);

    static const struct {
        int http;
        const char *body;
        km_sign_t want;
    } CASE[] = {
        {200, "{\"id\":\"x\",\"token\":{\"access\":\"a\",\"refresh\":\"r\"}}", KM_SIGN_OK},
        {200, "{\"access\":\"a\",\"refresh\":\"r\"}", KM_SIGN_OK},
        {200, "{\"token\":{\"access\":\"a\"}}", KM_SIGN_TROUBLE},
        {200, "null", KM_SIGN_TROUBLE},
        {200, "<html>", KM_SIGN_TROUBLE},
        {400, "{\"error\":\"usernameOrPasswordIncorrect\"}", KM_SIGN_REFUSED},
        {401, "{}", KM_SIGN_REFUSED},
        {403, "{\"error\":\"usernameOrPasswordIncorrect\"}", KM_SIGN_REFUSED},
        {403, "<html>", KM_SIGN_REFUSED},
        {403, "{\"error\":\"tooManyRequests\"}", KM_SIGN_LOCKED},
        {400, "{\"error\":{\"login\":\"rateLimitExceeded\"}}", KM_SIGN_LOCKED},
        {429, "", KM_SIGN_LOCKED},
        {500, "{\"error\":\"internalError\"}", KM_SIGN_COUNTRY},
        {503, "", KM_SIGN_TROUBLE},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        cJSON *o = parse(CASE[i].body);
        km_sign_t v = km_v3_sign_verdict(CASE[i].http, o);
        CHECK_INT(v, CASE[i].want);
        char *a, *r;
        bool tokens = km_v3_tokens(o, &a, &r);
        CHECK_INT(tokens, CASE[i].want == KM_SIGN_OK);
        if (tokens) {
            CHECK_STR(a, "a");
            CHECK_STR(r, "r");
        }
        free(a);
        free(r);
        cJSON_Delete(o);
    }
}

// ---- 6. v3 records --------------------------------------------------------------------------------

static void test_v3_lists(void)
{
    char ids[2][KM_SITE_LEN];
    cJSON *o = parse("[{\"id\":\"site-1\",\"name\":\"Home\"},{\"id\":\"../x\"},{\"id\":\"site-2\"},{\"id\":\"site-3\"}]");
    CHECK_INT(km_v3_sites(o, ids, 2), 2);
    CHECK_STR(ids[0], "site-1");
    CHECK_STR(ids[1], "site-2"); // the one that would leave its URL is passed over
    cJSON_Delete(o);
    CHECK_INT(km_v3_sites(NULL, ids, 2), 0);

    km_rec_t r[8];
    o = fixture("fixtures/kumo/v3_zones.json");
    CHECK_INT(km_v3_zones(o, r, 0, 8), 3);
    CHECK_STR(r[0].serial, "0000A1B2C3D4");
    CHECK_STR(r[0].name, "Bedroom");
    CHECK(!r[0].headless && !r[0].has_caps && !r[0].pass[0]);
    CHECK_STR(r[1].name, "B\xC3\xBCro");
    CHECK(r[2].headless);
    CHECK_INT(km_v3_zones(o, r, 3, 5), 5); // a second site's zones go behind
    cJSON_Delete(o);
}

static bool device(const char *patch, km_state_t *st, char model[KM_MODEL_LEN])
{
    cJSON *o = fixture("fixtures/kumo/v3_device.json");
    cJSON *p = patch ? parse(patch) : NULL;
    const cJSON *e;
    cJSON_ArrayForEach(e, p)
    {
        cJSON_ReplaceItemInObjectCaseSensitive(o, e->string, cJSON_Duplicate(e, true));
    }
    bool ok = km_v3_device(o, st, model);
    cJSON_Delete(p);
    cJSON_Delete(o);
    return ok;
}

static void test_v3_device(void)
{
    km_state_t st;
    char model[KM_MODEL_LEN];
    CHECK(device(NULL, &st, model));
    CHECK(st.power && st.connected && !st.placeholder);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    CHECK_INT(st.prev_mode, KB_MODE_COOL);
    CHECK_FLOAT(st.cool, 25.5);
    CHECK_FLOAT(st.heat, 21);
    CHECK_FLOAT(st.room, 20.5);
    CHECK(isnan(st.humidity));
    CHECK_INT(st.fan, KM_FAN_AUTO);
    CHECK_INT(st.vane, KM_VANE_MIDVERTICAL);
    CHECK(!st.pending_cool && !st.pending_heat);
    CHECK_INT(st.updated_s, 1796119200);
    CHECK_STR(model, "MSZ-XX09NA");
    CHECK_STR(st.odd, "");

    static const struct {
        const char *word;
        int mode;
    } MODE[] = {{"auto", KB_MODE_AUTO}, {"autoCool", KB_MODE_AUTO}, {"autoHeat", KB_MODE_AUTO},
                {"cool", KB_MODE_COOL}, {"dry", KB_MODE_DRY},       {"vent", KB_MODE_FAN}};
    for (int i = 0; i < 6; i++) {
        char p[64];
        snprintf(p, sizeof(p), "{\"operationMode\":\"%s\"}", MODE[i].word);
        CHECK(device(p, &st, model));
        CHECK(st.power);
        CHECK_INT(st.mode, MODE[i].mode);
    }

    // power 0 is off, whatever the mode says; the mode is the one before.
    CHECK(device("{\"power\":0,\"operationMode\":\"dry\"}", &st, model));
    CHECK(!st.power);
    CHECK_INT(st.mode, -1);
    CHECK_INT(st.prev_mode, KB_MODE_DRY);
    CHECK(device("{\"power\":0,\"operationMode\":\"off\"}", &st, model));
    CHECK(!st.power);
    CHECK_INT(st.prev_mode, KB_MODE_COOL);

    CHECK(device("{\"realValues\":{\"spHeat\":19.5},\"humidity\":41,\"connected\":false}", &st, model));
    CHECK(st.pending_heat && !st.pending_cool && !st.connected);
    CHECK_FLOAT(st.humidity, 41);

    CHECK(device("{\"operationMode\":\"unset\",\"fanSpeed\":\"unset\",\"airDirection\":\"unset\",\"roomTemp\":0}", &st, model));
    CHECK(st.placeholder);

    // Words nobody has seen: named for the log, and no guess.
    CHECK(device("{\"operationMode\":\"turbo\",\"fanSpeed\":\"gale\"}", &st, model));
    CHECK(st.power);
    CHECK_INT(st.mode, -1);
    CHECK_INT(st.fan, KM_FAN_UNKNOWN);
    CHECK_STR(st.odd, "mode turbo");

    CHECK(!km_v3_device(NULL, &st, model));
    cJSON *o = parse("{\"error\":\"x\"}");
    CHECK(!km_v3_device(o, &st, model));
    char why[40];
    km_v3_error(o, why, sizeof(why));
    CHECK_STR(why, "x");
    cJSON_Delete(o);
    o = parse("{\"error\":{\"commands\":\"invalidSpCoolIncrement\"}}");
    km_v3_error(o, why, sizeof(why));
    CHECK_STR(why, "invalidSpCoolIncrement");
    cJSON_Delete(o);
    o = parse("{\"error\":{\"0000A1B2C3D4\":{\"commands\":[\"" KM_V3_NEEDS_MODE "\"]}}}");
    km_v3_error(o, why, sizeof(why));
    CHECK_STR(why, KM_V3_NEEDS_MODE);
    cJSON_Delete(o);
    km_v3_error(NULL, why, sizeof(why));
    CHECK_STR(why, "");

    km_limits_t lim;
    char mac[KM_MAC_LEN], fw[KM_FW_LEN];
    o = parse("{\"mac\":\"02:00:5E:00:53:0A\",\"firmwareVersion\":\"02.06.12\",\"minSetPoint\":18,\"maxSetPoint\":28}");
    CHECK(km_v3_limits(o, &lim, mac, fw));
    CHECK_STR(mac, "02005e00530a");
    CHECK_STR(fw, "02.06.12");
    CHECK_FLOAT(lim.min_cool, 18);
    CHECK_FLOAT(lim.max_heat, 28);
    cJSON_Delete(o);

    CHECK_INT(km_iso_time("1970-01-01T00:00:00Z"), 0); // before 2000: no record's time
    CHECK_INT(km_iso_time("2000-02-29T12:34:56Z"), 951827696);
    CHECK_INT(km_iso_time("2026-12-22T00:00:00.123+02:00"), 1797890400);
    CHECK_INT(km_iso_time("2026-12-22"), 0);
    CHECK_INT(km_iso_time(""), 0);
}

// ---- 7. v2 status ---------------------------------------------------------------------------------

static km_v2_t v2(const char *status, km_state_t *st)
{
    char s[600];
    snprintf(s, sizeof(s), "[true,\"t\",[[%s]]]", status);
    cJSON *o = parse(s);
    km_v2_t r = km_v2_status(200, o, st);
    cJSON_Delete(o);
    return r;
}

static void test_v2(void)
{
    km_state_t st;
    cJSON *o = fixture("fixtures/kumo/v2_status.json");
    CHECK_INT(km_v2_status(200, o, &st), KM_V2_OK);
    cJSON_Delete(o);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_AUTO); // 35: auto, cooling
    CHECK_FLOAT(st.cool, 24.5);
    CHECK_FLOAT(st.heat, 20);
    CHECK_FLOAT(st.room, 24);
    CHECK_INT(st.fan, KM_FAN_QUIET);
    CHECK_INT(st.vane, KM_VANE_SWING);
    CHECK_INT(st.silent_s, 4);

    static const int MODE[][2] = {{1, KB_MODE_HEAT}, {2, KB_MODE_DRY}, {3, KB_MODE_COOL}, {7, KB_MODE_FAN},
                                  {8, KB_MODE_AUTO}, {33, KB_MODE_AUTO}, {35, KB_MODE_AUTO}};
    for (int i = 0; i < 7; i++) {
        char s[200];
        snprintf(s, sizeof(s),
                 "{\"power\":1,\"operation_mode\":%d,\"sp_cool\":null,\"fan_speed\":%d,\"air_direction\":%d,"
                 "\"status_display\":{\"filter\":false}}", MODE[i][0], i, i);
        CHECK_INT(v2(s, &st), KM_V2_OK);
        CHECK(st.power);
        CHECK_INT(st.mode, MODE[i][1]);
        CHECK(isnan(st.cool));
        static const uint8_t FAN[] = {KM_FAN_AUTO, KM_FAN_SUPER_QUIET, KM_FAN_QUIET, KM_FAN_LOW, KM_FAN_UNKNOWN,
                                      KM_FAN_POWERFUL, KM_FAN_SUPER_POWERFUL};
        CHECK_INT(st.fan, FAN[i]);
        CHECK_INT(st.vane, i == 6 ? KM_VANE_UNKNOWN : KM_VANE_AUTO + i);
        CHECK_INT(st.silent_s, -1);
    }
    CHECK_INT(v2("{\"power\":0,\"operation_mode\":3}", &st), KM_V2_OK);
    CHECK(!st.power);
    CHECK_INT(st.prev_mode, KB_MODE_COOL);
    CHECK_INT(v2("{\"power\":1,\"operation_mode\":16}", &st), KM_V2_OK);
    CHECK(!st.power);

    static const struct {
        int http;
        const char *body;
        km_v2_t want, taken;
    } CASE[] = {
        {200, "[false]", KM_V2_TOKEN, KM_V2_TOKEN},  {200, "null", KM_V2_TOKEN, KM_V2_TOKEN},
        {401, "", KM_V2_TOKEN, KM_V2_TOKEN},         {403, "[true]", KM_V2_TOKEN, KM_V2_TOKEN},
        {200, "[true]", KM_V2_ODD, KM_V2_OK},        {200, "[true,\"t\",[[]]]", KM_V2_ODD, KM_V2_OK},
        {200, "[true,\"t\",[[{}]]]", KM_V2_ODD, KM_V2_OK}, {200, "{}", KM_V2_ODD, KM_V2_ODD},
        {500, "[true]", KM_V2_ODD, KM_V2_ODD},       {200, "", KM_V2_ODD, KM_V2_ODD},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        o = parse(CASE[i].body);
        CHECK_INT(km_v2_status(CASE[i].http, o, &st), CASE[i].want);
        CHECK_INT(km_v2_taken(CASE[i].http, o), CASE[i].taken);
        cJSON_Delete(o);
    }
    char *q = km_v2_query("tok", "0000A1B2C3D4");
    CHECK_STR(q, "[\"tok\",[\"0000A1B2C3D4\"]]");
    free(q);
}

// ---- 8. Local answers -------------------------------------------------------------------------------

static km_local_t local(const char *text, const char *a, const char *b, km_state_t *st, char *why)
{
    char *s = strdup(text);
    cJSON *root;
    km_local_t res;
    const cJSON *n = km_local_reply(s, strlen(s), a, b, &root, &res, why, 64);
    CHECK_INT(n != NULL, res == KM_LOCAL_OK);
    if (n && st) {
        CHECK(km_local_state(n, st));
    }
    cJSON_Delete(root);
    free(s);
    return res;
}

static void test_local(void)
{
    km_state_t st;
    char why[64];
    CHECK_INT(local("{\"r\":{\"indoorUnit\":{\"status\":{\"roomTemp\":19.5,\"mode\":\"off\",\"spCool\":25.5,\"spHeat\":22.5,"
                    "\"vaneDir\":\"vertical\",\"fanSpeed\":\"Low\",\"runTest\":0}}}}",
                    "indoorUnit", "status", &st, why), KM_LOCAL_OK);
    CHECK(!st.power);
    CHECK_INT(st.mode, -1);
    CHECK_FLOAT(st.heat, 22.5);
    CHECK_INT(st.fan, KM_FAN_LOW);
    CHECK_INT(st.vane, KM_VANE_VERTICAL);
    CHECK_INT(local("{\"r\":{\"indoorUnit\":{\"status\":{\"mode\":\"autoHeat\",\"spCool\":25,\"spHeat\":21}}}}",
                    "indoorUnit", "status", &st, why), KM_LOCAL_OK);
    CHECK(st.power);
    CHECK_INT(st.mode, KB_MODE_AUTO);

    static const struct {
        const char *text;
        km_local_t want;
    } CASE[] = {
        {"{\"_api_error\":\"device_authentication_error\"}", KM_LOCAL_REFUSED},
        {"{\"_api_error\":\"serializer_error\"}", KM_LOCAL_MEMORY},
        {"{\"r\":{\"indoorUnit\":{\"status\":{\"mode\":\"cool\",\"x\":{\"y\":\"__no_memory\"}}}}}", KM_LOCAL_MEMORY},
        {"{\"_api_error\":\"__set_out_of_bounds\"}", KM_LOCAL_VALUE},
        {"{\"r\":{\"indoorUnit\":{\"status\":{\"mode\":\"__set_no_such_option\"}}}}", KM_LOCAL_VALUE},
        {"{\"_api_error\":\"something\"}", KM_LOCAL_ODD},
        {"{\"r\":{\"indoorUnit\":{}}}", KM_LOCAL_ODD},
        {"{\"r\":null}", KM_LOCAL_ODD},
        {"<html>", KM_LOCAL_ODD},
        {"", KM_LOCAL_ODD},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        CHECK_INT(local(CASE[i].text, "indoorUnit", "status", NULL, why), CASE[i].want);
        CHECK(why[0]);
    }

    // Names stored in the unit come padded with bytes that are no text.
    CHECK_INT(local("{\"r\":{\"adapter\":{\"status\":{\"name\":\"Den\xFF\xFF\xFF\",\"b\":\"\\\xFF\",\"autoModePrevention\":true}}}}",
                    "adapter", "status", NULL, why), KM_LOCAL_OK);

    // An answer nested deeper than any real one is not handed to the parser.
    char deep[600];
    memset(deep, '[', 500);
    deep[500] = '\0';
    CHECK_INT(local(deep, "indoorUnit", "status", NULL, why), KM_LOCAL_ODD);

    cJSON *o = parse("{\"uuid\":\"u\",\"humidity\":43.5,\"temperature\":21}");
    CHECK_FLOAT(km_local_humidity(o), 43.5);
    cJSON_Delete(o);
    o = parse("{\"humidity\":43.5}"); // no uuid: no sensor there
    CHECK(isnan(km_local_humidity(o)));
    cJSON_Delete(o);
    o = parse("{\"indoorHumid\":38}");
    CHECK_FLOAT(km_local_humidity(o), 38);
    cJSON_Delete(o);
    CHECK(isnan(km_local_humidity(NULL)));
}

// ---- 9. Capabilities ------------------------------------------------------------------------------------

static void caps_of(const char *profile, const char *adapter, km_caps_t *caps)
{
    cJSON *p = parse(profile), *a = adapter ? parse(adapter) : NULL;
    km_profile_t prof;
    km_limits_t lim;
    CHECK(km_profile(p, &prof));
    km_local_limits(a, &lim);
    km_caps_make(&prof, &lim, caps);
    cJSON_Delete(p);
    cJSON_Delete(a);
}

#define PROFILE(FANS, MORE)                                                                                            \
    "{\"numberOfFanSpeeds\":" FANS ",\"hasFanSpeedAuto\":true,\"hasVaneSwing\":true,\"hasModeDry\":true," MORE           \
    "\"hasModeVent\":true,\"usesSetPointInDryMode\":true"
#define RANGES                                                                                                         \
    ",\"minimumSetPoints\":{\"cool\":16,\"heat\":10,\"auto\":16},\"maximumSetPoints\":{\"cool\":31,\"heat\":31,\"auto\":31}}"

static void test_caps(void)
{
    // The same unit through each of the three.
    km_profile_t p;
    km_limits_t lim;
    km_caps_t us, ca, own;
    cJSON *o = fixture("fixtures/kumo/v3_profile.json");
    CHECK(km_profile(o, &p));
    cJSON_Delete(o);
    km_limits_init(&lim);
    km_caps_make(&p, &lim, &us);
    o = fixture("fixtures/kumo/local_profile.json");
    CHECK(km_profile(cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "r"), "indoorUnit"), "profile"), &p));
    cJSON_Delete(o);
    km_caps_make(&p, &lim, &own);
    CHECK(km_caps_same(&us, &own));
    p.auto_flag = -1;
    lim.auto_on = 1; // as v2 has it
    km_caps_make(&p, &lim, &ca);
    CHECK(km_caps_same(&us, &ca));
    CHECK_INT(us.modes, 0x1F);

    kb_state_t ks;
    kb_caps_t kc;
    km_state_t st;
    kb_state_init(&ks);
    kb_caps_init(&kc);
    km_state_init(&st);
    km_to_kb(&st, &us, &ks, &kc);
    CHECK(kc.fan_control && kc.fan_auto && kc.fan_quiet && kc.swing_v && !kc.swing_h && kc.room_temp && !kc.humidity);
    CHECK_INT(kc.fan_levels, 4);
    CHECK_FLOAT(kc.setpoint_min, 10); // the widest of the modes'
    CHECK_FLOAT(kc.setpoint_max, 31);
    CHECK_FLOAT(kc.setpoint_step, 0.5);
    CHECK(!kc.energy && !kc.outdoor_temp);

    km_caps_t c;
    caps_of(PROFILE("4", "\"hasModeHeat\":true,") RANGES, NULL, &c);
    CHECK_INT(c.fans, 4);
    caps_of(PROFILE("3", "\"hasModeHeat\":true,") RANGES, NULL, &c);
    CHECK_INT(c.fans, 3);
    km_to_kb(&st, &c, &ks, &kc);
    CHECK_INT(kc.fan_levels, 3);
    CHECK(!kc.fan_quiet);
    caps_of(PROFILE("1", "") RANGES, NULL, &c);
    CHECK(!c.fans && !c.fan_auto);
    km_to_kb(&st, &c, &ks, &kc);
    CHECK(!kc.fan_control && !kc.fan_auto);

    // Narrowed by the person; limits that would leave nothing are ignored.
    caps_of(PROFILE("5", "\"hasModeHeat\":true,") RANGES,
            "{\"userMinCoolSetPoint\":20,\"userMaxHeatSetPoint\":26,\"userHasModeDry\":true,\"userHasModeHeat\":true}", &c);
    CHECK_FLOAT(c.cool.min, 20);
    CHECK_FLOAT(c.cool.max, 31);
    CHECK_FLOAT(c.heat.max, 26);
    CHECK_FLOAT(c.autom.min, 20);
    CHECK_FLOAT(c.autom.max, 26);
    caps_of(PROFILE("5", "\"hasModeHeat\":true,") RANGES, "{\"userMinCoolSetPoint\":0,\"userMaxHeatSetPoint\":0}", &c);
    CHECK_FLOAT(c.cool.min, 16);
    CHECK_FLOAT(c.heat.max, 31);

    // The installer's switches.
    caps_of(PROFILE("5", "\"hasModeHeat\":true,") RANGES,
            "{\"autoModePrevention\":true,\"userHasModeDry\":false,\"userHasModeHeat\":false}", &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_AUTO) | KB_MODE_BIT(KB_MODE_FAN));
    static const char NO_AUTO[] = ",\"minimumSetPoints\":{\"cool\":16,\"heat\":10},\"maximumSetPoints\":{\"cool\":31,\"heat\":31}}";
    char s[600];
    snprintf(s, sizeof(s), "%s%s", PROFILE("5", "\"hasModeHeat\":true,\"hasModeAuto\":true,"), NO_AUTO);
    caps_of(s, "{\"autoModePrevention\":true}", &c);
    CHECK(!(c.modes & KB_MODE_BIT(KB_MODE_AUTO)));
    caps_of(s, "{\"autoModePrevention\":false}", &c);
    CHECK(c.modes & KB_MODE_BIT(KB_MODE_AUTO));

    // Cooling only: nothing of heating is left over.
    caps_of(PROFILE("3", "\"hasModeHeat\":false,")
            ",\"minimumSetPoints\":{\"cool\":19},\"maximumSetPoints\":{\"cool\":30}}", NULL, &c);
    CHECK_INT(c.modes, KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY) | KB_MODE_BIT(KB_MODE_FAN));
    st.cool = 24;
    st.heat = 20;
    km_to_kb(&st, &c, &ks, &kc);
    CHECK_FLOAT(kc.setpoint_min, 19);
    CHECK_FLOAT(kc.setpoint_max, 30);
    CHECK(isnan(ks.setpoint[KB_MODE_HEAT]) && isnan(ks.setpoint[KB_MODE_AUTO]));
    CHECK_FLOAT(ks.setpoint[KB_MODE_DRY], 24);

    // Stored and read back, by this version and around another one's keys.
    c.humidity = true;
    cJSON *j = km_caps_to_json(&c);
    cJSON_AddStringToObject(j, "later", "x");
    km_caps_t back;
    CHECK(km_caps_from_json(j, &back));
    CHECK(km_caps_same(&c, &back));
    cJSON_DeleteItemFromObject(j, "heat");
    CHECK(km_caps_from_json(j, &back));
    cJSON_Delete(j);
    CHECK(!km_caps_from_json(NULL, &back)); // the defaults, then
    CHECK_INT(back.modes, 0x1F);
    CHECK(!km_profile(NULL, &p));
    o = parse("[]");
    CHECK(!km_profile(o, &p));
    cJSON_Delete(o);

    // Speeds there and back.
    for (int fans = 3; fans <= 5; fans++) {
        for (int f = KM_FAN_AUTO; f <= KM_FAN_SUPER_POWERFUL; f++) {
            uint8_t k = km_fan_to_kb((uint8_t)f, fans);
            CHECK(k <= KB_FAN_LEVEL(4));
            CHECK_INT(km_fan_to_kb(km_fan_from_kb(k, fans), fans), k);
        }
    }
    CHECK_INT(km_fan_to_kb(KM_FAN_SUPER_QUIET, 5), KB_FAN_QUIET);
    CHECK_INT(km_fan_to_kb(KM_FAN_SUPER_POWERFUL, 5), KB_FAN_L4);
    CHECK_INT(km_fan_to_kb(KM_FAN_SUPER_POWERFUL, 4), KB_FAN_L4);
    CHECK_INT(km_fan_to_kb(KM_FAN_SUPER_QUIET, 3), KB_FAN_L1);
    CHECK_INT(km_fan_to_kb(KM_FAN_SUPER_POWERFUL, 3), KB_FAN_L3);
    CHECK_INT(km_fan_from_kb(KB_FAN_L3, 3), KM_FAN_POWERFUL);
    CHECK_INT(km_fan_from_kb(KB_FAN_QUIET, 3), KM_FAN_QUIET);
    CHECK_INT(km_fan_to_kb(KM_FAN_UNKNOWN, 5), 0xFF);
}

// ---- 10. Commands --------------------------------------------------------------------------------------

static const char *const VIA_NAME[] = {"local", "US", "CA"};

static char *encode(km_via_t via, const km_want_t *w, int fans)
{
    return via == KM_VIA_LOCAL ? km_local_command(w, fans)
           : via == KM_VIA_US  ? km_v3_command("S1", w)
                               : km_v2_command("tok", "S1", w);
}

static void model(km_model_t *m, const char *mode, km_via_t via, int64_t now)
{
    km_caps_t caps;
    km_caps_default(&caps);
    km_model_init(m, &caps, -1);
    char s[200];
    snprintf(s, sizeof(s), "{\"mode\":\"%s\",\"spCool\":25,\"spHeat\":20,\"roomTemp\":21,\"fanSpeed\":\"low\",\"vaneDir\":\"midpoint\"}",
             mode);
    cJSON *o = parse(s);
    km_state_t st;
    CHECK(km_local_state(o, &st));
    cJSON_Delete(o);
    char why[64];
    CHECK_INT(km_model_take(m, &st, via, now, 0, why, sizeof(why)), KM_TAKEN);
}

static kb_change_t change(void)
{
    kb_change_t c;
    kb_change_init(&c);
    return c;
}

static kb_change_t power(bool on)
{
    kb_change_t c = change();
    c.mask = KB_CHG_POWER;
    c.power = on;
    return c;
}

static kb_change_t target(float t)
{
    kb_change_t c = change();
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = t;
    return c;
}

static kb_change_t to_mode(int mode)
{
    kb_change_t c = change();
    c.mask = KB_CHG_MODE;
    c.mode = (uint8_t)mode;
    return c;
}

// Plan a change and send it: the body that went out, or "" for none.
static const char *send(km_model_t *m, const kb_change_t *c, km_via_t via, int64_t now)
{
    static char out[300];
    km_want_t w;
    out[0] = '\0';
    if (km_model_plan(m, c, &w) != KM_PLAN_SEND) {
        CHECK_INT(w.mask, 0);
        return out;
    }
    char *b = encode(via, &w, m->caps.fans);
    CHECK(b != NULL);
    snprintf(out, sizeof(out), "%s", b ? b : "");
    free(b);
    km_model_sent(m, &w, via, now, 0);
    return out;
}

static void test_bodies(void)
{
    static const struct {
        km_want_t w;
        int fans;
        const char *local, *us, *ca;
    } CASE[] = {
        {{.mask = KM_W_OFF | KM_W_COOL, .cool = 24}, 5, "{\"mode\":\"off\"}", "{\"operationMode\":\"off\"}",
         "{\"power\":0,\"operationMode\":16}"},
        {{.mask = KM_W_MODE, .mode = KB_MODE_FAN}, 5, "{\"mode\":\"vent\"}", "{\"operationMode\":\"vent\"}",
         "{\"power\":1,\"operationMode\":7}"},
        {{.mask = KM_W_MODE | KM_W_HEAT, .mode = KB_MODE_HEAT, .heat = 21.5f}, 5, "{\"mode\":\"heat\",\"spHeat\":21.5}",
         "{\"operationMode\":\"heat\",\"spHeat\":21.5}", "{\"power\":1,\"operationMode\":1,\"spHeat\":21.5}"},
        {{.mask = KM_W_MODE | KM_W_COOL, .mode = KB_MODE_DRY, .cool = 23}, 5, "{\"mode\":\"dry\",\"spCool\":23}",
         "{\"operationMode\":\"dry\",\"spCool\":23}", "{\"power\":1,\"operationMode\":2,\"spCool\":23}"},
        {{.mask = KM_W_FAN | KM_W_VANE, .unit_on = true, .fan = KM_FAN_LOW, .vane = KM_VANE_SWING}, 4,
         "{\"fanSpeed\":\"Low\",\"vaneDir\":\"swing\"}", "{\"fanSpeed\":\"low\",\"airDirection\":\"swing\"}",
         "{\"fanSpeed\":3,\"airDirection\":7}"},
        {{.mask = KM_W_FAN | KM_W_VANE, .unit_on = true, .fan = KM_FAN_SUPER_POWERFUL, .vane = KM_VANE_HORIZONTAL}, 5,
         "{\"fanSpeed\":\"superPowerful\",\"vaneDir\":\"horizontal\"}",
         "{\"fanSpeed\":\"superPowerful\",\"airDirection\":\"horizontal\"}", "{\"fanSpeed\":6,\"airDirection\":1}"},
        // Refused by the encoders themselves: values, and no mode, for a
        // unit not known to be on.
        {{.mask = KM_W_COOL, .cool = 24}, 5, NULL, NULL, NULL},
        {{.mask = KM_W_FAN | KM_W_VANE, .fan = KM_FAN_AUTO, .vane = KM_VANE_AUTO}, 5, NULL, NULL, NULL},
        {{.mask = KM_W_MID, .unit_on = true, .mid = 22}, 5, NULL, NULL, NULL},
        {{.mask = 0, .unit_on = true}, 5, NULL, NULL, NULL},
    };
    for (size_t i = 0; i < sizeof(CASE) / sizeof(CASE[0]); i++) {
        const char *want[] = {CASE[i].local, CASE[i].us, CASE[i].ca};
        static const char *const WRAP[] = {"{\"c\":{\"indoorUnit\":{\"status\":%s}}}",
                                           "{\"deviceSerial\":\"S1\",\"commands\":%s}", "[\"tok\",{\"S1\":%s}]"};
        for (int via = 0; via < 3; via++) {
            char *b = encode((km_via_t)via, &CASE[i].w, CASE[i].fans);
            if (!want[via]) {
                CHECK(b == NULL);
            } else {
                char s[300];
                snprintf(s, sizeof(s), WRAP[via], want[via]);
                CHECK_STR(b, s);
            }
            free(b);
        }
    }
}

static void test_commands(void)
{
    km_model_t m;
    km_state_t st;
    kb_change_t c;
    for (int v = 0; v < 3; v++) {
        km_via_t via = (km_via_t)v;
        // On: values go alone, in the mode it is in, within that mode's range.
        model(&m, "cool", via, 1000);
        c = target(23.4f);
        CHECK(strstr(send(&m, &c, via, 1000), "{\"spCool\":23.5}") != NULL);
        c = target(8);
        CHECK(strstr(send(&m, &c, via, 1000), "{\"spCool\":16}") != NULL);
        model(&m, "heat", via, 1000);
        c = target(8);
        CHECK(strstr(send(&m, &c, via, 1000), "{\"spHeat\":10}") != NULL);
        // For another mode than the one it is in: that mode's own setpoint.
        c = target(26);
        c.setpoint_mode = KB_MODE_COOL;
        CHECK(strstr(send(&m, &c, via, 1000), "{\"spCool\":26}") != NULL);
        // The fan has no target.
        model(&m, "vent", via, 1000);
        c = target(22);
        CHECK_STR(send(&m, &c, via, 1000), "");

        // Off, then a target, in one change and in two: nothing but the off.
        model(&m, "heat", via, 1000);
        c = power(false);
        c.mask |= KB_CHG_SETPOINT;
        c.setpoint = 23;
        const char *b = send(&m, &c, via, 1000);
        CHECK(strstr(b, "off") || strstr(b, "\"power\":0"));
        CHECK(!strstr(b, "sp"));
        km_model_shown(&m, &st);
        CHECK(!st.power);
        CHECK_INT(st.mode, KB_MODE_HEAT);
        CHECK_FLOAT(st.heat, 23); // kept, and shown
        model(&m, "heat", via, 1000);
        c = power(false);
        CHECK(send(&m, &c, via, 1000)[0]);
        c = target(23);
        CHECK_STR(send(&m, &c, via, 1500), "");
        c = change();
        c.mask = KB_CHG_FAN | KB_CHG_SWING_V;
        c.fan = KB_FAN_L4;
        c.swing_v = true;
        CHECK_STR(send(&m, &c, via, 2000), "");
        // A reading that still shows it on doesn't undo the off.
        char why[64];
        km_state_t late = m.st;
        CHECK_INT(km_model_take(&m, &late, via, 3000, 0, why, sizeof(why)), KM_TAKEN);
        km_model_shown(&m, &st);
        CHECK(!st.power);
        c = target(24);
        CHECK_STR(send(&m, &c, via, 3500), "");
        // Then on: with the mode it had, and all that was kept.
        c = power(true);
        b = send(&m, &c, via, 4000);
        CHECK(strstr(b, via == KM_VIA_CA ? "\"operationMode\":1" : "\"heat\"") != NULL);
        CHECK(strstr(b, "\"spHeat\":24") != NULL);
        CHECK(strstr(b, via == KM_VIA_CA ? "\"fanSpeed\":6" : "\"superPowerful\"") != NULL);
        CHECK(strstr(b, via == KM_VIA_CA ? "\"airDirection\":7" : "\"swing\"") != NULL);
        CHECK(!strstr(b, "spCool"));
        CHECK_INT(m.kept.mask, 0);

        // A mode chosen while off waits for the power-on.
        model(&m, "off", via, 1000);
        c = to_mode(KB_MODE_DRY);
        CHECK_STR(send(&m, &c, via, 1000), "");
        km_model_shown(&m, &st);
        CHECK(!st.power);
        CHECK_INT(st.mode, KB_MODE_DRY);
        c = power(true);
        b = send(&m, &c, via, 1500);
        CHECK(strstr(b, via == KM_VIA_CA ? "\"operationMode\":2" : "\"dry\"") != NULL);

        // On without anything known: auto, else cooling.
        model(&m, "off", via, 1000);
        c = power(true);
        CHECK(strstr(send(&m, &c, via, 1000), via == KM_VIA_CA ? "\"operationMode\":8" : "\"auto\"") != NULL);
        model(&m, "off", via, 1000);
        m.caps.modes = KB_MODE_BIT(KB_MODE_COOL) | KB_MODE_BIT(KB_MODE_DRY);
        CHECK(strstr(send(&m, &c, via, 1000), via == KM_VIA_CA ? "\"operationMode\":3" : "\"cool\"") != NULL);
        // A mode it doesn't have: refused, not another one instead.
        model(&m, "off", via, 1000);
        m.caps.modes = KB_MODE_BIT(KB_MODE_COOL);
        c = power(true);
        c.mask |= KB_CHG_MODE;
        c.mode = KB_MODE_HEAT;
        CHECK_STR(send(&m, &c, via, 1000), "");

        // Switched on elsewhere: what was kept is dropped with its own values shown.
        model(&m, "off", via, 1000);
        c = target(29);
        c.setpoint_mode = KB_MODE_COOL;
        CHECK_STR(send(&m, &c, via, 1000), "");
        CHECK(m.kept.mask);
        late = m.st;
        late.power = true;
        late.mode = KB_MODE_COOL;
        CHECK_INT(km_model_take(&m, &late, via, 60000, 0, why, sizeof(why)), KM_TAKEN);
        CHECK_INT(m.kept.mask, 0);
        km_model_shown(&m, &st);
        CHECK_FLOAT(st.cool, 25);

        // Right after a power-on, before a reading shows it, values still
        // carry the mode.
        model(&m, "off", via, 1000);
        c = power(true);
        c.mask |= KB_CHG_MODE;
        c.mode = KB_MODE_HEAT;
        CHECK(send(&m, &c, via, 1000)[0]);
        c = target(22);
        b = send(&m, &c, via, 1500);
        CHECK(strstr(b, via == KM_VIA_CA ? "\"operationMode\":1" : "\"heat\"") != NULL);

        // The swing goes back to the position it had.
        model(&m, "cool", via, 1000);
        c = change();
        c.mask = KB_CHG_SWING_V;
        c.swing_v = true;
        CHECK(send(&m, &c, via, 1000)[0]);
        c.swing_v = false;
        CHECK(strstr(send(&m, &c, via, 1500), via == KM_VIA_CA ? "\"airDirection\":3" : "\"midpoint\"") != NULL);

        // Nothing this unit has.
        m.caps.swing = false;
        CHECK_STR(send(&m, &c, via, 1500), "");
        c = change();
        c.mask = KB_CHG_SWING_H;
        km_want_t w;
        CHECK_INT(km_model_plan(&m, &c, &w), KM_PLAN_REFUSED);
    }

    // Whether to read first.
    model(&m, "cool", KM_VIA_LOCAL, 1000);
    c = target(22);
    CHECK(!km_model_unsure(&m, &c, 5000));
    CHECK(km_model_unsure(&m, &c, 1000 + KM_FRESH_MS + 1));
    c = power(true);
    CHECK(!km_model_unsure(&m, &c, 100000));
    m.have = false;
    CHECK(km_model_unsure(&m, &c, 1000));

    // The cloud says it is off after all: kept, not lost.
    model(&m, "auto", KM_VIA_US, 1000);
    c = target(23);
    km_want_t w;
    CHECK_INT(km_model_plan(&m, &c, &w), KM_PLAN_SEND);
    km_model_is_off(&m, &w);
    km_model_shown(&m, &st);
    CHECK(!st.power);
    CHECK_FLOAT(st.mid, 23);
    c = target(24);
    CHECK_INT(km_model_plan(&m, &c, &w), KM_PLAN_KEPT);
}

// The rule itself, against a unit that behaves like the adapters: any write
// without a mode switches it on. Random changes, readings that lag, a
// remote control in between; read back from the bodies as sent.
typedef struct {
    bool on;
    char mode[12];
    double cool, heat;
} fake_t;

static void fake_take(fake_t *f, const char *body, km_via_t via, bool expect_on)
{
    cJSON *o = parse(body);
    const cJSON *c = via == KM_VIA_LOCAL ? cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "c"), "indoorUnit"), "status")
                     : via == KM_VIA_US  ? cJSON_GetObjectItem(o, "commands")
                                         : cJSON_GetObjectItem(cJSON_GetArrayItem(o, 1), "S1");
    const cJSON *mode = cJSON_GetObjectItem(c, via == KM_VIA_LOCAL ? "mode" : "operationMode");
    CHECK(c && c->child);
    if (mode) {
        static const char *const N[] = {[1] = "heat", [2] = "dry", [3] = "cool", [7] = "vent", [8] = "auto", [16] = "off"};
        const char *s = cJSON_IsNumber(mode) ? N[mode->valueint] : mode->valuestring;
        f->on = strcmp(s, "off") != 0;
        if (f->on) {
            snprintf(f->mode, sizeof(f->mode), "%s", s);
        }
        CHECK_INT(f->on, expect_on);
    } else {
        if (!f->on) {
            fprintf(stderr, "%s: an off unit got %s\n", VIA_NAME[via], body);
        }
        CHECK(f->on);
        f->on = true;
    }
    const cJSON *t = cJSON_GetObjectItem(c, "spCool");
    f->cool = t ? t->valuedouble : f->cool;
    t = cJSON_GetObjectItem(c, "spHeat");
    f->heat = t ? t->valuedouble : f->heat;
    cJSON_Delete(o);
}

static void fake_read(km_model_t *m, const fake_t *f, km_via_t via, int64_t now)
{
    char s[160], why[64];
    snprintf(s, sizeof(s), "{\"mode\":\"%s\",\"spCool\":%.1f,\"spHeat\":%.1f,\"fanSpeed\":\"low\",\"vaneDir\":\"auto\"}",
             f->on ? f->mode : "off", f->cool, f->heat);
    cJSON *o = parse(s);
    km_state_t st;
    CHECK(km_local_state(o, &st));
    cJSON_Delete(o);
    st.room = (float)(now % 97) / 10; // moves, so no unit is taken for dead
    km_model_take(m, &st, via, now, 0, why, sizeof(why));
}

static void test_off_rule(void)
{
    srand(42);
    int sent = 0, kept = 0;
    for (int v = 0; v < 3; v++) {
        km_via_t via = (km_via_t)v;
        for (int run = 0; run < 300; run++) {
            km_model_t m;
            fake_t f = {.on = rand() % 2, .mode = "heat", .cool = 25, .heat = 20};
            fake_t lag = f;
            int64_t now = 1000, lag_ms = 1000;
            bool wanted_on = f.on;
            model(&m, "off", via, now);
            fake_read(&m, &f, via, now);
            for (int i = 0; i < 40; i++) {
                now += rand() % 9000;
                if (now - lag_ms > 5000) {
                    lag = f; // readings show the unit as it was up to 5 s ago
                    lag_ms = now;
                }
                if (rand() % 3 == 0) {
                    fake_read(&m, &lag, via, now);
                }
                if (rand() % 12 == 0) {
                    // Someone uses the remote control, long after the last command.
                    now += 40000;
                    f.on = !f.on;
                    lag = f;
                    lag_ms = now;
                    wanted_on = f.on;
                }
                kb_change_t c = change();
                int what = rand() % 6;
                if (what == 0) {
                    c = power(rand() % 2);
                    wanted_on = c.power;
                } else if (what == 1) {
                    c = to_mode(rand() % KB_MODE_COUNT);
                } else if (what == 2) {
                    c = power(false);
                    c.mask |= KB_CHG_SETPOINT | KB_CHG_FAN;
                    c.setpoint = 22;
                    c.fan = KB_FAN_L2;
                    wanted_on = false;
                } else {
                    c = target(18 + (float)(rand() % 20) / 2);
                    c.setpoint_mode = (int8_t)(rand() % 6 - 1);
                }
                if (km_model_unsure(&m, &c, now)) {
                    fake_read(&m, &lag, via, now);
                }
                km_want_t w;
                km_plan_t p = km_model_plan(&m, &c, &w);
                kept += p == KM_PLAN_KEPT;
                if (p == KM_PLAN_SEND) {
                    char *b = encode(via, &w, 5);
                    CHECK(b != NULL);
                    if (b) {
                        fake_take(&f, b, via, wanted_on);
                    }
                    free(b);
                    km_model_sent(&m, &w, via, now, 0);
                    sent++;
                }
                km_state_t st;
                km_model_shown(&m, &st);
                CHECK_INT(st.power, wanted_on);
                CHECK_INT(f.on, wanted_on);
            }
        }
    }
    CHECK(sent > 5000 && kept > 2000);
}

// ---- 11. Auto's band ------------------------------------------------------------------------------------------

static void test_band(void)
{
    static const km_range_t R = {16, 31};
    // What was set is what is read, for every target the whole band fits at.
    for (float w = 1.5f; w <= 7; w += 0.5f) {
        for (float t = 16; t <= 31; t += 0.5f) {
            float h, c;
            km_band(t, w, R, &h, &c);
            CHECK_FLOAT(c - h, w);
            CHECK(h >= R.min && c <= R.max);
            CHECK_FLOAT(h * 2, roundf(h * 2));
            if (t - w / 2 >= R.min && t + w / 2 <= R.max) {
                CHECK_FLOAT(km_band_middle(h, c), t);
            }
        }
    }
    float h, c;
    km_band(22, 1.0f, R, &h, &c); // narrower than the unit allows
    CHECK_FLOAT(c - h, 1.5);
    km_band(31, 6, R, &h, &c);
    CHECK_FLOAT(h, 25);
    CHECK_FLOAT(c, 31);
    km_band(16, 6, R, &h, &c);
    CHECK_FLOAT(h, 16);
    CHECK_FLOAT(c, 22);
    km_band(22, 9, (km_range_t){20, 26}, &h, &c); // wider than the range
    CHECK_FLOAT(h, 20);
    CHECK_FLOAT(c, 26);

    // In auto already: 20 to 25 stays 5 wide.
    km_model_t m;
    model(&m, "auto", KM_VIA_US, 1000);
    km_state_t st;
    kb_state_t ks;
    kb_caps_t kc;
    kb_state_init(&ks);
    kb_caps_init(&kc);
    km_model_shown(&m, &st);
    km_to_kb(&st, &m.caps, &ks, &kc);
    CHECK_FLOAT(ks.setpoint[KB_MODE_AUTO], 22.5);
    kb_change_t ch = target(24);
    CHECK(strstr(send(&m, &ch, KM_VIA_US, 1000), "{\"spCool\":26.5,\"spHeat\":21.5}") != NULL);
    km_model_shown(&m, &st);
    km_to_kb(&st, &m.caps, &ks, &kc);
    CHECK_FLOAT(ks.setpoint[KB_MODE_AUTO], 24);
    // One edge alone is not set.
    ch = target(28);
    ch.setpoint_mode = KB_MODE_HEAT;
    CHECK_STR(send(&m, &ch, KM_VIA_US, 1000), "");

    // Entering auto: with a target 2 wide, without one the mode alone.
    static const char *const FROM[] = {"cool", "heat"};
    for (int i = 0; i < 2; i++) {
        model(&m, FROM[i], KM_VIA_US, 1000);
        ch = target(22);
        ch.mask |= KB_CHG_MODE;
        ch.mode = KB_MODE_AUTO;
        CHECK(strstr(send(&m, &ch, KM_VIA_US, 1000),
                     "{\"operationMode\":\"auto\",\"spCool\":23,\"spHeat\":21}") != NULL);
        model(&m, FROM[i], KM_VIA_US, 1000);
        ch = to_mode(KB_MODE_AUTO);
        CHECK(strstr(send(&m, &ch, KM_VIA_US, 1000), "{\"operationMode\":\"auto\"}") != NULL);
    }
    // Off while in auto, a new target, on again: still its own width.
    model(&m, "auto", KM_VIA_LOCAL, 1000);
    ch = power(false);
    CHECK(send(&m, &ch, KM_VIA_LOCAL, 1000)[0]);
    ch = target(24);
    CHECK_STR(send(&m, &ch, KM_VIA_LOCAL, 1500), "");
    km_model_shown(&m, &st);
    km_to_kb(&st, &m.caps, &ks, &kc);
    CHECK_FLOAT(ks.setpoint[KB_MODE_AUTO], 24);
    ch = power(true);
    CHECK(strstr(send(&m, &ch, KM_VIA_LOCAL, 2000), "{\"mode\":\"auto\",\"spCool\":26.5,\"spHeat\":21.5}") != NULL);
}

// ---- 12. After a command, and whether the unit is there -----------------------------------------------------------

static void test_overlay(void)
{
    km_model_t m;
    km_state_t st, r;
    char why[64];
    model(&m, "cool", KM_VIA_US, 0);
    r = m.st;
    kb_change_t c = target(23);
    CHECK(send(&m, &c, KM_VIA_US, 1000)[0]);
    CHECK(km_model_waiting(&m, 2000));
    // The old value for a while: the new one is shown.
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 4000, 0, why, sizeof(why)), KM_TAKEN);
    km_model_shown(&m, &st);
    CHECK_FLOAT(st.cool, 23);
    // Another command on top.
    c = to_mode(KB_MODE_HEAT);
    CHECK(send(&m, &c, KM_VIA_US, 5000)[0]);
    r.cool = 23; // the first one arrived
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 7000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK_INT(m.sent.mask, KM_W_MODE);
    km_model_shown(&m, &st);
    CHECK_INT(st.mode, KB_MODE_HEAT);
    r.mode = KB_MODE_HEAT;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 9000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK(!km_model_waiting(&m, 9000));
    CHECK_INT(m.watch.mask, 0);

    // Never confirmed: the unit's own values again, after each path's time.
    static const int64_t HOLD[] = {15000, 30000, 20000};
    for (int v = 0; v < 3; v++) {
        model(&m, "cool", (km_via_t)v, 0);
        r = m.st;
        c = target(23);
        CHECK(send(&m, &c, (km_via_t)v, 1000)[0]);
        km_model_take(&m, &r, (km_via_t)v, 1000 + HOLD[v] - 1, 0, why, sizeof(why));
        km_model_shown(&m, &st);
        CHECK_FLOAT(st.cool, 23);
        km_model_take(&m, &r, (km_via_t)v, 1000 + HOLD[v], 0, why, sizeof(why));
        km_model_shown(&m, &st);
        CHECK_FLOAT(st.cool, 25);
    }

    // The cloud's record from before a local command is no news.
    model(&m, "cool", KM_VIA_LOCAL, 0);
    r = m.st;
    c = target(23);
    CHECK(send(&m, &c, KM_VIA_LOCAL, 1000)[0]);
    m.local_s = 5000;
    r.updated_s = 4990;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 60000, 5060, why, sizeof(why)), KM_TAKE_SKIP);
    r.updated_s = 5001;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 60000, 5060, why, sizeof(why)), KM_TAKEN);
    r.updated_s = 0;
    r.silent_s = 100; // v2: last heard 40 s before the command
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 60000, 5060, why, sizeof(why)), KM_TAKE_SKIP);
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 1000 + 5 * 60000, 5360, why, sizeof(why)), KM_TAKEN); // for 5 minutes
    m.local_s = 0; // no clock: by the values
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 60000, 0, why, sizeof(why)), KM_TAKE_SKIP);
    r.cool = 23;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 60000, 0, why, sizeof(why)), KM_TAKEN);
}

static void test_alive(void)
{
    km_model_t m;
    km_state_t r;
    char why[64];
    model(&m, "cool", KM_VIA_US, 0);
    r = m.st;
    r.connected = false;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 1000, 0, why, sizeof(why)), KM_TAKE_GONE);
    CHECK(why[0]);
    r.connected = true;
    r.silent_s = 899;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 1000, 0, why, sizeof(why)), KM_TAKEN);
    r.silent_s = 900;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_CA, 1000, 0, why, sizeof(why)), KM_TAKE_GONE);

    // A stand-in record: the last reading stays, five times.
    km_state_t p;
    km_state_init(&p);
    p.placeholder = true;
    for (int i = 0; i < 5; i++) {
        CHECK_INT(km_model_take(&m, &p, KM_VIA_US, 2000, 0, why, sizeof(why)), KM_TAKE_SKIP);
    }
    CHECK_INT(km_model_take(&m, &p, KM_VIA_US, 2000, 0, why, sizeof(why)), KM_TAKE_GONE);
    CHECK_FLOAT(m.st.cool, 25);

    // Two commands in a row that nothing comes of.
    model(&m, "cool", KM_VIA_US, 0);
    r = m.st;
    kb_change_t c = target(23);
    CHECK(send(&m, &c, KM_VIA_US, 0)[0]);
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 59000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK_INT(m.lost, 0);
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 60000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK_INT(m.lost, 1);
    CHECK(send(&m, &c, KM_VIA_US, 61000)[0]);
    // The record takes it, but the unit itself still has the old value.
    r.cool = 23;
    r.pending_cool = true;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 125000, 0, why, sizeof(why)), KM_TAKE_GONE);
    CHECK(m.dead);
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 185000, 0, why, sizeof(why)), KM_TAKE_GONE);
    r.room = 22; // something changed: it is there
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 245000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK_INT(m.lost, 0);

    // One that lands in between, and commands that bring no news.
    model(&m, "off", KM_VIA_US, 0);
    r = m.st;
    c = power(false);
    for (int i = 0; i < 4; i++) {
        CHECK(send(&m, &c, KM_VIA_US, i * 100000)[0]);
        CHECK_INT(km_model_take(&m, &r, KM_VIA_US, i * 100000 + 70000, 0, why, sizeof(why)), KM_TAKEN);
    }
    CHECK_INT(m.lost, 0);
    m.lost = 1;
    c = power(true);
    CHECK(send(&m, &c, KM_VIA_US, 500000)[0]);
    r.power = true;
    r.mode = KB_MODE_AUTO;
    CHECK_INT(km_model_take(&m, &r, KM_VIA_US, 510000, 0, why, sizeof(why)), KM_TAKEN);
    CHECK_INT(m.lost, 0);

    // Humidity is offered once it has been seen, and capabilities read
    // from the adapter outrank the cloud's.
    CHECK(!m.caps.humidity);
    r.humidity = 45;
    km_model_take(&m, &r, KM_VIA_US, 520000, 0, why, sizeof(why));
    CHECK(m.caps.humidity);
    km_caps_t caps;
    km_caps_default(&caps);
    CHECK(!km_model_caps(&m, &caps, false));
    CHECK(m.caps.humidity);
    caps.fans = 3;
    CHECK(km_model_caps(&m, &caps, true));
    caps.fans = 4;
    CHECK(!km_model_caps(&m, &caps, false));
    CHECK_INT(m.caps.fans, 3);
}

// ---- 13. The account document ----------------------------------------------------------------------------------------

static const char *unit_text(const cJSON *units, const char *serial, const char *key)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, units)
    {
        const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(e, "s"));
        if (s && !strcmp(s, serial)) {
            const char *v = cJSON_GetStringValue(cJSON_GetObjectItem(e, key));
            return v ? v : "";
        }
    }
    return "(no unit)";
}

static void test_account(void)
{
    cJSON *old = parse("[{\"s\":\"A\",\"n\":\"Old name\",\"m\":\"02005e005301\",\"p\":\"pa\",\"c\":\"ca\",\"later\":\"kept\"},"
                       "{\"s\":\"B\",\"n\":\"B\",\"p\":\"pb\",\"c\":\"cb\"},{\"s\":\"C\",\"n\":\"C\",\"p\":\"pc\",\"c\":\"cc\"},"
                       "{\"s\":\"D\",\"n\":\"no pair\"}]");
    km_rec_t r[3];
    memset(r, 0, sizeof(r));
    strcpy(r[0].serial, "A"); // no pair any more
    strcpy(r[0].name, "New name");
    strcpy(r[1].serial, "B"); // another pair than the proved one
    strcpy(r[1].pass, "pb2");
    strcpy(r[1].crypto, "cb2");
    strcpy(r[2].serial, "E"); // new
    strcpy(r[2].pass, "pe");
    strcpy(r[2].crypto, "ce");
    r[2].headless = true;
    r[2].has_caps = true;
    km_caps_default(&r[2].caps);
    km_pair_t proved = {.serial = "B", .pass = "pb", .crypto = "cb"};

    cJSON *u = km_units_merge(old, r, 3, &proved, 1, 8);
    CHECK_STR(unit_text(u, "A", "n"), "New name");
    CHECK_STR(unit_text(u, "A", "p"), "pa");
    CHECK_STR(unit_text(u, "A", "c"), "ca");
    CHECK_STR(unit_text(u, "A", "m"), "02005e005301");
    CHECK_STR(unit_text(u, "A", "later"), "kept");
    CHECK_STR(unit_text(u, "B", "p"), "pb");
    CHECK_STR(unit_text(u, "C", "p"), "pc");     // gone from the account: its pair stays
    CHECK_STR(unit_text(u, "D", "n"), "(no unit)"); // nothing to lose with this one
    CHECK_STR(unit_text(u, "E", "p"), "pe");
    km_rec_t back[8];
    CHECK_INT(km_units_read(u, back, 8), 4);
    CHECK(!back[0].gone && back[3].gone);
    CHECK_STR(back[3].serial, "C");
    CHECK(back[2].headless && back[2].has_caps && !back[0].has_caps);
    CHECK_INT(back[2].caps.fans, 5);

    // C comes back, and B's pair isn't proved now: the service's counts.
    memset(r, 0, sizeof(r));
    strcpy(r[0].serial, "B");
    strcpy(r[0].pass, "pb3");
    strcpy(r[0].crypto, "cb3");
    strcpy(r[1].serial, "C");
    cJSON *u2 = km_units_merge(u, r, 2, NULL, 0, 8);
    CHECK_STR(unit_text(u2, "B", "p"), "pb3");
    CHECK_STR(unit_text(u2, "C", "p"), "pc");
    CHECK_INT(km_units_read(u2, back, 8), 4); // A and E are kept for their pairs
    CHECK(!back[0].gone && !back[1].gone && back[2].gone && back[3].gone);
    cJSON_Delete(u2);

    // No more than there is room for, those on the account first.
    u2 = km_units_merge(u, r, 2, NULL, 0, 3);
    CHECK_INT(cJSON_GetArraySize(u2), 3);
    CHECK_STR(unit_text(u2, "C", "p"), "pc");
    cJSON_Delete(u2);
    cJSON_Delete(u);
    cJSON_Delete(old);

    u = km_units_merge(NULL, r, 1, NULL, 0, 8);
    CHECK_INT(km_units_read(u, back, 8), 1);
    cJSON_Delete(u);
    // Another version's or a damaged document.
    u = parse("[1,{\"s\":\"\"},{\"s\":\"F\",\"p\":\"x\"},{\"s\":\"0123456789012345678901234567890123456789\"}]");
    CHECK_INT(km_units_read(u, back, 8), 1);
    CHECK_STR(back[0].pass, "");
    cJSON_Delete(u);
    CHECK_INT(km_units_read(NULL, back, 8), 0);
}

// ---- 14. Names and IDs --------------------------------------------------------------------------------------------------

static void test_ids(void)
{
    char a[KM_LOCAL_ID_MAX + 1], b[KM_LOCAL_ID_MAX + 1];
    km_local_id("0000A1B2C3D4", a);
    CHECK_STR(a, "0000a1b2c3d4");
    km_local_id("AB-12/3", a);
    km_local_id("AB12-3", b);
    CHECK(strcmp(a, b) != 0);
    CHECK(!strncmp(a, "ab123-", 6));
    km_local_id("ABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJAB", a);
    CHECK_INT(strlen(a), 42);
    CHECK_STR(a, "abcdefghijabcdefghijabcdefghijabcdefghijab");
    km_local_id("ABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABC", a);
    km_local_id("ABCDEFGHIJABCDEFGHIJABCDEFGHIJABCDEFGHIJABD", b);
    CHECK_INT(strlen(a), 39);
    CHECK(strcmp(a, b) != 0);
    km_local_id("", a);
    CHECK_STR(a, "");

    CHECK_STR(km_tail("0000A1B2C3D4"), "C3D4");
    CHECK_STR(km_tail("AB"), "AB");
    CHECK(km_url_safe("0000A1b2-_"));
    CHECK(!km_url_safe("a/b") && !km_url_safe("") && !km_url_safe(NULL) && !km_url_safe("a?b") && !km_url_safe("\xC3\xA9"));

    char mac[KM_MAC_LEN];
    km_mac("02:00:5E:00:53:AF", mac);
    CHECK_STR(mac, "02005e0053af");
    km_mac("02005E0053AF", mac);
    CHECK_STR(mac, "02005e0053af");
    km_mac("02:00:5E:00:53", mac);
    CHECK_STR(mac, "");
    km_mac("02:00:5E:00:53:AF:01", mac);
    CHECK_STR(mac, "");
    km_mac("none", mac);
    CHECK_STR(mac, "");
    km_mac(NULL, mac);
    CHECK_STR(mac, "");
}

// ---- 15. Refused sign-ins -------------------------------------------------------------------------------------------------

static void test_ladder(void)
{
    km_ladder_t l = {0};
    CHECK_INT(km_ladder_wait(&l, 1000000, 0), 0);
    static const int STEP[] = {1800, 7200, 21600, 86400, 86400};
    int64_t now = 1000000;
    for (int i = 0; i < 5; i++) {
        km_ladder_refused(&l, now);
        CHECK_INT(km_ladder_wait(&l, now, 0), STEP[i]);
        CHECK_INT(km_ladder_wait(&l, now + STEP[i] - 1, STEP[i] - 1), 1);
        now += STEP[i];
        CHECK_INT(km_ladder_wait(&l, now, STEP[i]), 0);
    }
    // After a restart: by the clock when it is set, from the start until then.
    km_ladder_refused(&l, now);
    km_ladder_t stored = l;
    CHECK_INT(km_ladder_wait(&stored, now + 80000, 5), 6400);
    CHECK_INT(km_ladder_wait(&stored, 0, 5), 86395);
    // A clock that jumped can't make it longer than its step.
    CHECK_INT(km_ladder_wait(&stored, 10, 5), 86400);
    // Refused while the clock wasn't set.
    km_ladder_t none = {0};
    km_ladder_refused(&none, 0);
    CHECK_INT(none.next_s, 0);
    CHECK_INT(km_ladder_wait(&none, 2000000, 60), 1740);

    // A person's own tries.
    km_tries_t t = {0};
    CHECK(!km_tries_locked(&t, 0));
    km_tries_refused(&t, 1000);
    CHECK(!km_tries_locked(&t, 2000));
    km_tries_refused(&t, 60000);
    CHECK(km_tries_locked(&t, 60001));
    CHECK(km_tries_locked(&t, 60000 + KM_TRY_WINDOW_MS - 1));
    CHECK(!km_tries_locked(&t, 60000 + KM_TRY_WINDOW_MS));
    km_tries_refused(&t, 60000 + KM_TRY_WINDOW_MS); // counts anew
    CHECK(!km_tries_locked(&t, 60000 + KM_TRY_WINDOW_MS + 1));
}

// ---- 16. The request budget ---------------------------------------------------------------------------------------------------

static void test_budget(void)
{
    km_budget_t b = {0};
    // 24 units at the start, two more requests for each: reads stop at 25.
    int64_t now = 100000;
    int reads = 0;
    while (reads < 72) {
        int64_t w = km_budget_wait(&b, now, false);
        if (reads < 25) {
            CHECK_INT(w, 0);
        }
        if (reads == 25 && w) {
            // A command still goes, five times.
            km_budget_t c = b;
            for (int i = 0; i < 5; i++) {
                CHECK_INT(km_budget_wait(&c, now, true), 0);
                km_budget_spent(&c, now);
            }
            CHECK(km_budget_wait(&c, now, true) > 0);
        }
        now += w;
        CHECK_INT(km_budget_wait(&b, now, false), 0);
        km_budget_spent(&b, now);
        reads++;
        now += 500;
    }
    CHECK(now - 100000 > 120000 && now - 100000 < 160000); // 72 at 25 a minute

    // Never more than 30 in any minute, whatever is asked.
    static int64_t at[2000];
    int n = 0;
    memset(&b, 0, sizeof(b));
    srand(7);
    for (now = 0; now < 1200000 && n < 2000; now += rand() % 900) {
        bool command = rand() % 3 == 0;
        if (!km_budget_wait(&b, now, command)) {
            km_budget_spent(&b, now);
            at[n++] = now;
        }
    }
    CHECK(n > 400);
    for (int i = 30; i < n; i++) {
        CHECK(at[i] - at[i - 30] >= KM_BUDGET_MS);
    }

    // What the service says.
    memset(&b, 0, sizeof(b));
    km_budget_reply(&b, 200, 12, 30, -1, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, false), 0);
    km_budget_reply(&b, 200, 9, 30, -1, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, false), 30000);
    CHECK_INT(km_budget_wait(&b, 1000, true), 0);
    km_budget_reply(&b, 200, 0, 1766354420, -1, 1000, 1766354400); // as a time
    CHECK_INT(km_budget_wait(&b, 1000, false), 20000);
    km_budget_reply(&b, 200, 0, -1, -1, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, false), 60000);
    memset(&b, 0, sizeof(b));
    km_budget_reply(&b, 429, -1, -1, -1, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, true), 60000);
    km_budget_reply(&b, 429, -1, -1, 120, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, true), 120000);
    km_budget_reply(&b, 429, -1, -1, 5, 1000, 0);
    CHECK_INT(km_budget_wait(&b, 1000, true), 60000);
    km_budget_reply(&b, 200, -1, -1, -1, 1000, 0); // no headers: nothing changes
    CHECK_INT(km_budget_wait(&b, 1000, true), 60000);
}

// ---- Which way -------------------------------------------------------------------------------------------------------------------

static void test_path(void)
{
    km_path_t p = {0};
    int64_t now = 1000;
    CHECK(km_path_local(&p, now, true));
    for (int i = 0; i < 3; i++) {
        CHECK(km_path_local(&p, now, true));
        km_path_result(&p, KM_LOCAL_SILENT, now);
    }
    CHECK(!km_path_local(&p, now, true));
    CHECK(km_path_local(&p, now, false)); // no cloud: the network is all there is
    CHECK(km_path_local(&p, now + KM_LOCAL_RETRY_MS, true));
    km_path_result(&p, KM_LOCAL_OK, now);
    CHECK(km_path_local(&p, now, true));

    // Refused now and then is normal; five polls in a row is a stale pair.
    for (int i = 0; i < 4; i++) {
        km_path_result(&p, KM_LOCAL_REFUSED, now);
    }
    km_path_result(&p, KM_LOCAL_OK, now);
    for (int i = 0; i < 5; i++) {
        CHECK(!p.stale);
        km_path_result(&p, KM_LOCAL_REFUSED, now);
    }
    CHECK(p.stale);
    CHECK(!km_path_local(&p, now + KM_LOCAL_RETRY_MS, false));
    CHECK(km_path_local(&p, now + KM_STALE_RETRY_MS, false));
    km_path_result(&p, KM_LOCAL_SILENT, now + KM_STALE_RETRY_MS);
    CHECK(p.stale);
    km_path_result(&p, KM_LOCAL_OK, now);
    CHECK(!p.stale && km_path_local(&p, now, true));

    // Short of memory: left alone, cloud or not.
    km_path_result(&p, KM_LOCAL_MEMORY, now);
    CHECK(!km_path_local(&p, now + KM_REST_MS - 1, false));
    CHECK(km_path_local(&p, now + KM_REST_MS, true));
    // A value it doesn't take says nothing about the way.
    km_path_result(&p, KM_LOCAL_VALUE, now);
    CHECK_INT(p.fails, 0);
}

int main(void)
{
    test_token();
    test_jwt();
    test_v3_sign_in();
    test_v3_lists();
    test_v3_device();
    test_v2();
    test_local();
    test_caps();
    test_bodies();
    test_commands();
    test_off_rule();
    test_band();
    test_overlay();
    test_alive();
    test_account();
    test_ids();
    test_ladder();
    test_budget();
    test_path();
    return check_done();
}
