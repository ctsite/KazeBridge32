// SPDX-License-Identifier: GPL-3.0-or-later
//
// Who is signed in, and what ends it: sessions, and devices that stay
// signed in, over restarts, a new password and the button. The real
// kb_web_auth.c runs over a document store and a clock made up here; it is
// included, so that a restart can empty its RAM.

#include <stdlib.h>
#include <string.h>

#include "check.h"

#include "../../components/kb_web/src/kb_web_auth.c"

int stub_critical;
static int64_t s_now = 1000000;
static char *s_doc;        // the "admin" document as stored
static int s_saves;        // how often it was written
static bool s_full;        // storage refuses to write
static bool s_unreadable;  // no memory to read it
static unsigned s_seed;

int64_t esp_timer_get_time(void)
{
    return s_now;
}

void esp_fill_random(void *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        s_seed = s_seed * 1103515245u + 12345u;
        ((uint8_t *)buf)[i] = (uint8_t)(s_seed >> 16);
    }
}

esp_err_t httpd_req_get_cookie_val(httpd_req_t *req, const char *name, char *val, size_t *len)
{
    CHECK_STR(name, "kb_session");
    if (!req->cookie) {
        return ESP_ERR_NOT_FOUND;
    }
    if (strlen(req->cookie) >= *len) {
        return ESP_ERR_INVALID_SIZE;
    }
    strcpy(val, req->cookie);
    return ESP_OK;
}

esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *field, const char *value)
{
    CHECK_STR(field, "Set-Cookie");
    req->set = value;
    return ESP_OK;
}

cJSON *kb_settings_load(const char *key)
{
    CHECK_STR(key, "admin");
    CHECK_INT(stub_critical, 0); // flash is never read inside a critical section
    return s_doc && !s_unreadable ? cJSON_Parse(s_doc) : NULL;
}

cJSON *kb_settings_load_obj(const char *key)
{
    cJSON *o = kb_settings_load(key);
    return o ? o : cJSON_CreateObject();
}

bool kb_settings_exists(const char *key)
{
    (void)key;
    return s_doc != NULL;
}

esp_err_t kb_settings_save(const char *key, const cJSON *doc)
{
    (void)key;
    CHECK_INT(stub_critical, 0);
    if (s_full) {
        return ESP_FAIL;
    }
    free(s_doc);
    s_doc = cJSON_PrintUnformatted(doc);
    s_saves++;
    return ESP_OK;
}

void ws_close_all(void)
{
}

static void restart(void)
{
    memset(s_sessions, 0, sizeof(s_sessions));
    memset(s_fails, 0, sizeof(s_fails));
    memset(&s_stay, 0, sizeof(s_stay));
    s_stay_known = false;
    s_admin = -1;
    s_now = 1000000;
}

static void fresh(void)
{
    free(s_doc);
    s_doc = NULL;
    s_full = s_unreadable = false;
    restart();
    CHECK_INT(auth_set_password("a password"), ESP_OK);
    s_saves = 0;
}

// A browser: it keeps the cookie it was given.
typedef struct {
    char jar[40];
    long max_age;
} browser_t;

static void take(browser_t *b, const httpd_req_t *req)
{
    if (!req->set) {
        return;
    }
    CHECK(strstr(req->set, "; Path=/; HttpOnly; SameSite=Strict; Max-Age=") != NULL);
    b->jar[0] = '\0';
    sscanf(req->set, "kb_session=%39[0-9a-f]", b->jar);
    b->max_age = strtol(strstr(req->set, "Max-Age=") + 8, NULL, 10);
}

static bool sign_in(browser_t *b, bool stay)
{
    httpd_req_t req = {.cookie = b->jar[0] ? b->jar : NULL};
    web_ctx_t ctx = {.req = &req};
    bool ok = auth_new_session(&ctx, stay);
    CHECK(ctx.session);
    take(b, &req);
    CHECK_INT(strlen(b->jar), 32);
    return ok;
}

static bool in(const browser_t *b)
{
    httpd_req_t req = {.cookie = b->jar[0] ? b->jar : NULL};
    bool ok = auth_session_valid(&req);
    CHECK_INT(stub_critical, 0);
    return ok;
}

static void sign_out(browser_t *b)
{
    httpd_req_t req = {.cookie = b->jar};
    web_ctx_t ctx = {.req = &req, .session = true};
    auth_end_session(&ctx);
    CHECK(!ctx.session);
    take(b, &req);
    CHECK_INT(b->max_age, 0);
}

static void pass(int64_t minutes)
{
    s_now += minutes * 60 * 1000000;
}

static void test_ordinary_sessions(void)
{
    fresh();
    browser_t a = {0}, none = {0};
    CHECK(!in(&none));
    CHECK(sign_in(&a, false));
    CHECK_INT(a.max_age, 7 * 24 * 3600);
    CHECK(in(&a));
    CHECK_INT(auth_stay_count(), 0);
    CHECK_INT(s_saves, 0); // nothing is written for one
    pass(29);
    CHECK(in(&a));
    pass(31);
    CHECK(!in(&a));
    sign_in(&a, false);
    restart();
    CHECK(!in(&a));
    // A fifth sign-in ends the oldest.
    browser_t b[5] = {0};
    for (int i = 0; i < 5; i++) {
        sign_in(&b[i], false);
        pass(1);
    }
    CHECK(!in(&b[0]) && in(&b[1]) && in(&b[4]));
}

static void test_staying(void)
{
    fresh();
    browser_t a = {0}, b = {0};
    CHECK(sign_in(&a, true));
    CHECK_INT(a.max_age, STAY_COOKIE_S); // whole, not cut off by its buffer
    CHECK_INT(auth_stay_count(), 1);
    CHECK(strstr(s_doc, a.jar) == NULL); // the cookie itself is never stored
    pass(60 * 24 * 30);
    CHECK(in(&a));
    restart();
    CHECK(in(&a));
    CHECK_INT(s_saves, 1); // using it writes nothing

    // It takes no session from the others, nor they its place.
    browser_t o[5] = {0};
    for (int i = 0; i < 5; i++) {
        sign_in(&o[i], false);
        pass(1);
        CHECK(in(&a));
    }
    CHECK(in(&o[1]) && in(&o[4]));

    // A visit starts the browser's own limit over, for it alone.
    httpd_req_t req = {.cookie = a.jar};
    web_ctx_t ctx = {.req = &req};
    auth_renew_cookie(&ctx);
    CHECK(req.set && strstr(req.set, a.jar) && strstr(req.set, "Max-Age=34560000"));
    req = (httpd_req_t){.cookie = o[4].jar};
    auth_renew_cookie(&ctx);
    CHECK(req.set == NULL);

    // Signing out ends this device's, also after a restart.
    sign_in(&b, true);
    char old[40];
    strcpy(old, a.jar);
    sign_out(&a);
    strcpy(a.jar, old);
    CHECK(!in(&a) && in(&b));
    restart();
    CHECK(!in(&a) && in(&b));
    CHECK_INT(auth_stay_count(), 1);

    // Signing in again with the switch off: its place is given up.
    strcpy(old, b.jar);
    sign_in(&b, false);
    CHECK_INT(auth_stay_count(), 0);
    strcpy(b.jar, old);
    CHECK(!in(&b));

    // Only so many; the oldest goes.
    browser_t m[STAY_MAX + 1] = {0};
    for (int i = 0; i <= STAY_MAX; i++) {
        sign_in(&m[i], true);
    }
    CHECK(!in(&m[0]) && in(&m[1]) && in(&m[STAY_MAX]));
    CHECK_INT(auth_stay_count(), STAY_MAX);
}

static void test_everybody_out(void)
{
    browser_t a, b;
    for (int how = 0; how < 5; how++) {
        fresh();
        memset(&a, 0, sizeof(a));
        memset(&b, 0, sizeof(b));
        sign_in(&a, true);
        sign_in(&b, false);
        CHECK(in(&a) && in(&b));
        if (how == 0) { // Sign Out All Devices
            CHECK_INT(auth_end_all(), ESP_OK);
        } else if (how == 1) { // Remove Password, and a new one
            CHECK_INT(auth_decline(), ESP_OK);
            auth_end_all();
            CHECK(!in(&a));
            CHECK_INT(auth_set_password("a password"), ESP_OK); // the same one, even
        } else if (how == 2) { // the button: the document is gone
            free(s_doc);
            s_doc = NULL;
            auth_admin_forget();
            auth_end_all();
            CHECK(s_doc == NULL);
        } else if (how == 3) { // a password set by a version that knows none of this
            cJSON *doc = cJSON_Parse(s_doc);
            kb_json_set_str(doc, "salt", "00112233445566778899aabbccddeeff");
            kb_settings_save("admin", doc);
            cJSON_Delete(doc);
            restart();
        } else { // storage fails: out for now, and it says that it isn't for good
            s_full = true;
            CHECK(auth_end_all() != ESP_OK);
        }
        CHECK(!in(&a) && (how == 3 || !in(&b)));
        CHECK_INT(auth_stay_count(), 0);
        if (how < 4) {
            restart();
            CHECK(!in(&a) && !in(&b));
        }
    }
}

static void test_trouble(void)
{
    fresh();
    browser_t a = {0};
    s_full = true;
    CHECK(!sign_in(&a, true)); // told apart: signed in, but not to stay
    CHECK(in(&a));
    CHECK_INT(a.max_age, 7 * 24 * 3600);
    CHECK_INT(auth_stay_count(), 0);
    s_full = false;
    CHECK(sign_in(&a, true));
    // Without memory to read who stays, nobody does; it is read again later.
    restart();
    s_unreadable = true;
    CHECK(!in(&a));
    s_unreadable = false;
    CHECK(in(&a));
    // Made-up cookies.
    browser_t x = {.jar = "00000000000000000000000000000000"};
    CHECK(!in(&x));
    strcpy(x.jar, "short");
    CHECK(!in(&x));
}

int main(void)
{
    test_ordinary_sessions();
    test_staying();
    test_everybody_out();
    test_trouble();
    free(s_doc);
    return check_done();
}
