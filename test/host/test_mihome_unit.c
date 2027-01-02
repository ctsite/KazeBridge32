// SPDX-License-Identifier: GPL-3.0-or-later
//
// A Xiaomi Home unit over hours: the real driver and the real xm_lan.c, with
// a made-up device behind the socket calls, a made-up cloud and a clock that
// the waiting moves (docs/mihome-protocols.md).

#include <arpa/inet.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "check.h"
#include "esp_timer.h"

static int net_socket(int family, int type, int protocol);
static int net_option(int s, int level, int name, const void *value, socklen_t len);
static ssize_t net_send(int s, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tl);
static ssize_t net_receive(int s, void *buf, size_t cap, int flags, struct sockaddr *from, socklen_t *fl);
static int net_close(int s);
#define socket net_socket
#define setsockopt net_option
#define sendto net_send
#define recvfrom net_receive
#define close net_close
#include "../../components/kb_int_mihome/src/xm_lan.c"
#undef socket
#undef setsockopt
#undef sendto
#undef recvfrom
#undef close

#include "kb_int_mihome.h"
#include "xm_cloud.h"

#define MINUTE 60000000LL
#define DID "123456789"
#define TOKEN "000102030405060708090a0b0c0d0e0f"

int64_t stub_now_us = MINUTE;

// ---- The device ----------------------------------------------------------------

typedef struct {
    int siid, piid;
    double value;
    bool flag;
} prop_t;
static struct {
    const char *ip, *token;
    uint32_t did;
    bool silent;            // no answer to a request, only to a hello
    bool gone;              // no answer at all
    bool no_miot;           // doesn't know these methods
    int most;               // properties it answers in one request
    prop_t props[8];        // what the cloud sees too
    int n, requests, writes;
    int taken;              // the code it answers a value set with
} g_dev;

static struct {
    uint8_t pkt[XM_LAN_MAX];
    size_t n;
    char from[16];
} g_answer;
static int64_t g_wait_us;
static int g_sockets;

static void properties(const cJSON *params, bool set, cJSON *result)
{
    const cJSON *e;
    cJSON_ArrayForEach(e, params) {
        cJSON *o = cJSON_CreateObject();
        int siid = cJSON_GetObjectItem(e, "siid")->valueint, piid = cJSON_GetObjectItem(e, "piid")->valueint, code = -4001;
        cJSON_AddStringToObject(o, "did", cJSON_GetObjectItem(e, "did")->valuestring);
        cJSON_AddNumberToObject(o, "siid", siid);
        cJSON_AddNumberToObject(o, "piid", piid);
        for (int i = 0; i < g_dev.n; i++) {
            prop_t *p = &g_dev.props[i];
            if (p->siid != siid || p->piid != piid) {
                continue;
            }
            code = set ? g_dev.taken : 0;
            if (set) {
                const cJSON *v = cJSON_GetObjectItem(e, "value");
                CHECK(cJSON_IsBool(v) == p->flag);
                p->value = cJSON_IsBool(v) ? cJSON_IsTrue(v) : v->valuedouble;
                g_dev.writes++;
            } else {
                cJSON_AddItemToObject(o, "value", p->flag ? cJSON_CreateBool(p->value != 0) : cJSON_CreateNumber(p->value));
            }
        }
        cJSON_AddNumberToObject(o, "code", code);
        cJSON_AddItemToArray(result, o);
    }
}

static int net_socket(int family, int type, int protocol)
{
    CHECK(type == SOCK_DGRAM);
    (void)family, (void)protocol;
    g_sockets++;
    g_answer.n = 0;
    return 7;
}

static int net_option(int s, int level, int name, const void *value, socklen_t len)
{
    (void)s, (void)level, (void)len;
    if (name == SO_RCVTIMEO) {
        const struct timeval *tv = value;
        g_wait_us = tv->tv_sec * 1000000LL + tv->tv_usec;
    }
    return 0;
}

static ssize_t net_send(int s, const void *buf, size_t len, int flags, const struct sockaddr *to, socklen_t tl)
{
    (void)s, (void)flags, (void)tl;
    const struct sockaddr_in *a = (const struct sockaddr_in *)to;
    char ip[16];
    inet_ntop(AF_INET, &a->sin_addr, ip, sizeof(ip));
    CHECK_INT(ntohs(a->sin_port), 54321);
    bool all = a->sin_addr.s_addr == htonl(INADDR_BROADCAST);
    if (g_dev.gone || (!all && strcmp(ip, g_dev.ip) != 0)) {
        return (ssize_t)len;
    }
    snprintf(g_answer.from, sizeof(g_answer.from), "%s", g_dev.ip);
    uint8_t hello[XM_LAN_HEAD], token[XM_TOKEN_LEN];
    xm_lan_hello(hello);
    xm_lan_head_t h = {.did = g_dev.did, .stamp = (uint32_t)(stub_now_us / 1000000)};
    if (len == sizeof(hello) && memcmp(buf, hello, len) == 0) {
        uint8_t *p = g_answer.pkt;
        memset(p, 0xff, XM_LAN_HEAD);
        p[0] = 0x21, p[1] = 0x31, p[2] = 0, p[3] = XM_LAN_HEAD;
        memset(p + 4, 0, 4);
        for (int i = 0; i < 4; i++) {
            p[8 + i] = (uint8_t)(h.did >> (24 - 8 * i));
            p[12 + i] = (uint8_t)(h.stamp >> (24 - 8 * i));
        }
        g_answer.n = XM_LAN_HEAD;
        return (ssize_t)len;
    }
    CHECK(!all);
    CHECK(xm_token_parse(g_dev.token, token));
    xm_lan_head_t asked;
    CHECK(xm_lan_head(buf, len, &asked));
    CHECK_INT(asked.did, g_dev.did);
    CHECK(asked.stamp >= h.stamp && asked.stamp <= h.stamp + 2);
    char *json = xm_lan_open(token, buf, len);
    g_dev.requests++;
    if (!json || g_dev.silent) {
        free(json);
        return (ssize_t)len;
    }
    cJSON *o = cJSON_Parse(json), *out = cJSON_CreateObject();
    free(json);
    const cJSON *params = cJSON_GetObjectItem(o, "params");
    const char *method = cJSON_GetObjectItem(o, "method")->valuestring;
    if (!g_dev.most || cJSON_GetArraySize(params) <= g_dev.most) {
        cJSON_AddNumberToObject(out, "id", cJSON_GetObjectItem(o, "id")->valuedouble);
        if (g_dev.no_miot) {
            cJSON *e = cJSON_AddObjectToObject(out, "error");
            cJSON_AddNumberToObject(e, "code", -32601);
            cJSON_AddStringToObject(e, "message", "Method not found.");
        } else {
            properties(params, strcmp(method, "set_properties") == 0, cJSON_AddArrayToObject(out, "result"));
        }
        json = cJSON_PrintUnformatted(out);
        g_answer.n = xm_lan_seal(token, &h, json, g_answer.pkt, sizeof(g_answer.pkt));
        CHECK(g_answer.n > 0);
        free(json);
    }
    cJSON_Delete(o);
    cJSON_Delete(out);
    return (ssize_t)len;
}

static ssize_t net_receive(int s, void *buf, size_t cap, int flags, struct sockaddr *from, socklen_t *fl)
{
    (void)s, (void)flags;
    if (!g_answer.n) {
        stub_now_us += g_wait_us;
        return -1;
    }
    size_t n = g_answer.n < cap ? g_answer.n : cap;
    memcpy(buf, g_answer.pkt, n);
    g_answer.n = 0;
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(54321)};
    inet_pton(AF_INET, g_answer.from, &a.sin_addr);
    memcpy(from, &a, sizeof(a));
    *fl = sizeof(a);
    stub_now_us += 20000;
    return (ssize_t)n;
}

static int net_close(int s)
{
    CHECK_INT(s, 7);
    g_sockets--;
    return 0;
}

// ---- The cloud and kb_core -------------------------------------------------------

static bool g_account, g_cloud_busy, g_cloud_late;
static const char *g_region_down, *g_region_chosen;
static esp_err_t g_region_error;
static uint32_t g_left_out;
static int g_cloud_reads, g_cloud_writes, g_specs, g_saves;
static esp_err_t g_spec;
static char g_error[256], g_region[4], g_asked[32];
static uint32_t g_poll_ms;
static bool g_via_cloud;

void xm_cloud_init(void)
{
}

esp_err_t xm_cloud_link(cJSON *doc, char *err, size_t err_len)
{
    (void)doc, (void)err, (void)err_len;
    return ESP_FAIL;
}

esp_err_t xm_cloud_start(cJSON *doc)
{
    (void)doc;
    return ESP_OK;
}

void xm_cloud_stop(void)
{
}

static uint32_t g_number;

uint32_t xm_cloud_account(void)
{
    return g_number;
}

bool xm_cloud_signed_in(void)
{
    return g_account;
}

// The account's devices are in Singapore's region: two fans of one type, a
// bathroom heater, one that is switched off at the wall, and a lamp.
esp_err_t xm_cloud_devices(const char *region, xm_device_t *out, int max, int *n, int *others, char *err, size_t err_len)
{
    CHECK(max >= 4);
    sprintf(g_asked + strlen(g_asked), "%s ", region);
    *n = *others = 0;
    if (g_region_down && !strcmp(region, g_region_down)) {
        snprintf(err, err_len, "cloud unreachable");
        return g_region_error;
    }
    if (g_number && !strcmp(region, "CN")) {
        g_number++;                      // another account from here on
    }
    if (g_region_chosen && !strcmp(region, "CN")) {
        strcpy(g_region, g_region_chosen); // by the person, while this one is being asked
    }
    if (strcmp(region, "SG") != 0) {
        return ESP_OK;
    }
    static const struct {
        const char *did, *name, *type, *ip, *model;
        bool online;
    } D[] = {{"1", "Fan", "fan", "192.0.2.1", "xiaomi.fan.x", true},
             {"2", "Bath", "bath-heater", "", "other.bhf_light.x", true},
             {"blt.3", "Fan 2", "fan", "192.0.2.3", "xiaomi.fan.x", true},
             {"4", "Off", "fan", "", "xiaomi.fan.x", false}};
    for (int i = 0; i < 4; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        strcpy(out[i].did, D[i].did);
        strcpy(out[i].name, D[i].name);
        strcpy(out[i].ip, D[i].ip);
        strcpy(out[i].model, D[i].model);
        strcpy(out[i].token, TOKEN);
        sprintf(out[i].urn, "urn:miot-spec-v2:device:%s:0000A000:x-y:1", D[i].type);
        out[i].online = D[i].online;
    }
    *n = 4;
    *others = 1;
    return ESP_OK;
}

esp_err_t xm_cloud_spec(const char *urn, xm_profile_t *out, char *err, size_t err_len)
{
    g_specs++;
    if (g_spec != ESP_OK) {
        snprintf(err, err_len, "no specification (HTTP 404)");
        return g_spec;
    }
    size_t n;
    char *t = check_read_file(strstr(urn, ":bath-heater:") ? "fixtures/mihome/bath-heater.json" : "fixtures/mihome/fan.json", &n);
    cJSON *o = cJSON_Parse(t);
    CHECK(xm_spec_parse(o, urn, out));
    cJSON_Delete(o);
    free(t);
    return ESP_OK;
}

esp_err_t xm_cloud_props(const char *region, bool set, cJSON *params, cJSON **result, char *err, size_t err_len)
{
    CHECK_STR(region, "SG");
    *result = NULL;
    esp_err_t e = ESP_OK;
    if (g_cloud_busy) {
        snprintf(err, err_len, "cloud busy");
        e = ESP_ERR_NOT_FINISHED;
    } else {
        *result = cJSON_CreateArray();
        prop_t before[8];
        memcpy(before, g_dev.props, sizeof(before));
        properties(params, set, *result);
        if (set && g_cloud_late) {
            memcpy(g_dev.props, before, sizeof(before)); // it answers with the old values for now
        }
        g_cloud_reads += !set;
        g_cloud_writes += set;
    }
    cJSON_Delete(params);
    return e;
}

cJSON *kb_core_account_doc(const char *integration)
{
    CHECK_STR(integration, "mihome");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "user", "1");
    cJSON_AddStringToObject(o, "region", g_region);
    return o;
}

void kb_unit_left_out(kb_unit_t *u, uint32_t fields)
{
    (void)u;
    g_left_out = fields;
}

esp_err_t kb_core_account_found_region(const char *integration, const char *region)
{
    CHECK_STR(integration, "mihome");
    if (g_region[0]) {
        return ESP_OK;
    }
    snprintf(g_region, sizeof(g_region), "%s", region);
    return ESP_OK;
}

const char *kb_unit_id(const kb_unit_t *u)
{
    (void)u;
    return "mihome:" DID;
}

void kb_unit_set_error(kb_unit_t *u, const char *fmt, ...)
{
    (void)u;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_error, sizeof(g_error), fmt, ap);
    va_end(ap);
}

void kb_unit_set_info(kb_unit_t *u, const char *ip, const char *mac, const char *protocol, const char *fw, const char *model)
{
    (void)u, (void)ip, (void)mac, (void)protocol, (void)fw, (void)model;
}

esp_err_t kb_unit_save_cfg(kb_unit_t *u)
{
    (void)u;
    g_saves++;
    return ESP_OK;
}

void kb_unit_set_poll_interval(kb_unit_t *u, uint32_t ms)
{
    (void)u;
    g_poll_ms = ms;
}

void kb_unit_set_via_cloud(kb_unit_t *u, bool via_cloud)
{
    (void)u;
    g_via_cloud = via_cloud;
}

void kb_unit_set_energy(kb_unit_t *u, double wh)
{
    (void)u, (void)wh;
}

void kb_unit_request_poll(kb_unit_t *u)
{
    (void)u;
}

// ---- The unit ----------------------------------------------------------------------

static const kb_integration_t *s_int;
static cJSON *s_cfg;
static void *s_drv;
static kb_state_t s_state;
static kb_caps_t s_caps;

static const prop_t FAN[] = {{2, 1, 1, true}, {2, 2, 3, false}, {2, 3, 1, false}, {2, 4, 0, true}};
// A bathroom heater: mode, blow, heating, ventilation, target, swing, fan
// speed, room temperature.
static const prop_t BATH[] = {{3, 1, 0, false}, {3, 2, 0, true}, {3, 4, 0, true}, {3, 6, 38, false},
                              {4, 1, 0, true},  {4, 3, 1, false}, {10, 1, 21, false}, {3, 3, 0, true}};
#define BLOW g_dev.props[1].value
#define VENT g_dev.props[2].value
#define HEATING g_dev.props[7].value
static const char *s_type = "fan";

// The fan of the account, or its bathroom heater, after a start; `more` is
// put into its settings.
static void start(const char *ip, const char *more)
{
    stub_now_us += 60 * MINUTE;
    memset(&g_dev, 0, sizeof(g_dev));
    g_dev.ip = "192.0.2.20";
    g_dev.token = TOKEN;
    g_dev.did = 123456789;
    bool bath = strcmp(s_type, "fan") != 0;
    g_dev.n = bath ? 8 : 4;
    memcpy(g_dev.props, bath ? BATH : FAN, bath ? sizeof(BATH) : sizeof(FAN));
    g_cloud_reads = g_cloud_writes = g_specs = g_saves = 0;
    g_account = true;
    g_cloud_busy = g_cloud_late = false;
    g_spec = ESP_OK;
    g_error[0] = '\0';
    char t[300];
    snprintf(t, sizeof(t), "{\"did\":\"" DID "\",\"region\":\"SG\",\"urn\":\"urn:miot-spec-v2:device:%s:0000A005:x-y:1\","
                           "\"token\":\"" TOKEN "\",\"ip\":\"%s\"%s}", s_type, ip, more);
    s_cfg = cJSON_Parse(t);
    CHECK(s_cfg != NULL);
    kb_state_init(&s_state);
    kb_caps_init(&s_caps);
    CHECK_INT(s_int->open(NULL, s_cfg, &s_drv), ESP_OK);
}

static void stop(void)
{
    s_int->close(NULL, s_drv);
    cJSON_Delete(s_cfg);
    CHECK_INT(g_sockets, 0);
}

static esp_err_t poll(void)
{
    esp_err_t e = s_int->poll(NULL, s_drv, &s_state, &s_caps);
    stub_now_us += 30000000;
    return e;
}

static esp_err_t power(bool on)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_POWER;
    c.power = on;
    return s_int->apply(NULL, s_drv, &s_state, &c);
}

// ---- Tests ----------------------------------------------------------------------------

static void test_local(void)
{
    start("192.0.2.20", "");
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(g_specs, 1);               // the unit had no profile yet, and keeps it now
    CHECK(cJSON_GetObjectItem(s_cfg, "profile") != NULL);
    CHECK_INT(g_saves, 1);
    CHECK(s_state.power);
    CHECK_INT(s_state.fan, KB_FAN_L3);
    CHECK_INT(s_state.mode, 1);
    CHECK(!g_via_cloud);
    CHECK_INT(g_poll_ms, 30000);
    CHECK_INT(power(false), ESP_OK);
    CHECK_INT((int)g_dev.props[0].value, 0);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!s_state.power);
    CHECK_INT(g_cloud_reads + g_cloud_writes, 0);
    CHECK_INT(g_specs, 1);
    // Without the account too.
    g_account = false;
    CHECK_INT(power(true), ESP_OK);
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power);
    stop();
}

// A device that takes only so many properties at once: found out once.
static void test_small_requests(void)
{
    start("192.0.2.20", "");
    g_dev.most = 1;
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(s_state.fan, KB_FAN_L3);
    CHECK(!g_via_cloud);
    int before = g_dev.requests;
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_dev.requests - before <= XM_P_COUNT);
    int64_t t = stub_now_us;
    CHECK_INT(poll(), ESP_OK);
    CHECK(stub_now_us - t < 31000000);   // no more waiting for what it doesn't answer
    CHECK_INT(g_cloud_reads, 0);
    stop();
}

static void test_goes_quiet(void)
{
    start("192.0.2.20", "");
    CHECK_INT(poll(), ESP_OK);
    // The cloud answers at once, and the local network gets a rest after
    // two failures; the unit is never in error.
    g_dev.gone = true;
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(g_cloud_reads, 1);
    CHECK_INT(poll(), ESP_OK);
    int64_t t = stub_now_us;
    CHECK_INT(poll(), ESP_OK);
    CHECK(stub_now_us - t == 30000000);  // it wasn't waited for
    CHECK_INT(power(false), ESP_OK);
    CHECK_INT(g_cloud_writes, 1);
    g_dev.gone = false;
    for (int i = 0; i < 10; i++) {
        CHECK_INT(poll(), ESP_OK);
    }
    CHECK(!g_via_cloud);
    CHECK_STR(g_error, "");
    // Neither way: an error that names both.
    g_dev.gone = true;
    g_account = false;
    CHECK(poll() != ESP_OK);
    CHECK_STR(g_error, "Cloud: not signed in; local: no answer");
    CHECK(power(true) != ESP_OK);
    // The cloud busy with other units: no error, the next poll asks.
    g_account = g_cloud_busy = true;
    CHECK_INT(poll(), KB_POLL_SKIPPED);
    stop();
}

static void test_moved(void)
{
    // Its address is another device's now: it is looked for, and kept.
    start("192.0.2.20", "");
    CHECK_INT(poll(), ESP_OK);
    int saves = g_saves;
    g_dev.ip = "192.0.2.77";
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!g_via_cloud);
    CHECK_STR(cJSON_GetObjectItem(s_cfg, "ip")->valuestring, "192.0.2.77");
    CHECK_INT(g_saves, saves + 1);
    // Somebody else's number at the address: no request goes there.
    g_dev.did = 42;
    int requests = g_dev.requests;
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(g_dev.requests, requests);
    stop();
}

static void test_cloud_only(void)
{
    start("192.0.2.20", "");
    g_dev.no_miot = true;
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    CHECK_INT(g_poll_ms, 60000);
    int requests = g_dev.requests;
    stub_now_us += 60 * MINUTE;
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(g_dev.requests, requests); // never asked there again
    // What was just set is shown while the cloud still has the old values,
    // and its word counts again after that.
    g_cloud_late = true;
    CHECK_INT(power(false), ESP_OK);
    CHECK_INT(s_int->poll(NULL, s_drv, &s_state, &s_caps), ESP_OK);
    CHECK(!s_state.power);
    stub_now_us += 11000000;
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power);
    stop();

    // Another token than the account's: the cloud.
    start("192.0.2.20", "");
    g_dev.token = "ffffffffffffffffffffffffffffffff";
    CHECK_INT(poll(), ESP_OK);
    CHECK(g_via_cloud);
    stop();
}

static void test_no_profile(void)
{
    start("192.0.2.20", "");
    g_spec = ESP_ERR_NOT_FOUND;
    CHECK(poll() != ESP_OK);
    CHECK_STR(g_error, "No specification for this model: no specification (HTTP 404)");
    CHECK(power(true) != ESP_OK);
    CHECK(poll() != ESP_OK);
    CHECK_INT(g_specs, 1);               // not with every poll
    g_spec = ESP_OK;
    stub_now_us += 10 * MINUTE;
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(g_specs, 2);
    stop();
    // Settings that name no device.
    cJSON *o = cJSON_Parse("{\"did\":\"1\",\"region\":\"XX\"}");
    CHECK(s_int->open(NULL, o, &s_drv) != ESP_OK);
    cJSON_Delete(o);
}

static esp_err_t mode(kb_mode_t m, bool on)
{
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_MODE | (on ? KB_CHG_POWER : 0);
    c.power = on;
    c.mode = (uint8_t)m;
    g_dev.writes = 0;
    return s_int->apply(NULL, s_drv, &s_state, &c);
}

// A heater never starts heating by mistake, and never passes for off while
// nobody knows.
static void test_bath_heater(void)
{
    s_type = "bath-heater";
    start("192.0.2.20", "");
    CHECK_INT(poll(), ESP_OK);
    CHECK(!s_state.power);
    // On, with no mode ever seen or chosen: the gentlest, whatever the
    // state says.
    s_state.mode = KB_MODE_AUTO;
    CHECK_INT(power(true), ESP_OK);
    CHECK(VENT && !HEATING && !BLOW);
    // Asked to do what it can't: nothing at all is sent.
    g_dev.props[2].value = 0;
    CHECK_INT(mode(KB_MODE_AUTO, true), ESP_ERR_NOT_SUPPORTED);
    CHECK_INT(g_dev.writes, 0);
    CHECK_STR(g_error, "The unit has no such mode");
    // It heats; somebody ends that at the wall; a mode chosen before the
    // next poll doesn't start it again.
    CHECK_INT(mode(KB_MODE_HEAT, true), ESP_OK);
    CHECK(HEATING);
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power && s_state.mode == KB_MODE_HEAT);
    g_dev.props[7].value = 0;
    CHECK_INT(mode(KB_MODE_COOL, false), ESP_OK);
    CHECK_INT(g_dev.writes, 0);
    // Off with a mode it doesn't have, two changes that were put together:
    // off is carried out.
    g_dev.props[7].value = 1;
    kb_change_t both;
    kb_change_init(&both);
    both.mask = KB_CHG_MODE | KB_CHG_POWER;
    both.power = false;
    both.mode = KB_MODE_AUTO;
    CHECK_INT(s_int->apply(NULL, s_drv, &s_state, &both), ESP_OK);
    CHECK(!HEATING);
    CHECK_INT(g_left_out, KB_CHG_MODE);
    // Heating and ventilating, which the state shows as heating: both end.
    g_dev.props[7].value = g_dev.props[2].value = 1;
    CHECK_INT(mode(KB_MODE_COOL, false), ESP_OK);
    CHECK(BLOW && !VENT && !HEATING);
    // Nobody can say what it does now: a mode isn't sent, On is tried, and
    // off always.
    CHECK_INT(poll(), ESP_OK);
    g_dev.gone = true;
    g_account = false;
    CHECK(mode(KB_MODE_HEAT, false) != ESP_OK);
    CHECK(strstr(g_error, "The command was not sent: Cloud: not signed in") != NULL);
    CHECK(power(true) != ESP_OK);
    CHECK(strstr(g_error, "The command was not taken") != NULL);
    g_dev.gone = false;
    g_account = true;
    stub_now_us += 10 * MINUTE;
    CHECK_INT(poll(), ESP_OK);
    CHECK_INT(power(false), ESP_OK);
    CHECK(!BLOW && !VENT && !HEATING);
    CHECK_INT(poll(), ESP_OK);
    CHECK(!s_state.power);
    // It leaves out whether it heats, on either way: no reading, and not
    // "off".
    g_dev.props[7].value = 1;
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power);
    g_dev.n = 7;
    CHECK(poll() != ESP_OK);
    CHECK(s_state.power);
    CHECK(strstr(g_error, "doesn't say whether it is on") != NULL);
    g_dev.n = 8;
    // A target for another mode than the one it is in isn't sent, and the
    // core is told.
    stub_now_us += 10 * MINUTE;
    CHECK_INT(poll(), ESP_OK);
    kb_change_t c;
    kb_change_init(&c);
    c.mask = KB_CHG_SETPOINT;
    c.setpoint = 44;
    c.setpoint_mode = KB_MODE_COOL;
    g_dev.writes = 0;
    CHECK_INT(s_int->apply(NULL, s_drv, &s_state, &c), ESP_OK);
    CHECK_INT(g_dev.writes, 0);
    CHECK_INT(g_left_out, KB_CHG_SETPOINT);
    c.setpoint_mode = KB_MODE_HEAT;
    CHECK_INT(s_int->apply(NULL, s_drv, &s_state, &c), ESP_OK);
    CHECK_INT((int)g_dev.props[3].value, 44);
    CHECK_INT(g_left_out, 0);
    stop();
    s_type = "fan";
}

// A value taken but carried out later isn't shown as done.
static void test_promised(void)
{
    start("192.0.2.20", "");
    g_dev.no_miot = true;
    CHECK_INT(poll(), ESP_OK);
    CHECK(s_state.power);
    g_cloud_late = true;
    g_dev.taken = 1;
    CHECK_INT(power(false), ESP_OK);
    CHECK_INT(s_int->poll(NULL, s_drv, &s_state, &s_caps), ESP_OK);
    CHECK(s_state.power);
    g_dev.taken = -4004;
    CHECK_INT(power(false), ESP_FAIL);
    CHECK_STR(g_error, "The command was not taken: code -4004 for property 2.1");
    stop();
}

static char g_found[400];

static void on_found(kb_candidate_t *c, void *ctx)
{
    (void)ctx;
    sprintf(g_found + strlen(g_found), "%s/%s/%s/%s%s%s ", c->id, kb_kind_name(c->kind), c->status == KB_CAND_READY ? "ready" : "no",
            c->cloud ? "cloud" : c->ip, c->maker, c->reason);
    CHECK((cJSON_GetObjectItem(c->cfg, "profile") != NULL) == (g_spec == ESP_OK));
    cJSON_Delete(c->cfg);
}

static void test_discovery(void)
{
    g_account = true;
    g_spec = ESP_OK;
    g_specs = 0;
    g_region[0] = g_asked[0] = g_found[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK_STR(g_asked, "TW CN SG ");     // the first with devices is the account's
    CHECK_STR(g_region, "SG");
    CHECK_INT(g_specs, 2);               // one per type
    CHECK_STR(g_found, "mihome:1/fan/ready/192.0.2.1Xiaomi mihome:blt.3/fan/ready/cloudXiaomi "
                       "mihome:4/fan/no/cloudXiaomioffline mihome:2/climate/ready/cloud ");
    // One server that doesn't answer hides none of the others, and the
    // region isn't settled by it.
    g_region[0] = g_asked[0] = g_found[0] = '\0';
    g_region_down = "CN";
    g_region_error = ESP_FAIL;
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK_STR(g_asked, "TW CN SG ");
    CHECK(strstr(g_found, "mihome:1/fan/ready") != NULL);
    CHECK_STR(g_region, "");
    // The one with the devices doesn't answer: not the same as having none.
    g_region_down = "SG";
    g_found[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_FAIL);
    CHECK_STR(g_found, "");
    CHECK_STR(g_region, "");
    // What is wrong with the account or its limit is wrong everywhere: the
    // other servers aren't asked.
    g_region_down = "TW";
    g_region_error = ESP_ERR_INVALID_STATE;
    g_asked[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_ERR_INVALID_STATE);
    CHECK_STR(g_asked, "TW ");
    g_region_down = NULL;
    // The person chooses a region while the search goes on: theirs stays,
    // and the search ends.
    g_region_chosen = "EU";
    g_asked[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK_STR(g_asked, "TW CN ");
    CHECK_STR(g_region, "EU");
    g_region_chosen = NULL;
    // Another account from the second server on: its region isn't found by
    // the rest of this search.
    g_region[0] = g_asked[0] = '\0';
    g_number = 1;
    s_int->discover(1000, on_found, NULL);
    CHECK_STR(g_asked, "TW CN ");
    CHECK_STR(g_region, "");
    g_number = 0;
    // A region chosen by the person is the only one asked.
    strcpy(g_region, "EU");
    g_asked[0] = g_found[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK_STR(g_asked, "EU ");
    CHECK_STR(g_found, "");
    CHECK_STR(g_region, "EU");
    // Specifications nobody can have: listed, not to be added.
    strcpy(g_region, "SG");
    g_spec = ESP_ERR_NOT_FOUND;
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK(strstr(g_found, "ready") == NULL);
    // No answer this time: they can be added, and read it later.
    g_spec = ESP_FAIL;
    g_found[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK(strstr(g_found, "mihome:2/climate/ready") != NULL);
    g_account = false;
    g_found[0] = '\0';
    CHECK_INT(s_int->discover(1000, on_found, NULL), ESP_OK);
    CHECK_STR(g_found, "");
}

int main(void)
{
    s_int = kb_int_mihome();
    test_local();
    test_small_requests();
    test_goes_quiet();
    test_moved();
    test_cloud_only();
    test_no_profile();
    test_bath_heater();
    test_promised();
    test_discovery();
    return check_done();
}
