// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Hitachi integration's pure parts: SigV4 signing, the
// Cognito exchange, the device list, MQTT topics and payloads, and the
// mapping to kb_core's climate kind. The fixtures under fixtures/hitachi/
// are synthesized from the reference plugin's types, with made-up tokens
// and identifiers.

#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "cJSON.h"
#include "hitachi_crypto.h"
#include "hitachi_proto.h"
#include "hitachi_sigv4.h"

static char *fixture(const char *name)
{
    char path[128];
    snprintf(path, sizeof(path), "fixtures/hitachi/%s", name);
    char *s = check_read_file(path, NULL);
    if (!s) {
        fprintf(stderr, "missing fixture %s\n", path);
    }
    CHECK(s != NULL);
    return s;
}

// ---- Crypto and SigV4 --------------------------------------------------------

static void test_sha256(void)
{
    uint8_t d[32];
    char hex[65];
    hi_sha256("abc", 3, d);
    hi_hex(d, 32, hex);
    CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // RFC 4231 test case 2.
    hi_hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, d);
    hi_hex(d, 32, hex);
    CHECK_STR(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

static void test_uri_encode(void)
{
    char out[64];
    CHECK_INT(hi_uri_encode("a-b_c.d~e", NULL, 0), 9);
    CHECK_INT(hi_uri_encode("A/b+c=", out, sizeof(out)), 12);
    CHECK_STR(out, "A%2Fb%2Bc%3D");
    CHECK_INT(hi_uri_encode("é :", out, sizeof(out)), 12);
    CHECK_STR(out, "%C3%A9%20%3A");
    // Too small a buffer: the length comes back, nothing is written.
    char small[4] = "xyz";
    CHECK_INT(hi_uri_encode("a/b", small, sizeof(small)), 5);
    CHECK_STR(small, "xyz");
}

static void test_amz_date(void)
{
    char d[HI_AMZ_DATE_LEN];
    CHECK(hi_sigv4_amz_date(1369353600, d)); // 2013-05-24 00:00:00 UTC
    CHECK_STR(d, "20130524T000000Z");
    CHECK(hi_sigv4_amz_date(1797327000, d));
    CHECK_STR(d, "20261215T093000Z");
    CHECK(!hi_sigv4_amz_date(-1, d));
}

// AWS's published example of a presigned S3 GET (Signature Version 4,
// query-string authentication): canonical request hash and signature.
static void test_sigv4_aws_example(void)
{
    hi_sigv4_t p = {
        .access_key_id = "AKIAIOSFODNN7EXAMPLE",
        .secret_key = "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        .region = "us-east-1",
        .service = "s3",
        .host = "examplebucket.s3.amazonaws.com",
        .path = "/test.txt",
        .amz_date = "20130524T000000Z",
        .expires_s = 86400,
        .unsigned_payload = true,
    };
    char *req = hi_sigv4_canonical_request(&p);
    CHECK_STR(req, "GET\n/test.txt\n"
                   "X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=AKIAIOSFODNN7EXAMPLE%2F20130524%2Fus-east-1%2Fs3%2F"
                   "aws4_request&X-Amz-Date=20130524T000000Z&X-Amz-Expires=86400&X-Amz-SignedHeaders=host\n"
                   "host:examplebucket.s3.amazonaws.com\n\nhost\nUNSIGNED-PAYLOAD");
    char *sts = hi_sigv4_string_to_sign(&p, req);
    CHECK_STR(sts, "AWS4-HMAC-SHA256\n20130524T000000Z\n20130524/us-east-1/s3/aws4_request\n"
                   "3bfa292879f6447bbcda7001decf97f4a54dc650c8942174ae0a9121cf58ad04");
    char sig[65];
    hi_sigv4_signature(&p, sts, sig);
    CHECK_STR(sig, "aeeed9bbccd4d02ee5c0109b86d86835f995330da4c265957d157751f604d404");
    char *url = hi_sigv4_presign(&p);
    CHECK(url && strstr(url, "/test.txt?X-Amz-Algorithm=") == url);
    CHECK(url && strstr(url, "&X-Amz-Signature=aeeed9bbccd4d02ee5c0109b86d86835f995330da4c265957d157751f604d404"));
    free(req);
    free(sts);
    free(url);
}

// The AWS IoT form: no X-Amz-Expires, the empty body's hash, and the session
// token appended after the signature. Expected values from an independent
// implementation (Python's hashlib/hmac); both host header forms, because
// ESP-IDF's WebSocket client sends "Host: <host>:443".
#define IOT_HOST "a8kcu267h96in-ats.iot.ap-northeast-1.amazonaws.com"
#define IOT_QUERY                                                                                                      \
    "/mqtt?X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=ASIAEXAMPLEEXAMPLE00%2F20261215%2Fap-northeast-1%2F"       \
    "iotdevicegateway%2Faws4_request&X-Amz-Date=20261215T093000Z&X-Amz-SignedHeaders=host&X-Amz-Signature="
#define IOT_TOKEN "&X-Amz-Security-Token=IQoJb3JpZ2luX2VjEXAMPLE%2Bsession%2Ftoken%3D%3D"

static void test_sigv4_iot(void)
{
    hi_sigv4_t p = {
        .access_key_id = "ASIAEXAMPLEEXAMPLE00",
        .secret_key = "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY",
        .session_token = "IQoJb3JpZ2luX2VjEXAMPLE+session/token==",
        .region = HI_REGION,
        .service = HI_SIGV4_SERVICE,
        .host = IOT_HOST ":443",
        .path = HI_MQTT_PATH,
        .amz_date = "20261215T093000Z",
        .token_after_signature = true,
    };
    char *url = hi_sigv4_presign(&p);
    CHECK_STR(url, IOT_QUERY "76ff280d7071c91eda6aad8f3b3a9f7acc9c811abb2d9037da7b246f2094fcbb" IOT_TOKEN);
    free(url);

    p.host = IOT_HOST;
    url = hi_sigv4_presign(&p);
    CHECK_STR(url, IOT_QUERY "6544d34076bbb3f25d59488572564da52d61c26c36bc96f431baef4622f1106e" IOT_TOKEN);
    free(url);

    // The usual form signs the token in its sorted place instead.
    p.host = "example.amazonaws.com";
    p.expires_s = 300;
    p.token_after_signature = false;
    url = hi_sigv4_presign(&p);
    CHECK_STR(url, "/mqtt?X-Amz-Algorithm=AWS4-HMAC-SHA256&X-Amz-Credential=ASIAEXAMPLEEXAMPLE00%2F20261215%2F"
                   "ap-northeast-1%2Fiotdevicegateway%2Faws4_request&X-Amz-Date=20261215T093000Z&X-Amz-Expires=300"
                   "&X-Amz-Security-Token=IQoJb3JpZ2luX2VjEXAMPLE%2Bsession%2Ftoken%3D%3D&X-Amz-SignedHeaders=host"
                   "&X-Amz-Signature=ba32b0bbd51e45fef9b18d35ad61de9466d4a76ea0ee058b4d3d7e051103f70c");
    free(url);

    // Missing fields fail cleanly.
    p.amz_date = "2026";
    CHECK(hi_sigv4_presign(&p) == NULL);
}

// ---- Cognito -----------------------------------------------------------------

static void test_cognito_bodies(void)
{
    char *b = hi_cognito_password_body("user@example.com", "pa\"ss");
    cJSON *j = cJSON_Parse(b);
    CHECK_STR(cJSON_GetObjectItem(j, "AuthFlow")->valuestring, "USER_PASSWORD_AUTH");
    CHECK_STR(cJSON_GetObjectItem(j, "ClientId")->valuestring, HI_COGNITO_CLIENT_ID);
    cJSON *ap = cJSON_GetObjectItem(j, "AuthParameters");
    CHECK_STR(cJSON_GetObjectItem(ap, "USERNAME")->valuestring, "user@example.com");
    CHECK_STR(cJSON_GetObjectItem(ap, "PASSWORD")->valuestring, "pa\"ss");
    cJSON_Delete(j);
    free(b);

    b = hi_cognito_refresh_body("r-token");
    j = cJSON_Parse(b);
    CHECK_STR(cJSON_GetObjectItem(j, "AuthFlow")->valuestring, "REFRESH_TOKEN_AUTH");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "AuthParameters"), "REFRESH_TOKEN")->valuestring, "r-token");
    CHECK(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "AuthParameters"), "PASSWORD") == NULL);
    cJSON_Delete(j);
    free(b);

    b = hi_cognito_get_user_body("a-token");
    CHECK_STR(b, "{\"AccessToken\":\"a-token\"}");
    free(b);

    b = hi_cognito_credentials_body("ap-northeast-1:id", "i-token");
    CHECK_STR(b, "{\"IdentityId\":\"ap-northeast-1:id\",\"Logins\":{"
                 "\"cognito-idp.ap-northeast-1.amazonaws.com/ap-northeast-1_aTZeaievK\":\"i-token\"}}");
    free(b);
}

static void test_cognito_replies(void)
{
    char err[64];
    hi_tokens_t t;
    char *s = fixture("auth_password.json");
    CHECK_INT(hi_cognito_parse_auth(200, s, &t, err, sizeof(err)), HI_AUTH_OK);
    CHECK_STR(t.access_token, "eyJraWQiOiJBQ0NFU1MifQ.ZXhhbXBsZS1hY2Nlc3M.c2lnbmF0dXJl");
    CHECK_STR(t.id_token, "eyJraWQiOiJJRCJ9.ZXhhbXBsZS1pZA.c2lnbmF0dXJl");
    CHECK_STR(t.refresh_token, "eyJjdHkiOiJKV1QifQ.ZXhhbXBsZS1yZWZyZXNo.c2lnbmF0dXJl");
    CHECK_INT(t.expires_in, 3600);
    hi_tokens_free(&t);
    CHECK(t.access_token == NULL);
    free(s);

    // A refresh keeps the old refresh token: the reply has none.
    s = fixture("auth_refresh.json");
    CHECK_INT(hi_cognito_parse_auth(200, s, &t, err, sizeof(err)), HI_AUTH_OK);
    CHECK(t.refresh_token == NULL);
    CHECK_STR(t.id_token, "eyJraWQiOiJJRCJ9.cmVmcmVzaGVkLWlk.c2lnbmF0dXJl");
    hi_tokens_free(&t);
    free(s);

    s = fixture("auth_challenge.json");
    CHECK_INT(hi_cognito_parse_auth(200, s, &t, err, sizeof(err)), HI_AUTH_CHALLENGE);
    CHECK_STR(err, "sign-in needs NEW_PASSWORD_REQUIRED");
    free(s);

    s = fixture("error_not_authorized.json");
    CHECK_INT(hi_cognito_parse_auth(400, s, &t, err, sizeof(err)), HI_AUTH_REJECTED);
    CHECK_STR(err, "NotAuthorizedException: Incorrect username or password.");
    free(s);

    s = fixture("error_attempts_exceeded.json");
    CHECK_INT(hi_cognito_error(400, s, err, sizeof(err)), HI_AUTH_THROTTLED);
    free(s);

    s = fixture("error_too_many_requests.json");
    CHECK_INT(hi_cognito_error(400, s, err, sizeof(err)), HI_AUTH_THROTTLED);
    CHECK_STR(err, "TooManyRequestsException: Rate exceeded");
    free(s);

    CHECK_INT(hi_cognito_error(503, "<html>busy</html>", err, sizeof(err)), HI_AUTH_ERROR);
    CHECK_STR(err, "HTTP 503");
    CHECK_INT(hi_cognito_parse_auth(200, "{}", &t, err, sizeof(err)), HI_AUTH_ERROR);
    CHECK_INT(hi_cognito_parse_auth(200, "not json", &t, err, sizeof(err)), HI_AUTH_ERROR);
    CHECK_INT(hi_cognito_parse_auth(200, "{\"AuthenticationResult\":{\"AccessToken\":\"a\"}}", &t, err,
                                    sizeof(err)),
              HI_AUTH_ERROR);
}

static void test_identity_and_credentials(void)
{
    hi_identity_t id;
    char *s = fixture("get_user.json");
    CHECK(hi_parse_get_user(s, &id));
    CHECK_STR(id.identity_id, "ap-northeast-1:00000000-0000-4000-8000-000000000001");
    CHECK_STR(id.host_identity_id, "ap-northeast-1:00000000-0000-4000-8000-000000000001");
    CHECK(hi_identity_is_host(&id));
    free(s);

    s = fixture("get_user_shared.json");
    CHECK(hi_parse_get_user(s, &id));
    CHECK(!hi_identity_is_host(&id));
    free(s);
    CHECK(!hi_parse_get_user("{\"UserAttributes\":[]}", &id));

    hi_aws_creds_t c;
    s = fixture("credentials.json");
    CHECK(hi_parse_credentials(s, &c));
    CHECK_STR(c.access_key_id, "ASIAEXAMPLEEXAMPLE00");
    CHECK_STR(c.secret_key, "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
    CHECK_STR(c.session_token, "IQoJb3JpZ2luX2VjEXAMPLE+session/token==");
    CHECK_INT(c.expiration, 1765800000);
    hi_aws_creds_free(&c);
    free(s);
    CHECK(!hi_parse_credentials("{\"Credentials\":{\"AccessKeyId\":\"x\"}}", &c));
}

// ---- Device list -------------------------------------------------------------

static void test_devices(void)
{
    hi_thing_info_t things[8];
    char *s = fixture("devices.json");
    int skipped = -1;
    int n = hi_parse_devices(s, things, 8, &skipped);
    CHECK_INT(n, 5);
    CHECK_INT(skipped, 2); // "bad/topic" and the one with no ThingName
    CHECK_STR(things[0].thing, "AC_EXAMPLE_0001");
    CHECK_STR(things[0].name, "客廳冷氣");
    CHECK_INT(things[0].type, HI_TYPE_CLIMATE); // sent as a string
    CHECK_INT(things[1].type, HI_TYPE_DEHUMIDIFIER);
    CHECK_STR(things[2].thing, "AC-Example-Thing-With-A-Rather-Long-Name-0003");
    CHECK_STR(things[3].thing, "AP_EXAMPLE_0004");
    CHECK_STR(things[3].name, "");
    CHECK_INT(hi_kind_for_type(things[3].type), KB_KIND_AIR_PURIFIER);
    // The shape the cloud gives its ThingNames, longer than 64 characters.
    CHECK_STR(things[4].thing, "ap-northeast-1:00000000-0000-4000-8000-0000000000a5_00000000000005");
    CHECK_STR(things[4].name, "Dining room");
    CHECK(hi_type_supported(things[0].type));
    CHECK(!hi_type_supported(things[1].type));
    CHECK(!hi_type_supported(things[3].type));
    CHECK_INT(hi_parse_devices(s, things, 1, NULL), 1);
    free(s);
    CHECK_INT(hi_parse_devices("{\"results\":{}}", things, 8, NULL), -1);
    CHECK_INT(hi_parse_devices("[]", things, 8, NULL), -1);
    // AWS IoT's limit is 128 characters: that fits, one more doesn't.
    char body[400], name[HI_THING_LEN + 1];
    memset(name, 'T', HI_THING_LEN - 1);
    name[HI_THING_LEN - 1] = '\0';
    snprintf(body, sizeof(body), "{\"results\":{\"Things\":[{\"ThingName\":\"%s\"}]}}", name);
    CHECK_INT(hi_parse_devices(body, things, 8, &skipped), 1);
    CHECK_INT(strlen(things[0].thing), 128);
    strcat(name, "T");
    snprintf(body, sizeof(body), "{\"results\":{\"Things\":[{\"ThingName\":\"%s\"}]}}", name);
    CHECK_INT(hi_parse_devices(body, things, 8, &skipped), 0);
    CHECK_INT(skipped, 1);

    char id[HI_LOCAL_ID_MAX + 1];
    hi_local_id("AC_EXAMPLE_0001", id);
    CHECK_STR(id, "ac_example_0001");
    // Too long for a unit ID: a stable hash instead, never a cut-off name.
    hi_local_id("AC-Example-Thing-With-A-Rather-Long-Name-0003", id);
    CHECK_INT(strlen(id), 17);
    CHECK(id[0] == 'x');
    char again[HI_LOCAL_ID_MAX + 1];
    hi_local_id("AC-Example-Thing-With-A-Rather-Long-Name-0003", again);
    CHECK_STR(id, again);
    hi_local_id("AC-Example-Thing-With-A-Rather-Long-Name-0004", again);
    CHECK(strcmp(id, again) != 0);
    hi_local_id("has space", id);
    CHECK(id[0] == 'x' && strlen(id) == 17);
    // The cloud's own ThingNames are too long for a unit ID, so all hash.
    hi_local_id("ap-northeast-1:00000000-0000-4000-8000-0000000000a5_00000000000005", id);
    CHECK(id[0] == 'x' && strlen(id) == 17);
    // Exactly as long as fits.
    hi_local_id("abcdefghij0123456789abcdefghij012345678", id);
    CHECK_STR(id, "abcdefghij0123456789abcdefghij012345678");
}

// ---- MQTT --------------------------------------------------------------------

static void test_topics(void)
{
    char t[128];
    CHECK(hi_topic(t, sizeof(t), "ap-northeast-1:host", "AC_1", "status", "request"));
    CHECK_STR(t, "ap-northeast-1:host/AC_1/status/request");
    CHECK(!hi_topic(t, 10, "ap-northeast-1:host", "AC_1", "status", "request"));
    CHECK(hi_topic_filter(t, sizeof(t), "ap-northeast-1:host"));
    CHECK_STR(t, "ap-northeast-1:host/+/+/response");

    char thing[HI_THING_LEN], action[16];
    const char *r = "ap-northeast-1:host/AC_1/control/response";
    CHECK(hi_topic_parse(r, strlen(r), thing, sizeof(thing), action, sizeof(action)));
    CHECK_STR(thing, "AC_1");
    CHECK_STR(action, "control");
    // Not NUL-terminated at topic_len, as esp-mqtt hands it over.
    const char *buf = "h/AC_2/status/responseGARBAGE";
    CHECK(hi_topic_parse(buf, 22, thing, sizeof(thing), action, sizeof(action)));
    CHECK_STR(thing, "AC_2");
    CHECK_STR(action, "status");
    const char *bad[] = {"h/AC_1/status/request", "h/AC_1/response", "h/AC_1/status/response/x", "h//status/response"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(!hi_topic_parse(bad[i], strlen(bad[i]), thing, sizeof(thing), action, sizeof(action)));
    }
    CHECK(!hi_topic_parse(r, strlen(r), thing, 4, action, sizeof(action)));
}

static void test_payloads(void)
{
    char *p = hi_request_payload(1765791000);
    CHECK_STR(p, "{\"Timestamp\":1765791000}");
    free(p);
    p = hi_control_payload("AC_EXAMPLE_0001", 7, 1765791000, "FanSpeed", 3);
    CHECK_STR(p, "{\"Condition\":{\"ThingName\":\"AC_EXAMPLE_0001\",\"Index\":0,\"Geofencing\":{\"Arrive\":null,"
                 "\"Leave\":null}},\"TaskID\":7,\"Timestamp\":1765791000,\"FanSpeed\":3}");
    free(p);

    char *s = fixture("control_response.json");
    CHECK_INT(hi_parse_task_id(s, strlen(s)), 7);
    free(s);
    CHECK_INT(hi_parse_task_id("{}", 2), -1);
    CHECK_INT(hi_parse_task_id("nope", 4), -1);
}

// ---- Status ------------------------------------------------------------------

static void test_status(void)
{
    hi_status_t st = {0};
    hi_registration_t reg = {0};
    char *s = fixture("status_ac.json");
    CHECK(hi_parse_status(s, strlen(s), &st));
    free(s);
    s = fixture("registration_ac.json");
    CHECK(hi_parse_registration(s, strlen(s), &reg));
    free(s);
    CHECK(reg.range_valid);
    CHECK_INT(reg.setpoint_min, 16);
    CHECK_INT(reg.setpoint_max, 32);
    CHECK_STR(reg.model, "RAS-EXAMPLE");
    CHECK_STR(reg.firmware, "1.0.0-example");

    kb_state_t k;
    kb_caps_t c;
    hi_status_to_kb(&st, &reg, true, &k, &c);
    CHECK(k.power);
    CHECK_INT(k.mode, KB_MODE_HEAT);
    CHECK_FLOAT(k.setpoint[KB_MODE_HEAT], 24);
    CHECK_FLOAT(k.setpoint[KB_MODE_COOL], 24);
    CHECK_FLOAT(k.setpoint[KB_MODE_AUTO], 24);
    CHECK_FLOAT(k.setpoint[KB_MODE_FAN], NAN);
    CHECK_FLOAT(k.room_temp, 21);
    CHECK_FLOAT(k.humidity, 55);
    CHECK_INT(k.pm25, 12);
    CHECK_INT(k.fan, KB_FAN_L2); // medium
    CHECK_INT(k.features, 0);
    CHECK_FLOAT(k.outdoor_temp, NAN);
    CHECK_INT(c.modes, 0x1f);
    CHECK(c.fan_control && c.fan_auto && c.fan_quiet);
    CHECK_INT(c.fan_levels, 5);
    CHECK(c.room_temp && c.humidity && c.pm25);
    CHECK(!c.outdoor_temp && !c.swing_v && !c.swing_h);
    CHECK_FLOAT(c.setpoint_min, 16);
    CHECK_FLOAT(c.setpoint_max, 32);
    CHECK_FLOAT(c.setpoint_step, 1);
    CHECK_INT(c.features, KB_FEAT_POWERFUL);
    CHECK_INT(kb_activity(KB_KIND_CLIMATE, &k), KB_ACT_HEATING);

    // A shared account can't use quick mode.
    hi_status_to_kb(&st, &reg, false, &k, &c);
    CHECK_INT(c.features, 0);

    // Later replies merge into what is known; strings count as numbers.
    s = fixture("status_partial.json");
    CHECK(hi_parse_status(s, strlen(s), &st));
    free(s);
    hi_status_to_kb(&st, &reg, true, &k, &c);
    CHECK(!k.power);
    CHECK_INT(k.mode, KB_MODE_HEAT);
    CHECK_INT(k.fan, KB_FAN_AUTO);
    CHECK_INT(k.features, KB_FEAT_POWERFUL);

    // Out-of-range values read as unknown.
    hi_status_t odd = {0};
    const char *j = "{\"Mode\":2,\"TemperatureSetting\":0,\"IndoorTemperature\":127,\"IndoorHumidity\":0,\"PM25\":-1,"
                    "\"FanSpeed\":9,\"Mode2\":5}";
    CHECK(hi_parse_status(j, strlen(j), &odd));
    hi_status_to_kb(&odd, NULL, true, &k, &c);
    CHECK_INT(k.mode, KB_MODE_FAN);
    CHECK_FLOAT(k.setpoint[KB_MODE_COOL], NAN);
    CHECK_FLOAT(k.room_temp, NAN);
    CHECK_FLOAT(k.humidity, NAN);
    CHECK_INT(k.pm25, -1);
    CHECK_INT(k.fan, KB_FAN_AUTO);
    CHECK(!c.features);
    CHECK_FLOAT(c.setpoint_min, 16); // no registration yet
    CHECK(!hi_parse_status("[1]", 3, &odd));

    hi_registration_t bad = {0};
    CHECK(hi_parse_registration("{\"TemperatureSetting\":8208}", 27, &bad)); // 32..16, reversed
    CHECK(!bad.range_valid);

    CHECK_INT(hi_mode_to_kb(HI_MODE_DRY), KB_MODE_DRY);
    CHECK_INT(hi_mode_to_kb(7), -1);
    for (int m = 0; m < KB_MODE_COUNT; m++) {
        CHECK_INT(hi_mode_to_kb(hi_mode_from_kb(m)), m);
    }
    CHECK_STR(hi_status_field_name(HI_ST_FAN), "FanSpeed");
}

// ---- Changes -----------------------------------------------------------------

static void test_controls(void)
{
    kb_state_t cur;
    kb_state_init(&cur);
    cur.mode = KB_MODE_COOL;
    kb_caps_t caps;
    kb_caps_init(&caps);
    caps.setpoint_min = 16;
    caps.setpoint_max = 30;
    caps.setpoint_step = 1;
    caps.features = KB_FEAT_POWERFUL;

    hi_control_t out[HI_MAX_CONTROLS];
    kb_change_t chg;
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT | KB_CHG_FAN;
    chg.power = true;
    chg.mode = KB_MODE_HEAT;
    chg.setpoint = 22.6f;
    chg.setpoint_mode = -1;
    chg.fan = KB_FAN_QUIET;
    int n = hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS);
    CHECK_INT(n, 4);
    CHECK_STR(out[0].field, "Switch"); // power on first
    CHECK_INT(out[0].value, 1);
    CHECK_STR(out[1].field, "Mode");
    CHECK_INT(out[1].value, HI_MODE_HEAT);
    CHECK_STR(out[2].field, "TemperatureSetting");
    CHECK_INT(out[2].value, 23); // whole degrees
    CHECK_STR(out[3].field, "FanSpeed");
    CHECK_INT(out[3].value, 1); // silent

    // Power off goes last; the setpoint is clamped to the unit's range.
    kb_change_init(&chg);
    chg.mask = KB_CHG_POWER | KB_CHG_SETPOINT;
    chg.power = false;
    chg.setpoint = 31;
    chg.setpoint_mode = KB_MODE_COOL;
    n = hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS);
    CHECK_INT(n, 2);
    CHECK_STR(out[0].field, "TemperatureSetting");
    CHECK_INT(out[0].value, 30);
    CHECK_STR(out[1].field, "Switch");
    CHECK_INT(out[1].value, 0);

    // A heating target while cooling is not this unit's one target.
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 20;
    chg.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS), 0);
    // In auto both thresholds are the one target.
    cur.mode = KB_MODE_AUTO;
    CHECK_INT(hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS), 1);
    CHECK_INT(out[0].value, 20);

    // Quick mode only where the caps offer it; swing is not supported.
    kb_change_init(&chg);
    chg.mask = KB_CHG_FEATURES | KB_CHG_SWING_V;
    chg.feature_mask = KB_FEAT_POWERFUL | KB_FEAT_ECONO;
    chg.feature_values = KB_FEAT_POWERFUL;
    chg.swing_v = true;
    n = hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS);
    CHECK_INT(n, 1);
    CHECK_STR(out[0].field, "QuickMode");
    CHECK_INT(out[0].value, 1);
    caps.features = 0;
    CHECK_INT(hi_change_to_controls(&cur, &caps, &chg, out, HI_MAX_CONTROLS), 0);

    // No caps yet: the default 16..32 range, whole degrees.
    kb_change_init(&chg);
    chg.mask = KB_CHG_SETPOINT;
    chg.setpoint = 40;
    n = hi_change_to_controls(&cur, NULL, &chg, out, HI_MAX_CONTROLS);
    CHECK_INT(n, 1);
    CHECK_INT(out[0].value, 32);
    // Never more than asked for.
    chg.mask = KB_CHG_POWER | KB_CHG_MODE | KB_CHG_SETPOINT;
    chg.power = true;
    CHECK_INT(hi_change_to_controls(&cur, NULL, &chg, out, 2), 2);
}

int main(void)
{
    test_sha256();
    test_uri_encode();
    test_amz_date();
    test_sigv4_aws_example();
    test_sigv4_iot();
    test_cognito_bodies();
    test_cognito_replies();
    test_identity_and_credentials();
    test_devices();
    test_topics();
    test_payloads();
    test_status();
    test_controls();
    return check_done();
}
