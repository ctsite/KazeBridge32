// SPDX-License-Identifier: GPL-3.0-or-later
//
// Host tests for the Panasonic ID sign-in (cc_auth): each test plays the
// service and walks the machine through one course of a sign-in. The
// answers are hand-made from docs/comfort-cloud-protocols.md; every name,
// code and token in them is made up.

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cc_auth.h"
#include "check.h"

#define AUTH "https://authglb.digital.panasonic.com"
#define GUARD "https://pdpauthglb-a1.guardian.auth0.com"
#define USER "someone+home@example.com"
#define PASS "pa\"ss & w\\ord\xc3\xa9"
#define TOKENS                                                                                                 \
    "{\"access_token\":\"AT\",\"refresh_token\":\"RT\",\"expires_in\":86400,\"scope\":\"openid offline_access\"," \
    "\"token_type\":\"Bearer\"}"
#define APP_BACK CC_REDIRECT_URI "?code=the%2Dcode&state=s"

static char *fixture(const char *name)
{
    char path[96];
    snprintf(path, sizeof(path), "fixtures/comfortcloud/%s", name);
    char *s = check_read_file(path, NULL);
    CHECK(s != NULL);
    return s;
}

static cc_flow_t *start(void)
{
    uint8_t r[64];
    for (int i = 0; i < 64; i++) {
        r[i] = (uint8_t)i;
    }
    cc_flow_t *f = cc_flow_new(USER, PASS, r);
    CHECK(f && f->state == CC_FLOW_SEND);
    return f;
}

static const char *json_str(const char *json, const char *name)
{
    static char out[512];
    cJSON *root = cJSON_Parse(json);
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, name));
    snprintf(out, sizeof(out), "%s", s ? s : "(none)");
    cJSON_Delete(root);
    return out;
}

// The next request is this one.
#define EXPECT(f, is_post, address)                                                                           \
    do {                                                                                                      \
        CHECK_INT((f)->state, CC_FLOW_SEND);                                                                  \
        CHECK_INT((f)->req.post, is_post);                                                                    \
        CHECK_STR((f)->req.url, address);                                                                     \
        CHECK(cc_url_trusted((f)->req.url));                                                                  \
    } while (0)

static void to_page(cc_flow_t *f)
{
    CHECK_INT(f->state, CC_FLOW_SEND);
    CHECK(!strncmp(f->req.url, AUTH "/authorize?", sizeof(AUTH "/authorize?") - 1));
    cc_flow_answer(f, 302, "/login?state=state%20two&client=x&redirect_uri=panasonic-iot-cfc://x/y", NULL);
    EXPECT(f, false, AUTH "/login?state=state%20two&client=x&redirect_uri=panasonic-iot-cfc://x/y");
    CHECK(f->req.discard);
}

static void to_password(cc_flow_t *f)
{
    to_page(f);
    CHECK(kb_wa_jar_take(&f->jar, "authglb.digital.panasonic.com", "_csrf=csrf-value; Path=/; HttpOnly"));
    cc_flow_answer(f, 200, NULL, NULL);
    EXPECT(f, true, AUTH "/usernamepassword/login");
}

// Up to the page the service answers the password with.
static void password_page(cc_flow_t *f, const char *page)
{
    to_password(f);
    char *html = fixture(page);
    cc_flow_answer(f, 200, NULL, html);
    free(html);
}

static void finish(cc_flow_t *f)
{
    EXPECT(f, true, AUTH "/oauth/token");
    CHECK_STR(json_str(f->req.body, "grant_type"), "authorization_code");
    CHECK_STR(json_str(f->req.body, "code"), "the-code");
    CHECK_STR(json_str(f->req.body, "code_verifier"), f->verifier);
    CHECK_STR(json_str(f->req.body, "redirect_uri"), CC_REDIRECT_URI);
    CHECK_STR(json_str(f->req.body, "client_id"), CC_CLIENT_ID);
    cc_flow_answer(f, 200, NULL, TOKENS);
    CHECK_INT(f->state, CC_FLOW_DONE);
    CHECK_STR(f->tokens.access, "AT");
    CHECK_STR(f->tokens.refresh, "RT");
    CHECK_INT(f->tokens.expires_in, 86400);
    CHECK_STR(f->scope, "openid offline_access");
    CHECK(!f->req.url && !f->req.body);
}

#define EXPECT_FAIL(f, why)                                                                                    \
    do {                                                                                                       \
        CHECK_INT((f)->state, CC_FLOW_FAILED);                                                                 \
        CHECK_INT((f)->fail, why);                                                                             \
        CHECK((f)->detail[0]);                                                                                 \
        cc_flow_free(f);                                                                                       \
    } while (0)

static void test_hosts(void)
{
    static const char *const GOOD[] = {
        AUTH, AUTH "/x?y=z", "https://authst-pn.digital.panasonic.com/api", GUARD "/api/start-flow",
        "https://panasonic.com/", "HTTPS://AUTHGLB.Digital.Panasonic.com/login", "https://accsmart.panasonic.com/a",
    };
    static const char *const BAD[] = {
        "http://authglb.digital.panasonic.com/", "https://panasonic.com.example.com/", "https://notpanasonic.com/",
        "https://auth0.com.evil.example/", "https://evilauth0.com/", "https://authglb.digital.panasonic.com@evil.example/",
        "https://evil.example/?x=.panasonic.com", "https://evil.example#.panasonic.com",
        "https://evil.example\\.panasonic.com/", "https://authglb.digital.panasonic.com:8443/",
        "https://authglb.digital.panasonic.com/a b", "https://authglb.digital.panasonic.com/a\r\nX: y",
        "panasonic-iot-cfc://authglb.digital.panasonic.com/x", "//authglb.digital.panasonic.com/", "/login", "", "https://",
        "ftp://authglb.digital.panasonic.com/", "https://.evil.example/", "https://1.2.3.4/",
    };
    for (size_t i = 0; i < sizeof(GOOD) / sizeof(GOOD[0]); i++) {
        if (!cc_url_trusted(GOOD[i])) {
            fprintf(stderr, "refused: %s\n", GOOD[i]);
        }
        CHECK(cc_url_trusted(GOOD[i]));
    }
    for (size_t i = 0; i < sizeof(BAD) / sizeof(BAD[0]); i++) {
        if (cc_url_trusted(BAD[i])) {
            fprintf(stderr, "trusted: %s\n", BAD[i]);
        }
        CHECK(!cc_url_trusted(BAD[i]));
    }
    CHECK(!cc_url_trusted(NULL));
    char big[4096];
    memset(big, 'a', sizeof(big));
    memcpy(big, AUTH "/", sizeof(AUTH));
    big[sizeof(big) - 1] = '\0';
    CHECK(!cc_url_trusted(big));
}

static void test_no_code(void)
{
    cc_flow_t *f = start();
    // Authorize.
    char v[512];
    CHECK(!f->req.post && !f->req.browser && f->req.discard && !f->req.body && !f->req.bearer);
    CHECK(kb_wa_url_param(f->req.url, "client_id", v, sizeof(v)));
    CHECK_STR(v, CC_CLIENT_ID);
    CHECK(kb_wa_url_param(f->req.url, "redirect_uri", v, sizeof(v)));
    CHECK_STR(v, CC_REDIRECT_URI);
    CHECK(kb_wa_url_param(f->req.url, "scope", v, sizeof(v)));
    CHECK_STR(v, "openid offline_access comfortcloud.control a2w.control");
    CHECK(kb_wa_url_param(f->req.url, "audience", v, sizeof(v)));
    CHECK_STR(v, "https://digital.panasonic.com/" CC_CLIENT_ID "/api/v1/");
    CHECK(kb_wa_url_param(f->req.url, "auth0Client", v, sizeof(v)));
    CHECK_STR(v, CC_AUTH0_CLIENT);
    CHECK(kb_wa_url_param(f->req.url, "code_challenge_method", v, sizeof(v)));
    CHECK_STR(v, "S256");
    CHECK(kb_wa_url_param(f->req.url, "code_challenge", v, sizeof(v)));
    CHECK_INT(strlen(v), 43);
    CHECK(strcmp(v, f->verifier));
    CHECK(!strstr(f->req.url, f->verifier));

    // The password, with the service's own state and the cookie.
    to_password(f);
    CHECK(!f->req.browser && !f->req.form && !f->req.bearer && !f->req.discard);
    CHECK_STR(json_str(f->req.body, "username"), USER);
    CHECK_STR(json_str(f->req.body, "password"), PASS);
    CHECK_STR(json_str(f->req.body, "_csrf"), "csrf-value");
    CHECK_STR(json_str(f->req.body, "state"), "state two");
    CHECK_STR(json_str(f->req.body, "tenant"), "pdpauthglb-a1");
    CHECK_STR(json_str(f->req.body, "connection"), "PanasonicID-Authentication");
    CHECK(!f->user && !f->password); // not kept a moment longer

    char *html = fixture("callback.html");
    cc_flow_answer(f, 200, NULL, html);
    free(html);
    EXPECT(f, true, AUTH "/login/callback");
    CHECK(f->req.form && f->req.browser);
    CHECK_STR(f->req.body, "wa=wsignin1.0&wresult=a.b%2Bc%3D%26%22d%3E"
                           "&wctx=%7B%22strategy%22%3A%22auth0%22%2C%22state%22%3A%22s%202%22%7D&empty=");
    cc_flow_answer(f, 302, "/authorize/resume?state=abc", NULL);
    EXPECT(f, false, AUTH "/authorize/resume?state=abc");
    CHECK(f->req.browser && !f->req.body);
    cc_flow_answer(f, 302, APP_BACK, NULL);
    CHECK(!f->req.browser);
    finish(f);
    cc_flow_answer(f, 500, NULL, NULL); // nothing more is expected
    CHECK_INT(f->state, CC_FLOW_DONE);
    cc_flow_free(f);

    // A session cookie the service still took: no password asked.
    f = start();
    cc_flow_answer(f, 302, APP_BACK, NULL);
    finish(f);
    cc_flow_free(f);

    // A redirect right after the password.
    f = start();
    to_password(f);
    cc_flow_answer(f, 302, "https://authglb.digital.panasonic.com/authorize/resume?state=abc", NULL);
    EXPECT(f, false, AUTH "/authorize/resume?state=abc");
    cc_flow_answer(f, 302, APP_BACK, NULL);
    finish(f);
    cc_flow_free(f);
    cc_flow_free(NULL);
}

static void test_way_back(void)
{
    // Back in the app without a code.
    cc_flow_t *f = start();
    cc_flow_answer(f, 302, CC_REDIRECT_URI "?error=access_denied&error_description=No%20way&state=s", NULL);
    CHECK(strstr(f->detail, "access_denied"));
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    cc_flow_answer(f, 302, CC_REDIRECT_URI "?code=", NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    // An address that only begins like the app's is no code's destination.
    f = start();
    cc_flow_answer(f, 302, CC_REDIRECT_URI "x?code=the-code", NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    // To somewhere else.
    static const char *const ELSEWHERE[] = {"https://evil.example/login?state=1", "http://authglb.digital.panasonic.com/x",
                                            "https://authglb.digital.panasonic.com@evil.example/", "data:text/html,x"};
    for (size_t i = 0; i < sizeof(ELSEWHERE) / sizeof(ELSEWHERE[0]); i++) {
        f = start();
        to_password(f);
        cc_flow_answer(f, 302, ELSEWHERE[i], NULL);
        if (f->state == CC_FLOW_SEND) { // read as a relative address, on the same host
            CHECK(!strncmp(f->req.url, AUTH "/", sizeof(AUTH)));
            cc_flow_free(f);
        } else {
            EXPECT_FAIL(f, CC_FAIL_SERVICE);
        }
    }
    // Round and round.
    f = start();
    to_password(f);
    int hops = 0;
    while (f->state == CC_FLOW_SEND && hops < 50) {
        cc_flow_answer(f, 302, "/again", NULL);
        hops++;
    }
    CHECK_INT(hops, 8); // the page was one already
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    // Pages the bridge can't answer, and answers it doesn't expect.
    f = start();
    to_password(f);
    cc_flow_answer(f, 200, NULL, "<html><p>Please accept something</p></html>");
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    password_page(f, "callback.html");
    cc_flow_answer(f, 200, NULL, "<html></html>");
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    password_page(f, "callback.html");
    cc_flow_answer(f, 302, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    cc_flow_answer(f, 200, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    cc_flow_answer(f, 503, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    cc_flow_answer(f, 429, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_LOCKED);
    f = start();
    cc_flow_lost(f);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    // No cookie, or no state.
    f = start();
    to_page(f);
    cc_flow_answer(f, 200, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    cc_flow_answer(f, 302, "/login?x=1", NULL);
    CHECK(kb_wa_jar_take(&f->jar, "authglb.digital.panasonic.com", "_csrf=1"));
    cc_flow_answer(f, 200, NULL, NULL);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    // The token request.
    static const char *const NO_TOKENS[] = {"", "<html>", "{}", "{\"access_token\":\"AT\"}", "{\"refresh_token\":\"RT\"}"};
    for (size_t i = 0; i < sizeof(NO_TOKENS) / sizeof(NO_TOKENS[0]); i++) {
        f = start();
        cc_flow_answer(f, 302, APP_BACK, NULL);
        cc_flow_answer(f, 200, NULL, NO_TOKENS[i]);
        CHECK(!f->tokens.access && !f->tokens.refresh);
        EXPECT_FAIL(f, CC_FAIL_SERVICE);
    }
    f = start();
    cc_flow_answer(f, 302, APP_BACK, NULL);
    cc_flow_answer(f, 403, NULL, "{\"error\":\"invalid_grant\"}");
    CHECK(strstr(f->detail, "invalid_grant"));
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
}

static void test_refused(void)
{
    static const struct {
        int status;
        const char *body;
        cc_fail_t why;
    } R[] = {
        {401, "{\"message\":\"Wrong email or password.\",\"name\":\"ValidationError\",\"code\":\"invalid_user_password\"}",
         CC_FAIL_PASSWORD},
        {401, "{\"code\":\"invalid_user_password\"}", CC_FAIL_PASSWORD},
        {400, "{\"name\":\"ValidationError\"}", CC_FAIL_PASSWORD},
        {401, "{\"code\":\"password_leaked\"}", CC_FAIL_PASSWORD},
        {429, "{\"name\":\"AnomalyDetected\",\"code\":\"too_many_attempts\"}", CC_FAIL_LOCKED},
        {401, "{\"name\":\"AnomalyDetected\",\"code\":\"too_many_attempts\"}", CC_FAIL_LOCKED},
        {429, NULL, CC_FAIL_LOCKED},
        {401, "{\"code\":\"unauthorized\",\"description\":\"user is blocked\"}", CC_FAIL_LOCKED},
        {403, "{\"code\":\"invalid_csrf\"}", CC_FAIL_SERVICE},
        {400, "<html>", CC_FAIL_SERVICE},
        {401, NULL, CC_FAIL_SERVICE},
        {500, "{}", CC_FAIL_SERVICE},
    };
    for (size_t i = 0; i < sizeof(R) / sizeof(R[0]); i++) {
        cc_flow_t *f = start();
        to_password(f);
        cc_flow_answer(f, R[i].status, NULL, R[i].body);
        CHECK(!strstr(f->detail, "someone") && !strstr(f->detail, "pa\""));
        EXPECT_FAIL(f, R[i].why);
    }
}

static void test_classic(void)
{
    cc_flow_t *f = start();
    password_page(f, "classic.html");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_NONE);
    CHECK(!f->sms);
    CHECK(!f->req.url);
    cc_flow_text_again(f); // there is no text to send
    CHECK_INT(f->state, CC_FLOW_CODE);

    cc_flow_code(f, "123456");
    EXPECT(f, true, AUTH "/oauth/token");
    CHECK_STR(json_str(f->req.body, "grant_type"), "http://auth0.com/oauth/grant-type/mfa-otp");
    CHECK_STR(json_str(f->req.body, "mfa_token"), "Fe26.2**made-up");
    CHECK_STR(json_str(f->req.body, "otp"), "123456");
    cc_flow_answer(f, 403, NULL, "{\"error\":\"invalid_grant\",\"error_description\":\"Invalid otp_code.\"}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_CODE);
    // No answer: the same code can be sent again.
    cc_flow_code(f, "234567");
    cc_flow_lost(f);
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_SERVICE);
    cc_flow_code(f, "234567");
    CHECK_INT(f->fail, CC_FAIL_NONE);
    cc_flow_answer(f, 200, NULL, TOKENS);
    CHECK_INT(f->state, CC_FLOW_DONE);
    CHECK_STR(f->tokens.refresh, "RT");
    CHECK(!f->mfa_token);
    cc_flow_free(f);

    f = start();
    password_page(f, "classic.html");
    cc_flow_code(f, "1");
    cc_flow_answer(f, 403, NULL, "{\"error\":\"expired_token\",\"error_description\":\"mfa_token is expired\"}");
    EXPECT_FAIL(f, CC_FAIL_EXPIRED);
    f = start();
    password_page(f, "classic.html");
    cc_flow_code(f, "1");
    cc_flow_answer(f, 429, NULL, "{\"error\":\"too_many_attempts\"}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_LOCKED);
    cc_flow_free(f);
}

static void test_guardian(void)
{
    char *html = fixture("guardian.html");
    char *s = cc_page_setting(html, "requestToken");
    CHECK_STR(s, "req.token.made-up");
    free(s);
    s = cc_page_setting(html, "serviceUrl");
    CHECK_STR(s, GUARD "/");
    free(s);
    s = cc_page_setting(html, "postActionURL");
    CHECK_STR(s, AUTH "/mfa?state=abc&x=1");
    free(s);
    s = cc_page_setting(html, "globalTrackingId");
    CHECK_STR(s, "x");
    free(s);
    CHECK(!cc_page_setting(html, "enabled")); // not a string
    CHECK(!cc_page_setting(html, "Verify"));
    CHECK(!cc_page_setting(html, "missing"));
    CHECK(!cc_page_setting(NULL, "x"));
    free(html);
    static const char *const BROKEN[] = {
        "__g_config", "__g_config = {", "__g_config = { a: \"", "__g_config = { a: \"\\", "__g_config = { a: \"\\u12",
        "__g_config = { a: \"\\u1234\" }", "__g_config = { a: \"x\\u0000\" }", "__g_config = { /* a: \"x\"", "__g_config = {} a: \"x\"",
        "__g_config = { a: \"\" }",
    };
    for (size_t i = 0; i < sizeof(BROKEN) / sizeof(BROKEN[0]); i++) {
        CHECK(!cc_page_setting(BROKEN[i], "a"));
    }

    // With an authenticator app.
    cc_flow_t *f = start();
    password_page(f, "guardian.html");
    EXPECT(f, true, GUARD "/api/start-flow");
    CHECK_STR(f->req.bearer, "req.token.made-up");
    CHECK_STR(f->req.body, "{\"state_transport\":\"polling\"}");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"tx.token\",\"deviceAccount\":{\"methods\":[\"otp\"]}}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK(!f->sms);
    CHECK_STR(f->methods, "otp");
    CHECK(!f->request_token);

    cc_flow_code(f, "111111");
    EXPECT(f, true, GUARD "/api/verify-otp");
    CHECK_STR(f->req.bearer, "tx.token");
    CHECK_STR(json_str(f->req.body, "code"), "111111");
    CHECK_STR(json_str(f->req.body, "type"), "manual_input");
    cc_flow_answer(f, 403, NULL, "{\"errorCode\":\"invalid_otp\"}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_CODE);
    cc_flow_code(f, "222222");
    cc_flow_answer(f, 204, NULL, "");
    EXPECT(f, true, GUARD "/api/transaction-state");
    CHECK(!f->req.body);
    CHECK_INT(f->req.wait_ms, 0);
    CHECK_STR(f->req.bearer, "tx.token");
    cc_flow_answer(f, 200, NULL, "{\"state\":\"pending\"}");
    EXPECT(f, true, GUARD "/api/transaction-state");
    CHECK_INT(f->req.wait_ms, 2000);
    cc_flow_answer(f, 200, NULL, "{\"state\":\"accepted\",\"token\":\"sig+1/2=\"}");
    EXPECT(f, true, AUTH "/mfa?state=abc&x=1");
    CHECK(f->req.form && f->req.browser && !f->req.bearer);
    CHECK_STR(f->req.body, "accepted=true&signature=sig%2B1%2F2%3D");
    cc_flow_answer(f, 302, "/authorize/resume?state=abc", NULL);
    cc_flow_answer(f, 302, APP_BACK, NULL);
    finish(f);
    cc_flow_free(f);

    // The page may come only on the way back.
    f = start();
    password_page(f, "callback.html");
    cc_flow_answer(f, 302, "/mfa-page?x=1", NULL);
    html = fixture("guardian.html");
    cc_flow_answer(f, 200, NULL, html);
    free(html);
    EXPECT(f, true, GUARD "/api/start-flow");
    cc_flow_answer(f, 201, NULL, "{\"transaction_token\":\"t\"}");
    CHECK_INT(f->state, CC_FLOW_CODE); // nothing said about the account: its app
    CHECK(!f->sms);
    cc_flow_free(f);

    // And again after a code it took: the second round uses its own answers,
    // and nothing of the first is left (the leak checker's part).
    f = start();
    password_page(f, "guardian.html");
    for (int round = 0; round < 2; round++) {
        EXPECT(f, true, GUARD "/api/start-flow");
        cc_flow_answer(f, 200, NULL, round ? "{\"transactionToken\":\"two\"}" : "{\"transactionToken\":\"one\"}");
        cc_flow_code(f, "1");
        CHECK_STR(f->req.bearer, round ? "two" : "one");
        cc_flow_answer(f, 204, NULL, NULL);
        cc_flow_answer(f, 200, NULL, "{\"state\":\"accepted\",\"token\":\"s\"}");
        EXPECT(f, true, AUTH "/mfa?state=abc&x=1");
        if (!round) {
            cc_flow_answer(f, 302, "/mfa-page?again=1", NULL);
            html = fixture("guardian.html");
            cc_flow_answer(f, 200, NULL, html);
            free(html);
        }
    }
    cc_flow_answer(f, 302, APP_BACK, NULL);
    finish(f);
    cc_flow_free(f);

    // Five wrong codes end it.
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\",\"deviceAccount\":{\"availableMethods\":[\"push\",\"otp\"]}}");
    for (int i = 0; i < CC_CODE_TRIES; i++) {
        CHECK_INT(f->state, CC_FLOW_CODE);
        cc_flow_code(f, "000000");
        cc_flow_answer(f, 403, NULL, "{\"errorCode\":\"invalid_otp\"}");
    }
    EXPECT_FAIL(f, CC_FAIL_CODE);

    static const struct {
        int status;
        const char *body;
        int state;
        cc_fail_t why;
    } V[] = {
        {401, NULL, CC_FLOW_FAILED, CC_FAIL_EXPIRED},
        {403, "{\"errorCode\":\"transaction_expired\"}", CC_FLOW_FAILED, CC_FAIL_EXPIRED},
        {404, "{\"errorCode\":\"login_transaction_not_found\"}", CC_FLOW_FAILED, CC_FAIL_EXPIRED},
        {403, "{\"errorCode\":\"invalid_token\"}", CC_FLOW_FAILED, CC_FAIL_EXPIRED},
        {403, NULL, CC_FLOW_CODE, CC_FAIL_CODE},
        {400, "{\"errorCode\":\"invalid_otp\"}", CC_FLOW_CODE, CC_FAIL_CODE},
        {429, NULL, CC_FLOW_CODE, CC_FAIL_LOCKED},
        {500, NULL, CC_FLOW_CODE, CC_FAIL_SERVICE},
    };
    for (size_t i = 0; i < sizeof(V) / sizeof(V[0]); i++) {
        f = start();
        password_page(f, "guardian.html");
        cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\"}");
        cc_flow_code(f, "1");
        cc_flow_answer(f, V[i].status, NULL, V[i].body);
        CHECK_INT(f->state, V[i].state);
        CHECK_INT(f->fail, V[i].why);
        cc_flow_free(f);
    }

    // The service never decides, or says no.
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\"}");
    cc_flow_code(f, "1");
    cc_flow_answer(f, 204, NULL, NULL);
    int looks = 0;
    while (f->state == CC_FLOW_SEND && looks < 50) {
        cc_flow_answer(f, 200, NULL, "{\"state\":\"pending\"}");
        looks++;
    }
    CHECK_INT(looks, 5);
    EXPECT_FAIL(f, CC_FAIL_SERVICE);
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\"}");
    cc_flow_code(f, "1");
    cc_flow_answer(f, 204, NULL, NULL);
    cc_flow_answer(f, 200, NULL, "{\"state\":\"rejected\"}");
    EXPECT_FAIL(f, CC_FAIL_EXPIRED);

    // It doesn't open, or the account has no second factor yet.
    static const char *const OPEN[] = {"{}", "<html>", "", "{\"transactionToken\":\"\"}", "{\"transactionToken\":5}"};
    for (size_t i = 0; i < sizeof(OPEN) / sizeof(OPEN[0]); i++) {
        f = start();
        password_page(f, "guardian.html");
        cc_flow_answer(f, 200, NULL, OPEN[i]);
        EXPECT_FAIL(f, CC_FAIL_SERVICE);
    }
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\",\"enrollmentTxId\":\"e\",\"deviceAccount\":{\"methods\":[]},"
                                 "\"availableAuthenticationMethods\":[\"sms\"]}");
    EXPECT_FAIL(f, CC_FAIL_FACTOR);

    // Pages that lack a setting or name another host.
    static const char *const PAGES[] = {
        "<script>window.__g_config={serviceUrl:\"" GUARD "\",postActionURL:\"" AUTH "/mfa\"}</script>",
        "<script>window.__g_config={requestToken:\"r\",postActionURL:\"" AUTH "/mfa\"}</script>",
        "<script>window.__g_config={requestToken:\"r\",serviceUrl:\"" GUARD "\"}</script>",
        "<script>window.__g_config={requestToken:\"r\",serviceUrl:\"https://evil.example\",postActionURL:\"" AUTH "/mfa\"}</script>",
        "<script>window.__g_config={requestToken:\"r\",serviceUrl:\"" GUARD "\",postActionURL:\"https://evil.example/mfa\"}</script>",
        "<script>window.__g_config={requestToken:\"r\",serviceUrl:\"http://x.auth0.com\",postActionURL:\"" AUTH "/mfa\"}</script>",
    };
    for (size_t i = 0; i < sizeof(PAGES) / sizeof(PAGES[0]); i++) {
        f = start();
        to_password(f);
        cc_flow_answer(f, 200, NULL, PAGES[i]);
        EXPECT_FAIL(f, CC_FAIL_SERVICE);
    }
    // A path for the form's address is one on the page's host.
    f = start();
    to_password(f);
    cc_flow_answer(f, 200, NULL, "<script>window.__g_config={requestToken:\"r\",serviceUrl:\"" GUARD "\",postActionURL:\"/mfa?s=1\"}</script>");
    CHECK_INT(f->state, CC_FLOW_SEND);
    CHECK_STR(f->post_url, AUTH "/mfa?s=1");
    cc_flow_free(f);
}

#define SMS_START "{\"transactionToken\":\"tx\",\"deviceAccount\":{\"methods\":[\"sms\"],\"phoneNumber\":\"XXXX1234\"}}"

static void test_sms(void)
{
    cc_flow_t *f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, SMS_START);
    EXPECT(f, true, GUARD "/api/send-sms");
    CHECK_STR(f->req.bearer, "tx");
    CHECK(!f->req.body);
    cc_flow_answer(f, 204, NULL, NULL);
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_NONE);
    CHECK(f->sms);
    // Another one.
    cc_flow_text_again(f);
    EXPECT(f, true, GUARD "/api/send-sms");
    cc_flow_answer(f, 200, NULL, "{}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_NONE);
    // And one too many: the last code can still be entered.
    cc_flow_text_again(f);
    cc_flow_answer(f, 403, NULL, "{\"errorCode\":\"too_many_sms\"}");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_SMS);
    cc_flow_text_again(f);
    cc_flow_lost(f);
    CHECK_INT(f->state, CC_FLOW_CODE);
    cc_flow_code(f, "654321");
    cc_flow_answer(f, 200, NULL, "{}");
    cc_flow_answer(f, 200, NULL, "{\"state\":\"accepted\",\"token\":\"sig\"}");
    cc_flow_answer(f, 302, APP_BACK, NULL);
    finish(f);
    cc_flow_free(f);

    // The service may text by itself: the code is asked for all the same.
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, SMS_START);
    cc_flow_answer(f, 404, NULL, "<html>");
    CHECK_INT(f->state, CC_FLOW_CODE);
    CHECK_INT(f->fail, CC_FAIL_NONE);
    // Asked again when it has forgotten the sign-in.
    cc_flow_text_again(f);
    cc_flow_answer(f, 401, NULL, "{\"errorCode\":\"invalid_token\"}");
    EXPECT_FAIL(f, CC_FAIL_EXPIRED);

    // Both: the app needs no text.
    static const char *const BOTH[] = {"[\"sms\",\"otp\"]", "[\"pn\",\"sms\"]", "[\"push\",\"sms\"]"};
    for (int i = 0; i < 3; i++) {
        char body[128];
        snprintf(body, sizeof(body), "{\"transactionToken\":\"t\",\"availableAuthenticationMethods\":%s}", BOTH[i]);
        f = start();
        password_page(f, "guardian.html");
        cc_flow_answer(f, 200, NULL, body);
        CHECK_INT(f->state, CC_FLOW_CODE);
        CHECK(!f->sms);
        cc_flow_free(f);
    }
    // Odd names don't get into the log.
    f = start();
    password_page(f, "guardian.html");
    cc_flow_answer(f, 200, NULL, "{\"transactionToken\":\"t\",\"deviceAccount\":{\"methods\":[7,null,\"a b\",\"\\u0007\",\"sms\","
                                 "\"averyveryverylongname\",\"and-one\",\"and-two\",\"and-three\"]}}");
    CHECK(strlen(f->methods) < sizeof(f->methods));
    CHECK(!strncmp(f->methods, "a,sms,", 6));
    cc_flow_free(f);
}

static void test_forms(void)
{
    static const struct {
        const char *html, *form;
    } F[] = {
        {"", ""},
        {"<p>no form</p>", ""},
        {"<input type=\"text\" name=\"a\" value=\"1\">", ""},
        {"<input name=\"a\" value=\"1\">", ""},
        {"<input type=\"hidden\" value=\"1\">", ""},
        {"<input type=\"hidden\" name=\"a\" value=\"1\">", "a=1"},
        {"<input value=\"1\" name=\"a\" type=\"hidden\"/>", "a=1"},
        {"<INPUT TYPE='hidden' NAME='a' VALUE='x y'>", "a=x%20y"},
        {"<input type=hidden name=a value=1><input type=hidden name=b value=2>", "a=1&b=2"},
        {"<input type = \"hidden\"\n name = \"a\"\n value = \"1\">", "a=1"},
        {"<input type=\"hidden\" name=\"a\" value=\"b>c\" data-value=\"no\">", "a=b%3Ec"},
        {"<input data-name=\"x\" type=\"hidden\" name=\"a\" value=\"1\">", "a=1"},
        {"<input type=\"hidden\" name=\"a\" value=\"1\"", "a=1"},
        {"<inputs type=\"hidden\" name=\"a\" value=\"1\">", ""},
        {"<input type=\"hidden\" name=\"a", ""},
        {"<input", ""},
        {"<input =x type=hidden name=a>", "a="},
        {"<input type=\"hidden\" name=\"a\" value=\"&amp;&lt;&#x41;\">", "a=%26%3CA"},
    };
    for (size_t i = 0; i < sizeof(F) / sizeof(F[0]); i++) {
        char *form = cc_hidden_form(F[i].html);
        if (i != 14) { // an open quote runs to the end: any reading of it is fine
            CHECK_STR(form, F[i].form);
        }
        free(form);
    }
}

static void test_renewal(void)
{
    char *b = cc_renew_body("RT", "openid x");
    CHECK_STR(json_str(b, "grant_type"), "refresh_token");
    CHECK_STR(json_str(b, "refresh_token"), "RT");
    CHECK_STR(json_str(b, "scope"), "openid x");
    CHECK_STR(json_str(b, "client_id"), CC_CLIENT_ID);
    free(b);
    b = cc_renew_body("RT", "");
    CHECK_STR(json_str(b, "scope"), "openid offline_access comfortcloud.control a2w.control");
    free(b);
    char scope[CC_SCOPE_LEN];
    cc_scope_parse(TOKENS, scope);
    CHECK_STR(scope, "openid offline_access");
    cc_scope_parse("{}", scope);
    CHECK_STR(scope, "");
    cc_scope_parse(NULL, scope);
    CHECK_STR(scope, "");
}

int main(void)
{
    test_hosts();
    test_no_code();
    test_way_back();
    test_refused();
    test_classic();
    test_guardian();
    test_sms();
    test_forms();
    test_renewal();
    return check_done();
}
