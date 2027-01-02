// SPDX-License-Identifier: GPL-3.0-or-later
//
// The account's session when the cloud refuses a request: the real
// pn_cloud.c with a made-up cloud and clock. The cloud words an expired
// session and a device's stale Auth the same way.

#include "../../components/kb_int_panasonic/src/pn_cloud.c"

#include <strings.h>

#include "check.h"

#define MINUTE 60000000LL

int64_t stub_now_us = MINUTE;

// ---- kb_core -------------------------------------------------------------------

static kb_account_state_t g_state;

bool kb_core_tls_acquire(uint32_t timeout_ms)
{
    (void)timeout_ms;
    return true;
}

void kb_core_tls_release(void)
{
}

bool kb_core_clock_synced(void)
{
    return false;
}

cJSON *kb_core_account_doc(const char *integration)
{
    (void)integration;
    return cJSON_Parse("{\"user\":\"u@example.com\",\"pass\":\"p\"}");
}

cJSON *kb_core_account_tokens_load(const char *integration)
{
    (void)integration;
    return NULL;
}

esp_err_t kb_core_account_tokens_save(const char *integration, const cJSON *tokens)
{
    (void)integration, (void)tokens;
    return ESP_OK;
}

void kb_core_account_set_state(const char *integration, kb_account_state_t state, const char *err)
{
    (void)integration, (void)err;
    g_state = state;
}

// ---- The cloud -----------------------------------------------------------------

static int g_session;       // the one that counts is "t<g_session>"
static int g_signins;
static int g_signin_status;
static esp_err_t g_open;   // what connecting comes to
static int64_t g_headers;  // below 0: no answer after the request, and why
static struct fake_client {
    char path[64], token[16], auth[16], body[128];
    int status;
    size_t sent;
} g_c;

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg)
{
    memset(&g_c, 0, sizeof(g_c));
    snprintf(g_c.path, sizeof(g_c.path), "%s", strrchr(cfg->url, '/'));
    return &g_c;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    if (strcasecmp(key, "cptoken") == 0) {
        snprintf(c->token, sizeof(c->token), "%s", value);
    } else if (strcasecmp(key, "auth") == 0) {
        snprintf(c->auth, sizeof(c->auth), "%s", value);
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len)
{
    (void)write_len;
    stub_now_us += 300000;
    if (g_open != ESP_OK) {
        return g_open;
    }
    char now[16];
    if (strcmp(c->path, "/userlogin1") == 0) {
        g_signins++;
        c->status = g_signin_status;
        if (c->status == 200) {
            snprintf(c->body, sizeof(c->body), "{\"CPToken\":\"t%d\",\"RefreshToken\":\"r\"}", ++g_session);
        }
        return ESP_OK;
    }
    snprintf(now, sizeof(now), "t%d", g_session);
    if (strcmp(c->token, now) != 0 || strcmp(c->auth, "stale") == 0) {
        c->status = 417;
        snprintf(c->body, sizeof(c->body), "{\"StateMsg\":\"CPToken,auth\"}");
    } else {
        c->status = 200;
        snprintf(c->body, sizeof(c->body), "{\"devices\":[{\"Info\":[{\"CommandType\":\"0x00\",\"status\":\"1\"}]}]}");
    }
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int len)
{
    (void)c, (void)data;
    return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    if (g_headers < 0) {
        stub_now_us += 15000000;
        return g_headers;
    }
    return (int64_t)strlen(c->body);
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->status;
}

int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len)
{
    size_t left = strlen(c->body) - c->sent, n = left < (size_t)len ? left : (size_t)len;
    memcpy(buf, c->body + c->sent, n);
    c->sent += n;
    return (int)n;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    (void)c;
    return true;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    (void)c;
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    (void)c;
    return ESP_OK;
}

// ---- Tests ---------------------------------------------------------------------

static void start(bool with_session)
{
    stub_now_us += 600 * MINUTE;
    pn_cloud_stop();
    pn_cloud_start();
    g_session = 100;
    g_signins = 0;
    g_signin_status = 200;
    if (with_session) {
        set_tokens("t100", "r", 0, true);
    }
}

static char g_why[64]; // the last request's reason

static esp_err_t read_unit(const char *gwid, const char *auth)
{
    static const uint8_t codes[] = {0x00};
    pn_status_t st;
    job_t job = {.type = JOB_READ, .gwid = gwid, .auth = auth, .codes = codes, .ncodes = 1, .status = &st};
    esp_err_t e = device_request(&job);
    snprintf(g_why, sizeof(g_why), "%s", job.err);
    return e;
}

// A device whose Auth the cloud refuses, beside one that is fine, polled
// every minute for six hours.
static void test_stale_device(bool with_session, int stale)
{
    start(with_session);
    int failed = 0;
    for (int m = 0; m < 360; m++) {
        int64_t t = stub_now_us;
        for (int i = 0; i < stale; i++) {
            CHECK(read_unit(i ? "B" : "A", "stale") != ESP_OK);
        }
        failed += read_unit("C", "good") != ESP_OK;
        stub_now_us = t + MINUTE;
    }
    CHECK_INT(failed, 0);
    CHECK(g_signins >= 1 && g_signins <= 6 * stale + 1); // once an hour for each
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
}

// The session ends by itself: one new sign-in, and no failure.
static void test_expired_session(void)
{
    start(true);
    CHECK_INT(read_unit("C", "good"), ESP_OK);
    CHECK_INT(g_signins, 0);
    g_session++;
    CHECK_INT(read_unit("C", "good"), ESP_OK);
    CHECK_INT(g_signins, 1);

    // Again, soon after: not before the ten minutes are over.
    g_session++;
    int64_t t = stub_now_us;
    while (read_unit("C", "good") != ESP_OK && stub_now_us - t < 60 * MINUTE) {
        stub_now_us += MINUTE;
    }
    CHECK_INT(g_signins, 2);
    CHECK(stub_now_us - t <= 11 * MINUTE);

    // Also while another device's Auth is stale.
    for (int m = 0; m < 30; m++) {
        read_unit("A", "stale");
        stub_now_us += MINUTE;
    }
    int before = g_signins;
    g_session++;
    CHECK(read_unit("A", "stale") != ESP_OK); // has had its sign-in
    CHECK_INT(g_signins, before);
    CHECK_INT(read_unit("C", "good"), ESP_OK);
    CHECK_INT(g_signins, before + 1);
}

// The password was changed: one attempt, then the account shows the error
// until the person signs in.
static void test_rejected_password(void)
{
    start(true);
    CHECK_INT(read_unit("C", "good"), ESP_OK);
    g_session++;
    g_signin_status = 400;
    for (int m = 0; m < 120; m++) {
        CHECK(read_unit("C", "good") != ESP_OK);
        stub_now_us += MINUTE;
    }
    CHECK_INT(g_signins, 1);
    CHECK_INT(g_state, KB_ACCOUNT_ERROR);
}

// The cloud can't be reached for the sign-in: the session in hand stays.
static void test_unreachable(void)
{
    start(true);
    g_signin_status = 503;
    CHECK(read_unit("A", "stale") != ESP_OK);
    CHECK_INT(g_signins, 1);
    CHECK_INT(read_unit("C", "good"), ESP_OK);
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
}

// A cloud that can't be reached, and one that takes the request and gives no
// answer: two reasons, and the session stays in both.
static void test_no_answer(void)
{
    start(true);
    g_open = ESP_FAIL;
    CHECK_INT(read_unit("A", "good"), ESP_FAIL);
    CHECK_STR(g_why, "cloud unreachable");
    g_open = ESP_OK;
    g_headers = -ESP_ERR_HTTP_EAGAIN;
    CHECK_INT(read_unit("A", "good"), ESP_FAIL);
    CHECK_STR(g_why, "no answer in time");
    g_headers = ESP_FAIL; // the cloud closed the connection
    CHECK_INT(read_unit("A", "good"), ESP_FAIL);
    CHECK_STR(g_why, "cloud unreachable");
    g_headers = 0;
    CHECK_INT(read_unit("A", "good"), ESP_OK);
    CHECK_INT(g_signins, 0);
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
}

int main(void)
{
    pn_cloud_init();
    test_stale_device(false, 1);
    test_stale_device(true, 1);
    test_stale_device(true, 2);
    test_expired_session();
    test_rejected_password();
    test_unreachable();
    test_no_answer();
    pn_cloud_stop();
    return check_done();
}
