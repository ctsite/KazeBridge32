// SPDX-License-Identifier: GPL-3.0-or-later
//
// A Xiaomi account from the sign-in to the session's end: the real
// xm_cloud.c with a made-up service and clock. The service encrypts its
// answers and refuses an old session as the real one does.

#include <stdlib.h>
#include <strings.h>

#include "check.h"
#include "xm_proto.h"

static char *seen_body(const char *path, const char *data, const char *security, const uint8_t random[8],
                       uint32_t minutes, uint8_t key[XM_KEY_LEN]);
#define xm_cloud_body seen_body
#include "../../components/kb_int_mihome/src/xm_cloud.c"
#undef xm_cloud_body

#define MINUTE 60000000LL
#define PAGE "https://account.example/login?ticket=1"
#define POLL "https://lp.example/lp/s?k=1"

int64_t stub_now_us = MINUTE;

void test_cloud_job(void)
{
    if (g.fn) {
        work_t fn = g.fn;
        g.fn = NULL;
        g.result = fn(g.arg);
    }
}

// ---- kb_core -------------------------------------------------------------------

static kb_account_state_t g_state;
static char g_state_err[80], g_page[80];
static cJSON *g_tokens;
static int g_slots, g_polls, g_stop_after, g_valid_s;
static bool g_clock = true, g_other;

bool kb_core_tls_acquire(uint32_t timeout_ms)
{
    (void)timeout_ms;
    g_slots++;
    CHECK_INT(g_slots, 1);
    return true;
}

void kb_core_tls_release(void)
{
    g_slots--;
}

bool kb_core_clock_synced(void)
{
    return g_clock;
}

cJSON *kb_core_account_doc(const char *integration)
{
    (void)integration;
    return NULL;
}

cJSON *kb_core_account_tokens_load(const char *integration)
{
    CHECK_STR(integration, "mihome");
    return cJSON_Duplicate(g_tokens, true);
}

esp_err_t kb_core_account_tokens_save(const char *integration, const cJSON *tokens)
{
    (void)integration;
    cJSON_Delete(g_tokens);
    g_tokens = cJSON_Duplicate(tokens, true);
    return ESP_OK;
}

void kb_core_account_set_state(const char *integration, kb_account_state_t state, const char *err)
{
    (void)integration;
    g_state = state;
    snprintf(g_state_err, sizeof(g_state_err), "%s", err ? err : "");
}

void kb_core_account_link_page(const char *integration, const char *url, int valid_s)
{
    (void)integration;
    snprintf(g_page, sizeof(g_page), "%s", url);
    g_valid_s = valid_s;
}

bool kb_core_account_link_stopped(const char *integration)
{
    (void)integration;
    return g_stop_after && g_polls >= g_stop_after;
}

bool kb_core_account_is_other(const char *integration, const char *user)
{
    (void)integration;
    CHECK_STR(user, "6012345678");
    return g_other;
}

// ---- The service ---------------------------------------------------------------

static int g_session;       // the one that counts is "s<g_session>"
static int g_renewals, g_connections, g_signs_in_at, g_status;
static bool g_down, g_revoked, g_detour;
static void (*g_renewing)(void);         // while the service is being asked for a new session
static void (*g_listing)(void);          // while it is asked for the homes
static char g_data[2048], g_path[64], g_log[2000], g_last_host[48];
static uint8_t g_key[XM_KEY_LEN];

static char *seen_body(const char *path, const char *data, const char *security, const uint8_t random[8],
                       uint32_t minutes, uint8_t key[XM_KEY_LEN])
{
    char *b = xm_cloud_body(path, data, security, random, minutes, key);
    snprintf(g_data, sizeof(g_data), "%s", data);
    snprintf(g_path, sizeof(g_path), "%s", path);
    memcpy(g_key, key, sizeof(g_key));
    return b;
}

static struct fake_client {
    char url[1024], cookie[512];
    void *user;
    esp_err_t (*on)(esp_http_client_event_t *ev);
    int status, timeout_ms;
    char *body;
    size_t sent;
    bool connected;
} g_c;

static void head(const char *key, const char *value)
{
    char k[32], v[256];
    snprintf(k, sizeof(k), "%s", key);
    snprintf(v, sizeof(v), "%s", value);
    g_c.on(&(esp_http_client_event_t){HTTP_EVENT_ON_HEADER, g_c.user, k, v});
}

// `json` as the service seals it.
static char *sealed(const char *json)
{
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(json), at = 0;
    uint8_t *x = calloc(1, n + 3);
    char *out = malloc(n * 2 + 8);
    xm_rc4_t c;
    xm_rc4_init(&c, g_key, XM_KEY_LEN);
    xm_rc4_run(&c, (const uint8_t *)json, x, n);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t w = (uint32_t)x[i] << 16 | (uint32_t)x[i + 1] << 8 | x[i + 2];
        for (size_t j = 0; j < 4; j++) {
            out[at++] = i + j > n ? '=' : B64[w >> (18 - 6 * j) & 63];
        }
    }
    out[at] = '\0';
    free(x);
    return out;
}

// One element for every type of device, and the pages of one shared home.
static const char *api(void)
{
    if (!strcmp(g_path, "/home/device_list")) {
        return "{\"code\":0,\"message\":\"ok\",\"result\":{\"list\":["
               "{\"did\":\"1\",\"name\":\"Fan\",\"model\":\"xiaomi.fan.x\",\"spec_type\":\"urn:miot-spec-v2:device:fan:0000A005:x:1\"},"
               "{\"did\":\"2\",\"name\":\"Lamp\",\"model\":\"xiaomi.light.x\",\"spec_type\":\"urn:miot-spec-v2:device:light:0000A001:x:1\"},"
               "{\"did\":\"3\",\"name\":\"Bath\",\"model\":\"x.bhf_light.y\",\"spec_type\":\"urn:miot-spec-v2:device:bath-heater:0000A028:x:1\"}]}}";
    }
    if (!strcmp(g_path, "/v2/homeroom/gethome_merged")) {
        if (g_listing) {
            void (*f)(void) = g_listing;
            g_listing = NULL;
            f();
        }
        return "{\"code\":0,\"result\":{\"homelist\":[{\"id\":\"11\",\"uid\":6012345678}],"
               "\"share_home_list\":[{\"id\":\"22\",\"uid\":77},{\"id\":\"x\\\"y\",\"uid\":78}]}}";
    }
    if (!strcmp(g_path, "/v2/home/home_device_list")) {
        if (strstr(g_data, "\"home_id\":11")) {
            CHECK(strstr(g_data, "\"home_owner\":6012345678") != NULL);
            return "{\"code\":0,\"result\":{\"device_info\":[{\"did\":\"1\",\"model\":\"xiaomi.fan.x\",\"name\":\"Other\","
                   "\"localip\":\"192.0.2.1\"}],\"has_more\":false}}";
        }
        CHECK(strstr(g_data, "\"home_id\":22") != NULL);
        return strstr(g_data, "\"start_did\":\"5\"")
                   ? "{\"code\":0,\"result\":{\"device_info\":[{\"did\":\"6\",\"model\":\"x.derh.y\"}],\"max_did\":\"5\",\"has_more\":true}}"
                   : "{\"code\":0,\"result\":{\"device_info\":[{\"did\":\"5\",\"model\":\"x.airp.y\"}],\"max_did\":5,\"has_more\":1}}";
    }
    if (!strcmp(g_path, "/miotspec/prop/get")) {
        return "{\"code\":0,\"message\":\"ok\",\"result\":[{\"did\":\"1\",\"siid\":2,\"piid\":1,\"code\":0,\"value\":true}]}";
    }
    return "{\"code\":-8,\"message\":\"data type not valid\"}";
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg)
{
    CHECK(!g_c.body);
    memset(&g_c, 0, sizeof(g_c));
    CHECK(strlen(cfg->url) < sizeof(g_c.url));
    CHECK(strstr(cfg->user_agent, "APP/xiaomi.smarthome") != NULL);
    strcpy(g_c.url, cfg->url);
    g_c.on = cfg->event_handler;
    g_c.timeout_ms = cfg->timeout_ms;
    return &g_c;
}

esp_err_t esp_http_client_set_url(esp_http_client_handle_t c, const char *url)
{
    strcpy(c->url, url);
    return ESP_OK;
}

esp_err_t esp_http_client_set_method(esp_http_client_handle_t c, esp_http_client_method_t method)
{
    (void)c, (void)method;
    return ESP_OK;
}

esp_err_t esp_http_client_set_user_data(esp_http_client_handle_t c, void *data)
{
    c->user = data;
    return ESP_OK;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t c, const char *key, const char *value)
{
    if (!strcasecmp(key, "Cookie")) {
        CHECK(strlen(value) < sizeof(c->cookie));
        snprintf(c->cookie, sizeof(c->cookie), "%s", value);
    }
    return ESP_OK;
}

esp_err_t esp_http_client_delete_header(esp_http_client_handle_t c, const char *key)
{
    if (!strcasecmp(key, "Cookie")) {
        c->cookie[0] = '\0';
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t c, int write_len)
{
    (void)write_len;
    char host[48], now[24];
    stub_now_us += 300000;
    host_of(c->url, host, sizeof(host));
    if (!c->connected) {
        g_connections++;
    } else {
        CHECK_STR(host, g_last_host);    // never another host's request on a connection
    }
    strcpy(g_last_host, host);
    c->connected = true;
    free(c->body);
    c->body = NULL;
    c->sent = 0;
    c->status = 200;
    strncat(g_log, strrchr(c->url, '/'), strcspn(strrchr(c->url, '/'), "?"));
    strcat(g_log, " ");
    if (g_down) {
        stub_now_us += c->timeout_ms * 1000LL;
        return ESP_FAIL;
    }
    if (strstr(c->url, "/longPolling/loginUrl")) {
        CHECK(strstr(c->url, "sid=xiaomiio") != NULL);
        c->body = strdup("&&&START&&&{\"loginUrl\":\"" PAGE "\",\"lp\":\"" POLL "\",\"timeout\":300,\"code\":0}");
    } else if (!strcmp(c->url, POLL)) {
        CHECK_INT(c->timeout_ms, LINK_HOLD_MS);
        if (++g_polls != g_signs_in_at) {
            stub_now_us += c->timeout_ms * 1000LL;
            return ESP_FAIL;             // it holds the request until the person is done
        }
        c->body = strdup(g_detour ? "&&&START&&&{\"passToken\":\"V1:abc\",\"userId\":6012345678,"
                                    "\"location\":\"https://sts.example/sts?d=8\",\"code\":0}"
                                  : "&&&START&&&{\"ssecurity\":\"c2VjcmV0\",\"passToken\":\"V1:abc\",\"userId\":6012345678,"
                                    "\"cUserId\":\"c\",\"location\":\"https://sts.example/sts?d=1\",\"code\":0}");
    } else if (!strncmp(c->url, "https://sts.example/", 20)) {
        if (strstr(c->url, "d=1")) {     // by way of another address
            c->status = 302;
            head("Location", "https://sts.example/sts?d=2");
        } else if (strstr(c->url, "d=8")) { // the key in the head, a path only, and a page to confirm
            c->status = 302;
            head("Extension-Pragma", "{\"ssecurity\":\"c2VjcmV0\"}");
            head("Location", "/sts/confirm?d=9&skipUrl=https%3A%2F%2Fsts.example%2Fsts%3Fd%3D2");
        } else if (strstr(c->url, "d=9")) {
            c->body = strdup("<html>");
        } else {
            snprintf(now, sizeof(now), "serviceToken=s%d; Path=/", ++g_session);
            head("Set-Cookie", "other=1; Path=/");
            head("Set-Cookie", now);
            c->body = strdup("ok");
        }
    } else if (strstr(c->url, "/pass/serviceLogin")) {
        g_renewals++;
        if (g_renewing) {
            void (*f)(void) = g_renewing;
            g_renewing = NULL;
            f();
        }
        CHECK(strstr(c->cookie, "userId=6012345678; passToken=V1:") != NULL);
        c->body = strdup(g_revoked ? "&&&START&&&{\"code\":70016,\"location\":\"https://a.example/fe/login\"}"
                                   : "&&&START&&&{\"ssecurity\":\"bmV3ZXI=\",\"passToken\":\"V1:def\",\"userId\":6012345678,"
                                     "\"location\":\"https://sts.example/sts?d=2\",\"code\":0}");
    } else if (strstr(c->url, "miot-spec.org")) {
        size_t n;
        CHECK_STR(c->cookie, "");        // the account is nobody's business there
        c->status = strstr(c->url, ":gone:") ? 404 : 200;
        c->body = c->status == 200 ? check_read_file("fixtures/mihome/fan.json", &n) : strdup("{}");
    } else {
        CHECK(!strncmp(c->url, "https://sg.api.io.mi.com/app/", 29));
        snprintf(now, sizeof(now), " serviceToken=s%d;", g_session);
        if (g_status) {
            c->status = g_status;
        } else if (!strstr(c->cookie, now)) {
            c->status = 401;
            c->body = strdup("{\"code\":3,\"message\":\"auth err\"}");
        } else {
            c->body = sealed(api());
        }
    }
    return ESP_OK;
}

int esp_http_client_write(esp_http_client_handle_t c, const char *data, int len)
{
    (void)c;
    CHECK(strstr(data, "data=") != NULL);
    return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t c)
{
    (void)c;
    return 0;
}

int esp_http_client_get_status_code(esp_http_client_handle_t c)
{
    return c->status;
}

int esp_http_client_read(esp_http_client_handle_t c, char *buf, int len)
{
    size_t left = c->body ? strlen(c->body) - c->sent : 0, n = left < (size_t)len ? left : (size_t)len;
    if (n) {
        memcpy(buf, c->body + c->sent, n);
    }
    c->sent += n;
    return (int)n;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t c)
{
    (void)c;
    return true;
}

bool esp_http_client_is_persistent_connection(esp_http_client_handle_t c)
{
    (void)c;
    return true;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t c)
{
    c->connected = false;
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t c)
{
    free(c->body);
    c->body = NULL;
    return ESP_OK;
}

// ---- Tests -----------------------------------------------------------------------

static const char *saved(const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItem(g_tokens, name));
}

static esp_err_t link_account(int at, int stop_after, cJSON **doc, char err[64])
{
    g_polls = 0;
    g_signs_in_at = at;
    g_stop_after = stop_after;
    err[0] = g_page[0] = '\0';
    *doc = cJSON_CreateObject();
    esp_err_t e = xm_cloud_link(*doc, err, 64);
    CHECK_INT(g_slots, 0);
    CHECK(g_c.body == NULL);
    // kb_core keeps the tokens, once the person can't leave any more.
    cJSON *t = cJSON_DetachItemFromObject(*doc, "tokens");
    CHECK((t != NULL) == (e == ESP_OK));
    if (t) {
        kb_core_account_tokens_save("mihome", t);
        cJSON_Delete(t);
    }
    return e;
}

static void test_sign_in(void)
{
    cJSON *doc;
    char err[64];
    // Nobody signs in: it ends when the page does.
    int64_t t = stub_now_us;
    CHECK_INT(link_account(0, 0, &doc, err), KB_ACCOUNT_CODE_EXPIRED);
    CHECK_STR(g_page, PAGE);
    CHECK_INT(g_valid_s, 300);
    CHECK(stub_now_us - t > 290 * 1000000LL && stub_now_us - t < 320 * 1000000LL);
    CHECK(!g_tokens);
    cJSON_Delete(doc);
    // The person leaves: at once.
    CHECK_INT(link_account(0, 2, &doc, err), ESP_ERR_INVALID_STATE);
    CHECK_INT(g_polls, 2);
    cJSON_Delete(doc);
    // Another account than the one signed in.
    g_other = true;
    CHECK_INT(link_account(1, 0, &doc, err), KB_ACCOUNT_OTHER);
    CHECK(!g_tokens && !cJSON_GetObjectItem(doc, "user"));
    g_other = false;
    cJSON_Delete(doc);
    // The service can't be reached.
    g_down = true;
    CHECK_INT(link_account(1, 0, &doc, err), ESP_FAIL);
    CHECK_STR(err, "cloud unreachable");
    CHECK_STR(g_page, "");
    g_down = false;
    cJSON_Delete(doc);
    // The long way round.
    g_detour = true;
    CHECK_INT(link_account(1, 0, &doc, err), ESP_OK);
    CHECK_STR(saved("security"), "c2VjcmV0");
    CHECK_STR(saved("service"), "s1");
    g_detour = false;
    g_session = 0;
    cJSON_Delete(doc);

    CHECK_INT(link_account(3, 0, &doc, err), ESP_OK);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItem(doc, "user")), "6012345678");
    CHECK_STR(saved("service"), "s1");
    CHECK_STR(saved("security"), "c2VjcmV0");
    CHECK_STR(saved("pass"), "V1:abc");
    CHECK_INT((int)strlen(saved("device")), 16);
    cJSON_Delete(doc);
    CHECK_INT(xm_cloud_start(NULL), ESP_OK);
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
    CHECK(xm_cloud_signed_in());
}

static void test_devices(void)
{
    xm_device_t d[8];
    int n, others;
    char err[64];
    g_connections = 0;
    CHECK_INT(xm_cloud_devices("SG", d, 8, &n, &others, err, sizeof(err)), ESP_OK);
    CHECK_INT(n, 4);                     // the lamp is left out, and what both lists have comes once
    CHECK_INT(others, 1);
    CHECK_STR(d[0].did, "1");
    CHECK_STR(d[1].did, "3");
    CHECK_STR(d[2].did, "5");
    CHECK_STR(d[3].did, "6");            // the shared home's second page
    CHECK_STR(d[0].name, "Fan");         // what the first list said stays,
    CHECK_STR(d[0].ip, "192.0.2.1");     // and the second adds to it
    CHECK_INT(g_connections, 1);         // one handshake for all of it
    CHECK_INT(g_slots, 0);
    // A unit waits for the cloud all the time: it gets in after each
    // request, and the list is the same.
    g_connections = 0;
    g.waiting = 1;
    CHECK_INT(xm_cloud_devices("SG", d, 8, &n, &others, err, sizeof(err)), ESP_OK);
    CHECK_INT(g.waiting, 1);
    g.waiting = 0;
    CHECK_INT(n, 4);
    CHECK_INT(others, 1);
    CHECK_INT(g_connections, 5);
    CHECK_INT(xm_cloud_devices("SG", d, 2, &n, &others, err, sizeof(err)), ESP_OK);
    CHECK_INT(n, 2);                     // no more than there is room for
    CHECK_INT(xm_cloud_devices("XX", d, 8, &n, &others, err, sizeof(err)), ESP_ERR_INVALID_ARG);

    xm_profile_t p;
    CHECK_INT(xm_cloud_spec("urn:miot-spec-v2:device:fan:0000A005:x-y:1", &p, err, sizeof(err)), ESP_OK);
    CHECK_INT(p.kind, KB_KIND_FAN);
    CHECK_INT(xm_cloud_spec("urn:miot-spec-v2:device:fan:0000A005:gone:1", &p, err, sizeof(err)), ESP_ERR_NOT_FOUND);
    CHECK_INT(xm_cloud_spec("urn:x&y=1", &p, err, sizeof(err)), ESP_ERR_INVALID_ARG);
    CHECK_INT(xm_cloud_spec("", &p, err, sizeof(err)), ESP_ERR_NOT_SUPPORTED);
}

static esp_err_t read_one(char err[64])
{
    cJSON *result, *params = cJSON_Parse("[{\"did\":\"1\",\"siid\":2,\"piid\":1}]");
    err[0] = '\0';
    esp_err_t e = xm_cloud_props("SG", false, params, &result, err, 64);
    CHECK((result != NULL) == (e == ESP_OK));
    CHECK(e != ESP_OK || cJSON_GetArraySize(result) == 1);
    cJSON_Delete(result);
    CHECK_INT(g_slots, 0);
    return e;
}

static void test_session(void)
{
    char err[64];
    CHECK_INT(read_one(err), ESP_OK);
    CHECK_STR(g_data, "{\"params\":[{\"did\":\"1\",\"siid\":2,\"piid\":1}]}");
    CHECK_INT(g_renewals, 0);
    // The session ends: a new one without the person, in the same poll.
    g_session = 7;
    CHECK_INT(read_one(err), ESP_OK);
    CHECK_INT(g_renewals, 1);
    CHECK_STR(saved("service"), "s8");
    CHECK_STR(saved("security"), "bmV3ZXI=");
    CHECK_STR(saved("pass"), "V1:def");
    // Ended again right away: not asked for with every poll.
    g_session = 20;
    for (int i = 0; i < 4; i++) {
        CHECK(read_one(err) != ESP_OK);
    }
    CHECK_INT(g_renewals, 1);
    stub_now_us += 5 * MINUTE;
    CHECK_INT(read_one(err), ESP_OK);
    CHECK_INT(g_renewals, 2);
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
    // The network is down while the session ends: tried again after 30 s.
    stub_now_us += 5 * MINUTE;
    g_session = 30;
    CHECK_INT(read_one(err), ESP_OK);
    g_session = 40;
    stub_now_us += 5 * MINUTE;
    lock();
    wipe_free(&g.t.service);
    unlock();
    g_down = true;
    CHECK(read_one(err) != ESP_OK);
    CHECK_STR(err, "cloud unreachable");
    g_down = false;
    stub_now_us += MINUTE;
    CHECK_INT(read_one(err), ESP_OK);
    // A command the service doesn't understand is its word, not the session's.
    cJSON *result;
    CHECK_INT(xm_cloud_props("SG", true, cJSON_CreateArray(), &result, err, sizeof(err)), ESP_FAIL);
    CHECK_STR(err, "code -8, data type not valid");
    // Too many requests: a minute's rest, and no error for the units.
    g_status = 429;
    CHECK_INT(read_one(err), ESP_ERR_NOT_FINISHED);
    g_status = 0;
    g_log[0] = '\0';
    CHECK_INT(read_one(err), ESP_ERR_NOT_FINISHED);
    CHECK_STR(g_log, "");
    stub_now_us += MINUTE;
    CHECK_INT(read_one(err), ESP_OK);
    // A session may end with 403 too.
    stub_now_us += 5 * MINUTE;
    int renewals = g_renewals;
    g_status = 403;
    CHECK(read_one(err) != ESP_OK);
    CHECK_INT(g_renewals, renewals + 1);
    g_status = 0;
    stub_now_us += 5 * MINUTE;           // the new one was refused too: not again at once
    CHECK_INT(read_one(err), ESP_OK);
    g_status = 502;
    CHECK_INT(read_one(err), ESP_FAIL);
    CHECK_STR(err, "HTTP 502");
    g_status = 0;
    // Signatures need the time.
    g_clock = false;
    CHECK_INT(read_one(err), ESP_ERR_NOT_FINISHED);
    g_clock = true;
}

static void test_over(void)
{
    char err[64];
    // The password was changed: the person has to sign in, and nothing asks
    // the service again until then.
    stub_now_us += 10 * MINUTE;
    g_session = 50;
    g_revoked = true;
    CHECK(read_one(err) != ESP_OK);
    CHECK_INT(g_state, KB_ACCOUNT_ERROR);
    CHECK_STR(g_state_err, "the sign-in has expired (code 70016)");
    int renewals = g_renewals;
    stub_now_us += 60 * MINUTE;
    CHECK(read_one(err) != ESP_OK);
    CHECK_STR(err, "the sign-in has expired; sign in again");
    CHECK_INT(g_renewals, renewals);
    g_revoked = false;
    cJSON *doc;
    CHECK_INT(link_account(1, 0, &doc, err), ESP_OK);
    cJSON_Delete(doc);
    xm_cloud_stop();
    CHECK(!xm_cloud_signed_in());
    xm_cloud_start(NULL);
    CHECK_INT(read_one(err), ESP_OK);
    CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
    // Restored from a backup, which leaves the session out.
    xm_cloud_stop();
    cJSON_Delete(g_tokens);
    g_tokens = NULL;
    xm_cloud_start(NULL);
    CHECK_INT(g_state, KB_ACCOUNT_ERROR);
    xm_cloud_stop();
}

// Signed out while a new session is on its way, and another account signed
// in before it arrives.
static void another_account(void)
{
    xm_cloud_stop();
    cJSON_Delete(g_tokens);
    g_tokens = cJSON_Parse("{\"user\":\"7\",\"pass\":\"V1:seven\",\"security\":\"c2VjcmV0\",\"service\":\"s7\"}");
    xm_cloud_start(NULL);
}

static void signed_out(void)
{
    xm_cloud_stop();
    cJSON_Delete(g_tokens);
    g_tokens = NULL;
}

static void test_old_renewal(void)
{
    char err[64];
    cJSON *doc;
    for (int i = 0; i < 2; i++) {
        CHECK_INT(link_account(1, 0, &doc, err), ESP_OK);
        cJSON_Delete(doc);
        xm_cloud_stop();
        xm_cloud_start(NULL);
        stub_now_us += 10 * MINUTE;
        g_session += 10;
        g_renewing = i ? signed_out : another_account;
        CHECK(read_one(err) != ESP_OK);
        CHECK_STR(err, "signed out");
        CHECK(!g_renewing);
        if (i) {
            CHECK(!g_tokens && !g.t.service); // nothing comes back
        } else {
            CHECK_STR(saved("user"), "7");
            CHECK_STR(saved("pass"), "V1:seven");
            CHECK_STR(g.t.user, "7");
            CHECK_STR(g.t.pass_token, "V1:seven");
            CHECK_INT(g_state, KB_ACCOUNT_CONNECTED);
        }
    }
}

// The account changes between two lists: nothing of either is listed.
static void test_old_list(void)
{
    char err[64];
    cJSON *doc;
    xm_device_t d[8];
    int n, others;
    for (int i = 0; i < 2; i++) {
        CHECK_INT(link_account(1, 0, &doc, err), ESP_OK);
        cJSON_Delete(doc);
        xm_cloud_stop();
        xm_cloud_start(NULL);
        stub_now_us += 10 * MINUTE;
        g_listing = another_account;
        g.waiting = i;                   // in one go, and a request at a time
        g_log[0] = '\0';
        CHECK_INT(xm_cloud_devices("SG", d, 8, &n, &others, err, sizeof(err)), ESP_ERR_INVALID_STATE);
        g.waiting = 0;
        CHECK_STR(err, "signed out");
        CHECK_INT(n + others, 0);
        CHECK_STR(g_log, "/device_list /gethome_merged ");
    }
}

int main(void)
{
    xm_cloud_init();
    test_sign_in();
    test_devices();
    test_session();
    test_over();
    test_old_renewal();
    test_old_list();
    return check_done();
}
